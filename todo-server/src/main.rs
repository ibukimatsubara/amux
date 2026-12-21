// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

mod candidates;
mod usage;

use candidates::Candidate;
use usage::Service;
use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::fs::DirBuilderExt;
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::{self, Command, Stdio};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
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
    id: i64,
    uid: String,
    project_id: i64,
    title: String,
    status: Status,
    due: Option<String>,
    created_at: u64,
    updated_at: u64,
}

#[derive(Debug, Clone, Serialize)]
struct Project {
    id: i64,
    name: String,
    dir: String,
    position: i64,
    archived: bool,
    // The folder the project's card conversations start in, empty for dir.
    agent_dir: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
enum CardKind {
    Issue,
    Pr,
}

impl CardKind {
    fn as_str(self) -> &'static str {
        match self {
            CardKind::Issue => "issue",
            CardKind::Pr => "pr",
        }
    }

    fn from_db(value: &str) -> CardKind {
        match value {
            "issue" => CardKind::Issue,
            "pr" => CardKind::Pr,
            other => panic!("unknown card kind in database: {other}"),
        }
    }
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
enum CardStateValue {
    Todo,
    Implementing,
    Done,
    ReviewWaiting,
    Reviewing,
    FixWaiting,
    Fixing,
    Decision,
    MergeWaiting,
    ActionNeeded,
}

impl CardStateValue {
    fn as_str(self) -> &'static str {
        match self {
            CardStateValue::Todo => "todo",
            CardStateValue::Implementing => "implementing",
            CardStateValue::Done => "done",
            CardStateValue::ReviewWaiting => "review_waiting",
            CardStateValue::Reviewing => "reviewing",
            CardStateValue::FixWaiting => "fix_waiting",
            CardStateValue::Fixing => "fixing",
            CardStateValue::Decision => "decision",
            CardStateValue::MergeWaiting => "merge_waiting",
            CardStateValue::ActionNeeded => "action_needed",
        }
    }

    fn from_db(value: &str) -> CardStateValue {
        match value {
            "todo" => CardStateValue::Todo,
            "implementing" => CardStateValue::Implementing,
            "done" => CardStateValue::Done,
            "review_waiting" => CardStateValue::ReviewWaiting,
            "reviewing" => CardStateValue::Reviewing,
            "fix_waiting" => CardStateValue::FixWaiting,
            "fixing" => CardStateValue::Fixing,
            "decision" => CardStateValue::Decision,
            "merge_waiting" => CardStateValue::MergeWaiting,
            "action_needed" => CardStateValue::ActionNeeded,
            other => panic!("unknown card state in database: {other}"),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
struct CardState {
    #[serde(skip)]
    project_id: i64,
    kind: CardKind,
    number: i64,
    state: CardStateValue,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
enum DeferredKind {
    Todo,
    Issue,
    Pr,
}

impl DeferredKind {
    fn as_str(self) -> &'static str {
        match self {
            DeferredKind::Todo => "todo",
            DeferredKind::Issue => "issue",
            DeferredKind::Pr => "pr",
        }
    }

    fn from_db(value: &str) -> DeferredKind {
        match value {
            "todo" => DeferredKind::Todo,
            "issue" => DeferredKind::Issue,
            "pr" => DeferredKind::Pr,
            other => panic!("unknown deferred kind in database: {other}"),
        }
    }
}

// A card put aside until later. A TODO has no project: its id is unique and
// moving it to another project does not rewrite this.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize)]
struct DeferredCard {
    kind: DeferredKind,
    project_id: i64,
    number: i64,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
enum ConversationKind {
    Todo,
    Issue,
    Pr,
}

impl ConversationKind {
    fn as_str(self) -> &'static str {
        match self {
            ConversationKind::Todo => "todo",
            ConversationKind::Issue => "issue",
            ConversationKind::Pr => "pr",
        }
    }

    fn from_db(value: &str) -> ConversationKind {
        match value {
            "todo" => ConversationKind::Todo,
            "issue" => ConversationKind::Issue,
            "pr" => ConversationKind::Pr,
            other => panic!("unknown conversation kind in database: {other}"),
        }
    }
}

#[derive(Debug, Clone, Serialize)]
struct Conversation {
    #[serde(skip)]
    project_id: i64,
    kind: ConversationKind,
    number: i64,
    session_id: String,
    title: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    started_by: Option<String>,
    created_at: u64,
    agent: String,
    model: Option<String>,
    // The order the conversation was recorded in, so amux can tell two
    // recorded in the same second apart across projects.
    order: i64,
}

fn default_agent() -> String {
    "claude".to_string()
}

// A conversation that was open in an amux server, so a restarted server opens
// it again. The socket tells the servers sharing one database apart.
#[derive(Debug, Clone, Serialize, Deserialize)]
struct OpenWindow {
    project_id: i64,
    kind: ConversationKind,
    number: i64,
    agent: String,
    resume_id: String,
    state: Option<String>,
    #[serde(default)]
    model: Option<String>,
}

#[derive(Debug, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
enum Request {
    Add {
        project_id: i64,
        title: String,
        #[serde(default)]
        due: Option<String>,
        #[serde(default)]
        waiting: bool,
    },
    List { project_id: i64 },
    SetStatus { id: i64, status: Status },
    SetDue { id: i64, due: Option<String> },
    SetProject { id: i64, project_id: i64 },
    NameWaiting {
        id: i64,
        agent: String,
        prompt: String,
        #[serde(default)]
        title: String,
        env: BTreeMap<String, String>,
    },
    DiscardWaiting { id: i64 },
    AddProject { dir: String },
    ListProjects,
    SetProjectOrder { project_ids: Vec<i64> },
    ArchiveProject { project_id: i64 },
    SetProjectAgentDir { project_id: i64, agent_dir: String },
    SetCardState {
        project_id: i64,
        kind: CardKind,
        number: i64,
        state: Option<CardStateValue>,
    },
    ListCardStates { project_id: i64 },
    SetDeferred {
        kind: DeferredKind,
        project_id: i64,
        number: i64,
        deferred: bool,
    },
    ListDeferred,
    AddConversation {
        project_id: i64,
        kind: ConversationKind,
        number: i64,
        session_id: String,
        #[serde(default = "default_agent")]
        agent: String,
        title: Option<String>,
        #[serde(default)]
        started_by: Option<String>,
        #[serde(default)]
        model: Option<String>,
    },
    ListConversations { project_id: i64 },
    SetOpenWindows {
        socket: String,
        windows: Vec<OpenWindow>,
    },
    ListOpenWindows {
        socket: String,
    },
    Subscribe,
}

#[derive(Clone)]
enum Change {
    Todo(Todo),
    TodoRemoved {
        project_id: i64,
        id: i64,
    },
    Project(Project),
    Candidates(Arc<Vec<Candidate>>),
    Usage(Arc<Vec<Service>>),
    CardState {
        project_id: i64,
        kind: CardKind,
        number: i64,
        state: Option<CardStateValue>,
    },
    Deferred {
        card: DeferredCard,
        deferred: bool,
    },
    // Published with the whole record; saved as an insert that keeps an
    // existing row and only fills a title the first prompt has not set.
    Conversation(Conversation),
    ConversationRemoved {
        project_id: i64,
        session_id: String,
    },
    // The whole list of one socket, saved as a replacement of that socket's rows.
    OpenWindows {
        socket: String,
        windows: Vec<OpenWindow>,
    },
}

#[derive(Serialize)]
struct TodoResponse<'a> {
    ok: bool,
    todo: &'a Todo,
}

#[derive(Serialize)]
struct TodosResponse<'a> {
    ok: bool,
    todos: &'a [Todo],
}

#[derive(Serialize)]
struct ErrorResponse<'a> {
    ok: bool,
    error: &'a str,
}

#[derive(Serialize)]
struct ProjectResponse<'a> {
    ok: bool,
    project: &'a Project,
}

#[derive(Serialize)]
struct ProjectsResponse<'a> {
    ok: bool,
    projects: &'a [Project],
}

#[derive(Serialize)]
struct ProjectsEvent<'a> {
    event: &'static str,
    projects: Vec<&'a Project>,
}

#[derive(Serialize)]
struct CardStatesResponse<'a> {
    ok: bool,
    states: &'a [CardState],
}

#[derive(Serialize)]
struct DeferredCardsResponse<'a> {
    ok: bool,
    cards: &'a [DeferredCard],
}

#[derive(Serialize)]
struct DeferredEvent<'a> {
    event: &'static str,
    cards: Vec<&'a DeferredCard>,
}

