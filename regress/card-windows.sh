#!/bin/sh

# Every card on the board can have its own Claude Code window. Selecting a card
# shows its window on the right without giving it the keys, or the card's
# details when it has none. Enter opens Claude Code for a card in any column.
# A PR card reuses the window of its linked Issue. A card leaving the board
# closes its window, or once the keys come back to the board if they were in
# it, and once text typed in it is sent. A fake amux-github stands in for the
# real one.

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
INNER="$TEST_TMUX -Lcards-inner -f/dev/null"
OUTER="$TEST_TMUX -Lcards-outer -f/dev/null"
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

$INNER new-session -d -s main -x 160 -y 16 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
[ "$($INNER show -v -t proj @project_id)" = 1 ] || fail "proj is not project 1"

# The project session has no plain shell: its only window runs no process.
[ "$(windows)" -eq 1 ] || fail "a new project session has more than one window"
[ -z "$(current '#{pane_pid}')" ] || fail "the project session runs a shell"

$OUTER new-session -d -s outer -x 160 -y 16 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown"
wait_for 'right | grep -q "カードがありません"' \
	"an empty board does not say there are no cards"

# A TODO with no window: the right side shows its title and status.
# The newest is on top, so "second todo" is made first.
$TEST_AMUX_TODO add 1 "second todo" >/dev/null || fail "add failed"
ID=$($TEST_AMUX_TODO add 1 "first todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'right | grep -q "first todo"' "the TODO's details are not shown"
right | grep -q "未着手" || fail "the TODO's status is not shown"

# Enter opens Claude Code in the project folder and gives it the keys.
keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
pid=$(current '#{pane_pid}')
wait_for '[ -f "$HOME/cwd-$pid" ]' "claude did not start"
[ "$(cat "$HOME/cwd-$pid")" = "$PROJ" ] ||
	fail "claude runs in $(cat "$HOME/cwd-$pid"), not the project folder"
keys -l "hello"
wait_for 'typed hello' "keys do not reach claude after Enter"
keys C-]

# On the board, j and k switch the right side between the card's window and
# the details, and other keys do not reach the window.
keys j
wait_for 'right | grep -q "second todo"' "j did not show the second TODO"
[ -z "$(current '#{pane_pid}')" ] || fail "the details are not in the empty window"
keys k
wait_for '[ "$(shown)" = "todo $ID" ]' "k did not show the first TODO's window"
keys -l "xyz"
typed xyz && fail "keys on the board reached the window on the right"
[ "$(windows)" -eq 2 ] || fail "selecting cards opened windows"

# Issue and PR cards: details, then Enter opens Claude Code for them too.
cards "$(issue 3 "Add login"),$(issue 4 "Crash on start"),$(pr 11 "Ship it" approved "")"
wait_for 'screen | grep -q "Ship it"' "GitHub cards are not shown"
# The larger number is on top.
keys l
wait_for 'right | grep -q "Crash on start"' "the Issue's details are not shown"
right | grep -q "#4" || fail "the Issue's number is not shown"
right | grep -q "実装" || fail "the Issue's state is not shown"
keys j
wait_for 'right | grep -q "Add login"' "j did not select the second Issue"
keys Enter
wait_for '[ "$(shown)" = "issue 3" ]' "Enter did not open the Issue's window"
keys -l "issue-three"
wait_for 'typed issue-three' "keys do not reach the Issue's claude"
keys C-]
keys k Enter
wait_for '[ "$(shown)" = "issue 4" ]' "Enter did not open the second Issue's window"
keys C-]
keys l l
wait_for 'right | grep -q "Ship it"' "the PR's details are not shown"
keys Enter
wait_for '[ "$(shown)" = "pr 11" ]' "Enter did not open the PR's window"
keys C-]
[ "$(windows)" -eq 5 ] || fail "expected the details, a TODO, two Issues and a PR window"

