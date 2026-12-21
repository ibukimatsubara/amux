// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::process::{Child, Command, Output};
use std::sync::{Arc, Barrier, Mutex, MutexGuard};
use std::thread;
use std::time::{Duration, Instant};

const BIN: &str = env!("CARGO_BIN_EXE_amux-todo");

static SERIAL: Mutex<()> = Mutex::new(());

struct Env {
    home: PathBuf,
    tmpdir: PathBuf,
    _serial: MutexGuard<'static, ()>,
}

impl Env {
    fn new(name: &str) -> Env {
        // The latency test measures scheduling noise when other tests' servers run alongside it.
        let serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let root = PathBuf::from(format!("/tmp/at-{}-{}", name, std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let home = root.join("home");
        let tmpdir = root.join("t");
        std::fs::create_dir_all(&home).unwrap();
        std::fs::create_dir_all(&tmpdir).unwrap();
        Env {
            home,
            tmpdir,
            _serial: serial,
        }
    }

    fn socket(&self) -> PathBuf {
        let uid = unsafe { libc::getuid() };
        self.tmpdir.join(format!("amux-{uid}")).join("todo.sock")
    }

    fn db(&self) -> PathBuf {
        self.home.join(".local/state/amux/todo.db")
    }

    fn command(&self) -> Command {
        let mut c = Command::new(BIN);
        c.env("HOME", &self.home)
            .env("XDG_DATA_HOME", self.home.join(".local/share"))
            .env("TMUX_TMPDIR", &self.tmpdir);
        c
    }

    fn spawn(&self) -> Child {
        self.command().arg("serve").spawn().expect("spawn amux-todo serve")
    }

    fn start(&self) -> Server {
        let child = self.spawn();
        let deadline = Instant::now() + Duration::from_secs(5);
        while UnixStream::connect(self.socket()).is_err() {
            assert!(Instant::now() < deadline, "server did not listen");
            thread::sleep(Duration::from_millis(10));
        }
        Server {
            child,
            socket: self.socket(),
        }
    }

    fn run(&self, args: &[&str]) -> Output {
        self.command().args(args).output().unwrap()
    }
}

struct Server {
    child: Child,
    socket: PathBuf,
}

impl Server {
    fn connect(&self) -> Conn {
        Conn::new(UnixStream::connect(&self.socket).unwrap())
    }

    fn kill(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        self.kill();
    }
}

struct Conn {
    writer: UnixStream,
    reader: BufReader<UnixStream>,
}

impl Conn {
    fn new(stream: UnixStream) -> Conn {
        stream
            .set_read_timeout(Some(Duration::from_secs(5)))
            .unwrap();
        Conn {
            writer: stream.try_clone().unwrap(),
            reader: BufReader::new(stream),
        }
    }

    fn send(&mut self, v: &Value) {
        let mut line = v.to_string();
        line.push('\n');
        self.writer.write_all(line.as_bytes()).unwrap();
    }

    fn send_raw(&mut self, s: &str) {
        self.writer.write_all(s.as_bytes()).unwrap();
    }

    fn recv(&mut self) -> Value {
        let mut line = String::new();
        self.reader.read_line(&mut line).unwrap();
        assert!(line.ends_with('\n'), "line not terminated: {line:?}");
        serde_json::from_str(&line).unwrap()
    }

    // The next todos event, past the project list and candidate events.
    fn recv_todos(&mut self) -> Value {
        loop {
            let v = self.recv();
            if v["event"] != "projects" && v["event"] != "candidates" {
                return v;
            }
        }
    }

    fn call(&mut self, v: Value) -> Value {
        self.send(&v);
        self.recv()
    }
}

fn titles(todos: &Value) -> Vec<String> {
    todos
        .as_array()
        .unwrap()
        .iter()
        .map(|t| t["title"].as_str().unwrap().to_string())
        .collect()
}

#[test]
fn add_list_and_set_status() {
    let env = Env::new("basic");
    let server = env.start();
    let mut c = server.connect();

    let pid = 1;
    let other = 2;

    let a = c.call(json!({"op": "add", "project_id": pid, "title": "first"}));
    assert_eq!(a["ok"], true, "{a}");
    assert_eq!(a["todo"]["project_id"], pid);
    assert_eq!(a["todo"]["title"], "first");
    assert_eq!(a["todo"]["status"], "todo");
    assert!(a["todo"]["created_at"].as_u64().unwrap() > 0);
    assert_eq!(a["todo"]["created_at"], a["todo"]["updated_at"]);
    let id = a["todo"]["id"].as_u64().unwrap();

    c.call(json!({"op": "add", "project_id": pid, "title": "second"}));
    c.call(json!({"op": "add", "project_id": other, "title": "elsewhere"}));

    let l = c.call(json!({"op": "list", "project_id": pid}));
    assert_eq!(l["ok"], true, "{l}");
    assert_eq!(titles(&l["todos"]), vec!["first", "second"]);

    let s = c.call(json!({"op": "set_status", "id": id, "status": "done"}));
    assert_eq!(s["ok"], true, "{s}");
    assert_eq!(s["todo"]["status"], "done");
    assert!(s["todo"]["updated_at"].as_u64() >= a["todo"]["updated_at"].as_u64());

    let missing = c.call(json!({"op": "set_status", "id": 999999, "status": "done"}));
    assert_eq!(missing["ok"], false, "{missing}");
    assert!(missing["error"].is_string());

    let empty = c.call(json!({"op": "add", "project_id": pid, "title": ""}));
    assert_eq!(empty["ok"], false, "empty title is rejected: {empty}");

    c.send_raw("not json\n");
    let bad = c.recv();
    assert_eq!(bad["ok"], false, "{bad}");

    let still = c.call(json!({"op": "list", "project_id": other}));
    assert_eq!(titles(&still["todos"]), vec!["elsewhere"]);
}

// The board hides a 完了 TODO by updated_at, so setting the status it already
// has must not move it.
#[test]
fn updated_at_changes_only_with_the_status() {
    let env = Env::new("updated");
    let server = env.start();
    let mut c = server.connect();

    let a = c.call(json!({"op": "add", "project_id": 1, "title": "task"}));
    let id = a["todo"]["id"].as_u64().unwrap();
    let done = c.call(json!({"op": "set_status", "id": id, "status": "done"}));
    let done_at = done["todo"]["updated_at"].as_u64().unwrap();
    thread::sleep(Duration::from_millis(1100));

    let again = c.call(json!({"op": "set_status", "id": id, "status": "done"}));
    assert_eq!(again["ok"], true, "{again}");
    assert_eq!(again["todo"]["updated_at"].as_u64().unwrap(), done_at, "{again}");

    let reopened = c.call(json!({"op": "set_status", "id": id, "status": "todo"}));
    assert!(reopened["todo"]["updated_at"].as_u64().unwrap() > done_at, "{reopened}");
}

#[test]
fn files_live_in_the_amux_socket_dir_and_state_dir() {
    let env = Env::new("paths");
    let server = env.start();
    server.connect().call(json!({"op": "add", "project_id": 1, "title": "x"}));
    thread::sleep(Duration::from_millis(300));
    assert!(env.socket().exists(), "socket at {:?}", env.socket());
    assert!(env.db().exists(), "db at {:?}", env.db());
}

#[test]
#[cfg_attr(debug_assertions, ignore = "measure with cargo test --release")]
fn every_response_within_100_microseconds() {
    let env = Env::new("latency");
    let server = env.start();
    let mut c = server.connect();
    let pid = 1;
    let list_pid = 2;
    for i in 0..5 {
        c.call(json!({"op": "add", "project_id": list_pid, "title": format!("l{i}")}));
    }

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let drain = thread::spawn(move || {
        let mut line = String::new();
        while sub.reader.read_line(&mut line).map(|n| n > 0).unwrap_or(false) {
            line.clear();
        }
    });

    for _ in 0..200 {
        c.call(json!({"op": "list", "project_id": list_pid}));
    }

    let mut samples = Vec::new();
    let mut line = String::new();
    for i in 0..1000 {
        let req = match i % 3 {
            0 => json!({"op": "add", "project_id": pid, "title": format!("t{i}")}),
            1 => json!({"op": "list", "project_id": list_pid}),
            _ => json!({"op": "set_status", "id": 1, "status": "doing"}),
        };
        let mut bytes = req.to_string();
        bytes.push('\n');
        line.clear();
        let start = Instant::now();
        c.writer.write_all(bytes.as_bytes()).unwrap();
        c.reader.read_line(&mut line).unwrap();
        samples.push(start.elapsed());
        let r: Value = serde_json::from_str(&line).unwrap();
        assert_eq!(r["ok"], true, "{r}");
    }
    samples.sort();
    let p50 = samples[samples.len() / 2];
    let p99 = samples[samples.len() * 99 / 100];
    let max = *samples.last().unwrap();
    eprintln!("latency with a subscriber p50={p50:?} p99={p99:?} max={max:?}");
    assert!(p99 < Duration::from_micros(100), "p99 {p99:?} >= 100us");
    drop(server);
    let _ = drain.join();
}

#[test]
fn hundred_concurrent_writes_are_all_applied_in_order() {
    let env = Env::new("concurrent");
    let server = env.start();
    let mut c = server.connect();
    let sync = 1;
    let burst = 2;

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    c.call(json!({"op": "add", "project_id": sync, "title": "ready"}));
    loop {
        if sub.recv()["project_id"] == sync {
            break;
        }
    }

    let barrier = Arc::new(Barrier::new(100));
    let handles: Vec<_> = (0..100)
        .map(|i| {
            let socket = server.socket.clone();
            let barrier = barrier.clone();
            thread::spawn(move || {
                let mut c = Conn::new(UnixStream::connect(socket).unwrap());
                barrier.wait();
                let r = c.call(json!({"op": "add", "project_id": burst, "title": format!("w{i}")}));
                assert_eq!(r["ok"], true, "{r}");
                r["todo"]["id"].as_u64().unwrap()
            })
        })
        .collect();
    let mut ids: Vec<u64> = handles.into_iter().map(|h| h.join().unwrap()).collect();
    ids.sort();
    ids.dedup();
    assert_eq!(ids.len(), 100, "ids must be unique");

    let l = c.call(json!({"op": "list", "project_id": burst}));
    let listed: Vec<u64> = l["todos"]
        .as_array()
        .unwrap()
        .iter()
        .map(|t| t["id"].as_u64().unwrap())
        .collect();
    assert_eq!(listed, ids, "list is ordered by id");

    let mut seen = 0;
    while seen < 100 {
        let ev = sub.recv();
        assert_eq!(ev["event"], "todos", "{ev}");
        assert_eq!(ev["project_id"], burst);
        let n = ev["todos"].as_array().unwrap().len();
        assert_eq!(n, seen + 1, "each change is announced once, in order");
        seen = n;
    }
}

#[test]
fn subscriber_gets_current_lists_then_changes() {
    let env = Env::new("subscribe");
    let server = env.start();
    let mut c = server.connect();
    let p1 = 1;
    c.call(json!({"op": "add", "project_id": p1, "title": "before"}));

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let first = sub.recv_todos();
    assert_eq!(first["event"], "todos");
    assert_eq!(first["project_id"], p1);
    assert_eq!(titles(&first["todos"]), vec!["before"]);

    let a = c.call(json!({"op": "add", "project_id": p1, "title": "after"}));
    let ev = sub.recv_todos();
    assert_eq!(titles(&ev["todos"]), vec!["before", "after"]);

    c.call(json!({"op": "set_status", "id": a["todo"]["id"], "status": "doing"}));
    let ev = sub.recv_todos();
    assert_eq!(ev["todos"][1]["status"], "doing");
}

#[test]
fn subscriber_connection_also_takes_writes() {
    let env = Env::new("subwrite");
    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    sub.send(&json!({"op": "add", "project_id": 7, "title": "from the side status"}));
    let ev = sub.recv_todos();
    assert_eq!(ev["event"], "todos", "only events come back on a subscribed connection: {ev}");
    assert_eq!(titles(&ev["todos"]), vec!["from the side status"]);

    let id = ev["todos"][0]["id"].clone();
    sub.send(&json!({"op": "set_status", "id": id, "status": "doing"}));
    let ev = sub.recv_todos();
    assert_eq!(ev["event"], "todos", "{ev}");
    assert_eq!(ev["todos"][0]["status"], "doing");

    let l = server.connect().call(json!({"op": "list", "project_id": 7}));
    assert_eq!(l["todos"][0]["status"], "doing");
}

#[test]
fn saved_todos_come_back_after_restart() {
    let env = Env::new("restart");
    let pid;
    {
        let mut server = env.start();
        let mut c = server.connect();
        pid = 1;
        let a = c.call(json!({"op": "add", "project_id": pid, "title": "one"}));
        c.call(json!({"op": "add", "project_id": pid, "title": "two"}));
        c.call(json!({"op": "set_status", "id": a["todo"]["id"], "status": "done"}));
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list", "project_id": pid}));
    assert_eq!(titles(&l["todos"]), vec!["one", "two"]);
    assert_eq!(l["todos"][0]["status"], "done");

    let n = c.call(json!({"op": "add", "project_id": pid, "title": "three"}));
    let max = l["todos"]
        .as_array()
        .unwrap()
        .iter()
        .map(|t| t["id"].as_u64().unwrap())
        .max()
        .unwrap();
    assert!(n["todo"]["id"].as_u64().unwrap() > max);
}

#[test]
fn second_server_does_not_take_over_a_running_one() {
    let env = Env::new("twice");
    let server = env.start();
    let mut c = server.connect();
    let pid = 1;
    c.call(json!({"op": "add", "project_id": pid, "title": "before second serve"}));
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    sub.recv_todos();

    let out = env.command().arg("serve").output().unwrap();
    assert!(!out.status.success(), "second serve must exit: {out:?}");

    let a = env.run(&["add", &pid.to_string(), "after second serve"]);
    assert!(a.status.success(), "{a:?}");
    let ev = sub.recv_todos();
    assert_eq!(
        titles(&ev["todos"]),
        vec!["before second serve", "after second serve"],
        "the running server still owns the socket"
    );
}

#[test]
fn starts_over_a_stale_socket() {
    let env = Env::new("stale");
    std::fs::create_dir_all(env.socket().parent().unwrap()).unwrap();
    let made = Command::new("python3")
        .arg("-c")
        .arg("import socket, sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])")
        .arg(env.socket())
        .status()
        .unwrap();
    assert!(made.success());
    assert!(env.socket().exists());
    let server = env.start();
    let r = server.connect().call(json!({"op": "add", "project_id": 1, "title": "x"}));
    assert_eq!(r["ok"], true, "{r}");
}

#[test]
fn writes_accepted_while_the_db_is_locked_are_saved() {
    let env = Env::new("locked");
    let pid;
    {
        let mut server = env.start();
        let mut c = server.connect();
        pid = 1;
        c.call(json!({"op": "add", "project_id": pid, "title": "before lock"}));
        thread::sleep(Duration::from_millis(300));

        let lock = rusqlite::Connection::open(env.db()).unwrap();
        lock.execute_batch("BEGIN EXCLUSIVE").unwrap();
        let r = c.call(json!({"op": "add", "project_id": pid, "title": "during lock"}));
        assert_eq!(r["ok"], true, "{r}");
        thread::sleep(Duration::from_millis(500));
        lock.execute_batch("COMMIT").unwrap();
        drop(lock);

        c.call(json!({"op": "add", "project_id": pid, "title": "after lock"}));
        thread::sleep(Duration::from_millis(500));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list", "project_id": pid}));
    assert_eq!(
        titles(&l["todos"]),
        vec!["before lock", "during lock", "after lock"]
    );
}

#[test]
fn cli_commands_talk_to_the_server() {
    let env = Env::new("cli");
    let _server = env.start();
    let run = |args: &[&str]| -> Value {
        let out = env.run(args);
        assert!(out.status.success(), "{args:?}: {out:?}");
        serde_json::from_slice(&out.stdout).unwrap()
    };
    let pid = "1".to_string();
    let a = run(&["add", &pid, "from cli"]);
    assert_eq!(a["todo"]["title"], "from cli");
    let id = a["todo"]["id"].to_string();
    run(&["set", &id, "doing"]);
    let l = run(&["list", &pid]);
    assert_eq!(l["todos"][0]["status"], "doing");

    let bad = env.run(&["add", &pid, ""]);
    assert_eq!(bad.status.code(), Some(1));
}


#[test]
fn second_server_with_another_socket_dir_is_refused() {
    let env = Env::new("twice-db");
    let server = env.start();
    let mut c = server.connect();
    c.call(json!({"op": "add", "project_id": 1, "title": "first"}));

    let other_tmp = env.tmpdir.with_file_name("t2");
    std::fs::create_dir_all(&other_tmp).unwrap();
    let mut second = env
        .command()
        .env("TMUX_TMPDIR", &other_tmp)
        .arg("serve")
        .stderr(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    let deadline = Instant::now() + Duration::from_secs(3);
    while second.try_wait().unwrap().is_none() && Instant::now() < deadline {
        thread::sleep(Duration::from_millis(20));
    }
    if second.try_wait().unwrap().is_none() {
        let _ = second.kill();
    }
    let out = second.wait_with_output().unwrap();
    assert!(
        !out.status.success(),
        "a second serve on the same todo.db must exit: {out:?}"
    );
    assert!(
        String::from_utf8_lossy(&out.stderr).contains("already running"),
        "{out:?}"
    );

    let r = c.call(json!({"op": "add", "project_id": 1, "title": "second"}));
    assert_eq!(r["todo"]["id"], 2, "{r}");
}

#[test]
fn out_of_range_project_id_is_refused_and_later_todos_are_saved() {
    let env = Env::new("range");
    {
        let mut server = env.start();
        let mut c = server.connect();
        c.send_raw("{\"op\":\"add\",\"project_id\":9223372036854775808,\"title\":\"too big\"}\n");
        let r = c.recv();
        assert_eq!(r["ok"], false, "{r}");

        let cli = env.run(&["add", "9223372036854775808", "too big"]);
        assert!(!cli.status.success(), "{cli:?}");

        let r = c.call(json!({"op": "add", "project_id": 1, "title": "kept"}));
        assert_eq!(r["ok"], true, "{r}");
        thread::sleep(Duration::from_millis(500));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list", "project_id": 1}));
    assert_eq!(titles(&l["todos"]), vec!["kept"]);
}

#[test]
fn projects_are_added_once_per_folder_and_survive_restart() {
    let env = Env::new("projects");
    let dir = env.home.join("Code/myproj");
    std::fs::create_dir_all(&dir).unwrap();
    let dir = dir.to_str().unwrap().to_string();
    let first;
    {
        let mut server = env.start();
        let mut c = server.connect();
        let r = c.call(json!({"op": "add_project", "dir": dir}));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(r["project"]["name"], "myproj", "{r}");
        assert_eq!(r["project"]["dir"], dir.as_str(), "{r}");
        first = r["project"]["id"].as_i64().unwrap();
        assert!(first >= 1);

        let again = c.call(json!({"op": "add_project", "dir": dir}));
        assert_eq!(again["project"]["id"], first, "same folder, same project: {again}");

        let l = c.call(json!({"op": "list_projects"}));
        assert_eq!(l["projects"].as_array().unwrap().len(), 1, "{l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_projects"}));
    assert_eq!(l["projects"][0]["id"], first, "{l}");
    assert_eq!(l["projects"][0]["name"], "myproj", "{l}");
}

#[test]
fn subscriber_gets_the_project_list_and_its_changes() {
    let env = Env::new("projsub");
    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let mut added = false;
    for _ in 0..10 {
        let ev = sub.recv();
        if ev["event"] != "projects" {
            continue;
        }
        if !added {
            assert_eq!(ev["projects"].as_array().unwrap().len(), 0, "{ev}");
            server
                .connect()
                .call(json!({"op": "add_project", "dir": "/tmp/projsub-a"}));
            added = true;
            continue;
        }
        assert_eq!(ev["projects"][0]["name"], "projsub-a", "{ev}");
        return;
    }
    panic!("no projects event after add_project");
}

fn write(path: &std::path::Path, body: &str) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, body).unwrap();
}

fn repo(path: &std::path::Path) -> String {
    std::fs::create_dir_all(path.join(".git")).unwrap();
    std::fs::canonicalize(path).unwrap().to_str().unwrap().to_string()
}

fn age(path: &std::path::Path, days: u64) {
    let secs = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs()
        - days * 86400;
    let tv = libc::timeval {
        tv_sec: secs as libc::time_t,
        tv_usec: 0,
    };
    let c = std::ffi::CString::new(path.to_str().unwrap()).unwrap();
    assert_eq!(unsafe { libc::utimes(c.as_ptr(), [tv, tv].as_ptr()) }, 0);
}

fn claude(home: &std::path::Path, name: &str, cwd: &std::path::Path, days: u64) {
    let f = home.join(format!(".claude/projects/-x-{name}/{name}.jsonl"));
    write(
        &f,
        &format!(
            "{{\"type\":\"last-prompt\"}}\n{{\"type\":\"mode\"}}\n{{\"type\":\"permission-mode\"}}\n{{\"type\":\"user\",\"cwd\":{},\"message\":\"hi\"}}\n{{\"type\":\"assistant\",\"cwd\":\"/elsewhere\"}}\n",
            json!(cwd.to_str().unwrap())
        ),
    );
    age(&f, days);
}

fn codex(home: &std::path::Path, name: &str, cwd: &std::path::Path, days: u64) {
    let f = home.join(format!(".codex/sessions/2026/11/20/rollout-{name}.jsonl"));
    write(
        &f,
        &format!(
            "{{\"type\":\"session_meta\",\"payload\":{{\"id\":\"{name}\",\"cwd\":{}}}}}\n{{\"type\":\"response_item\"}}\n",
            json!(cwd.to_str().unwrap())
        ),
    );
    age(&f, days);
}

fn pi(home: &std::path::Path, name: &str, cwd: &std::path::Path, days: u64) {
    let f = home.join(format!(".pi/agent/sessions/--x--/{name}.jsonl"));
    write(
        &f,
        &format!(
            "{{\"type\":\"session\",\"version\":3,\"id\":\"{name}\",\"cwd\":{}}}\n{{\"type\":\"message\"}}\n",
            json!(cwd.to_str().unwrap())
        ),
    );
    age(&f, days);
}

fn recv_candidates(sub: &mut Conn) -> Value {
    for _ in 0..20 {
        let ev = sub.recv();
        if ev["event"] == "candidates" {
            return ev;
        }
    }
    panic!("no candidates event");
}

// Candidates are the repos in Claude Code, Codex and Pi history, most used in
// the last 30 days first (ties: most recently used first), then the git repos
// under ~/Code up to two levels deep. Worktrees and subfolders count for their
// repo; folders that are gone or are not in a git repo are left out.
#[test]
fn subscriber_gets_candidates_from_agent_history_and_code_folder() {
    let env = Env::new("cand");
    let home = env.home.clone();
    let alpha = repo(&home.join("Code/alpha"));
    let beta = repo(&home.join("Code/beta"));
    let gamma = repo(&home.join("Code/group/gamma"));
    let epsilon = repo(&home.join("Code/epsilon"));
    let delta = repo(&home.join("other/delta"));
    repo(&home.join("Code/deep/a/toodeep"));
    repo(&home.join("Code/.hidden"));
    std::fs::create_dir_all(home.join("Code/alpha/.git/worktrees/wt")).unwrap();
    let wt = home.join("work/alpha-wt");
    write(
        &wt.join(".git"),
        &format!("gitdir: {}/.git/worktrees/wt\n", alpha),
    );
    std::fs::create_dir_all(home.join("Code/beta/src")).unwrap();
    std::fs::create_dir_all(home.join("notgit")).unwrap();

    claude(&home, "c1", &wt, 1);
    codex(&home, "x1", &home.join("Code/alpha"), 2);
    pi(&home, "p1", &home.join("Code/alpha"), 3);
    claude(&home, "c2", &home.join("Code/beta/src"), 1);
    codex(&home, "x2", &home.join("Code/beta"), 1);
    pi(&home, "p2", &home.join("other/delta"), 5);
    claude(&home, "c3", &home.join("other/delta"), 4);
    codex(&home, "x3", &home.join("Code/group/gamma"), 40);
    pi(&home, "p3", &home.join("notgit"), 1);
    claude(&home, "c4", &home.join("gone"), 1);
    claude(&home, "c5", &home, 1);

    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_candidates(&mut sub);
    let dirs: Vec<&str> = ev["candidates"]
        .as_array()
        .unwrap()
        .iter()
        .map(|c| c["dir"].as_str().unwrap())
        .collect();
    assert_eq!(
        dirs,
        vec![
            alpha.as_str(),
            beta.as_str(),
            delta.as_str(),
            gamma.as_str(),
            epsilon.as_str()
        ],
        "{ev}"
    );
    assert_eq!(ev["candidates"][0]["name"], "alpha", "{ev}");
    assert_eq!(ev["candidates"][3]["history"], true, "{ev}");
    assert_eq!(ev["candidates"][4]["history"], false, "{ev}");

    // A later subscriber gets the same list without waiting for a new scan.
    let mut late = server.connect();
    late.send(&json!({"op": "subscribe"}));
    assert_eq!(recv_candidates(&mut late)["candidates"], ev["candidates"]);
}

#[test]
fn candidates_are_sent_even_with_no_history() {
    let env = Env::new("cand-empty");
    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_candidates(&mut sub);
    assert_eq!(ev["candidates"].as_array().unwrap().len(), 0, "{ev}");
}

// A git repo inside a git repo under ~/Code is still found at depth two, and
// only the session line of Codex and Pi files names the folder.
#[test]
fn candidates_take_nested_repos_and_only_session_lines() {
    let env = Env::new("cand-nested");
    let home = env.home.clone();
    let parent = repo(&home.join("Code/workspace"));
    let child = repo(&home.join("Code/workspace/app"));
    let other = repo(&home.join("other/elsewhere"));

    let f = home.join(".codex/sessions/2026/11/20/rollout-nocwd.jsonl");
    write(
        &f,
        &format!(
            "{{\"type\":\"session_meta\",\"payload\":{{\"id\":\"n\"}}}}\n{{\"type\":\"turn_context\",\"payload\":{{\"cwd\":{}}}}}\n",
            json!(other)
        ),
    );
    let f = home.join(".pi/agent/sessions/--x--/nocwd.jsonl");
    write(
        &f,
        &format!(
            "{{\"type\":\"session\",\"version\":3,\"id\":\"n\"}}\n{{\"type\":\"custom\",\"cwd\":{}}}\n",
            json!(other)
        ),
    );

    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_candidates(&mut sub);
    let dirs: Vec<&str> = ev["candidates"]
        .as_array()
        .unwrap()
        .iter()
        .map(|c| c["dir"].as_str().unwrap())
        .collect();
    assert_eq!(dirs, vec![parent.as_str(), child.as_str()], "{ev}");
}

// ---------- 人が付けたカードの状態（#30） ----------

fn recv_card_states(sub: &mut Conn) -> Value {
    for _ in 0..20 {
        let ev = sub.recv();
        if ev["event"] == "card_states" {
            return ev;
        }
    }
    panic!("no card_states event");
}

#[test]
fn card_states_are_saved_listed_and_survive_restart() {
    let env = Env::new("cardstate");
    {
        let mut server = env.start();
        let mut c = server.connect();
        let r = c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": "reviewing"}));
        assert_eq!(r["ok"], true, "{r}");
        let r = c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "issue", "number": 23, "state": "decision"}));
        assert_eq!(r["ok"], true, "{r}");
        let r = c.call(json!({"op": "set_card_state", "project_id": 2, "kind": "pr", "number": 31, "state": "fixing"}));
        assert_eq!(r["ok"], true, "{r}");

        let l = c.call(json!({"op": "list_card_states", "project_id": 1}));
        assert_eq!(l["ok"], true, "{l}");
        assert_eq!(
            l["states"],
            json!([{"kind": "issue", "number": 23, "state": "decision"}, {"kind": "pr", "number": 31, "state": "reviewing"}]),
            "only project 1, ordered by kind and number: {l}"
        );
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_card_states", "project_id": 2}));
    assert_eq!(l["states"], json!([{"kind": "pr", "number": 31, "state": "fixing"}]), "{l}");
}

#[test]
fn clearing_a_card_state_removes_it() {
    let env = Env::new("cardclear");
    let mut server = env.start();
    let mut c = server.connect();
    c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": "reviewing"}));
    let r = c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": null}));
    assert_eq!(r["ok"], true, "{r}");
    let l = c.call(json!({"op": "list_card_states", "project_id": 1}));
    assert_eq!(l["states"], json!([]), "{l}");
    thread::sleep(Duration::from_millis(300));
    server.kill();
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_card_states", "project_id": 1}));
    assert_eq!(l["states"], json!([]), "a cleared state stays cleared after restart: {l}");
}

#[test]
fn unknown_card_states_are_refused() {
    let env = Env::new("cardbad");
    let server = env.start();
    let mut c = server.connect();
    let r = c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": "exploded"}));
    assert_eq!(r["ok"], false, "{r}");
    let r = c.call(json!({"op": "set_card_state", "project_id": 1, "kind": "todo", "number": 31, "state": "reviewing"}));
    assert_eq!(r["ok"], false, "only issue and pr cards take a card state: {r}");
    let l = c.call(json!({"op": "list_card_states", "project_id": 1}));
    assert_eq!(l["states"], json!([]), "{l}");
}

#[test]
fn subscriber_gets_card_states_then_changes() {
    let env = Env::new("cardsub");
    let server = env.start();
    server.connect().call(json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": "reviewing"}));

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_card_states(&mut sub);
    assert_eq!(ev["project_id"], 1, "{ev}");
    assert_eq!(ev["states"], json!([{"kind": "pr", "number": 31, "state": "reviewing"}]), "{ev}");

    sub.send(&json!({"op": "set_card_state", "project_id": 1, "kind": "pr", "number": 31, "state": "fixing"}));
    let ev = recv_card_states(&mut sub);
    assert_eq!(ev["states"], json!([{"kind": "pr", "number": 31, "state": "fixing"}]), "{ev}");
}

fn recv_conversations(sub: &mut Conn) -> Value {
    for _ in 0..20 {
        let ev = sub.recv();
        if ev["event"] == "conversations" {
            return ev;
        }
    }
    panic!("no conversations event");
}

const S1: &str = "11111111-1111-4111-8111-111111111111";
const S2: &str = "22222222-2222-4222-8222-222222222222";
const S3: &str = "33333333-3333-4333-8333-333333333333";
const S4: &str = "44444444-4444-4444-8444-444444444444";

// The UserPromptSubmit hook amux gives Claude Code for a card's conversation.
fn prompt_hook_with_model(
    env: &Env,
    card: &[&str],
    session_id: &str,
    prompt: &str,
    model: Option<&str>,
) {
    let mut command = env.command();
    command
        .arg("conversation-title")
        .args(card)
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped());
    if let Some(model) = model {
        command.env("AMUX_CARD_MODEL", model);
    }
    let mut child = command.spawn().unwrap();
    let input = json!({"session_id": session_id, "hook_event_name": "UserPromptSubmit", "prompt": prompt});
    child.stdin.take().unwrap().write_all(input.to_string().as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    assert!(out.status.success(), "conversation-title failed");
    assert!(out.stdout.is_empty(), "the hook's output would be added to the prompt");
}

fn prompt_hook(env: &Env, card: &[&str], session_id: &str, prompt: &str) {
    prompt_hook_with_model(env, card, session_id, prompt, None);
}

// The SessionStart hook amux gives Claude Code when /clear or /resume changes
// the conversation of a card.
fn session_start_hook_with_model(
    env: &Env,
    card: &[&str],
    session_id: &str,
    source: &str,
    model: Option<&str>,
) -> Output {
    let mut command = env.command();
    command
        .arg("conversation-session")
        .args(card)
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped());
    if let Some(model) = model {
        command.env("AMUX_CARD_MODEL", model);
    }
    let mut child = command.spawn().unwrap();
    let input = json!({"session_id": session_id, "hook_event_name": "SessionStart", "source": source});
    child.stdin.take().unwrap().write_all(input.to_string().as_bytes()).unwrap();
    child.wait_with_output().unwrap()
}

fn session_start_hook(
    env: &Env,
    card: &[&str],
    session_id: &str,
    source: &str,
) -> Output {
    session_start_hook_with_model(env, card, session_id, source, None)
}

fn recv_open_windows(sub: &mut Conn) -> Value {
    for _ in 0..50 {
        let ev = sub.recv();
        if ev["event"] == "open_windows" {
            return ev;
        }
    }
    panic!("no open_windows event");
}

fn now_secs() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs()
}