// Serialize a project's todos directly, without copying them into a new Vec.
struct ProjectTodos<'a> {
    todos: &'a BTreeMap<i64, Todo>,
    project_id: i64,
}

impl Serialize for ProjectTodos<'_> {
    fn serialize<S>(&self, serializer: S) -> Result<S::Ok, S::Error>
    where
        S: serde::Serializer,
    {
        serializer.collect_seq(
            self.todos
                .values()
                .filter(|todo| todo.project_id == self.project_id),
        )
    }
}

#[derive(Serialize)]
struct TodosEvent<'a> {
    event: &'static str,
    project_id: i64,
    todos: ProjectTodos<'a>,
}

struct ProjectCardStates<'a> {
    states: &'a BTreeMap<(i64, CardKind, i64), CardState>,
    project_id: i64,
}

impl Serialize for ProjectCardStates<'_> {
    fn serialize<S>(&self, serializer: S) -> Result<S::Ok, S::Error>
    where
        S: serde::Serializer,
    {
        serializer.collect_seq(
            self.states
                .values()
                .filter(|state| state.project_id == self.project_id),
        )
    }
}

#[derive(Serialize)]
struct CardStatesEvent<'a> {
    event: &'static str,
    project_id: i64,
    states: ProjectCardStates<'a>,
}

#[derive(Serialize)]
struct ConversationsResponse<'a> {
    ok: bool,
    conversations: &'a [Conversation],
}

struct ProjectConversations<'a> {
    conversations: &'a BTreeMap<String, Conversation>,
    project_id: i64,
}

impl Serialize for ProjectConversations<'_> {
    fn serialize<S>(&self, serializer: S) -> Result<S::Ok, S::Error>
    where
        S: serde::Serializer,
    {
        let mut list: Vec<&Conversation> = self
            .conversations
            .values()
            .filter(|conversation| conversation.project_id == self.project_id)
            .collect();
        list.sort_by_key(|conversation| conversation.order);
        serializer.collect_seq(list)
    }
}

#[derive(Serialize)]
struct ConversationsEvent<'a> {
    event: &'static str,
    project_id: i64,
    conversations: ProjectConversations<'a>,
}

#[derive(Serialize)]
struct OpenWindowsEvent<'a> {
    event: &'static str,
    socket: &'a str,
    windows: &'a [OpenWindow],
}

#[derive(Deserialize)]
struct PromptHook {
    session_id: String,
    #[serde(default)]
    prompt: String,
}

#[derive(Deserialize)]
struct NameTodoHook {
    #[serde(default)]
    prompt: String,
    #[serde(default)]
    title: String,
}

const WAITING_TITLE: &str = "指示待ち";

const TITLE_PROMPT: &str = "Write one short title, at most 30 characters, that names the task a user asked a coding agent to do. Write it in the language of the request. Reply with the title only.";

#[derive(Deserialize)]
struct SessionStartHook {
    session_id: String,
    #[serde(default)]
    source: String,
}

#[derive(Serialize)]
struct CandidatesEvent<'a> {
    event: &'static str,
    candidates: &'a [Candidate],
}

#[derive(Serialize)]
struct UsageEvent<'a> {
    event: &'static str,
    services: &'a [Service],
}

struct State {
    todos: BTreeMap<i64, Todo>,
    next_todo_id: i64,
    projects: BTreeMap<i64, Project>,
    next_project_id: i64,
    card_states: BTreeMap<(i64, CardKind, i64), CardState>,
    deferred_cards: BTreeSet<DeferredCard>,
    conversations: BTreeMap<String, Conversation>,
    next_conversation_order: i64,
    open_windows: BTreeMap<String, Vec<OpenWindow>>,
    received_prompt: BTreeSet<i64>,
    waiting: BTreeSet<i64>,
    subscribers: Vec<Sender<Outgoing>>,
    subscribed: usize,
    candidates: Option<Arc<Vec<Candidate>>>,
    usage: Arc<Vec<Service>>,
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
        "statusline" => usage::statusline(),
        "add" => {
            let project_id = args.next().unwrap_or_else(|| usage());
            let project_id: i64 = project_id.parse().unwrap_or_else(|_| usage());
            if project_id < 0 {
                usage();
            }
            let title = args.next().unwrap_or_else(|| usage());
            run_client(json!({"op": "add", "project_id": project_id, "title": title}), true)
        }
        "list" => {
            let project_id = args.next().unwrap_or_else(|| usage());
            let project_id: i64 = project_id.parse().unwrap_or_else(|_| usage());
            if project_id < 0 {
                usage();
            }
            run_client(json!({"op": "list", "project_id": project_id}), true)
        }
        "name-todo" => {
            let id = args.next().unwrap_or_else(|| usage());
            let id: i64 = id.parse().unwrap_or_else(|_| usage());
            let agent = args.next().unwrap_or_else(|| usage());
            name_todo(id, &agent)
        }
        "set" => {
            let id = args.next().unwrap_or_else(|| usage());
            let id: i64 = id.parse().unwrap_or_else(|_| usage());
            if id < 1 {
                usage();
            }
            let status = args.next().unwrap_or_else(|| usage());
            run_client(json!({"op": "set_status", "id": id, "status": status}), true)
        }
        "conversation-title" => {
            let project_id = args.next().unwrap_or_else(|| usage());
            let project_id: i64 = project_id.parse().unwrap_or_else(|_| usage());
            let kind = args.next().unwrap_or_else(|| usage());
            let number = args.next().unwrap_or_else(|| usage());
            let number: i64 = number.parse().unwrap_or_else(|_| usage());
            let agent = args.next().unwrap_or_else(default_agent);
            if project_id < 0 || number < 1 {
                usage();
            }
            conversation_title(project_id, &kind, number, &agent)
        }
        "conversation-session" => {
            let project_id = args.next().unwrap_or_else(|| usage());
            let project_id: i64 = project_id.parse().unwrap_or_else(|_| usage());
            let kind = args.next().unwrap_or_else(|| usage());
            let number = args.next().unwrap_or_else(|| usage());
            let number: i64 = number.parse().unwrap_or_else(|_| usage());
            if project_id < 0 || number < 1 {
                usage();
            }
            conversation_session(project_id, &kind, number)
        }
        _ => usage(),
    };
    process::exit(code);
}

fn usage() -> ! {
    eprintln!("usage: amux-todo serve");
    eprintln!("       amux-todo statusline");
    eprintln!("       amux-todo add <project_id> <title>");
    eprintln!("       amux-todo list <project_id>");
    eprintln!("       amux-todo set <id> <status>");
    eprintln!("       amux-todo name-todo <id> <agent> < hook-input.json");
    eprintln!("       amux-todo conversation-title <project_id> <kind> <number> [agent] < hook-input.json");
    eprintln!("       amux-todo conversation-session <project_id> <kind> <number> < hook-input.json");
    eprintln!("       (project_id 0 is no project)");
    process::exit(2);
}

// The UserPromptSubmit hook of a card's conversation: the first prompt of a
// TODO asks the server to name it. Nothing is printed because the agent adds a
// hook's output to the prompt. The hook sends its own environment for the
// naming call (see agent_title).
fn name_todo(id: i64, agent: &str) -> i32 {
    let hook: NameTodoHook = match serde_json::from_reader(io::stdin().lock()) {
        Ok(hook) => hook,
        Err(err) => {
            eprintln!("amux-todo: hook input: {err}");
            return 1;
        }
    };
    let env: BTreeMap<String, String> = env::vars_os()
        .filter_map(|(key, value)| Some((key.into_string().ok()?, value.into_string().ok()?)))
        .collect();
    run_client(
        json!({"op": "name_waiting", "id": id, "agent": agent,
            "prompt": hook.prompt, "title": hook.title, "env": env}),
        false,
    )
}

// The UserPromptSubmit hook of Claude Code: the first line of the prompt names
// the conversation, which is kept from this first prompt on. Claude Code adds
// the hook's output to the prompt, so nothing is printed.
fn conversation_title(project_id: i64, kind: &str, number: i64, agent: &str) -> i32 {
    let hook: PromptHook = match serde_json::from_reader(io::stdin().lock()) {
        Ok(hook) => hook,
        Err(err) => {
            eprintln!("amux-todo: hook input: {err}");
            return 1;
        }
    };
    let title = hook.prompt.trim().lines().next().unwrap_or("").trim();
    if title.is_empty() {
        return 0;
    }
    let mut request = json!({"op": "add_conversation", "project_id": project_id,
        "kind": kind, "number": number, "session_id": hook.session_id,
        "agent": agent, "title": title});
    if let Ok(started_by) = env::var("AMUX_STARTED_BY") {
        if !started_by.is_empty() {
            request["started_by"] = json!(started_by);
        }
    }
    if let Ok(model) = env::var("AMUX_CARD_MODEL") {
        if !model.is_empty() {
            request["model"] = json!(model);
        }
    }
    run_client(request, false)
}

