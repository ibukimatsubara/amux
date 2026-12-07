// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

// Subscription usage: amux-todo reads the Codex usage from `codex app-server`
// and the Claude Code usage that its statusLine saved, and sends both to the
// subscribers as one "usage" event.

use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Write};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::sync::{Mutex, MutexGuard};
use std::thread;
use std::time::{Duration, Instant};

const BIN: &str = env!("CARGO_BIN_EXE_amux-todo");

static SERIAL: Mutex<()> = Mutex::new(());

struct Env {
    home: PathBuf,
    tmpdir: PathBuf,
    bin: PathBuf,
    _serial: MutexGuard<'static, ()>,
}

impl Env {
    fn new(name: &str) -> Env {
        let serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        let root = PathBuf::from(format!("/tmp/au-{}-{}", name, std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let home = root.join("home");
        let tmpdir = root.join("t");
        let bin = root.join("bin");
        for dir in [&home, &tmpdir, &bin] {
            std::fs::create_dir_all(dir).unwrap();
        }
        Env {
            home,
            tmpdir,
            bin,
            _serial: serial,
        }
    }

    fn socket(&self) -> PathBuf {
        let uid = unsafe { libc::getuid() };
        self.tmpdir.join(format!("amux-{uid}")).join("todo.sock")
    }

    // Only the fake codex (when there is one) and the system tools are found.
    fn command(&self) -> Command {
        let mut c = Command::new(BIN);
        c.env("HOME", &self.home)
            .env("XDG_DATA_HOME", self.home.join(".local/share"))
            .env("TMUX_TMPDIR", &self.tmpdir)
            .env("PATH", format!("{}:/usr/bin:/bin", self.bin.display()))
            .env_remove("CLAUDE_CONFIG_DIR");
        c
    }

    fn start(&self) -> Server {
        let child = self.command().arg("serve").spawn().unwrap();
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

    // A stand-in for `codex app-server`: it answers each JSON-RPC request
    // line from the replies given by method, and records the methods asked.
    fn fake_codex(&self, replies: Value) {
        let script = format!(
            r#"#!/usr/bin/env python3
import json, sys
replies = json.loads({replies:?})
assert sys.argv[1] == "app-server", sys.argv
for line in sys.stdin:
    msg = json.loads(line)
    with open({log:?}, "a") as f:
        f.write(msg["method"] + "\n")
    if "id" not in msg:
        continue
    reply = replies.get(msg["method"], {{"result": {{}}}})
    # Codex 0.150.0 takes no params for this request and refuses {{}}.
    if msg["method"] == "account/rateLimits/read" and "params" in msg:
        reply = {{"error": {{"code": -32600, "message": "invalid type: map, expected unit"}}}}
    if reply == "hang":
        continue
    reply = dict(reply, id=msg["id"], jsonrpc="2.0")
    sys.stdout.write(json.dumps(reply) + "\n")
    sys.stdout.flush()
"#,
            replies = replies.to_string(),
            log = self.home.join("codex-methods").display().to_string(),
        );
        let path = self.bin.join("codex");
        std::fs::write(&path, script).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    }

    // Claude Code runs the statusLine command with this input on stdin.
    fn statusline(&self, input: &Value) -> Output {
        let mut child = self
            .command()
            .arg("statusline")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .unwrap();
        child
            .stdin
            .take()
            .unwrap()
            .write_all(input.to_string().as_bytes())
            .unwrap();
        child.wait_with_output().unwrap()
    }
}

struct Server {
    child: Child,
    socket: PathBuf,
}

impl Server {
    fn subscribe(&self) -> Conn {
        let stream = UnixStream::connect(&self.socket).unwrap();
        stream
            .set_read_timeout(Some(Duration::from_secs(30)))
            .unwrap();
        let mut conn = Conn {
            writer: stream.try_clone().unwrap(),
            reader: BufReader::new(stream),
        };
        conn.writer.write_all(b"{\"op\":\"subscribe\"}\n").unwrap();
        conn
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
    fn recv_usage(&mut self) -> Value {
        loop {
            let mut line = String::new();
            self.reader.read_line(&mut line).expect("no usage event");
            assert!(line.ends_with('\n'), "no usage event: {line:?}");
            let event: Value = serde_json::from_str(&line).unwrap();
            if event["event"] == "usage" {
                return event;
            }
        }
    }
}

fn now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs() as i64
}

fn write(path: &Path, body: &str) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, body).unwrap();
}

fn status_line(command: &str) -> String {
    json!({"statusLine": {"type": "command", "command": command}}).to_string()
}

fn service<'a>(event: &'a Value, name: &str) -> Option<&'a Value> {
    event["services"]
        .as_array()
        .unwrap()
        .iter()
        .find(|s| s["name"] == name)
}

