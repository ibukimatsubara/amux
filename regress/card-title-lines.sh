#!/bin/sh

# The settings screen sets how many lines a card's title takes on the board
# (#103): 表示's カードのタイトルの行数 goes 1行, 2行, 3行 and back on Enter and
# is saved to settings.json as card_title_lines. A TODO, Issue or PR title
# wraps onto that many lines by cell width, full-width text too, and is cut on
# the last one; the card's other lines move down. The default is 1行, and the
# value is kept across a restart.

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

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj"
printf '{"language":"ja","card_icons":"none"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lctl-inner -f/dev/null"
OUTER="$TEST_TMUX -Lctl-outer -f/dev/null"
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

screen()
{
	$OUTER capture-pane -pt outer
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

# The board without the card pane on its right.
cards()
{
	screen | sed 's/│[^│]*$//'
}

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
}

# The line $2 lines below the first line with $1.
below()
{
	cards | awk -v want="$1" -v n="$2" '
		found == 0 && index($0, want) { found = NR }
		found && NR == found + n { print; exit }'
}

jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
}

start()
{
	$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 30 \
		"exec sleep 100" || exit 1
	$INNER set -t proj @project_id 1 || exit 1
	$INNER set -g status-interval 0 || exit 1
	$OUTER new-session -d -s outer -x 160 -y 30 "$INNER attach -t proj" ||
		exit 1
	$OUTER set -g status off || exit 1
	wait_for 'screen | grep -q "#3"' "the Issue card is not shown"
	wait_for 'screen | grep -q -- "- aaaaaaaaaa"' "the TODO card is not shown"
	keys C-]
	wait_for 'screen | grep -q "^ board "' "C-] does not go to the board"
}

cat >"$DIR/event.json" <<'EOF'
{"event":"cards","project":"1","banner":null,"cards":[{"number":3,"kind":"issue","title":"AAAAAAAAAA BBBBBBBBBB CCCCCCCCCC DDDDDDDDDD EEEEEEEEEE FFFFFFFFFF GGGGGGGGGG","column":"implementation","issues":[],"pending":null,"failed":null,"labels":[],"assignees":["alice"],"reviewers":[],"ci":null,"conflict":null,"state":"todo"},{"number":4,"kind":"pr","title":"あいうえおかきくけこさしすせそたちつて終なにぬねのはひふへほまみむめもやゆよらりるれろ","column":"approved","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"merge_waiting"}]}
EOF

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
$TEST_AMUX_TODO add 1 \
	"aaaaaaaaaa bbbbbbbbbb cccccccccc dddddddddd eeeeeeeeee ffffffffff gggggggggg" \
	>/dev/null || fail "add failed"

start

# 1行 by default: the titles are cut on their first line.
cards | grep -q "dddddddddd" && fail "the TODO title wraps by default"
cards | grep -q "DDDDDDDDDD" && fail "the Issue title wraps by default"
below "#3" 2 | grep -q "未着手" || fail "the Issue's state is not under a 1-line title"
# 終 is the 20th of the PR's full-width title: past its first line, on its
# second, as each takes two cells.
cards | grep -q "終" && fail "the full-width PR title wraps by default"

keys ,
wait_for 'screen | grep -q "カードのタイトルの行数"' "表示 has no card title lines row"
screen | grep "カードのタイトルの行数" | grep -q "1行" ||
	fail "the card title lines row does not show 1行 by default"

# 2行: the titles take two lines and the Issue's state moves down one.
keys l j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_title_lines\")")" = 2 ]' \
	"Enter did not save card_title_lines 2"
wait_for 'screen | grep "カードのタイトルの行数" | grep -q "2行"' \
	"the card title lines row does not show 2行"
keys Escape
wait_for 'board' "Escape does not go back to the board"
wait_for 'cards | grep -q "dddddddddd"' "the TODO title is not on two lines"
cards | grep -q "DDDDDDDDDD" || fail "the Issue title is not on two lines"
cards | grep -q "ffffffffff" && fail "the TODO title takes more than two lines"
cards | grep -q "FFFFFFFFFF" && fail "the Issue title takes more than two lines"
below "#3" 3 | grep -q "未着手" || fail "the Issue's state is not under a 2-line title"
cards | grep -q "終" || fail "the full-width PR title is not on two lines"

# 3行: three lines, cut on the last one.
keys , l j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_title_lines\")")" = 3 ]' \
	"Enter did not save card_title_lines 3"
keys Escape
wait_for 'board' "Escape does not go back to the board"
wait_for 'cards | grep -q "ffffffffff"' "the TODO title is not on three lines"
cards | grep -q "FFFFFFFFFF" || fail "the Issue title is not on three lines"
cards | grep -q "gggggggggg" && fail "the TODO title is not cut on its third line"
cards | grep -q "GGGGGGGGGG" && fail "the Issue title is not cut on its third line"
below "#3" 4 | grep -q "未着手" || fail "the Issue's state is not under a 3-line title"
below "#3" 5 | grep -q "@alice" || fail "the Issue's assignee is not under its state"

# After 3行 comes 1行 again.
keys , l j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_title_lines\")")" = 1 ]' \
	"Enter after 3行 did not go back to 1"
keys Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_title_lines\")")" = 2 ]' \
	"Enter did not save card_title_lines 2 again"

# The value is kept across a restart.
$OUTER kill-server 2>/dev/null
$INNER kill-server 2>/dev/null
kill "$TODO_PID" 2>/dev/null
wait "$TODO_PID" 2>/dev/null
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '$TEST_AMUX_TODO list 1 >/dev/null 2>&1' "amux-todo did not start again"
$TEST_AMUX_TODO list 1 2>/dev/null | grep -q aaaaaaaaaa ||
	$TEST_AMUX_TODO add 1 \
	"aaaaaaaaaa bbbbbbbbbb cccccccccc dddddddddd eeeeeeeeee ffffffffff gggggggggg" \
	>/dev/null || fail "add failed"
start
wait_for 'cards | grep -q "dddddddddd"' "2行 was not kept across a restart"
cards | grep -q "DDDDDDDDDD" || fail "2行 was not kept for the Issue across a restart"

exit 0