// The SessionStart hook of Claude Code: /clear or /resume starts another
// conversation for the card. Keep the old one and record the new one from now,
// so its first prompt names it and its time is when it began. The window's
// @conversation is set by the other SessionStart hook; no other source does
// anything.
fn conversation_session(project_id: i64, kind: &str, number: i64) -> i32 {
    let hook: SessionStartHook = match serde_json::from_reader(io::stdin().lock()) {
        Ok(hook) => hook,
        Err(err) => {
            eprintln!("amux-todo: hook input: {err}");
            return 1;
        }
    };
    match hook.source.as_str() {
        "clear" | "resume" => {}
        _ => return 0,
    }
    if hook.session_id.is_empty() {
        return 0;
    }
    let mut request = json!({"op": "add_conversation", "project_id": project_id,
        "kind": kind, "number": number, "session_id": hook.session_id,
        "title": null});
    if let Ok(model) = env::var("AMUX_CARD_MODEL") {
        if !model.is_empty() {
            request["model"] = json!(model);
        }
    }
    run_client(request, false)
}

fn run_client(request: serde_json::Value, print: bool) -> i32 {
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
    match BufReader::new(stream).read_line(&mut response) {
        Ok(0) => {
            eprintln!("amux-todo: receive: connection closed");
            return 1;
        }
        Ok(_) => {}
        Err(err) => {
            eprintln!("amux-todo: receive: {err}");
            return 1;
        }
    }
    if print {
        let mut stdout = io::stdout().lock();
        let _ = stdout.write_all(response.as_bytes());
        let _ = stdout.flush();
    }

    match serde_json::from_str::<serde_json::Value>(&response) {
        Ok(value) if value["ok"] == false => 1,
        Ok(_) => 0,
        Err(_) => 1,
    }
}

