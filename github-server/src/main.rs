// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::{self, Command};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const CHECK_INTERVAL: Duration = Duration::from_secs(60);
// 保存する RepoData の形を変えたら上げる。古いデータは中身を取り直す。
const REPO_DATA_VERSION: u64 = 5;

// The language the banners amux shows are written in.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Language {
    En,
    Ja,
}

impl Language {
    fn parse(value: &str) -> Language {
        if value.starts_with("ja") {
            Language::Ja
        } else {
            Language::En
        }
    }
}

// Why amux's own fetch failed. GitHub's own words are not in here; they are
// shown as they arrive.
#[derive(Debug, Clone, PartialEq)]
enum FailureReason {
    Http(u16),
    Unreadable,
    BadResponse,
    GraphQl,
    BadRepo(String),
    NoRepo,
    NoIssue,
    NoPr,
}

impl FailureReason {
    fn text(&self, lang: Language) -> String {
        match self {
            FailureReason::Http(code) => format!("HTTP {code}"),
            FailureReason::BadRepo(repo) => match lang {
                Language::Ja => format!("repo 名が不正です: {repo}"),
                Language::En => format!("Invalid repository name: {repo}"),
            },
            FailureReason::Unreadable => match lang {
                Language::Ja => "応答を読めませんでした".to_string(),
                Language::En => "Could not read the response".to_string(),
            },
            FailureReason::BadResponse => match lang {
                Language::Ja => "応答の形が違います".to_string(),
                Language::En => "The response has an unexpected shape".to_string(),
            },
            FailureReason::GraphQl => match lang {
                Language::Ja => "GraphQL のエラー".to_string(),
                Language::En => "GraphQL error".to_string(),
            },
            FailureReason::NoRepo => match lang {
                Language::Ja => "repo が返りませんでした".to_string(),
                Language::En => "GitHub did not return the repository".to_string(),
            },
            FailureReason::NoIssue => match lang {
                Language::Ja => "Issue が返りませんでした".to_string(),
                Language::En => "GitHub did not return the issue".to_string(),
            },
            FailureReason::NoPr => match lang {
                Language::Ja => "PR が返りませんでした".to_string(),
                Language::En => "GitHub did not return the PR".to_string(),
            },
        }
    }
}

// A banner to show for a repo, kept unrendered so a language change applies.
#[derive(Debug, Clone, PartialEq)]
enum Banner {
    Stale(StaleBanner),
    Plain(PlainBanner),
}

#[derive(Debug, Clone, PartialEq)]
enum StaleBanner {
    Offline,
    Failed(FailureReason),
}

#[derive(Debug, Clone, PartialEq)]
enum PlainBanner {
    Login,
    NoAccess(String),
}

