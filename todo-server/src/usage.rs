// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use rusqlite::{Connection, OpenFlags};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::env;
use std::fs;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::PathBuf;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Service {
    pub name: &'static str,
    pub failed: bool,
    pub windows: Vec<Window>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Window {
    pub minutes: i64,
    pub used: i64,
    pub resets_at: i64,
}

#[derive(Serialize, Deserialize)]
struct SavedUsage {
    windows: Vec<Window>,
}

enum Reading {
    Absent,
    Failed,
    Windows(Vec<Window>),
}

pub fn statusline() -> i32 {
    let mut raw = Vec::new();
    let _ = io::stdin().read_to_end(&mut raw);
    let Ok(input) = serde_json::from_slice::<Value>(&raw) else {
        return 0;
    };
    let status = match user_statusline(&input) {
        Some(command) => run_statusline(&command, &raw),
        None => 0,
    };
    save_claude_usage(&input);
    status
}

fn run_statusline(command: &str, input: &[u8]) -> i32 {
    let Ok(mut child) = Command::new("/bin/sh")
        .arg("-c")
        .arg(command)
        .stdin(Stdio::piped())
        .stdout(Stdio::inherit())
        .stderr(Stdio::inherit())
        .spawn()
    else {
        return 1;
    };
    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(input);
    }
    match child.wait() {
        Ok(status) => status.code().unwrap_or(1),
        Err(_) => 1,
    }
}

fn user_statusline(input: &Value) -> Option<String> {
    let dir = project_dir(input);
    let mut files = vec![
        dir.join(".claude/settings.local.json"),
        dir.join(".claude/settings.json"),
    ];
    if let Some(path) = user_settings() {
        files.push(path);
    }
    for path in files {
        let Ok(bytes) = fs::read(&path) else { continue };
        let Ok(settings) = serde_json::from_slice::<Value>(&bytes) else {
            continue;
        };
        let Some(line) = settings.get("statusLine") else {
            continue;
        };
        if line.get("type").and_then(Value::as_str) != Some("command") {
            return None;
        }
        let command = line.get("command").and_then(Value::as_str)?;
        return (!command.is_empty()).then(|| command.to_string());
    }
    None
}

fn project_dir(input: &Value) -> PathBuf {
    input
        .pointer("/workspace/project_dir")
        .and_then(Value::as_str)
        .or_else(|| {
            input
                .pointer("/workspace/current_dir")
                .and_then(Value::as_str)
        })
        .or_else(|| input.get("cwd").and_then(Value::as_str))
        .map(PathBuf::from)
        .unwrap_or_else(|| env::current_dir().unwrap_or_default())
}

fn home() -> Option<PathBuf> {
    env::var_os("HOME").map(PathBuf::from)
}

fn user_settings() -> Option<PathBuf> {
    if let Some(dir) = env::var_os("CLAUDE_CONFIG_DIR") {
        return Some(PathBuf::from(dir).join("settings.json"));
    }
    home().map(|home| home.join(".claude/settings.json"))
}

fn claude_usage_path() -> Option<PathBuf> {
    home().map(|home| home.join(".local/state/amux/claude-usage.json"))
}

fn save_claude_usage(input: &Value) {
    let Some(limits) = input.get("rate_limits") else {
        return;
    };
    let mut windows = Vec::new();
    if let Some(window) = claude_window(limits, "five_hour", 300) {
        windows.push(window);
    }
    if let Some(window) = claude_window(limits, "seven_day", 10080) {
        windows.push(window);
    }
    if windows.is_empty() {
        return;
    }
    let Ok(body) = serde_json::to_vec(&SavedUsage { windows }) else {
        return;
    };
    let Some(path) = claude_usage_path() else {
        return;
    };
    if fs::read(&path).ok().as_deref() == Some(body.as_slice()) {
        return;
    }
    let Some(dir) = path.parent() else { return };
    if fs::create_dir_all(dir).is_err() {
        return;
    }
    let tmp = dir.join(format!(".claude-usage-{}.tmp", std::process::id()));
    if fs::write(&tmp, &body).is_err() {
        let _ = fs::remove_file(&tmp);
        return;
    }
    if fs::rename(&tmp, &path).is_err() {
        let _ = fs::remove_file(&tmp);
    }
}

fn claude_window(limits: &Value, key: &str, minutes: i64) -> Option<Window> {
    let window = limits.get(key)?;
    let used = window
        .get("used_percentage")?
        .as_f64()
        .filter(|used| used.is_finite() && *used >= 0.0)?;
    let resets_at = window
        .get("resets_at")
        .and_then(Value::as_f64)
        .filter(|at| at.is_finite() && *at > 0.0)
        .map(|at| at as i64)
        .unwrap_or(0);
    Some(Window {
        minutes,
        used: used.min(100.0).round() as i64,
        resets_at,
    })
}

