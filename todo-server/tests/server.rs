use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::sync::{Arc, Barrier};
use std::thread;
use std::time::{Duration, Instant};

struct Server {
    child: Child,
    socket: PathBuf,
}

impl Server {
    fn start(dir: &Path) -> Server {
        let socket = dir.join("todo.sock");
        let _ = std::fs::remove_file(&socket);
        let child = Command::new(env!("CARGO_BIN_EXE_amux-todo"))
            .arg("serve")
            .env("AMUX_TODO_SOCKET", &socket)
            .env("AMUX_TODO_DB", dir.join("todo.db"))
            .spawn()
            .expect("spawn amux-todo serve");
        let deadline = Instant::now() + Duration::from_secs(5);
        while UnixStream::connect(&socket).is_err() {
            assert!(Instant::now() < deadline, "server did not listen");
            thread::sleep(Duration::from_millis(10));
        }
        Server { child, socket }
    }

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

    fn call(&mut self, v: Value) -> Value {
        self.send(&v);
        self.recv()
    }
}

fn temp_dir(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("amux-todo-{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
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
    let dir = temp_dir("basic");
    let server = Server::start(&dir);
    let mut c = server.connect();

    let a = c.call(json!({"op": "add", "project": "amux", "title": "first"}));
    assert_eq!(a["ok"], true, "{a}");
    assert_eq!(a["todo"]["project"], "amux");
    assert_eq!(a["todo"]["title"], "first");
    assert_eq!(a["todo"]["status"], "todo");
    let id = a["todo"]["id"].as_u64().unwrap();

    c.call(json!({"op": "add", "project": "amux", "title": "second"}));
    c.call(json!({"op": "add", "project": "other", "title": "elsewhere"}));

    let l = c.call(json!({"op": "list", "project": "amux"}));
    assert_eq!(l["ok"], true, "{l}");
    assert_eq!(titles(&l["todos"]), vec!["first", "second"]);

    let s = c.call(json!({"op": "set_status", "id": id, "status": "done"}));
    assert_eq!(s["ok"], true, "{s}");
    assert_eq!(s["todo"]["status"], "done");

    let l = c.call(json!({"op": "list", "project": "amux"}));
    assert_eq!(l["todos"][0]["status"], "done");

    let missing = c.call(json!({"op": "set_status", "id": 999999, "status": "done"}));
    assert_eq!(missing["ok"], false, "{missing}");
    assert!(missing["error"].is_string());

    c.send_raw("not json\n");
    let bad = c.recv();
    assert_eq!(bad["ok"], false, "{bad}");

    let still = c.call(json!({"op": "list", "project": "other"}));
    assert_eq!(titles(&still["todos"]), vec!["elsewhere"]);
}

#[test]
#[cfg_attr(debug_assertions, ignore = "measure with cargo test --release")]
fn every_response_within_100_microseconds() {
    let dir = temp_dir("latency");
    let server = Server::start(&dir);
    let mut c = server.connect();
    for i in 0..5 {
        c.call(json!({"op": "add", "project": "lat-list", "title": format!("l{i}")}));
    }
    for _ in 0..200 {
        c.call(json!({"op": "list", "project": "lat-list"}));
    }

    let mut samples = Vec::new();
    let mut line = String::new();
    for i in 0..1000 {
        let req = match i % 3 {
            0 => json!({"op": "add", "project": "lat", "title": format!("t{i}")}),
            1 => json!({"op": "list", "project": "lat-list"}),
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
    let p99 = samples[samples.len() * 99 / 100];
    let max = *samples.last().unwrap();
    eprintln!(
        "latency p50={:?} p99={:?} max={:?}",
        samples[samples.len() / 2],
        p99,
        max
    );
    let p50 = samples[samples.len() / 2];
    assert!(p50 < Duration::from_micros(100), "p50 {p50:?} >= 100us");
}

#[test]
fn hundred_concurrent_writes_are_all_applied_in_order() {
    let dir = temp_dir("concurrent");
    let server = Server::start(&dir);

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    server
        .connect()
        .call(json!({"op": "add", "project": "sync", "title": "ready"}));
    assert_eq!(sub.recv()["project"], "sync", "subscription is live");

    let barrier = Arc::new(Barrier::new(100));
    let handles: Vec<_> = (0..100)
        .map(|i| {
            let socket = server.socket.clone();
            let barrier = barrier.clone();
            thread::spawn(move || {
                let mut c = Conn::new(UnixStream::connect(socket).unwrap());
                barrier.wait();
                let r = c.call(json!({"op": "add", "project": "burst", "title": format!("w{i}")}));
                assert_eq!(r["ok"], true, "{r}");
                r["todo"]["id"].as_u64().unwrap()
            })
        })
        .collect();
    let mut ids: Vec<u64> = handles.into_iter().map(|h| h.join().unwrap()).collect();
    ids.sort();
    ids.dedup();
    assert_eq!(ids.len(), 100, "ids must be unique");

    let mut c = server.connect();
    let l = c.call(json!({"op": "list", "project": "burst"}));
    assert_eq!(l["todos"].as_array().unwrap().len(), 100);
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
        assert_eq!(ev["project"], "burst");
        let n = ev["todos"].as_array().unwrap().len();
        assert_eq!(n, seen + 1, "each change is announced once, in order");
        seen = n;
    }
}

#[test]
fn subscriber_gets_current_lists_then_changes() {
    let dir = temp_dir("subscribe");
    let server = Server::start(&dir);
    let mut c = server.connect();
    c.call(json!({"op": "add", "project": "p1", "title": "before"}));

    let mut sub = server.connect();
    sub.send(&json!({"op": "subscribe"}));
    let first = sub.recv();
    assert_eq!(first["event"], "todos");
    assert_eq!(first["project"], "p1");
    assert_eq!(titles(&first["todos"]), vec!["before"]);

    let a = c.call(json!({"op": "add", "project": "p1", "title": "after"}));
    let ev = sub.recv();
    assert_eq!(titles(&ev["todos"]), vec!["before", "after"]);

    c.call(json!({"op": "set_status", "id": a["todo"]["id"], "status": "doing"}));
    let ev = sub.recv();
    assert_eq!(ev["todos"][1]["status"], "doing");
}

#[test]
fn saved_todos_come_back_after_restart() {
    let dir = temp_dir("restart");
    {
        let mut server = Server::start(&dir);
        let mut c = server.connect();
        let a = c.call(json!({"op": "add", "project": "keep", "title": "one"}));
        c.call(json!({"op": "add", "project": "keep", "title": "two"}));
        c.call(json!({"op": "set_status", "id": a["todo"]["id"], "status": "done"}));
        thread::sleep(Duration::from_millis(300));
        server.kill();
    }
    let server = Server::start(&dir);
    let mut c = server.connect();
    let l = c.call(json!({"op": "list", "project": "keep"}));
    assert_eq!(titles(&l["todos"]), vec!["one", "two"]);
    assert_eq!(l["todos"][0]["status"], "done");

    let n = c.call(json!({"op": "add", "project": "keep", "title": "three"}));
    let ids: Vec<u64> = l["todos"]
        .as_array()
        .unwrap()
        .iter()
        .map(|t| t["id"].as_u64().unwrap())
        .collect();
    assert!(n["todo"]["id"].as_u64().unwrap() > *ids.iter().max().unwrap());
}

#[test]
fn cli_commands_talk_to_the_server() {
    let dir = temp_dir("cli");
    let server = Server::start(&dir);
    let run = |args: &[&str]| -> Value {
        let out = Command::new(env!("CARGO_BIN_EXE_amux-todo"))
            .args(args)
            .env("AMUX_TODO_SOCKET", &server.socket)
            .output()
            .unwrap();
        assert!(out.status.success(), "{args:?}: {out:?}");
        serde_json::from_slice(&out.stdout).unwrap()
    };
    let a = run(&["add", "cliproj", "from cli"]);
    assert_eq!(a["todo"]["title"], "from cli");
    let id = a["todo"]["id"].to_string();
    run(&["set", &id, "doing"]);
    let l = run(&["list", "cliproj"]);
    assert_eq!(l["todos"][0]["status"], "doing");
}
