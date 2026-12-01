// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

// amux-github の外から見た振る舞いのテスト。
// GitHub は、このファイルの中の偽の HTTP サーバーで置き換える。
// gh は、テストごとに作る偽のシェルスクリプトで置き換える。

use serde_json::{json, Value};
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

// ---------- 偽の GitHub ----------

#[derive(Default)]
struct Fake {
    etag: u64,
    issues: Vec<Value>,
    prs: Vec<Value>,
    // この repo を読めるトークン。ほかのトークンには 404 を返す。
    tokens: Vec<String>,
    // このトークンには 401 を返す。
    revoked: Vec<String>,
    rest_calls: usize,
    graphql_calls: usize,
    // 開いた PR の CI・競合だけを取る問い合わせの回数。
    ci_calls: usize,
    tokens_seen: Vec<String>,
    mutations: Vec<String>,
    // REST の要求のパス（repo ごと）。
    rest_paths: Vec<String>,
    // REST の確認にこの状態を返す（503 など）。
    rest_status: Option<u16>,
    // GraphQL で reviewDecision を null にし、errors を付けて返す。
    gql_errors: bool,
    // mutation にこのメッセージの errors を返す。
    mutation_error: Option<String>,
    // mutation の応答をこの時間だけ遅らせる。
    mutation_delay_ms: u64,
    // この回数だけ、mutation を受けたら応答せずに接続を切る。
    mutation_drops: usize,
}

struct GitHub {
    url: String,
    state: Arc<Mutex<Fake>>,
}

impl GitHub {
    fn start(tokens: &[&str]) -> GitHub {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}", listener.local_addr().unwrap());
        let state = Arc::new(Mutex::new(Fake {
            etag: 1,
            tokens: tokens.iter().map(|t| t.to_string()).collect(),
            ..Default::default()
        }));
        let s = state.clone();
        thread::spawn(move || {
            for stream in listener.incoming().flatten() {
                let s = s.clone();
                thread::spawn(move || serve_http(stream, s));
            }
        });
        GitHub { url, state }
    }

    fn with<R>(&self, f: impl FnOnce(&mut Fake) -> R) -> R {
        f(&mut self.state.lock().unwrap())
    }

    // 何かが変わったことにする（ETag を変える）。
    fn touch(&self) {
        self.with(|f| f.etag += 1);
    }
}

