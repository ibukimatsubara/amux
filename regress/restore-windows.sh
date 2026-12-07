#!/bin/sh

# A restarted amux server opens again the Claude Code conversations that were
# open when it stopped, with claude --resume. A conversation that was working
# is asked to go on; one that was waiting is only opened; one that was closed
# stays closed. One whose TODO is done was kept only for text typed and not
# sent, which a restart loses, so it closes. Another amux server on the same
# HOME keeps its own list.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
SHELL=/bin/sh
export PATH TERM LC_ALL SHELL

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
PATH=$(dirname "$TEST_AMUX_TODO"):$PATH
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lrestore -f/dev/null"
OTHER="$TEST_TMUX -Lrestore-other -f/dev/null"

cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- windows ---" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@conversation} #{@ai_state}' >&2
	for f in "$HOME"/args-*; do
		[ -f "$f" ] && { echo "--- $f ---"; cat "$f"; } >&2
	done
	exit 1
}

cleanup()
{
	$OTHER kill-server 2>/dev/null
	$AMUX kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 100 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

todo_running()
{
	[ -S "$SOCKET" ] && amux-todo list 1 >/dev/null 2>&1
}

json()
{
	python3 -c 'import json,sys; print(json.load(sys.stdin)[sys.argv[1]])' "$1"
}

todo_id()
{
	$AMUX todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"] if t["title"] == sys.argv[1]][0])
' "$1"
}

start()
{
	printf -- "$2\n" | $AMUX session start --project proj --about "todo:$1" \
	    --message-stdin --json | json id
}

card_windows()
{
	$1 list-windows -t proj -F '#{@card_kind}' 2>/dev/null | grep -c todo
}

# The arguments Claude Code got for a conversation since the last restart.
args_for()
{
	grep -l -x -- "$1" "$HOME"/args-* 2>/dev/null | head -1
}

restart()
{
	$AMUX kill-server
	wait_for '! todo_running' "amux-todo did not stop with the amux server"
	rm -f "$HOME"/args-*
	$AMUX new-session -d -s main "exec sleep 100" || exit 1
}

$AMUX new-session -d -s main "exec sleep 100" || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
for t in working waiting closed stopped finished; do
	amux-todo add 1 "$t" >/dev/null || fail "adding $t failed"
done
wait_for '$AMUX todo list --json | grep -q closed' "the todos did not arrive"

W=$(start "$(todo_id working)" "build it") || fail "starting working failed"
A=$(start "$(todo_id waiting)" "ask me") || fail "starting waiting failed"
C=$(start "$(todo_id closed)" "drop it") || fail "starting closed failed"
X=$(start "$(todo_id stopped)" "stop me") || fail "starting stopped failed"
$AMUX set -w -t "$W" @ai_state working
$AMUX set -w -t "$A" @ai_state waiting
# Claude Code runs no Stop hook when it is interrupted; amux sees the Escape.
$AMUX set -w -t "$X" @ai_state working
SH=$($AMUX split-window -d -P -F '#{pane_id}' -t "$X" "exec cat") ||
	fail "splitting the stopped window failed"
$AMUX send-keys -t "$SH" C-c
[ "$($AMUX display -p -t "$X" '#{@ai_state}')" = working ] ||
	fail "C-c in another pane ended the working state"
$AMUX send-keys -t "$X" Escape
[ -z "$($AMUX display -p -t "$X" '#{@ai_state}')" ] ||
	fail "Escape did not end the working state"
AT=$($AMUX display -p -t "$X" '#{@ai_state_at}')
$AMUX set -w -t "$X" @ai_state replied
[ "$($AMUX display -p -t "$X" '#{@ai_state_at}')" != "$AT" ] ||
	fail "the Stop after an Escape was not taken as a new state"
CX=$($AMUX display -p -t "$X" '#{@conversation}')
CW=$($AMUX display -p -t "$W" '#{@conversation}')
CA=$($AMUX display -p -t "$A" '#{@conversation}')
CC=$($AMUX display -p -t "$C" '#{@conversation}')
[ -n "$CW" ] && [ -n "$CA" ] && [ -n "$CC" ] && [ -n "$CX" ] ||
	fail "a conversation has no id"
F=$(start "$(todo_id finished)" "finish it") || fail "starting finished failed"
CF=$($AMUX display -p -t "$F" '#{@conversation}')
$AMUX set -w -t "$F" @ai_state replied
$AMUX send-keys -t "$F" -l "half"
amux-todo set "$(todo_id finished)" done >/dev/null || fail "setting finished done failed"
sleep 0.3
$AMUX list-windows -t proj -F '#{window_id}' | grep -q -x -- "$F" ||
	fail "the done TODO's conversation with text not sent closed"
$AMUX kill-window -t "$C"
sleep 2

restart
wait_for '[ "$(card_windows "$AMUX")" -eq 3 ]' "the open conversations were not reopened"
wait_for '[ -n "$(args_for "$CW")" ] && [ -n "$(args_for "$CA")" ] && [ -n "$(args_for "$CX")" ]' \
    "Claude Code did not start in the reopened windows"
f=$(args_for "$CW")
grep -q -x -- --resume "$f" || fail "the working conversation was not started with --resume"
grep -q 続きから "$f" || fail "the working conversation was not asked to go on"
f=$(args_for "$CA")
grep -q -x -- --resume "$f" || fail "the waiting conversation was not started with --resume"
grep -q 続きから "$f" && fail "the waiting conversation was asked to go on"
grep -q 続きから "$(args_for "$CX")" && fail "the interrupted conversation was asked to go on"
[ -z "$(args_for "$CC")" ] || fail "the closed conversation was reopened"
$AMUX list-windows -t proj -F '#{@conversation}' | grep -q -x -- "$CW" ||
	fail "the reopened window does not hold its conversation"
$AMUX list-windows -t proj -F '#{@conversation} #{@ai_state}' |
    grep -q -x -- "$CA waiting" ||
	fail "the reopened waiting conversation lost its state"
wait_for '! $AMUX list-windows -t proj -F "#{@conversation}" | grep -q -x -- "$CF"' \
    "the done TODO's conversation is open after the restart"

$OTHER new-session -d -s main "exec sleep 100" || exit 1
wait_for '$OTHER has-session -t proj 2>/dev/null' "the other server has no proj session"
sleep 2
[ "$(card_windows "$OTHER")" -eq 0 ] || fail "the other server opened this server's conversations"
$OTHER kill-server

sleep 2
$AMUX run-shell 'sleep 3' &
sleep 0.3
restart
wait_for '[ "$(card_windows "$AMUX")" -eq 3 ]' "a restart during a running command did not reopen the conversations"
wait_for '[ -n "$(args_for "$CW")" ] && [ -n "$(args_for "$CA")" ]' \
    "a second restart lost a conversation"

exit 0
