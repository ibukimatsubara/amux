// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::process::{Child, Command, Output};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

const BIN: &str = env!("CARGO_BIN_EXE_amux-decide");
const SERVER_PID: u32 = 4242;
const SOCKET: &str = "/tmp/amux-test/named";

const FAKE_AMUX: &str = r#"#!/bin/sh
dir="$(dirname "$0")"
printf '%s\n' "$*" >> "$dir/calls.log"
if [ "$1" = "-S" ]; then shift 2; fi
if [ "$1" = "display" ]; then
    while read -r p pid; do
        if [ "$p" = "$4" ]; then echo "$p $pid"; exit 0; fi
    done < "$dir/panes"
    exit 1
fi
exit 0
"#;

struct Env {
    root: PathBuf,
    home: PathBuf,
    tmpdir: PathBuf,
    bin: PathBuf,
    port: u16,
}

impl Env {
    fn new(name: &str, hooks: &[String]) -> Env {
        let root = PathBuf::from(format!("/tmp/ad-{}-{}", name, std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let home = root.join("home");
        let tmpdir = root.join("t");
        let bin = root.join("bin");
        for d in [&home, &tmpdir, &bin] {
            std::fs::create_dir_all(d).unwrap();
        }
        let amux = bin.join("amux");
        std::fs::write(&amux, FAKE_AMUX).unwrap();
        std::fs::set_permissions(&amux, std::fs::Permissions::from_mode(0o755)).unwrap();
        let port = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
        let config = home.join(".config/amux");
        std::fs::create_dir_all(&config).unwrap();
        let settings = json!({"decide": {"listen": format!("127.0.0.1:{port}"), "hooks": hooks}});
        std::fs::write(config.join("settings.json"), settings.to_string()).unwrap();
        std::fs::write(bin.join("panes"), "").unwrap();
        Env { root, home, tmpdir, bin, port }
    }

    fn set_panes(&self, panes: &[&str]) {
        let lines: Vec<String> = panes.iter().map(|p| format!("{p} {SERVER_PID}\n")).collect();
        std::fs::write(self.bin.join("panes"), lines.concat()).unwrap();
    }

    fn set_panes_of_another_server(&self, panes: &[&str]) {
        let lines: Vec<String> = panes.iter().map(|p| format!("{p} {}\n", SERVER_PID + 1)).collect();
        std::fs::write(self.bin.join("panes"), lines.concat()).unwrap();
    }

    fn calls(&self) -> String {
        std::fs::read_to_string(self.bin.join("calls.log")).unwrap_or_default()
    }

    fn socket(&self) -> PathBuf {
        let uid = unsafe { libc::getuid() };
        self.tmpdir.join(format!("amux-{uid}")).join("decide.sock")
    }

    fn db(&self) -> PathBuf {
        self.home.join(".local/state/amux/decide.db")
    }

    fn command(&self) -> Command {
        let path = format!("{}:{}", self.bin.display(), std::env::var("PATH").unwrap());
        let mut c = Command::new(BIN);
        c.env("HOME", &self.home)
            .env("TMUX_TMPDIR", &self.tmpdir)
            .env("PATH", path)
            .env_remove("TMUX_PANE")
            .env_remove("AMUX")
            .env_remove("AMUX_PANE");
        c
    }

    fn start(&self) -> Server {
        let child = self.command().arg("serve").spawn().expect("spawn amux-decide serve");
        let deadline = Instant::now() + Duration::from_secs(5);
        while UnixStream::connect(self.socket()).is_err()
            || TcpStream::connect(("127.0.0.1", self.port)).is_err()
        {
            assert!(Instant::now() < deadline, "server did not listen");
            thread::sleep(Duration::from_millis(10));
        }
        Server { child }
    }

    fn ask(&self, pane: &str, args: &[&str]) -> Output {
        let mut c = self.command();
        c.env("AMUX_PANE", pane)
            .env("AMUX", format!("{SOCKET},{SERVER_PID},0"))
            .arg("ask")
            .args(args);
        c.output().unwrap()
    }

    fn ask_id(&self, pane: &str, args: &[&str]) -> i64 {
        let out = self.ask(pane, args);
        assert!(out.status.success(), "ask failed: {}", String::from_utf8_lossy(&out.stderr));
        let v: Value = serde_json::from_slice(&out.stdout).expect("ask prints JSON");
        v["id"].as_i64().expect("ask prints an id")
    }

    fn http(&self, method: &str, path: &str, body: Option<&Value>) -> (u16, String) {
        let host = format!("127.0.0.1:{}", self.port);
        self.http_raw(method, path, &host, body.map(|b| ("application/json", b.to_string())))
    }

    fn http_raw(&self, method: &str, path: &str, host: &str, body: Option<(&str, String)>) -> (u16, String) {
        let mut s = TcpStream::connect(("127.0.0.1", self.port)).unwrap();
        s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
        let mut req = format!("{method} {path} HTTP/1.1\r\nHost: {host}\r\nConnection: close\r\n");
        match body {
            Some((ct, b)) => req.push_str(&format!("Content-Type: {ct}\r\nContent-Length: {}\r\n\r\n{b}", b.len())),
            None => req.push_str("\r\n"),
        }
        s.write_all(req.as_bytes()).unwrap();
        let mut resp = String::new();
        s.read_to_string(&mut resp).unwrap();
        let status = resp.split(' ').nth(1).unwrap().parse().unwrap();
        let body = resp.split_once("\r\n\r\n").map(|x| x.1.to_string()).unwrap_or_default();
        (status, body)
    }

    fn decisions(&self) -> Vec<Value> {
        let (status, body) = self.http("GET", "/api/decisions", None);
        assert_eq!(status, 200);
        let v: Value = serde_json::from_str(&body).unwrap();
        v.as_array().expect("decisions is an array").clone()
    }

    fn decision(&self, id: i64) -> Value {
        self.decisions().into_iter().find(|d| d["id"] == id).expect("decision listed")
    }
}

impl Drop for Env {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.root);
    }
}