fn serve_http(stream: TcpStream, state: Arc<Mutex<Fake>>) {
    let mut reader = BufReader::new(stream.try_clone().unwrap());
    let mut writer = stream;
    loop {
        let mut request_line = String::new();
        if reader.read_line(&mut request_line).unwrap_or(0) == 0 {
            return;
        }
        let mut headers = HashMap::new();
        loop {
            let mut line = String::new();
            reader.read_line(&mut line).unwrap();
            let line = line.trim_end();
            if line.is_empty() {
                break;
            }
            if let Some((k, v)) = line.split_once(':') {
                headers.insert(k.trim().to_ascii_lowercase(), v.trim().to_string());
            }
        }
        let len: usize = headers.get("content-length").and_then(|v| v.parse().ok()).unwrap_or(0);
        let mut body = vec![0; len];
        reader.read_exact(&mut body).unwrap();
        let body = String::from_utf8(body).unwrap();

        let token = headers
            .get("authorization")
            .map(|v| v.split_whitespace().last().unwrap_or("").to_string())
            .unwrap_or_default();
        let (status, extra, payload) = {
            let mut f = state.lock().unwrap();
            f.tokens_seen.push(token.clone());
            let path = request_line.split_whitespace().nth(1).unwrap_or("").to_string();
            let path = path.as_str();
            if path.starts_with("/repos/") {
                f.rest_paths.push(path.to_string());
            }
            if f.revoked.contains(&token) {
                (401, String::new(), r#"{"message":"Bad credentials"}"#.to_string())
            } else if !f.tokens.contains(&token) {
                (404, String::new(), r#"{"message":"Not Found"}"#.to_string())
            } else if path.starts_with("/repos/o/r/issues") && f.rest_status.is_some() {
                f.rest_calls += 1;
                (f.rest_status.unwrap(), String::new(), r#"{"message":"unavailable"}"#.to_string())
            } else if path.starts_with("/repos/o/r/issues") {
                f.rest_calls += 1;
                let etag = format!("\"e{}\"", f.etag);
                if headers.get("if-none-match") == Some(&etag) {
                    (304, format!("ETag: {etag}\r\n"), String::new())
                } else {
                    (200, format!("ETag: {etag}\r\n"), "[]".to_string())
                }
            } else if path == "/graphql" {
                let v: Value = serde_json::from_str(&body).unwrap();
                let q = v["query"].as_str().unwrap_or("").to_string();
                if q.trim_start().starts_with("mutation") {
                    f.mutations.push(q);
                    if f.mutation_drops > 0 {
                        f.mutation_drops -= 1;
                        return;
                    }
                    let delay = f.mutation_delay_ms;
                    let error = f.mutation_error.clone();
                    drop(f);
                    thread::sleep(Duration::from_millis(delay));
                    f = state.lock().unwrap();
                    match error {
                        Some(m) => (200, String::new(), json!({"data": null, "errors": [{"message": m}]}).to_string()),
                        None => (200, String::new(), r#"{"data":{}}"#.to_string()),
                    }
                } else if q.contains("statusCheckRollup") {
                    // 本物と同じ形で、開いた PR の競合と最新コミットの CI を100件ずつ返す。
                    f.ci_calls += 1;
                    let open: Vec<Value> = f
                        .prs
                        .iter()
                        .filter(|p| p["state"] == "OPEN")
                        .map(|p| {
                            let rollup = match p.get("ci") {
                                Some(Value::String(s)) => json!({"state": s}),
                                _ => Value::Null,
                            };
                            json!({
                                "number": p["number"],
                                "mergeable": p.get("mergeable").cloned().unwrap_or(json!("MERGEABLE")),
                                "commits": {"nodes": [{"commit": {"statusCheckRollup": rollup}}]},
                            })
                        })
                        .collect();
                    let start = v["variables"]["after"].as_str().map(|s| s.parse::<usize>().unwrap()).unwrap_or(0);
                    let end = (start + 100).min(open.len());
                    let data = json!({"data": {"repository": {"pullRequests": {
                        "nodes": open[start..end],
                        "pageInfo": {"hasNextPage": end < open.len(), "endCursor": end.to_string()},
                    }}}});
                    (200, String::new(), data.to_string())
                } else {
                    f.graphql_calls += 1;
                    // 本物と同じく1ページ100件まで。endCursor は次の位置。
                    let vars = &v["variables"];
                    let page = |items: &[Value], after: &Value| {
                        let start = after.as_str().map(|s| s.parse::<usize>().unwrap()).unwrap_or(0);
                        let end = (start + 100).min(items.len());
                        json!({
                            "nodes": items[start..end],
                            "pageInfo": {"hasNextPage": end < items.len(), "endCursor": end.to_string()},
                        })
                    };
                    let mut repo = serde_json::Map::new();
                    if vars["withIssues"] != false {
                        repo.insert("issues".into(), page(&f.issues, &vars["issuesAfter"]));
                    }
                    if vars["withPrs"] != false {
                        let mut prs = page(&f.prs, &vars["prsAfter"]);
                        if f.gql_errors {
                            for node in prs["nodes"].as_array_mut().unwrap() {
                                node["reviewDecision"] = Value::Null;
                            }
                        }
                        repo.insert("pullRequests".into(), prs);
                    }
                    let mut data = json!({"data": {"repository": repo}});
                    if f.gql_errors {
                        data["errors"] = json!([{"message": "Something went wrong", "path": ["repository", "pullRequests"]}]);
                    }
                    (200, String::new(), data.to_string())
                }
            } else {
                (404, String::new(), r#"{"message":"Not Found"}"#.to_string())
            }
        };
        let reason = match status {
            200 => "OK",
            304 => "Not Modified",
            401 => "Unauthorized",
            503 => "Service Unavailable",
            _ => "Not Found",
        };
        let resp = format!(
            "HTTP/1.1 {status} {reason}\r\n{extra}Content-Type: application/json\r\nContent-Length: {}\r\n\r\n{payload}",
            payload.len()
        );
        if writer.write_all(resp.as_bytes()).is_err() {
            return;
        }
    }
}

fn issue(number: u64, state: &str, updated: &str) -> Value {
    json!({"number": number, "title": format!("issue {number}"), "state": state, "updatedAt": updated})
}

fn pr(number: u64, state: &str, draft: bool, decision: Value, body: &str, closes: &[u64], updated: &str) -> Value {
    json!({
        "number": number, "title": format!("pr {number}"), "state": state,
        "isDraft": draft, "reviewDecision": decision, "body": body, "updatedAt": updated,
        "closingIssuesReferences": {"nodes": closes.iter().map(|n| json!({"number": n, "repository": {"nameWithOwner": "o/r"}})).collect::<Vec<_>>()},
    })
}

// ---------- amux-github ----------

static NEXT: AtomicUsize = AtomicUsize::new(0);

fn temp_dir() -> PathBuf {
    let dir = std::env::temp_dir().join(format!(
        "amux-github-test-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::SeqCst)
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

// origin が github.com/o/r を指すプロジェクトのフォルダを作る。
fn project_dir(dir: &Path) -> PathBuf {
    let p = dir.join("project");
    std::fs::create_dir_all(&p).unwrap();
    let git = |args: &[&str]| {
        assert!(Command::new("git").args(args).current_dir(&p).output().unwrap().status.success());
    };
    git(&["init", "-q"]);
    git(&["remote", "add", "origin", "git@github.com:o/r.git"]);
    p
}

// gh auth status --json hosts と gh auth token --user を答える偽の gh。
fn fake_gh(dir: &Path, accounts: &[(&str, &str)]) -> PathBuf {
    let bin = dir.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let hosts: Vec<Value> = accounts
        .iter()
        .map(|(login, _)| json!({"login": login, "state": "success", "host": "github.com"}))
        .collect();
    let status = json!({"hosts": {"github.com": hosts}}).to_string();
    let mut script = format!(
        "#!/bin/sh\nif [ \"$1 $2\" = \"auth status\" ]; then printf '%s\\n' '{status}'; exit 0; fi\n"
    );
    for (login, token) in accounts {
        script += &format!("if [ \"$1 $2 $4\" = \"auth token {login}\" ]; then echo {token}; exit 0; fi\n");
    }
    script += "exit 1\n";
    let path = bin.join("gh");
    std::fs::write(&path, script).unwrap();
    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    bin
}

struct Server {
    child: Child,
    socket: PathBuf,
}

impl Server {
    fn start(dir: &Path, api: &str, gh_bin: &Path) -> Server {
        Server::start_with(dir, api, gh_bin, false)
    }

    // default_db なら DB を HOME（= dir）の下の既定の場所に置く。
    fn start_with(dir: &Path, api: &str, gh_bin: &Path, default_db: bool) -> Server {
        let socket = dir.join("github.sock");
        let _ = std::fs::remove_file(&socket);
        let path = format!("{}:{}", gh_bin.display(), std::env::var("PATH").unwrap());
        let mut command = Command::new(env!("CARGO_BIN_EXE_amux-github"));
        command
            .arg("serve")
            .env("AMUX_GITHUB_SOCKET", &socket)
            .env("AMUX_GITHUB_API", api)
            .env("PATH", path);
        if default_db {
            command.env("HOME", dir).env_remove("AMUX_GITHUB_DB");
        } else {
            command.env("AMUX_GITHUB_DB", dir.join("github.db"));
        }
        let child = command.spawn().expect("spawn amux-github serve");
        let deadline = Instant::now() + Duration::from_secs(5);
        while UnixStream::connect(&socket).is_err() {
            assert!(Instant::now() < deadline, "server did not listen");
            thread::sleep(Duration::from_millis(10));
        }
        Server { child, socket }
    }

    fn connect(&self) -> Conn {
        let stream = UnixStream::connect(&self.socket).unwrap();
        stream.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
        Conn { writer: stream.try_clone().unwrap(), reader: BufReader::new(stream) }
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

struct Conn {
    writer: UnixStream,
    reader: BufReader<UnixStream>,
}

impl Conn {
    fn send(&mut self, v: Value) {
        let mut line = serde_json::to_vec(&v).unwrap();
        line.push(b'\n');
        self.writer.write_all(&line).unwrap();
    }

    fn recv(&mut self) -> Value {
        let mut line = String::new();
        self.reader.read_line(&mut line).unwrap();
        serde_json::from_str(&line).unwrap_or_else(|e| panic!("bad json {line:?}: {e}"))
    }

    fn call_raw(&mut self, v: Value) -> String {
        self.send(v);
        let mut line = String::new();
        self.reader.read_line(&mut line).unwrap();
        line
    }

    fn call(&mut self, v: Value) -> Value {
        self.send(v);
        self.recv()
    }

    fn list(&mut self) -> Value {
        let r = self.call(json!({"op": "list", "project": "p"}));
        assert_eq!(r["ok"], true, "{r}");
        r
    }

    fn sync(&mut self) {
        let r = self.call(json!({"op": "sync", "project": "p"}));
        assert_eq!(r["ok"], true, "{r}");
    }

    // 条件を満たすまで list を繰り返す。
    fn wait_until(&mut self, what: &str, pred: impl Fn(&Value) -> bool) -> Value {
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            let r = self.list();
            if pred(&r) {
                return r;
            }
            assert!(Instant::now() < deadline, "timed out waiting for {what}: {r}");
            thread::sleep(Duration::from_millis(20));
        }
    }
}

fn card<'a>(r: &'a Value, number: u64) -> Option<&'a Value> {
    r["cards"].as_array().unwrap().iter().find(|c| c["number"] == number)
}

fn numbers(r: &Value) -> Vec<u64> {
    let mut v: Vec<u64> = r["cards"].as_array().unwrap().iter().map(|c| c["number"].as_u64().unwrap()).collect();
    v.sort();
    v
}

struct Setup {
    dir: PathBuf,
    gh: GitHub,
    gh_bin: PathBuf,
    server: Server,
    conn: Conn,
}

fn setup(accounts: &[(&str, &str)], readable: &[&str]) -> Setup {
    let dir = temp_dir();
    let gh = GitHub::start(readable);
    let gh_bin = fake_gh(&dir, accounts);
    let server = Server::start(&dir, &gh.url, &gh_bin);
    let mut conn = server.connect();
    let project = project_dir(&dir);
    let r = conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    assert_eq!(r["ok"], true, "{r}");
    Setup { dir, gh, gh_bin, server, conn }
}

const T1: &str = "2026-11-24T01:00:00Z";
const T2: &str = "2026-11-24T02:00:00Z";
const T3: &str = "2026-11-24T03:00:00Z";

// ---------- テスト ----------

#[test]
fn open_items_are_sorted_into_columns() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1)];
        f.prs = vec![
            pr(10, "OPEN", true, Value::Null, "", &[], T1),
            pr(11, "OPEN", false, Value::Null, "", &[], T1),
            pr(12, "OPEN", false, json!("CHANGES_REQUESTED"), "", &[], T1),
            pr(13, "OPEN", false, json!("APPROVED"), "", &[], T1),
        ];
    });
    s.conn.sync();
    let r = s.conn.wait_until("5 cards", |r| r["cards"].as_array().unwrap().len() == 5);
    assert_eq!(card(&r, 1).unwrap()["column"], "implementation");
    assert_eq!(card(&r, 1).unwrap()["kind"], "issue");
    assert_eq!(card(&r, 10).unwrap()["column"], "implementation");
    assert_eq!(card(&r, 11).unwrap()["column"], "review");
    assert_eq!(card(&r, 11).unwrap()["state"], "review_waiting");
    assert_eq!(card(&r, 12).unwrap()["column"], "review");
    assert_eq!(card(&r, 12).unwrap()["state"], "fix_waiting");
    assert_eq!(card(&r, 13).unwrap()["column"], "approved");
    assert_eq!(card(&r, 13).unwrap()["kind"], "pr");
    assert!(r["banner"].is_null(), "{r}");
    assert!(r["cards"].as_array().unwrap().iter().all(|c| c.get("needs_fix").is_none()), "needs_fix is replaced by state: {r}");
}

#[test]
fn linked_issues_are_folded_into_the_pr_card() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1), issue(2, "OPEN", T1), issue(3, "OPEN", T1)];
        f.prs = vec![pr(10, "OPEN", false, Value::Null, "本文\nRefs #2\n", &[1], T1)];
    });
    s.conn.sync();
    let r = s.conn.wait_until("cards", |r| !r["cards"].as_array().unwrap().is_empty());
    assert_eq!(numbers(&r), vec![3, 10], "{r}");
    assert_eq!(card(&r, 10).unwrap()["issues"], json!([1, 2]));
}