impl Banner {
    fn render(&self, lang: Language, last_fetched: Option<i64>) -> String {
        match self {
            Banner::Stale(stale) => {
                let message = match stale {
                    StaleBanner::Offline => match lang {
                        Language::Ja => "GitHub に届きません（オフライン）".to_string(),
                        Language::En => "GitHub is unreachable (offline)".to_string(),
                    },
                    StaleBanner::Failed(reason) => match lang {
                        Language::Ja => format!(
                            "GitHub から取れませんでした（{}）",
                            reason.text(lang)
                        ),
                        Language::En => {
                            format!("Could not fetch from GitHub ({})", reason.text(lang))
                        }
                    },
                };
                match lang {
                    Language::Ja => {
                        format!("{message}・最終 {}", format_local_time(last_fetched))
                    }
                    Language::En => {
                        format!("{message} · last {}", format_local_time(last_fetched))
                    }
                }
            }
            Banner::Plain(plain) => match plain {
                PlainBanner::Login => match lang {
                    Language::Ja => "`gh auth login` が必要です".to_string(),
                    Language::En => "`gh auth login` is required".to_string(),
                },
                PlainBanner::NoAccess(repo) => match lang {
                    Language::Ja => format!("どのアカウントでも {repo} を読めません"),
                    Language::En => format!("No account can read {repo}"),
                },
            },
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct Issue {
    number: u64,
    title: String,
    state: String,
    updated_at: String,
    #[serde(default)]
    node_id: String,
    #[serde(default)]
    labels: Vec<String>,
    #[serde(default)]
    assignees: Vec<String>,
    #[serde(default)]
    author: Option<String>,
    #[serde(default)]
    author_trusted: bool,
    #[serde(default)]
    comments: u64,
    #[serde(default)]
    due: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct PullRequest {
    number: u64,
    title: String,
    state: String,
    updated_at: String,
    is_draft: bool,
    review_decision: Option<String>,
    #[serde(default)]
    issues: Vec<u64>,
    #[serde(default)]
    node_id: String,
    #[serde(default)]
    labels: Vec<String>,
    #[serde(default)]
    assignees: Vec<String>,
    #[serde(default)]
    reviewers: Vec<String>,
    #[serde(default)]
    ci: Option<String>,
    #[serde(default)]
    conflict: Option<String>,
    #[serde(default)]
    author: Option<String>,
    #[serde(default)]
    author_trusted: bool,
    #[serde(default)]
    review_state: Option<String>,
    #[serde(default)]
    review_verdict: Option<String>,
    // 判定に使ったレビューを書いた時点の先頭コミットと、今の先頭コミット。
    #[serde(default)]
    review_oid: Option<String>,
    #[serde(default)]
    head_oid: Option<String>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct RepoData {
    #[serde(default)]
    issues: BTreeMap<u64, Issue>,
    #[serde(default)]
    prs: BTreeMap<u64, PullRequest>,
    #[serde(default)]
    etag: Option<String>,
    #[serde(default)]
    cursor: Option<String>,
    #[serde(default)]
    initialized: bool,
    #[serde(default)]
    version: u64,
    #[serde(default)]
    last_fetched: Option<i64>,
    #[serde(default)]
    account: Option<String>,
    #[serde(skip)]
    banner: Option<Banner>,
    // list と通知で返すカードの JSON。項目が変わったときにロックの外で作り直す。
    #[serde(skip)]
    cards_json: Option<Arc<String>>,
}

impl RepoData {
    fn refresh_cards(&mut self, actions: &BTreeMap<u64, ActionStatus>) {
        let text = serde_json::to_string(&build_cards(self, actions)).expect("cards serialize");
        self.cards_json = Some(Arc::new(text));
    }
}

// GitHub への操作の途中経過。同期で取ったデータとは別に、メモリだけに持つ。
#[derive(Debug, Clone, Default, PartialEq, Eq)]
struct ActionStatus {
    pending: Option<String>,
    failed: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum CardAction {
    Merge,
    Close,
    Approve,
}

impl CardAction {
    fn parse(value: &str) -> Option<CardAction> {
        match value {
            "merge" => Some(CardAction::Merge),
            "close" => Some(CardAction::Close),
            "approve" => Some(CardAction::Approve),
            _ => None,
        }
    }

    fn as_str(self) -> &'static str {
        match self {
            CardAction::Merge => "merge",
            CardAction::Close => "close",
            CardAction::Approve => "approve",
        }
    }
}

#[derive(Debug, Clone)]
struct ProjectState {
    dir: PathBuf,
    repo: Option<String>,
    pending_sync: bool,
    check_pending: bool,
}

#[derive(Debug, Clone)]
struct ProjectRow {
    id: String,
    dir: String,
    repo: Option<String>,
}

struct State {
    projects: BTreeMap<String, ProjectState>,
    // amux サーバーごとの一覧。projects はこの和で、後から送った接続の dir を使う。
    held: Vec<(u64, Vec<ProjectSpec>)>,
    next_client: u64,
    repos: BTreeMap<String, RepoData>,
    subscribers: Vec<Sender<Arc<String>>>,
    subscribed: usize,
    actions: BTreeMap<String, BTreeMap<u64, ActionStatus>>,
    language: Language,
}

#[derive(Debug, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
enum Request {
    SetProjects { projects: Vec<ProjectSpec> },
    List { project: String },
    Sync { project: String },
    Action { project: String, number: u64, action: String },
    SetLanguage { language: String },
    Subscribe { #[serde(default)] language: Option<String> },
}

#[derive(Debug, Clone, Deserialize)]
struct ProjectSpec {
    id: String,
    dir: PathBuf,
}

#[derive(Debug, Clone)]
struct ResolveJob {
    id: String,
    dir: PathBuf,
}

#[derive(Clone, Serialize)]
struct Card {
    number: u64,
    kind: &'static str,
    title: String,
    column: &'static str,
    issues: Vec<u64>,
    pending: Option<String>,
    failed: Option<String>,
    labels: Vec<String>,
    assignees: Vec<String>,
    reviewers: Vec<String>,
    ci: Option<String>,
    conflict: Option<String>,
    state: &'static str,
    author: Option<String>,
    author_trusted: bool,
    head: Option<String>,
    comments: Option<u64>,
    due: Option<String>,
}

enum SaveOp {
    Projects(Vec<ProjectRow>),
    Repo(String, RepoData),
}

#[derive(Debug, Clone)]
struct ActionJob {
    project: String,
    repo: String,
    number: u64,
    action: CardAction,
    node_id: String,
    is_pr: bool,
    account: Option<String>,
}

fn main() {
    let mut args = env::args().skip(1);
    let command = args.next().unwrap_or_else(|| usage());
    let code = match command.as_str() {
        "serve" => match serve() {
            Ok(()) => 0,
            Err(err) => {
                eprintln!("amux-github: {err}");
                1
            }
        },
        _ => usage(),
    };
    process::exit(code);
}

fn usage() -> ! {
    eprintln!("usage: amux-github serve");
    process::exit(2);
}

fn state_dir() -> PathBuf {
    PathBuf::from(env::var_os("HOME").expect("HOME is not set")).join(".local/state/amux")
}

fn socket_path() -> PathBuf {
    match env::var_os("AMUX_GITHUB_SOCKET") {
        Some(path) => PathBuf::from(path),
        None => state_dir().join("github.sock"),
    }
}

fn db_path() -> PathBuf {
    match env::var_os("AMUX_GITHUB_DB") {
        Some(path) => PathBuf::from(path),
        None => state_dir().join("github.db"),
    }
}

fn api_base() -> String {
    env::var("AMUX_GITHUB_API").unwrap_or_else(|_| "https://api.github.com".to_string())
}

fn ensure_parent(path: &Path) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
            // 既定の場所には private repo のタイトルなどが入るので、所有者だけが読めるようにする。
            if parent == state_dir() {
                fs::set_permissions(parent, fs::Permissions::from_mode(0o700))?;
            }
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
    let socket_path = socket_path();
    let db_path = db_path();
    ensure_parent(&socket_path)?;
    ensure_parent(&db_path)?;
    let _lock = match lock_db(&db_path) {
        Ok(lock) => lock,
        Err(err) if err.kind() == io::ErrorKind::WouldBlock => {
            return Err("already running".into());
        }
        Err(err) => return Err(err.into()),
    };
    let _ = fs::remove_file(&socket_path);
    let listener = UnixListener::bind(&socket_path)?;

    let conn = Connection::open(&db_path)?;
    conn.pragma_update(None, "journal_mode", "WAL")?;
    conn.execute_batch(
        "CREATE TABLE IF NOT EXISTS projects (
            id TEXT PRIMARY KEY,
            dir TEXT NOT NULL,
            repo TEXT
        );
        CREATE TABLE IF NOT EXISTS repos (
            repo TEXT PRIMARY KEY,
            data TEXT NOT NULL
        );",
    )?;
    let (projects, repos) = load_state(&conn)?;

    let (save_tx, save_rx) = mpsc::channel();
    thread::spawn(move || saver(conn, save_rx));

    let state = Arc::new(Mutex::new(State {
        projects,
        held: Vec::new(),
        next_client: 0,
        repos,
        subscribers: Vec::new(),
        subscribed: 0,
        actions: BTreeMap::new(),
        // amux sends its language on subscribe; the default keeps a plain
        // client, and the tests, on the Japanese it showed before.
        language: Language::Ja,
    }));

    let (check_tx, check_rx) = mpsc::channel();
    let checker_state = Arc::clone(&state);
    let checker_save = save_tx.clone();
    let api = api_base();
    let checker_api = api.clone();
    thread::spawn(move || checker(checker_state, checker_save, check_rx, checker_api));

    let (action_tx, action_rx) = mpsc::channel();
    let action_state = Arc::clone(&state);
    let action_check = check_tx.clone();
    thread::spawn(move || action_worker(action_state, action_check, action_rx, api));

    let (resolve_tx, resolve_rx) = mpsc::channel();
    let resolver_state = Arc::clone(&state);
    let resolver_save = save_tx.clone();
    let resolver_check = check_tx.clone();
    thread::spawn(move || resolver(resolver_state, resolver_save, resolver_check, resolve_rx));

    {
        let guard = state.lock().unwrap();
        for (id, project) in &guard.projects {
            if project.repo.is_none() {
                let _ = resolve_tx.send(ResolveJob {
                    id: id.clone(),
                    dir: project.dir.clone(),
                });
            }
        }
    }

    for stream in listener.incoming() {
        match stream {
            Ok(stream) => {
                let state = Arc::clone(&state);
                let save_tx = save_tx.clone();
                let check_tx = check_tx.clone();
                let resolve_tx = resolve_tx.clone();
                let action_tx = action_tx.clone();
                thread::spawn(move || {
                    if let Err(err) = handle_connection(
                        stream,
                        state,
                        save_tx,
                        check_tx,
                        resolve_tx,
                        action_tx,
                    ) {
                        eprintln!("amux-github: connection: {err}");
                    }
                });
            }
            Err(err) => eprintln!("amux-github: accept: {err}"),
        }
    }
    Ok(())
}

fn load_state(
    conn: &Connection,
) -> rusqlite::Result<(BTreeMap<String, ProjectState>, BTreeMap<String, RepoData>)> {
    let mut projects = BTreeMap::new();
    {
        let mut stmt = conn.prepare("SELECT id, dir, repo FROM projects ORDER BY id")?;
        let rows = stmt.query_map([], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, String>(1)?,
                row.get::<_, Option<String>>(2)?,
            ))
        })?;
        for row in rows {
            let (id, dir, repo) = row?;
            projects.insert(
                id,
                ProjectState {
                    dir: PathBuf::from(dir),
                    repo,
                    pending_sync: false,
                    check_pending: false,
                },
            );
        }
    }

    let mut repos = BTreeMap::new();
    {
        let mut stmt = conn.prepare("SELECT repo, data FROM repos")?;
        let rows = stmt.query_map([], |row| {
            Ok((row.get::<_, String>(0)?, row.get::<_, String>(1)?))
        })?;
        for row in rows {
            let (repo, data) = row?;
            match serde_json::from_str::<RepoData>(&data) {
                Ok(mut data) => {
                    if data.version < REPO_DATA_VERSION {
                        // ETag を残すと 304 で止まり、カーソルを残すと古い項目が来ない。
                        data.version = REPO_DATA_VERSION;
                        data.initialized = false;
                        data.etag = None;
                        data.cursor = None;
                    }
                    data.banner = None;
                    data.refresh_cards(&BTreeMap::new());
                    repos.insert(repo, data);
                }
                Err(err) => eprintln!("amux-github: database: {repo}: {err}"),
            }
        }
    }
    Ok((projects, repos))
}

// 前と同じ dir の project は状態を引き継ぎ、新しく出た project を返す。
fn rebuild_projects(state: &mut State) -> Vec<ResolveJob> {
    let mut wanted = BTreeMap::new();
    for (_, specs) in &state.held {
        for spec in specs {
            wanted.insert(spec.id.clone(), spec.dir.clone());
        }
    }
    let mut old = std::mem::take(&mut state.projects);
    let mut fresh = Vec::new();
    for (id, dir) in wanted {
        let project = match old.remove(&id).filter(|project| project.dir == dir) {
            Some(project) => project,
            None => {
                fresh.push(ResolveJob {
                    id: id.clone(),
                    dir: dir.clone(),
                });
                ProjectState {
                    dir,
                    repo: None,
                    pending_sync: false,
                    check_pending: false,
                }
            }
        };
        state.projects.insert(id, project);
    }
    fresh
}

fn project_rows(projects: &BTreeMap<String, ProjectState>) -> Vec<ProjectRow> {
    projects
        .iter()
        .map(|(id, project)| ProjectRow {
            id: id.clone(),
            dir: project.dir.to_string_lossy().into_owned(),
            repo: project.repo.clone(),
        })
        .collect()
}

fn saver(mut conn: Connection, rx: Receiver<SaveOp>) {
    while let Ok(first) = rx.recv() {
        let mut batch = vec![first];
        while let Ok(op) = rx.try_recv() {
            batch.push(op);
        }
        if let Err(err) = save_batch(&mut conn, &batch) {
            eprintln!("amux-github: save: {err}");
        }
    }
}

fn save_batch(conn: &mut Connection, batch: &[SaveOp]) -> rusqlite::Result<()> {
    let tx = conn.transaction()?;
    for op in batch {
        match op {
            SaveOp::Projects(rows) => {
                tx.execute("DELETE FROM projects", [])?;
                {
                    let mut stmt = tx.prepare("INSERT INTO projects (id, dir, repo) VALUES (?1, ?2, ?3)")?;
                    for row in rows {
                        stmt.execute(params![row.id, row.dir, row.repo])?;
                    }
                }
            }
            SaveOp::Repo(repo, data) => {
                let text = serde_json::to_string(data).expect("repo data serializes");
                tx.execute(
                    "INSERT INTO repos (repo, data) VALUES (?1, ?2)
                     ON CONFLICT(repo) DO UPDATE SET data = excluded.data",
                    params![repo, text],
                )?;
            }
        }
    }
    tx.commit()
}

fn handle_connection(
    stream: UnixStream,
    state: Arc<Mutex<State>>,
    save_tx: Sender<SaveOp>,
    check_tx: Sender<String>,
    resolve_tx: Sender<ResolveJob>,
    action_tx: Sender<ActionJob>,
) -> io::Result<()> {
    let mut reader = BufReader::new(stream.try_clone()?);
    let writer = Arc::new(Mutex::new(stream));
    let mut client = Client::new(Arc::clone(&state), save_tx.clone(), resolve_tx.clone());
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
                    &writer,
                    &json!({"ok": false, "error": format!("invalid request: {err}")}),
                )?;
                continue;
            }
        };

        match request {
            Request::SetProjects { projects } => {
                let mut to_resolve: Vec<ResolveJob> = projects
                    .iter()
                    .map(|spec| ResolveJob {
                        id: spec.id.clone(),
                        dir: spec.dir.clone(),
                    })
                    .collect();
                {
                    let mut guard = state.lock().unwrap();
                    guard.held.retain(|(id, _)| *id != client.id);
                    guard.held.push((client.id, projects));
                    for job in rebuild_projects(&mut guard) {
                        if !to_resolve.iter().any(|known| known.id == job.id) {
                            to_resolve.push(job);
                        }
                    }
                    let rows = project_rows(&guard.projects);
                    drop(guard);
                    let _ = save_tx.send(SaveOp::Projects(rows));
                }
                // origin が変わっているかもしれないので、前の repo を出しつつ裏で読み直す。
                for job in to_resolve {
                    let _ = resolve_tx.send(job);
                }
                send_json(&writer, &json!({"ok": true}))?;
            }
            Request::List { project } => {
                let (repo, login, banner, cards) = {
                    let guard = state.lock().unwrap();
                    cards_snapshot(&guard, &project)
                };
                let line = cards_line(
                    r#""ok":true"#,
                    &project,
                    repo.as_deref(),
                    login.as_deref(),
                    banner.as_deref(),
                    cards.as_deref(),
                );
                send_line(&writer, &line)?;
            }
            Request::Sync { project } => {
                let should_check = {
                    let mut guard = state.lock().unwrap();
                    match guard.projects.get_mut(&project) {
                        Some(state) if state.repo.is_some() => {
                            if state.check_pending {
                                false
                            } else {
                                state.check_pending = true;
                                true
                            }
                        }
                        Some(state) => {
                            state.pending_sync = true;
                            false
                        }
                        None => false,
                    }
                };
                if should_check {
                    let _ = check_tx.send(project);
                }
                send_json(&writer, &json!({"ok": true}))?;
            }
            Request::Action {
                project,
                number,
                action,
            } => {
                let card_action = match CardAction::parse(&action) {
                    Some(card_action) => card_action,
                    None => {
                        send_json(
                            &writer,
                            &json!({"ok": false, "error": format!("unknown action: {action}")}),
                        )?;
                        continue;
                    }
                };
                let job = {
                    let mut guard = state.lock().unwrap();
                    prepare_action(&mut guard, &project, number, card_action)
                };
                match job {
                    Some(job) => {
                        let _ = action_tx.send(job);
                        send_json(&writer, &json!({"ok": true}))?;
                    }
                    None => send_json(
                        &writer,
                        &json!({"ok": false, "error": "card not found"}),
                    )?,
                }
            }
            Request::Subscribe { language } => {
                if let Some(language) = language {
                    state.lock().unwrap().language = Language::parse(&language);
                }
                if !client.subscribed {
                    subscribe(Arc::clone(&writer), &state);
                    client.subscribed = true;
                }
            }
            Request::SetLanguage { language } => {
                let language = Language::parse(&language);
                let mut guard = state.lock().unwrap();
                if guard.language != language {
                    guard.language = language;
                    let projects: Vec<String> =
                        guard.projects.keys().cloned().collect();
                    for project in &projects {
                        publish_project(&mut guard, project);
                    }
                }
                drop(guard);
                send_json(&writer, &json!({"ok": true}))?;
            }
        }
    }
}

