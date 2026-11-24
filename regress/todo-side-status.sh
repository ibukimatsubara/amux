#!/bin/sh

# The TODO side status shows the attached session's TODOs from the amux-todo
# server on the left, narrows the window, survives window switches, follows
# session switches and redraws as soon as the server announces a change.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
[ -z "$TEST_AMUX_TODO" ] && \
	TEST_AMUX_TODO=$(readlink -f ../todo-server/target/debug/amux-todo)
[ -x "$TEST_AMUX_TODO" ] || { echo "no amux-todo: $TEST_AMUX_TODO" >&2; exit 1; }

DIR=$(mktemp -d) || exit 1
AMUX_TODO_SOCKET=$DIR/todo.sock
AMUX_TODO_DB=$DIR/todo.db
export AMUX_TODO_SOCKET AMUX_TODO_DB
INNER="$TEST_TMUX -Ltodo-inner-$$ -f/dev/null"
OUTER="$TEST_TMUX -Ltodo-outer-$$ -f/dev/null"
TODO_PID=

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
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_screen()
{
	i=0
	while [ "$i" -lt 20 ]; do
		$OUTER capture-pane -pt outer | grep -q -- "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "screen does not show: $1"
}

left_columns()
{
	$OUTER capture-pane -pt outer | cut -c1-20
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
i=0
until [ -S "$AMUX_TODO_SOCKET" ]; do
	[ "$i" -lt 50 ] || fail "amux-todo did not start"
	sleep 0.1
	i=$((i + 1))
done
$TEST_AMUX_TODO add proj "first task" >/dev/null || fail "add failed"
$TEST_AMUX_TODO add other "other task" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -x 80 -y 12 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER new-session -d -s other -x 80 -y 12 "exec sleep 100" || exit 1
$OUTER new-session -d -s outer -x 80 -y 12 \
	"$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

wait_screen "first task"
left_columns | grep -q "TODO" || fail "TODO heading is not on the left"
left_columns | grep -q "first task" || fail "TODO is not on the left"
$OUTER capture-pane -pt outer | grep -q "other task" && \
	fail "another session's TODO is shown"

WIDTH=$($INNER display -p -t proj '#{window_width}')
[ "$WIDTH" -lt 80 ] || fail "window was not narrowed: $WIDTH"
SIDE=$($INNER show -gv side-status-width)
[ $((WIDTH + SIDE)) -eq 80 ] || fail "window $WIDTH + side $SIDE != 80"

ID=$($TEST_AMUX_TODO add proj "second task" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_screen "second task"

$TEST_AMUX_TODO add proj 'say "hi" \ #1' >/dev/null || fail "add failed"
wait_screen 'say "hi" \\ #1'

$INNER new-window -t proj "exec sleep 100" || exit 1
$INNER select-window -t proj:1 || exit 1
sleep 0.2
wait_screen "first task"

$TEST_AMUX_TODO set "$ID" done >/dev/null || fail "set failed"
wait_screen "\[x\] second task"

$INNER switch-client -t other || exit 1
wait_screen "other task"
$OUTER capture-pane -pt outer | grep -q "first task" && \
	fail "previous session's TODO is still shown"

exit 0