#[test]
fn unchanged_repo_does_not_query_graphql_again() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("first card", |r| card(r, 1).is_some());
    let (rest, gql) = s.gh.with(|f| (f.rest_calls, f.graphql_calls));
    s.conn.sync();
    let deadline = Instant::now() + Duration::from_secs(5);
    while s.gh.with(|f| f.rest_calls) == rest {
        assert!(Instant::now() < deadline, "second check never reached GitHub");
        thread::sleep(Duration::from_millis(20));
    }
    thread::sleep(Duration::from_millis(200));
    assert_eq!(s.gh.with(|f| f.graphql_calls), gql, "304 must not be followed by GraphQL");
}

#[test]
fn closed_and_merged_items_disappear() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1), issue(2, "OPEN", T1)];
        f.prs = vec![pr(10, "OPEN", false, Value::Null, "", &[], T1)];
    });
    s.conn.sync();
    s.conn.wait_until("3 cards", |r| r["cards"].as_array().unwrap().len() == 3);
    s.gh.with(|f| {
        f.issues = vec![issue(2, "CLOSED", T2)];
        f.prs = vec![pr(10, "MERGED", false, Value::Null, "", &[], T2)];
    });
    s.gh.touch();
    s.conn.sync();
    let r = s.conn.wait_until("only #1 left", |r| numbers(r) == vec![1]);
    assert_eq!(card(&r, 1).unwrap()["column"], "implementation");
}

#[test]
fn later_changes_update_existing_cards() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.prs = vec![pr(10, "OPEN", false, Value::Null, "", &[], T1)]);
    s.conn.sync();
    s.conn.wait_until("review", |r| card(r, 10).map(|c| c["column"] == "review").unwrap_or(false));
    s.gh.with(|f| f.prs = vec![pr(10, "OPEN", false, json!("APPROVED"), "", &[], T3)]);
    s.gh.touch();
    s.conn.sync();
    s.conn.wait_until("approved", |r| card(r, 10).map(|c| c["column"] == "approved").unwrap_or(false));
}

#[test]
fn accounts_are_tried_in_turn_and_remembered() {
    let mut s = setup(&[("work", "tok-work"), ("home", "tok-home")], &["tok-home"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card via second account", |r| card(r, 1).is_some());
    s.gh.with(|f| f.tokens_seen.clear());
    s.gh.touch();
    s.conn.sync();
    let deadline = Instant::now() + Duration::from_secs(5);
    while s.gh.with(|f| f.tokens_seen.is_empty()) {
        assert!(Instant::now() < deadline, "second sync never reached GitHub");
        thread::sleep(Duration::from_millis(20));
    }
    thread::sleep(Duration::from_millis(200));
    let seen = s.gh.with(|f| f.tokens_seen.clone());
    assert!(seen.iter().all(|t| t == "tok-home"), "remembered account must be used first: {seen:?}");
}

#[test]
fn unreachable_github_keeps_cards_and_shows_a_banner() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());

    // 何も聞いていないポートへ向けて起動し直す。DB に残ったカードが出続けること。
    let dead = TcpListener::bind("127.0.0.1:0").unwrap();
    let dead_url = format!("http://{}", dead.local_addr().unwrap());
    drop(dead);
    drop(s.conn);
    drop(s.server);
    let server = Server::start(&s.dir, &dead_url, &s.gh_bin);
    let mut conn = server.connect();
    let project = s.dir.join("project");
    conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    let r = conn.list();
    assert_eq!(numbers(&r), vec![1], "cards saved before the restart must be shown: {r}");
    conn.sync();
    let r = conn.wait_until("offline banner", |r| r["banner"].is_string());
    let banner = r["banner"].as_str().unwrap();
    assert!(banner.contains("GitHub に届きません"), "{banner}");
    assert_eq!(numbers(&r), vec![1]);
}

#[test]
fn revoked_tokens_ask_for_gh_auth_login() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.revoked = vec!["tok".into()]);
    s.conn.sync();
    let r = s.conn.wait_until("login banner", |r| r["banner"].is_string());
    assert!(r["banner"].as_str().unwrap().contains("gh auth login"), "{r}");
}

#[test]
fn subscribers_receive_cards_after_a_sync() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    let mut sub = s.server.connect();
    sub.send(json!({"op": "subscribe"}));
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let ev = sub.recv();
        if ev["event"] == "cards" && ev["project"] == "p" && card(&ev, 1).is_some() {
            break;
        }
        assert!(Instant::now() < deadline, "no cards event");
    }
}

#[test]
fn subscribers_hear_each_finished_check_even_without_changes() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    let mut sub = s.server.connect();
    sub.send(json!({"op": "subscribe"}));
    let wait_checked = |sub: &mut Conn| {
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            let ev = sub.recv();
            if ev["event"] == "checked" && ev["project"] == "p" {
                return;
            }
            assert!(Instant::now() < deadline, "no checked event");
        }
    };
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    wait_checked(&mut sub);
    s.conn.sync();
    wait_checked(&mut sub);
}