struct Client {
    id: u64,
    subscribed: bool,
    state: Arc<Mutex<State>>,
    save_tx: Sender<SaveOp>,
    resolve_tx: Sender<ResolveJob>,
}

impl Client {
    fn new(
        state: Arc<Mutex<State>>,
        save_tx: Sender<SaveOp>,
        resolve_tx: Sender<ResolveJob>,
    ) -> Client {
        let id = {
            let mut guard = state.lock().unwrap();
            guard.next_client += 1;
            guard.next_client
        };
        Client {
            id,
            subscribed: false,
            state,
            save_tx,
            resolve_tx,
        }
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        let mut guard = self.state.lock().unwrap();
        if self.subscribed {
            guard.subscribed -= 1;
            if guard.subscribed == 0 {
                process::exit(0);
            }
        }
        let held = guard.held.len();
        guard.held.retain(|(id, _)| *id != self.id);
        if guard.held.len() == held {
            return;
        }
        let to_resolve = rebuild_projects(&mut guard);
        let rows = project_rows(&guard.projects);
        drop(guard);
        let _ = self.save_tx.send(SaveOp::Projects(rows));
        for job in to_resolve {
            let _ = self.resolve_tx.send(job);
        }
    }
}

fn cards_snapshot(
    state: &State,
    project: &str,
) -> (Option<String>, Option<String>, Option<String>, Option<Arc<String>>) {
    let repo = state
        .projects
        .get(project)
        .and_then(|project| project.repo.clone());
    let data = repo
        .as_ref()
        .and_then(|repo| state.repos.get(repo));
    (
        repo,
        data.and_then(|data| data.account.clone()),
        data.and_then(|data| {
            data.banner
                .as_ref()
                .map(|banner| banner.render(state.language, data.last_fetched))
        }),
        data.and_then(|data| data.cards_json.clone()),
    )
}

// list の応答（head は "ok":true）と cards の通知（head は "event":"cards"）の1行。
fn cards_line(
    head: &str,
    project: &str,
    repo: Option<&str>,
    login: Option<&str>,
    banner: Option<&str>,
    cards: Option<&String>,
) -> String {
    let project = serde_json::to_string(project).expect("string serializes");
    let repo = serde_json::to_string(&repo).expect("string serializes");
    let login = serde_json::to_string(&login).expect("string serializes");
    let banner = serde_json::to_string(&banner).expect("string serializes");
    let loaded = cards.is_some();
    let cards = cards.map(String::as_str).unwrap_or("[]");
    format!("{{{head},\"project\":{project},\"repo\":{repo},\"login\":{login},\"banner\":{banner},\"loaded\":{loaded},\"cards\":{cards}}}\n")
}

fn refresh_cards_for_repo(state: &mut State, repo: &str) {
    let actions = state.actions.get(repo).cloned().unwrap_or_default();
    if let Some(data) = state.repos.get_mut(repo) {
        data.refresh_cards(&actions);
    }
}

// 受けた操作をその場で「操作中」にし、GitHub へは action_worker から送る。
fn prepare_action(
    state: &mut State,
    project: &str,
    number: u64,
    action: CardAction,
) -> Option<ActionJob> {
    let repo = state.projects.get(project)?.repo.clone()?;
    let (node_id, is_pr, account) = {
        let data = state.repos.get(&repo)?;
        if let Some(pr) = data.prs.get(&number) {
            (pr.node_id.clone(), true, data.account.clone())
        } else if let Some(issue) = data.issues.get(&number) {
            (issue.node_id.clone(), false, data.account.clone())
        } else {
            return None;
        }
    };

    let statuses = state.actions.entry(repo.clone()).or_default();
    let status = statuses.entry(number).or_default();
    status.pending = Some(action.as_str().to_string());
    status.failed = None;
    refresh_cards_for_repo(state, &repo);
    publish_project(state, project);

    Some(ActionJob {
        project: project.to_string(),
        repo,
        number,
        action,
        node_id,
        is_pr,
        account,
    })
}

fn action_worker(
    state: Arc<Mutex<State>>,
    check_tx: Sender<String>,
    rx: Receiver<ActionJob>,
    api: String,
) {
    let agent = ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(5))
        .timeout_read(Duration::from_secs(10))
        .timeout_write(Duration::from_secs(10))
        .build();
    let mut tokens: BTreeMap<String, String> = BTreeMap::new();

    while let Ok(job) = rx.recv() {
        let result = run_action(&agent, &api, &mut tokens, &job);
        let success = result.is_ok();
        {
            let mut guard = state.lock().unwrap();
            if let Some(statuses) = guard.actions.get_mut(&job.repo) {
                if let Some(status) = statuses.get_mut(&job.number) {
                    status.pending = None;
                    status.failed = match &result {
                        Ok(()) => None,
                        Err(reason) => Some(reason.clone()),
                    };
                }
            }
            refresh_cards_for_repo(&mut guard, &job.repo);
            publish_repo(&mut guard, &job.repo);
        }
        if success {
            let _ = check_tx.send(job.project);
        }
    }
}

fn run_action(
    agent: &ureq::Agent,
    api: &str,
    tokens: &mut BTreeMap<String, String>,
    job: &ActionJob,
) -> Result<(), String> {
    let mut accounts: Vec<String> = match &job.account {
        Some(account) => vec![account.clone()],
        None => gh_accounts(),
    };
    let mut listed = job.account.is_none();
    let mut index = 0;
    let mut tried = false;
    loop {
        if index == accounts.len() {
            if listed {
                break;
            }
            listed = true;
            for login in gh_accounts() {
                if !accounts.contains(&login) {
                    accounts.push(login);
                }
            }
            continue;
        }
        let login = accounts[index].clone();
        index += 1;

        let mut token = match token_for(&login, tokens) {
            Some(token) => token,
            None => continue,
        };
        tried = true;
        let mut outcome = send_mutation(agent, api, &token, job);
        if matches!(outcome, MutationOutcome::Unauthorized) {
            token = match refresh_token(&login, tokens) {
                Some(token) => token,
                None => continue,
            };
            outcome = send_mutation(agent, api, &token, job);
        }
        match outcome {
            MutationOutcome::Ok => return Ok(()),
            MutationOutcome::Unauthorized => {}
            MutationOutcome::Failed(reason) => return Err(reason),
        }
    }
    if tried {
        Err(login_banner())
    } else {
        Err("GitHub のトークンがありません".to_string())
    }
}

enum MutationOutcome {
    Ok,
    Unauthorized,
    Failed(String),
}