// The used share is a whole percent, rounded.
fn windows(service: &Value) -> Vec<(i64, i64, i64)> {
    service["windows"]
        .as_array()
        .unwrap()
        .iter()
        .map(|w| {
            (
                w["minutes"].as_i64().unwrap(),
                w["used"].as_i64().expect("used is not a whole number"),
                w["resets_at"].as_i64().unwrap(),
            )
        })
        .collect()
}

fn signed_in() -> Value {
    json!({"result": {"account": {"type": "chatgpt", "planType": "pro"}, "requiresOpenaiAuth": true}})
}

fn limits(primary: Value, secondary: Value) -> Value {
    json!({"result": {
        "rateLimits": {"limitId": "other", "primary": {"usedPercent": 1, "windowDurationMins": 60, "resetsAt": 1}},
        "rateLimitsByLimitId": {
            "other": {"limitId": "other", "primary": {"usedPercent": 1, "windowDurationMins": 60, "resetsAt": 1}},
            "codex": {"limitId": "codex", "primary": primary, "secondary": secondary}
        }
    }})
}

fn claude_input(project: &Path, rate_limits: Value) -> Value {
    json!({
        "session_id": "11111111-1111-4111-8111-111111111111",
        "cwd": project,
        "workspace": {"current_dir": project, "project_dir": project},
        "model": {"id": "claude-opus-5-5", "display_name": "Opus"},
        "rate_limits": rate_limits
    })
}

// The statusLine amux gives Claude Code runs the user's own statusLine with
// the same input and prints what it prints, and saves the rate limits.
#[test]
fn statusline_runs_the_users_own_and_keeps_its_output() {
    let env = Env::new("sl-own");
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    write(
        &env.home.join(".claude/settings.json"),
        &status_line("cat >\"$HOME/seen\"; printf 'user line'"),
    );
    let input = claude_input(
        &project,
        json!({"five_hour": {"used_percentage": 7, "resets_at": now() + 3600}}),
    );
    let out = env.statusline(&input);
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    assert_eq!(String::from_utf8_lossy(&out.stdout), "user line");
    let seen: Value =
        serde_json::from_str(&std::fs::read_to_string(env.home.join("seen")).unwrap()).unwrap();
    assert_eq!(seen, input, "the user's statusLine got other input");

    // Claude Code hides the output of a statusLine that fails.
    write(
        &env.home.join(".claude/settings.json"),
        &status_line("printf partial; exit 3"),
    );
    let out = env.statusline(&input);
    assert_eq!(out.status.code(), Some(3), "the user's statusLine failed, amux's did not");
    assert_eq!(String::from_utf8_lossy(&out.stdout), "partial");
}