struct Server {
    child: Child,
}

impl Server {
    fn stop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        self.stop();
    }
}

fn wait_until(what: &str, mut f: impl FnMut() -> bool) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while !f() {
        assert!(Instant::now() < deadline, "timed out waiting: {what}");
        thread::sleep(Duration::from_millis(20));
    }
}

const CARD: &[&str] = &[
    "--question", "どちらの案で進める？",
    "--context", "Issue #12 の実装中。DB の置き場で迷っている",
    "--option", "A案",
    "--option", "B案",
    "--recommended", "B案",
];

#[test]
fn ask_returns_an_id_and_the_card_waits_for_ai() {
    let env = Env::new("ask", &[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let d = env.decision(id);
    assert_eq!(d["state"], "ai");
    assert_eq!(d["pane"], "%12");
    assert_eq!(d["question"], "どちらの案で進める？");
    assert_eq!(d["options"], json!(["A案", "B案"]));
    assert_eq!(d["recommended"], "B案");
}

#[test]
fn ask_without_a_pane_is_refused() {
    let env = Env::new("nopane", &[]);
    let _server = env.start();
    let out = env.command().arg("ask").args(CARD).output().unwrap();
    assert!(!out.status.success(), "ask outside a pane must fail");
    assert!(env.decisions().is_empty());
}

#[test]
fn first_answer_wins_and_later_ones_get_409() {
    let env = Env::new("first", &[]);
    env.set_panes(&["%12"]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let path = format!("/api/decisions/{id}/answer");
    let (status, _) = env.http("POST", &path, Some(&json!({"option": "B案", "comment": "DB は分ける", "by": "muse"})));
    assert_eq!(status, 200);
    let (status, _) = env.http("POST", &path, Some(&json!({"option": "A案", "by": "human"})));
    assert_eq!(status, 409);
    let d = env.decision(id);
    assert_eq!(d["state"], "answered");
    assert_eq!(d["answer"], "B案");
    assert_eq!(d["answered_by"], "muse");
}

#[test]
fn an_option_not_on_the_card_is_refused() {
    let env = Env::new("badopt", &[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let (status, _) = env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "C案", "by": "human"})));
    assert_eq!(status, 400);
    assert_eq!(env.decision(id)["state"], "ai");
}

#[test]
fn an_answerer_other_than_human_muse_or_grok_is_refused() {
    let env = Env::new("badby", &[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let (status, _) = env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": "someone"})));
    assert_eq!(status, 400);
    assert_eq!(env.decision(id)["state"], "ai");
    for by in ["human", "muse", "grok"] {
        let id = env.ask_id("%12", CARD);
        let (status, _) = env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": by})));
        assert_eq!(status, 200, "{by} is one of the answerers");
    }
}

#[test]
fn muse_hands_a_card_to_the_human_and_it_lists_first() {
    let env = Env::new("human", &[]);
    let _server = env.start();
    let first = env.ask_id("%12", CARD);
    let second = env.ask_id("%13", CARD);
    let (status, _) = env.http("POST", &format!("/api/decisions/{second}/human"), Some(&json!({})));
    assert_eq!(status, 200);
    let list = env.decisions();
    assert_eq!(list[0]["id"], second);
    assert_eq!(list[0]["state"], "human");
    assert_eq!(list[1]["id"], first);
    assert_eq!(list[1]["state"], "ai");
}

#[test]
fn an_answered_card_cannot_be_handed_back_to_the_human() {
    let env = Env::new("late-human", &[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": "human"})));
    let (status, _) = env.http("POST", &format!("/api/decisions/{id}/human"), Some(&json!({})));
    assert_eq!(status, 409);
    let d = env.decision(id);
    assert_eq!(d["state"], "answered");
    assert_eq!(d["answer"], "A案");
}

#[test]
fn the_answer_is_typed_into_the_pane_that_asked() {
    let env = Env::new("deliver", &[]);
    env.set_panes(&["%12"]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "B案", "comment": "DB は分ける", "by": "human"})));
    wait_until("delivered_at is set", || !env.decision(id)["delivered_at"].is_null());
    let calls = env.calls();
    assert!(
        calls.contains(&format!("-S {SOCKET} send-keys -t %12 -l 判断 #{id}: B案（human）。コメント: DB は分ける")),
        "answer text sent literally: {calls}"
    );
    assert!(calls.contains(&format!("-S {SOCKET} send-keys -t %12 Enter")), "Enter sent separately: {calls}");
    assert!(calls.contains(&format!("-S {SOCKET} display")), "the asker's amux server is looked up: {calls}");
}

#[test]
fn an_answer_for_a_closed_pane_is_kept_undelivered() {
    let env = Env::new("closed", &[]);
    env.set_panes(&[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": "human"})));
    wait_until("pane was looked up", || env.calls().contains("display"));
    thread::sleep(Duration::from_millis(200));
    assert!(!env.calls().contains("send-keys"), "nothing typed into a closed pane: {}", env.calls());
    let d = env.decision(id);
    assert_eq!(d["state"], "answered");
    assert!(d["delivered_at"].is_null());
}

#[test]
fn an_answer_is_not_typed_into_a_pane_of_a_restarted_amux() {
    let env = Env::new("reused", &[]);
    env.set_panes_of_another_server(&["%12"]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": "human"})));
    wait_until("pane was looked up", || env.calls().contains("display"));
    thread::sleep(Duration::from_millis(200));
    assert!(!env.calls().contains("send-keys"), "the same pane id on another amux server is not the asker: {}", env.calls());
    assert!(env.decision(id)["delivered_at"].is_null());
}

#[test]
fn a_comment_with_line_breaks_is_typed_as_one_line() {
    let env = Env::new("lines", &[]);
    env.set_panes(&["%12"]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "comment": "一行目\n二行目", "by": "human"})));
    wait_until("delivered_at is set", || !env.decision(id)["delivered_at"].is_null());
    let calls = env.calls();
    assert!(calls.contains("コメント: 一行目 二行目"), "line breaks become spaces: {calls}");
}

#[test]
fn an_option_with_a_line_break_is_typed_as_one_line() {
    let env = Env::new("optlines", &[]);
    env.set_panes(&["%12"]);
    let _server = env.start();
    let id = env.ask_id("%12", &["--question", "どれ？", "--context", "改行つきの選択肢", "--option", "A案\n理由", "--option", "B案"]);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案\n理由", "by": "human"})));
    wait_until("delivered_at is set", || !env.decision(id)["delivered_at"].is_null());
    let calls = env.calls();
    assert!(calls.contains(&format!("判断 #{id}: A案 理由（human）")), "line breaks become spaces: {calls}");
}

#[test]
fn restart_keeps_cards_and_delivers_only_what_was_not_delivered() {
    let env = Env::new("restart", &[]);
    env.set_panes(&[]);
    let mut server = env.start();
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/answer"), Some(&json!({"option": "A案", "by": "human"})));
    wait_until("pane was looked up", || env.calls().contains("display"));
    server.stop();
    assert!(env.db().exists(), "decide.db is written");

    env.set_panes(&["%12"]);
    let mut server = env.start();
    wait_until("delivered after restart", || env.calls().contains("send-keys -t %12 -l"));
    wait_until("delivered_at is set", || !env.decision(id)["delivered_at"].is_null());
    server.stop();

    let sent = env.calls().matches("send-keys -t %12 -l").count();
    let _server = env.start();
    thread::sleep(Duration::from_millis(300));
    assert_eq!(env.calls().matches("send-keys -t %12 -l").count(), sent, "not delivered twice");
}

// A hook URL that takes one POST and hands its body over.
fn hook_receiver() -> (String, mpsc::Receiver<String>) {
    let hook = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://127.0.0.1:{}/hook", hook.local_addr().unwrap().port());
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let (s, _) = hook.accept().unwrap();
        let mut reader = BufReader::new(s.try_clone().unwrap());
        let mut len = 0;
        loop {
            let mut line = String::new();
            reader.read_line(&mut line).unwrap();
            if let Some(v) = line.to_ascii_lowercase().strip_prefix("content-length:") {
                len = v.trim().parse().unwrap();
            }
            if line == "\r\n" {
                break;
            }
        }
        let mut body = vec![0; len];
        reader.read_exact(&mut body).unwrap();
        (&s).write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n").unwrap();
        tx.send(String::from_utf8(body).unwrap()).unwrap();
    });
    (url, rx)
}