# A PR linked to both Issues replaces their cards and keeps their windows; it
# shows and enters the window of the lower-numbered Issue.
cards "$(pr 10 "Fix crash" review "3,4"),$(pr 11 "Ship it" approved "")"
wait_for '! screen | grep -q "Add login"' "the linked Issues are still on the board"
sleep 0.2
[ "$(windows)" -eq 5 ] || fail "the linked Issues' windows were closed"
keys h
wait_for '[ "$(shown)" = "issue 3" ]' "the PR card does not show its Issue's window"
keys Enter
[ "$(shown)" = "issue 3" ] || fail "Enter on the PR did not enter its Issue's window"
[ "$(windows)" -eq 5 ] || fail "Enter on the PR opened another window"
keys -l "via-pr"
wait_for 'typed via-pr' "keys do not reach the Issue's claude from the PR"

# The PR leaves the board while its window has the keys: the window it is in
# stays until the keys come back, the others close now. Text typed in it and
# not sent keeps it after that too, until the text is sent and answered.
cards "$(pr 11 "Ship it" approved "")"
wait_for '[ "$(windows)" -eq 4 ]' "the other Issue's window did not close"
[ "$(shown)" = "issue 3" ] || fail "the window being typed in was closed"
TYPED=$(current '#{window_id}')
keys C-]
sleep 0.2
[ "$(windows)" -eq 4 ] || fail "the window with text not sent closed after C-]"
$INNER send-keys -t "$TYPED" Enter || exit 1
$INNER set -w -t "$TYPED" @ai_state working || exit 1
$INNER set -w -t "$TYPED" @ai_state replied || exit 1
wait_for '[ "$(windows)" -eq 3 ]' "the window did not close once its text was sent and answered"
$INNER list-windows -t proj -F '#{@card_kind} #{@card_id}' | grep -q "issue" &&
	fail "an Issue window is left"

# Before amux-github has the repo's data it sends no cards; that is not every
# card leaving the board, so no window closes.
printf '{"event":"cards","project":"1","banner":null,"loaded":false,"cards":[]}\n' \
    >"$DIR/event.json.new"
mv "$DIR/event.json.new" "$DIR/event.json"
sleep 0.3
[ "$(windows)" -eq 3 ] || fail "a window closed before amux-github had the repo's data"
cards "$(pr 11 "Ship it" approved "")"
sleep 0.2

# A merged PR closes its window at once.
cards ""
wait_for '[ "$(windows)" -eq 2 ]' "the PR's window did not close"
$INNER list-windows -t proj -F '#{@card_kind} #{@card_id}' |
	grep -q "todo $ID" || fail "the TODO's window was closed"

# Space shows the new status without waiting for amux-todo; the card moves up
# to 作業中 and the cursor goes with it.
keys h h
wait_for '[ "$(shown)" = "todo $ID" ]' "h did not go back to the TODO's window"
keys j
wait_for 'right | grep -q "second todo"' "j did not show the second TODO"
keys Space
wait_for 'screen | grep -q "○ second todo"' "Space did not update the card"
wait_for 'right | grep -q "second todo"' "the cursor did not follow the TODO to 作業中"

# While amux-todo is away, a GitHub update does not close a TODO's window.
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
TODO_PID=
cards "$(issue 7 "Later")"
wait_for 'screen | grep -q "Later"' "the new GitHub card is not shown"
sleep 0.2
$INNER list-windows -t proj -F '#{@card_kind} #{@card_id}' |
	grep -q "todo $ID" || fail "the TODO's window closed while amux-todo was away"
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for 'screen | grep -q "first todo"' "the TODOs did not come back"

# When Claude Code exits, the right side shows the selected card again.
# "first todo" is under "second todo" (作業中); j stays on it either way.
keys j Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not enter the TODO's window"
kill "$(current '#{pane_pid}')"
wait_for '[ -z "$(current '"'"'#{pane_pid}'"'"')" ]' \
	"the right side does not show the details after claude exited"
right | grep -q "first todo" || fail "the details are not the selected TODO's"