#[test]
fn bad_requests_fail_without_closing_the_connection() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.conn.send(json!({"op": "nope"}));
    assert_eq!(s.conn.recv()["ok"], false);
    s.conn.writer.write_all(b"not json\n").unwrap();
    assert_eq!(s.conn.recv()["ok"], false);
    let r = s.conn.call(json!({"op": "list", "project": "unknown"}));
    assert_eq!(r["ok"], true, "{r}");
    assert_eq!(r["cards"], json!([]));
}

#[test]
fn responses_return_within_100_microseconds() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = (1..=200).map(|n| issue(n, "OPEN", T1)).collect());
    s.conn.sync();
    s.conn.wait_until("200 cards", |r| r["cards"].as_array().unwrap().len() == 200);
    let mut times: Vec<Duration> = (0..200)
        .map(|_| {
            let t = Instant::now();
            s.conn.call(json!({"op": "sync", "project": "p"}));
            t.elapsed()
        })
        .collect();
    times.sort();
    let median = times[times.len() / 2];
    assert!(median < Duration::from_micros(100), "median sync response {median:?}");
}

// ---------- レビュー指摘（F-001〜F-007）の回帰テスト ----------

#[test]
fn first_sync_reads_every_page() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = (1..=150).map(|n| issue(n, "OPEN", T1)).collect();
        f.prs = (1001..=1120).map(|n| pr(n, "OPEN", false, Value::Null, "", &[], T1)).collect();
    });
    s.conn.sync();
    let r = s.conn.wait_until("270 cards", |r| r["cards"].as_array().unwrap().len() == 270);
    assert!(card(&r, 150).is_some() && card(&r, 1120).is_some(), "{}", numbers(&r).len());
}

#[test]
fn later_sync_reads_every_page_of_changes() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = (1..=150).map(|n| issue(n, "OPEN", T1)).collect();
        f.prs = (1001..=1120).map(|n| pr(n, "OPEN", false, Value::Null, "", &[], T1)).collect();
    });
    s.conn.sync();
    s.conn.wait_until("270 cards", |r| r["cards"].as_array().unwrap().len() == 270);
    // 2ページ目（101件目以降）で閉じた Issue とマージされた PR。
    s.gh.with(|f| {
        f.issues = (1..=150).map(|n| issue(n, if n == 150 { "CLOSED" } else { "OPEN" }, T2)).collect();
        f.prs = (1001..=1120)
            .map(|n| pr(n, if n == 1120 { "MERGED" } else { "OPEN" }, false, Value::Null, "", &[], T2))
            .collect();
    });
    s.gh.touch();
    s.conn.sync();
    let r = s.conn.wait_until("268 cards", |r| r["cards"].as_array().unwrap().len() == 268);
    assert!(card(&r, 150).is_none() && card(&r, 1120).is_none());
}

#[test]
fn another_account_is_tried_when_the_remembered_one_is_revoked() {
    let mut s = setup(&[("work", "tok-work"), ("home", "tok-home")], &["tok-work", "tok-home"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card via work", |r| card(r, 1).is_some());
    s.gh.with(|f| {
        f.revoked = vec!["tok-work".into()];
        f.issues = vec![issue(1, "OPEN", T1), issue(2, "OPEN", T2)];
    });
    s.gh.touch();
    s.conn.sync();
    let r = s.conn.wait_until("card via home", |r| card(r, 2).is_some());
    assert!(r["banner"].is_null(), "{r}");
}

#[test]
fn links_to_other_repos_do_not_hide_issues() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(42, "OPEN", T1)];
        let mut p = pr(10, "OPEN", false, Value::Null, "", &[], T1);
        p["closingIssuesReferences"] = json!({"nodes": [{"number": 42, "repository": {"nameWithOwner": "other/repo"}}]});
        f.prs = vec![p];
    });
    s.conn.sync();
    let r = s.conn.wait_until("cards", |r| card(r, 10).is_some());
    assert_eq!(numbers(&r), vec![10, 42], "{r}");
    assert_eq!(card(&r, 10).unwrap()["issues"], json!([]));
}

#[test]
fn graphql_errors_keep_the_previous_cards() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.prs = vec![pr(10, "OPEN", false, json!("APPROVED"), "", &[], T1)]);
    s.conn.sync();
    s.conn.wait_until("approved", |r| card(r, 10).map(|c| c["column"] == "approved").unwrap_or(false));
    s.gh.with(|f| {
        f.gql_errors = true;
        f.prs = vec![pr(10, "OPEN", false, json!("APPROVED"), "", &[], T2)];
    });
    s.gh.touch();
    s.conn.sync();
    let r = s.conn.wait_until("failure banner", |r| r["banner"].is_string());
    assert_eq!(card(&r, 10).unwrap()["column"], "approved", "{r}");
    // 直ったら、次の確認で取り直す（ETag を進めていないので 304 にならない）。
    s.gh.with(|f| f.gql_errors = false);
    s.conn.sync();
    let r = s.conn.wait_until("banner cleared", |r| r["banner"].is_null());
    assert_eq!(card(&r, 10).unwrap()["column"], "approved", "{r}");
}

#[test]
fn rest_failures_show_a_banner_and_keep_cards() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());
    s.gh.with(|f| f.rest_status = Some(503));
    s.conn.sync();
    let r = s.conn.wait_until("failure banner", |r| r["banner"].is_string());
    assert!(r["banner"].as_str().unwrap().contains("503"), "{r}");
    assert_eq!(numbers(&r), vec![1]);
}

#[test]
fn banners_follow_the_language_amux_sends() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    let mut sub = s.server.connect();
    sub.send(json!({"op": "subscribe", "language": "en"}));
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());
    s.gh.with(|f| f.rest_status = Some(503));
    s.conn.sync();
    let r = s.conn.wait_until("english banner", |r| r["banner"].is_string());
    let banner = r["banner"].as_str().unwrap();
    assert!(banner.contains("Could not fetch from GitHub"), "{banner}");

    let r = s.conn.call(json!({"op": "set_language", "language": "ja"}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.list();
    let banner = r["banner"].as_str().unwrap();
    assert!(banner.contains("GitHub から取れませんでした"), "{banner}");
}

#[test]
fn changed_origin_is_picked_up_on_set_projects() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());
    let project = s.dir.join("project");
    let out = Command::new("git")
        .args(["remote", "set-url", "origin", "git@github.com:o/s.git"])
        .current_dir(&project)
        .output()
        .unwrap();
    assert!(out.status.success());
    let r = s.conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    assert_eq!(r["ok"], true, "{r}");
    let deadline = Instant::now() + Duration::from_secs(5);
    while !s.gh.with(|f| f.rest_paths.iter().any(|p| p.starts_with("/repos/o/s/"))) {
        assert!(Instant::now() < deadline, "new origin was never checked");
        s.conn.sync();
        thread::sleep(Duration::from_millis(20));
    }
}

#[test]
fn subscribers_hear_about_a_new_project_on_a_cached_repo() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());
    let mut sub = s.server.connect();
    sub.send(json!({"op": "subscribe"}));
    let project = s.dir.join("project");
    let r = s.conn.call(json!({"op": "set_projects", "projects": [
        {"id": "p", "dir": project}, {"id": "q", "dir": project}]}));
    assert_eq!(r["ok"], true, "{r}");
    loop {
        let ev = sub.recv();
        if ev["project"] == "q" && card(&ev, 1).is_some() {
            break;
        }
    }
}