pub fn read(previous: &[Service]) -> Vec<Service> {
    let mut services = Vec::new();
    for (name, reading) in [
        ("codex", read_codex()),
        ("claude", read_claude()),
        ("agy", read_agy()),
        ("opencode", read_opencode_go()),
    ] {
        let service = match reading {
            Reading::Absent => continue,
            Reading::Windows(windows) => Service {
                name,
                failed: false,
                windows,
            },
            Reading::Failed => Service {
                name,
                failed: true,
                windows: previous
                    .iter()
                    .find(|service| service.name == name)
                    .map(|service| service.windows.clone())
                    .unwrap_or_default(),
            },
        };
        services.push(service);
    }
    services
}

fn read_codex() -> Reading {
    let mut child = match Command::new("codex")
        .args([
            "app-server",
            "-c",
            "features.hooks=false",
            "-c",
            "features.plugins=false",
            "--listen",
            "stdio://",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
    {
        Ok(child) => child,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Reading::Absent,
        Err(_) => return Reading::Failed,
    };
    let reading = codex_reading(&mut child).unwrap_or(Reading::Failed);
    let _ = child.kill();
    let _ = child.wait();
    reading
}

// A codex app-server that stops answering must not hold up the five-minute
// reads, so all replies share one deadline and the child is killed after it.
fn codex_reading(child: &mut Child) -> Result<Reading, ()> {
    let mut input = child.stdin.take().ok_or(())?;
    let output = child.stdout.take().ok_or(())?;
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        for line in BufReader::new(output).lines() {
            let Ok(line) = line else { break };
            if tx.send(line).is_err() {
                break;
            }
        }
    });
    let deadline = Instant::now() + Duration::from_secs(10);

    send_request(
        &mut input,
        1,
        "initialize",
        Some(json!({"clientInfo": {"name": "amux", "version": env!("CARGO_PKG_VERSION")}})),
    )?;
    wait_result(&rx, deadline, 1)?;
    send_notification(&mut input, "initialized")?;
    send_request(
        &mut input,
        2,
        "account/read",
        Some(json!({"refreshToken": false})),
    )?;
    if !signed_in(&wait_result(&rx, deadline, 2)?)? {
        return Ok(Reading::Absent);
    }
    // Codex 0.150.0 takes no params for this request.
    send_request(&mut input, 3, "account/rateLimits/read", None)?;
    let windows = codex_windows(&wait_result(&rx, deadline, 3)?).ok_or(())?;
    Ok(Reading::Windows(windows))
}

fn send_request(
    stdin: &mut ChildStdin,
    id: i64,
    method: &str,
    params: Option<Value>,
) -> Result<(), ()> {
    let mut message = json!({"jsonrpc": "2.0", "id": id, "method": method});
    if let Some(params) = params {
        message["params"] = params;
    }
    send_message(stdin, &message)
}

fn send_notification(stdin: &mut ChildStdin, method: &str) -> Result<(), ()> {
    send_message(stdin, &json!({"jsonrpc": "2.0", "method": method}))
}

fn send_message(stdin: &mut ChildStdin, message: &Value) -> Result<(), ()> {
    writeln!(stdin, "{message}").map_err(|_| ())?;
    stdin.flush().map_err(|_| ())
}

fn wait_result(rx: &Receiver<String>, deadline: Instant, id: i64) -> Result<Value, ()> {
    loop {
        let remaining = deadline.checked_duration_since(Instant::now()).ok_or(())?;
        let line = rx.recv_timeout(remaining).map_err(|_| ())?;
        let message: Value = serde_json::from_str(&line).map_err(|_| ())?;
        let Some(response_id) = message.get("id") else {
            continue;
        };
        if response_id.as_i64() != Some(id) {
            continue;
        }
        if message.get("error").is_some_and(|error| !error.is_null()) {
            return Err(());
        }
        return message.get("result").cloned().ok_or(());
    }
}

fn signed_in(result: &Value) -> Result<bool, ()> {
    let account = result.get("account").ok_or(())?;
    if account.is_null() {
        return Ok(false);
    }
    let kind = account.get("type").and_then(Value::as_str).ok_or(())?;
    let kind: String = kind
        .to_ascii_lowercase()
        .chars()
        .filter(|kind| *kind != '_' && *kind != '-')
        .collect();
    Ok(kind == "chatgpt")
}