fn socket_path() -> PathBuf {
    let base = env::var_os("TMUX_TMPDIR")
        .filter(|value| !value.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let uid = unsafe { libc::getuid() };
    base.join(format!("amux-{uid}")).join("todo.sock")
}

fn db_path() -> PathBuf {
    PathBuf::from(env::var_os("HOME").expect("HOME is not set")).join(".local/state/amux/todo.db")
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
        "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS todos (
            id INTEGER PRIMARY KEY,
            project_id INTEGER NOT NULL,
            title TEXT NOT NULL,
            status TEXT NOT NULL,
            due TEXT,
            created_at INTEGER NOT NULL,
            updated_at INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS projects (
            id INTEGER PRIMARY KEY,
            name TEXT NOT NULL,
            dir TEXT NOT NULL UNIQUE,
            position INTEGER NOT NULL DEFAULT 0,
            archived INTEGER NOT NULL DEFAULT 0
        );
        CREATE TABLE IF NOT EXISTS card_states (
            project_id INTEGER NOT NULL,
            kind TEXT NOT NULL,
            number INTEGER NOT NULL,
            state TEXT NOT NULL,
            PRIMARY KEY (project_id, kind, number)
        );
        CREATE TABLE IF NOT EXISTS deferred_cards (
            kind TEXT NOT NULL,
            project_id INTEGER NOT NULL,
            number INTEGER NOT NULL,
            PRIMARY KEY (kind, project_id, number)
        );
        CREATE TABLE IF NOT EXISTS conversations (
            session_id TEXT PRIMARY KEY,
            project_id INTEGER NOT NULL,
            kind TEXT NOT NULL,
            number INTEGER NOT NULL,
            agent TEXT NOT NULL DEFAULT 'claude',
            title TEXT,
            started_by TEXT,
            created_at INTEGER NOT NULL,
            model TEXT
        );
        CREATE TABLE IF NOT EXISTS open_windows (
            socket TEXT NOT NULL,
            position INTEGER NOT NULL,
            project_id INTEGER NOT NULL,
            kind TEXT NOT NULL,
            number INTEGER NOT NULL,
            agent TEXT NOT NULL,
            resume_id TEXT NOT NULL,
            state TEXT,
            model TEXT,
            PRIMARY KEY (socket, position)
        )",
    )?;
    add_project_columns(&conn)?;
    add_conversation_columns(&conn)?;
    add_open_window_columns(&conn)?;
    add_todo_columns(&conn)?;
    let (todos, next_todo_id) = load(&conn)?;
    let (projects, next_project_id) = load_projects(&conn)?;
    let card_states = load_card_states(&conn)?;
    let deferred_cards = load_deferred_cards(&conn)?;
    let (conversations, next_conversation_order) = load_conversations(&conn)?;
    let open_windows = load_open_windows(&conn)?;

    let (save_tx, save_rx) = mpsc::channel();
    thread::spawn(move || saver(conn, save_rx));

    let state = Arc::new(Mutex::new(State {
        todos,
        next_todo_id,
        projects,
        next_project_id,
        card_states,
        deferred_cards,
        conversations,
        next_conversation_order,
        open_windows,
        received_prompt: BTreeSet::new(),
        waiting: BTreeSet::new(),
        subscribers: Vec::new(),
        subscribed: 0,
        candidates: None,
        usage: Arc::new(Vec::new()),
    }));

    {
        let state = Arc::clone(&state);
        let home = PathBuf::from(env::var_os("HOME").expect("HOME is not set"));
        thread::spawn(move || {
            let found = Arc::new(candidates::scan(&home, now()));
            let mut guard = state.lock().unwrap();
            guard.candidates = Some(Arc::clone(&found));
            publish(&mut guard, &Change::Candidates(found));
        });
    }

    {
        let state = Arc::clone(&state);
        thread::spawn(move || loop {
            let previous = Arc::clone(&state.lock().unwrap().usage);
            let services = Arc::new(usage::read(&previous));
            {
                let mut guard = state.lock().unwrap();
                if *guard.usage != *services {
                    guard.usage = Arc::clone(&services);
                    publish(&mut guard, &Change::Usage(services));
                }
            }
            thread::sleep(Duration::from_secs(5 * 60));
        });
    }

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

fn load(conn: &Connection) -> rusqlite::Result<(BTreeMap<i64, Todo>, i64)> {
    let mut todos = BTreeMap::new();
    let mut max_todo_id = 0;
    let mut stmt = conn.prepare(
        "SELECT id, project_id, title, status, due, created_at, updated_at, uid
         FROM todos ORDER BY id",
    )?;
    let rows = stmt.query_map([], |row| {
        let status: String = row.get(3)?;
        Ok(Todo {
            id: row.get(0)?,
            uid: row.get(7)?,
            project_id: row.get(1)?,
            title: row.get(2)?,
            status: Status::from_db(&status),
            due: row.get(4)?,
            created_at: row.get(5)?,
            updated_at: row.get(6)?,
        })
    })?;
    for row in rows {
        let todo = row?;
        max_todo_id = max_todo_id.max(todo.id);
        todos.insert(todo.id, todo);
    }

    let next_todo_id: i64 = conn.query_row(
        "SELECT COALESCE((SELECT value FROM meta WHERE key = 'next_todo_id'), 1)",
        [],
        |row| row.get(0),
    )?;
    Ok((todos, next_todo_id.max(max_todo_id + 1)))
}

// A database made before TODOs had a due date keeps its table, so the column
// CREATE TABLE IF NOT EXISTS would not add is added here.
fn add_todo_columns(conn: &Connection) -> rusqlite::Result<()> {
    let mut stmt = conn.prepare("SELECT name FROM pragma_table_info('todos')")?;
    let columns: Vec<String> = stmt
        .query_map([], |row| row.get(0))?
        .collect::<rusqlite::Result<_>>()?;
    if !columns.iter().any(|c| c == "due") {
        conn.execute_batch("ALTER TABLE todos ADD COLUMN due TEXT")?;
    }
    if !columns.iter().any(|c| c == "uid") {
        conn.execute_batch("ALTER TABLE todos ADD COLUMN uid TEXT NOT NULL DEFAULT ''")?;
    }
    Ok(())
}

// A database made before the projects had an order keeps its table, so the
// columns CREATE TABLE IF NOT EXISTS would not add are added here.
fn add_project_columns(conn: &Connection) -> rusqlite::Result<()> {
    let mut stmt = conn.prepare("SELECT name FROM pragma_table_info('projects')")?;
    let columns: Vec<String> = stmt
        .query_map([], |row| row.get(0))?
        .collect::<rusqlite::Result<_>>()?;
    for (column, definition) in [
        ("position", "position INTEGER NOT NULL DEFAULT 0"),
        ("archived", "archived INTEGER NOT NULL DEFAULT 0"),
        ("agent_dir", "agent_dir TEXT NOT NULL DEFAULT ''"),
    ] {
        if !columns.iter().any(|c| c == column) {
            conn.execute_batch(&format!("ALTER TABLE projects ADD COLUMN {definition}"))?;
        }
    }
    Ok(())
}

// A database made before the conversations knew their agent or who started
// them keeps its table, so the columns CREATE TABLE IF NOT EXISTS would not
// add are added here.
fn add_conversation_columns(conn: &Connection) -> rusqlite::Result<()> {
    let mut stmt = conn.prepare("SELECT name FROM pragma_table_info('conversations')")?;
    let columns: Vec<String> = stmt
        .query_map([], |row| row.get(0))?
        .collect::<rusqlite::Result<_>>()?;
    for (column, definition) in [
        ("agent", "agent TEXT NOT NULL DEFAULT 'claude'"),
        ("started_by", "started_by TEXT"),
        ("model", "model TEXT"),
    ] {
        if !columns.iter().any(|c| c == column) {
            conn.execute_batch(&format!("ALTER TABLE conversations ADD COLUMN {definition}"))?;
        }
    }
    Ok(())
}

// A database made before open windows knew their model keeps its table, so
// the column CREATE TABLE IF NOT EXISTS would not add is added here.
fn add_open_window_columns(conn: &Connection) -> rusqlite::Result<()> {
    let mut stmt = conn.prepare("SELECT name FROM pragma_table_info('open_windows')")?;
    let columns: Vec<String> = stmt
        .query_map([], |row| row.get(0))?
        .collect::<rusqlite::Result<_>>()?;
    if !columns.iter().any(|c| c == "model") {
        conn.execute_batch("ALTER TABLE open_windows ADD COLUMN model TEXT")?;
    }
    Ok(())
}

fn load_projects(conn: &Connection) -> rusqlite::Result<(BTreeMap<i64, Project>, i64)> {
    let mut projects = BTreeMap::new();
    let mut max_project_id = 0;
    let mut stmt =
        conn.prepare("SELECT id, name, dir, position, archived, agent_dir FROM projects ORDER BY id")?;
    let rows = stmt.query_map([], |row| {
        Ok(Project {
            id: row.get(0)?,
            name: row.get(1)?,
            dir: row.get(2)?,
            position: row.get(3)?,
            archived: row.get(4)?,
            agent_dir: row.get(5)?,
        })
    })?;
    for row in rows {
        let project = row?;
        max_project_id = max_project_id.max(project.id);
        projects.insert(project.id, project);
    }

    Ok((projects, max_project_id + 1))
}

fn load_card_states(
    conn: &Connection,
) -> rusqlite::Result<BTreeMap<(i64, CardKind, i64), CardState>> {
    let mut states = BTreeMap::new();
    let mut stmt = conn.prepare("SELECT project_id, kind, number, state FROM card_states")?;
    let rows = stmt.query_map([], |row| {
        let kind: String = row.get(1)?;
        let state: String = row.get(3)?;
        Ok(CardState {
            project_id: row.get(0)?,
            kind: CardKind::from_db(&kind),
            number: row.get(2)?,
            state: CardStateValue::from_db(&state),
        })
    })?;
    for row in rows {
        let card_state = row?;
        states.insert(
            (card_state.project_id, card_state.kind, card_state.number),
            card_state,
        );
    }
    Ok(states)
}

fn load_deferred_cards(conn: &Connection) -> rusqlite::Result<BTreeSet<DeferredCard>> {
    let mut cards = BTreeSet::new();
    let mut stmt = conn.prepare("SELECT kind, project_id, number FROM deferred_cards")?;
    let rows = stmt.query_map([], |row| {
        let kind: String = row.get(0)?;
        Ok(DeferredCard {
            kind: DeferredKind::from_db(&kind),
            project_id: row.get(1)?,
            number: row.get(2)?,
        })
    })?;
    for row in rows {
        cards.insert(row?);
    }
    Ok(cards)
}

fn load_conversations(
    conn: &Connection,
) -> rusqlite::Result<(BTreeMap<String, Conversation>, i64)> {
    let mut conversations = BTreeMap::new();
    let mut max_order = 0;
    // rowid is the order the rows were inserted in, so conversations come
    // back recording order after a restart.
    let mut stmt = conn.prepare(
        "SELECT rowid, session_id, project_id, kind, number, agent, title, started_by, created_at, model FROM conversations ORDER BY rowid",
    )?;
    let rows = stmt.query_map([], |row| {
        let kind: String = row.get(3)?;
        Ok(Conversation {
            order: row.get(0)?,
            session_id: row.get(1)?,
            project_id: row.get(2)?,
            kind: ConversationKind::from_db(&kind),
            number: row.get(4)?,
            agent: row.get(5)?,
            title: row.get(6)?,
            started_by: row.get(7)?,
            created_at: row.get(8)?,
            model: row.get(9)?,
        })
    })?;
    for row in rows {
        let conversation = row?;
        max_order = max_order.max(conversation.order);
        conversations.insert(conversation.session_id.clone(), conversation);
    }
    Ok((conversations, max_order + 1))
}

fn load_open_windows(
    conn: &Connection,
) -> rusqlite::Result<BTreeMap<String, Vec<OpenWindow>>> {
    let mut windows: BTreeMap<String, Vec<OpenWindow>> = BTreeMap::new();
    let mut stmt = conn.prepare(
        "SELECT socket, project_id, kind, number, agent, resume_id, state, model
         FROM open_windows ORDER BY socket, position",
    )?;
    let rows = stmt.query_map([], |row| {
        let socket: String = row.get(0)?;
        let kind: String = row.get(2)?;
        Ok((
            socket,
            OpenWindow {
                project_id: row.get(1)?,
                kind: ConversationKind::from_db(&kind),
                number: row.get(3)?,
                agent: row.get(4)?,
                resume_id: row.get(5)?,
                state: row.get(6)?,
                model: row.get(7)?,
            },
        ))
    })?;
    for row in rows {
        let (socket, window) = row?;
        windows.entry(socket).or_default().push(window);
    }
    Ok(windows)
}

// None は、それまでの変更を書き切ってから終了する合図。
fn saver(mut conn: Connection, rx: Receiver<Option<Change>>) {
    let mut pending: Vec<Change> = Vec::new();
    let mut ending = false;
    loop {
        if pending.is_empty() {
            if ending {
                process::exit(0);
            }
            match rx.recv() {
                Ok(Some(change)) => pending.push(change),
                Ok(None) => {
                    ending = true;
                    continue;
                }
                Err(_) => return,
            }
        }
        for item in rx.try_iter() {
            match item {
                Some(change) => pending.push(change),
                None => ending = true,
            }
        }
        match save_batch(&mut conn, &pending) {
            Ok(()) => pending.clear(),
            Err(err) => {
                eprintln!("amux-todo: save: {err}; retrying");
                thread::sleep(Duration::from_millis(100));
            }
        }
    }
}

fn save_batch(conn: &mut Connection, batch: &[Change]) -> rusqlite::Result<()> {
    let tx = conn.transaction()?;
    for change in batch {
        match change {
            Change::Todo(todo) => {
                tx.execute(
                    "INSERT INTO meta (key, value) VALUES ('next_todo_id', ?1)
                     ON CONFLICT(key) DO UPDATE SET value = MAX(value, excluded.value)",
                    params![todo.id + 1],
                )?;
                tx.execute(
                    "INSERT INTO todos (id, project_id, title, status, due, created_at, updated_at, uid)
                     VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
                     ON CONFLICT(id) DO UPDATE SET
                        project_id = excluded.project_id,
                        title = excluded.title,
                        status = excluded.status,
                        due = excluded.due,
                        created_at = excluded.created_at,
                        updated_at = excluded.updated_at,
                        uid = excluded.uid",
                    params![
                        todo.id,
                        todo.project_id,
                        &todo.title,
                        todo.status.as_str(),
                        &todo.due,
                        todo.created_at,
                        todo.updated_at,
                        &todo.uid
                    ],
                )?;
            }
            Change::TodoRemoved { id, .. } => {
                tx.execute("DELETE FROM todos WHERE id = ?1", params![id])?;
            }
            Change::Candidates(_) => {}
            Change::Usage(_) => {}
            Change::CardState {
                project_id,
                kind,
                number,
                state,
            } => match state {
                Some(state) => {
                    tx.execute(
                        "INSERT INTO card_states (project_id, kind, number, state)
                         VALUES (?1, ?2, ?3, ?4)
                         ON CONFLICT(project_id, kind, number) DO UPDATE SET
                            state = excluded.state",
                        params![project_id, kind.as_str(), number, state.as_str()],
                    )?;
                }
                None => {
                    tx.execute(
                        "DELETE FROM card_states
                         WHERE project_id = ?1 AND kind = ?2 AND number = ?3",
                        params![project_id, kind.as_str(), number],
                    )?;
                }
            },
            Change::Deferred { card, deferred } => {
                if *deferred {
                    tx.execute(
                        "INSERT INTO deferred_cards (kind, project_id, number)
                         VALUES (?1, ?2, ?3)
                         ON CONFLICT(kind, project_id, number) DO NOTHING",
                        params![card.kind.as_str(), card.project_id, card.number],
                    )?;
                } else {
                    tx.execute(
                        "DELETE FROM deferred_cards
                         WHERE kind = ?1 AND project_id = ?2 AND number = ?3",
                        params![card.kind.as_str(), card.project_id, card.number],
                    )?;
                }
            }
            Change::Conversation(conversation) => {
                tx.execute(
                    "INSERT INTO conversations
                        (session_id, project_id, kind, number, agent, title,
                         started_by, created_at, model)
                     VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)
                     ON CONFLICT(session_id) DO UPDATE SET
                        title = COALESCE(conversations.title, excluded.title)",
                    params![
                        &conversation.session_id,
                        conversation.project_id,
                        conversation.kind.as_str(),
                        conversation.number,
                        &conversation.agent,
                        &conversation.title,
                        &conversation.started_by,
                        conversation.created_at,
                        &conversation.model
                    ],
                )?;
            }
            Change::ConversationRemoved { session_id, .. } => {
                tx.execute(
                    "DELETE FROM conversations WHERE session_id = ?1",
                    params![session_id],
                )?;
            }
            Change::OpenWindows { socket, windows } => {
                tx.execute(
                    "DELETE FROM open_windows WHERE socket = ?1",
                    params![socket],
                )?;
                for (position, window) in windows.iter().enumerate() {
                    tx.execute(
                        "INSERT INTO open_windows
                            (socket, position, project_id, kind, number, agent,
                             resume_id, state, model)
                         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)",
                        params![
                            socket,
                            position as i64,
                            window.project_id,
                            window.kind.as_str(),
                            window.number,
                            &window.agent,
                            &window.resume_id,
                            &window.state,
                            &window.model
                        ],
                    )?;
                }
            }
            Change::Project(project) => {
                tx.execute(
                    "INSERT INTO projects (id, name, dir, position, archived, agent_dir)
                     VALUES (?1, ?2, ?3, ?4, ?5, ?6)
                     ON CONFLICT(id) DO UPDATE SET
                        name = excluded.name,
                        dir = excluded.dir,
                        position = excluded.position,
                        archived = excluded.archived,
                        agent_dir = excluded.agent_dir",
                    params![
                        project.id,
                        &project.name,
                        &project.dir,
                        project.position,
                        project.archived,
                        &project.agent_dir
                    ],
                )?;
            }
        }
    }
    tx.commit()
}