#[test]
fn a_conversation_is_kept_from_its_first_prompt_and_survives_restart() {
    let env = Env::new("conv");
    {
        let mut server = env.start();
        let mut c = server.connect();
        let before = now_secs();
        prompt_hook(&env, &["1", "todo", "4"], S1, "一覧の列幅を直す\n細かい説明");
        prompt_hook(&env, &["1", "todo", "4"], S1, "二つめの依頼");
        prompt_hook(&env, &["2", "pr", "7"], S2, "PR を直す");

        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        assert_eq!(l["ok"], true, "{l}");
        let list = l["conversations"].as_array().unwrap();
        assert_eq!(list.len(), 1, "only project 1: {l}");
        let conv = &list[0];
        assert_eq!(conv["kind"], "todo", "{l}");
        assert_eq!(conv["number"], 4, "{l}");
        assert_eq!(conv["session_id"], S1, "{l}");
        assert_eq!(conv["title"], "一覧の列幅を直す", "named by the first line of the first prompt: {l}");
        let at = conv["created_at"].as_u64().unwrap();
        assert!(at >= before && at <= now_secs(), "created when the first prompt came: {l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_conversations", "project_id": 2}));
    let list = l["conversations"].as_array().unwrap();
    assert_eq!(list.len(), 1, "{l}");
    assert_eq!(list[0]["session_id"], S2, "{l}");
    assert_eq!(list[0]["title"], "PR を直す", "{l}");
}

