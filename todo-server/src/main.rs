use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::fs;
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process;
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread;

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
enum Status {
    Todo,
    Doing,
    Done,
}

impl Status {
    fn as_str(self) -> &'static str {
        match self {
            Status::Todo => "todo",
            Status::Doing => "doing",
            Status::Done => "done",
        }
    }

    fn from_db(value: &str) -> Status {
        match value {
            "todo" => Status::Todo,
            "doing" => Status::Doing,
            "done" => Status::Done,
            other => panic!("unknown status in database: {other}"),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
struct Todo {
    id: u64,
    project: String,
    title: String,
    status: Status,
}

#[derive(Debug, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
enum Request {
    Add { project: String, title: String },
    List { project: String },
    SetStatus { id: u64, status: Status },
    Subscribe,
}

#[derive(Clone, Serialize)]
struct TodosEvent {
    event: &'static str,
    project: String,
    todos: Vec<Todo>,
}

struct State {
    todos: BTreeMap<u64, Todo>,
    next_id: u64,
    subscribers: Vec<Sender<TodosEvent>>,
}

fn main() {
    let mut args = env::args().skip(1);
    let command = args.next().unwrap_or_else(|| usage());
    let code = match command.as_str() {
        "serve" => match serve() {
            Ok(()) => 0,
            Err(err) => {
                eprintln!("amux-todo: {err}");
                1
            }
        },
        "add" => {
            let project = args.next().unwrap_or_else(|| usage());
            let title = args.next().unwrap_or_else(|| usage());
            run_client(json!({"op": "add", "project": project, "title": title}))
        }
        "list" => {
            let project = args.next().unwrap_or_else(|| usage());
            run_client(json!({"op": "list", "project": project}))
        }
        "set" => {
            let id = args.next().unwrap_or_else(|| usage());
            let id: u64 = id.parse().unwrap_or_else(|_| usage());
            let status = args.next().unwrap_or_else(|| usage());
            run_client(json!({"op": "set_status", "id": id, "status": status}))
        }
        _ => usage(),
    };
    process::exit(code);
}

fn usage() -> ! {
    eprintln!("usage: amux-todo serve");
    eprintln!("       amux-todo add <project> <title>");
    eprintln!("       amux-todo list <project>");
    eprintln!("       amux-todo set <id> <status>");
    process::exit(2);
}

fn run_client(request: serde_json::Value) -> i32 {
    let path = socket_path();
    let mut stream = match UnixStream::connect(&path) {
        Ok(stream) => stream,
        Err(err) => {
            eprintln!("amux-todo: connect {}: {err}", path.display());
            return 1;
        }
    };

    let mut line = serde_json::to_vec(&request).expect("request serializes");
    line.push(b'\n');
    if let Err(err) = stream.write_all(&line).and_then(|()| stream.flush()) {
        eprintln!("amux-todo: send: {err}");
        return 1;
    }

    let mut response = String::new();
    if let Err(err) = BufReader::new(stream).read_line(&mut response) {
        eprintln!("amux-todo: receive: {err}");
        return 1;
    }
    let mut stdout = io::stdout().lock();
    let _ = stdout.write_all(response.as_bytes());
    let _ = stdout.flush();

    match serde_json::from_str::<serde_json::Value>(&response) {
        Ok(value) if value["ok"] == false => 1,
        Ok(_) => 0,
        Err(_) => 1,
    }
}

fn socket_path() -> PathBuf {
    match env::var_os("AMUX_TODO_SOCKET") {
        Some(path) => PathBuf::from(path),
        None => state_dir().join("todo.sock"),
    }
}

fn db_path() -> PathBuf {
    match env::var_os("AMUX_TODO_DB") {
        Some(path) => PathBuf::from(path),
        None => state_dir().join("todo.db"),
    }
}

fn state_dir() -> PathBuf {
    PathBuf::from(env::var_os("HOME").expect("HOME is not set")).join(".local/state/amux")
}

fn ensure_parent(path: &Path) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    Ok(())
}

fn serve() -> Result<(), Box<dyn std::error::Error>> {
    let socket_path = socket_path();
    let db_path = db_path();
    ensure_parent(&socket_path)?;
    ensure_parent(&db_path)?;

    let conn = Connection::open(&db_path)?;
    conn.pragma_update(None, "journal_mode", "WAL")?;
    conn.execute_batch(
        "CREATE TABLE IF NOT EXISTS todos (
            id INTEGER PRIMARY KEY,
            project TEXT NOT NULL,
            title TEXT NOT NULL,
            status TEXT NOT NULL
        )",
    )?;
    let (todos, next_id) = load_todos(&conn)?;

    let (save_tx, save_rx) = mpsc::channel();
    thread::spawn(move || saver(conn, save_rx));

    let state = Arc::new(Mutex::new(State {
        todos,
        next_id,
        subscribers: Vec::new(),
    }));

    let _ = fs::remove_file(&socket_path);
    let listener = UnixListener::bind(&socket_path)?;
    for stream in listener.incoming() {
        match stream {
            Ok(stream) => {
                let state = Arc::clone(&state);
                let save_tx = save_tx.clone();
                thread::spawn(move || {
                    if let Err(err) = handle_connection(stream, state, save_tx) {
                        eprintln!("amux-todo: connection: {err}");
                    }
                });
            }
            Err(err) => eprintln!("amux-todo: accept: {err}"),
        }
    }
    Ok(())
}

