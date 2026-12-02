#!/bin/sh

# A TODO has an optional due date (#42). A person sets it from the m dialog
# (YYYY-MM-DD or M/D of this year, empty clears it), agents with
# "amux todo due" or "amux todo add --due", and MCP with the same commands.
# An Issue takes its due date from a "期日: YYYY-MM-DD" or "Due: YYYY-MM-DD"
# line of its body, which amux-github sends as "due". The board shows the date
# at the right end of a TODO's first line and of an Issue's number line, in
# the error colour when it is past. 設定 → 表示 → 日付 picks 月/日, 相対 or
# YYYY-MM-DD, saved as date_format.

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
mkdir -p "$CONF" "$HOME/proj"
printf '{"language":"ja","card_icons":"none"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ldue-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldue-outer -f/dev/null"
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

# The card line with $1 on it, only its own column, without trailing blanks.
line_of()
{
	board | awk -F'│' '{ for (i = 1; i <= NF; i++) print $i }' |
	    grep -F -- "$1" | head -1 | sed 's/ *$//'
}

# Whether the card line with $1 ends with $2 at the right edge of its column.
ends()
{
	line_of "$1" | grep -q -- "$2\$"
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

jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
}

# The date $1 days from today, formatted with strftime's $2.
day()
{
	python3 -c 'import datetime, sys
d = datetime.date.today() + datetime.timedelta(days=int(sys.argv[1]))
print(d.strftime(sys.argv[2]))' "$1" "$2"
}
PAST=$(day -2 %Y-%m-%d)
PAST_MD=$(day -2 %m/%d)
SOON=$(day 3 %Y-%m-%d)
SOON_MD=$(day 3 %m/%d)
YEAR=$(day 0 %Y)
NEXT_YEAR=$((YEAR + 1))

# The SGR escape just before the first $1 on the screen, to compare colours.
colour_of()
{
	$OUTER capture-pane -pe -t outer | python3 -c '
import re, sys
text = sys.stdin.read()
i = text.find(sys.argv[1])
if i < 0:
    sys.exit(1)
codes = re.findall(r"\x1b\[[0-9;]*m", text[:i])
print(codes[-1] if codes else "")' "$1"
}

