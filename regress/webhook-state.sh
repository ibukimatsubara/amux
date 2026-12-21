#!/bin/sh

# amux posts a card's state changes to each matching URL in settings.json's webhooks:
# a conversation starting to wait for confirmation or replying, and a PR moving
# to review_waiting, fix_waiting, or merge_waiting. Each change is told once,
# with the amux server it came from. A URL that does not answer does not stop
# the others, and working is not sent.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -z "$TEST_AMUX_TODO" ]; then
	for b in release debug; do
		f=$(readlink -f ../todo-server/target/$b/amux-todo)
		[ -x "$f" ] && TEST_AMUX_TODO=$f && break
	done
fi
[ -x "$TEST_AMUX_TODO" ] || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

unset AMUX AMUX_PANE AMUX_BIN AMUX_TODO_ID TMUX TMUX_PANE
DIR=$(mktemp -d /tmp/amuxhook.XXXX) || exit 1
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/amux-$(id -u)"
chmod 700 "$DIR/amux-$(id -u)"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lhook-inner -f/dev/null"
LOG1=$DIR/hook1.log
LOG2=$DIR/hook2.log
RECV1=
RECV2=
GH_PID=
TODO_PID=

fail()
{
	echo "$*" >&2
	echo "--- hook 1 ---" >&2
	cat "$LOG1" 2>/dev/null >&2
	echo "--- hook 2 ---" >&2
	cat "$LOG2" 2>/dev/null >&2
	exit 1
}

