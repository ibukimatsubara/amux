#!/bin/sh

# amux tells amux-decide, which posts to the decide hooks (#144), when a card's
# conversation starts waiting for confirmation or replies, and when a PR comes
# to need a person's decision: its review asks for one, or a schedule has fixed
# it too many times. Each change is told once, with the amux server it came
# from; cards already deciding when amux starts, conversations a schedule
# started, and @ai_state writes that change nothing are not told.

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
DIR=$(mktemp -d /tmp/amux144.XXXX) || exit 1
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin" "$DIR/amux-$(id -u)"
chmod 700 "$DIR/amux-$(id -u)"
SOCKET=$DIR/amux-$(id -u)/todo.sock
DECIDE=$DIR/amux-$(id -u)/decide.sock
LOG=$DIR/notify.log
INNER="$TEST_TMUX -Lnotify-inner -f/dev/null"
TODO_PID=
FAKE_PID=
DECIDE_PID=

cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- told ---" >&2
	cat "$LOG" >&2
	exit 1
}

cleanup()
{
	$INNER kill-server 2>/dev/null
	for pid in $TODO_PID $FAKE_PID $DECIDE_PID; do
		kill "$pid" 2>/dev/null
	done
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 60 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

# How many notifies have event $1 and match the Python test $2 on the body b.
told()
{
	python3 - "$LOG" "$1" "$2" <<'EOF'
import json, sys
log, event, test = sys.argv[1:4]
n = 0
for line in open(log):
    m = json.loads(line)
    assert m["op"] == "notify", m
    b = m["body"]
    if b.get("event") == event and eval(test):
        n += 1
print(n)
EOF
}

cards()
{
	printf '{"event":"cards","project":"1","banner":null,"cards":[%s]}\n' \
	    "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

gh()
{
	printf '{"number":%s,"kind":"pr","title":"%s","column":"review","issues":[],"pending":null,"failed":null,"state":"%s","author":"me","author_trusted":true,"assignees":[]}' \
	    "$1" "$2" "$3"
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
            f.write(b'{"ok":true}\n')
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

# A stand-in for amux-decide that writes down each notify amux sends it. The
# watch amux keeps open for the header row (#20) is left open and not written.
cat >"$DIR/fake-decide.py" <<'EOF'
import socket, sys, threading
path, log = sys.argv[1:3]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
lock = threading.Lock()
watches = []
def serve(c):
    data = b""
    while True:
        chunk = c.recv(65536)
        if not chunk:
            break
        data += chunk
        if b'"op":"watch"' in data:
            watches.append(c)
            return
    c.close()
    if data:
        with lock, open(log, "ab") as f:
            f.write(data)
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

cat >"$HOME/.config/amux/schedules.json" <<'EOF'
{"max_fix_runs": 0, "schedules": [
 {"name": "指摘を自動で修正", "enabled": true, "projects": ["proj"],
  "trigger": {"github": "pr_fix_waiting"}, "when": {"author_trusted": true},
  "marks": "fixing", "prompt": "fix it"}
]}
EOF

: >"$LOG"
# amux-decide must be listening before the amux server starts, or the server
# starts a real one.
python3 "$DIR/fake-decide.py" "$DECIDE" "$LOG" &
DECIDE_PID=$!
cards "$(gh 10 "Old pr" decision)"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ] && [ -S "$DECIDE" ]' \
	"servers did not start"
TODO=$($TEST_AMUX_TODO add 1 "fix the bug" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')

$INNER new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
INNER_SOCKET=$DIR/amux-$(id -u)/notify-inner
[ "$($INNER display -p '#{socket_path}')" = "$INNER_SOCKET" ] ||
	fail "the test amux is not the one under $DIR"
sleep 0.5
[ "$(told review_decision True)" -eq 0 ] ||
	fail "a PR already deciding when amux started was told"

# A review that asks for a person is told once, with the PR.
cards "$(gh 10 "Old pr" decision),$(gh 11 "New pr" review_waiting)"
sleep 0.3
cards "$(gh 10 "Old pr" decision),$(gh 11 "New pr" decision)"
wait_for '[ "$(told review_decision "b[\"about\"] == {\"kind\": \"pr\", \"number\": 11, \"title\": \"New pr\"} and b[\"project\"][\"name\"] == \"proj\" and b.get(\"server_socket\") == \"$INNER_SOCKET\"")" -eq 1 ]' \
	"the review asking for a decision was not told"
cards "$(gh 10 "Old pr" decision),$(gh 11 "New pr again" decision)"
sleep 0.5
[ "$(told review_decision True)" -eq 1 ] ||
	fail "a PR still deciding was told again"

# A schedule that may not fix any more hands the PR to a person: told once.
cards "$(gh 10 "Old pr" decision),$(gh 12 "Fixed pr" review_waiting)"
sleep 0.3
cards "$(gh 10 "Old pr" decision),$(gh 12 "Fixed pr" fix_waiting)"
wait_for '[ "$(told review_decision "b[\"about\"][\"number\"] == 12")" -eq 1 ]' \
	"too many fixes was not told"
cards "$(gh 10 "Old pr" decision),$(gh 12 "Fixed pr again" fix_waiting)"
sleep 0.5
[ "$(told review_decision "b[\"about\"][\"number\"] == 12")" -eq 1 ] ||
	fail "a PR the schedule had already handed over was told again"

# A card's conversation waiting and replying is told with the session, as the
# API lists it.
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100")
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$TODO" || exit 1
$INNER set -w -t "$W" @ai_state working || exit 1
$INNER set -w -t "$W" @ai_state waiting || exit 1
wait_for '[ "$(told session_needs_confirmation "b[\"session\"][\"id\"] == \"$W\" and b[\"session\"][\"about\"][\"title\"] == \"fix the bug\" and b[\"session\"][\"ai\"][\"state\"] == \"needs_confirmation\" and \"screen\" not in b[\"session\"] and b.get(\"server_socket\") == \"$INNER_SOCKET\"")" -eq 1 ]' \
	"waiting for confirmation was not told"
$INNER set -w -t "$W" @ai_state replied || exit 1
wait_for '[ "$(told session_done "b[\"session\"][\"id\"] == \"$W\" and b[\"session\"][\"ai\"][\"state\"] == \"done\"")" -eq 1 ]' \
	"the reply was not told"
$INNER set -w -t "$W" @ai_state replied || exit 1
sleep 0.3
[ "$(told session_done True)" -eq 1 ] || fail "a reply was told twice"
[ "$(told session_working True)" -eq 0 ] || fail "working was told"
# -o keeps the value there, so nothing changed and nothing is told.
$INNER set -wqo -t "$W" @ai_state waiting
sleep 0.3
[ "$($INNER display -p -t "$W" '#{@ai_state}')" = replied ] || fail "-o overwrote @ai_state"
[ "$(told session_needs_confirmation True)" -eq 1 ] ||
	fail "an @ai_state write that changed nothing was told"

# A conversation a schedule started is not told, whether a GitHub event (0) or
# a conversation replying (1) started it.
S=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100")
$INNER set -w -t "$S" @card_kind todo || exit 1
$INNER set -w -t "$S" @card_id "$TODO" || exit 1
$INNER set -w -t "$S" @schedule_run 0 || exit 1
$INNER set -w -t "$S" @ai_state replied || exit 1
$INNER set -w -t "$S" @schedule_run 1 || exit 1
$INNER set -w -t "$S" @ai_state waiting || exit 1
sleep 0.3
[ "$(told session_needs_confirmation True)" -eq 1 ] ||
	fail "a schedule's conversation was told"
[ "$(told session_done True)" -eq 1 ] ||
	fail "a schedule's conversation was told"

# A window that says it is a card but not which one is not told, and the
# server stays up.
B=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100")
$INNER set -w -t "$B" @card_kind todo || exit 1
$INNER set -w -t "$B" @ai_state waiting || exit 1
sleep 0.3
$INNER has-session -t proj 2>/dev/null ||
	fail "a card window without @card_id stopped the server"
[ "$(told session_needs_confirmation True)" -eq 1 ] ||
	fail "a card window without @card_id was told"

# A global @ai_state in the config, read before there is any window, does not
# bring the server down.
echo 'set -gw @ai_state working' >"$DIR/global.conf"
$TEST_TMUX -Lnotify-cfg -f"$DIR/global.conf" new-session -d "exec sleep 100" ||
	fail "a global @ai_state in the config stopped the server"
$TEST_TMUX -Lnotify-cfg has-session 2>/dev/null ||
	fail "a global @ai_state in the config stopped the server"
$TEST_TMUX -S "$DIR/amux-$(id -u)/notify-cfg" kill-server

exit 0