cat >"$DIR/event.json" <<EOF
{"event":"cards","project":"1","banner":null,"cards":[{"number":3,"kind":"issue","title":"due issue","column":"implementation","issues":[],"pending":null,"failed":null,"labels":["bug"],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo","due":"$SOON"},{"number":4,"kind":"issue","title":"plain issue","column":"implementation","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo","due":null},{"number":5,"kind":"issue","title":"next year issue","column":"implementation","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo","due":"$NEXT_YEAR-01-10"}]}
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
wait_for 'screen | grep -q "#3"' "the Issue cards are not shown"

$TEST_AMUX_TODO add 1 alpha >/dev/null || fail "add failed"
$TEST_AMUX_TODO add 1 beta >/dev/null || fail "add failed"
wait_for 'board | grep -q -- "- beta"' "the TODO cards are not shown"
todo_id()
{
	$INNER todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"] if t["title"] == sys.argv[1]][0])' "$1"
}
A=$(todo_id alpha)
B=$(todo_id beta)

# --- Issues: the date from amux-github, at the right end of the number line ---

wait_for 'ends "#3" "$SOON_MD"' \
	"#3 does not end with its due date $SOON_MD: $(line_of "#3")"
line_of "#3" | grep -q "bug" || fail "#3 lost its label"
line_of "#4" | grep -q "[0-9]/[0-9]" && fail "#4 shows a date it does not have"
ends "#5" "$NEXT_YEAR/01/10" ||
	fail "a date in another year does not show the year: $(line_of "#5")"

# --- the CLI ---

$INNER todo due "$A" "$PAST" --json | check "d['due'] == '$PAST'" ||
	fail "todo due did not return the date"
wait_for 'ends "alpha" "$PAST_MD"' \
	"alpha does not end with its due date $PAST_MD"
line_of "beta" | grep -q "[0-9]/[0-9]" && fail "beta shows a date it does not have"
$INNER todo show "$A" --json | check "d['due'] == '$PAST'" ||
	fail "todo show has no due"
$INNER todo list --json | check "{t['title']: t['due'] for t in d['items']}
    == {'alpha': '$PAST', 'beta': None}" || fail "todo list has no due"

# Past is in the error colour, a later date is not.
[ "$(colour_of "$PAST_MD")" != "$(colour_of "$SOON_MD")" ] ||
	fail "a past date is in the same colour as a later one"

$INNER todo due "$A" 2026-02-30 --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "a date that does not exist does not exit 2"
check "d['error'] == 'invalid_argument'" <"$DIR/err.json" ||
	fail "a date that does not exist is not invalid_argument"
$INNER todo due 999999 "$PAST" --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing TODO does not exit 3"
check "d['error'] == 'todo_not_found'" <"$DIR/err.json" ||
	fail "a missing TODO is not todo_not_found"
$INNER todo due "$A" --clear --json | check "d['due'] is None" ||
	fail "todo due --clear did not clear it"
wait_for '! line_of "alpha" | grep -q "$PAST_MD"' "the cleared date is still shown"

$INNER todo add gamma --project proj --due "$SOON" --json >/dev/null ||
	fail "todo add --due failed"
wait_for 'ends "gamma" "$SOON_MD"' \
	"todo add --due does not show the date"
$INNER todo add delta --project proj --due nope --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "todo add with a bad --due does not exit 2"
sleep 0.3
board | grep -q delta && fail "todo add with a bad --due still added it"

# --- a person: m on the TODO, 期日を設定, then a date ---

keys C-]
wait_for 'screen | grep -q "^ board "' "C-] does not go to the board"
# alpha is selected first; beta is under it.
keys j
keys m
wait_for 'screen | grep -q "期日を設定"' "m does not offer 期日を設定"
keys Up Up Enter
wait_for 'screen | grep -q "期日"' "期日を設定 does not ask for the date"
keys 12/24 Enter
wait_for '$INNER todo show "$B" --json | check "d[\"due\"] == \"$YEAR-12-24\""' \
	"M/D was not set as a date of this year"
wait_for 'ends "beta" "12/24"' "beta does not show 12/24"
keys m
wait_for 'screen | grep -q "期日を設定"' "m does not offer 期日を設定 again"
keys Up Up Enter
wait_for 'screen | grep -q "$YEAR-12-24"' "the prompt does not start with the date"
# A month past what an int holds must not wrap around into 12.
keys C-u 4294967308/24 Enter
sleep 0.3
$INNER todo show "$B" --json | check "d['due'] == '$YEAR-12-24'" ||
	fail "a month that wraps around changed the date"
keys C-c
keys m
wait_for 'screen | grep -q "期日を設定"' "m does not offer 期日を設定 a third time"
keys Up Up Enter
wait_for 'screen | grep -q "$YEAR-12-24"' "the prompt does not open again"
keys C-u Enter
wait_for '$INNER todo show "$B" --json | check "d[\"due\"] is None"' \
	"an empty date did not clear it"

# --- MCP ---

PATH=$(dirname "$TEST_TMUX"):$PATH
cat >"$DIR/mcp.in" <<EOF
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"todo_due","arguments":{"id":"$A","date":"$SOON"}}}
EOF
env -u AMUX -u TMUX $INNER mcp <"$DIR/mcp.in" >"$DIR/mcp.out" || fail "amux mcp failed"
python3 - "$DIR/mcp.out" "$SOON" <<'EOF' || fail "amux mcp answered wrongly: $(cat "$DIR/mcp.out")"
import json, sys
r = {m["id"]: m for m in map(json.loads, open(sys.argv[1])) if "id" in m}
tools = {t["name"]: t for t in r[2]["result"]["tools"]}
assert {"id", "date", "clear"} <= set(tools["todo_due"]["inputSchema"]["properties"]), tools["todo_due"]
assert "due" in tools["todo_add"]["inputSchema"]["properties"], tools["todo_add"]
assert not r[3]["result"].get("isError"), r[3]
assert json.loads(r[3]["result"]["content"][0]["text"])["due"] == sys.argv[2], r[3]
EOF
wait_for 'ends "alpha" "$SOON_MD"' "the date set over MCP is not shown"