fn median_list_time(conn: &mut Conn) -> Duration {
    let mut times: Vec<Duration> = (0..200)
        .map(|_| {
            let t = Instant::now();
            conn.call_raw(json!({"op": "list", "project": "p"}));
            t.elapsed()
        })
        .collect();
    times.sort();
    times[times.len() / 2]
}

#[test]
fn list_returns_within_100_microseconds_even_while_syncing() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = (1..=200).map(|n| issue(n, "OPEN", T1)).collect());
    s.conn.sync();
    s.conn.wait_until("200 cards", |r| r["cards"].as_array().unwrap().len() == 200);
    let median = median_list_time(&mut s.conn);
    assert!(median < Duration::from_micros(100), "median list response {median:?}");

    // 別の接続で取り直しを続けさせながら測る。
    let stop = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let mut other = s.server.connect();
    let fake = s.gh.state.clone();
    let stop2 = stop.clone();
    let hammer = thread::spawn(move || {
        while !stop2.load(Ordering::SeqCst) {
            fake.lock().unwrap().etag += 1;
            other.call(json!({"op": "sync", "project": "p"}));
            thread::sleep(Duration::from_millis(2));
        }
    });
    let median = median_list_time(&mut s.conn);
    stop.store(true, Ordering::SeqCst);
    hammer.join().unwrap();
    assert!(median < Duration::from_micros(100), "median list response while syncing {median:?}");
}

#[test]
fn default_state_dir_is_private_and_pr_bodies_are_not_stored() {
    let dir = temp_dir();
    let state = dir.join(".local/state/amux");
    std::fs::create_dir_all(&state).unwrap();
    std::fs::set_permissions(&state, std::fs::Permissions::from_mode(0o755)).unwrap();
    let gh = GitHub::start(&["tok"]);
    let gh_bin = fake_gh(&dir, &[("me", "tok")]);
    let server = Server::start_with(&dir, &gh.url, &gh_bin, true);
    let mut conn = server.connect();
    let project = project_dir(&dir);
    conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    gh.with(|f| f.prs = vec![pr(10, "OPEN", false, Value::Null, "SECRET-BODY\nRefs #2\n", &[], T1)]);
    conn.sync();
    conn.wait_until("card", |r| card(r, 10).is_some());

    let mode = std::fs::metadata(&state).unwrap().permissions().mode() & 0o777;
    assert_eq!(mode, 0o700, "state dir mode {mode:o}");

    let read_db = || {
        ["github.db", "github.db-wal"]
            .iter()
            .filter_map(|name| std::fs::read(state.join(name)).ok())
            .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
            .collect::<String>()
    };
    let deadline = Instant::now() + Duration::from_secs(5);
    while !read_db().contains("pr 10") {
        assert!(Instant::now() < deadline, "PR was never saved");
        thread::sleep(Duration::from_millis(20));
    }
    assert!(!read_db().contains("SECRET-BODY"), "PR body must not be stored");
}

#[test]
fn merge_shows_busy_until_github_answers_then_refetches_the_card() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.prs = vec![pr(10, "OPEN", false, json!("APPROVED"), "", &[], T1)];
        f.mutation_delay_ms = 500;
    });
    s.conn.sync();
    s.conn.wait_until("approved", |r| card(r, 10).map(|c| c["column"] == "approved").unwrap_or(false));

    let start = Instant::now();
    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 10, "action": "merge"}));
    assert_eq!(r["ok"], true, "{r}");
    assert!(start.elapsed() < Duration::from_millis(100), "action must not wait for GitHub");
    let r = s.conn.list();
    let c = card(&r, 10).expect("card stays while merging");
    assert_eq!(c["pending"], "merge", "{r}");
    assert_eq!(c["column"], "approved", "the card does not move before GitHub answers: {r}");

    s.gh.with(|f| f.prs = vec![pr(10, "MERGED", false, json!("APPROVED"), "", &[], T2)]);
    s.gh.touch();
    s.conn.wait_until("merged card gone", |r| card(r, 10).is_none());
    assert_eq!(s.gh.with(|f| f.mutations.len()), 1);
}

#[test]
fn failed_action_shows_the_reason_until_the_next_action() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.prs = vec![pr(10, "OPEN", false, Value::Null, "", &[], T1)];
        f.mutation_error = Some("Pull request is not mergeable".to_string());
    });
    s.conn.sync();
    s.conn.wait_until("review", |r| card(r, 10).is_some());

    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 10, "action": "merge"}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.wait_until("failed", |r| card(r, 10).map(|c| !c["failed"].is_null()).unwrap_or(false));
    let c = card(&r, 10).unwrap();
    assert!(c["failed"].as_str().unwrap().contains("not mergeable"), "{r}");
    assert!(c["pending"].is_null(), "{r}");

    s.gh.with(|f| f.mutation_error = None);
    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 10, "action": "approve"}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.list();
    assert!(card(&r, 10).unwrap()["failed"].is_null(), "the next action clears the failure: {r}");
}

#[test]
fn action_is_sent_again_when_github_drops_the_connection() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1)];
        f.mutation_drops = 2;
    });
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 1).is_some());

    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 1, "action": "close"}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.wait_until("close finished", |r| card(r, 1).map(|c| c["pending"].is_null()).unwrap_or(true));
    assert!(card(&r, 1).map(|c| c["failed"].is_null()).unwrap_or(true), "the third try succeeds: {r}");
    assert_eq!(s.gh.with(|f| f.mutations.len()), 3);
}

#[test]
fn action_fails_after_three_dropped_connections() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.prs = vec![pr(10, "OPEN", false, Value::Null, "", &[], T1)];
        f.mutation_drops = 3;
    });
    s.conn.sync();
    s.conn.wait_until("card", |r| card(r, 10).is_some());

    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 10, "action": "merge"}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.wait_until("failed", |r| card(r, 10).map(|c| !c["failed"].is_null()).unwrap_or(false));
    assert!(card(&r, 10).unwrap()["failed"].as_str().unwrap().contains("GitHub に届きません"), "{r}");
    assert_eq!(s.gh.with(|f| f.mutations.len()), 3);
}

#[test]
fn close_and_approve_reach_github() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1)];
        f.prs = vec![pr(10, "OPEN", false, Value::Null, "", &[], T1)];
    });
    s.conn.sync();
    s.conn.wait_until("2 cards", |r| r["cards"].as_array().unwrap().len() == 2);
    for (number, action) in [(10, "approve"), (1, "close")] {
        let r = s.conn.call(json!({"op": "action", "project": "p", "number": number, "action": action}));
        assert_eq!(r["ok"], true, "{r}");
    }
    let deadline = Instant::now() + Duration::from_secs(5);
    while s.gh.with(|f| f.mutations.len()) < 2 {
        assert!(Instant::now() < deadline, "mutations did not reach GitHub");
        thread::sleep(Duration::from_millis(20));
    }
    let r = s.conn.call(json!({"op": "action", "project": "p", "number": 10, "action": "explode"}));
    assert_eq!(r["ok"], false, "unknown actions are refused: {r}");
}