#[test]
fn session_start_keeps_the_old_conversation_and_records_the_new_one() {
    let env = Env::new("convsession");
    let first_at;
    let new_at;
    {
        let mut server = env.start();
        let mut c = server.connect();
        prompt_hook(&env, &["1", "todo", "4"], S1, "ログインを直す\n細かい説明");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        first_at = l["conversations"][0]["created_at"].as_u64().unwrap();
        assert_eq!(l["conversations"][0]["title"], "ログインを直す", "{l}");

        let before = now_secs();
        let out = session_start_hook(&env, &["1", "todo", "4"], S2, "clear");
        assert!(out.status.success(), "conversation-session failed: {out:?}");
        assert!(out.stdout.is_empty(), "the record hook writes nothing to the conversation: {out:?}");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        assert_eq!(list.len(), 2, "the old and the new conversation are separate rows: {l}");
        let old = list.iter().find(|v| v["session_id"] == S1).unwrap();
        assert_eq!(old["title"], "ログインを直す", "the old conversation is kept: {l}");
        assert_eq!(old["created_at"].as_u64().unwrap(), first_at, "the old time is kept: {l}");
        let new = list.iter().find(|v| v["session_id"] == S2).unwrap();
        assert!(new["title"].is_null(), "the new conversation has no title until its first prompt: {l}");
        new_at = new["created_at"].as_u64().unwrap();
        assert!(new_at >= before && new_at <= now_secs(), "created when /clear came: {l}");

        prompt_hook(&env, &["1", "todo", "4"], S2, "一覧を直す\n細かい説明");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        assert_eq!(list.len(), 2, "{l}");
        let new = list.iter().find(|v| v["session_id"] == S2).unwrap();
        assert_eq!(new["title"], "一覧を直す", "the first prompt names the new conversation: {l}");
        assert_eq!(new["created_at"].as_u64().unwrap(), new_at, "the first prompt keeps the time it began: {l}");

        let out = session_start_hook(&env, &["1", "todo", "4"], S3, "compact");
        assert!(out.status.success(), "conversation-session failed: {out:?}");
        assert!(out.stdout.is_empty(), "{out:?}");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        assert_eq!(list.len(), 2, "another source records nothing: {l}");
        assert!(list.iter().all(|v| v["session_id"] != S3), "{l}");

        let out = session_start_hook(&env, &["1", "todo", "4"], S4, "resume");
        assert!(out.status.success(), "conversation-session failed: {out:?}");
        assert!(out.stdout.is_empty(), "{out:?}");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        assert_eq!(list.len(), 3, "resume records the conversation it goes to: {l}");
        let resumed = list.iter().find(|v| v["session_id"] == S4).unwrap();
        assert!(resumed["title"].is_null(), "{l}");
        assert!(resumed["created_at"].as_u64().unwrap() >= new_at, "{l}");

        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_conversations", "project_id": 1}));
    let list = l["conversations"].as_array().unwrap();
    assert_eq!(list.len(), 3, "every conversation is saved: {l}");
    let old = list.iter().find(|v| v["session_id"] == S1).unwrap();
    assert_eq!(old["title"], "ログインを直す", "{l}");
    assert_eq!(old["created_at"].as_u64().unwrap(), first_at, "{l}");
    let new = list.iter().find(|v| v["session_id"] == S2).unwrap();
    assert_eq!(new["title"], "一覧を直す", "{l}");
    assert_eq!(new["created_at"].as_u64().unwrap(), new_at, "{l}");
}

#[test]
fn subscriber_gets_conversations_then_changes() {
    let env = Env::new("convsub");
    let server = env.start();
    let r = server.connect().call(json!({"op": "add_conversation", "project_id": 1, "kind": "issue", "number": 3, "session_id": S1, "title": "ログインを直す"}));
    assert_eq!(r["ok"], true, "{r}");

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_conversations(&mut sub);
    assert_eq!(ev["project_id"], 1, "{ev}");
    assert_eq!(ev["conversations"][0]["session_id"], S1, "{ev}");
    assert_eq!(ev["conversations"][0]["title"], "ログインを直す", "{ev}");

    sub.send(&json!({"op": "add_conversation", "project_id": 1, "kind": "issue", "number": 3, "session_id": S2, "title": "二つめ"}));
    let ev = recv_conversations(&mut sub);
    assert_eq!(ev["conversations"].as_array().unwrap().len(), 2, "{ev}");
}

// The board shows who started a card's newest conversation, and two recorded
// in the same second share created_at: amux tells them apart by the order of
// the list, so it is the order they were recorded in, not their ids'.
#[test]
fn conversations_come_in_the_order_they_were_recorded() {
    let env = Env::new("convorder");
    let ids = |list: &Value| -> Vec<String> {
        list.as_array()
            .unwrap()
            .iter()
            .map(|v| v["session_id"].as_str().unwrap().to_string())
            .collect()
    };
    let recorded = vec![S3.to_string(), S1.to_string(), S2.to_string()];
    {
        let mut server = env.start();
        let mut c = server.connect();
        for id in [S3, S1] {
            let r = c.call(json!({"op": "add_conversation", "project_id": 1, "kind": "todo", "number": 4, "session_id": id}));
            assert_eq!(r["ok"], true, "{r}");
        }
        let mut sub = server.connect();
        sub.send(&json!({"op": "subscribe"}));
        let ev = recv_conversations(&mut sub);
        assert_eq!(ids(&ev["conversations"]), recorded[..2], "{ev}");

        let r = c.call(json!({"op": "add_conversation", "project_id": 1, "kind": "todo", "number": 4, "session_id": S2}));
        assert_eq!(r["ok"], true, "{r}");
        let ev = recv_conversations(&mut sub);
        assert_eq!(ids(&ev["conversations"]), recorded, "{ev}");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        assert_eq!(ids(&l["conversations"]), recorded, "{l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
    assert_eq!(ids(&l["conversations"]), recorded, "after a restart: {l}");

    // A TODO moved to another project keeps its conversations in both, so
    // the order is a number amux can compare across projects.
    let r = c.call(json!({"op": "add_conversation", "project_id": 2, "kind": "todo", "number": 4, "session_id": S4}));
    assert_eq!(r["ok"], true, "{r}");
    let orders = |project_id: i64, c: &mut Conn| -> Vec<u64> {
        let l = c.call(json!({"op": "list_conversations", "project_id": project_id}));
        l["conversations"]
            .as_array()
            .unwrap()
            .iter()
            .map(|v| v["order"].as_u64().expect("each conversation has an order"))
            .collect()
    };
    let mut all = orders(1, &mut c);
    all.extend(orders(2, &mut c));
    assert!(all.windows(2).all(|w| w[0] < w[1]), "recorded in this order: {all:?}");
}

fn project_names(list: &Value) -> Vec<String> {
    list["projects"]
        .as_array()
        .unwrap()
        .iter()
        .filter(|p| p["archived"] != true)
        .map(|p| p["name"].as_str().unwrap().to_string())
        .collect()
}

#[test]
fn project_order_is_listed_and_survives_restart() {
    let env = Env::new("projorder");
    {
        let mut server = env.start();
        let mut c = server.connect();
        let a = c.call(json!({"op": "add_project", "dir": "/tmp/projorder-a"}));
        let b = c.call(json!({"op": "add_project", "dir": "/tmp/projorder-b"}));
        let order = json!([b["project"]["id"], a["project"]["id"]]);
        let r = c.call(json!({"op": "set_project_order", "project_ids": order}));
        assert_eq!(r["ok"], true, "{r}");
        let l = c.call(json!({"op": "list_projects"}));
        assert_eq!(project_names(&l), vec!["projorder-b", "projorder-a"], "{l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_projects"}));
    assert_eq!(project_names(&l), vec!["projorder-b", "projorder-a"], "{l}");
}

#[test]
fn project_agent_dir_is_set_cleared_and_survives_restart() {
    let env = Env::new("projagentdir");
    let id;
    {
        let mut server = env.start();
        let mut c = server.connect();
        let a = c.call(json!({"op": "add_project", "dir": "/tmp/projagentdir/app"}));
        assert_eq!(a["project"]["agent_dir"], "", "{a}");
        id = a["project"]["id"].clone();
        let r = c.call(json!({"op": "set_project_agent_dir", "project_id": id,
            "agent_dir": "/tmp/projagentdir"}));
        assert_eq!(r["ok"], true, "{r}");
        let l = c.call(json!({"op": "list_projects"}));
        assert_eq!(l["projects"][0]["agent_dir"], "/tmp/projagentdir", "{l}");
        assert_eq!(l["projects"][0]["dir"], "/tmp/projagentdir/app", "{l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list_projects"}));
    assert_eq!(l["projects"][0]["agent_dir"], "/tmp/projagentdir", "{l}");
    let r = c.call(json!({"op": "set_project_agent_dir", "project_id": id,
        "agent_dir": ""}));
    assert_eq!(r["ok"], true, "{r}");
    let l = c.call(json!({"op": "list_projects"}));
    assert_eq!(l["projects"][0]["agent_dir"], "", "{l}");
    let r = c.call(json!({"op": "set_project_agent_dir", "project_id": 99,
        "agent_dir": "/tmp"}));
    assert_eq!(r["ok"], false, "{r}");
}

#[test]
fn archived_project_comes_back_last_with_its_id() {
    let env = Env::new("projarchive");
    let server = env.start();
    let mut c = server.connect();
    let a = c.call(json!({"op": "add_project", "dir": "/tmp/projarchive-a"}));
    c.call(json!({"op": "add_project", "dir": "/tmp/projarchive-b"}));
    let id = a["project"]["id"].clone();

    let r = c.call(json!({"op": "archive_project", "project_id": id}));
    assert_eq!(r["ok"], true, "{r}");
    let l = c.call(json!({"op": "list_projects"}));
    assert_eq!(project_names(&l), vec!["projarchive-b"], "{l}");
    assert_eq!(l["projects"].as_array().unwrap().len(), 2, "{l}");

    let again = c.call(json!({"op": "add_project", "dir": "/tmp/projarchive-a"}));
    assert_eq!(again["project"]["id"], id, "{again}");
    assert_eq!(again["project"]["archived"], false, "{again}");
    let l = c.call(json!({"op": "list_projects"}));
    assert_eq!(project_names(&l), vec!["projarchive-b", "projarchive-a"], "{l}");
}

#[test]
fn projects_table_without_order_columns_gets_them() {
    let env = Env::new("projold");
    std::fs::create_dir_all(env.db().parent().unwrap()).unwrap();
    {
        let conn = rusqlite::Connection::open(env.db()).unwrap();
        conn.execute_batch(
            "CREATE TABLE projects (
                id INTEGER PRIMARY KEY,
                name TEXT NOT NULL,
                dir TEXT NOT NULL UNIQUE
            );
            INSERT INTO projects (id, name, dir) VALUES (1, 'old', '/tmp/projold-old');",
        )
        .unwrap();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list_projects"}));
    assert_eq!(l["projects"][0]["name"], "old", "{l}");
    assert_eq!(l["projects"][0]["position"], 0, "{l}");
    assert_eq!(l["projects"][0]["archived"], false, "{l}");
    assert_eq!(l["projects"][0]["agent_dir"], "", "{l}");
    let r = c.call(json!({"op": "archive_project", "project_id": 1}));
    assert_eq!(r["ok"], true, "{r}");
}

fn still_running(child: &mut Child) -> bool {
    thread::sleep(Duration::from_millis(300));
    child.try_wait().unwrap().is_none()
}

fn wait_exit(child: &mut Child, what: &str) -> std::process::ExitStatus {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        if let Some(status) = child.try_wait().unwrap() {
            return status;
        }
        assert!(Instant::now() < deadline, "{what}");
        thread::sleep(Duration::from_millis(20));
    }
}