# --- 設定 → 表示 → 日付 ---

keys ,
wait_for 'screen | grep -q "日付"' "表示 has no 日付 row"
screen | grep "日付" | grep -q "月/日" || fail "日付 is not 月/日 by default"
keys l j j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"date_format\")")" = relative ]' \
	"Enter did not save date_format relative"
keys Escape
wait_for 'ends "#3" "あと3日"' "相対 does not show あと3日"
$INNER todo due "$A" "$PAST" >/dev/null || fail "todo due failed"
wait_for 'ends "alpha" "2日超過"' "相対 does not show 2日超過"

keys , l j j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"date_format\")")" = iso ]' \
	"Enter did not save date_format iso"
keys Escape
wait_for 'ends "#3" "$SOON"' "YYYY-MM-DD is not shown"

keys , l j j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"date_format\")")" = md ]' \
	"Enter after YYYY-MM-DD did not go back to md"
keys Escape
wait_for 'screen | grep -q " board "' "Escape did not leave the settings"

# --- a TODO title on two lines keeps every character with a due date ---

printf '{"language":"ja","card_icons":"none","card_title_lines":2}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
$INNER todo add abcdefghijklmnopqrstuvwxyz --project proj --due "$SOON" \
	--json >/dev/null || fail "todo add with a long title failed"
wait_for 'board | grep -q "rstuvwxyz"' \
	"a wrapped title lost the characters the due date made room for"

# --- a narrow column keeps the Issue number ---

$OUTER resize-window -t outer:0 -x 80 -y 30 || fail "resize-window failed"
wait_for 'ends "#3" "$SOON_MD" && line_of "#5" | grep -q "#5" &&
    ! line_of "#5" | grep -q "$NEXT_YEAR"' \
	"in a narrow column #3 does not keep its date or #5 its number: $(line_of "#5")"
# At 86 columns the Issue column has just room for "#5 2027/01/10".
$OUTER resize-window -t outer:0 -x 86 -y 30 || fail "resize-window failed"
wait_for 'ends "#5" "$NEXT_YEAR/01/10"' \
	"#5 and its date do not share a column they just fit: $(line_of "#5")"
$OUTER resize-window -t outer:0 -x 160 -y 30 || fail "resize-window back failed"
wait_for 'ends "#5" "$NEXT_YEAR/01/10"' "the column did not widen again"

# --- the home: a gathered TODO and Issue show their due ---

card_window()
{
	$INNER list-windows -t "$1" -F '#{window_id} #{@card_kind} #{@card_id}' |
		awk -v k="$2" -v i="$3" '$2 == k && $3 == i { print $1; exit }'
}
gather()
{
	win=$($INNER new-window -P -F '#{window_id}' -t proj "exec sleep 1000") ||
		fail "new-window failed"
	$INNER set -w -t "$win" @card_kind "$1" || fail "set @card_kind failed"
	$INNER set -w -t "$win" @card_id "$2" || fail "set @card_id failed"
	$INNER set -w -t "$win" @ai_state "$3" || fail "set @ai_state failed"
}
gather todo "$A" waiting
gather issue 3 replied
wait_for '[ -n "$(card_window proj todo $A)" ]' "no conversation for alpha"
keys "]"
wait_for 'screen | grep -q " home "' "] did not go to the home"
wait_for 'ends "alpha" "$PAST_MD"' \
	"the gathered TODO does not show its due: $(line_of alpha)"
wait_for 'ends "#3" "$SOON_MD"' \
	"the gathered Issue does not show its due: $(line_of "#3")"
# In a narrow home the project name gives way, not the Issue's number or date.
$OUTER resize-window -t outer:0 -x 80 -y 30 || fail "resize-window failed"
wait_for 'ends "#3" "$SOON_MD"' \
	"the gathered Issue loses its due in a narrow home: $(line_of "#3")"

exit 0
