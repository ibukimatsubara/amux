#!/bin/sh

# The amux server hands its projects to amux-github, shows the GitHub cards in
# the 実装, レビュー and 承認済み columns with the banner above them, and m on a
# card opens a dialog whose action is sent to amux-github. A fake
# amux-github stands in for the real one.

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
mkdir -p "$HOME/.config/amux" "$HOME/proj"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lgh-inner -f/dev/null"
OUTER="$TEST_TMUX -Lgh-outer -f/dev/null"
TODO_PID=
FAKE_PID=

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- requests ---" >&2
	cat "$DIR/requests" >&2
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

# Every subscriber gets the cards in $DIR/event.json, again whenever the file
# changes. Requests are appended to $DIR/requests.
cards()
{
	cat >"$DIR/event.json.new" <<EOF
{"event":"cards","project":"1","banner":$1,"cards":[
{"number":3,"kind":"issue","title":"Add login","column":"implementation","issues":[],"pending":null,"failed":null,"state":"todo"},
{"number":10,"kind":"pr","title":"Fix crash","column":"review","issues":[4],"pending":null,"failed":null,"state":"fix_waiting"},
{"number":11,"kind":"pr","title":"Ship it","column":"approved","issues":[],"pending":$2,"failed":$3,"state":"merge_waiting"}]}
EOF
	mv "$DIR/event.json.new" "$DIR/event.json"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path, event, log = sys.argv[1:4]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        with open(log, "ab") as l:
            l.write(line)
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

cards null null null
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" \
	"$DIR/requests" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"
$TEST_AMUX_TODO add 1 "local todo" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 14 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 14 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

wait_for 'grep "\"set_projects\"" "$DIR/requests" |
	grep -q "\"id\":\"1\",\"dir\":\"$HOME/proj\""' \
	"amux did not hand the project to amux-github"

wait_for 'screen | grep -q "Ship it"' "GitHub cards are not shown"
screen | python3 -c '
import sys
lines = sys.stdin.read().splitlines()
head = next(l for l in lines if "TODO" in l and "実装" in l)
# Only the board counts: cut each line where the agent pane starts.
cut = head.rfind("\u2502")
lines = [l[:cut] for l in lines]
head = head[:cut]
cols = [head.index(h) for h in ("TODO", "実装", "レビュー", "承認済み")]
def col(text):
    for l in lines:
        if text in l:
            i = l.index(text)
            return sum(1 for c in cols if c <= i) - 1
    sys.exit("not on screen: " + text)
want = {"local todo": 0, "Add login": 1, "Fix crash": 2, "Ship it": 3}
for text, c in want.items():
    if col(text) != c:
        sys.exit("%s is in column %d, not %d" % (text, col(text), c))
' || fail "cards are not in their columns"
screen | grep -q "?修正待ち" || fail "the task state is not shown"
screen | grep -q "$(printf '\357\220\207')10" || fail "the PR number is not shown"

cards '"GitHub に届きません（オフライン）・最終 14:32"' null null
wait_for 'screen | grep -q "GitHub に届きません"' "the banner is not shown"
cards null null null
wait_for '! screen | grep -q "GitHub に届きません"' "the banner does not go away"

# Select the 承認済み column and open the menu on "Ship it".
keys l l l
$OUTER capture-pane -ept outer | python3 -c '
import re, sys
line = sys.stdin.read()
sys.exit(0 if re.search("\x1b\\[(?:[0-9;]*;)?(?:4[0-7]|10[0-7]|48;[25];[0-9;]+)m(?:\x1b\\[38;[25];[0-9;]*m)*\uf407(?:\x1b\\[38;[25];[0-9;]*m)*11 ", line) else 1)
' || fail "the selected GitHub card is not highlighted"
# From the new conversation row: shell, Approve, マージ.
keys m
wait_for 'screen | grep -q "マージ"' "m does not open the action dialog"
screen | grep -q "(m)" && fail "the dialog shows keys for its rows"
keys j j j Enter
wait_for 'grep "\"action\"" "$DIR/requests" | grep "\"number\":11" |
	grep -q "\"action\":\"merge\""' "the merge choice did not reach amux-github"
grep "\"action\"" "$DIR/requests" | grep -q '"project":"1"' ||
	fail "the action does not name the project"

cards null '"merge"' null
wait_for 'screen | grep -q "マージ中"' "pending is not shown"
cards null null '"Pull request is not mergeable"'
wait_for 'screen | grep -q "!マージ失敗"' "failure is not shown"

exit 0
