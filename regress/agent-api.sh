#!/bin/sh

# Agents drive amux with "amux <object> <action> [--json]": help works without a
# server, cards, conversations, projects and schedules can be read and changed,
# errors come back as JSON with wodker's exit codes, and "amux mcp" offers the
# same commands as MCP tools over stdio.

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
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lapi -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: it records its arguments and what it is typed.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- windows ---" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@ai_state}' >&2
	exit 1
}

cleanup()
{
	$AMUX kill-server 2>/dev/null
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

# --- help needs no server ---

$AMUX help >"$DIR/help.txt" || fail "help failed"
for want in "session start" "session send" "session stop" "project list" \
    "schedule create" "todo list" "issue list" "pr show" \
    "claude mcp add amux -- amux mcp" "config.toml" "ssh"; do
	grep -q -- "$want" "$DIR/help.txt" || fail "help does not mention: $want"
done
$AMUX has-session 2>/dev/null && fail "help started a server"
$AMUX help --json | check 'd["api_version"] == 1 and
    {"session start", "session send", "session stop", "session list",
     "session show", "project list", "project add", "todo list", "todo show",
     "issue list", "issue show", "pr list", "pr show", "schedule list",
     "schedule show", "schedule create", "schedule edit", "schedule enable",
     "schedule disable"} <= {c["name"] for c in d["commands"]}' ||
	fail "help --json does not list the commands"

# --- a project with a TODO, an issue and a PR ---

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
path = sys.argv[1]
cards = ('{"event":"cards","project":"1","banner":null,"cards":['
    '{"number":7,"kind":"issue","title":"Build the API","column":"implementation","issues":[],"pending":null,"failed":null,"state":"todo"},'
    '{"number":8,"kind":"pr","title":"Add the API","column":"review","issues":[7],"pending":null,"failed":null,"state":"review_waiting","ci":"success","conflict":"clean"}'
    ']}\n').encode()
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        if b'"subscribe"' in line:
            f.write(cards)
        else:
            f.write(b'{"ok":true}\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$AMUX new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
$TEST_AMUX_TODO add 1 "Write the docs" >/dev/null || fail "todo add failed"

# --- projects ---

$AMUX project list --json | check "any(p['name'] == 'proj' and
    p['workspace'] == '$PROJ' and p['id'] == '1' for p in d['items'])" ||
	fail "project list does not return proj"
$AMUX project list | grep -q proj || fail "project list has no table"

# --- cards ---

wait_for "$AMUX todo list --json | check \"any(t['title'] == 'Write the docs'
    for t in d['items'])\" 2>/dev/null" "todo list does not return the TODO"
TODO_ID=$($AMUX todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"]][0])')
$AMUX todo show "$TODO_ID" --json | check "d['title'] == 'Write the docs' and
    d['project']['name'] == 'proj' and d['board']['column'] == 'todo' and
    d['sessions'] == []" || fail "todo show is wrong"
wait_for "$AMUX issue list --json | check \"[i['number'] for i in
    d['items']] == [7]\" 2>/dev/null" "issue list does not return #7"
$AMUX issue show 7 --project proj --json | check "d['title'] == 'Build the API'
    and d['board']['column'] == 'implementation' and d['ai'] is None" ||
	fail "issue show is wrong"
$AMUX pr list --project proj --json | check "[(p['number'], p['board']['column'],
    p['board']['status'], p['checks']['ci']) for p in d['items']] ==
    [(8, 'review', 'review_waiting', 'success')]" || fail "pr list is wrong"

# --- conversations ---

printf -- '- implement it\n' | $AMUX session start --project proj \
    --about issue:7 --message-stdin --json >"$DIR/start.json" ||
	fail "session start failed: $(cat "$DIR/start.json")"
check "d['id'].startswith('@') and d['ai']['state'] == 'working' and
    d['about']['kind'] == 'issue' and d['about']['number'] == 7 and
    d['agent'] == 'claude' and d['project']['name'] == 'proj'" \
    <"$DIR/start.json" || fail "session start returned the wrong session"
SID=$(python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])' \
    <"$DIR/start.json")
[ "$($AMUX display -p -t "$SID" '#{@card_kind} #{@card_id}')" = "issue 7" ] ||
	fail "the conversation is not on issue 7"
wait_for 'cat "$HOME"/args-* 2>/dev/null | grep -qx -- "- implement it"' \
    "Claude Code was not started with the message"
$AMUX issue show 7 --project proj --json | check "d['ai']['state'] ==
    'working' and [s['id'] for s in d['sessions']] == ['$SID']" ||
	fail "the issue does not show its new conversation at once"

$AMUX session list --json | check "[s['id'] for s in d['items']] == ['$SID']" ||
	fail "session list does not return the conversation"
$AMUX session show "$SID" --json | check "d['id'] == '$SID' and
    isinstance(d['screen'], str)" || fail "session show is wrong"