fn mutation_query(action: CardAction, is_pr: bool) -> &'static str {
    match (action, is_pr) {
        (CardAction::Merge, _) => {
            "mutation($id: ID!) { mergePullRequest(input: {pullRequestId: $id, mergeMethod: MERGE}) { clientMutationId } }"
        }
        (CardAction::Close, true) => {
            "mutation($id: ID!) { closePullRequest(input: {pullRequestId: $id}) { clientMutationId } }"
        }
        (CardAction::Close, false) => {
            "mutation($id: ID!) { closeIssue(input: {issueId: $id}) { clientMutationId } }"
        }
        (CardAction::Approve, _) => {
            "mutation($id: ID!) { addPullRequestReview(input: {pullRequestId: $id, event: APPROVE}) { clientMutationId } }"
        }
    }
}

fn send_mutation(
    agent: &ureq::Agent,
    api: &str,
    token: &str,
    job: &ActionJob,
) -> MutationOutcome {
    let payload = json!({
        "query": mutation_query(job.action, job.is_pr),
        "variables": {"id": job.node_id},
    });
    let body = serde_json::to_string(&payload).expect("mutation request serializes");
    let url = format!("{}/graphql", api.trim_end_matches('/'));

    let mut attempt = 1;
    let response = loop {
        match agent
            .post(&url)
            .set("Accept", "application/vnd.github+json")
            .set("Authorization", &format!("Bearer {token}"))
            .set("Content-Type", "application/json")
            .set("User-Agent", "amux-github/0.1")
            .send_string(&body)
        {
            Ok(response) => break response,
            Err(ureq::Error::Status(401, _)) => return MutationOutcome::Unauthorized,
            Err(ureq::Error::Status(code, _)) => {
                return MutationOutcome::Failed(format!("HTTP {code}"));
            }
            // GitHub が切った古い接続に POST を落とされると ureq は送り直さないので、届かなかった時だけ自分で送り直す。
            Err(ureq::Error::Transport(_)) => {
                if attempt == 3 {
                    return MutationOutcome::Failed("GitHub に届きません".to_string());
                }
                attempt += 1;
            }
        }
    };
    let text = match response.into_string() {
        Ok(text) => text,
        Err(_) => return MutationOutcome::Failed("応答を読めませんでした".to_string()),
    };
    let response = match serde_json::from_str::<MutationResponse>(&text) {
        Ok(response) => response,
        Err(_) => return MutationOutcome::Failed("応答の形が違います".to_string()),
    };
    if let Some(error) = response.errors.first() {
        let reason = error
            .get("message")
            .and_then(Value::as_str)
            .unwrap_or("GraphQL のエラー");
        return MutationOutcome::Failed(reason.to_string());
    }
    MutationOutcome::Ok
}

#[derive(Deserialize)]
struct MutationResponse {
    #[serde(default)]
    errors: Vec<Value>,
}

fn build_cards(data: &RepoData, actions: &BTreeMap<u64, ActionStatus>) -> Vec<Card> {
    let linked: BTreeSet<u64> = data
        .prs
        .values()
        .flat_map(|pr| pr.issues.iter().copied())
        .collect();
    let status = |number: u64| {
        actions
            .get(&number)
            .map(|status| (status.pending.clone(), status.failed.clone()))
            .unwrap_or((None, None))
    };

    let mut cards = Vec::new();
    for issue in data.issues.values() {
        if linked.contains(&issue.number) {
            continue;
        }
        let (pending, failed) = status(issue.number);
        cards.push(Card {
            number: issue.number,
            kind: "issue",
            title: issue.title.clone(),
            column: "implementation",
            issues: Vec::new(),
            pending,
            failed,
            labels: issue.labels.clone(),
            assignees: issue.assignees.clone(),
            reviewers: Vec::new(),
            ci: None,
            conflict: None,
            state: "todo",
            author: issue.author.clone(),
            author_trusted: issue.author_trusted,
            head: None,
            comments: Some(issue.comments),
            due: issue.due.clone(),
        });
    }
    for pr in data.prs.values() {
        // GitHub で承認できない自分の PR のために、最新コミットへの判定がマージ待ちなら承認済みとみなす。
        // CI が落ちていれば、自動修正に回るようにレビューの列に残す。
        let column = if pr.is_draft {
            "implementation"
        } else if pr.review_decision.as_deref() == Some("APPROVED")
            || (effective_verdict(pr) == Some("merge_waiting")
                && pr.ci.as_deref() != Some("failure"))
        {
            "approved"
        } else {
            "review"
        };
        let mut issues = pr.issues.clone();
        issues.sort_unstable();
        issues.dedup();
        let (pending, failed) = status(pr.number);
        cards.push(Card {
            number: pr.number,
            kind: "pr",
            title: pr.title.clone(),
            column,
            issues,
            pending,
            failed,
            labels: pr.labels.clone(),
            assignees: pr.assignees.clone(),
            reviewers: pr.reviewers.clone(),
            ci: pr.ci.clone(),
            conflict: pr.conflict.clone(),
            state: task_state(pr, column),
            author: pr.author.clone(),
            author_trusted: pr.author_trusted,
            head: pr.head_oid.clone(),
            comments: None,
            due: None,
        });
    }
    cards.sort_by_key(|card| card.number);
    cards
}

fn task_state(pr: &PullRequest, column: &str) -> &'static str {
    if pr.is_draft {
        "todo"
    } else if pr.ci.as_deref() == Some("failure") {
        if column == "approved" {
            "action_needed"
        } else {
            "fix_waiting"
        }
    } else if column == "approved" {
        if pr.conflict.as_deref() == Some("conflict") {
            "action_needed"
        } else {
            "merge_waiting"
        }
    } else if let Some(verdict) = effective_verdict(pr) {
        if verdict == "merge_waiting" && pr.conflict.as_deref() == Some("conflict") {
            "action_needed"
        } else {
            verdict
        }
    } else if pr.review_decision.as_deref() == Some("CHANGES_REQUESTED") {
        "fix_waiting"
    } else {
        "review_waiting"
    }
}

// レビューした時点の先頭コミットが今と違えば、そのレビューは今のコードを見ていない。
fn effective_verdict(pr: &PullRequest) -> Option<&'static str> {
    if pr.review_oid.as_deref() != pr.head_oid.as_deref() {
        return None;
    }
    match pr.review_state.as_deref()? {
        "CHANGES_REQUESTED" => Some("fix_waiting"),
        "APPROVED" => Some("merge_waiting"),
        "COMMENTED" => Some(match pr.review_verdict.as_deref() {
            Some("fix_waiting") => "fix_waiting",
            Some("merge_waiting") => "merge_waiting",
            _ => "decision",
        }),
        _ => None,
    }
}

// 判定に使うレビューか。スレッドへの返信などの空の COMMENTED と、PENDING・DISMISSED は使わない。
fn review_counts(review: &GqlReview) -> bool {
    match review.state.as_deref() {
        Some("PENDING" | "DISMISSED") => false,
        Some("COMMENTED") => !review.body.trim().is_empty(),
        _ => true,
    }
}

// 本文の行にある最後の判定を読む。無ければ判断待ち。
fn verdict_from_body(body: &str) -> Option<&'static str> {
    let mut verdict = None;
    for line in body.lines() {
        verdict = match line.trim() {
            "判定: 修正待ち" | "Verdict: fixes needed" => Some("fix_waiting"),
            "判定: 判断待ち" | "Verdict: decision needed" => Some("decision"),
            "判定: マージ待ち" | "Verdict: ready to merge" => Some("merge_waiting"),
            _ => verdict,
        };
    }
    verdict
}

fn subscribe(writer: Arc<Mutex<UnixStream>>, state: &Arc<Mutex<State>>) {
    let (tx, rx) = mpsc::channel::<Arc<String>>();
    thread::spawn(move || {
        while let Ok(line) = rx.recv() {
            if send_line(&writer, &line).is_err() {
                break;
            }
        }
    });

    let mut guard = state.lock().unwrap();
    let projects: Vec<String> = guard.projects.keys().cloned().collect();
    for project in projects {
        let (repo, login, banner, cards) = cards_snapshot(&guard, &project);
        let line = cards_line(
            EVENT_HEAD,
            &project,
            repo.as_deref(),
            login.as_deref(),
            banner.as_deref(),
            cards.as_deref(),
        );
        let _ = tx.send(Arc::new(line));
    }
    guard.subscribers.push(tx);
    guard.subscribed += 1;
}

const EVENT_HEAD: &str = r#""event":"cards""#;

fn publish_project(state: &mut State, project: &str) {
    if state.subscribers.is_empty() {
        return;
    }
    let (repo, login, banner, cards) = cards_snapshot(state, project);
    let line = Arc::new(cards_line(
        EVENT_HEAD,
        project,
        repo.as_deref(),
        login.as_deref(),
        banner.as_deref(),
        cards.as_deref(),
    ));
    state
        .subscribers
        .retain(|subscriber| subscriber.send(Arc::clone(&line)).is_ok());
}

fn publish_checked(state: &mut State, project: &str) {
    if state.subscribers.is_empty() {
        return;
    }
    let project = serde_json::to_string(project).expect("string serializes");
    let line = Arc::new(format!("{{\"event\":\"checked\",\"project\":{project}}}\n"));
    state
        .subscribers
        .retain(|subscriber| subscriber.send(Arc::clone(&line)).is_ok());
}

fn publish_repo(state: &mut State, repo: &str) {
    if state.subscribers.is_empty() {
        return;
    }
    let projects: Vec<String> = state
        .projects
        .iter()
        .filter(|(_, project)| project.repo.as_deref() == Some(repo))
        .map(|(id, _)| id.clone())
        .collect();
    for project in projects {
        publish_project(state, &project);
    }
}

