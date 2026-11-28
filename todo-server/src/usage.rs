// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::env;
use std::fs;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::PathBuf;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc::{self, Receiver};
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
    for (name, reading) in [("codex", read_codex()), ("claude", read_claude())] {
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