# A window opened by hand in the project is not a card's: it takes every key,
# the board's too, and stays when the cards change.
$INNER new-window -t proj "exec $DIR/bin/claude" || fail "new-window failed"
wait_for '[ -n "$(current '"'"'#{pane_pid}'"'"')" ]' "the window did not open"
MANUAL=$(current '#{window_id}')
keys -l "hjkl"
wait_for 'typed hjkl' "keys do not reach a window opened by hand"
cards "$(issue 7 "Later"),$(issue 8 "More")"
wait_for 'screen | grep -q "More"' "the new GitHub card is not shown"
sleep 0.2
[ "$(current '#{window_id}')" = "$MANUAL" ] ||
	fail "a card update switched away from the window opened by hand"
# C-] goes back to the board even with another terminal attached.
$OUTER new-session -d -s other -x 160 -y 16 "$INNER attach -r -t proj" ||
	exit 1
wait_for '[ "$($INNER list-clients -t proj | wc -l)" -eq 2 ]' \
	"the second terminal did not attach"
keys C-]
wait_for '[ "$(current '"'"'#{window_id}'"'"')" != "$MANUAL" ]' \
	"C-] did not go back to the board from the window opened by hand"
$OUTER kill-session -t other
wait_for '[ "$($INNER list-clients -t proj | wc -l)" -eq 1 ]' \
	"the second terminal did not detach"
$INNER kill-window -t "$MANUAL" || fail "kill-window failed"

# There is no prefix key: on the board C-b does not reach the window on the
# right; after Enter it does.
keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
keys C-]
wait_for '[ "$(shown)" = "todo $ID" ]' "the TODO's window is not on the right"
keys C-b
typed "$(printf '\002')" && fail "C-b on the board reached the window"
keys Enter
keys C-b
wait_for 'typed "$(printf '"'"'\002'"'"')"' "C-b does not reach the entered window"
keys C-]

# Another terminal attaching, even read-only, keeps the window being typed in
# on the right; the card leaving the board closes it only once the keys come
# back and the text sent there is answered.
keys l j
wait_for 'right | grep -q "Later"' "the Issue's details are not shown"
keys Enter
wait_for '[ "$(shown)" = "issue 7" ]' "Enter did not open the Issue's window"
SENT=$(current '#{window_id}')
$OUTER new-session -d -s other -x 160 -y 16 "$INNER attach -r -t proj" ||
	exit 1
wait_for '[ "$($INNER list-clients -t proj | wc -l)" -eq 2 ]' \
	"the second terminal did not attach"
sleep 0.2
[ "$(shown)" = "issue 7" ] || fail "attaching another terminal switched the window"
keys -l "still"
wait_for 'typed still' "keys do not reach claude after another terminal attached"
cards ""
wait_for '! screen | grep -q "Later"' "the Issue is still on the board"
sleep 0.2
[ "$(shown)" = "issue 7" ] || fail "the window being typed in was closed"
keys Enter
keys C-]
sleep 0.2
$INNER list-windows -t proj -F "#{@card_kind}" | grep -q issue ||
	fail "the Issue's window closed before claude took the text sent"
$INNER set -w -t "$SENT" @ai_state working || exit 1
$INNER set -w -t "$SENT" @ai_state replied || exit 1
wait_for '! $INNER list-windows -t proj -F "#{@card_kind}" | grep -q issue' \
	"the Issue's window did not close after the text sent was answered"
$OUTER kill-session -t other

# A narrow terminal still shows a PR's number, state and linked Issue under a
# long title.
LONG="A very long title"
for i in 1 2 3 4 5 6 7 8; do
	LONG="$LONG that goes on 長いタイトルが続く"
done
cards "$(pr 20 "$LONG" review "5")"
keys h h h l l
wait_for 'right | grep -q "PR #20"' "the PR's details are not shown"
$OUTER resize-window -t outer -x 80 -y 12 || fail "resize-window failed"
wait_for '[ "$(current '"'"'#{pane_width}'"'"')" -lt 40 ]' "the side did not narrow"
sleep 0.2
right | grep -q "PR #20" || fail "the PR's number is not shown after a resize"
right | grep -q "A very" || fail "the start of the title is not shown"
right | grep -q "レビュー" || fail "the PR's state is not shown"
right | grep -q "#5" || fail "the PR's linked Issue is not shown"

exit 0
