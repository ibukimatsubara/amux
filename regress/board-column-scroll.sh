#!/bin/sh

# Each column of the board scrolls on its own: moving down a long column does
# not move the cards of the other columns, and a column keeps where it was
# scrolled to when the cursor comes back to it.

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
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lcolscroll-inner -f/dev/null"
OUTER="$TEST_TMUX -Lcolscroll-outer -f/dev/null"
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

# The board, without the right side.
board()
{
	$OUTER capture-pane -pt outer | sed 's/│[^│]*$//'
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

# Issues iss01 to iss14 in 実装, the larger number on top.
python3 - "$DIR/event.json" <<'EOF'
import json, sys
cards = [{"number": n, "kind": "issue", "title": "iss%02d" % n,
    "column": "implementation", "issues": [], "pending": None,
    "failed": None} for n in range(1, 15)]
open(sys.argv[1], "w").write(json.dumps({"event": "cards", "project": "1",
    "banner": None, "cards": cards}))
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

# TODOs pad01 to pad30, the newest on top.
n=1
while [ "$n" -le 30 ]; do
	$TEST_AMUX_TODO add 1 "$(printf 'pad%02d' "$n")" >/dev/null ||
		fail "add failed"
	n=$((n + 1))
done
wait_for 'board | grep -q pad30 && board | grep -q iss14' \
	"the cards are not shown"

# Down to the bottom of 実装: the TODO column stays at its top.
keys l
keys j j j j j j j j j j j j j j
wait_for 'board | grep -q iss01' "j did not scroll 実装 to the bottom"
board | grep -q iss14 && fail "実装 is not scrolled"
board | grep -q pad30 || fail "scrolling 実装 moved the TODO column"

# Down the TODO column: 実装 stays where it was scrolled to.
keys h
keys j j j j j j j j j j j j j j j j j j j j j j j j j j j j j
wait_for 'board | grep -q pad01' "j did not scroll the TODO column down"
board | grep -q pad30 && fail "the TODO column is not scrolled"
board | grep -q iss01 || fail "scrolling the TODO column moved 実装"
board | grep -q iss14 && fail "scrolling the TODO column moved 実装 back up"

# Back to 実装: it is still scrolled to the bottom.
keys l
board | grep -q iss01 || fail "coming back to 実装 lost its scroll"
board | grep -q iss14 && fail "coming back to 実装 scrolled it to the top"

exit 0
