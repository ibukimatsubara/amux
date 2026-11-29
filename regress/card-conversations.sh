#!/bin/sh

# A card can hold several conversations: m starts another Claude Code or opens
# a shell for it, and lists them to pick one. The right side shows the newest
# conversation, and Enter goes into it, ahead of a newer shell; with no
# conversation, both use the newest window. The card shows the AI state of its
# newest Claude Code. A card that leaves the board closes all of its
# conversations.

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
INNER="$TEST_TMUX -Lconv-inner -f/dev/null"
OUTER="$TEST_TMUX -Lconv-outer -f/dev/null"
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

$INNER new-session -d -s main -x 160 -y 16 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell "$DIR/bin/fakesh" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 16 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown"

ID=$($TEST_AMUX_TODO add 1 "first todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'right | grep -q "first todo"' "the TODO's details are not shown"

# The pid of the newest window of the TODO: its window index is the highest.
newest()
{
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{pane_pid}' |
	    awk -v id="$ID" '$2 == "todo" && $3 == id { p = $4 } END { print p }'
}

todo_windows()
{
	$INNER list-windows -t proj -F '#{@card_kind} #{@card_id}' |
	    grep -c "^todo $ID$"
}

# The first conversation, from Enter.
keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
A=$(current '#{pane_pid}')
keys -l "a-one"
wait_for 'typed a-one' "keys do not reach the first claude"
keys C-]

# m Enter starts another Claude Code for the same card and gives it the keys.
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not offer a new conversation on a TODO"
keys Enter
wait_for '[ "$(current "#{pane_pid}")" != "$A" ] && [ "$(shown)" = "todo $ID" ]' \
	"m Enter did not open a second conversation for the card"
B=$(current '#{pane_pid}')
wait_for '[ -f "$HOME/cwd-$B" ]' "the second claude did not start"
keys -l "b-one"
wait_for 'typed b-one' "keys do not reach the second claude"
keys C-]
[ "$(todo_windows)" -eq 2 ] || fail "the card does not have two conversations"

# Back on the board, the right side shows the newest conversation.
keys j k
wait_for '[ "$(current "#{pane_pid}")" = "$B" ]' "the right side does not show the newest conversation"

# The shell row, after the new conversation, opens a shell for the card in the
# project folder.
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not offer a shell"
keys j Enter
wait_for '[ "$(current "#{pane_pid}")" != "$B" ] && [ "$(shown)" = "todo $ID" ]' \
	"the shell row did not open a shell for the card"
S=$(current '#{pane_pid}')
wait_for '[ -f "$HOME/shcwd-$S" ]' "the shell did not start"
[ "$(cat "$HOME/shcwd-$S")" = "$PROJ" ] || fail "the shell is not in the project folder"
keys -l "sh-one"
wait_for 'typed sh-one' "keys do not reach the shell"
keys C-]
[ "$(todo_windows)" -eq 3 ] || fail "the card does not have three conversations"

# m lists the conversations newest first after the new conversation, other
# agents and shell rows; the last one is the first claude.
keys m
wait_for '[ "$(screen | grep -c "Claude Code")" -eq 2 ] && screen | grep -v "シェルを開く" | grep -q "シェル"' \
	"the conversations are not listed"
keys j j j j Enter
wait_for '[ "$(current "#{pane_pid}")" = "$A" ]' "the last row does not go into the first claude"
keys -l "a-two"
wait_for 'typed a-two' "keys do not reach the picked conversation"
keys C-]

# The card shows the AI state of its newest Claude Code, not the shell's.
win()
{
	$INNER list-windows -t proj -F '#{window_id} #{pane_pid}' |
	    awk -v p="$1" '$2 == p { print $1 }'
}
$INNER set -w -t "$(win "$A")" @ai_state replied || exit 1
$INNER set -w -t "$(win "$B")" @ai_state working || exit 1
wait_for 'screen | grep -A1 "first todo" | grep -q "作業中"' \
	"the card does not show the newest Claude Code's state"

# A conversation that ends closes; the card falls back to the next newest.
kill "$B"
wait_for '[ "$(todo_windows)" -eq 2 ]' "the ended conversation did not close"
wait_for 'screen | grep -A1 "first todo" | grep -q "返答済み"' \
	"the card does not fall back to the older Claude Code's state"

# An Issue with two conversations closes both when it leaves the board.
cards "$(issue 3 "Add login")"
wait_for 'screen | grep -q "Add login"' "the Issue card is not shown"
keys l Enter
wait_for '[ "$(shown)" = "issue 3" ]' "Enter did not open the Issue's window"
keys C-]
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not offer a new conversation on an Issue"
keys Enter
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_kind}" | grep -c issue)" -eq 2 ]' \
	"the Issue does not have two conversations"
keys C-]
cards ""
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_kind}" | grep -c issue)" -eq 0 ]' \
	"the Issue's conversations did not close when it left the board"
[ "$(todo_windows)" -eq 2 ] || fail "the TODO's conversations closed with the Issue"

# A PR folded with its Issue lists the Issue's conversation with its own.
cards "$(issue 6 "Linked issue")"
wait_for 'screen | grep -q "Linked issue"' "the Issue card is not shown"
keys h h h l
wait_for 'right | grep -q "Linked issue"' "the Issue card is not selected"
keys Enter
wait_for '[ "$(shown)" = "issue 6" ]' "Enter did not open the Issue's window"
keys C-]
cards "$(pr 7 "Linked pr" review "6")"
wait_for 'screen | grep -q "Linked pr"' "the PR card is not shown"
keys l
wait_for '[ "$(shown)" = "issue 6" ]' "the PR does not show its Issue's conversation"
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open on the PR"
keys Enter
wait_for '[ "$(shown)" = "pr 7" ]' "m Enter did not open a conversation for the PR"
keys C-]
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open on the PR again"
keys j j j Enter
wait_for '[ "$(shown)" = "issue 6" ]' \
	"the PR's conversations do not list its Issue's after its own"
keys C-]

exit 0