// Like Claude Code: the project's local settings, then the project's shared
// settings, then the user's settings. Without any, nothing is printed.
#[test]
fn statusline_takes_the_users_own_in_claude_code_order() {
    let env = Env::new("sl-order");
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    let input = claude_input(&project, json!(null));
    let run = || String::from_utf8_lossy(&env.statusline(&input).stdout).to_string();

    assert_eq!(run(), "", "printed without a statusLine of the user's");
    write(&env.home.join(".claude/settings.json"), &status_line("printf user"));
    assert_eq!(run(), "user");
    write(&project.join(".claude/settings.json"), &status_line("printf project"));
    assert_eq!(run(), "project");
    write(&project.join(".claude/settings.local.json"), &status_line("printf local"));
    assert_eq!(run(), "local");
}

// Codex: the codex limit of `account/rateLimits/read`, read at start. Claude:
// the last rate limits a statusLine saw; an input without them keeps them.
#[test]
fn usage_event_has_codex_and_claude_windows() {
    let env = Env::new("both");
    let t = now();
    env.fake_codex(json!({
        "account/read": signed_in(),
        "account/rateLimits/read": limits(
            json!({"usedPercent": 7, "windowDurationMins": 300, "resetsAt": t + 3 * 3600}),
            json!({"usedPercent": 92, "windowDurationMins": 10080, "resetsAt": t + 3 * 86400}),
        ),
    }));
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    let out = env.statusline(&claude_input(
        &project,
        json!({
            "five_hour": {"used_percentage": 12.5, "resets_at": t + 7200},
            "seven_day": {"used_percentage": 40, "resets_at": t + 2 * 86400}
        }),
    ));
    assert!(out.status.success());
    assert!(env.statusline(&claude_input(&project, json!(null))).status.success());

    let server = env.start();
    let mut first = server.subscribe();
    let event = first.recv_usage();
    let names: Vec<&str> = event["services"]
        .as_array()
        .unwrap()
        .iter()
        .map(|s| s["name"].as_str().unwrap())
        .collect();
    assert_eq!(names, ["codex", "claude"], "{event}");
    let codex = service(&event, "codex").unwrap();
    assert_eq!(codex["failed"], false, "{event}");
    assert_eq!(
        windows(codex),
        [(300, 7, t + 3 * 3600), (10080, 92, t + 3 * 86400)],
        "{event}"
    );
    let claude = service(&event, "claude").unwrap();
    assert_eq!(claude["failed"], false, "{event}");
    assert_eq!(
        windows(claude),
        [(300, 13, t + 7200), (10080, 40, t + 2 * 86400)],
        "{event}"
    );
    let methods = std::fs::read_to_string(env.home.join("codex-methods")).unwrap();
    assert_eq!(
        methods.lines().collect::<Vec<_>>(),
        ["initialize", "initialized", "account/read", "account/rateLimits/read"]
    );

    // A later subscriber gets the same usage without another read.
    assert_eq!(server.subscribe().recv_usage(), event);
    assert_eq!(std::fs::read_to_string(env.home.join("codex-methods")).unwrap(), methods);
    drop(first);
}

// Codex without a ChatGPT login and Claude Code that has not run through amux
// are not shown at all.
#[test]
fn services_without_usage_are_left_out() {
    let env = Env::new("absent");
    env.fake_codex(json!({"account/read": {"result": {"account": null, "requiresOpenaiAuth": true}}}));
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    env.statusline(&claude_input(
        &project,
        json!({"seven_day": {"used_percentage": 40, "resets_at": now() + 86400}}),
    ));
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert!(service(&event, "codex").is_none(), "{event}");
    assert_eq!(windows(service(&event, "claude").unwrap()).len(), 1, "{event}");
}

// Codex signed in with an API key has no subscription usage.
#[test]
fn codex_with_an_api_key_is_left_out() {
    let env = Env::new("apikey");
    env.fake_codex(json!({
        "account/read": {"result": {"account": {"type": "apiKey"}, "requiresOpenaiAuth": true}},
        "account/rateLimits/read": limits(
            json!({"usedPercent": 7, "windowDurationMins": 300, "resetsAt": now() + 3600}),
            json!(null),
        ),
    }));
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    env.statusline(&claude_input(
        &project,
        json!({"seven_day": {"used_percentage": 40, "resets_at": now() + 86400}}),
    ));
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert!(service(&event, "codex").is_none(), "{event}");
}

