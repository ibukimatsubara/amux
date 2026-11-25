#!/bin/sh

# m on the board turns the left side into the selected card's operation menu
# while the right side keeps showing its conversation. j and k pick a row, the
# right side follows the conversation rows, l and Enter go into one, the back
# keys come back to the same row and Escape goes back to the board.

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
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lops-inner -f/dev/null"
OUTER="$TEST_TMUX -Lops-outer -f/dev/null"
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
cat >"$DIR/bin/fakesh" <<EOF
#!/bin/sh
pwd -P >"$HOME/shcwd-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/fakesh"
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

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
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
path, event, requests = sys.argv[1:4]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                threading.Thread(target=push, args=(f,), daemon=True).start()
            else:
                with open(requests, "ab") as r:
                    r.write(line)
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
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
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" "$DIR/requests" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 16 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell "$DIR/bin/fakesh" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 16 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"

ID=$($TEST_AMUX_TODO add 1 "first todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'right | grep -q "first todo"' "the TODO's details are not shown"

# The text of every reversed run on the screen, one per line.
selected()
{
	$OUTER capture-pane -ept outer | python3 -c '
import re, sys
# The selected card has a background colour until it is reset.
on = "\x1b\\[(?:[0-9;]*;)?(?:4[0-7]|10[0-7]|48;[25];[0-9;]+)m"
off = "\x1b\\[(?:0|49)?m"
for m in re.finditer(on + "(.*?)(?:" + off + "|$)", sys.stdin.read(), re.M):
    print(re.sub("\x1b\\[[0-9;]*m", "", m.group(1)))
'
}
pid()
{
	current '#{pane_pid}'
}

keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
A=$(pid)
keys C-]
wait_for 'board' "C-] from a window entered from the board does not go back to the board"

keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the operation menu on the left"
screen | grep -q "シェルを開く" || fail "the operation menu has no shell row"
board && fail "the board is still shown with the operation menu"
[ "$(pid)" = "$A" ] || fail "the right side does not show the card's conversation"
screen | grep -q "会話を選ぶ" && fail "the menu still has the conversations submenu"

# n from the menu starts another conversation; the back keys come back to
# the menu.
keys n
wait_for '[ "$(pid)" != "$A" ] && [ "$(shown)" = "todo $ID" ]' \
	"n on the operation menu did not open a new conversation"
B=$(pid)
wait_for '[ -f "$HOME/cwd-$B" ]' "the second claude did not start"
keys -l "b-one"
wait_for 'typed b-one' "keys do not reach the new conversation"
keys C-]
wait_for 'screen | grep -q "新しい会話を始める"' "C-] did not come back to the operation menu"
[ "$(screen | grep -c "Claude Code")" -ge 2 ] ||
	fail "the menu does not list both conversations"

# Rows: new, the other agents, shell, then the conversations newest first.
# The right side follows the conversation rows.
keys k k k k k k k
selected | grep -q "新しい会話を始める" || fail "k k k k k k k did not select the first row"
keys j
selected | grep -q "Codex で始める" || fail "j did not select the first other agent's row"
keys j j j
selected | grep -q "シェルを開く" || fail "j did not select the shell row"
keys j
wait_for '[ "$(pid)" = "$B" ]' "the right side does not show the newest conversation's row"
selected | grep -q "Claude Code" || fail "the conversation row is not selected"
keys j
wait_for '[ "$(pid)" = "$A" ]' "the right side does not follow j to the older conversation"
keys k
wait_for '[ "$(pid)" = "$B" ]' "the right side does not follow k back"
keys j

# l goes into the selected conversation; keys reach it.
keys l
keys -l "a-one"
wait_for 'typed a-one' "l did not give the keys to the selected conversation"
[ "$(pid)" = "$A" ] || fail "l entered the wrong conversation"
screen | grep -q "新しい会話を始める" || fail "the menu is not shown while typing"

# A conversation started from outside the menu, as a schedule does, does
# not move the row off the conversation the keys came back from.
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec $DIR/bin/claude") ||
	fail "new-window failed"
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$ID" || exit 1
C=$($INNER display -p -t "$W" '#{pane_pid}')
wait_for '[ "$(screen | grep -c "Claude Code")" -eq 3 ]' "the new conversation is not listed"

# C-] comes back to the menu on the same row, which still shows A.
keys C-]
wait_for 'screen | grep -q "新しい会話を始める"' "C-] did not come back to the operation menu"
sleep 0.2
[ "$(pid)" = "$A" ] || fail "C-] did not come back to the same row"
keys -l "zz"
typed zz && fail "keys reach the conversation from the menu"

# Enter on a conversation row goes in too.
keys Enter
keys -l "a-two"
wait_for 'typed a-two' "Enter did not give the keys to the selected conversation"
keys C-]
wait_for 'screen | grep -q "新しい会話を始める"' "C-] did not come back to the operation menu"

# Escape goes back to the board with the same card, showing its newest
# conversation.
keys Escape
wait_for 'board' "Escape did not go back to the board"
wait_for '[ "$(pid)" = "$C" ]' "the board does not show the card's newest conversation"
screen | grep -q "新しい会話を始める" && fail "the menu is still shown on the board"
selected | grep -q "first todo" || fail "the same card is not selected on the board"

# Number keys still set a GitHub card's state from the menu.
cards "$(issue 3 "Add login")"
wait_for 'screen | grep -q "Add login"' "the Issue card is not shown"
keys l
wait_for 'right | grep -q "Add login"' "the Issue card is not selected"
keys m
wait_for 'screen | grep -q "GitHub に任せる"' "m does not show the states on a GitHub card"
screen | grep -q "マージ" || fail "the menu has no merge row"
keys 2
wait_for 'board' "a state from the menu did not go back to the board"
wait_for 'screen | grep -A1 "Add login" | grep -q "○実装中"' \
	"2 on the menu did not set 実装中"

# A card that leaves the board while its menu is open takes the menu with it;
# the menu never moves to the card that takes its place.
cards "$(pr 11 "First pr" approved ""),$(pr 12 "Second pr" approved "")"
wait_for 'screen | grep -q "Second pr"' "the PR cards are not shown"
keys l l
wait_for 'right | grep -q "First pr"' "the first PR is not selected"
keys m
wait_for 'screen | grep -q "GitHub に任せる"' "m does not open on the PR"
keys k k k k k k k k k k k k
selected | grep -q "マージ" || fail "the merge row is not selected"
cards "$(pr 12 "Second pr" approved "")"
wait_for '! screen | grep -q "First pr"' "the PR did not leave"
wait_for 'board' "the menu stays after its card left the board"
keys Enter C-]
sleep 0.3
grep -q '"action"' "$DIR/requests" && fail "Enter acted on another card: $(cat "$DIR/requests")"

exit 0
