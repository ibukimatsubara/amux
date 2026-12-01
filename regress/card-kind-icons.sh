#!/bin/sh

# A card's number on the board starts with a Nerd Font icon for its kind
# (#39): U+F407 for a PR, U+F41B for an Issue, so the two can be told apart.
# A PR's linked Issue numbers after it get no icon. 表示's カードのアイコン
# switches between Nerd Font and なし on Enter and is saved to settings.json as
# card_icons ("nerd" or "none"); なし shows the bare numbers as before. The
# default is Nerd Font, and the value is kept across a restart.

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
printf '{"language":"ja"}\n' >"$CONF/settings.json"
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
	keys C-]
	wait_for 'screen | grep -q "^ board "' "C-] does not go to the board"
}

PR_ICON=$(printf '\357\220\207')
ISSUE_ICON=$(printf '\357\220\233')

cat >"$DIR/event.json" <<'EOF'
{"event":"cards","project":"1","banner":null,"cards":[{"number":3,"kind":"issue","title":"issue three","column":"implementation","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo"},{"number":4,"kind":"pr","title":"pr four","column":"review","issues":[7],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"review_waiting"}]}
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
$TEST_AMUX_TODO add 1 "todo one" >/dev/null || fail "add failed"

start

# Nerd Font by default: each card's number starts with its kind's icon.
wait_for 'cards | grep -q "$ISSUE_ICON #3"' "the Issue card has no Issue icon"
cards | grep -q "$PR_ICON #4 #7" || fail "the PR card has no PR icon"
cards | grep -q "$PR_ICON #3" && fail "the Issue card has the PR icon"
cards | grep -q "$ISSUE_ICON #4" && fail "the PR card has the Issue icon"
cards | grep -q "#4 $ISSUE_ICON" && fail "the PR's linked Issue has an icon"

keys ,
wait_for 'screen | grep -q "カードのアイコン"' "表示 has no card icons row"
screen | grep "カードのアイコン" | grep -q "Nerd Font" ||
	fail "the card icons row does not show Nerd Font by default"

# なし: the bare numbers as before.
keys l j j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_icons\")")" = none ]' \
	"Enter did not save card_icons none"
wait_for 'screen | grep "カードのアイコン" | grep -q "なし"' \
	"the card icons row does not show なし"
keys Escape
wait_for 'board' "Escape does not go back to the board"
wait_for 'cards | grep -q "│#4 #7"' "the PR card's number is not shown under なし"
cards | grep -q "$PR_ICON" && fail "なし still shows the PR icon"
cards | grep -q "$ISSUE_ICON" && fail "なし still shows the Issue icon"

# The value is kept across a restart.
$OUTER kill-server 2>/dev/null
$INNER kill-server 2>/dev/null
kill "$TODO_PID" 2>/dev/null
wait "$TODO_PID" 2>/dev/null
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '$TEST_AMUX_TODO list 1 >/dev/null 2>&1' "amux-todo did not start again"
start
cards | grep -q "$ISSUE_ICON" && fail "なし was not kept across a restart"

# Enter goes back to Nerd Font.
keys , l j j j j j j j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"card_icons\")")" = nerd ]' \
	"Enter after なし did not save card_icons nerd"
keys Escape
wait_for 'cards | grep -q "$ISSUE_ICON #3"' "Nerd Font did not come back"

exit 0