fn send_json<T: Serialize>(writer: &Mutex<UnixStream>, value: &T) -> io::Result<()> {
    let mut line = serde_json::to_vec(value).map_err(io::Error::other)?;
    line.push(b'\n');
    let mut stream = writer.lock().unwrap();
    stream.write_all(&line)?;
    stream.flush()
}

fn send_line(writer: &Mutex<UnixStream>, line: &str) -> io::Result<()> {
    let mut stream = writer.lock().unwrap();
    stream.write_all(line.as_bytes())?;
    stream.flush()
}

fn resolver(
    state: Arc<Mutex<State>>,
    save_tx: Sender<SaveOp>,
    check_tx: Sender<String>,
    rx: Receiver<ResolveJob>,
) {
    while let Ok(job) = rx.recv() {
        let repo = match read_remote(&job.dir) {
            Some(repo) => repo,
            None => continue,
        };
        let should_check = {
            let mut guard = state.lock().unwrap();
            let project = match guard.projects.get_mut(&job.id) {
                Some(project) if project.dir == job.dir => project,
                _ => continue,
            };
            let changed = project.repo.as_deref() != Some(repo.as_str());
            project.repo = Some(repo);
            let should_check = project.pending_sync;
            project.pending_sync = false;
            if changed {
                // 割り当てが変わったら、すでに持っているカードをすぐ知らせる。
                publish_project(&mut guard, &job.id);
                let rows = project_rows(&guard.projects);
                drop(guard);
                let _ = save_tx.send(SaveOp::Projects(rows));
            }
            should_check
        };
        if should_check {
            let _ = check_tx.send(job.id);
        }
    }
}

fn read_remote(dir: &Path) -> Option<String> {
    let output = Command::new("git")
        .args(["remote", "get-url", "origin"])
        .current_dir(dir)
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let url = String::from_utf8(output.stdout).ok()?;
    parse_remote(url.trim())
}

fn parse_remote(url: &str) -> Option<String> {
    let rest = if let Some(rest) = url.strip_prefix("git@github.com:") {
        rest
    } else if let Some(rest) = url.strip_prefix("https://github.com/") {
        rest
    } else if let Some(rest) = url.strip_prefix("http://github.com/") {
        rest
    } else if let Some(rest) = url.strip_prefix("ssh://git@github.com/") {
        rest
    } else {
        return None;
    };
    let rest = rest.trim_end_matches('/');
    let rest = rest.strip_suffix(".git").unwrap_or(rest);
    let (owner, repo) = rest.split_once('/')?;
    if owner.is_empty() || repo.is_empty() || repo.contains('/') {
        return None;
    }
    Some(format!("{owner}/{repo}"))
}

fn checker(
    state: Arc<Mutex<State>>,
    save_tx: Sender<SaveOp>,
    rx: Receiver<String>,
    api: String,
) {
    let agent = ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(5))
        .timeout_read(Duration::from_secs(10))
        .timeout_write(Duration::from_secs(10))
        .build();
    let mut tokens: BTreeMap<String, String> = BTreeMap::new();
    let mut next_periodic = Instant::now() + CHECK_INTERVAL;

    loop {
        let wait = next_periodic.saturating_duration_since(Instant::now());
        let mut pending = BTreeSet::new();
        let timed_out = match rx.recv_timeout(wait) {
            Ok(project) => {
                pending.insert(project);
                false
            }
            Err(RecvTimeoutError::Timeout) => true,
            Err(RecvTimeoutError::Disconnected) => return,
        };
        while let Ok(project) = rx.try_recv() {
            pending.insert(project);
        }
        if timed_out || Instant::now() >= next_periodic {
            let projects = {
                let guard = state.lock().unwrap();
                guard
                    .projects
                    .iter()
                    .filter(|(_, project)| project.repo.is_some())
                    .map(|(id, _)| id.clone())
                    .collect::<Vec<_>>()
            };
            pending.extend(projects);
            next_periodic = Instant::now() + CHECK_INTERVAL;
        }
        for project in pending {
            {
                let mut guard = state.lock().unwrap();
                if let Some(project) = guard.projects.get_mut(&project) {
                    project.check_pending = false;
                }
            }
            check_project(&state, &save_tx, &agent, &api, &mut tokens, &project);
            let mut guard = state.lock().unwrap();
            publish_checked(&mut guard, &project);
        }
    }
}

fn check_project(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    agent: &ureq::Agent,
    api: &str,
    tokens: &mut BTreeMap<String, String>,
    project_id: &str,
) {
    let (repo, remembered, etag, cursor, initialized) = {
        let guard = state.lock().unwrap();
        let project = match guard.projects.get(project_id) {
            Some(project) => project,
            None => return,
        };
        let repo = match project.repo.clone() {
            Some(repo) => repo,
            None => return,
        };
        let data = guard.repos.get(&repo);
        (
            repo,
            data.and_then(|data| data.account.clone()),
            data.and_then(|data| data.etag.clone()),
            data.and_then(|data| data.cursor.clone()),
            data.map(|data| data.initialized).unwrap_or(false),
        )
    };
    let since = if initialized { cursor } else { None };
    let check = Check {
        repo: &repo,
        etag: etag.as_deref(),
        since: since.as_deref(),
    };

    // 覚えているアカウントを先に試し、読めなければ gh auth status の残りを順に試す。
    let mut listed = remembered.is_none();
    let mut accounts: Vec<String> = match remembered {
        Some(login) => vec![login],
        None => gh_accounts(),
    };
    let mut index = 0;
    let mut attempted = 0;
    let mut all_unauthorized = true;
    loop {
        if index == accounts.len() {
            if listed {
                break;
            }
            listed = true;
            for login in gh_accounts() {
                if !accounts.contains(&login) {
                    accounts.push(login);
                }
            }
            continue;
        }
        let login = accounts[index].clone();
        index += 1;
        match try_account(state, save_tx, agent, api, tokens, &login, &check) {
            Attempt::Done => return,
            Attempt::NoToken => {}
            Attempt::Unauthorized => attempted += 1,
            Attempt::NotFound => {
                attempted += 1;
                all_unauthorized = false;
            }
        }
    }

    if attempted == 0 || all_unauthorized {
        set_banner(state, &repo, Some(Banner::Plain(PlainBanner::Login)));
    } else {
        set_banner(
            state,
            &repo,
            Some(Banner::Plain(PlainBanner::NoAccess(repo.clone()))),
        );
    }
}

struct Check<'a> {
    repo: &'a str,
    etag: Option<&'a str>,
    // 前回までに見た最新の更新時刻。None なら open なものを全部取る。
    since: Option<&'a str>,
}

enum Attempt {
    Done,
    NoToken,
    Unauthorized,
    NotFound,
}

fn try_account(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    agent: &ureq::Agent,
    api: &str,
    tokens: &mut BTreeMap<String, String>,
    login: &str,
    check: &Check,
) -> Attempt {
    let repo = check.repo;
    let mut token = match token_for(login, tokens) {
        Some(token) => token,
        None => return Attempt::NoToken,
    };

    let mut rest = rest_check(agent, api, repo, &token, check.etag);
    if matches!(rest, RestOutcome::Unauthorized) {
        token = match refresh_token(login, tokens) {
            Some(token) => token,
            None => return Attempt::Unauthorized,
        };
        rest = rest_check(agent, api, repo, &token, check.etag);
    }

    let new_etag = match rest {
        RestOutcome::Offline => {
            set_offline_banner(state, repo);
            return Attempt::Done;
        }
        RestOutcome::Unauthorized => return Attempt::Unauthorized,
        RestOutcome::NotFound => return Attempt::NotFound,
        RestOutcome::Failed(reason) => {
            set_failure_banner(state, repo, reason);
            return Attempt::Done;
        }
        RestOutcome::NotModified { etag } => {
            note_reachable(state, save_tx, repo, login, etag);
            return refresh_ci(state, save_tx, agent, api, tokens, login, repo, &token);
        }
        RestOutcome::Changed { etag } => etag,
    };

    let mut fetched = fetch_graphql(agent, api, repo, &token, check.since);
    if matches!(fetched, GqlOutcome::Unauthorized) {
        if let Some(token) = refresh_token(login, tokens) {
            fetched = fetch_graphql(agent, api, repo, &token, check.since);
        }
    }
    match fetched {
        GqlOutcome::Ok(items) => apply_graphql_update(state, save_tx, repo, login, new_etag, items),
        GqlOutcome::Offline => {
            set_offline_banner(state, repo);
            return Attempt::Done;
        }
        GqlOutcome::Failed(reason) => set_failure_banner(state, repo, reason),
        GqlOutcome::Unauthorized => return Attempt::Unauthorized,
    }
    refresh_ci(state, save_tx, agent, api, tokens, login, repo, &token)
}

// CI が終わっても PR の updatedAt と ETag は変わらないので、毎回まとめて取り直す。
fn refresh_ci(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    agent: &ureq::Agent,
    api: &str,
    tokens: &mut BTreeMap<String, String>,
    login: &str,
    repo: &str,
    token: &str,
) -> Attempt {
    let has_open_prs = {
        let guard = state.lock().unwrap();
        guard
            .repos
            .get(repo)
            .map(|data| !data.prs.is_empty())
            .unwrap_or(false)
    };
    if !has_open_prs {
        return Attempt::Done;
    }

    let mut fetched = fetch_ci(agent, api, repo, token);
    if matches!(fetched, CiOutcome::Unauthorized) {
        if let Some(new_token) = refresh_token(login, tokens) {
            fetched = fetch_ci(agent, api, repo, &new_token);
        }
    }
    match fetched {
        CiOutcome::Ok(prs) => apply_ci_update(state, save_tx, repo, prs),
        CiOutcome::Offline => set_offline_banner(state, repo),
        CiOutcome::Failed(reason) => set_failure_banner(state, repo, reason),
        CiOutcome::Unauthorized => return Attempt::Unauthorized,
    }
    Attempt::Done
}