// A read that fails marks the service failed instead of leaving it out.
#[test]
fn a_failed_codex_read_is_marked_failed() {
    let env = Env::new("fail");
    env.fake_codex(json!({
        "account/read": signed_in(),
        "account/rateLimits/read": {"error": {"code": -32603, "message": "network down"}},
    }));
    let server = env.start();
    let event = server.subscribe().recv_usage();
    let codex = service(&event, "codex").expect("no codex in the usage");
    assert_eq!(codex["failed"], true, "{event}");
    assert!(windows(codex).is_empty(), "{event}");
}

// A codex app-server that never answers is given up on, so the usage keeps
// being read every five minutes.
#[test]
fn a_codex_that_does_not_answer_is_marked_failed() {
    let env = Env::new("hang");
    env.fake_codex(json!({"account/read": signed_in(), "account/rateLimits/read": "hang"}));
    let server = env.start();
    let started = Instant::now();
    let event = server.subscribe().recv_usage();
    assert_eq!(service(&event, "codex").unwrap()["failed"], true, "{event}");
    assert!(started.elapsed() < Duration::from_secs(30));
}

impl Env {
    // A stand-in for `agy -p /usage --output-format json`, run in a folder of
    // its own: it prints the reply, or with "login" asks for a sign-in on
    // stderr and waits like the real CLI.
    fn fake_agy(&self, reply: &str) {
        let script = format!(
            r#"#!/usr/bin/env python3
import os, sys, time
assert sys.argv[1:] == ["-p", "/usage", "--output-format", "json"], sys.argv
with open({log:?}, "a") as f:
    f.write(os.getcwd() + "\n")
reply = {reply:?}
if reply == "login":
    sys.stderr.write("Authentication required. Open the link to sign in.\n")
    sys.stderr.flush()
    time.sleep(100)
sys.stdout.write(reply)
"#,
            log = self.home.join("agy-dirs").display().to_string(),
            reply = reply,
        );
        let path = self.bin.join("agy");
        std::fs::write(&path, script).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    }

    // A stand-in for curl: it records its arguments and the headers it read
    // from stdin, and answers with the given HTTP status and body.
    fn fake_curl(&self, status: u16, body: &str) {
        let script = format!(
            r#"#!/usr/bin/env python3
import json, sys
args = sys.argv[1:]
headers = sys.stdin.read() if "@-" in args else ""
with open({log:?}, "w") as f:
    json.dump({{"args": args, "headers": headers}}, f)
out = {body:?}
for i, a in enumerate(args):
    if a in ("-w", "--write-out"):
        out += args[i + 1].replace("\\n", "\n").replace("%{{http_code}}", "{status}")
sys.stdout.write(out)
"#,
            log = self.home.join("curl-call").display().to_string(),
            body = body,
            status = status,
        );
        let path = self.bin.join("curl");
        std::fs::write(&path, script).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    }

    fn curl_call(&self) -> Value {
        serde_json::from_str(&std::fs::read_to_string(self.home.join("curl-call")).unwrap())
            .unwrap()
    }

    // OpenCode keeps its logins in the credential table of its database.
    fn opencode_login(&self, integration: &str, value: Value) {
        let path = self.home.join(".local/share/opencode/opencode.db");
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        let db = rusqlite::Connection::open(path).unwrap();
        db.execute_batch(
            "CREATE TABLE IF NOT EXISTS credential (id TEXT PRIMARY KEY, integration_id TEXT NOT NULL, \
             label TEXT, value TEXT NOT NULL, connector_id TEXT, method_id TEXT, active INTEGER, \
             time_created INTEGER, time_updated INTEGER)",
        )
        .unwrap();
        db.execute(
            "INSERT INTO credential (id, integration_id, label, value, active) VALUES (?1, ?2, 'Personal', ?3, 1)",
            rusqlite::params![format!("cred_{integration}"), integration, value.to_string()],
        )
        .unwrap();
    }
}