fn handle_connection(
    stream: UnixStream,
    state: Arc<Mutex<State>>,
    save_tx: Sender<Option<Change>>,
) -> io::Result<()> {
    let mut reader = BufReader::new(stream.try_clone()?);
    // A subscribed connection only carries events back, so its writes get no reply line.
    let mut writer = Some(stream);
    let mut _subscription: Option<Subscription> = None;
    let mut line = String::new();

    loop {
        line.clear();
        if reader.read_line(&mut line)? == 0 {
            return Ok(());
        }

        let request = match serde_json::from_str::<Request>(&line) {
            Ok(request) => request,
            Err(err) => {
                reply(
                    &mut writer,
                    &json!({"ok": false, "error": format!("invalid request: {err}")}),
                )?;
                continue;
            }
        };

        match request {
            Request::Add {
                project_id,
                title,
                due,
                waiting,
            } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if project_id < 0 {
                        Err(format!("project_id {project_id} is out of range"))
                    } else if title.is_empty() {
                        Err("title is empty".to_string())
                    } else if due.as_deref().is_some_and(|due| !valid_date(due)) {
                        Err(format!("bad due date: {}", due.unwrap_or_default()))
                    } else {
                        let now = now();
                        let todo = Todo {
                            id: guard.next_todo_id,
                            uid: format!(
                                "{}-{}-{}",
                                SystemTime::now()
                                    .duration_since(UNIX_EPOCH)
                                    .unwrap_or_default()
                                    .as_nanos(),
                                std::process::id(),
                                guard.next_todo_id
                            ),
                            project_id,
                            title,
                            status: Status::Todo,
                            due,
                            created_at: now,
                            updated_at: now,
                        };
                        guard.next_todo_id += 1;
                        guard.todos.insert(todo.id, todo.clone());
                        if waiting {
                            guard.waiting.insert(todo.id);
                        }
                        publish(&mut guard, &Change::Todo(todo.clone()));
                        let _ = save_tx.send(Some(Change::Todo(todo.clone())));
                        Ok(todo)
                    }
                };
                match result {
                    Ok(todo) => reply(
                        &mut writer,
                        &TodoResponse { ok: true, todo: &todo },
                    )?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::NameWaiting {
                id,
                agent,
                prompt,
                title,
                env,
            } => {
                let spawn = {
                    let mut guard = state.lock().unwrap();
                    match guard.todos.get(&id) {
                        // A finished title from Pi or dsh-tui still names it
                        // after an earlier naming call failed.
                        Some(todo) if todo.title == WAITING_TITLE => {
                            guard.received_prompt.insert(id) || !title.is_empty()
                        }
                        _ => false,
                    }
                };
                reply(&mut writer, &json!({"ok": true}))?;
                if spawn {
                    let state = Arc::clone(&state);
                    let save_tx = save_tx.clone();
                    thread::spawn(move || {
                        name_waiting(state, save_tx, id, agent, prompt, title, env)
                    });
                }
            }
            Request::DiscardWaiting { id } => {
                let changes = {
                    let mut guard = state.lock().unwrap();
                    if !guard.waiting.contains(&id) ||
                        guard.received_prompt.contains(&id)
                    {
                        Vec::new()
                    } else {
                        guard.waiting.remove(&id);
                        guard.received_prompt.remove(&id);
                        match guard.todos.get(&id) {
                            Some(todo) if todo.title == WAITING_TITLE => {
                                let project_id = todo.project_id;
                                guard.todos.remove(&id);
                                let removed = Change::TodoRemoved { project_id, id };
                                publish(&mut guard, &removed);
                                let mut changes = vec![removed];
                                let card = DeferredCard {
                                    kind: DeferredKind::Todo,
                                    project_id: 0,
                                    number: id,
                                };
                                if guard.deferred_cards.remove(&card) {
                                    let change = Change::Deferred {
                                        card,
                                        deferred: false,
                                    };
                                    publish(&mut guard, &change);
                                    changes.push(change);
                                }
                                let session_ids: Vec<String> = guard
                                    .conversations
                                    .values()
                                    .filter(|conversation| {
                                        matches!(
                                            conversation.kind,
                                            ConversationKind::Todo
                                        ) && conversation.number == id
                                    })
                                    .map(|conversation| {
                                        conversation.session_id.clone()
                                    })
                                    .collect();
                                for session_id in session_ids {
                                    let Some(conversation) = guard
                                        .conversations
                                        .remove(&session_id)
                                    else {
                                        continue;
                                    };
                                    let removed = Change::ConversationRemoved {
                                        project_id: conversation.project_id,
                                        session_id,
                                    };
                                    publish(&mut guard, &removed);
                                    changes.push(removed);
                                }
                                changes
                            }
                            _ => Vec::new(),
                        }
                    }
                };
                for change in changes {
                    let _ = save_tx.send(Some(change));
                }
                reply(&mut writer, &json!({"ok": true}))?;
            }
            Request::List { project_id } => {
                if project_id < 0 {
                    let error = format!("project_id {project_id} is out of range");
                    reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?;
                    continue;
                }
                let todos: Vec<Todo> = {
                    let guard = state.lock().unwrap();
                    guard
                        .todos
                        .values()
                        .filter(|todo| todo.project_id == project_id)
                        .cloned()
                        .collect()
                };
                reply(
                    &mut writer,
                    &TodosResponse {
                        ok: true,
                        todos: &todos,
                    },
                )?;
            }
            Request::ListCardStates { project_id } => {
                if project_id < 1 {
                    let error = format!("project_id {project_id} is out of range");
                    reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?;
                    continue;
                }
                let states: Vec<CardState> = {
                    let guard = state.lock().unwrap();
                    guard
                        .card_states
                        .values()
                        .filter(|state| state.project_id == project_id)
                        .cloned()
                        .collect()
                };
                reply(
                    &mut writer,
                    &CardStatesResponse {
                        ok: true,
                        states: &states,
                    },
                )?;
            }
            Request::ListDeferred => {
                let cards: Vec<DeferredCard> = {
                    let guard = state.lock().unwrap();
                    guard.deferred_cards.iter().copied().collect()
                };
                reply(
                    &mut writer,
                    &DeferredCardsResponse {
                        ok: true,
                        cards: &cards,
                    },
                )?;
            }
            Request::SetStatus { id, status } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if id < 1 {
                        Err(format!("id {id} is out of range"))
                    } else {
                        let updated = match guard.todos.get_mut(&id) {
                            Some(todo) => {
                                if todo.status != status {
                                    todo.status = status;
                                    todo.updated_at = now();
                                }
                                Some(todo.clone())
                            }
                            None => None,
                        };
                        match updated {
                            Some(todo) => {
                                publish(&mut guard, &Change::Todo(todo.clone()));
                                let _ = save_tx.send(Some(Change::Todo(todo.clone())));
                                Ok(todo)
                            }
                            None => Err(format!("todo {id} not found")),
                        }
                    }
                };
                match result {
                    Ok(todo) => reply(
                        &mut writer,
                        &TodoResponse { ok: true, todo: &todo },
                    )?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::SetDue { id, due } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if id < 1 {
                        Err(format!("id {id} is out of range"))
                    } else if due.as_deref().is_some_and(|due| !valid_date(due)) {
                        Err(format!("bad due date: {}", due.unwrap_or_default()))
                    } else {
                        match guard.todos.get_mut(&id) {
                            Some(todo) => {
                                todo.due = due;
                                let todo = todo.clone();
                                publish(&mut guard, &Change::Todo(todo.clone()));
                                let _ = save_tx.send(Some(Change::Todo(todo.clone())));
                                Ok(todo)
                            }
                            None => Err(format!("todo {id} not found")),
                        }
                    }
                };
                match result {
                    Ok(todo) => reply(
                        &mut writer,
                        &TodoResponse { ok: true, todo: &todo },
                    )?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::SetProject { id, project_id } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if id < 1 {
                        Err(format!("id {id} is out of range"))
                    } else if project_id < 0 {
                        Err(format!("project_id {project_id} is out of range"))
                    } else {
                        match guard.todos.get_mut(&id) {
                            Some(todo) => {
                                todo.project_id = project_id;
                                todo.updated_at = now();
                                let todo = todo.clone();
                                publish(&mut guard, &Change::Todo(todo.clone()));
                                let _ = save_tx.send(Some(Change::Todo(todo.clone())));
                                Ok(todo)
                            }
                            None => Err(format!("todo {id} not found")),
                        }
                    }
                };
                match result {
                    Ok(todo) => reply(
                        &mut writer,
                        &TodoResponse { ok: true, todo: &todo },
                    )?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::SetCardState {
                project_id,
                kind,
                number,
                state: new_state,
            } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if project_id < 1 {
                        Err(format!("project_id {project_id} is out of range"))
                    } else {
                        let key = (project_id, kind, number);
                        match new_state {
                            Some(value) => {
                                guard.card_states.insert(
                                    key,
                                    CardState {
                                        project_id,
                                        kind,
                                        number,
                                        state: value,
                                    },
                                );
                            }
                            None => {
                                guard.card_states.remove(&key);
                            }
                        }
                        let change = Change::CardState {
                            project_id,
                            kind,
                            number,
                            state: new_state,
                        };
                        publish(&mut guard, &change);
                        let _ = save_tx.send(Some(change));
                        Ok(())
                    }
                };
                match result {
                    Ok(()) => reply(&mut writer, &json!({"ok": true}))?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::AddConversation {
                project_id,
                kind,
                number,
                session_id,
                agent,
                title,
                started_by,
                model,
            } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    if project_id < 0 {
                        Err(format!("project_id {project_id} is out of range"))
                    } else {
                        let change = match guard.conversations.get_mut(&session_id) {
                            Some(conversation)
                                if conversation.title.is_none() && title.is_some() =>
                            {
                                conversation.title = title;
                                Some(Change::Conversation(conversation.clone()))
                            }
                            Some(_) => None,
                            None => {
                                let conversation = Conversation {
                                    project_id,
                                    kind,
                                    number,
                                    session_id: session_id.clone(),
                                    agent,
                                    model,
                                    title,
                                    started_by,
                                    created_at: now(),
                                    order: guard.next_conversation_order,
                                };
                                guard.next_conversation_order += 1;
                                guard.conversations
                                    .insert(session_id, conversation.clone());
                                Some(Change::Conversation(conversation))
                            }
                        };
                        if let Some(change) = change {
                            publish(&mut guard, &change);
                            let _ = save_tx.send(Some(change));
                        }
                        Ok(())
                    }
                };
                match result {
                    Ok(()) => reply(&mut writer, &json!({"ok": true}))?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::SetDeferred {
                kind,
                project_id,
                number,
                deferred,
            } => {
                let result = {
                    let mut guard = state.lock().unwrap();
                    // A TODO changes projects, so it is kept by its id alone.
                    let project_id = if kind == DeferredKind::Todo {
                        0
                    } else {
                        project_id
                    };
                    if kind != DeferredKind::Todo && project_id < 1 {
                        Err(format!("project_id {project_id} is out of range"))
                    } else {
                        let card = DeferredCard {
                            kind,
                            project_id,
                            number,
                        };
                        if deferred {
                            guard.deferred_cards.insert(card);
                        } else {
                            guard.deferred_cards.remove(&card);
                        }
                        let change = Change::Deferred { card, deferred };
                        publish(&mut guard, &change);
                        let _ = save_tx.send(Some(change));
                        Ok(())
                    }
                };
                match result {
                    Ok(()) => reply(&mut writer, &json!({"ok": true}))?,
                    Err(error) => reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?,
                }
            }
            Request::ListConversations { project_id } => {
                let mut conversations: Vec<Conversation> = {
                    let guard = state.lock().unwrap();
                    guard
                        .conversations
                        .values()
                        .filter(|conversation| conversation.project_id == project_id)
                        .cloned()
                        .collect()
                };
                conversations.sort_by_key(|conversation| conversation.order);
                reply(
                    &mut writer,
                    &ConversationsResponse {
                        ok: true,
                        conversations: &conversations,
                    },
                )?;
            }
            Request::SetOpenWindows { socket, windows } => {
                {
                    let mut guard = state.lock().unwrap();
                    guard.open_windows.insert(socket.clone(), windows.clone());
                }
                let change = Change::OpenWindows { socket, windows };
                let _ = save_tx.send(Some(change));
                reply(&mut writer, &json!({"ok": true}))?;
            }
            // The amux server subscribes before it asks, so its list comes back
            // as an event on the same connection.
            Request::ListOpenWindows { socket } => {
                if let Some(subscription) = &_subscription {
                    let _ = subscription
                        .list_tx
                        .send(Outgoing::OpenWindows { socket });
                }
            }
            Request::AddProject { dir } => {
                if dir.is_empty() {
                    let error = "dir is empty";
                    reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?;
                    continue;
                }
                let project = {
                    let mut guard = state.lock().unwrap();
                    let last = guard
                        .projects
                        .values()
                        .map(|project| project.position + 1)
                        .max()
                        .unwrap_or(0);
                    let found = guard
                        .projects
                        .values()
                        .find(|project| project.dir == dir)
                        .map(|project| project.id);
                    match found {
                        Some(id) => {
                            let project = guard.projects.get_mut(&id).unwrap();
                            if !project.archived {
                                project.clone()
                            } else {
                                project.archived = false;
                                project.position = last;
                                let project = project.clone();
                                changed(&mut guard, &save_tx, &project);
                                project
                            }
                        }
                        None => {
                            let project = Project {
                                id: guard.next_project_id,
                                name: project_name(&dir),
                                dir,
                                position: last,
                                archived: false,
                                agent_dir: String::new(),
                            };
                            guard.next_project_id += 1;
                            guard.projects.insert(project.id, project.clone());
                            changed(&mut guard, &save_tx, &project);
                            project
                        }
                    }
                };
                reply(
                    &mut writer,
                    &ProjectResponse {
                        ok: true,
                        project: &project,
                    },
                )?;
            }
            Request::ListProjects => {
                let mut projects: Vec<Project> = {
                    let guard = state.lock().unwrap();
                    guard.projects.values().cloned().collect()
                };
                projects.sort_by_key(|project| (project.position, project.id));
                reply(
                    &mut writer,
                    &ProjectsResponse {
                        ok: true,
                        projects: &projects,
                    },
                )?;
            }
            Request::SetProjectOrder { project_ids } => {
                {
                    let mut guard = state.lock().unwrap();
                    for (position, id) in project_ids.iter().enumerate() {
                        let Some(project) = guard.projects.get_mut(id) else {
                            continue;
                        };
                        if project.position == position as i64 {
                            continue;
                        }
                        project.position = position as i64;
                        let project = project.clone();
                        changed(&mut guard, &save_tx, &project);
                    }
                }
                reply(&mut writer, &json!({"ok": true}))?;
            }
            Request::ArchiveProject { project_id } => {
                let found = {
                    let mut guard = state.lock().unwrap();
                    match guard.projects.get_mut(&project_id) {
                        Some(project) => {
                            if !project.archived {
                                project.archived = true;
                                let project = project.clone();
                                changed(&mut guard, &save_tx, &project);
                            }
                            true
                        }
                        None => false,
                    }
                };
                if found {
                    reply(&mut writer, &json!({"ok": true}))?;
                } else {
                    let error = format!("project {project_id} not found");
                    reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?;
                }
            }
            Request::SetProjectAgentDir {
                project_id,
                agent_dir,
            } => {
                let found = {
                    let mut guard = state.lock().unwrap();
                    match guard.projects.get_mut(&project_id) {
                        Some(project) => {
                            if project.agent_dir != agent_dir {
                                project.agent_dir = agent_dir;
                                let project = project.clone();
                                changed(&mut guard, &save_tx, &project);
                            }
                            true
                        }
                        None => false,
                    }
                };
                if found {
                    reply(&mut writer, &json!({"ok": true}))?;
                } else {
                    let error = format!("project {project_id} not found");
                    reply(
                        &mut writer,
                        &ErrorResponse {
                            ok: false,
                            error: &error,
                        },
                    )?;
                }
            }
            Request::Subscribe => {
                if let Some(stream) = writer.take() {
                    let list_tx = subscribe(stream, &state);
                    _subscription = Some(Subscription {
                        state: Arc::clone(&state),
                        save_tx: save_tx.clone(),
                        list_tx,
                    });
                }
            }
        }
    }
}