#[test]
fn a_subscribed_connection_still_takes_requests() {
    let dir = temp_dir();
    let gh = GitHub::start(&["tok"]);
    let gh_bin = fake_gh(&dir, &[("me", "tok")]);
    let server = Server::start(&dir, &gh.url, &gh_bin);
    gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);

    // amux subscribes first and then sends its projects on the same connection.
    let mut sub = server.connect();
    sub.send(json!({"op": "subscribe"}));
    sub.send(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project_dir(&dir)}]}));
    sub.send(json!({"op": "sync", "project": "p"}));
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let ev = sub.recv();
        if ev["event"] == "cards" && ev["project"] == "p" && card(&ev, 1).is_some() {
            break;
        }
        assert!(Instant::now() < deadline, "no cards after set_projects on the subscribed connection");
    }
}

// ---------- カードの情報（#30） ----------

fn with_people(mut v: Value, labels: &[&str], assignees: &[&str]) -> Value {
    v["labels"] = json!({"nodes": labels.iter().map(|n| json!({"name": n})).collect::<Vec<_>>()});
    v["assignees"] = json!({"nodes": assignees.iter().map(|n| json!({"login": n})).collect::<Vec<_>>()});
    v
}

fn with_ci(mut v: Value, ci: Option<&str>, mergeable: &str) -> Value {
    v["ci"] = ci.map(|s| json!(s)).unwrap_or(Value::Null);
    v["mergeable"] = json!(mergeable);
    v
}

#[test]
fn cards_carry_labels_assignees_and_reviewers() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![with_people(issue(1, "OPEN", T1), &["bug", "ui"], &["me"])];
        let mut p = with_people(pr(10, "OPEN", false, Value::Null, "", &[], T1), &["enhancement"], &["me"]);
        p["reviewRequests"] = json!({"nodes": [{"requestedReviewer": {"login": "alice"}}]});
        p["latestReviews"] = json!({"nodes": [{"author": {"login": "bob"}}]});
        f.prs = vec![p];
    });
    s.conn.sync();
    let r = s.conn.wait_until("2 cards", |r| r["cards"].as_array().unwrap().len() == 2);
    let i = card(&r, 1).unwrap();
    assert_eq!(i["labels"], json!(["bug", "ui"]), "{r}");
    assert_eq!(i["assignees"], json!(["me"]), "{r}");
    let p = card(&r, 10).unwrap();
    assert_eq!(p["labels"], json!(["enhancement"]), "{r}");
    assert_eq!(p["reviewers"], json!(["alice", "bob"]), "{r}");
}

#[test]
fn ci_and_conflict_change_without_any_issue_or_pr_update() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.prs = vec![with_ci(pr(10, "OPEN", false, Value::Null, "", &[], T1), Some("PENDING"), "UNKNOWN")]);
    s.conn.sync();
    let r = s.conn.wait_until("pending CI", |r| card(r, 10).map_or(false, |c| c["ci"] == "pending"));
    assert_eq!(card(&r, 10).unwrap()["conflict"], "unknown", "{r}");

    // CI が終わっても PR の更新日時と ETag は変わらない。
    s.gh.with(|f| f.prs = vec![with_ci(pr(10, "OPEN", false, Value::Null, "", &[], T1), Some("FAILURE"), "CONFLICTING")]);
    s.conn.sync();
    let r = s.conn.wait_until("failed CI", |r| card(r, 10).map_or(false, |c| c["ci"] == "failure"));
    assert_eq!(card(&r, 10).unwrap()["conflict"], "conflict", "{r}");

    s.gh.with(|f| f.prs = vec![with_ci(pr(10, "OPEN", false, Value::Null, "", &[], T1), Some("SUCCESS"), "MERGEABLE")]);
    s.conn.sync();
    let r = s.conn.wait_until("passed CI", |r| card(r, 10).map_or(false, |c| c["ci"] == "success"));
    assert_eq!(card(&r, 10).unwrap()["conflict"], "none", "{r}");
}

#[test]
fn ci_is_read_one_query_per_hundred_open_prs() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.prs = (1..=150).map(|n| with_ci(pr(n, "OPEN", false, Value::Null, "", &[], T1), Some("SUCCESS"), "MERGEABLE")).collect();
    });
    s.conn.sync();
    s.conn.wait_until("150 cards with CI", |r| {
        let cards = r["cards"].as_array().unwrap();
        cards.len() == 150 && cards.iter().all(|c| c["ci"] == "success")
    });
    let before = s.gh.with(|f| f.ci_calls);
    s.conn.sync();
    let deadline = Instant::now() + Duration::from_secs(5);
    while s.gh.with(|f| f.ci_calls) < before + 2 {
        assert!(Instant::now() < deadline, "CI was not read on the second sync");
        thread::sleep(Duration::from_millis(20));
    }
    thread::sleep(Duration::from_millis(200));
    assert_eq!(s.gh.with(|f| f.ci_calls), before + 2, "150 open PRs take exactly 2 queries per sync, never one per PR");
}

#[test]
fn repos_without_open_prs_do_not_query_ci() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("issue card", |r| card(r, 1).is_some());
    s.conn.sync();
    thread::sleep(Duration::from_millis(300));
    assert_eq!(s.gh.with(|f| f.ci_calls), 0);
}

#[test]
fn task_states_follow_github() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![issue(1, "OPEN", T1)];
        f.prs = vec![
            with_ci(pr(10, "OPEN", true, Value::Null, "", &[], T1), Some("SUCCESS"), "MERGEABLE"),
            with_ci(pr(11, "OPEN", false, Value::Null, "", &[], T1), Some("SUCCESS"), "MERGEABLE"),
            with_ci(pr(12, "OPEN", false, json!("CHANGES_REQUESTED"), "", &[], T1), Some("SUCCESS"), "MERGEABLE"),
            with_ci(pr(13, "OPEN", false, Value::Null, "", &[], T1), Some("FAILURE"), "MERGEABLE"),
            with_ci(pr(14, "OPEN", false, json!("APPROVED"), "", &[], T1), Some("SUCCESS"), "MERGEABLE"),
            with_ci(pr(15, "OPEN", false, json!("APPROVED"), "", &[], T1), Some("SUCCESS"), "CONFLICTING"),
            with_ci(pr(16, "OPEN", false, json!("APPROVED"), "", &[], T1), Some("ERROR"), "MERGEABLE"),
        ];
    });
    s.conn.sync();
    let r = s.conn.wait_until("CI on every PR", |r| {
        let cards = r["cards"].as_array().unwrap();
        cards.len() == 8 && cards.iter().filter(|c| c["kind"] == "pr").all(|c| !c["ci"].is_null())
    });
    let state = |n| card(&r, n).unwrap()["state"].clone();
    assert_eq!(state(1), "todo", "{r}");
    assert_eq!(state(10), "todo", "draft PRs stay in implementation: {r}");
    assert_eq!(state(11), "review_waiting", "{r}");
    assert_eq!(state(12), "fix_waiting", "changes requested: {r}");
    assert_eq!(state(13), "fix_waiting", "CI failed while waiting for review: {r}");
    assert_eq!(state(14), "merge_waiting", "{r}");
    assert_eq!(state(15), "action_needed", "conflict after approval: {r}");
    assert_eq!(state(16), "action_needed", "CI error after approval: {r}");
}

