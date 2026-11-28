#!/bin/sh

# A card moved to あとで判断 from the m dialog goes under the other cards of its
# column, under one heading that cannot be selected; the order inside each part
# stays the usual one. The move is kept by amux-todo across its restart and a
# new push from GitHub, and 通常の一覧へ戻す puts the card back in its place.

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
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ldefer-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldefer-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: each one records where it runs and what it is
# typed, by its own pid.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
pwd -P >"$HOME/cwd-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- windows ---" >&2
	$INNER list-windows -t proj -F '#{window_index} #{window_active} #{@card_kind} #{@card_id} #{pane_pid}' >&2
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

# What the right side shows: the active pane of the project session.
right()
{
	$INNER capture-pane -p -t proj
}

current()
{
	$INNER display -p -t proj "$1"
}

windows()
{
	$INNER list-windows -t proj -F x | wc -l
}

# The card the window on the right belongs to, as "kind id".
shown()
{
	current '#{@card_kind} #{@card_id}'
}

typed()
{
	pid=$(current '#{pane_pid}')
	grep -q "$1" "$HOME/in-$pid" 2>/dev/null
}

cards()
{
	printf '{"event":"cards","project":"1","banner":null,"cards":[%s]}\n' \
	    "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

issue()
{
	printf '{"number":%s,"kind":"issue","title":"%s","column":"implementation","issues":[],"pending":null,"failed":null}' \
	    "$1" "$2"
}

pr()
{
	printf '{"number":%s,"kind":"pr","title":"%s","column":"%s","issues":[%s],"pending":null,"failed":null}' \
	    "$1" "$2" "$3" "$4"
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

cards ""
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
$TEST_AMUX_TODO set "$C" doing >/dev/null || fail "set failed"
$TEST_AMUX_TODO set "$D" done >/dev/null || fail "set failed"

# The board, without the right side.
board()
{
	screen | sed 's/│[^│]*$//'
}

# The TODO titles and the heading from top to bottom.
order()
{
	board | grep -oE 'alpha|beta|gamma|delta|あとで判断' | paste -sd' ' -
}

# The last row of the m dialog: あとで判断へ移動 or 通常の一覧へ戻す.
last_row()
{
	row=$1
	keys m
	wait_for 'screen | grep -q "$row"' "m does not offer $row"
	keys Up Enter
}

wait_for '[ "$(order)" = "gamma beta alpha delta" ]' \
	"the usual order is not shown: $(order)"

# gamma, 作業中 on top, goes under all the others, 完了 delta too.
last_row "あとで判断へ移動"
wait_for '[ "$(order)" = "beta alpha delta あとで判断 gamma" ]' \
	"gamma did not go under the heading: $(order)"
board | grep -q '─ あとで判断 ─' || fail "the heading has no rules on its sides"

# The heading is not a row: from the top, j j j lands on gamma.
keys k k k k
keys j j j
wait_for 'right | grep -q gamma' "j j j did not select gamma"

# Inside あとで判断 the usual order holds: 作業中 gamma above 未着手 alpha.
keys k k
wait_for 'right | grep -q alpha' "k k did not select alpha"
last_row "あとで判断へ移動"
wait_for '[ "$(order)" = "beta delta あとで判断 gamma alpha" ]' \
	"あとで判断 is not in the usual order: $(order)"

# A status change does not take a card out of あとで判断.
$TEST_AMUX_TODO set "$A" doing >/dev/null || fail "set failed"
sleep 0.3
[ "$(order)" = "beta delta あとで判断 gamma alpha" ] ||
	fail "作業中 took alpha out of あとで判断: $(order)"

# amux-todo keeps it across its restart.
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
$TEST_AMUX_TODO serve &
TODO_PID=$!
sleep 1.5
wait_for '[ "$(order)" = "beta delta あとで判断 gamma alpha" ]' \
	"あとで判断 was lost when amux-todo restarted: $(order)"

# 通常の一覧へ戻す puts a card back in its usual place, and no heading is
# left once both are back.
keys k k k k
keys j j
wait_for 'right | grep -q gamma' "j j did not select gamma"
last_row "通常の一覧へ戻す"
wait_for '[ "$(order)" = "gamma beta delta あとで判断 alpha" ]' \
	"gamma did not come back: $(order)"
keys k k k k
keys j j j
wait_for 'right | grep -q alpha' "j j j did not select alpha"
last_row "通常の一覧へ戻す"
wait_for '[ "$(order)" = "gamma alpha beta delta" ]' \
	"alpha did not come back in its place, or the heading is left: $(order)"

# An Issue: the larger number on top as usual, until it is moved.
issues()
{
	board | grep -oE 'first issue|second issue|あとで判断' | paste -sd' ' -
}
cards "$(issue 10 "first issue"),$(issue 11 "second issue")"
wait_for '[ "$(issues)" = "second issue first issue" ]' \
	"the Issues are not shown: $(issues)"
keys l k k
wait_for 'right | grep -q "second issue"' "l did not select the second Issue"
last_row "あとで判断へ移動"
wait_for '[ "$(issues)" = "first issue あとで判断 second issue" ]' \
	"the Issue did not go under the heading: $(issues)"

# A new push from GitHub keeps it.
cards "$(issue 10 "first issue"),$(issue 11 "second issue"),$(issue 12 "third issue")"
wait_for 'board | grep -q "third issue"' "the new push is not shown"
[ "$(issues)" = "first issue あとで判断 second issue" ] ||
	fail "a new push from GitHub took the Issue out of あとで判断: $(issues)"

# Scrolled to the bottom, where every card shown is under あとで判断, the
# heading is still on top of them.
defer_todo()
{
	python3 - "$SOCKET" "$1" <<'PY'
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall((json.dumps({"op": "set_deferred", "kind": "todo", "project_id": 1,
    "number": int(sys.argv[2]), "deferred": True}) + "\n").encode())
s.recv(4096)
PY
}
for n in 01 02 03 04 05 06 07 08 09 10 11 12 13 14; do
	defer_todo "$(add "pad$n")" || fail "set_deferred failed"
done
wait_for 'board | grep -q pad14' "the padding TODOs are not shown"
keys h
keys j j j j j j j j j j j j j j j j j j j j
wait_for 'board | grep -q pad01' "j did not scroll to the bottom"
board | grep -q alpha && fail "the board is not scrolled past the other cards"
board | grep -q '─ あとで判断 ─' ||
	fail "the heading is gone when the list is scrolled into あとで判断"

exit 0