// Every amux server in one HOME shares one amux-todo, which ends with the last
// of them instead of with the one that started it (#55).
#[test]
fn serve_ends_when_the_last_subscriber_leaves_and_keeps_its_writes() {
    let env = Env::new("lifetime");
    let mut server = env.start();

    let out = env.run(&["add", "1", "from the cli"]);
    assert!(out.status.success(), "{out:?}");
    assert!(still_running(&mut server.child), "a CLI connection ended it");

    let mut a = server.connect();
    a.send(&json!({"op": "subscribe"}));
    let mut b = server.connect();
    b.send(&json!({"op": "subscribe"}));
    a.send(&json!({"op": "add", "project_id": 1, "title": "last words"}));
    while titles(&b.recv_todos()["todos"]).len() < 2 {}

    drop(a);
    assert!(still_running(&mut server.child), "it ended while a subscriber remained");
    drop(b);
    let status = wait_exit(&mut server.child, "it kept running after the last subscriber left");
    assert!(status.success(), "{status:?}");

    let again = env.start();
    let l = again.connect().call(json!({"op": "list", "project_id": 1}));
    assert_eq!(titles(&l["todos"]), vec!["from the cli", "last words"]);
}

// Issue #86: a TODO of no project has project_id 0. It is added, listed and
// named like any other, and set_project later moves it into a project.
#[test]
fn todo_of_no_project_is_kept_and_moved_into_a_project() {
    let env = Env::new("noproject");
    {
        let mut server = env.start();
        let mut c = server.connect();
        let a = c.call(json!({"op": "add", "project_id": 0, "title": "loose"}));
        assert_eq!(a["ok"], true, "project_id 0 is a TODO of no project: {a}");
        assert_eq!(a["todo"]["project_id"], 0, "{a}");
        let id = a["todo"]["id"].clone();
        let l = c.call(json!({"op": "list", "project_id": 0}));
        assert_eq!(l["ok"], true, "{l}");
        assert_eq!(titles(&l["todos"]), vec!["loose"]);

        let m = c.call(json!({"op": "set_project", "id": id, "project_id": 2}));
        assert_eq!(m["ok"], true, "{m}");
        assert_eq!(m["todo"]["project_id"], 2, "{m}");
        assert_eq!(m["todo"]["title"], "loose", "{m}");
        let l0 = c.call(json!({"op": "list", "project_id": 0}));
        assert!(titles(&l0["todos"]).is_empty(), "moved out of no project: {l0}");
        let l2 = c.call(json!({"op": "list", "project_id": 2}));
        assert_eq!(titles(&l2["todos"]), vec!["loose"]);

        let missing = c.call(json!({"op": "set_project", "id": 999999, "project_id": 2}));
        assert_eq!(missing["ok"], false, "{missing}");
        let negative = c.call(json!({"op": "set_project", "id": id, "project_id": -1}));
        assert_eq!(negative["ok"], false, "{negative}");
        let negative = c.call(json!({"op": "add", "project_id": -1, "title": "bad"}));
        assert_eq!(negative["ok"], false, "{negative}");
        thread::sleep(Duration::from_millis(500));
        server.kill();
    }
    let server = env.start();
    let l2 = server.connect().call(json!({"op": "list", "project_id": 2}));
    assert_eq!(titles(&l2["todos"]), vec!["loose"], "the move was saved: {l2}");
}

