// Copyright (c) 2026 MIBUKI
// SPDX-License-Identifier: MIT

use crate::{deliver_async, load_decision, load_decisions, now, watch_broadcast, Shared, State};
use serde::Deserialize;
use serde_json::{json, Value};
use std::io;
use std::sync::Arc;
use std::thread;
use std::time::Duration;
use tiny_http::{Header, Method, Request, Response, Server};

const PAGE: &str = include_str!("page.html");
const HOOK_TIMEOUT: Duration = Duration::from_secs(10);

pub(crate) fn serve(shared: Arc<Shared>, server: Server) {
    for request in server.incoming_requests() {
        if let Err(err) = handle(&shared, request) {
            eprintln!("amux-decide: http: {err}");
        }
    }
}

fn handle(shared: &Arc<Shared>, mut request: Request) -> io::Result<()> {
    if !host_matches(shared, &request) {
        return reply(request, 403, "text/plain; charset=utf-8", String::new());
    }

    let method = request.method().clone();
    if method == Method::Post && !is_json(&request) {
        return reply(request, 415, "text/plain; charset=utf-8", String::new());
    }
    let url = request.url().to_string();
    match (&method, url.as_str()) {
        (Method::Get, "/") => reply(request, 200, "text/html; charset=utf-8", PAGE.to_string()),
        (Method::Get, "/api/decisions") => {
            let body = {
                let conn = shared.conn.lock().unwrap();
                let decisions = load_decisions(&conn).unwrap_or_default();
                serde_json::to_string(&decisions).unwrap_or_else(|_| "[]".to_string())
            };
            reply(request, 200, "application/json", body)
        }
        (Method::Post, path) if path.starts_with("/api/decisions/") => {
            let mut body = String::new();
            request.as_reader().read_to_string(&mut body)?;
            let rest = path.trim_start_matches("/api/decisions/");
            let mut parts = rest.split('/');
            let id = parts.next().and_then(|value| value.parse::<i64>().ok());
            let action = parts.next();
            match (id, action) {
                (Some(id), Some("answer")) => answer(shared, request, id, &body),
                (Some(id), Some("human")) => human(shared, request, id),
                _ => reply(request, 404, "text/plain; charset=utf-8", String::new()),
            }
        }
        _ => reply(request, 404, "text/plain; charset=utf-8", String::new()),
    }
}

#[derive(Deserialize)]
struct AnswerBody {
    option: String,
    #[serde(default)]
    comment: Option<String>,
    by: String,
}

fn answer(shared: &Arc<Shared>, request: Request, id: i64, body: &str) -> io::Result<()> {
    let body: AnswerBody = match serde_json::from_str(body) {
        Ok(body) => body,
        Err(_) => return reply(request, 400, "text/plain; charset=utf-8", String::new()),
    };

    let status = {
        let conn = shared.conn.lock().unwrap();
        match load_decision(&conn, id) {
            Ok(Some(card)) => {
                let known_answerer = matches!(body.by.as_str(), "human" | "muse" | "grok");
                if !known_answerer || !card.options.iter().any(|option| option == &body.option) {
                    400
                } else {
                    // The first answer wins.
                    let updated = conn
                        .execute(
                            "UPDATE decisions
                             SET state = 'answered', answer = ?1, comment = ?2,
                                 answered_by = ?3, answered_at = ?4
                             WHERE id = ?5 AND state != 'answered'",
                            rusqlite::params![
                                body.option,
                                body.comment,
                                body.by,
                                now() as i64,
                                id
                            ],
                        )
                        .unwrap_or(0);
                    if updated == 0 {
                        409
                    } else {
                        200
                    }
                }
            }
            Ok(None) => 404,
            Err(_) => 500,
        }
    };

    if status == 200 {
        reply(request, 200, "application/json", json!({"ok": true}).to_string())?;
        deliver_async(Arc::clone(shared), id);
        watch_broadcast(shared);
        Ok(())
    } else {
        reply(request, status, "text/plain; charset=utf-8", String::new())
    }
}

fn human(shared: &Arc<Shared>, request: Request, id: i64) -> io::Result<()> {
    let status = {
        let conn = shared.conn.lock().unwrap();
        let updated = conn
            .execute(
                "UPDATE decisions SET state = 'human' WHERE id = ?1 AND state = 'ai'",
                rusqlite::params![id],
            )
            .unwrap_or(0);
        if updated > 0 {
            200
        } else {
            match load_decision(&conn, id) {
                Ok(Some(card)) if card.state == State::Human => 200,
                Ok(Some(_)) => 409,
                Ok(None) => 404,
                Err(_) => 500,
            }
        }
    };
    if status == 200 {
        reply(request, 200, "application/json", json!({"ok": true}).to_string())?;
        watch_broadcast(shared);
        Ok(())
    } else {
        reply(request, status, "text/plain; charset=utf-8", String::new())
    }
}

// Each hook gets its own thread and a deadline, so a URL that never answers does not
// hold back the others.
pub(crate) fn hook(shared: Arc<Shared>, id: i64) {
    if shared.hooks.is_empty() {
        return;
    }
    thread::spawn(move || {
        let card = {
            let conn = shared.conn.lock().unwrap();
            load_decision(&conn, id).ok().flatten()
        };
        let Some(card) = card else { return };
        let mut value = serde_json::to_value(&card).unwrap_or_else(|_| json!({}));
        value["event"] = json!("decision");
        value["url"] = json!(format!(
            "http://{}/api/decisions/{}",
            shared.listen, id
        ));
        post_to_hooks(&shared, value.to_string());
    });
}

pub(crate) fn notify(shared: Arc<Shared>, body: Value) {
    post_to_hooks(&shared, body.to_string());
}

fn post_to_hooks(shared: &Shared, body: String) {
    for url in &shared.hooks {
        let url = url.clone();
        let body = body.clone();
        thread::spawn(move || {
            if let Err(err) = ureq::post(&url)
                .timeout(HOOK_TIMEOUT)
                .set("Content-Type", "application/json")
                .send_string(&body)
            {
                eprintln!("amux-decide: hook {url}: {err}");
            }
        });
    }
}

fn header<'a>(request: &'a Request, name: &'static str) -> Option<&'a str> {
    request
        .headers()
        .iter()
        .find(|header| header.field.equiv(name))
        .map(|header| header.value.as_str())
}

fn host_matches(shared: &Shared, request: &Request) -> bool {
    header(request, "Host")
        .map(|host| host == shared.listen)
        .unwrap_or(false)
}

fn is_json(request: &Request) -> bool {
    header(request, "Content-Type")
        .map(|value| value.starts_with("application/json"))
        .unwrap_or(false)
}

fn reply(request: Request, status: u16, content_type: &str, body: String) -> io::Result<()> {
    let header = Header::from_bytes("Content-Type", content_type).expect("valid content type");
    let response = Response::from_string(body)
        .with_status_code(status)
        .with_header(header);
    request.respond(response)
}