#[test]
fn cards_saved_before_labels_existed_are_filled_in_after_an_update() {
    let s = setup(&[("me", "tok")], &["tok"]);
    let Setup { dir, gh, gh_bin, server, mut conn } = s;
    gh.with(|f| f.issues = vec![with_people(issue(1, "OPEN", T1), &["bug"], &["me"])]);
    conn.sync();
    conn.wait_until("labelled card", |r| card(r, 1).map_or(false, |c| c["labels"] == json!(["bug"])));
    drop(conn);
    drop(server);

    // 前の版の amux-github が保存した形にする（ラベル・担当・版の番号が無い）。
    let db = rusqlite::Connection::open(dir.join("github.db")).unwrap();
    let (repo, data): (String, String) = db.query_row("SELECT repo, data FROM repos", [], |r| Ok((r.get(0)?, r.get(1)?))).unwrap();
    let mut v: Value = serde_json::from_str(&data).unwrap();
    v.as_object_mut().unwrap().remove("version");
    for issue in v["issues"].as_object_mut().unwrap().values_mut() {
        let o = issue.as_object_mut().unwrap();
        o.remove("labels");
        o.remove("assignees");
    }
    db.execute("UPDATE repos SET data = ?1 WHERE repo = ?2", rusqlite::params![v.to_string(), repo]).unwrap();
    drop(db);

    // GitHub 側は何も変わっていない（ETag も同じ）。
    let server = Server::start(&dir, &gh.url, &gh_bin);
    let mut conn = server.connect();
    let r = conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": dir.join("project")}]}));
    assert_eq!(r["ok"], true, "{r}");
    conn.sync();
    let r = conn.wait_until("labels filled in", |r| card(r, 1).map_or(false, |c| c["labels"] == json!(["bug"])));
    assert_eq!(card(&r, 1).unwrap()["assignees"], json!(["me"]), "{r}");
}

#[test]
fn cards_say_which_repo_they_are_for() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    let r = s.conn.wait_until("the repo and a card", |r| {
        r["repo"] == "o/r" && card(r, 1).is_some()
    });
    assert_eq!(r["repo"], "o/r", "{r}");

    let mut sub = s.server.connect();
    sub.send(json!({"op": "subscribe"}));
    loop {
        let ev = sub.recv();
        if ev["project"] == "p" && card(&ev, 1).is_some() {
            assert_eq!(ev["event"], "cards", "{ev}");
            assert_eq!(ev["repo"], "o/r", "{ev}");
            break;
        }
    }

    let r = s.conn.call(json!({"op": "list", "project": "unknown"}));
    assert!(r["repo"].is_null(), "{r}");
}

#[test]
fn cards_say_whether_the_repo_has_been_read() {
    let mut s = setup(&[("me", "tok")], &[]);
    s.conn.sync();
    thread::sleep(Duration::from_millis(300));
    let r = s.conn.list();
    assert_eq!(r["loaded"], false, "nothing has been read from GitHub yet: {r}");
    assert_eq!(r["cards"], json!([]), "{r}");

    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    let r = s.conn.wait_until("card", |r| card(r, 1).is_some());
    assert_eq!(r["loaded"], true, "{r}");
}

// ---------- スケジュールの条件と自動レビューの判定（#33） ----------

fn by(mut v: Value, login: &str, association: &str) -> Value {
    v["author"] = json!({"login": login});
    v["authorAssociation"] = json!(association);
    v
}

// レビューした時点のコミットと、PR の今の先頭のコミット。
fn reviewed(mut v: Value, state: &str, body: &str, reviewed_oid: &str, head_oid: &str) -> Value {
    v["reviews"] = json!({"nodes": [{"state": state, "body": body, "submittedAt": T3, "commit": {"oid": reviewed_oid}}]});
    v["headRefOid"] = json!(head_oid);
    v
}

// 判定のあとに付いた、本文の空のコメントのレビュー（スレッドへの返信など）。
fn then_replied(mut v: Value) -> Value {
    let oid = v["headRefOid"].clone();
    v["reviews"]["nodes"].as_array_mut().unwrap().push(json!({"state": "COMMENTED", "body": "", "submittedAt": T3, "commit": {"oid": oid}}));
    v
}

#[test]
fn cards_tell_who_wrote_them_and_whether_to_trust_them() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![
            by(issue(1, "OPEN", T1), "me", "OWNER"),
            by(issue(2, "OPEN", T1), "friend", "COLLABORATOR"),
            by(issue(3, "OPEN", T1), "stranger", "NONE"),
        ];
    });
    s.conn.sync();
    let r = s.conn.wait_until("3 cards", |r| r["cards"].as_array().unwrap().len() == 3);
    assert_eq!(r["login"], "me", "the account the cards were read with: {r}");
    assert_eq!(card(&r, 1).unwrap()["author"], "me", "{r}");
    assert_eq!(card(&r, 1).unwrap()["author_trusted"], true, "{r}");
    assert_eq!(card(&r, 2).unwrap()["author_trusted"], true, "{r}");
    assert_eq!(card(&r, 3).unwrap()["author_trusted"], false, "{r}");
}