enum RestOutcome {
    NotModified { etag: Option<String> },
    Changed { etag: Option<String> },
    Unauthorized,
    NotFound,
    Offline,
    Failed(FailureReason),
}

fn rest_check(
    agent: &ureq::Agent,
    api: &str,
    repo: &str,
    token: &str,
    etag: Option<&str>,
) -> RestOutcome {
    let url = format!(
        "{}/repos/{repo}/issues?state=all&sort=updated&per_page=1",
        api.trim_end_matches('/')
    );
    let mut request = agent
        .get(&url)
        .set("Accept", "application/vnd.github+json")
        .set("Authorization", &format!("Bearer {token}"))
        .set("User-Agent", "amux-github/0.1");
    if let Some(etag) = etag {
        request = request.set("If-None-Match", etag);
    }

    match request.call() {
        Ok(response) => {
            let etag = response.header("ETag").map(str::to_string);
            if response.status() == 304 {
                RestOutcome::NotModified { etag }
            } else {
                let _ = response.into_string();
                RestOutcome::Changed { etag }
            }
        }
        Err(ureq::Error::Status(304, response)) => RestOutcome::NotModified {
            etag: response.header("ETag").map(str::to_string),
        },
        Err(ureq::Error::Status(401, _)) => RestOutcome::Unauthorized,
        Err(ureq::Error::Status(404, _)) => RestOutcome::NotFound,
        Err(ureq::Error::Status(code, _)) => {
            RestOutcome::Failed(FailureReason::Http(code))
        }
        Err(ureq::Error::Transport(_)) => RestOutcome::Offline,
    }
}

// 1回に Issue と PR を100件ずつ取る。続きがある側だけ @include で次のページを取る。
const GRAPHQL_QUERY: &str = r#"
query($owner: String!, $name: String!, $since: DateTime, $issueStates: [IssueState!], $prStates: [PullRequestState!],
      $withIssues: Boolean!, $issuesAfter: String, $withPrs: Boolean!, $prsAfter: String) {
  repository(owner: $owner, name: $name) {
    issues(first: 100, after: $issuesAfter, filterBy: {since: $since, states: $issueStates}) @include(if: $withIssues) {
      pageInfo { hasNextPage endCursor }
      nodes {
        id number title state updatedAt body
        author { login }
        authorAssociation
        labels(first: 20) { nodes { name } }
        assignees(first: 10) { nodes { login } }
        comments { totalCount }
      }
    }
    pullRequests(first: 100, after: $prsAfter, orderBy: {field: UPDATED_AT, direction: DESC}, states: $prStates) @include(if: $withPrs) {
      pageInfo { hasNextPage endCursor }
      nodes {
        id number title state updatedAt isDraft reviewDecision body
        author { login }
        authorAssociation
        labels(first: 20) { nodes { name } }
        assignees(first: 10) { nodes { login } }
        reviewRequests(first: 10) { nodes { requestedReviewer { ... on User { login } } } }
        latestReviews(first: 10) { nodes { author { login } } }
        reviews(last: 10) { nodes { state body commit { oid } } }
        headRefOid
        closingIssuesReferences(first: 50) { nodes { number repository { nameWithOwner } } }
      }
    }
  }
}
"#;

#[derive(Deserialize)]
struct GqlResponse {
    data: Option<GqlData>,
    #[serde(default)]
    errors: Vec<Value>,
}

#[derive(Deserialize)]
struct GqlData {
    repository: Option<GqlRepo>,
}