// amux サーバーがつないでいる間だけ動き、最後の1つが離れたら終わる。
struct Subscription {
    state: Arc<Mutex<State>>,
    save_tx: Sender<Option<Change>>,
    list_tx: Sender<Outgoing>,
}

impl Drop for Subscription {
    fn drop(&mut self) {
        let mut guard = self.state.lock().unwrap();
        guard.subscribed -= 1;
        if guard.subscribed == 0 {
            let _ = self.save_tx.send(None);
            // 終了の合図より後の変更を受けて失わないよう、ロックを返さない。
            std::mem::forget(guard);
        }
    }
}

// What goes to one subscribed connection: a change for everyone, or the one
// connection's open windows, which the others must not see.
enum Outgoing {
    Change(Change),
    OpenWindows { socket: String },
}

fn subscribe(mut stream: UnixStream, state: &Arc<Mutex<State>>) -> Sender<Outgoing> {
    let (tx, rx) = mpsc::channel::<Outgoing>();
    let state = Arc::clone(state);
    // Keep a snapshot in the subscriber thread so publishing a change only clones
    // the changed item instead of the whole list on the request thread.
    let (
        mut local,
        mut local_projects,
        mut local_card_states,
        mut local_conversations,
        mut local_deferred,
        found,
        usage,
    ) = {
        let mut guard = state.lock().unwrap();
        let local = guard.todos.clone();
        let local_projects = guard.projects.clone();
        let local_card_states = guard.card_states.clone();
        let local_conversations = guard.conversations.clone();
        let local_deferred = guard.deferred_cards.clone();
        let found = guard.candidates.clone();
        let usage = Arc::clone(&guard.usage);
        guard.subscribers.push(tx.clone());
        guard.subscribed += 1;
        (
            local,
            local_projects,
            local_card_states,
            local_conversations,
            local_deferred,
            found,
            usage,
        )
    };

    thread::spawn(move || {
        if send_projects(&mut stream, &local_projects).is_err() {
            return;
        }
        // Before the todos: a caller that waits for its own todo change must not
        // find the candidate list arriving after it.
        if let Some(found) = found {
            if send_candidates(&mut stream, &found).is_err() {
                return;
            }
        }
        let project_ids: BTreeSet<i64> = local.values().map(|todo| todo.project_id).collect();
        for project_id in project_ids {
            if send_todos(&mut stream, &local, project_id).is_err() {
                return;
            }
        }
        let card_project_ids: BTreeSet<i64> = local_card_states
            .values()
            .map(|state| state.project_id)
            .collect();
        for project_id in card_project_ids {
            if send_card_states(&mut stream, &local_card_states, project_id).is_err() {
                return;
            }
        }
        let conversation_project_ids: BTreeSet<i64> = local_conversations
            .values()
            .map(|conversation| conversation.project_id)
            .collect();
        for project_id in conversation_project_ids {
            if send_conversations(&mut stream, &local_conversations, project_id).is_err() {
                return;
            }
        }
        if !usage.is_empty() && send_usage(&mut stream, &usage).is_err() {
            return;
        }
        if !local_deferred.is_empty() && send_deferred(&mut stream, &local_deferred).is_err() {
            return;
        }
        while let Ok(message) = rx.recv() {
            let change = match message {
                Outgoing::Change(change) => change,
                Outgoing::OpenWindows { socket } => {
                    let windows = {
                        let guard = state.lock().unwrap();
                        let mut windows = guard
                            .open_windows
                            .get(&socket)
                            .cloned()
                            .unwrap_or_default();
                        // A window resumed into another conversation keeps the
                        // model that conversation had, even when the
                        // conversation has no model of its own.
                        for window in &mut windows {
                            if let Some(conversation) =
                                guard.conversations.get(&window.resume_id)
                            {
                                window.model = conversation.model.clone();
                            }
                        }
                        windows
                    };
                    if send_open_windows(&mut stream, &socket, &windows).is_err() {
                        break;
                    }
                    continue;
                }
            };
            match change {
                Change::Todo(todo) => {
                    let project_id = todo.project_id;
                    let old_project_id = local.insert(todo.id, todo).map(|old| old.project_id);
                    if send_todos(&mut stream, &local, project_id).is_err() {
                        break;
                    }
                    // A moved TODO leaves the list it was in, so that list is sent again.
                    if let Some(old_project_id) = old_project_id {
                        if old_project_id != project_id
                            && send_todos(&mut stream, &local, old_project_id).is_err()
                        {
                            break;
                        }
                    }
                }
                Change::TodoRemoved { project_id, id } => {
                    local.remove(&id);
                    if send_todos(&mut stream, &local, project_id).is_err() {
                        break;
                    }
                }
                Change::Project(project) => {
                    local_projects.insert(project.id, project);
                    if send_projects(&mut stream, &local_projects).is_err() {
                        break;
                    }
                }
                Change::Candidates(found) => {
                    if send_candidates(&mut stream, &found).is_err() {
                        break;
                    }
                }
                Change::Usage(services) => {
                    if send_usage(&mut stream, &services).is_err() {
                        break;
                    }
                }
                Change::CardState {
                    project_id,
                    kind,
                    number,
                    state,
                } => {
                    let key = (project_id, kind, number);
                    match state {
                        Some(state) => {
                            local_card_states.insert(
                                key,
                                CardState {
                                    project_id,
                                    kind,
                                    number,
                                    state,
                                },
                            );
                        }
                        None => {
                            local_card_states.remove(&key);
                        }
                    }
                    if send_card_states(&mut stream, &local_card_states, project_id).is_err() {
                        break;
                    }
                }
                Change::Deferred { card, deferred } => {
                    if deferred {
                        local_deferred.insert(card);
                    } else {
                        local_deferred.remove(&card);
                    }
                    if send_deferred(&mut stream, &local_deferred).is_err() {
                        break;
                    }
                }
                Change::Conversation(conversation) => {
                    let project_id = conversation.project_id;
                    local_conversations.insert(conversation.session_id.clone(), conversation);
                    if send_conversations(&mut stream, &local_conversations, project_id).is_err() {
                        break;
                    }
                }
                Change::ConversationRemoved {
                    project_id,
                    session_id,
                } => {
                    local_conversations.remove(&session_id);
                    if send_conversations(&mut stream, &local_conversations, project_id).is_err() {
                        break;
                    }
                }
                // Saved only: a socket's list goes to that connection alone.
                Change::OpenWindows { .. } => {}
            }
        }
    });
    tx
}