fn usage_names(event: &Value) -> Vec<&str> {
    event["services"]
        .as_array()
        .unwrap()
        .iter()
        .map(|s| s["name"].as_str().unwrap())
        .collect()
}

// Claude Code saved usage, so a usage event is sent even when the service
// under test is left out.
fn with_claude(env: &Env) {
    let project = env.home.join("proj");
    std::fs::create_dir_all(&project).unwrap();
    env.statusline(&claude_input(
        &project,
        json!({"seven_day": {"used_percentage": 40, "resets_at": now() + 86400}}),
    ));
}

const AGY_USAGE: &str = r#"{"conversation_id":"","status":"SUCCESS","response":"","command":{"name":"usage","data":{"groups":[
{"name":"Gemini Models","buckets":[
 {"id":"gemini-weekly","window":"weekly","remaining_fraction":0.9659702777862549,"reset_time":"2026-12-13T06:04:25Z"},
 {"id":"gemini-5h","window":"5h","remaining_fraction":0.879,"reset_time":"2026-12-06T11:04:25Z"}]},
{"name":"Claude and GPT models","buckets":[
 {"id":"3p-weekly","window":"weekly","remaining_fraction":0.25,"reset_time":"2026-12-07T00:00:00Z"},
 {"id":"3p-5h","window":"5h","remaining_fraction":0.876,"reset_time":"2026-12-06T12:04:25Z"}]}]}}}"#;

// Antigravity CLI: of its model groups, the most used one in each of the five
// hours and the week, even if their displayed percentages are the same.
#[test]
fn usage_event_has_the_antigravity_windows() {
    let env = Env::new("agy");
    env.fake_agy(AGY_USAGE);
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert_eq!(usage_names(&event), ["agy"], "{event}");
    let agy = service(&event, "agy").unwrap();
    assert_eq!(agy["failed"], false, "{event}");
    assert_eq!(
        windows(agy),
        [(300, 12, 1796558665), (10080, 75, 1796601600)],
        "{event}"
    );
    let dir = std::fs::read_to_string(env.home.join("agy-dirs")).unwrap();
    assert!(
        !dir.trim_end().starts_with(env.home.to_str().unwrap()),
        "agy ran in the home folder: {dir}"
    );
}

// An Antigravity CLI that is not signed in waits for a sign-in; it is not
// shown and does not hold up the read.
#[test]
fn antigravity_without_a_login_is_left_out() {
    let env = Env::new("agy-login");
    env.fake_agy("login");
    with_claude(&env);
    let server = env.start();
    let started = Instant::now();
    let event = server.subscribe().recv_usage();
    assert!(service(&event, "agy").is_none(), "{event}");
    assert!(started.elapsed() < Duration::from_secs(30));
}