#[derive(Deserialize)]
struct GqlRepo {
    #[serde(default)]
    issues: Option<GqlPage<GqlIssue>>,
    #[serde(default, rename = "pullRequests")]
    pull_requests: Option<GqlPage<GqlPullRequest>>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlPage<T> {
    nodes: Vec<T>,
    page_info: GqlPageInfo,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlPageInfo {
    has_next_page: bool,
    end_cursor: Option<String>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlIssue {
    #[serde(default)]
    id: String,
    number: u64,
    title: String,
    state: String,
    updated_at: String,
    #[serde(default)]
    author: Option<GqlUser>,
    #[serde(default)]
    author_association: Option<String>,
    #[serde(default)]
    labels: GqlNodes<GqlLabel>,
    #[serde(default)]
    assignees: GqlNodes<GqlUser>,
    #[serde(default)]
    comments: GqlComments,
    #[serde(default)]
    body: String,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlComments {
    #[serde(default)]
    total_count: u64,
}

impl Default for GqlComments {
    fn default() -> Self {
        GqlComments { total_count: 0 }
    }
}

#[derive(Deserialize)]
struct GqlLabel {
    name: String,
}

#[derive(Deserialize)]
struct GqlUser {
    login: Option<String>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlPullRequest {
    #[serde(default)]
    id: String,
    number: u64,
    title: String,
    state: String,
    updated_at: String,
    is_draft: bool,
    review_decision: Option<String>,
    #[serde(default)]
    body: String,
    #[serde(default)]
    author: Option<GqlUser>,
    #[serde(default)]
    author_association: Option<String>,
    closing_issues_references: GqlNodes<GqlLinkedIssue>,
    #[serde(default)]
    labels: GqlNodes<GqlLabel>,
    #[serde(default)]
    assignees: GqlNodes<GqlUser>,
    #[serde(default)]
    review_requests: GqlNodes<GqlReviewRequest>,
    #[serde(default)]
    latest_reviews: GqlNodes<GqlReview>,
    #[serde(default)]
    reviews: GqlNodes<GqlReview>,
    #[serde(default)]
    head_ref_oid: Option<String>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlReviewRequest {
    requested_reviewer: Option<GqlUser>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlReview {
    #[serde(default)]
    author: Option<GqlUser>,
    #[serde(default)]
    state: Option<String>,
    #[serde(default)]
    body: String,
    #[serde(default)]
    commit: Option<GqlReviewCommit>,
}

#[derive(Deserialize)]
struct GqlReviewCommit {
    #[serde(default)]
    oid: Option<String>,
}

#[derive(Deserialize)]
struct GqlNodes<T> {
    nodes: Vec<T>,
}

impl<T> Default for GqlNodes<T> {
    fn default() -> Self {
        GqlNodes { nodes: Vec::new() }
    }
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlLinkedIssue {
    number: u64,
    repository: GqlRepoName,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct GqlRepoName {
    name_with_owner: String,
}

#[derive(Default)]
struct Fetched {
    issues: Vec<GqlIssue>,
    prs: Vec<GqlPullRequest>,
}

enum GqlOutcome {
    Ok(Fetched),
    Unauthorized,
    Offline,
    Failed(FailureReason),
}

// 変わった分を全ページ取る。1ページでも失敗したら何も返さない。
fn fetch_graphql(
    agent: &ureq::Agent,
    api: &str,
    repo: &str,
    token: &str,
    since: Option<&str>,
) -> GqlOutcome {
    let mut fetched = Fetched::default();
    let mut issues_after: Option<String> = None;
    let mut prs_after: Option<String> = None;
    let mut with_issues = true;
    let mut with_prs = true;
    while with_issues || with_prs {
        let page = match fetch_page(
            agent,
            api,
            repo,
            token,
            since,
            with_issues.then_some(issues_after.as_deref()),
            with_prs.then_some(prs_after.as_deref()),
        ) {
            Ok(page) => page,
            Err(outcome) => return outcome,
        };
        if with_issues {
            let Some(issues) = page.issues else {
                return GqlOutcome::Failed(FailureReason::NoIssue);
            };
            fetched.issues.extend(issues.nodes);
            with_issues = issues.page_info.has_next_page && issues.page_info.end_cursor.is_some();
            issues_after = issues.page_info.end_cursor;
        }
        if with_prs {
            let Some(prs) = page.pull_requests else {
                return GqlOutcome::Failed(FailureReason::NoPr);
            };
            // PR は更新の新しい順なので、前回より古いものまで来たら先は読まない。
            let reached_old = match (since, prs.nodes.last()) {
                (Some(since), Some(last)) => last.updated_at.as_str() < since,
                _ => false,
            };
            fetched.prs.extend(prs.nodes);
            with_prs = !reached_old && prs.page_info.has_next_page && prs.page_info.end_cursor.is_some();
            prs_after = prs.page_info.end_cursor;
        }
    }
    GqlOutcome::Ok(fetched)
}

// issues_after・prs_after が None の側は取らない（Some(None) は1ページ目）。
fn fetch_page(
    agent: &ureq::Agent,
    api: &str,
    repo: &str,
    token: &str,
    since: Option<&str>,
    issues_after: Option<Option<&str>>,
    prs_after: Option<Option<&str>>,
) -> Result<GqlRepo, GqlOutcome> {
    let (owner, name) = repo
        .split_once('/')
        .ok_or_else(|| GqlOutcome::Failed(FailureReason::BadRepo(repo.to_string())))?;
    let states = if since.is_none() {
        json!(["OPEN"])
    } else {
        Value::Null
    };
    let payload = json!({
        "query": GRAPHQL_QUERY,
        "variables": {
            "owner": owner,
            "name": name,
            "since": since,
            "issueStates": states,
            "prStates": states,
            "withIssues": issues_after.is_some(),
            "issuesAfter": issues_after.flatten(),
            "withPrs": prs_after.is_some(),
            "prsAfter": prs_after.flatten(),
        },
    });
    let body = serde_json::to_string(&payload).expect("graphql request serializes");
    let url = format!("{}/graphql", api.trim_end_matches('/'));

    let response = match agent
        .post(&url)
        .set("Accept", "application/vnd.github+json")
        .set("Authorization", &format!("Bearer {token}"))
        .set("Content-Type", "application/json")
        .set("User-Agent", "amux-github/0.1")
        .send_string(&body)
    {
        Ok(response) => response,
        Err(ureq::Error::Status(401, _)) => return Err(GqlOutcome::Unauthorized),
        Err(ureq::Error::Status(code, _)) => {
            return Err(GqlOutcome::Failed(FailureReason::Http(code)))
        }
        Err(ureq::Error::Transport(_)) => return Err(GqlOutcome::Offline),
    };
    let text = response
        .into_string()
        .map_err(|_| GqlOutcome::Failed(FailureReason::Unreadable))?;
    let response = serde_json::from_str::<GqlResponse>(&text)
        .map_err(|_| GqlOutcome::Failed(FailureReason::BadResponse))?;
    // 一部のフィールドだけ失敗した応答（null と errors）は、取れたことにしない。
    if !response.errors.is_empty() {
        return Err(GqlOutcome::Failed(FailureReason::GraphQl));
    }
    response
        .data
        .and_then(|data| data.repository)
        .ok_or_else(|| GqlOutcome::Failed(FailureReason::NoRepo))
}

const CI_QUERY: &str = r#"
query($owner: String!, $name: String!, $after: String) {
  repository(owner: $owner, name: $name) {
    pullRequests(states: OPEN, first: 100, after: $after) {
      pageInfo { hasNextPage endCursor }
      nodes {
        number
        mergeable
        commits(last: 1) { nodes { commit { statusCheckRollup { state } } } }
      }
    }
  }
}
"#;

#[derive(Deserialize)]
struct CiResponse {
    data: Option<CiData>,
    #[serde(default)]
    errors: Vec<Value>,
}

#[derive(Deserialize)]
struct CiData {
    repository: Option<CiRepo>,
}

#[derive(Deserialize)]
struct CiRepo {
    #[serde(default, rename = "pullRequests")]
    pull_requests: Option<GqlPage<CiPullRequest>>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct CiPullRequest {
    number: u64,
    mergeable: Option<String>,
    #[serde(default)]
    commits: Option<CiCommits>,
}

#[derive(Deserialize)]
struct CiCommits {
    #[serde(default)]
    nodes: Vec<CiCommitNode>,
}

#[derive(Deserialize)]
struct CiCommitNode {
    #[serde(default)]
    commit: Option<CiCommit>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct CiCommit {
    #[serde(default)]
    status_check_rollup: Option<CiRollup>,
}

#[derive(Deserialize)]
struct CiRollup {
    state: Option<String>,
}

enum CiOutcome {
    Ok(Vec<CiPullRequest>),
    Unauthorized,
    Offline,
    Failed(FailureReason),
}

fn fetch_ci(agent: &ureq::Agent, api: &str, repo: &str, token: &str) -> CiOutcome {
    let (owner, name) = match repo.split_once('/') {
        Some(parts) => parts,
        None => return CiOutcome::Failed(FailureReason::BadRepo(repo.to_string())),
    };
    let url = format!("{}/graphql", api.trim_end_matches('/'));
    let mut after: Option<String> = None;
    let mut prs = Vec::new();
    loop {
        let payload = json!({
            "query": CI_QUERY,
            "variables": {"owner": owner, "name": name, "after": after},
        });
        let body = serde_json::to_string(&payload).expect("ci request serializes");
        let response = match agent
            .post(&url)
            .set("Accept", "application/vnd.github+json")
            .set("Authorization", &format!("Bearer {token}"))
            .set("Content-Type", "application/json")
            .set("User-Agent", "amux-github/0.1")
            .send_string(&body)
        {
            Ok(response) => response,
            Err(ureq::Error::Status(401, _)) => return CiOutcome::Unauthorized,
            Err(ureq::Error::Status(code, _)) => {
                return CiOutcome::Failed(FailureReason::Http(code))
            }
            Err(ureq::Error::Transport(_)) => return CiOutcome::Offline,
        };
        let text = match response.into_string() {
            Ok(text) => text,
            Err(_) => return CiOutcome::Failed(FailureReason::Unreadable),
        };
        let response = match serde_json::from_str::<CiResponse>(&text) {
            Ok(response) => response,
            Err(_) => return CiOutcome::Failed(FailureReason::BadResponse),
        };
        if !response.errors.is_empty() {
            return CiOutcome::Failed(FailureReason::GraphQl);
        }
        let page = match response
            .data
            .and_then(|data| data.repository)
            .and_then(|repo| repo.pull_requests)
        {
            Some(page) => page,
            None => return CiOutcome::Failed(FailureReason::NoPr),
        };
        prs.extend(page.nodes);
        if !page.page_info.has_next_page {
            break;
        }
        match page.page_info.end_cursor {
            Some(cursor) => after = Some(cursor),
            None => break,
        }
    }
    CiOutcome::Ok(prs)
}

fn apply_ci_update(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    repo: &str,
    fetched: Vec<CiPullRequest>,
) {
    let changed = {
        let guard = state.lock().unwrap();
        let data = match guard.repos.get(repo) {
            Some(data) => data,
            None => return,
        };
        fetched.iter().any(|pr| {
            let ci = ci_state(pr.commits.as_ref());
            let conflict = conflict_state(pr.mergeable.as_deref());
            data.prs
                .get(&pr.number)
                .map_or(false, |current| current.ci != ci || current.conflict != conflict)
        })
    };
    if !changed {
        return;
    }

    let mut data = {
        let guard = state.lock().unwrap();
        match guard.repos.get(repo) {
            Some(data) => data.clone(),
            None => return,
        }
    };
    for pr in fetched {
        let ci = ci_state(pr.commits.as_ref());
        let conflict = conflict_state(pr.mergeable.as_deref());
        if let Some(current) = data.prs.get_mut(&pr.number) {
            current.ci = ci;
            current.conflict = conflict;
        }
    }
    let actions = {
        let guard = state.lock().unwrap();
        guard.actions.get(repo).cloned().unwrap_or_default()
    };
    data.refresh_cards(&actions);

    let snapshot = data.clone();
    let _ = save_tx.send(SaveOp::Repo(repo.to_string(), snapshot));
    let mut guard = state.lock().unwrap();
    let current = guard.actions.get(repo).cloned().unwrap_or_default();
    if current != actions {
        data.refresh_cards(&current);
    }
    guard.repos.insert(repo.to_string(), data);
    publish_repo(&mut guard, repo);
}

fn ci_state(commits: Option<&CiCommits>) -> Option<String> {
    let state = commits?
        .nodes
        .first()?
        .commit
        .as_ref()?
        .status_check_rollup
        .as_ref()?
        .state
        .as_deref()?;
    match state {
        "SUCCESS" => Some("success".to_string()),
        "FAILURE" | "ERROR" => Some("failure".to_string()),
        "PENDING" | "EXPECTED" => Some("pending".to_string()),
        _ => None,
    }
}

fn conflict_state(mergeable: Option<&str>) -> Option<String> {
    match mergeable {
        Some("MERGEABLE") => Some("none".to_string()),
        Some("CONFLICTING") => Some("conflict".to_string()),
        Some("UNKNOWN") => Some("unknown".to_string()),
        _ => None,
    }
}

fn apply_graphql_update(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    repo: &str,
    login: &str,
    etag: Option<String>,
    fetched: Fetched,
) {
    let mut data = {
        let guard = state.lock().unwrap();
        guard.repos.get(repo).cloned().unwrap_or_default()
    };
    let initial = !data.initialized || data.cursor.is_none();
    let previous_cursor = data.cursor.clone();
    let mut max_updated = previous_cursor.clone();

    if initial {
        data.issues.clear();
        data.prs.clear();
    }

    for issue in fetched.issues {
        advance_cursor(&mut max_updated, &issue.updated_at);
        if issue.state == "OPEN" {
            data.issues.insert(
                issue.number,
                Issue {
                    number: issue.number,
                    title: issue.title,
                    state: issue.state,
                    updated_at: issue.updated_at,
                    node_id: issue.id,
                    labels: label_names(&issue.labels),
                    assignees: user_logins(&issue.assignees),
                    author: author_login(issue.author.as_ref()),
                    author_trusted: author_trusted(issue.author_association.as_deref()),
                    comments: issue.comments.total_count,
                    due: due_from_body(&issue.body),
                },
            );
        } else {
            data.issues.remove(&issue.number);
        }
    }

    for pr in fetched.prs {
        if !initial {
            if let Some(previous) = previous_cursor.as_deref() {
                if pr.updated_at.as_str() < previous {
                    break;
                }
            }
        }
        advance_cursor(&mut max_updated, &pr.updated_at);
        if pr.state == "OPEN" {
            // 本文は紐づけを読むためだけに使い、持たない。
            let issues = linked_issues(repo, &pr.body, &pr.closing_issues_references.nodes);
            // CI と競合は別の問い合わせで取るので、PR が更新されても前の値を残す。
            let (ci, conflict) = data
                .prs
                .get(&pr.number)
                .map(|previous| (previous.ci.clone(), previous.conflict.clone()))
                .unwrap_or((None, None));
            let labels = label_names(&pr.labels);
            let assignees = user_logins(&pr.assignees);
            let reviewers = reviewers(&pr);
            let author = author_login(pr.author.as_ref());
            let author_trusted = author_trusted(pr.author_association.as_deref());
            let latest_review = pr.reviews.nodes.iter().rev().find(|review| review_counts(review));
            let review_state = latest_review.and_then(|review| review.state.clone());
            let review_verdict = latest_review
                .and_then(|review| verdict_from_body(&review.body))
                .map(str::to_string);
            let review_oid = latest_review
                .and_then(|review| review.commit.as_ref())
                .and_then(|commit| commit.oid.clone());
            let head_oid = pr.head_ref_oid.clone();
            data.prs.insert(
                pr.number,
                PullRequest {
                    number: pr.number,
                    title: pr.title,
                    state: pr.state,
                    updated_at: pr.updated_at,
                    is_draft: pr.is_draft,
                    review_decision: pr.review_decision,
                    issues,
                    node_id: pr.id,
                    labels,
                    assignees,
                    reviewers,
                    ci,
                    conflict,
                    author,
                    author_trusted,
                    review_state,
                    review_verdict,
                    review_oid,
                    head_oid,
                },
            );
        } else {
            data.prs.remove(&pr.number);
        }
    }

    data.etag = etag;
    data.cursor = max_updated;
    data.initialized = true;
    data.version = REPO_DATA_VERSION;
    data.account = Some(login.to_string());
    data.last_fetched = Some(now_epoch());
    data.banner = None;
    let actions = {
        let guard = state.lock().unwrap();
        guard.actions.get(repo).cloned().unwrap_or_default()
    };
    data.refresh_cards(&actions);

    let snapshot = data.clone();
    let _ = save_tx.send(SaveOp::Repo(repo.to_string(), snapshot));
    let mut guard = state.lock().unwrap();
    // カードを作り直している間に操作が始まっていたら、その印も入れる。
    let current = guard.actions.get(repo).cloned().unwrap_or_default();
    if current != actions {
        data.refresh_cards(&current);
    }
    guard.repos.insert(repo.to_string(), data);
    publish_repo(&mut guard, repo);
}

// An Issue's due date comes from a "期日: YYYY-MM-DD" or "Due: YYYY-MM-DD"
// line of its body, which is read here and not kept.
fn due_from_body(body: &str) -> Option<String> {
    for line in body.lines() {
        let line = line.trim();
        let rest = if let Some(rest) = line.strip_prefix("期日") {
            rest
        } else if line.is_char_boundary(3)
            && line.as_bytes()[..3].eq_ignore_ascii_case(b"due")
        {
            &line[3..]
        } else {
            continue;
        };
        let rest = match rest.strip_prefix(':').or_else(|| rest.strip_prefix('：')) {
            Some(rest) => rest.trim_start(),
            None => continue,
        };
        if valid_date(rest) {
            return Some(rest.to_string());
        }
    }
    None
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

fn label_names(labels: &GqlNodes<GqlLabel>) -> Vec<String> {
    labels.nodes.iter().map(|label| label.name.clone()).collect()
}

fn user_logins(users: &GqlNodes<GqlUser>) -> Vec<String> {
    users
        .nodes
        .iter()
        .filter_map(|user| user.login.clone())
        .collect()
}

fn author_login(author: Option<&GqlUser>) -> Option<String> {
    author.and_then(|author| author.login.clone())
}

fn author_trusted(association: Option<&str>) -> bool {
    matches!(association, Some("OWNER" | "MEMBER" | "COLLABORATOR"))
}

// レビュー依頼の人を先に、次にレビューした人を、同じ人は1回だけ並べる。
fn reviewers(pr: &GqlPullRequest) -> Vec<String> {
    let requested = pr
        .review_requests
        .nodes
        .iter()
        .filter_map(|request| request.requested_reviewer.as_ref())
        .filter_map(|user| user.login.as_ref());
    let reviewed = pr
        .latest_reviews
        .nodes
        .iter()
        .filter_map(|review| review.author.as_ref())
        .filter_map(|user| user.login.as_ref());
    let mut seen = BTreeSet::new();
    let mut logins = Vec::new();
    for login in requested.chain(reviewed) {
        if seen.insert(login.clone()) {
            logins.push(login.clone());
        }
    }
    logins
}

fn advance_cursor(current: &mut Option<String>, updated_at: &str) {
    let replace = match current.as_deref() {
        Some(value) => updated_at > value,
        None => true,
    };
    if replace {
        *current = Some(updated_at.to_string());
    }
}

fn linked_issues(repo: &str, body: &str, closing: &[GqlLinkedIssue]) -> Vec<u64> {
    // 別の repo の Issue を閉じる PR は、この repo の同じ番号の Issue と関係がない。
    let mut numbers: BTreeSet<u64> = closing
        .iter()
        .filter(|issue| issue.repository.name_with_owner.eq_ignore_ascii_case(repo))
        .map(|issue| issue.number)
        .collect();
    let mut rest = body;
    while let Some(position) = rest.find("Refs #") {
        let after = &rest[position + "Refs #".len()..];
        let digits: String = after.chars().take_while(|c| c.is_ascii_digit()).collect();
        if let Ok(number) = digits.parse::<u64>() {
            numbers.insert(number);
        }
        rest = &after[digits.len()..];
    }
    numbers.into_iter().collect()
}

fn note_reachable(
    state: &Arc<Mutex<State>>,
    save_tx: &Sender<SaveOp>,
    repo: &str,
    login: &str,
    new_etag: Option<String>,
) {
    let mut save = None;
    {
        let mut guard = state.lock().unwrap();
        let data = guard.repos.entry(repo.to_string()).or_default();
        let banner_cleared = data.banner.take().is_some();
        let account_changed = data.account.as_deref() != Some(login);
        if account_changed {
            data.account = Some(login.to_string());
        }
        let etag_changed = match new_etag {
            Some(etag) => {
                let changed = data.etag.as_deref() != Some(etag.as_str());
                if changed {
                    data.etag = Some(etag);
                }
                changed
            }
            None => false,
        };
        data.last_fetched = Some(now_epoch());
        if banner_cleared || account_changed || etag_changed {
            save = Some(data.clone());
        }
        if banner_cleared {
            publish_repo(&mut guard, repo);
        }
    }
    if let Some(data) = save {
        let _ = save_tx.send(SaveOp::Repo(repo.to_string(), data));
    }
}

fn set_banner(state: &Arc<Mutex<State>>, repo: &str, banner: Option<Banner>) {
    let mut guard = state.lock().unwrap();
    let data = guard.repos.entry(repo.to_string()).or_default();
    if data.banner == banner {
        return;
    }
    data.banner = banner;
    publish_repo(&mut guard, repo);
}

fn set_offline_banner(state: &Arc<Mutex<State>>, repo: &str) {
    set_stale_banner(state, repo, StaleBanner::Offline);
}

// 取れなかったときは前回のカード・ETag・カーソルをそのまま残し、理由を出す。
fn set_failure_banner(state: &Arc<Mutex<State>>, repo: &str, reason: FailureReason) {
    set_stale_banner(state, repo, StaleBanner::Failed(reason));
}

fn set_stale_banner(state: &Arc<Mutex<State>>, repo: &str, stale: StaleBanner) {
    set_banner(state, repo, Some(Banner::Stale(stale)));
}

fn login_banner() -> String {
    "`gh auth login` が必要です".to_string()
}

fn now_epoch() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_secs() as i64)
        .unwrap_or(0)
}

fn format_local_time(epoch: Option<i64>) -> String {
    let epoch = match epoch {
        Some(epoch) => epoch,
        None => return "--:--".to_string(),
    };
    let time = epoch as libc::time_t;
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    let result = unsafe { libc::localtime_r(&time, &mut tm) };
    if result.is_null() {
        "--:--".to_string()
    } else {
        format!("{:02}:{:02}", tm.tm_hour, tm.tm_min)
    }
}

#[derive(Deserialize)]
struct AuthStatus {
    hosts: BTreeMap<String, Vec<AuthAccount>>,
}

#[derive(Deserialize)]
struct AuthAccount {
    login: String,
}

fn gh_accounts() -> Vec<String> {
    let output = match Command::new("gh")
        .args(["auth", "status", "--json", "hosts"])
        .output()
    {
        Ok(output) => output,
        Err(_) => return Vec::new(),
    };
    let status: AuthStatus = match serde_json::from_slice(&output.stdout) {
        Ok(status) => status,
        Err(_) => return Vec::new(),
    };
    status
        .hosts
        .get("github.com")
        .map(|accounts| accounts.iter().map(|account| account.login.clone()).collect())
        .unwrap_or_default()
}

fn token_for(login: &str, tokens: &mut BTreeMap<String, String>) -> Option<String> {
    if let Some(token) = tokens.get(login) {
        return Some(token.clone());
    }
    let output = Command::new("gh")
        .args(["auth", "token", "--user", login])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let token = String::from_utf8(output.stdout).ok()?.trim().to_string();
    if token.is_empty() {
        return None;
    }
    tokens.insert(login.to_string(), token.clone());
    Some(token)
}

fn refresh_token(login: &str, tokens: &mut BTreeMap<String, String>) -> Option<String> {
    tokens.remove(login);
    token_for(login, tokens)
}