// The board of the project a TODO left must lose it, and the board it went to
// must get it.
#[test]
fn subscriber_gets_both_lists_when_a_todo_moves() {
    let env = Env::new("move-sub");
    let server = env.start();
    let mut c = server.connect();
    let a = c.call(json!({"op": "add", "project_id": 0, "title": "loose"}));
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let first = sub.recv_todos();
    assert_eq!(first["project_id"], 0, "{first}");
    assert_eq!(titles(&first["todos"]), vec!["loose"]);

    c.call(json!({"op": "set_project", "id": a["todo"]["id"], "project_id": 1}));
    let mut lists = std::collections::BTreeMap::new();
    for _ in 0..2 {
        let ev = sub.recv_todos();
        assert_eq!(ev["event"], "todos", "{ev}");
        lists.insert(ev["project_id"].as_i64().unwrap(), titles(&ev["todos"]));
    }
    assert_eq!(lists.get(&1), Some(&vec!["loose".to_string()]), "{lists:?}");
    assert_eq!(lists.get(&0), Some(&Vec::<String>::new()), "{lists:?}");
}

// Outside agents and the hooks of a no-project TODO's conversation use the CLI with 0.
#[test]
fn cli_takes_project_id_0_for_no_project() {
    let env = Env::new("cli-noproject");
    let server = env.start();
    let out = env.run(&["add", "0", "from muse"]);
    assert!(out.status.success(), "{out:?}");
    let a: Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(a["todo"]["project_id"], 0, "{a}");
    let id = a["todo"]["id"].to_string();
    let out = env.run(&["list", "0"]);
    assert!(out.status.success(), "{out:?}");
    let l: Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(titles(&l["todos"]), vec!["from muse"]);

    prompt_hook(&env, &["0", "todo", &id], S1, "牛乳を買う");
    let l = server
        .connect()
        .call(json!({"op": "list_conversations", "project_id": 0}));
    assert_eq!(l["ok"], true, "{l}");
    let list = l["conversations"].as_array().unwrap();
    assert_eq!(list.len(), 1, "{l}");
    assert_eq!(list[0]["title"], "牛乳を買う", "{l}");
}