cleanup()
{
	$INNER kill-server 2>/dev/null
	for pid in $GH_PID $TODO_PID $RECV1 $RECV2; do
		kill "$pid" 2>/dev/null
	done
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 80 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

# How many state changes with target type $2 and new state $3 are in log $1.
count()
{
	python3 - "$1" "$2" "$3" <<'EOF'
import json, sys
log, kind, to = sys.argv[1:4]
n = 0
for line in open(log):
	try:
		b = json.loads(line)
	except ValueError:
		continue
	if (b.get("event") == "state_changed" and
	    b.get("target", {}).get("type") == kind and b.get("to") == to):
		n += 1
print(n)
EOF
}

# The state change carries the amux server, project, and card title.
check()
{
	python3 - "$1" "$2" "$3" "$4" "$5" "${6:-}" <<'EOF'
import json, sys
log, kind, to, socket, title, prev = sys.argv[1:7]
for line in open(log):
	try:
		b = json.loads(line)
	except ValueError:
		continue
	t = b.get("target", {})
	if b.get("event") != "state_changed" or t.get("type") != kind:
		continue
	if b.get("to") != to:
		continue
	if prev and b.get("from") != prev:
		sys.exit(1)
	if b.get("server_socket") != socket:
		sys.exit(1)
	if (b.get("project") or {}).get("name") != "proj":
		sys.exit(1)
	if kind == "session":
		if t.get("about", {}).get("title") != title:
			sys.exit(1)
	else:
		if t.get("title") != title or t.get("number") != 10:
			sys.exit(1)
	sys.exit(0)
sys.exit(1)
EOF
}

cat >"$DIR/receiver.py" <<'EOF'
import http.server, json, sys

log, portfile = sys.argv[1:3]

class Handler(http.server.BaseHTTPRequestHandler):
	def do_POST(self):
		n = int(self.headers.get("Content-Length", 0))
		body = self.rfile.read(n)
		if self.path == "/hook":
			with open(log, "ab") as f:
				f.write(body + b"\n")
		else:
			with open(log + ".filtered", "a") as f:
				print(self.path, json.loads(body)["to"], file=f)
		self.send_response(200)
		self.end_headers()

	def log_message(self, *args):
		pass

server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(portfile, "w") as f:
	f.write(str(server.server_address[1]))
server.serve_forever()
EOF

python3 "$DIR/receiver.py" "$LOG1" "$DIR/port1" &
RECV1=$!
python3 "$DIR/receiver.py" "$LOG2" "$DIR/port2" &
RECV2=$!
wait_for '[ -s "$DIR/port1" ] && [ -s "$DIR/port2" ]' "the hook receivers did not start"
PORT1=$(cat "$DIR/port1")
PORT2=$(cat "$DIR/port2")
HOOK1="http://127.0.0.1:$PORT1/hook"
HOOK2="http://127.0.0.1:$PORT2/hook"
cat >"$HOME/.config/amux/settings.json" <<EOF
{"webhooks":[
  "$HOOK1", {"url":"$HOOK2"},
  {"url":"$HOOK1/todo","projects":["other","proj"],"kinds":["todo"],"events":["waiting"]},
  {"url":"$HOOK1","events":["waiting"]},
  {"url":"$HOOK1/pr","kinds":["pr"],"events":["fix_waiting"]},
  {"url":"$HOOK1/merge","events":["merge_waiting"]},
  {"url":"$HOOK1/merge-all","projects":["proj"],"kinds":["pr"],"events":["merge_waiting"]},
  {"url":"$HOOK1/merge-other","projects":["other"],"events":["merge_waiting"]},
  {"url":"$HOOK1/merge-issue","kinds":["issue"],"events":["merge_waiting"]},
  {"url":"$HOOK1","events":["merge_waiting"]},
  {"url":"$HOOK1/other","projects":["other"]},
  {"url":"$HOOK1/issue","kinds":["issue"]},
  {"url":"$HOOK1/empty","events":[]}
]}
EOF
: >"$LOG1.filtered"

cards()
{
	printf '{"event":"cards","project":"1","banner":null,"cards":[%s]}\n' \
	    "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

gh()
{
	printf '{"number":%s,"kind":"pr","title":"%s","column":"%s","issues":[],"pending":null,"failed":null,"state":"%s","author":"me","author_trusted":true,"assignees":[]}' \
	    "$1" "$2" "${4:-review}" "$3"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time

path, event = sys.argv[1:3]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()

def serve(conn):
	f = conn.makefile("rwb", buffering=0)
	for line in f:
		if b'"subscribe"' in line:
			threading.Thread(target=push, args=(f,), daemon=True).start()
		else:
			try:
				f.write(b'{"ok":true}\n')
			except BrokenPipeError:
				return

def push(f):
	last = None
	while True:
		try:
			st = os.stat(event).st_mtime_ns
			if st != last:
				last = st
				f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
		except OSError:
			return
		time.sleep(0.05)

while True:
	c, _ = srv.accept()
	threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

: >"$LOG1"
: >"$LOG2"
cards "$(gh 10 "Old pr" reviewing),$(gh 11 "Already waiting" merge_waiting approved)"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
GH_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' \
    "the servers did not start"
TODO=$($TEST_AMUX_TODO add 1 "fix the bug" |
    sed -n 's/.*"id":\([0-9]*\).*/\1/p')
[ -n "$TODO" ] || fail "could not add a TODO"

$INNER new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
INNER_SOCKET=$DIR/amux-$(id -u)/hook-inner
[ "$($INNER display -p '#{socket_path}')" = "$INNER_SOCKET" ] ||
	fail "the test amux is not the one under $DIR"
sleep 0.5

W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100")
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$TODO" || exit 1
$INNER set -w -t "$W" @card_project 1 || exit 1
$INNER set -w -t "$W" @ai_state working || exit 1
sleep 0.3
[ "$(count "$LOG1" session waiting)" -eq 0 ] ||
	fail "working was sent"

$INNER set -w -t "$W" @ai_state waiting || exit 1
wait_for '[ "$(count "$LOG1" session waiting)" -eq 1 ] &&
    [ "$(count "$LOG2" session waiting)" -eq 1 ]' \
    "waiting was not sent to both hooks"
check "$LOG1" session waiting "$INNER_SOCKET" "fix the bug" ||
	fail "the waiting body is not right"
check "$LOG2" session waiting "$INNER_SOCKET" "fix the bug" ||
	fail "the waiting body is not right on hook 2"

$INNER set -w -t "$W" @ai_state replied || exit 1
wait_for '[ "$(count "$LOG1" session replied)" -eq 1 ] &&
    [ "$(count "$LOG2" session replied)" -eq 1 ]' \
    "replied was not sent to both hooks"

# An invalid edit must not replace the active routes.
printf '%s\n' '{"webhooks":[{"url":"http://localhost","events":false}]}' \
    >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"

# One hook stops answering. The other still gets the next change, and the
# server stays up.
kill "$RECV2" 2>/dev/null
RECV2=
$INNER set -w -t "$W" @ai_state waiting || exit 1
wait_for '[ "$(count "$LOG1" session waiting)" -eq 2 ]' \
    "the live hook did not get the change after the other stopped"
sleep 0.3
$INNER has-session -t proj 2>/dev/null ||
	fail "a hook that stopped answering stopped the server"
[ "$(count "$LOG2" session waiting)" -eq 1 ] ||
	fail "the stopped hook received the change"

# A PR going into review_waiting, fix_waiting, and merge_waiting is sent once each.
[ "$(count "$LOG1" card merge_waiting)" -eq 0 ] ||
	fail "initial merge_waiting was sent"
cards "$(gh 10 "Old pr" review_waiting)"
wait_for '[ "$(count "$LOG1" card review_waiting)" -eq 1 ]' \
    "review_waiting was not sent"
check "$LOG1" card review_waiting "$INNER_SOCKET" "Old pr" ||
	fail "the review_waiting body is not right"
cards "$(gh 10 "Old pr" fix_waiting)"
wait_for '[ "$(count "$LOG1" card fix_waiting)" -eq 1 ]' \
    "fix_waiting was not sent"
check "$LOG1" card fix_waiting "$INNER_SOCKET" "Old pr" ||
	fail "the fix_waiting body is not right"
cards "$(gh 10 "Old pr" fix_waiting)"
sleep 0.3
[ "$(count "$LOG1" card fix_waiting)" -eq 1 ] ||
	fail "a state that did not change was sent again"
cards "$(gh 10 "Old pr" merge_waiting approved),$(gh 11 "Already waiting" merge_waiting approved)"
wait_for '[ "$(count "$LOG1" card merge_waiting)" -eq 1 ]' \
    "merge_waiting was not sent"
check "$LOG1" card merge_waiting "$INNER_SOCKET" "Old pr" fix_waiting ||
	fail "the merge_waiting body is not right"
cards "$(gh 10 "Old pr resynced" merge_waiting approved),$(gh 11 "Already waiting" merge_waiting approved)"
wait_for '$INNER pr show 10 --project proj | grep -q "Old pr resynced"' \
    "merge_waiting resync was not processed"
sleep 0.3
[ "$(count "$LOG1" card merge_waiting)" -eq 1 ] ||
	fail "merge_waiting was sent again"

wait_for 'grep -q "^/hook/pr fix_waiting$" "$LOG1.filtered" &&
    grep -q "^/hook/merge merge_waiting$" "$LOG1.filtered" &&
    grep -q "^/hook/merge-all merge_waiting$" "$LOG1.filtered"' \
    "filtered PR notification missing"
[ "$(sort "$LOG1.filtered")" = "/hook/merge merge_waiting
/hook/merge-all merge_waiting
/hook/pr fix_waiting
/hook/todo waiting
/hook/todo waiting" ] ||
    fail "unexpected filtered deliveries: $(cat "$LOG1.filtered")"

exit 0
