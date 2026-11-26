#!/bin/sh

# Enter on a TODO opens a window running claude in the session's folder, tagged
# with @card_kind and @card_id, and sends keys to it; Enter on the same TODO goes back to that
# window instead of opening another. C-], C-q and M-q return the keys to the
# TODO side without reaching claude.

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
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lclaude-inner -f/dev/null"
OUTER="$TEST_TMUX -Lclaude-outer -f/dev/null"
TODO_PID=

# A stand-in for Claude Code: records where it runs and what it is typed.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
pwd >"$HOME/claude-cwd"
stty -echo
exec cat >>"$HOME/claude-input"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{pane_current_command}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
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

windows()
{
	$INNER list-windows -t proj -F '#{@card_kind}' | grep -c .
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
# The newest is on top, so "second" is made first.
$TEST_AMUX_TODO add 1 "second" >/dev/null || fail "add failed"
ID=$($TEST_AMUX_TODO add 1 "fix the bug" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')

$INNER new-session -d -s proj -c "$HOME/proj" -x 120 -y 12 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 120 -y 12 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "fix the bug"' "no TODO shown"

keys Enter
wait_for '[ -f "$HOME/claude-cwd" ]' "claude did not start"
[ "$(cat "$HOME/claude-cwd")" = "$HOME/proj" ] ||
	fail "claude runs in $(cat "$HOME/claude-cwd"), not the session folder"
[ "$(windows)" -eq 1 ] || fail "Enter did not open one window"
[ "$($INNER display -p -t proj '#{@card_kind} #{@card_id}')" = "todo $ID" ] ||
	fail "the active window is not the TODO's window"

keys -l "hello"
keys Enter
wait_for 'grep -q hello "$HOME/claude-input" 2>/dev/null' \
	"keys do not reach claude after Enter"

# C-] gives the keys back to the TODO side: j and Space change the second TODO.
keys C-]
keys j Space
wait_for '$TEST_AMUX_TODO list 1 | grep -q "\"title\":\"second\",\"status\":\"doing\""' \
	"Space after C-] did not reach the TODO side"
grep -q "\]" "$HOME/claude-input" && fail "C-] reached claude"

# Space moved "second" up to 作業中 and the cursor went with it; j is on "fix
# the bug" again, and Enter goes back to its window, without a new one.
keys j Enter
[ "$(windows)" -eq 1 ] || fail "Enter on the same TODO opened another window"
[ "$($INNER display -p -t proj '#{@card_kind} #{@card_id}')" = "todo $ID" ] ||
	fail "Enter on the same TODO did not go back to its window"
keys -l "again"
keys Enter
wait_for 'grep -q again "$HOME/claude-input"' "keys do not reach claude again"

# "second" is on top in 作業中: C-q, then Space makes it 完了 and it moves to the
# bottom, under "fix the bug".
keys C-q
keys k Space
keys k
keys Enter
keys -l "after-C-q"
keys Enter
wait_for 'grep -q after-C-q "$HOME/claude-input"' "C-q did not return"
# M-q, then Space makes "second" 未着手 again; it stays under "fix the bug".
keys M-q
keys j Space
keys k
keys Enter
keys -l "after-M-q"
keys Enter
wait_for 'grep -q after-M-q "$HOME/claude-input"' "M-q did not return"
# second went todo -> doing (C-]) -> done (C-q) -> todo (M-q).
$TEST_AMUX_TODO list 1 | grep -q '"title":"second","status":"todo"' ||
	fail "Space after C-q and M-q did not reach the TODO side"
od -c "$HOME/claude-input" | grep -q -e '021' -e '033' &&
	fail "C-q or M-q reached claude"

exit 0