// The first prompt of the conversation that A opened, as the agent's hook
// hands it to amux-todo.
fn name_todo_hook(env: &Env, path: &str, id: u64, agent: &str, prompt: &str) {
    name_todo_hook_with(env, path, &[], id, agent, prompt);
}

fn name_todo_hook_with(
    env: &Env,
    path: &str,
    vars: &[(&str, &str)],
    id: u64,
    agent: &str,
    prompt: &str,
) {
    let mut child = env
        .command()
        .env("PATH", path)
        .envs(vars.iter().copied())
        .args(["name-todo", &id.to_string(), agent])
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    let input = json!({"session_id": S1, "hook_event_name": "UserPromptSubmit", "prompt": prompt});
    child.stdin.take().unwrap().write_all(input.to_string().as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    assert!(out.status.success(), "name-todo failed");
    assert!(out.stdout.is_empty(), "the hook's output would be added to the prompt");
}

// A stand-in for an agent CLI's one-shot call: prints $2 as its answer, or
// fails when $2 is empty.
fn fake_agent(env: &Env, name: &str, answer: &str) -> String {
    let bin = env.home.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let script = if answer.is_empty() {
        "#!/bin/sh\nexit 1\n".to_string()
    } else {
        // Read the prompt like a real agent: exiting before the server has
        // written it makes the write fail with EPIPE and the name is lost.
        format!("#!/bin/sh\ncat >/dev/null\nprintf '%s\\n' '{answer}'\n")
    };
    let file = bin.join(name);
    std::fs::write(&file, script).unwrap();
    Command::new("chmod").arg("+x").arg(&file).status().unwrap();
    format!("{}:/bin:/usr/bin", bin.display())
}

// A server started from the same shell as the agents: the stand-in is on its
// PATH too.
fn start_with_path(env: &Env, path: &str) -> Server {
    start_with_vars(env, path, &[])
}

fn start_with_vars(env: &Env, path: &str, vars: &[(&str, &str)]) -> Server {
    let child = env
        .command()
        .env("PATH", path)
        .envs(vars.iter().copied())
        .arg("serve")
        .spawn()
        .unwrap();
    let deadline = Instant::now() + Duration::from_secs(5);
    while UnixStream::connect(env.socket()).is_err() {
        assert!(Instant::now() < deadline, "server did not listen");
        thread::sleep(Duration::from_millis(10));
    }
    Server {
        child,
        socket: env.socket(),
    }
}

fn todo_title(c: &mut Conn, pid: u64, id: u64) -> Option<String> {
    let l = c.call(json!({"op": "list", "project_id": pid}));
    l["todos"]
        .as_array()
        .unwrap()
        .iter()
        .find(|t| t["id"].as_u64() == Some(id))
        .map(|t| t["title"].as_str().unwrap().to_string())
}

fn wait_title(c: &mut Conn, pid: u64, id: u64, want: &str) {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let got = todo_title(c, pid, id);
        if got.as_deref() == Some(want) {
            return;
        }
        assert!(Instant::now() < deadline, "title is {got:?}, want {want:?}");
        thread::sleep(Duration::from_millis(20));
    }
}

// A on the board marks its TODO as waiting for the first prompt.
fn add_quick(c: &mut Conn, pid: u64) -> u64 {
    let a = c.call(json!({"op": "add", "project_id": pid, "title": "指示待ち", "waiting": true}));
    assert_eq!(a["ok"], true, "{a}");
    a["todo"]["id"].as_u64().unwrap()
}

#[test]
fn the_agent_names_a_waiting_todo_from_its_first_prompt() {
    let env = Env::new("quickname");
    let path = fake_agent(&env, "claude", "列幅を直す");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();
    let id = add_quick(&mut c, 1);

    name_todo_hook(&env, &path, id, "claude", "一覧の列幅がずれているので直してほしい\n詳しくは…");
    wait_title(&mut c, 1, id, "列幅を直す");
}

// A server started inside an agent's session keeps that session's
// ANTHROPIC_BASE_URL, which stops answering once the session ends.
#[test]
fn the_naming_call_runs_in_the_environment_of_the_conversation() {
    let env = Env::new("quickenv");
    let bin = env.home.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let file = bin.join("claude");
    std::fs::write(
        &file,
        "#!/bin/sh\ncat >/dev/null\nprintf '%s\\n' \"$ANTHROPIC_BASE_URL\"\n",
    )
    .unwrap();
    Command::new("chmod").arg("+x").arg(&file).status().unwrap();
    let path = format!("{}:/bin:/usr/bin", bin.display());
    let server = start_with_vars(&env, &path, &[("ANTHROPIC_BASE_URL", "http://127.0.0.1:1")]);
    let mut c = server.connect();
    let id = add_quick(&mut c, 1);

    name_todo_hook_with(
        &env,
        &path,
        &[("ANTHROPIC_BASE_URL", "http://127.0.0.1:2")],
        id,
        "claude",
        "頼む",
    );
    wait_title(&mut c, 1, id, "http://127.0.0.1:2");
}