#[test]
fn a_new_card_is_posted_to_the_hooks() {
    let (url, rx) = hook_receiver();
    let env = Env::new("hook", &[url]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let body: Value = serde_json::from_str(&rx.recv_timeout(Duration::from_secs(5)).expect("hook called")).unwrap();
    assert_eq!(body["event"], "decision");
    assert_eq!(body["id"], id);
    assert_eq!(body["question"], "どちらの案で進める？");
    assert_eq!(body["url"], format!("http://127.0.0.1:{}/api/decisions/{id}", env.port));
}

#[test]
fn a_notify_from_amux_is_posted_to_the_hooks_as_it_is() {
    let (url, rx) = hook_receiver();
    let env = Env::new("notify", &[url]);
    let _server = env.start();
    let event = json!({
        "event": "session_needs_confirmation",
        "session": {"id": "@3", "ai": {"state": "needs_confirmation", "session_id": "@3"}}
    });
    let mut s = UnixStream::connect(env.socket()).unwrap();
    writeln!(s, "{}", json!({"op": "notify", "body": event})).unwrap();
    drop(s);
    let body: Value = serde_json::from_str(&rx.recv_timeout(Duration::from_secs(5)).expect("hook called")).unwrap();
    assert_eq!(body, event);
    assert!(env.decisions().is_empty(), "a notify does not make a card");
}

#[test]
fn a_hook_that_never_answers_does_not_hold_back_the_others() {
    let stuck = TcpListener::bind("127.0.0.1:0").unwrap();
    let stuck_url = format!("http://127.0.0.1:{}/hook", stuck.local_addr().unwrap().port());
    thread::spawn(move || {
        let (s, _) = stuck.accept().unwrap();
        thread::sleep(Duration::from_secs(30));
        drop(s);
    });
    let ok = TcpListener::bind("127.0.0.1:0").unwrap();
    let ok_url = format!("http://127.0.0.1:{}/hook", ok.local_addr().unwrap().port());
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let (s, _) = ok.accept().unwrap();
        tx.send(()).unwrap();
        (&s).write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n").unwrap();
    });
    let env = Env::new("hooks2", &[stuck_url, ok_url]);
    let _server = env.start();
    env.ask_id("%12", CARD);
    rx.recv_timeout(Duration::from_secs(5)).expect("the second hook is called while the first hangs");
}