fn send_projects(stream: &mut UnixStream, projects: &BTreeMap<i64, Project>) -> io::Result<()> {
    let event = ProjectsEvent {
        event: "projects",
        projects: projects.values().collect(),
    };
    send_json(stream, &event)
}

fn send_todos(
    stream: &mut UnixStream,
    todos: &BTreeMap<i64, Todo>,
    project_id: i64,
) -> io::Result<()> {
    let event = TodosEvent {
        event: "todos",
        project_id,
        todos: ProjectTodos { todos, project_id },
    };
    send_json(stream, &event)
}

fn send_candidates(stream: &mut UnixStream, candidates: &[Candidate]) -> io::Result<()> {
    let event = CandidatesEvent {
        event: "candidates",
        candidates,
    };
    send_json(stream, &event)
}

fn send_usage(stream: &mut UnixStream, services: &[Service]) -> io::Result<()> {
    let event = UsageEvent {
        event: "usage",
        services,
    };
    send_json(stream, &event)
}

fn send_card_states(
    stream: &mut UnixStream,
    states: &BTreeMap<(i64, CardKind, i64), CardState>,
    project_id: i64,
) -> io::Result<()> {
    let event = CardStatesEvent {
        event: "card_states",
        project_id,
        states: ProjectCardStates { states, project_id },
    };
    send_json(stream, &event)
}

