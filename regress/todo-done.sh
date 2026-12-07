#!/bin/sh

# Agents mark a TODO 完了 with "amux todo done ID" or the MCP tool todo_done
# (#64). The board moves the card down to 完了 at once and amux-todo keeps
# it. A cursor on the card stays at its row, as when amux-todo marks it 完了,
# and its replied conversation closes, as with Space.
# A TODO that is already 完了 stays as it is and the command still succeeds;
# an id that no TODO has is todo_not_found, one that is not a number is
# invalid_argument. A done TODO answers done even when a schedule marked it,
# such as 実装中 for the run that made it.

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
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja","card_icons":"none"}\n' >"$CONF/settings.json"

# A stand-in for Claude Code, for the schedule's run to stay open.
cat >"$DIR/bin/claude" <<'EOF'
#!/bin/sh
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ldone-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldone-outer -f/dev/null"
TODO_PID=
FAKE_PID=

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
	[ -n "$FAKE_PID" ] && kill "$FAKE_PID" 2>/dev/null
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

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

screen()
{
	$OUTER capture-pane -pt outer
}

# The board without the card pane on its right.
board()
{
	screen | sed 's/│[^│]*$//'
}

# What the right side shows: the selected card.
right()
{
	$INNER capture-pane -p -t proj
}

# The TODO titles from top to bottom.
order()
{
	board | grep -oE 'alpha|beta|gamma|delta' | paste -sd' ' -
}

# Check a JSON document on stdin with a Python expression over "d".
check()
{
	python3 -c '
import json, sys
d = json.load(sys.stdin)
if not eval("(" + sys.argv[1] + ")"):
    print(json.dumps(d, ensure_ascii=False), file=sys.stderr)
    sys.exit(1)
' "$1"
}

# --- help lists it, without a server ---

$INNER help --json | check '"todo done" in {c["name"] for c in d["commands"]}' ||
	fail "help --json does not list todo done"
$INNER has-session 2>/dev/null && fail "help started a server"

cat >"$DIR/event.json" <<EOF
{"event":"cards","project":"1","banner":null,"cards":[]}
EOF

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
path, event = sys.argv[1:3]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        if b'"subscribe"' in line:
            f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
        else:
            f.write(b'{"ok":true}\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 30 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown"

add()
{
	$TEST_AMUX_TODO add 1 "$1" | sed -n 's/.*"id":\([0-9]*\).*/\1/p'
}
A=$(add alpha)
B=$(add beta)
C=$(add gamma)
D=$(add delta)
wait_for '[ "$(order)" = "delta gamma beta alpha" ]' \
	"the TODOs are not shown newest first: $(order)"

# The status amux-todo keeps for the TODO $2 of the project $1.
kept()
{
	$TEST_AMUX_TODO list "$1" | python3 -c '
import json, sys
d = json.load(sys.stdin)
print([t["status"] for t in d["todos"] if t["id"] == int(sys.argv[1])][0])' "$2"
}

# --- the CLI, with the cursor on the card ---

keys k k k k
keys j
wait_for 'right | grep -q gamma' "j did not select gamma"

$INNER todo done "$C" --json >"$DIR/out.json" || fail "todo done failed"
check "d['id'] == '$C' and d['title'] == 'gamma' and
    d['board']['status'] == 'done'" <"$DIR/out.json" ||
	fail "todo done did not answer the TODO as done"
wait_for '[ "$(order)" = "delta beta alpha gamma" ]' \
	"todo done did not move gamma down to 完了: $(order)"
board | grep -q '✓ gamma' || fail "gamma is not marked 完了"
wait_for 'right | grep -q beta' \
	"the cursor did not stay at its row when gamma was done"
wait_for '[ "$(kept 1 "$C")" = done ]' "amux-todo does not keep gamma done"
$INNER todo show "$C" --json | check "d['board']['status'] == 'done'" ||
	fail "todo show does not say done"
$INNER todo list --json | check "{t['title']: t['board']['status']
    for t in d['items']} == {'alpha': 'todo', 'beta': 'todo',
    'gamma': 'done', 'delta': 'todo'}" || fail "todo list is wrong"

# --- a TODO that is already done ---

$INNER todo done "$C" --json >"$DIR/out.json" ||
	fail "todo done on a done TODO did not succeed"
check "d['board']['status'] == 'done'" <"$DIR/out.json" ||
	fail "todo done on a done TODO did not answer it as done"
sleep 0.3
[ "$(order)" = "delta beta alpha gamma" ] ||
	fail "todo done on a done TODO moved the cards: $(order)"

# --- ids that are not a TODO ---

$INNER todo done 999999 --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing TODO does not exit 3"
check "d['error'] == 'todo_not_found'" <"$DIR/err.json" ||
	fail "a missing TODO is not todo_not_found"