fn codex_windows(result: &Value) -> Option<Vec<Window>> {
    let limits = match result.get("rateLimitsByLimitId") {
        Some(by_id) => {
            let by_id = by_id.as_object()?;
            by_id
                .iter()
                .find(|(id, _)| id.eq_ignore_ascii_case("codex"))
                .map(|(_, limits)| limits)?
        }
        None => {
            let limits = result.get("rateLimits")?;
            let limit_id = limits.get("limitId").and_then(Value::as_str).unwrap_or("");
            if !limit_id.is_empty() && !limit_id.eq_ignore_ascii_case("codex") {
                return None;
            }
            limits
        }
    };
    let mut windows = Vec::new();
    for name in ["primary", "secondary"] {
        if let Some(window) = limits.get(name).and_then(codex_window) {
            windows.push(window);
        }
    }
    (!windows.is_empty()).then_some(windows)
}

fn codex_window(window: &Value) -> Option<Window> {
    let used = window.get("usedPercent")?.as_f64()?;
    let minutes = window.get("windowDurationMins")?.as_f64()?;
    if !used.is_finite() || !(0.0..=100.0).contains(&used) {
        return None;
    }
    if !minutes.is_finite() || minutes <= 0.0 {
        return None;
    }
    let resets_at = window
        .get("resetsAt")
        .and_then(Value::as_f64)
        .filter(|at| at.is_finite() && *at > 0.0)
        .map(|at| at as i64)
        .unwrap_or(0);
    Some(Window {
        minutes: minutes as i64,
        used: used.round() as i64,
        resets_at,
    })
}

fn read_claude() -> Reading {
    let Some(path) = claude_usage_path() else {
        return Reading::Absent;
    };
    let saved = match fs::read(&path) {
        Ok(bytes) => match serde_json::from_slice::<SavedUsage>(&bytes) {
            Ok(saved) => saved,
            Err(_) => return Reading::Failed,
        },
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Reading::Absent,
        Err(_) => return Reading::Failed,
    };
    if saved.windows.is_empty() {
        return Reading::Failed;
    }
    Reading::Windows(saved.windows)
}

fn read_agy() -> Reading {
    let dir = env::temp_dir().join(format!("amux-agy-{}", std::process::id()));
    if fs::create_dir_all(&dir).is_err() {
        return Reading::Failed;
    }
    let mut child = match Command::new("agy")
        .args(["-p", "/usage", "--output-format", "json"])
        .current_dir(&dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
    {
        Ok(child) => child,
        Err(err) => {
            let _ = fs::remove_dir_all(&dir);
            if err.kind() == io::ErrorKind::NotFound {
                return Reading::Absent;
            }
            return Reading::Failed;
        }
    };
    let reading = agy_reading(&mut child);
    let _ = child.kill();
    let _ = child.wait();
    let _ = fs::remove_dir_all(&dir);
    reading
}

fn agy_reading(child: &mut Child) -> Reading {
    let Some(output) = child.stdout.take() else {
        return Reading::Failed;
    };
    let Some(errors) = child.stderr.take() else {
        return Reading::Failed;
    };
    // An agy that is not signed in waits a minute for a sign-in on stderr.
    let login = Arc::new(AtomicBool::new(false));
    let login_seen = Arc::clone(&login);
    let pid = child.id();
    thread::spawn(move || {
        for line in BufReader::new(errors).lines() {
            let Ok(line) = line else { break };
            if line.contains("Authentication required") {
                login_seen.store(true, Ordering::SeqCst);
                unsafe {
                    libc::kill(pid as libc::pid_t, libc::SIGKILL);
                }
                break;
            }
        }
    });
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let mut body = Vec::new();
        let _ = BufReader::new(output).read_to_end(&mut body);
        let _ = tx.send(body);
    });
    let deadline = Instant::now() + Duration::from_secs(30);
    let body = loop {
        let remaining = match deadline.checked_duration_since(Instant::now()) {
            Some(remaining) => remaining,
            None => return Reading::Failed,
        };
        match rx.recv_timeout(remaining) {
            Ok(body) => break body,
            Err(_) => return Reading::Failed,
        }
    };
    if login.load(Ordering::SeqCst) {
        return Reading::Absent;
    }
    match agy_windows(&body) {
        Some(windows) => Reading::Windows(windows),
        None => Reading::Failed,
    }
}