fn load_todos(conn: &Connection) -> rusqlite::Result<(BTreeMap<u64, Todo>, u64)> {
    let mut stmt = conn.prepare("SELECT id, project, title, status FROM todos ORDER BY id")?;
    let rows = stmt.query_map([], |row| {
        let status: String = row.get(3)?;
        Ok(Todo {
            id: row.get(0)?,
            project: row.get(1)?,
            title: row.get(2)?,
            status: Status::from_db(&status),
        })
    })?;

    let mut todos = BTreeMap::new();
    let mut max_id = 0;
    for row in rows {
        let todo = row?;
        max_id = max_id.max(todo.id);
        todos.insert(todo.id, todo);
    }
    Ok((todos, max_id + 1))
}

fn saver(mut conn: Connection, rx: Receiver<Todo>) {
    while let Ok(first) = rx.recv() {
        let mut batch = vec![first];
        while let Ok(todo) = rx.try_recv() {
            batch.push(todo);
        }
        if let Err(err) = save_batch(&mut conn, &batch) {
            eprintln!("amux-todo: save: {err}");
        }
    }
}

fn save_batch(conn: &mut Connection, batch: &[Todo]) -> rusqlite::Result<()> {
    let tx = conn.transaction()?;
    {
        let mut stmt = tx.prepare(
            "INSERT INTO todos (id, project, title, status) VALUES (?1, ?2, ?3, ?4)
             ON CONFLICT(id) DO UPDATE SET
                project = excluded.project,
                title = excluded.title,
                status = excluded.status",
        )?;
        for todo in batch {
            stmt.execute(params![
                todo.id,
                &todo.project,
                &todo.title,
                todo.status.as_str()
            ])?;
        }
    }
    tx.commit()
}

fn handle_connection(
    stream: UnixStream,
    state: Arc<Mutex<State>>,
    save_tx: Sender<Todo>,
) -> io::Result<()> {
    let mut reader = BufReader::new(stream.try_clone()?);
    let mut writer = stream;
    let mut line = String::new();

    loop {
        line.clear();
        if reader.read_line(&mut line)? == 0 {
            return Ok(());
        }

        let request = match serde_json::from_str::<Request>(&line) {
            Ok(request) => request,
            Err(err) => {
                send_json(
                    &mut writer,
                    &json!({"ok": false, "error": format!("invalid request: {err}")}),
                )?;
                continue;
            }
        };

        match request {
            Request::Add { project, title } => {
                let todo = {
                    let mut guard = state.lock().unwrap();
                    let todo = Todo {
                        id: guard.next_id,
                        project,
                        title,
                        status: Status::Todo,
                    };
                    guard.next_id += 1;
                    guard.todos.insert(todo.id, todo.clone());
                    publish(&mut guard, &todo.project);
                    let _ = save_tx.send(todo.clone());
                    todo
                };
                send_json(&mut writer, &json!({"ok": true, "todo": todo}))?;
            }
            Request::List { project } => {
                let todos: Vec<Todo> = {
                    let guard = state.lock().unwrap();
                    guard
                        .todos
                        .values()
                        .filter(|todo| todo.project == project)
                        .cloned()
                        .collect()
                };
                send_json(&mut writer, &json!({"ok": true, "todos": todos}))?;
            }
            Request::SetStatus { id, status } => {
                let updated = {
                    let mut guard = state.lock().unwrap();
                    match guard.todos.get_mut(&id) {
                        Some(todo) => {
                            todo.status = status;
                            let updated = todo.clone();
                            publish(&mut guard, &updated.project);
                            let _ = save_tx.send(updated.clone());
                            Some(updated)
                        }
                        None => None,
                    }
                };
                match updated {
                    Some(todo) => {
                        send_json(&mut writer, &json!({"ok": true, "todo": todo}))?;
                    }
                    None => {
                        send_json(
                            &mut writer,
                            &json!({"ok": false, "error": format!("todo {id} not found")}),
                        )?;
                    }
                }
            }
            Request::Subscribe => {
                subscribe(writer, &state);
                return Ok(());
            }
        }
    }
}

fn subscribe(mut stream: UnixStream, state: &Arc<Mutex<State>>) {
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        while let Ok(event) = rx.recv() {
            if send_json(&mut stream, &event).is_err() {
                break;
            }
        }
    });

    let mut guard = state.lock().unwrap();
    let projects: BTreeSet<String> = guard
        .todos
        .values()
        .map(|todo| todo.project.clone())
        .collect();
    for project in projects {
        let todos = guard
            .todos
            .values()
            .filter(|todo| todo.project == project)
            .cloned()
            .collect();
        let _ = tx.send(TodosEvent {
            event: "todos",
            project,
            todos,
        });
    }
    guard.subscribers.push(tx);
}

fn publish(state: &mut State, project: &str) {
    if state.subscribers.is_empty() {
        return;
    }
    let todos = state
        .todos
        .values()
        .filter(|todo| todo.project == project)
        .cloned()
        .collect();
    let event = TodosEvent {
        event: "todos",
        project: project.to_string(),
        todos,
    };
    state
        .subscribers
        .retain(|subscriber| subscriber.send(event.clone()).is_ok());
}

fn send_json<T: Serialize>(stream: &mut UnixStream, value: &T) -> io::Result<()> {
    let mut line = serde_json::to_vec(value).map_err(io::Error::other)?;
    line.push(b'\n');
    stream.write_all(&line)?;
    stream.flush()
}
