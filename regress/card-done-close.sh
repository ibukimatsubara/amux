#!/bin/sh

# A card whose work is over closes its conversations once they are idle: a TODO
# set to done, an Issue or PR that left the board. A conversation that is
# working or waiting for an answer stays until it replies, one with text typed
# and not sent stays until the text is sent and answered, and one a terminal is
# in stays until the keys come back to the board. A conversation a schedule
# opens stays until it answers. A shell opened for a done TODO stays. A closed
# conversation is resumed from the done card's m dialog. A window linked into
# another project's board is closed only by its own project. A fake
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
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ldone-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldone-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: each one records its arguments and what it is
# typed, by its own pid. It asks for focus events, as Claude Code does.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\\n' "\$@" >"$HOME/args-\$\$"
printf '\\033[?1004h'
stty -echo -icanon -isig min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
cat >"$DIR/bin/fakesh" <<EOF
#!/bin/sh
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
	$INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@ai_state} #{@card_draft} #{pane_pid}' >&2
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

dialog()
{
	screen | grep -q "新しい会話を始める"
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

pid()
{
	current '#{pane_pid}'
}

# The card the window on the right belongs to, as "kind id".
shown()
{
	current '#{@card_kind} #{@card_id}'
}

# Whether the window is still open.
open()
{
	$INNER list-windows -t proj -F '#{window_id}' | grep -q -x -- "$1"
}

# The window a process runs in.
win()
{
	$INNER list-windows -t proj -F '#{window_id} #{pane_pid}' |
	    awk -v p="$1" '$2 == p { print $1 }'
}

# The argument after the given one in a claude's arguments.
arg()
{
	sed -n "/^$2\$/{n;p;q;}" "$HOME/args-$1"
}

json()
{
	python3 -c 'import json,sys; print(json.load(sys.stdin)[sys.argv[1]])' "$1"
}

# Start a conversation for a card from the CLI, as an agent does: the window's
# id.
start()
{
	printf 'work on it\n' | $INNER session start --project proj --about "$1" \
	    --message-stdin --json | json id
}

cards()
{
	printf '{"event":"cards","project":"1","banner":null,"loaded":%s,"cards":[%s]}\n' \
	    "${2:-true}" "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

issue()
{
	printf '{"number":%s,"kind":"issue","title":"%s","column":"implementation","issues":[],"pending":null,"failed":null}' \
	    "$1" "$2"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path, event = sys.argv[1:3]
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
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 24 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g focus-events on || exit 1
$INNER set -g default-shell "$DIR/bin/fakesh" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 24 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
$OUTER set -g focus-events on || exit 1
wait_for 'board' "the board is not shown"

# A TODO set to done closes its conversation that has replied, even one a
# terminal went into and out of without typing.
ID=$($TEST_AMUX_TODO add 1 "first todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'right | grep -q "first todo"' "the TODO's details are not shown"
keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
A=$(pid)
wait_for '[ -f "$HOME/args-$A" ]' "claude did not start"
SA=$(arg "$A" --session-id)
[ -n "$SA" ] || fail "claude did not get a session id"
keys C-]
wait_for 'board' "C-] did not go back to the board"
printf '{"session_id":"%s","hook_event_name":"UserPromptSubmit","prompt":"片付ける"}' \
    "$SA" | $TEST_AMUX_TODO conversation-title 1 todo "$ID" >/dev/null ||
	fail "conversation-title failed"
WA=$(win "$A")
$INNER set -w -t "$WA" @ai_state replied || exit 1
sleep 0.2
open "$WA" || fail "a replied conversation closed before its TODO was done"
$TEST_AMUX_TODO set "$ID" done >/dev/null || fail "set done failed"
wait_for '! open "$WA"' "the replied conversation of a done TODO did not close"

# The done card's m dialog still lists the closed conversation and resumes it.
# While the keys are in it, it stays; when they come back, it closes again.
wait_for 'right | grep -q "first todo"' "the done TODO is not selected"
keys m
wait_for 'screen | grep -q "片付ける"' "the closed conversation is not listed on the done card"
keys j j Enter
wait_for '! dialog && [ "$(shown)" = "todo $ID" ]' "Enter did not resume the conversation"
R=$(pid)
wait_for '[ -f "$HOME/args-$R" ]' "the resumed claude did not start"
[ "$(arg "$R" --resume)" = "$SA" ] ||
	fail "the conversation was not resumed by its id: $(cat "$HOME/args-$R")"
WR=$(win "$R")
$INNER set -w -t "$WR" @ai_state replied || exit 1
sleep 0.3
open "$WR" || fail "the conversation the keys are in closed"
keys C-]
wait_for '! open "$WR"' "the resumed conversation did not close once the keys came back"

# A done TODO's conversation that is working or waiting stays until it
# replies. One with text typed or pasted and not sent stays; a new line in the
# text does not send it. Text sent keeps it until claude takes it and answers;
# C-c clears text not sent. Its shell stays.
ID2=$($TEST_AMUX_TODO add 1 "second todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'screen | grep -q "second todo"' "the second TODO is not shown"
W=$(start "todo:$ID2") || fail "starting the working conversation failed"
Q=$(start "todo:$ID2") || fail "starting the waiting conversation failed"
D=$(start "todo:$ID2") || fail "starting the typed conversation failed"
PA=$(start "todo:$ID2") || fail "starting the pasted conversation failed"
$INNER set -w -t "$Q" @ai_state waiting || exit 1
$INNER set -w -t "$D" @ai_state replied || exit 1
$INNER set -w -t "$PA" @ai_state replied || exit 1
$INNER send-keys -t "$D" -l "half" || exit 1
$INNER set-buffer -b pasted "pasted text" || exit 1
$INNER paste-buffer -b pasted -t "$PA" || exit 1
keys k k k
wait_for 'right | grep -q "second todo" || [ "$(shown)" = "todo $ID2" ]' \
	"the second TODO is not selected"
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not offer a shell"
keys j Enter
wait_for '! dialog && [ "$(current "#{@card_shell}")" = 1 ]' \
	"the shell row did not open a shell for the card"
S=$(current '#{window_id}')
keys -l "ls"
keys Enter
keys C-]
wait_for 'board' "C-] did not go back to the board from the shell"
$TEST_AMUX_TODO set "$ID2" done >/dev/null || fail "set done failed"
sleep 0.3
open "$W" || fail "the working conversation of a done TODO closed"
open "$Q" || fail "the waiting conversation of a done TODO closed"
open "$D" || fail "the conversation with text not sent closed"
open "$PA" || fail "the conversation with text pasted and not sent closed"
open "$S" || fail "the shell of a done TODO closed"
$INNER set -w -t "$W" @ai_state replied || exit 1
wait_for '! open "$W"' "the done TODO's conversation did not close when it replied"
# Keys answering the question are not text typed in the input.
$INNER send-keys -t "$Q" 1 Enter || exit 1
$INNER set -w -t "$Q" @ai_state replied || exit 1
wait_for '! open "$Q"' "the done TODO's conversation did not close after the answer"
$INNER send-keys -t "$D" S-Enter || exit 1
$INNER set -w -t "$D" @ai_state replied || exit 1
sleep 0.3
open "$D" || fail "a new line in the text closed the conversation"
$INNER send-keys -t "$D" Enter || exit 1
$TEST_AMUX_TODO add 1 "poke" >/dev/null || fail "add failed"
wait_for 'screen | grep -q "poke"' "the poke TODO is not shown"
sleep 0.3
open "$D" || fail "the conversation closed before claude took the text sent"
$INNER set -w -t "$D" @ai_state working || exit 1
$INNER set -w -t "$D" @ai_state replied || exit 1
wait_for '! open "$D"' "the conversation did not close after the text sent was answered"
$INNER send-keys -t "$PA" C-c || exit 1
$INNER set -w -t "$PA" @ai_state replied || exit 1
wait_for '! open "$PA"' "the conversation did not close after C-c cleared its text"
sleep 0.3
open "$S" || fail "the shell of a done TODO closed with its conversations"

# An Issue that leaves the board keeps its working conversation until it
# replies.
cards "$(issue 5 "Fix it")"
wait_for 'screen | grep -q "Fix it"' "the Issue card is not shown"
I=$(start "issue:5") || fail "starting the Issue's conversation failed"
cards ""
wait_for '! screen | grep -q "Fix it"' "the Issue is still on the board"
sleep 0.3
open "$I" || fail "the working conversation of a closed Issue closed"
$INNER set -w -t "$I" @ai_state replied || exit 1
wait_for '! open "$I"' "the closed Issue's conversation did not close when it replied"

# Until amux-github has the repo's data again, its cards are not known to have
# left the board: an idle conversation stays.
cards "$(issue 6 "Keep it")"
wait_for 'screen | grep -q "Keep it"' "the second Issue card is not shown"
K=$(start "issue:6") || fail "starting the second Issue's conversation failed"
$INNER set -w -t "$K" @ai_state replied || exit 1
cards "" false
sleep 0.3
$INNER set -w -t "$K" @ai_state replied || exit 1
$TEST_AMUX_TODO add 1 "third todo" >/dev/null || fail "add failed"
wait_for 'screen | grep -q "third todo"' "the third TODO is not shown"
sleep 0.3
open "$K" || fail "a conversation closed before amux-github had the repo's data"

# A window linked twice into its board closes once, and the server goes on.
ID6=$($TEST_AMUX_TODO add 1 "linked twice" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'screen | grep -q "linked twice"' "the TODO linked twice is not shown"
Y=$(start "todo:$ID6") || fail "starting the conversation linked twice failed"
$INNER set -w -t "$Y" @ai_state replied || exit 1
$INNER link-window -d -s "$Y" -t proj: || fail "link-window into the same board failed"
$TEST_AMUX_TODO set "$ID6" done >/dev/null || fail "set done failed"
wait_for '! open "$Y"' "the conversation linked twice did not close"
sleep 0.3
$INNER has-session -t proj || fail "the server stopped after closing a window linked twice"

# A window linked into another project's board is not closed there: there
# its TODO is not in the list, but it is not done in its own project.
mkdir -p "$HOME/proj2"
$INNER project add "$HOME/proj2" || fail "project add proj2 failed"
wait_for '$INNER has-session -t proj2 2>/dev/null' "no proj2 session"
$TEST_AMUX_TODO add 2 "other project" >/dev/null || fail "add to proj2 failed"
wait_for '$INNER todo list --project proj2 --json 2>/dev/null | grep -q "other project"' \
	"proj2's TODO did not arrive"
ID5=$($TEST_AMUX_TODO add 1 "linked elsewhere" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
X=$(start "todo:$ID5") || fail "starting the conversation linked elsewhere failed"
$INNER set -w -t "$X" @ai_state replied || exit 1
$INNER link-window -d -s "$X" -t proj2: || fail "link-window into proj2 failed"
$INNER set -w -t "$X" @ai_state replied || exit 1
sleep 0.3
open "$X" || fail "a conversation linked into another project's board closed"

# Text sent from the CLI, or pasted with a new line that sends it, keeps the
# conversation until claude takes it and answers, even when the TODO is done
# meanwhile.
ID8=$($TEST_AMUX_TODO add 1 "sent elsewhere" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
V=$(start "todo:$ID8") || fail "starting the CLI's conversation failed"
PB=$(start "todo:$ID8") || fail "starting the pasted conversation failed"
$INNER set -w -t "$V" @ai_state replied || exit 1
$INNER set -w -t "$PB" @ai_state replied || exit 1
printf 'and test it\n' | $INNER session send "$V" --message-stdin >/dev/null ||
	fail "session send failed"
printf 'one line\n' >"$DIR/line.txt"
$INNER load-buffer -b line "$DIR/line.txt" || exit 1
$INNER paste-buffer -b line -t "$PB" || exit 1
$TEST_AMUX_TODO set "$ID8" done >/dev/null || fail "set done failed"
sleep 0.3
open "$V" || fail "the conversation closed before claude took the text sent from the CLI"
open "$PB" || fail "the conversation closed before claude took the pasted text"
for w in "$V" "$PB"; do
	$INNER set -w -t "$w" @ai_state working || exit 1
	$INNER set -w -t "$w" @ai_state replied || exit 1
done
wait_for '! open "$V" && ! open "$PB"' \
	"the conversations did not close after the text sent was answered"

# A conversation a schedule opens on a done card stays until it answers.
cat >"$HOME/.config/amux/schedules.json" <<'EOF'
{"schedules": [
 {"name": "返答のあとに", "projects": ["proj"],
  "trigger": {"hook": "replied"}, "prompt": "after reply"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"
ID7=$($TEST_AMUX_TODO add 1 "scheduled" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
H=$(start "todo:$ID7") || fail "starting the scheduled TODO's conversation failed"
$TEST_AMUX_TODO set "$ID7" done >/dev/null || fail "set done failed"
sleep 0.3
open "$H" || fail "the working conversation of a done TODO closed"
$INNER set -w -t "$H" @ai_state replied || exit 1
wait_for 'grep -q -x "after reply" "$HOME"/args-* 2>/dev/null' \
	"the hook schedule did not start"
wait_for '! open "$H"' "the replied conversation of the done TODO did not close"
sleep 0.3
G=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id}' |
    awk -v id="$ID7" '$2 == "todo" && $3 == id { print $1 }')
[ -n "$G" ] ||
	fail "the conversation the schedule opened closed before it answered"
$INNER set -w -t "$G" @ai_state working || exit 1
$INNER set -w -t "$G" @ai_state replied || exit 1
wait_for '! open "$G"' "the schedule's conversation did not close when it answered"

exit 0