fn agy_windows(body: &[u8]) -> Option<Vec<Window>> {
    let value: Value = serde_json::from_slice(body).ok()?;
    if value.get("status").and_then(Value::as_str) != Some("SUCCESS") {
        return None;
    }
    let groups = value.pointer("/command/data/groups")?.as_array()?;
    let mut windows = Vec::new();
    for (name, minutes) in [("5h", 300), ("weekly", 10080)] {
        let mut best = None;
        for group in groups {
            let Some(buckets) = group.get("buckets").and_then(Value::as_array) else {
                continue;
            };
            for bucket in buckets {
                if bucket.get("window").and_then(Value::as_str) != Some(name) {
                    continue;
                }
                let Some(remaining) = bucket
                    .get("remaining_fraction")
                    .and_then(Value::as_f64)
                    .filter(|remaining| remaining.is_finite())
                else {
                    continue;
                };
                let used = ((1.0 - remaining) * 100.0).round() as i64;
                let resets_at = reset_seconds(bucket.get("reset_time"));
                if best.is_none_or(|(best_used, _)| used > best_used) {
                    best = Some((used, resets_at));
                }
            }
        }
        if let Some((used, resets_at)) = best {
            windows.push(Window {
                minutes,
                used,
                resets_at,
            });
        }
    }
    (!windows.is_empty()).then_some(windows)
}

fn opencode_db_path() -> Option<PathBuf> {
    if let Some(dir) = env::var_os("XDG_DATA_HOME").filter(|dir| !dir.is_empty()) {
        return Some(PathBuf::from(dir).join("opencode/opencode.db"));
    }
    home().map(|home| home.join(".local/share/opencode/opencode.db"))
}

fn opencode_auth() -> Result<Option<(String, Option<String>)>, ()> {
    let Some(path) = opencode_db_path() else {
        return Ok(None);
    };
    if !path.exists() {
        return Ok(None);
    }
    let db = match Connection::open_with_flags(&path, OpenFlags::SQLITE_OPEN_READ_ONLY) {
        Ok(db) => db,
        Err(_) => return Err(()),
    };
    let Ok(mut statement) =
        db.prepare("SELECT integration_id, value FROM credential WHERE active = 1")
    else {
        return Ok(None);
    };
    let Ok(rows) = statement.query_map([], |row| {
        Ok((row.get::<_, String>(0)?, row.get::<_, String>(1)?))
    }) else {
        return Err(());
    };
    let mut go_key = None;
    let mut oauth = None;
    for row in rows {
        let Ok((integration, value)) = row else {
            return Err(());
        };
        let Ok(value) = serde_json::from_str::<Value>(&value) else {
            continue;
        };
        if integration == "opencode-go" {
            if go_key.is_none() {
                go_key = value
                    .get("key")
                    .and_then(Value::as_str)
                    .filter(|key| !key.is_empty())
                    .map(str::to_string);
            }
        } else if integration == "opencode" && oauth.is_none() {
            if value.get("type").and_then(Value::as_str) != Some("oauth") {
                continue;
            }
            let Some(access) = value
                .get("access")
                .and_then(Value::as_str)
                .filter(|access| !access.is_empty())
            else {
                continue;
            };
            let org = value
                .pointer("/metadata/orgID")
                .and_then(Value::as_str)
                .filter(|org| !org.is_empty())
                .map(str::to_string);
            oauth = Some((access.to_string(), org));
        }
    }
    Ok(go_key.map(|key| (key, None)).or(oauth))
}