#[test]
fn a_failed_antigravity_read_is_marked_failed() {
    let env = Env::new("agy-fail");
    env.fake_agy(r#"{"status":"ERROR","command":null}"#);
    let server = env.start();
    let event = server.subscribe().recv_usage();
    let agy = service(&event, "agy").expect("no agy in the usage");
    assert_eq!(agy["failed"], true, "{event}");
    assert!(windows(agy).is_empty(), "{event}");
}

const GO_USAGE: &str = r#"{"usage":{"rolling":{"status":"ok","percent":1,"resetsAt":"2026-12-06T12:39:42.000Z"},"weekly":{"status":"rate-limited","percent":99,"resetsAt":"2026-12-07T00:00:00.000Z"},"monthly":{"status":"ok","percent":90,"resetsAt":"2026-12-20T11:40:14.000Z"}}}"#;

// OpenCode Go: the five hours, the week and the month from the usage API,
// asked with the OpenCode login. The key goes on stdin, not the command line.
#[test]
fn usage_event_has_the_opencode_go_windows() {
    let env = Env::new("go");
    env.opencode_login(
        "opencode",
        json!({"type": "oauth", "access": "st_secret", "refresh": "rt_x", "expires": 4102444800000i64,
               "metadata": {"orgID": "org_1", "server": "https://opencode.ai/console"}}),
    );
    env.fake_curl(200, GO_USAGE);
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert_eq!(usage_names(&event), ["opencode"], "{event}");
    let go = service(&event, "opencode").unwrap();
    assert_eq!(go["failed"], false, "{event}");
    assert_eq!(
        windows(go),
        [(300, 1, 1796560782), (10080, 100, 1796601600), (43200, 90, 1797766814)],
        "{event}"
    );
    let call = env.curl_call();
    assert_eq!(call["args"][0], "--disable", "curl can load the user's config");
    let args = call["args"].to_string();
    assert!(args.contains("https://opencode.ai/zen/go/v1/usage"), "{call}");
    assert!(!args.contains("st_secret"), "the key is on the command line: {call}");
    let headers = call["headers"].as_str().unwrap();
    assert!(headers.contains("Authorization: Bearer st_secret"), "{call}");
    assert!(headers.contains("X-OpenCode-Org-Id: org_1"), "{call}");
}

// A key for OpenCode Go alone is used as it is.
#[test]
fn opencode_go_reads_with_an_api_key() {
    let env = Env::new("go-key");
    env.opencode_login("opencode-go", json!({"type": "api", "key": "sk_go"}));
    env.fake_curl(200, GO_USAGE);
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert_eq!(service(&event, "opencode").unwrap()["failed"], false, "{event}");
    let call = env.curl_call();
    assert!(call["headers"].as_str().unwrap().contains("Authorization: Bearer sk_go"), "{call}");
}

// Without an OpenCode login, or with one that has no Go subscription, OpenCode
// Go is not shown; a rejected key is a failed read.
#[test]
fn opencode_go_without_a_subscription_is_left_out() {
    let env = Env::new("go-none");
    with_claude(&env);
    env.fake_curl(200, GO_USAGE);
    let path = env.home.join(".local/share/opencode/opencode.db");
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    rusqlite::Connection::open(path)
        .unwrap()
        .execute_batch("CREATE TABLE session (id TEXT PRIMARY KEY)")
        .unwrap();
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert!(service(&event, "opencode").is_none(), "{event}");
    drop(server);

    env.opencode_login("opencode-go", json!({"type": "api", "key": "sk_go"}));
    env.fake_curl(
        403,
        r#"{"type":"error","error":{"type":"EntitlementError","message":"OpenCode Go subscription required."}}"#,
    );
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert!(service(&event, "opencode").is_none(), "{event}");
    drop(server);

    env.fake_curl(401, r#"{"type":"error","error":{"type":"AuthError"}}"#);
    let server = env.start();
    let event = server.subscribe().recv_usage();
    assert_eq!(service(&event, "opencode").unwrap()["failed"], true, "{event}");
}

#[test]
fn unreadable_opencode_db_is_marked_failed() {
    let env = Env::new("go-db-error");
    with_claude(&env);
    write(
        &env.home.join(".local/share/opencode/opencode.db"),
        "this is not a database",
    );
    let server = env.start();
    let event = server.subscribe().recv_usage();
    let go = service(&event, "opencode").expect("OpenCode Go read failure was hidden");
    assert_eq!(go["failed"], true, "{event}");
}

#[test]
fn opencode_db_path_error_is_marked_failed() {
    let env = Env::new("go-db-path-error");
    with_claude(&env);
    let path = env.home.join(".local/share/opencode/opencode.db");
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::os::unix::fs::symlink(&path, &path).unwrap();
    let server = env.start();
    let event = server.subscribe().recv_usage();
    let go = service(&event, "opencode").expect("OpenCode Go path error was hidden");
    assert_eq!(go["failed"], true, "{event}");
}
