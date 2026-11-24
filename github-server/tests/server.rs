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
    tokens_seen: Vec<String>,
    mutations: Vec<String>,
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
            let path = request_line.split_whitespace().nth(1).unwrap_or("");
            if f.revoked.contains(&token) {
                (401, String::new(), r#"{"message":"Bad credentials"}"#.to_string())
            } else if !f.tokens.contains(&token) {
                (404, String::new(), r#"{"message":"Not Found"}"#.to_string())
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
                    (200, String::new(), r#"{"data":{}}"#.to_string())
                } else {
                    f.graphql_calls += 1;
                    let data = json!({"data": {"repository": {
                        "issues": {"nodes": f.issues},
                        "pullRequests": {"nodes": f.prs},
                    }}});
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
        "closingIssuesReferences": {"nodes": closes.iter().map(|n| json!({"number": n})).collect::<Vec<_>>()},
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
        let socket = dir.join("github.sock");
        let _ = std::fs::remove_file(&socket);
        let path = format!("{}:{}", gh_bin.display(), std::env::var("PATH").unwrap());
        let child = Command::new(env!("CARGO_BIN_EXE_amux-github"))
            .arg("serve")
            .env("AMUX_GITHUB_SOCKET", &socket)
            .env("AMUX_GITHUB_DB", dir.join("github.db"))
            .env("AMUX_GITHUB_API", api)
            .env("PATH", path)
            .spawn()
            .expect("spawn amux-github serve");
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
    assert_eq!(card(&r, 11).unwrap()["needs_fix"], false);
    assert_eq!(card(&r, 12).unwrap()["column"], "review");
    assert_eq!(card(&r, 12).unwrap()["needs_fix"], true);
    assert_eq!(card(&r, 13).unwrap()["column"], "approved");
    assert_eq!(card(&r, 13).unwrap()["kind"], "pr");
    assert!(r["banner"].is_null(), "{r}");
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