fn read_opencode_go() -> Reading {
    let (key, org) = match opencode_auth() {
        Ok(Some(auth)) => auth,
        Ok(None) => return Reading::Absent,
        Err(()) => return Reading::Failed,
    };
    let mut child = match Command::new("curl")
        .args([
            "--silent",
            "--show-error",
            "--max-time",
            "20",
            "--header",
            "@-",
            "--write-out",
            "\n%{http_code}",
            "https://opencode.ai/zen/go/v1/usage",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
    {
        Ok(child) => child,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Reading::Absent,
        Err(_) => return Reading::Failed,
    };
    let Some(mut stdin) = child.stdin.take() else {
        let _ = child.kill();
        let _ = child.wait();
        return Reading::Failed;
    };
    let mut headers = format!("Authorization: Bearer {key}\n");
    if let Some(org) = org {
        headers.push_str(&format!("X-OpenCode-Org-Id: {org}\n"));
    }
    headers.push_str("Accept: application/json\n");
    if stdin.write_all(headers.as_bytes()).is_err() {
        let _ = child.kill();
        let _ = child.wait();
        return Reading::Failed;
    }
    drop(stdin);
    let Ok(output) = child.wait_with_output() else {
        return Reading::Failed;
    };
    if !output.status.success() {
        return Reading::Failed;
    }
    opencode_reading(&output.stdout)
}

fn opencode_reading(stdout: &[u8]) -> Reading {
    let Some((body, status)) = http_status(stdout) else {
        return Reading::Failed;
    };
    match status {
        200 => match opencode_windows(body) {
            Some(windows) => Reading::Windows(windows),
            None => Reading::Failed,
        },
        403 => Reading::Absent,
        _ => Reading::Failed,
    }
}

fn http_status(stdout: &[u8]) -> Option<(&[u8], u16)> {
    let text = std::str::from_utf8(stdout).ok()?;
    let index = text.rfind('\n')?;
    let status = text[index + 1..].trim().parse().ok()?;
    Some((&stdout[..index], status))
}

fn opencode_windows(body: &[u8]) -> Option<Vec<Window>> {
    let value: Value = serde_json::from_slice(body).ok()?;
    let usage = value.get("usage")?;
    let mut windows = Vec::new();
    for (name, minutes) in [("rolling", 300), ("weekly", 10080), ("monthly", 43200)] {
        let Some(window) = usage.get(name) else {
            continue;
        };
        let used = if window.get("status").and_then(Value::as_str) == Some("rate-limited") {
            100
        } else {
            let Some(percent) = window
                .get("percent")
                .and_then(Value::as_f64)
                .filter(|percent| percent.is_finite() && (0.0..=100.0).contains(percent))
            else {
                continue;
            };
            percent.round() as i64
        };
        windows.push(Window {
            minutes,
            used,
            resets_at: reset_seconds(window.get("resetsAt")),
        });
    }
    (!windows.is_empty()).then_some(windows)
}

fn reset_seconds(value: Option<&Value>) -> i64 {
    value
        .and_then(Value::as_str)
        .and_then(unix_seconds)
        .filter(|seconds| *seconds > 0)
        .unwrap_or(0)
}

fn unix_seconds(text: &str) -> Option<i64> {
    let bytes = text.as_bytes();
    if bytes.len() < 20
        || bytes[4] != b'-'
        || bytes[7] != b'-'
        || bytes[10] != b'T'
        || bytes[13] != b':'
        || bytes[16] != b':'
    {
        return None;
    }
    let number = |start: usize, len: usize| -> Option<i64> {
        text.get(start..start + len)?.parse().ok()
    };
    let year = number(0, 4)?;
    let month = number(5, 2)?;
    let day = number(8, 2)?;
    let hour = number(11, 2)?;
    let minute = number(14, 2)?;
    let second = number(17, 2)?;
    if !(1..=12).contains(&month)
        || !(1..=days_in_month(year, month)).contains(&day)
        || hour > 23
        || minute > 59
        || second > 60
    {
        return None;
    }
    let mut index = 19;
    if bytes.get(index) == Some(&b'.') {
        index += 1;
        let start = index;
        while bytes.get(index).is_some_and(|byte| byte.is_ascii_digit()) {
            index += 1;
        }
        if index == start {
            return None;
        }
    }
    let offset = match bytes.get(index)? {
        b'Z' => {
            index += 1;
            0
        }
        b'+' | b'-' => {
            let sign = if bytes[index] == b'-' { -1 } else { 1 };
            let offset_hour = number(index + 1, 2)?;
            if bytes.get(index + 3) != Some(&b':') {
                return None;
            }
            let offset_minute = number(index + 4, 2)?;
            if offset_hour > 23 || offset_minute > 59 {
                return None;
            }
            index += 6;
            sign * (offset_hour * 3600 + offset_minute * 60)
        }
        _ => return None,
    };
    if index != bytes.len() {
        return None;
    }
    Some(
        days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second
            - offset,
    )
}

fn days_in_month(year: i64, month: i64) -> i64 {
    match month {
        1 | 3 | 5 | 7 | 8 | 10 | 12 => 31,
        4 | 6 | 9 | 11 => 30,
        2 if (year % 4 == 0 && year % 100 != 0) || year % 400 == 0 => 29,
        2 => 28,
        _ => 0,
    }
}

fn days_from_civil(year: i64, month: i64, day: i64) -> i64 {
    let year = year - if month <= 2 { 1 } else { 0 };
    let era = if year >= 0 { year } else { year - 399 } / 400;
    let year_of_era = year - era * 400;
    let month_of_year = (month + 9) % 12;
    let day_of_year = (153 * month_of_year + 2) / 5 + day - 1;
    let day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    era * 146097 + day_of_era - 719468
}