#[test]
fn the_phone_page_is_served() {
    let env = Env::new("page", &[]);
    let _server = env.start();
    let (status, body) = env.http("GET", "/", None);
    assert_eq!(status, 200);
    assert!(body.contains("<html"), "an HTML page: {body}");
}

#[test]
fn a_foreign_host_is_refused() {
    let env = Env::new("host", &[]);
    let _server = env.start();
    let (status, _) = env.http_raw("GET", "/api/decisions", "evil.example:8790", None);
    assert_eq!(status, 403);
}

#[test]
fn a_post_that_is_not_json_is_refused() {
    let env = Env::new("form", &[]);
    let _server = env.start();
    let id = env.ask_id("%12", CARD);
    let host = format!("127.0.0.1:{}", env.port);
    let (status, _) = env.http_raw(
        "POST",
        &format!("/api/decisions/{id}/answer"),
        &host,
        Some(("text/plain", json!({"option": "A案", "by": "human"}).to_string())),
    );
    assert_eq!(status, 415);
    assert_eq!(env.decision(id)["state"], "ai");
}

struct Watch {
    lines: BufReader<UnixStream>,
}

impl Watch {
    fn next(&mut self) -> Value {
        let mut line = String::new();
        assert!(self.lines.read_line(&mut line).unwrap() > 0, "watch closed");
        serde_json::from_str(&line).expect("watch sends JSON lines")
    }
}