#[test]
fn the_verdict_line_of_the_latest_review_sets_the_task_state() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.prs = vec![
            reviewed(pr(10, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "直す所があります。\n\n判定: 修正待ち", "a", "a"),
            reviewed(pr(11, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: 判断待ち\n", "a", "a"),
            reviewed(pr(12, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "問題ありません。\n判定: マージ待ち", "a", "a"),
            reviewed(pr(13, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "感想だけ", "a", "a"),
            reviewed(pr(14, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: 修正待ち", "a", "b"),
            pr(15, "OPEN", false, Value::Null, "", &[], T3),
            then_replied(reviewed(pr(16, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: 修正待ち", "a", "a")),
            reviewed(pr(17, "OPEN", false, Value::Null, "", &[], T3), "CHANGES_REQUESTED", "", "a", "a"),
            reviewed(pr(18, "OPEN", false, Value::Null, "", &[], T3), "APPROVED", "", "a", "a"),
            with_ci(reviewed(pr(19, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: マージ待ち", "a", "a"), Some("FAILURE"), "MERGEABLE"),
            with_ci(reviewed(pr(20, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: マージ待ち", "a", "a"), Some("SUCCESS"), "CONFLICTING"),
            reviewed(pr(21, "OPEN", false, Value::Null, "", &[], T3), "COMMENTED", "判定: マージ待ち", "a", "b"),
        ];
    });
    s.conn.sync();
    let r = s.conn.wait_until("12 cards with CI", |r| {
        let cards = r["cards"].as_array().unwrap();
        cards.len() == 12 && !card(r, 19).unwrap()["ci"].is_null() && !card(r, 20).unwrap()["conflict"].is_null()
    });
    let state = |n| card(&r, n).unwrap()["state"].clone();
    assert_eq!(state(10), "fix_waiting", "{r}");
    assert_eq!(state(11), "decision", "{r}");
    assert_eq!(state(12), "merge_waiting", "{r}");
    assert_eq!(state(13), "decision", "a comment review without a verdict line asks a person: {r}");
    assert_eq!(state(14), "review_waiting", "a push after the review waits for the next review: {r}");
    assert_eq!(state(15), "review_waiting", "{r}");
    assert_eq!(state(16), "fix_waiting", "an empty reply after the verdict keeps it: {r}");
    assert_eq!(state(17), "fix_waiting", "{r}");
    assert_eq!(state(18), "merge_waiting", "{r}");
    assert_eq!(state(19), "fix_waiting", "a failed CI wins over the verdict: {r}");
    assert_eq!(state(20), "action_needed", "a conflict wins over マージ待ち: {r}");
    let column = |n| card(&r, n).unwrap()["column"].clone();
    assert_eq!(column(10), "review", "{r}");
    assert_eq!(column(12), "approved", "マージ待ち on the latest commit counts as approved without APPROVED: {r}");
    assert_eq!(column(21), "review", "a push after マージ待ち sends it back to review: {r}");
    assert_eq!(column(18), "approved", "{r}");
    assert_eq!(column(19), "review", "a failed CI keeps マージ待ち in review so it goes to the automatic fix: {r}");
}

#[test]
fn cards_carry_the_pr_head_and_the_issue_comment_count() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        let mut i = issue(1, "OPEN", T1);
        i["comments"] = json!({"totalCount": 3});
        f.issues = vec![i];
        let mut p = pr(10, "OPEN", false, Value::Null, "", &[], T1);
        p["headRefOid"] = json!("abc123");
        f.prs = vec![p];
    });
    s.conn.sync();
    let r = s.conn.wait_until("2 cards", |r| r["cards"].as_array().unwrap().len() == 2);
    assert_eq!(card(&r, 1).unwrap()["comments"], 3, "{r}");
    assert_eq!(card(&r, 10).unwrap()["head"], "abc123", "{r}");
}

// ---------- 同じ HOME の複数の amux サーバー（#55） ----------

fn wait_exit(child: &mut Child, what: &str) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while child.try_wait().unwrap().is_none() {
        assert!(Instant::now() < deadline, "{what}");
        thread::sleep(Duration::from_millis(20));
    }
}

fn still_running(child: &mut Child) -> bool {
    thread::sleep(Duration::from_millis(300));
    child.try_wait().unwrap().is_none()
}

#[test]
fn another_connection_leaving_keeps_our_projects() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("issue 1", |r| r["cards"].is_array() && card(r, 1).is_some());

    let mut other = s.server.connect();
    let r = other.call(json!({"op": "set_projects", "projects": []}));
    assert_eq!(r["ok"], true, "{r}");
    drop(other);

    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1), issue(2, "OPEN", T2)]);
    s.gh.touch();
    s.conn.sync();
    s.conn.wait_until("issue 2 after the other connection left", |r| {
        r["cards"].is_array() && card(r, 2).is_some()
    });
}

#[test]
fn a_project_held_by_two_connections_stays_when_one_leaves() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    let mut other = s.server.connect();
    let project = s.dir.join("project");
    let r = other.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    assert_eq!(r["ok"], true, "{r}");
    let r = s.conn.call(json!({"op": "set_projects", "projects": []}));
    assert_eq!(r["ok"], true, "{r}");

    s.gh.with(|f| f.issues = vec![issue(1, "OPEN", T1)]);
    s.conn.sync();
    s.conn.wait_until("issue 1 while the other connection holds p", |r| {
        r["cards"].is_array() && card(r, 1).is_some()
    });
}

#[test]
fn serve_ends_when_the_last_subscriber_leaves() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    let mut a = s.server.connect();
    a.send(json!({"op": "subscribe"}));
    let mut b = s.server.connect();
    b.send(json!({"op": "subscribe"}));

    drop(s.conn);
    assert!(still_running(&mut s.server.child), "a connection without subscribe ended it");
    drop(a);
    assert!(still_running(&mut s.server.child), "it ended while a subscriber remained");
    drop(b);
    wait_exit(&mut s.server.child, "it kept running after the last subscriber left");
}

#[test]
fn a_second_serve_leaves_the_first_one_listening() {
    let s = setup(&[("me", "tok")], &["tok"]);
    let mut second = Command::new(env!("CARGO_BIN_EXE_amux-github"))
        .arg("serve")
        .env("AMUX_GITHUB_SOCKET", &s.server.socket)
        .env("AMUX_GITHUB_DB", s.dir.join("github.db"))
        .spawn()
        .unwrap();
    let deadline = Instant::now() + Duration::from_secs(5);
    let status = loop {
        if let Some(status) = second.try_wait().unwrap() {
            break status;
        }
        if Instant::now() > deadline {
            let _ = second.kill();
            let _ = second.wait();
            panic!("the second serve kept running");
        }
        thread::sleep(Duration::from_millis(20));
    };
    assert!(!status.success());
    let mut c = s.server.connect();
    c.list();
}

fn issue_with_body(number: u64, body: &str) -> Value {
    let mut v = issue(number, "OPEN", T1);
    v["body"] = json!(body);
    v
}

#[test]
fn issue_due_date_comes_from_a_due_line_in_the_body() {
    let mut s = setup(&[("me", "tok")], &["tok"]);
    s.gh.with(|f| {
        f.issues = vec![
            issue_with_body(1, "説明\n期日: 2026-12-05\n"),
            issue_with_body(2, "Due: 2027-01-10"),
            issue_with_body(3, "期日：2026-12-24"),
            issue_with_body(4, "  due:2026-12-31  "),
            issue_with_body(5, "期日は 2026-12-05 ごろ"),
            issue_with_body(6, "期日: 2026-02-30"),
            issue_with_body(7, ""),
            issue(8, "OPEN", T1),
        ];
    });
    s.conn.sync();
    let r = s.conn.wait_until("8 cards", |r| r["cards"].as_array().unwrap().len() == 8);
    assert_eq!(card(&r, 1).unwrap()["due"], "2026-12-05", "{r}");
    assert_eq!(card(&r, 2).unwrap()["due"], "2027-01-10", "{r}");
    assert_eq!(card(&r, 3).unwrap()["due"], "2026-12-24", "full-width colon: {r}");
    assert_eq!(card(&r, 4).unwrap()["due"], "2026-12-31", "lower case, no space: {r}");
    for n in [5, 6, 7, 8] {
        assert!(card(&r, n).unwrap()["due"].is_null(), "#{n} has no due date: {r}");
    }
}

#[test]
fn issue_bodies_are_not_stored() {
    let dir = temp_dir();
    let state = dir.join(".local/state/amux");
    let gh = GitHub::start(&["tok"]);
    let gh_bin = fake_gh(&dir, &[("me", "tok")]);
    let server = Server::start_with(&dir, &gh.url, &gh_bin, true);
    let mut conn = server.connect();
    let project = project_dir(&dir);
    conn.call(json!({"op": "set_projects", "projects": [{"id": "p", "dir": project}]}));
    gh.with(|f| f.issues = vec![issue_with_body(1, "SECRET-ISSUE-BODY\n期日: 2026-12-05\n")]);
    conn.sync();
    conn.wait_until("card", |r| card(r, 1).is_some());

    let read_db = || {
        ["github.db", "github.db-wal"]
            .iter()
            .filter_map(|name| std::fs::read(state.join(name)).ok())
            .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
            .collect::<String>()
    };
    let deadline = Instant::now() + Duration::from_secs(5);
    while !read_db().contains("issue 1") {
        assert!(Instant::now() < deadline, "issue was never saved");
        thread::sleep(Duration::from_millis(20));
    }
    assert!(!read_db().contains("SECRET-ISSUE-BODY"), "issue body must not be stored");
}