fn recording_agent(env: &Env, name: &str) -> (String, std::path::PathBuf) {
    let bin = env.home.join("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let args = env.home.join(format!("{name}-args"));
    let script = format!(
        "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\"; done >'{}'\ncat >/dev/null\nprintf '名前\\n'\n",
        args.display()
    );
    let file = bin.join(name);
    std::fs::write(&file, script).unwrap();
    Command::new("chmod").arg("+x").arg(&file).status().unwrap();
    (format!("{}:/bin:/usr/bin", bin.display()), args)
}

fn has_pair(args: &[String], flag: &str, value: &str) -> bool {
    args.windows(2).any(|w| w[0] == flag && w[1] == value)
}

#[test]
fn the_naming_call_passes_flags_for_a_light_model_without_tools_settings_or_sessions() {
    let env = Env::new("quickargs");
    let (path, claude_args) = recording_agent(&env, "claude");
    let (_, codex_args) = recording_agent(&env, "codex");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();

    let id = add_quick(&mut c, 1);
    name_todo_hook(&env, &path, id, "claude", "頼む");
    wait_title(&mut c, 1, id, "名前");
    let args: Vec<String> = std::fs::read_to_string(&claude_args)
        .unwrap()
        .lines()
        .map(String::from)
        .collect();
    assert!(args.iter().any(|a| a == "-p"), "{args:?}");
    assert!(has_pair(&args, "--model", "haiku"), "{args:?}");
    assert!(has_pair(&args, "--tools", ""), "{args:?}");
    assert!(has_pair(&args, "--setting-sources", ""), "{args:?}");
    for flag in ["--strict-mcp-config", "--disable-slash-commands", "--no-session-persistence"] {
        assert!(args.iter().any(|a| a == flag), "no {flag}: {args:?}");
    }
    assert!(!args.iter().any(|a| a == "--settings"), "{args:?}");

    let id = add_quick(&mut c, 1);
    name_todo_hook(&env, &path, id, "codex", "頼む");
    wait_title(&mut c, 1, id, "名前");
    let args: Vec<String> = std::fs::read_to_string(&codex_args)
        .unwrap()
        .lines()
        .map(String::from)
        .collect();
    assert_eq!(args.first().map(String::as_str), Some("exec"), "{args:?}");
    assert!(has_pair(&args, "--sandbox", "read-only"), "{args:?}");
    assert!(args.iter().any(|a| a == "--ephemeral"), "{args:?}");
    assert_eq!(args.last().map(String::as_str), Some("-"), "{args:?}");
}

#[test]
fn a_waiting_todo_keeps_its_name_when_the_agent_cannot_name_it() {
    let env = Env::new("quickline");
    let path = fake_agent(&env, "claude", "");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();

    let failed = add_quick(&mut c, 1);
    name_todo_hook(&env, &path, failed, "claude", "\n  ログの出力先を変える  \n二行目");
    let pi = add_quick(&mut c, 1);
    name_todo_hook(&env, &path, pi, "pi", "ログの出力先を変える");
    thread::sleep(Duration::from_millis(500));
    assert_eq!(todo_title(&mut c, 1, failed).as_deref(), Some("指示待ち"));
    assert_eq!(todo_title(&mut c, 1, pi).as_deref(), Some("指示待ち"));
}

// Pi's extension and dsh-tui's plugin make the name inside the agent and hand
// amux-todo the finished title.
fn name_todo_title(env: &Env, path: &str, id: u64, agent: &str, title: &str) {
    let mut child = env
        .command()
        .env("PATH", path)
        .args(["name-todo", &id.to_string(), agent])
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::piped())
        .spawn()
        .unwrap();
    let input = json!({"title": title});
    child.stdin.take().unwrap().write_all(input.to_string().as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    assert!(out.status.success(), "name-todo failed");
}

#[test]
fn a_title_made_by_the_agent_names_a_waiting_todo_as_given() {
    let env = Env::new("quicktitle");
    let (path, claude_args) = recording_agent(&env, "claude");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();

    let pi = add_quick(&mut c, 1);
    name_todo_title(&env, &path, pi, "pi", "  列幅を直す  \n");
    wait_title(&mut c, 1, pi, "列幅を直す");

    let dsh = add_quick(&mut c, 1);
    name_todo_title(&env, &path, dsh, "dsh-tui", "テストを足す");
    wait_title(&mut c, 1, dsh, "テストを足す");

    let mine = c.call(json!({"op": "add", "project_id": 1, "title": "自分で付けた名前"}));
    let mine = mine["todo"]["id"].as_u64().unwrap();
    name_todo_title(&env, &path, mine, "pi", "別の名前");
    thread::sleep(Duration::from_millis(500));
    assert_eq!(todo_title(&mut c, 1, mine).as_deref(), Some("自分で付けた名前"));
    assert!(!claude_args.exists(), "a finished title still ran a naming call");
}

// The first agent could not name it; the TODO is opened again in Pi or
// dsh-tui, which hand over a finished title.
#[test]
fn a_title_made_by_the_agent_names_a_todo_after_an_earlier_naming_failed() {
    let env = Env::new("quickretry");
    let path = fake_agent(&env, "claude", "");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();
    let id = add_quick(&mut c, 1);

    name_todo_hook(&env, &path, id, "claude", "ログの出力先を変える");
    thread::sleep(Duration::from_millis(500));
    assert_eq!(todo_title(&mut c, 1, id).as_deref(), Some("指示待ち"));

    name_todo_title(&env, &path, id, "pi", "ログの出力先を変える");
    wait_title(&mut c, 1, id, "ログの出力先を変える");
}

#[test]
fn only_a_todo_still_waiting_is_renamed() {
    let env = Env::new("quickkeep");
    let path = fake_agent(&env, "claude", "別の名前");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();
    let a = c.call(json!({"op": "add", "project_id": 1, "title": "自分で付けた名前"}));
    let id = a["todo"]["id"].as_u64().unwrap();

    name_todo_hook(&env, &path, id, "claude", "何か頼む");
    thread::sleep(Duration::from_millis(500));
    assert_eq!(todo_title(&mut c, 1, id).as_deref(), Some("自分で付けた名前"));
}

#[test]
fn a_waiting_todo_closed_without_a_prompt_is_removed() {
    let env = Env::new("quickdrop");
    let path = fake_agent(&env, "claude", "名前");
    let server = start_with_path(&env, &path);
    let mut c = server.connect();

    let unused = add_quick(&mut c, 1);
    let d = c.call(json!({"op": "discard_waiting", "id": unused}));
    assert_eq!(d["ok"], true, "{d}");
    assert_eq!(todo_title(&mut c, 1, unused), None, "closed without a prompt");

    let prompted = add_quick(&mut c, 1);
    name_todo_hook(&env, &path, prompted, "claude", "頼む");
    c.call(json!({"op": "discard_waiting", "id": prompted}));
    wait_title(&mut c, 1, prompted, "名前");

    let named = c.call(json!({"op": "add", "project_id": 1, "title": "普通の TODO"}));
    let named = named["todo"]["id"].as_u64().unwrap();
    c.call(json!({"op": "discard_waiting", "id": named}));
    assert_eq!(todo_title(&mut c, 1, named).as_deref(), Some("普通の TODO"));

    // Named 指示待ち by hand, not made by A.
    let by_hand = c.call(json!({"op": "add", "project_id": 1, "title": "指示待ち"}));
    let by_hand = by_hand["todo"]["id"].as_u64().unwrap();
    c.call(json!({"op": "discard_waiting", "id": by_hand}));
    assert_eq!(todo_title(&mut c, 1, by_hand).as_deref(), Some("指示待ち"));
}

#[test]
fn a_removed_waiting_todo_takes_its_conversations() {
    let env = Env::new("quickconv");
    let server = env.start();
    let mut c = server.connect();
    let id = add_quick(&mut c, 1);
    let card = id.to_string();
    session_start_hook(&env, &["1", "todo", &card], S1, "clear");

    c.call(json!({"op": "discard_waiting", "id": id}));
    let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
    assert_eq!(l["conversations"], json!([]), "{l}");
}


// ---------- あとで判断（#132） ----------

fn recv_deferred(sub: &mut Conn) -> Value {
    for _ in 0..20 {
        let ev = sub.recv();
        if ev["event"] == "deferred" {
            return ev;
        }
    }
    panic!("no deferred event");
}

#[test]
fn deferred_cards_are_saved_listed_and_survive_restart() {
    let env = Env::new("deferred");
    {
        let mut server = env.start();
        let mut c = server.connect();
        for req in [
            json!({"op": "set_deferred", "kind": "pr", "project_id": 1, "number": 31, "deferred": true}),
            json!({"op": "set_deferred", "kind": "issue", "project_id": 2, "number": 23, "deferred": true}),
            json!({"op": "set_deferred", "kind": "todo", "project_id": 5, "number": 7, "deferred": true}),
            json!({"op": "set_deferred", "kind": "issue", "project_id": 1, "number": 9, "deferred": true}),
            json!({"op": "set_deferred", "kind": "issue", "project_id": 1, "number": 9, "deferred": false}),
        ] {
            let r = c.call(req);
            assert_eq!(r["ok"], true, "{r}");
        }
        let l = c.call(json!({"op": "list_deferred"}));
        assert_eq!(
            l["cards"],
            json!([
                {"kind": "todo", "project_id": 0, "number": 7},
                {"kind": "issue", "project_id": 2, "number": 23},
                {"kind": "pr", "project_id": 1, "number": 31}
            ]),
            "a TODO is kept by its id alone, an undeferred card is gone: {l}"
        );
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_deferred"}));
    assert_eq!(
        l["cards"],
        json!([
            {"kind": "todo", "project_id": 0, "number": 7},
            {"kind": "issue", "project_id": 2, "number": 23},
            {"kind": "pr", "project_id": 1, "number": 31}
        ]),
        "deferred cards come back after restart: {l}"
    );
}

#[test]
fn bad_deferred_requests_are_refused() {
    let env = Env::new("deferredbad");
    let server = env.start();
    let mut c = server.connect();
    let r = c.call(json!({"op": "set_deferred", "kind": "mail", "project_id": 1, "number": 3, "deferred": true}));
    assert_eq!(r["ok"], false, "{r}");
    let r = c.call(json!({"op": "set_deferred", "kind": "issue", "project_id": 0, "number": 3, "deferred": true}));
    assert_eq!(r["ok"], false, "an Issue needs its project: {r}");
    let l = c.call(json!({"op": "list_deferred"}));
    assert_eq!(l["cards"], json!([]), "{l}");
}

#[test]
fn subscriber_gets_deferred_cards_then_changes() {
    let env = Env::new("deferredsub");
    let server = env.start();
    server.connect().call(json!({"op": "set_deferred", "kind": "pr", "project_id": 1, "number": 31, "deferred": true}));

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let ev = recv_deferred(&mut sub);
    assert_eq!(ev["cards"], json!([{"kind": "pr", "project_id": 1, "number": 31}]), "{ev}");

    sub.send(&json!({"op": "set_deferred", "kind": "todo", "project_id": 1, "number": 4, "deferred": true}));
    let ev = recv_deferred(&mut sub);
    assert_eq!(
        ev["cards"],
        json!([{"kind": "todo", "project_id": 0, "number": 4}, {"kind": "pr", "project_id": 1, "number": 31}]),
        "{ev}"
    );
}

#[test]
fn a_removed_waiting_todo_is_no_longer_deferred() {
    let env = Env::new("deferredquick");
    let server = env.start();
    let mut c = server.connect();
    let id = add_quick(&mut c, 1);
    c.call(json!({"op": "set_deferred", "kind": "todo", "project_id": 1, "number": id, "deferred": true}));

    c.call(json!({"op": "discard_waiting", "id": id}));
    let l = c.call(json!({"op": "list_deferred"}));
    assert_eq!(l["cards"], json!([]), "a TODO made later with the same id must not start deferred: {l}");
}

#[test]
fn a_conversation_keeps_the_agent_it_runs_in() {
    let env = Env::new("convagent");
    {
        let mut server = env.start();
        let mut c = server.connect();
        prompt_hook(&env, &["1", "todo", "4"], S1, "Claude の依頼");
        prompt_hook(&env, &["1", "todo", "4", "codex"], S2, "Codex の依頼");
        prompt_hook(&env, &["1", "issue", "3", "pi"], S3, "Pi の依頼");
        prompt_hook(&env, &["1", "pr", "7", "dsh-tui"], S4, "dsh-tui の依頼");
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        let agent = |id: &str| list.iter().find(|v| v["session_id"] == id).unwrap()["agent"].clone();
        assert_eq!(agent(S1), "claude", "no agent given is Claude Code: {l}");
        assert_eq!(agent(S2), "codex", "{l}");
        assert_eq!(agent(S3), "pi", "{l}");
        assert_eq!(agent(S4), "dsh-tui", "{l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_conversations", "project_id": 1}));
    let list = l["conversations"].as_array().unwrap();
    let codex = list.iter().find(|v| v["session_id"] == S2).unwrap();
    assert_eq!(codex["agent"], "codex", "the agent survives a restart: {l}");
}

#[test]
fn conversations_saved_before_agents_were_kept_are_claude_code() {
    let env = Env::new("convold");
    std::fs::create_dir_all(env.db().parent().unwrap()).unwrap();
    {
        let conn = rusqlite::Connection::open(env.db()).unwrap();
        conn.execute_batch(&format!(
            "CREATE TABLE conversations (
                session_id TEXT PRIMARY KEY,
                project_id INTEGER NOT NULL,
                kind TEXT NOT NULL,
                number INTEGER NOT NULL,
                title TEXT,
                created_at INTEGER NOT NULL
            );
            INSERT INTO conversations VALUES ('{S1}', 1, 'todo', 4, '古い会話', 1);
            CREATE TABLE open_windows (
                socket TEXT NOT NULL,
                position INTEGER NOT NULL,
                project_id INTEGER NOT NULL,
                kind TEXT NOT NULL,
                number INTEGER NOT NULL,
                agent TEXT NOT NULL,
                resume_id TEXT NOT NULL,
                state TEXT,
                PRIMARY KEY (socket, position)
            );
            INSERT INTO open_windows VALUES
                ('/old', 0, 1, 'todo', 4, 'claude', 'old-session', NULL);"
        ))
        .unwrap();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
    assert_eq!(l["conversations"][0]["agent"], "claude", "{l}");
    assert_eq!(
        l["conversations"][0].as_object().unwrap().get("model"),
        Some(&Value::Null),
        "an old conversation has no model: {l}"
    );
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    sub.send(&json!({"op": "list_open_windows", "socket": "/old"}));
    let ev = recv_open_windows(&mut sub);
    assert_eq!(ev["windows"][0]["resume_id"], "old-session", "{ev}");
    assert!(ev["windows"][0]["model"].is_null(), "an old open window has no model: {ev}");
    prompt_hook(&env, &["1", "todo", "4", "codex"], S2, "新しい会話");
    let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
    assert_eq!(l["conversations"].as_array().unwrap().len(), 2, "{l}");
}

#[test]
fn a_conversation_remembers_the_model_it_started_with() {
    let env = Env::new("convmodel");
    {
        let mut server = env.start();
        let mut c = server.connect();
        prompt_hook_with_model(
            &env,
            &["1", "todo", "4"],
            S1,
            "DeepSeek の依頼",
            Some("deepseek-v4.1-flash-1214"),
        );
        let out = session_start_hook_with_model(
            &env,
            &["1", "todo", "4"],
            S2,
            "resume",
            Some("opus"),
        );
        assert!(out.status.success(), "conversation-session failed");
        prompt_hook_with_model(&env, &["1", "todo", "4"], S2, "Opus の依頼", None);
        let l = c.call(json!({"op": "list_conversations", "project_id": 1}));
        let list = l["conversations"].as_array().unwrap();
        let model = |id: &str| list.iter().find(|v| v["session_id"] == id).unwrap()["model"].clone();
        assert_eq!(model(S1), "deepseek-v4.1-flash-1214", "{l}");
        assert_eq!(model(S2), "opus", "the title prompt kept the model: {l}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let l = server.connect().call(json!({"op": "list_conversations", "project_id": 1}));
    let list = l["conversations"].as_array().unwrap();
    let model = |id: &str| list.iter().find(|v| v["session_id"] == id).unwrap()["model"].clone();
    assert_eq!(model(S1), "deepseek-v4.1-flash-1214", "the model survives a restart: {l}");
    assert_eq!(model(S2), "opus", "the model survives a restart: {l}");
}

#[test]
fn open_windows_keep_their_model_and_prefer_the_conversation_model() {
    let env = Env::new("openmodel");
    {
        let mut server = env.start();
        let mut c = server.connect();
        c.call(json!({
            "op": "add_conversation", "project_id": 1, "kind": "todo",
            "number": 4, "session_id": S1, "agent": "claude",
            "title": "DeepSeek の会話", "model": "deepseek-v4.1-flash-1214"
        }));
        c.call(json!({
            "op": "add_conversation", "project_id": 1, "kind": "todo",
            "number": 6, "session_id": S4, "agent": "claude",
            "title": "モデル未記録の会話"
        }));
        let r = c.call(json!({
            "op": "set_open_windows", "socket": "/s",
            "windows": [
                {"project_id": 1, "kind": "todo", "number": 4,
                 "agent": "claude", "resume_id": S1, "model": "opus"},
                {"project_id": 1, "kind": "todo", "number": 5,
                 "agent": "claude", "resume_id": S2, "model": "opus"},
                {"project_id": 1, "kind": "todo", "number": 6,
                 "agent": "claude", "resume_id": S4, "model": "sonnet"}
            ]
        }));
        assert_eq!(r["ok"], true, "{r}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    sub.send(&json!({"op": "list_open_windows", "socket": "/s"}));
    let ev = recv_open_windows(&mut sub);
    assert_eq!(ev["windows"][0]["model"], "deepseek-v4.1-flash-1214", "{ev}");
    assert_eq!(ev["windows"][1]["model"], "opus", "the window model survives a restart: {ev}");
    assert_eq!(ev["windows"][2]["resume_id"], S4, "{ev}");
    assert!(
        ev["windows"][2]["model"].is_null(),
        "a conversation without a model clears the window's model: {ev}"
    );
}

#[test]
fn due_date_is_set_cleared_and_survives_restart() {
    let env = Env::new("due");
    let id;
    {
        let mut server = env.start();
        let mut c = server.connect();
        let a = c.call(json!({"op": "add", "project_id": 1, "title": "task"}));
        assert_eq!(a["todo"]["due"], Value::Null, "{a}");
        id = a["todo"]["id"].as_u64().unwrap();

        let s = c.call(json!({"op": "set_due", "id": id, "due": "2026-12-05"}));
        assert_eq!(s["ok"], true, "{s}");
        assert_eq!(s["todo"]["due"], "2026-12-05", "{s}");

        for bad in ["2026-02-30", "12/05", "2026-1-5", ""] {
            let r = c.call(json!({"op": "set_due", "id": id, "due": bad}));
            assert_eq!(r["ok"], false, "{bad} is refused: {r}");
        }
        let leap = c.call(json!({"op": "set_due", "id": id, "due": "2028-02-29"}));
        assert_eq!(leap["ok"], true, "leap day is a date: {leap}");
        c.call(json!({"op": "set_due", "id": id, "due": "2026-12-05"}));
        let missing = c.call(json!({"op": "set_due", "id": 999999, "due": "2028-02-29"}));
        assert_eq!(missing["ok"], false, "missing todo: {missing}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list", "project_id": 1}));
    assert_eq!(l["todos"][0]["due"], "2026-12-05", "{l}");

    let added = c.call(json!({"op": "add", "project_id": 1, "title": "with due", "due": "2027-03-01"}));
    assert_eq!(added["todo"]["due"], "2027-03-01", "add takes a due date: {added}");
    let bad = c.call(json!({"op": "add", "project_id": 1, "title": "bad due", "due": "2027-13-01"}));
    assert_eq!(bad["ok"], false, "add refuses a bad due date: {bad}");

    let cleared = c.call(json!({"op": "set_due", "id": id, "due": null}));
    assert_eq!(cleared["ok"], true, "{cleared}");
    assert_eq!(cleared["todo"]["due"], Value::Null, "{cleared}");
}

#[test]
fn todos_table_without_due_column_gets_it() {
    let env = Env::new("dueold");
    std::fs::create_dir_all(env.db().parent().unwrap()).unwrap();
    {
        let conn = rusqlite::Connection::open(env.db()).unwrap();
        conn.execute_batch(
            "CREATE TABLE todos (
                id INTEGER PRIMARY KEY,
                project_id INTEGER NOT NULL,
                title TEXT NOT NULL,
                status TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL
            );
            INSERT INTO todos VALUES (1, 1, 'old', 'todo', 1, 1);",
        )
        .unwrap();
    }
    let server = env.start();
    let mut c = server.connect();
    let l = c.call(json!({"op": "list", "project_id": 1}));
    assert_eq!(l["todos"][0]["title"], "old", "{l}");
    assert_eq!(l["todos"][0]["due"], Value::Null, "{l}");
    let s = c.call(json!({"op": "set_due", "id": 1, "due": "2027-01-10"}));
    assert_eq!(s["todo"]["due"], "2027-01-10", "{s}");
}

#[test]
fn subscriber_sees_the_due_date_change() {
    let env = Env::new("duesub");
    let server = env.start();
    let mut c = server.connect();
    let a = c.call(json!({"op": "add", "project_id": 1, "title": "task"}));
    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    sub.recv_todos();
    c.call(json!({"op": "set_due", "id": a["todo"]["id"], "due": "2026-12-05"}));
    let v = sub.recv_todos();
    assert_eq!(v["todos"][0]["due"], "2026-12-05", "{v}");
}

#[test]
fn discarded_waiting_todo_id_is_not_reused_after_restart() {
    let env = Env::new("idreuse");
    let first_id;
    {
        let mut server = env.start();
        let mut c = server.connect();
        let added = c.call(json!({
            "op": "add",
            "project_id": 1,
            "title": "指示待ち",
            "waiting": true
        }));
        first_id = added["todo"]["id"].as_i64().unwrap();
        let discarded = c.call(json!({"op": "discard_waiting", "id": first_id}));
        assert_eq!(discarded["ok"], true, "{discarded}");
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = env.start();
    let mut c = server.connect();
    let next = c.call(json!({"op": "add", "project_id": 1, "title": "Replacement"}));
    let next_id = next["todo"]["id"].as_i64().unwrap();
    assert!(next_id > first_id, "id was reused: first={first_id} next={next_id}");
}

#[test]
fn todo_uid_differs_when_restarted_with_unflushed_db() {
    let env = Env::new("uidreuse");
    let first_id;
    let first_uid;
    {
        let mut server = env.start();
        let lock_conn = rusqlite::Connection::open(env.db()).unwrap();
        lock_conn.execute_batch("BEGIN EXCLUSIVE").unwrap();
        let mut c = server.connect();
        let added = c.call(json!({
            "op": "add",
            "project_id": 1,
            "title": "指示待ち",
            "waiting": true
        }));
        first_id = added["todo"]["id"].as_i64().unwrap();
        first_uid = added["todo"]["uid"].as_str().unwrap_or("").to_string();
        assert!(!first_uid.is_empty(), "new todo must carry a uid: {added}");
        let discarded = c.call(json!({"op": "discard_waiting", "id": first_id}));
        assert_eq!(discarded["ok"], true, "{discarded}");
        server.kill();
        lock_conn.execute_batch("ROLLBACK").unwrap();
    }
    let server = env.start();
    let mut c = server.connect();
    let next = c.call(json!({"op": "add", "project_id": 1, "title": "Replacement"}));
    let next_id = next["todo"]["id"].as_i64().unwrap();
    let next_uid = next["todo"]["uid"].as_str().unwrap_or("").to_string();
    assert_eq!(next_id, first_id, "expected id reuse with unflushed db");
    assert!(!next_uid.is_empty(), "replacement todo must carry a uid: {next}");
    assert_ne!(next_uid, first_uid, "distinct todos reused uid={first_uid}");
}
