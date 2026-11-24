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
        c.env("HOME", &self.home).env("TMUX_TMPDIR", &self.tmpdir);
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

    // The next todos event, past the project list events.
    fn recv_todos(&mut self) -> Value {
        loop {
            let v = self.recv();
            if v["event"] != "projects" {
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