fn send_deferred(
    stream: &mut UnixStream,
    cards: &BTreeSet<DeferredCard>,
) -> io::Result<()> {
    let event = DeferredEvent {
        event: "deferred",
        cards: cards.iter().collect(),
    };
    send_json(stream, &event)
}

fn send_conversations(
    stream: &mut UnixStream,
    conversations: &BTreeMap<String, Conversation>,
    project_id: i64,
) -> io::Result<()> {
    let event = ConversationsEvent {
        event: "conversations",
        project_id,
        conversations: ProjectConversations {
            conversations,
            project_id,
        },
    };
    send_json(stream, &event)
}

fn send_open_windows(
    stream: &mut UnixStream,
    socket: &str,
    windows: &[OpenWindow],
) -> io::Result<()> {
    let event = OpenWindowsEvent {
        event: "open_windows",
        socket,
        windows,
    };
    send_json(stream, &event)
}

fn changed(state: &mut State, save_tx: &Sender<Option<Change>>, project: &Project) {
    publish(state, &Change::Project(project.clone()));
    let _ = save_tx.send(Some(Change::Project(project.clone())));
}

fn first_title_line(text: &str) -> String {
    text.lines()
        .map(str::trim)
        .find(|line| !line.is_empty())
        .unwrap_or("")
        .chars()
        .take(30)
        .collect()
}

// Run the one-shot naming call in the environment of the conversation that
// asked for the name, not the environment the server started in: a server
// started inside an agent's session inherits variables like ANTHROPIC_BASE_URL
// that stop working when the session ends.
fn agent_title(agent: &str, prompt: &str, env: &BTreeMap<String, String>) -> Option<String> {
    let mut command = match agent {
        "claude" => {
            let mut command = Command::new("claude");
            command.args([
                "-p",
                "--model",
                "haiku",
                "--tools",
                "",
                "--strict-mcp-config",
                "--setting-sources",
                "",
                "--disable-slash-commands",
                "--no-session-persistence",
            ]);
            command
        }
        "codex" => {
            let mut command = Command::new("codex");
            command.args([
                "exec",
                "--skip-git-repo-check",
                "--sandbox",
                "read-only",
                "--ephemeral",
                "-",
            ]);
            command
        }
        _ => return None,
    };
    let mut child = command
        .env_clear()
        .envs(env)
        .env_remove("AMUX_PANE")
        .env_remove("AMUX_BIN")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .ok()?;
    let input = format!("{TITLE_PROMPT}\n\n{prompt}");
    if child.stdin.take()?.write_all(input.as_bytes()).is_err() {
        let _ = child.wait();
        return None;
    }
    let deadline = Instant::now() + Duration::from_secs(60);
    loop {
        match child.try_wait() {
            Ok(Some(_)) => break,
            Ok(None) if Instant::now() < deadline => {
                thread::sleep(Duration::from_millis(100));
            }
            Ok(None) => {
                let _ = child.kill();
                let _ = child.wait();
                return None;
            }
            Err(_) => {
                let _ = child.kill();
                let _ = child.wait();
                return None;
            }
        }
    }
    let output = child.wait_with_output().ok()?;
    if !output.status.success() {
        return None;
    }
    let stdout = String::from_utf8_lossy(&output.stdout);
    let title = first_title_line(&stdout);
    if title.is_empty() || title == WAITING_TITLE {
        None
    } else {
        Some(title)
    }
}

fn name_waiting(
    state: Arc<Mutex<State>>,
    save_tx: Sender<Option<Change>>,
    id: i64,
    agent: String,
    prompt: String,
    title: String,
    env: BTreeMap<String, String>,
) {
    let title = if title.is_empty() {
        agent_title(&agent, &prompt, &env)
    } else {
        Some(first_title_line(&title))
    };
    let Some(title) = title.filter(|title| !title.is_empty()) else {
        return;
    };
    let mut guard = state.lock().unwrap();
    let updated = match guard.todos.get_mut(&id) {
        Some(todo) if todo.title == WAITING_TITLE => {
            todo.title = title;
            todo.updated_at = now();
            Some(todo.clone())
        }
        _ => None,
    };
    if let Some(todo) = updated {
        if todo.title != WAITING_TITLE {
            guard.waiting.remove(&id);
        }
        publish(&mut guard, &Change::Todo(todo.clone()));
        let _ = save_tx.send(Some(Change::Todo(todo)));
    }
}

fn publish(state: &mut State, change: &Change) {
    if state.subscribers.is_empty() {
        return;
    }
    state
        .subscribers
        .retain(|subscriber| subscriber.send(Outgoing::Change(change.clone())).is_ok());
}

fn valid_date(text: &str) -> bool {
    let bytes = text.as_bytes();
    if bytes.len() != 10 || bytes[4] != b'-' || bytes[7] != b'-' {
        return false;
    }
    if bytes
        .iter()
        .enumerate()
        .any(|(i, c)| i != 4 && i != 7 && !c.is_ascii_digit())
    {
        return false;
    }
    let year: i32 = text[0..4].parse().unwrap();
    let month: u32 = text[5..7].parse().unwrap();
    let day: u32 = text[8..10].parse().unwrap();
    if month < 1 || month > 12 || day < 1 {
        return false;
    }
    let leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    let days = match month {
        1 | 3 | 5 | 7 | 8 | 10 | 12 => 31,
        4 | 6 | 9 | 11 => 30,
        _ => {
            if leap {
                29
            } else {
                28
            }
        }
    };
    day <= days
}

fn project_name(dir: &str) -> String {
    Path::new(dir)
        .file_name()
        .and_then(|name| name.to_str())
        .map(str::to_string)
        .unwrap_or_else(|| dir.to_string())
}

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

fn reply<T: Serialize>(writer: &mut Option<UnixStream>, value: &T) -> io::Result<()> {
    match writer {
        Some(stream) => send_json(stream, value),
        None => Ok(()),
    }
}

fn send_json<T: Serialize>(stream: &mut UnixStream, value: &T) -> io::Result<()> {
    let mut line = serde_json::to_vec(value).map_err(io::Error::other)?;
    line.push(b'\n');
    stream.write_all(&line)?;
    stream.flush()
}
