// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs::{self, File};
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::time::UNIX_EPOCH;

#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Candidate {
    pub dir: String,
    pub name: String,
    pub history: bool,
}

#[derive(Default)]
struct Usage {
    recent: usize,
    last: u64,
}

pub fn scan(home: &Path, now: u64) -> Vec<Candidate> {
    let mut claude = Vec::new();
    for dir in subdirs(&home.join(".claude/projects")) {
        jsonl_in(&dir, &mut claude);
    }
    let mut codex = Vec::new();
    collect_jsonl(&home.join(".codex/sessions"), &mut codex);
    let mut pi = Vec::new();
    for dir in subdirs(&home.join(".pi/agent/sessions")) {
        jsonl_in(&dir, &mut pi);
    }
    let files = claude
        .into_iter()
        .map(|f| (f, first_cwd as fn(&Path) -> Option<String>))
        .chain(codex.into_iter().map(|f| (f, codex_cwd as fn(&Path) -> Option<String>)))
        .chain(pi.into_iter().map(|f| (f, pi_cwd as fn(&Path) -> Option<String>)));

    let since = now.saturating_sub(30 * 86400);
    let mut cache: HashMap<String, Option<PathBuf>> = HashMap::new();
    let mut usage: BTreeMap<PathBuf, Usage> = BTreeMap::new();
    for (file, cwd_of) in files {
        let Some(cwd) = cwd_of(&file) else { continue };
        let Some(mtime) = mtime(&file) else { continue };
        let repo = cache
            .entry(cwd)
            .or_insert_with_key(|cwd| repo_of(Path::new(cwd)))
            .clone();
        let Some(repo) = repo else { continue };
        let entry = usage.entry(repo).or_default();
        if mtime > since {
            entry.recent += 1;
        }
        entry.last = entry.last.max(mtime);
    }

    let mut used: Vec<(PathBuf, Usage)> = usage.into_iter().collect();
    // BTreeMap order already sorts by dir, so the stable sort keeps that as the last tie-break.
    used.sort_by(|(_, a), (_, b)| b.recent.cmp(&a.recent).then(b.last.cmp(&a.last)));

    let mut code_repos = BTreeSet::new();
    for dir in subdirs(&home.join("Code")) {
        if has_git(&dir) {
            code_repos.extend(repo_of(&dir));
        }
        for inner in subdirs(&dir) {
            if has_git(&inner) {
                code_repos.extend(repo_of(&inner));
            }
        }
    }

    let mut candidates: Vec<Candidate> = used
        .iter()
        .map(|(dir, _)| candidate(dir, true))
        .collect();
    for dir in &code_repos {
        if !used.iter().any(|(used_dir, _)| used_dir == dir) {
            candidates.push(candidate(dir, false));
        }
    }
    candidates
}

fn candidate(dir: &Path, history: bool) -> Candidate {
    Candidate {
        dir: dir.to_string_lossy().into_owned(),
        name: dir
            .file_name()
            .map(|name| name.to_string_lossy().into_owned())
            .unwrap_or_default(),
        history,
    }
}

fn subdirs(dir: &Path) -> Vec<PathBuf> {
    let Ok(entries) = fs::read_dir(dir) else {
        return Vec::new();
    };
    entries
        .flatten()
        .filter(|entry| !entry.file_name().to_string_lossy().starts_with('.'))
        .map(|entry| entry.path())
        .filter(|path| path.is_dir())
        .collect()
}

fn jsonl_in(dir: &Path, files: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.extension().is_some_and(|ext| ext == "jsonl") && path.is_file() {
            files.push(path);
        }
    }
}

fn collect_jsonl(dir: &Path, files: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            collect_jsonl(&path, files);
        } else if path.extension().is_some_and(|ext| ext == "jsonl") {
            files.push(path);
        }
    }
}

// Session files can be hundreds of MB with multi-MB lines, so read line by
// line as bytes and stop at the first line that names the cwd.
fn first_cwd(path: &Path) -> Option<String> {
    let mut reader = BufReader::new(File::open(path).ok()?);
    let mut line = Vec::new();
    const KEY: &[u8] = b"\"cwd\":";
    loop {
        line.clear();
        if reader.read_until(b'\n', &mut line).ok()? == 0 {
            return None;
        }
        if let Some(pos) = line.windows(KEY.len()).position(|w| w == KEY) {
            let mut de = serde_json::Deserializer::from_slice(&line[pos + KEY.len()..]);
            return String::deserialize(&mut de).ok();
        }
    }
}

#[derive(Deserialize)]
struct SessionLine {
    #[serde(rename = "type")]
    kind: String,
    cwd: Option<String>,
    payload: Option<SessionPayload>,
}

#[derive(Deserialize)]
struct SessionPayload {
    cwd: Option<String>,
}

fn first_line(path: &Path) -> Option<SessionLine> {
    let mut line = Vec::new();
    BufReader::new(File::open(path).ok()?).read_until(b'\n', &mut line).ok()?;
    serde_json::from_slice(&line).ok()
}

// Codex starts each session file with a session_meta line; later lines can
// name the cwd of a turn that ran elsewhere.
fn codex_cwd(path: &Path) -> Option<String> {
    let line = first_line(path)?;
    if line.kind != "session_meta" {
        return None;
    }
    line.payload?.cwd
}

// Pi starts each session file with a session line that holds the cwd.
fn pi_cwd(path: &Path) -> Option<String> {
    let line = first_line(path)?;
    if line.kind != "session" {
        return None;
    }
    line.cwd
}

fn mtime(path: &Path) -> Option<u64> {
    let modified = fs::metadata(path).ok()?.modified().ok()?;
    Some(modified.duration_since(UNIX_EPOCH).ok()?.as_secs())
}

fn has_git(dir: &Path) -> bool {
    dir.join(".git").exists()
}

fn repo_of(cwd: &Path) -> Option<PathBuf> {
    let cwd = fs::canonicalize(cwd).ok()?;
    for dir in cwd.ancestors() {
        let git = dir.join(".git");
        let Ok(meta) = fs::metadata(&git) else { continue };
        if meta.is_dir() {
            return fs::canonicalize(dir).ok();
        }
        let text = fs::read_to_string(&git).ok()?;
        let gitdir = dir.join(text.trim().strip_prefix("gitdir:")?.trim());
        let repo = match gitdir.parent() {
            Some(worktrees)
                if worktrees.file_name().is_some_and(|n| n == "worktrees")
                    && worktrees.parent().and_then(Path::file_name).is_some_and(|n| n == ".git") =>
            {
                worktrees.parent()?.parent()?
            }
            _ => dir,
        };
        return fs::canonicalize(repo).ok();
    }
    None
}