PID=$($AMUX display -p -t "$SID" '#{pane_pid}')
printf 'and test it\n' | $AMUX session send "$SID" --message-stdin --json |
    check "d['id'] == '$SID'" || fail "session send failed"
wait_for 'grep -q "and test it" "$HOME/in-$PID"' "the message was not typed"
$AMUX session stop "$SID" --json | check "d['id'] == '$SID'" ||
	fail "session stop failed"
wait_for 'grep -q "$(printf "\033")" "$HOME/in-$PID"' "stop did not press Escape"
$AMUX has-session -t "$SID" 2>/dev/null || fail "stop closed the conversation"
$AMUX session show "$SID" --json | check "d['ai'] is None" ||
	fail "the stopped conversation still shows an AI state"

# --- errors ---

$AMUX session show @999 --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing conversation does not exit 3"
check "d['error'] == 'session_not_found' and d['exitCode'] == 3" \
    <"$DIR/err.json" || fail "a missing conversation is not session_not_found"
$AMUX session start --project nope --about issue:7 --message-stdin --json \
    </dev/null >"$DIR/err.json"
rc=$?
[ $rc -eq 2 ] || [ $rc -eq 3 ] || fail "a bad session start did not fail"
check "d['error'] in ('missing_argument', 'project_not_found')" \
    <"$DIR/err.json" || fail "a bad session start has no error code"
$AMUX session bogus --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "an unknown action does not exit 2"
check "d['error'] == 'unknown_command'" <"$DIR/err.json" ||
	fail "an unknown action is not unknown_command"

# --- schedules ---

printf 'check the nightly build\n' | $AMUX schedule create --name nightly \
    --daily 08:00 --project proj --prompt-stdin --json |
    check "d['name'] == 'nightly' and d['enabled'] and
    d['projects'] == ['proj'] and d['trigger'] == {'daily': '08:00'}" ||
	fail "schedule create failed"
python3 -c '
import json, sys
s = [s for s in json.load(open(sys.argv[1]))["schedules"] if s["name"] == "nightly"]
assert s and s[0]["prompt"] == "check the nightly build", s
' "$HOME/.config/amux/schedules.json" || fail "schedule create did not save it"
$AMUX schedule list --json | check "'nightly' in [s['name'] for s in
    d['items']]" || fail "schedule list does not return it"
$AMUX schedule edit nightly --weekly "mon 09:00" --json |
    check "d['trigger'] == {'weekly': 'mon 09:00'} and
    d['prompt'] == 'check the nightly build'" || fail "schedule edit failed"
$AMUX schedule disable nightly --json | check "d['enabled'] is False" ||
	fail "schedule disable failed"
$AMUX schedule show nightly --json | check "d['enabled'] is False and
    d['trigger'] == {'weekly': 'mon 09:00'}" ||
	fail "schedule show does not see the edits"
$AMUX schedule enable nightly --json | check "d['enabled'] is True" ||
	fail "schedule enable failed"
$AMUX schedule edit nightly --rename weekly --json | check "d['name'] ==
    'weekly'" || fail "schedule edit --rename failed"
$AMUX schedule edit weekly --rename nightly >/dev/null || fail "rename back failed"
$AMUX schedule show nope --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing schedule does not exit 3"

# --- MCP ---

PATH=$(dirname "$TEST_TMUX"):$PATH
cat >"$DIR/mcp.in" <<'EOF'
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"project_list","arguments":{}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"session_send","arguments":{"id":"@999","message":"hi"}}}
{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"schedule_edit","arguments":{"name":"nightly","rename":"daily"}}}
EOF
$AMUX mcp <"$DIR/mcp.in" >"$DIR/mcp.out" || fail "amux mcp failed"
python3 - "$DIR/mcp.out" <<'EOF' || fail "amux mcp answered wrongly: $(cat "$DIR/mcp.out")"
import json, sys
r = {m["id"]: m for m in map(json.loads, open(sys.argv[1])) if "id" in m}
assert set(r) == {1, 2, 3, 4, 5}, r
assert r[1]["result"]["serverInfo"]["name"] == "amux"
tools = {t["name"]: t for t in r[2]["result"]["tools"]}
assert {"session_start", "session_send", "session_stop", "project_list",
        "schedule_edit", "todo_list"} <= set(tools)
assert "message" in tools["session_start"]["inputSchema"]["properties"]
assert "message" in tools["session_start"]["inputSchema"]["required"]
out = json.loads(r[3]["result"]["content"][0]["text"])
assert [p["name"] for p in out["items"]] == ["proj"], out
assert not r[3]["result"].get("isError")
assert r[4]["result"]["isError"] is True
assert "session_not_found" in r[4]["result"]["content"][0]["text"]
assert {"name", "rename"} <= set(tools["schedule_edit"]["inputSchema"]["properties"])
assert json.loads(r[5]["result"]["content"][0]["text"])["name"] == "daily", r[5]
EOF

exit 0