fn watch(env: &Env) -> Watch {
    let mut s = UnixStream::connect(env.socket()).unwrap();
    s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    s.write_all(b"{\"op\":\"watch\"}\n").unwrap();
    Watch { lines: BufReader::new(s) }
}

#[test]
fn a_watcher_hears_how_many_cards_wait_for_the_human_and_where_to_answer() {
    let env = Env::new("watch", &[]);
    env.set_panes(&["%12"]);
    let _server = env.start();
    let listen = format!("127.0.0.1:{}", env.port);
    let waiting = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{waiting}/human"), Some(&json!({})));
    // The serve loop answers this GET only once the /human above has told the
    // watchers, so the watch opens too late to hear that update again.
    assert_eq!(env.decision(waiting)["state"], "human");

    let mut w = watch(&env);
    assert_eq!(w.next(), json!({"human": 1, "listen": listen}), "the count is sent at once");

    let second = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{second}/human"), Some(&json!({})));
    assert_eq!(w.next(), json!({"human": 2, "listen": listen}));

    env.http("POST", &format!("/api/decisions/{waiting}/answer"), Some(&json!({"option": "A案", "by": "human"})));
    assert_eq!(w.next(), json!({"human": 1, "listen": listen}));

    let mut other = watch(&env);
    assert_eq!(other.next(), json!({"human": 1, "listen": listen}));
    env.http("POST", &format!("/api/decisions/{second}/answer"), Some(&json!({"option": "B案", "by": "muse"})));
    assert_eq!(w.next(), json!({"human": 0, "listen": listen}));
    assert_eq!(other.next(), json!({"human": 0, "listen": listen}));
}

#[test]
fn a_watcher_that_went_away_does_not_stop_the_others() {
    let env = Env::new("watch-gone", &[]);
    let _server = env.start();
    let listen = format!("127.0.0.1:{}", env.port);
    let mut gone = watch(&env);
    // Read the first line, so the watch that goes away is registered: a
    // connection cut before the registration would test nothing.
    assert_eq!(gone.next(), json!({"human": 0, "listen": listen}));
    let mut w = watch(&env);
    assert_eq!(w.next(), json!({"human": 0, "listen": listen}));
    drop(gone);
    let id = env.ask_id("%12", CARD);
    env.http("POST", &format!("/api/decisions/{id}/human"), Some(&json!({})));
    assert_eq!(w.next(), json!({"human": 1, "listen": listen}));
}
