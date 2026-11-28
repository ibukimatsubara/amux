#!/bin/sh

# While the board's pane is in a mode that reads every key, such as
# choose-tree or clock mode, the keys go to the mode, not to the board or its
# settings screen: q closes the tree instead of detaching (#11). Copy mode
# leaves the keys it does not bind to the board, a click on the board is not
# given to the mode, and once the mode is gone q is the board's again.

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
mkdir -p "$HOME/.config/amux"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lmode-inner -f/dev/null"
OUTER="$TEST_TMUX -Lmode-outer -f/dev/null"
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

wait_for()
{
	i=0
	while [ "$i" -lt 40 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

pane_mode()
{
	$INNER display -p -t proj '#{pane_mode}'
}

clients()
{
	$INNER list-clients | wc -l
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "first task" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -x 120 -y 20 "exec sleep 100" || exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$OUTER new-session -d -s outer -x 120 -y 20 \
	"$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "first task"' \
	"the board is not shown"

$INNER choose-tree -t proj || exit 1
wait_for '[ "$(pane_mode)" = tree-mode ]' "choose-tree did not open"
$OUTER send-keys -t outer q || exit 1
wait_for '[ -z "$(pane_mode)" ]' "q did not close choose-tree"
[ "$(clients)" -eq 1 ] || fail "q in choose-tree detached the client"

# Copy mode has its own key table: the keys it does not bind, such as a,
# are still the board's.
$INNER copy-mode -t proj || exit 1
wait_for '[ "$(pane_mode)" = copy-mode ]' "copy mode did not open"
$OUTER send-keys -t outer a || exit 1
sleep 0.2
$OUTER send-keys -t outer -l "from copy mode" || exit 1
$OUTER send-keys -t outer Enter || exit 1
wait_for '$TEST_AMUX_TODO list 1 | grep -q "from copy mode"' \
	"a in copy mode did not add a TODO"
$INNER send-keys -t proj -X cancel || exit 1
wait_for '[ -z "$(pane_mode)" ]' "copy mode did not close"

# The settings screen does not take the keys of a mode opened over it.
printf '{"language":"ja"}\n' >"$DIR/settings.json"
$OUTER send-keys -t outer , || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "^ settings "' \
	"the settings screen did not open"
$INNER choose-tree -t proj || exit 1
wait_for '[ "$(pane_mode)" = tree-mode ]' "choose-tree did not open"
$OUTER send-keys -t outer Enter || exit 1
wait_for '[ -z "$(pane_mode)" ]' "Enter did not close choose-tree"
cmp -s "$DIR/settings.json" "$HOME/.config/amux/settings.json" ||
	fail "Enter in choose-tree changed the settings"
$OUTER send-keys -t outer Escape || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "^ board "' \
	"Escape did not go back to the board"

# A click on the board is not given to a mode in the window beside it.
$INNER set -g mouse on || exit 1
$INNER clock-mode -t proj || exit 1
wait_for '[ "$(pane_mode)" = clock-mode ]' "clock mode did not open"
$OUTER send-keys -t outer -l "$(printf '\033[<0;5;12M\033[<0;5;12m')" ||
	exit 1
sleep 0.2
[ "$(pane_mode)" = clock-mode ] || fail "a click on the board closed the clock"
$OUTER send-keys -t outer q || exit 1
wait_for '[ -z "$(pane_mode)" ]' "q did not close the clock"
[ "$(clients)" -eq 1 ] || fail "q in clock mode detached the client"

$OUTER send-keys -t outer q || exit 1
wait_for '[ "$(clients)" -eq 0 ]' "q on the board did not detach"

exit 0
