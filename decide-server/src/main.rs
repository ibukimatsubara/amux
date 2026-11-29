// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

mod http;

use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::fs::DirBuilderExt;
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::{self, Command};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const DEFAULT_LISTEN: &str = "127.0.0.1:8790";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub(crate) enum State {
    Ai,
    Human,
    Answered,
}

impl State {
    fn from_db(value: &str) -> State {
        match value {
            "ai" => State::Ai,
            "human" => State::Human,
            "answered" => State::Answered,
            other => panic!("unknown state in database: {other}"),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub(crate) struct Decision {
    pub(crate) id: i64,
    pub(crate) pane: String,
    pub(crate) server_socket: String,
    pub(crate) server_pid: i64,
    pub(crate) todo_id: Option<i64>,
    pub(crate) question: String,
    pub(crate) context: String,
    pub(crate) options: Vec<String>,
    pub(crate) recommended: Option<String>,
    pub(crate) state: State,
    pub(crate) answer: Option<String>,
    pub(crate) comment: Option<String>,
    pub(crate) answered_by: Option<String>,
    pub(crate) created_at: u64,
    pub(crate) answered_at: Option<u64>,
    pub(crate) delivered_at: Option<u64>,
}

pub(crate) struct Shared {
    conn: Mutex<Connection>,
    listen: String,
    hooks: Vec<String>,
    watchers: Mutex<Vec<UnixStream>>,
}

#[derive(Debug, Deserialize)]
struct AskRequest {
    pane: String,
    server_socket: String,
    server_pid: i64,
    question: String,
    context: String,
    options: Vec<String>,
    #[serde(default)]
    recommended: Option<String>,
    #[serde(default)]
    todo_id: Option<i64>,
}

#[derive(Debug, Deserialize, Default)]
struct Settings {
    #[serde(default)]
    decide: Decide,
}

#[derive(Debug, Deserialize, Default)]
struct Decide {
    #[serde(default)]
    listen: Option<String>,
    #[serde(default)]
    hooks: Vec<String>,
}

struct Config {
    listen: String,
    hooks: Vec<String>,
}

fn main() {
    let mut args = env::args().skip(1);
    let command = args.next().unwrap_or_else(|| usage());
    let code = match command.as_str() {
        "serve" => match serve() {
            Ok(()) => 0,
            Err(err) => {
                eprintln!("amux-decide: {err}");
                1
            }
        },
        "ask" => ask(args),
        _ => usage(),
    };
    process::exit(code);
}

fn usage() -> ! {
    eprintln!("usage: amux-decide serve");
    eprintln!(
        "       amux-decide ask --question Q --context C --option A [--option B] \
         [--recommended B] [--todo-id N]"
    );
    process::exit(2);
}

fn config() -> Config {
    let path = PathBuf::from(env::var_os("HOME").expect("HOME is not set"))
        .join(".config/amux/settings.json");
    let settings: Settings = fs::read_to_string(&path)
        .ok()
        .and_then(|text| serde_json::from_str(&text).ok())
        .unwrap_or_default();
    Config {
        listen: settings
            .decide
            .listen
            .filter(|listen| !listen.is_empty())
            .unwrap_or_else(|| DEFAULT_LISTEN.to_string()),
        hooks: settings.decide.hooks,
    }
}

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

fn socket_path() -> PathBuf {
    let base = env::var_os("TMUX_TMPDIR")
        .filter(|value| !value.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let uid = unsafe { libc::getuid() };
    base.join(format!("amux-{uid}")).join("decide.sock")
}

fn db_path() -> PathBuf {
    PathBuf::from(env::var_os("HOME").expect("HOME is not set"))
        .join(".local/state/amux/decide.db")
}

fn ensure_socket_dir(path: &Path) -> io::Result<()> {
    if let Some(dir) = path.parent() {
        if !dir.exists() {
            fs::DirBuilder::new().mode(0o700).create(dir)?;
        }
    }
    Ok(())
}

fn ensure_parent(path: &Path) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    Ok(())
}

fn lock_db(path: &Path) -> io::Result<File> {
    let mut lock_path = path.as_os_str().to_owned();
    lock_path.push(".lock");
    let lock = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .open(PathBuf::from(lock_path))?;
    if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(lock)
}

fn serve() -> Result<(), Box<dyn std::error::Error>> {
    let config = config();
    let db_path = db_path();
    ensure_parent(&db_path)?;
    let _lock = match lock_db(&db_path) {
        Ok(lock) => lock,
        Err(err) if err.kind() == io::ErrorKind::WouldBlock => {
            return Err("already running".into());
        }
        Err(err) => return Err(err.into()),
    };

    let socket_path = socket_path();
    if socket_path.exists() {
        if UnixStream::connect(&socket_path).is_ok() {
            return Err("already running".into());
        }
        fs::remove_file(&socket_path)?;
    }
    ensure_socket_dir(&socket_path)?;

    let conn = Connection::open(&db_path)?;
    conn.pragma_update(None, "journal_mode", "WAL")?;
    conn.busy_timeout(Duration::from_millis(100))?;
    conn.execute_batch(
        "CREATE TABLE IF NOT EXISTS decisions (
            id INTEGER PRIMARY KEY,
            pane TEXT NOT NULL,
            server_socket TEXT NOT NULL,
            server_pid INTEGER NOT NULL,
            todo_id INTEGER,
            question TEXT NOT NULL,
            context TEXT NOT NULL,
            options TEXT NOT NULL,
            recommended TEXT,
            state TEXT NOT NULL,
            answer TEXT,
            comment TEXT,
            answered_by TEXT,
            created_at INTEGER NOT NULL,
            answered_at INTEGER,
            delivered_at INTEGER
        )",
    )?;

    // Pick the answers to send again before HTTP starts taking requests, so that an
    // answer arriving right after startup is not sent twice.
    let undelivered = load_answered_undelivered(&conn)?;

    let http_server = tiny_http::Server::http(&config.listen)
        .map_err(|err| io::Error::other(format!("listen {}: {err}", config.listen)))?;

    let shared = Arc::new(Shared {
        conn: Mutex::new(conn),
        listen: config.listen,
        hooks: config.hooks,
        watchers: Mutex::new(Vec::new()),
    });

    {
        let shared = Arc::clone(&shared);
        thread::spawn(move || redeliver(&shared, undelivered));
    }
    {
        let shared = Arc::clone(&shared);
        thread::spawn(move || http::serve(shared, http_server));
    }

    let listener = UnixListener::bind(&socket_path)?;
    for stream in listener.incoming() {
        match stream {
            Ok(stream) => {
                let shared = Arc::clone(&shared);
                thread::spawn(move || {
                    if let Err(err) = handle_ask(stream, shared) {
                        eprintln!("amux-decide: ask: {err}");
                    }
                });
            }
            Err(err) => eprintln!("amux-decide: accept: {err}"),
        }
    }
    Ok(())
}

fn handle_ask(stream: UnixStream, shared: Arc<Shared>) -> io::Result<()> {
    let mut reader = BufReader::new(stream.try_clone()?);
    let mut line = String::new();
    if reader.read_line(&mut line)? == 0 {
        return Ok(());
    }
    let value: Value = match serde_json::from_str(&line) {
        Ok(value) => value,
        Err(err) => {
            let mut stream = stream;
            writeln!(stream, "{}", json!({"error": err.to_string()}))?;
            stream.flush()?;
            return Ok(());
        }
    };
    if value.get("op").and_then(Value::as_str) == Some("notify") {
        if let Some(body) = value.get("body") {
            http::notify(Arc::clone(&shared), body.clone());
        }
        return Ok(());
    }
    if value.get("op").and_then(Value::as_str) == Some("watch") {
        handle_watch(stream, &shared)?;
        return Ok(());
    }
    let request: AskRequest = match serde_json::from_value(value) {
        Ok(request) => request,
        Err(err) => {
            let mut stream = stream;
            writeln!(stream, "{}", json!({"error": err.to_string()}))?;
            stream.flush()?;
            return Ok(());
        }
    };
    let id = {
        let conn = shared.conn.lock().unwrap();
        insert_decision(&conn, &request).map_err(io::Error::other)?
    };
    {
        let mut stream = stream;
        writeln!(stream, "{}", json!({"id": id}))?;
        stream.flush()?;
    }
    http::hook(Arc::clone(&shared), id);
    Ok(())
}

fn watch_line(shared: &Shared) -> String {
    let human: i64 = {
        let conn = shared.conn.lock().unwrap();
        conn.query_row(
            "SELECT COUNT(*) FROM decisions WHERE state = 'human'",
            [],
            |row| row.get(0),
        )
        .unwrap_or(0)
    };
    format!("{}\n", json!({"human": human, "listen": shared.listen}))
}

fn handle_watch(stream: UnixStream, shared: &Shared) -> io::Result<()> {
    stream.set_nonblocking(true)?;
    let mut watchers = shared.watchers.lock().unwrap();
    watchers.push(stream);
    let line = watch_line(shared);
    let watcher = watchers.last_mut().expect("watcher was just pushed");
    if watcher
        .write_all(line.as_bytes())
        .and_then(|()| watcher.flush())
        .is_err()
    {
        watchers.pop();
    }
    Ok(())
}

pub(crate) fn watch_broadcast(shared: &Shared) {
    let line = watch_line(shared);
    let mut watchers = shared.watchers.lock().unwrap();
    watchers.retain_mut(|watcher| {
        watcher
            .write_all(line.as_bytes())
            .and_then(|()| watcher.flush())
            .is_ok()
    });
}

fn insert_decision(conn: &Connection, request: &AskRequest) -> rusqlite::Result<i64> {
    let options = serde_json::to_string(&request.options).expect("options serialize");
    conn.execute(
        "INSERT INTO decisions
            (pane, server_socket, server_pid, todo_id, question, context, options, recommended,
             state, created_at)
         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, 'ai', ?9)",
        params![
            request.pane,
            request.server_socket,
            request.server_pid,
            request.todo_id,
            request.question,
            request.context,
            options,
            request.recommended,
            now() as i64
        ],
    )?;
    Ok(conn.last_insert_rowid())
}

fn row_to_decision(row: &rusqlite::Row) -> rusqlite::Result<Decision> {
    let options: String = row.get(7)?;
    let state: String = row.get(9)?;
    Ok(Decision {
        id: row.get(0)?,
        pane: row.get(1)?,
        server_socket: row.get(2)?,
        server_pid: row.get(3)?,
        todo_id: row.get(4)?,
        question: row.get(5)?,
        context: row.get(6)?,
        options: serde_json::from_str(&options).unwrap_or_default(),
        recommended: row.get(8)?,
        state: State::from_db(&state),
        answer: row.get(10)?,
        comment: row.get(11)?,
        answered_by: row.get(12)?,
        created_at: row.get::<_, i64>(13)? as u64,
        answered_at: row.get::<_, Option<i64>>(14)?.map(|value| value as u64),
        delivered_at: row.get::<_, Option<i64>>(15)?.map(|value| value as u64),
    })
}

const SELECT_COLUMNS: &str = "id, pane, server_socket, server_pid, todo_id, question, context, \
     options, recommended, state, answer, comment, answered_by, created_at, answered_at, \
     delivered_at";

pub(crate) fn load_decision(conn: &Connection, id: i64) -> rusqlite::Result<Option<Decision>> {
    let sql = format!("SELECT {SELECT_COLUMNS} FROM decisions WHERE id = ?1");
    let mut stmt = conn.prepare(&sql)?;
    let mut rows = stmt.query_map(params![id], row_to_decision)?;
    match rows.next() {
        Some(row) => Ok(Some(row?)),
        None => Ok(None),
    }
}

pub(crate) fn load_decisions(conn: &Connection) -> rusqlite::Result<Vec<Decision>> {
    // The cards for the human come first, then ai and answered, oldest first in a state.
    let sql = format!(
        "SELECT {SELECT_COLUMNS} FROM decisions
         ORDER BY CASE state WHEN 'human' THEN 0 WHEN 'ai' THEN 1 ELSE 2 END, id"
    );
    let mut stmt = conn.prepare(&sql)?;
    let rows = stmt.query_map([], row_to_decision)?;
    rows.collect()
}

fn load_answered_undelivered(conn: &Connection) -> rusqlite::Result<Vec<i64>> {
    let mut stmt = conn.prepare(
        "SELECT id FROM decisions
         WHERE state = 'answered' AND delivered_at IS NULL ORDER BY id",
    )?;
    let rows = stmt.query_map([], |row| row.get(0))?;
    rows.collect()
}

fn redeliver(shared: &Arc<Shared>, ids: Vec<i64>) {
    for id in ids {
        deliver(shared, id);
    }
}

pub(crate) fn deliver_async(shared: Arc<Shared>, id: i64) {
    thread::spawn(move || deliver(&shared, id));
}

fn deliver(shared: &Arc<Shared>, id: i64) {
    let card = {
        let conn = shared.conn.lock().unwrap();
        match load_decision(&conn, id) {
            Ok(Some(card)) => card,
            _ => return,
        }
    };
    if !deliver_to_pane(&card) {
        return;
    }
    let conn = shared.conn.lock().unwrap();
    let _ = conn.execute(
        "UPDATE decisions SET delivered_at = ?1 WHERE id = ?2",
        params![now() as i64, id],
    );
}

fn deliver_to_pane(card: &Decision) -> bool {
    if !pane_is_the_asker(card) {
        return false;
    }
    let mut text = format!(
        "判断 #{}: {}（{}）",
        card.id,
        card.answer.as_deref().unwrap_or(""),
        card.answered_by.as_deref().unwrap_or("")
    );
    if let Some(comment) = card.comment.as_deref() {
        if !comment.is_empty() {
            text.push_str(&format!("。コメント: {comment}"));
        }
    }
    // send-keys treats a line break as Enter, so an option copied from a multi-line prompt
    // would be cut short. Flatten the whole text but keep the stored answer as it is.
    let text = text.replace(['\r', '\n'], " ");
    send_keys(card, &["-l", text.as_str()]) && send_keys(card, &["Enter"])
}

// A restarted amux hands out pane ids again, so the pid of the server that asked has to
// match too; otherwise the card stays undelivered for a pane that is closed.
fn pane_is_the_asker(card: &Decision) -> bool {
    match Command::new("amux")
        .arg("-S")
        .arg(&card.server_socket)
        .args(["display", "-p", "-t"])
        .arg(&card.pane)
        .arg("#{pane_id} #{pid}")
        .output()
    {
        Ok(output) if output.status.success() => {
            String::from_utf8_lossy(&output.stdout).trim()
                == format!("{} {}", card.pane, card.server_pid)
        }
        _ => false,
    }
}

// amux started with -L listens on a named socket, so the card has to remember which
// socket its pane belongs to.
fn send_keys(card: &Decision, extra: &[&str]) -> bool {
    let mut args = vec![
        "-S",
        card.server_socket.as_str(),
        "send-keys",
        "-t",
        card.pane.as_str(),
    ];
    args.extend_from_slice(extra);
    Command::new("amux")
        .args(&args)
        .status()
        .map(|status| status.success())
        .unwrap_or(false)
}

fn asker() -> Option<(String, i64, String)> {
    let pane = env::var("AMUX_PANE").ok().filter(|pane| !pane.is_empty());
    let amux = env::var("AMUX").ok();
    let fields: Vec<&str> = amux.as_deref().unwrap_or("").split(',').collect();
    let server_socket = fields.first().copied().filter(|socket| !socket.is_empty());
    let server_pid = fields.get(1).and_then(|pid| pid.parse::<i64>().ok());
    match (pane, server_socket, server_pid) {
        (Some(pane), Some(server_socket), Some(server_pid)) => {
            Some((pane, server_pid, server_socket.to_string()))
        }
        (None, _, _) => {
            eprintln!("amux-decide: AMUX_PANE is not set");
            None
        }
        _ => {
            eprintln!("amux-decide: AMUX is not set or has no server socket and pid");
            None
        }
    }
}

fn ask(mut args: impl Iterator<Item = String>) -> i32 {
    let Some((pane, server_pid, server_socket)) = asker() else {
        return 1;
    };

    let mut question = None;
    let mut context = None;
    let mut options = Vec::new();
    let mut recommended = None;
    let mut todo_id: Option<i64> = None;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--question" => question = args.next(),
            "--context" => context = args.next(),
            "--option" => {
                if let Some(option) = args.next() {
                    options.push(option);
                }
            }
            "--recommended" => recommended = args.next(),
            "--todo-id" => todo_id = args.next().and_then(|value| value.parse().ok()),
            _ => {
                eprintln!("amux-decide: unknown argument: {arg}");
                return 2;
            }
        }
    }

    let (Some(question), Some(context)) = (question, context) else {
        usage()
    };
    if options.is_empty() {
        usage();
    }

    let request = json!({
        "pane": pane,
        "server_socket": server_socket,
        "server_pid": server_pid,
        "question": question,
        "context": context,
        "options": options,
        "recommended": recommended,
        "todo_id": todo_id,
    });
    match run_client(request) {
        Ok(response) => {
            if let Ok(value) = serde_json::from_str::<Value>(&response) {
                if let Some(error) = value.get("error").and_then(Value::as_str) {
                    eprintln!("amux-decide: {error}");
                    return 1;
                }
            }
            print!("{response}");
            if !response.ends_with('\n') {
                println!();
            }
            0
        }
        Err(err) => {
            eprintln!("amux-decide: {err}");
            1
        }
    }
}

fn run_client(request: Value) -> Result<String, String> {
    let path = socket_path();
    let mut stream = UnixStream::connect(&path)
        .map_err(|err| format!("connect {}: {err}", path.display()))?;

    let mut line = serde_json::to_vec(&request).map_err(|err| err.to_string())?;
    line.push(b'\n');
    stream
        .write_all(&line)
        .and_then(|()| stream.flush())
        .map_err(|err| format!("send: {err}"))?;

    let mut response = String::new();
    match BufReader::new(stream).read_line(&mut response) {
        Ok(0) => Err("connection closed".to_string()),
        Ok(_) => Ok(response),
        Err(err) => Err(format!("receive: {err}")),
    }
}