$INNER todo done nope --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "an id that is not a number does not exit 2"
check "d['error'] == 'invalid_argument'" <"$DIR/err.json" ||
	fail "an id that is not a number is not invalid_argument"

# --- MCP ---

# The second 完了 must be a later second than gamma's for the check below.
sleep 1.1
PATH=$(dirname "$TEST_TMUX"):$PATH
cat >"$DIR/mcp.in" <<EOF
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"todo_done","arguments":{"id":"$B"}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"todo_done","arguments":{"id":"999999"}}}
EOF
env -u AMUX -u TMUX $INNER mcp <"$DIR/mcp.in" >"$DIR/mcp.out" || fail "amux mcp failed"
python3 - "$DIR/mcp.out" <<'EOF' || fail "amux mcp answered wrongly: $(cat "$DIR/mcp.out")"
import json, sys
r = {m["id"]: m for m in map(json.loads, open(sys.argv[1])) if "id" in m}
tools = {t["name"]: t for t in r[2]["result"]["tools"]}
assert tools["todo_done"]["inputSchema"]["required"] == ["id"], tools["todo_done"]
assert not r[3]["result"].get("isError"), r[3]
assert json.loads(r[3]["result"]["content"][0]["text"])["board"]["status"] == "done", r[3]
assert r[4]["result"].get("isError"), r[4]
EOF
wait_for '[ "$(order)" = "delta alpha gamma beta" ]' \
	"todo_done over MCP did not move beta down to 完了: $(order)"
wait_for '[ "$(kept 1 "$B")" = done ]' "amux-todo does not keep beta done"

# --- done again changes nothing: with one 完了 shown, the newest stays ---

printf '{"language":"ja","card_icons":"none","todo_done_limit":1}\n' \
	>"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for '[ "$(order)" = "delta alpha beta" ]' \
	"only the newest 完了, beta, is not shown: $(order)"
$INNER todo done "$C" --json >/dev/null ||
	fail "todo done on a hidden done TODO did not succeed"
sleep 0.3
[ "$(order)" = "delta alpha beta" ] ||
	fail "todo done on a done TODO made it newer than beta: $(order)"

# --- a TODO with no project, on the home ---

$INNER todo add epsilon --json >/dev/null || fail "todo add failed"
wait_for '$INNER todo list --json | check "\"epsilon\" in [t[\"title\"] for t in d[\"items\"]]" 2>/dev/null' \
	"epsilon was not added"
E=$($INNER todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"] if t["title"] == "epsilon"][0])')
$INNER todo done "$E" | grep -q "$(printf 'done\tepsilon')" ||
	fail "todo done of a home TODO did not print it as done"
$INNER todo show "$E" --json | check "d['board']['status'] == 'done'" ||
	fail "the home TODO is not done"
wait_for '[ "$(kept 0 "$E")" = done ]' "amux-todo does not keep the home TODO done"

# --- the replied conversation of a TODO done this way closes, as with Space ---

H=$(add theta)
wait_for 'board | grep -q theta' "theta is not shown"
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 1000") ||
	fail "new-window failed"
$INNER set -w -t "$W" @card_kind todo || fail "set @card_kind failed"
$INNER set -w -t "$W" @card_id "$H" || fail "set @card_id failed"
$INNER set -w -t "$W" @ai_state replied || fail "set @ai_state failed"
sleep 0.2
$INNER list-windows -t proj -F '#{window_id}' | grep -qx -- "$W" ||
	fail "theta's conversation closed before it was done"
$INNER todo done "$H" >/dev/null || fail "todo done of theta failed"
wait_for '! $INNER list-windows -t proj -F "#{window_id}" | grep -qx -- "$W"' \
	"the replied conversation of a TODO done with todo done did not close"

# --- a TODO a schedule marked 実装中 answers done once it is done ---

cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "zeta run", "projects": ["proj"], "marks": "implementing",
  "trigger": {"every": "1s"}, "prompt": "build it"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_for '$INNER todo list --json | check "\"implementing\" in
    [t[\"board\"][\"status\"] for t in d[\"items\"] if t[\"title\"] == \"zeta run\"]" 2>/dev/null' \
	"the schedule did not mark its TODO implementing"
printf '{"schedules": []}\n' >"$CONF/schedules.json"
$INNER reload-settings || fail "reload-settings failed"
Z=$($INNER todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"]
    if t["title"] == "zeta run" and t["board"]["status"] == "implementing"][0])')
$INNER todo done "$Z" --json | check "d['board']['status'] == 'done'" ||
	fail "todo done of a TODO the schedule marked does not answer done"
$INNER todo show "$Z" --json | check "d['board']['status'] == 'done'" ||
	fail "todo show of a done TODO the schedule marked does not say done"

exit 0
