#!/bin/sh

# The TODO side status shows the TODOs of the session's @project_id from the
# amux-todo server on the left, in four columns over 2/3 of the terminal. It
# survives window switches and session renames, follows session switches,
# redraws as soon as the server announces a change, takes j/k/h/l/Tab/a/Space,
# and picks up settings.json on reload-settings.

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
INNER="$TEST_TMUX -Ltodo-inner -f/dev/null"
OUTER="$TEST_TMUX -Ltodo-outer -f/dev/null"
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

screen()
{
	$OUTER capture-pane -pt outer
}

wait_screen()
{
	i=0
	while [ "$i" -lt 40 ]; do
		screen | grep -q -- "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "screen does not show: $1"
}

wait_list()
{
	i=0
	while [ "$i" -lt 40 ]; do
		$TEST_AMUX_TODO list "$1" | grep -q -- "$2" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "project $1 does not have: $2 ($($TEST_AMUX_TODO list "$1"))"
}

window_width()
{
	$INNER display -p -t "$1" '#{window_width}'
}

wait_width()
{
	i=0
	while [ "$i" -lt 40 ]; do
		[ "$(window_width "$1")" -eq "$2" ] && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "window width is $(window_width "$1"), not $2"
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
i=0
until [ -S "$SOCKET" ]; do
	[ "$i" -lt 50 ] || fail "amux-todo did not start"
	sleep 0.1
	i=$((i + 1))
done
$TEST_AMUX_TODO add 1 "first task" >/dev/null || fail "add failed"
$TEST_AMUX_TODO add 2 "other task" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -x 120 -y 16 "exec sleep 100" || exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER new-session -d -s other -x 120 -y 16 "exec sleep 100" || exit 1
$INNER set -t other @project_id 2 || exit 1
$INNER set -w -t other @card_view 1 || exit 1
$OUTER new-session -d -s outer -x 120 -y 16 \
	"$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

wait_screen "first task"
screen | head -5 | grep "TODO" | grep "実装" | grep "レビュー" | \
	grep -q "承認済み" || fail "the four column headings are not shown"
screen | cut -c1-30 | grep -q "first task" || fail "TODO is not on the left"
screen | grep -q "other task" && fail "another project's TODO is shown"

# 2/3 of 120 columns is the TODO side, the window gets the rest.
wait_width proj 40

ID=$($TEST_AMUX_TODO add 1 "second task" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_screen "second task"

$TEST_AMUX_TODO add 1 'say "hi" \ #1' >/dev/null || fail "add failed"
wait_screen 'say "hi" \\ #1'

$INNER new-window -t proj "exec sleep 100" || exit 1
$INNER select-window -t proj:1 || exit 1
wait_screen "first task"
# Keys in a window opened by hand go to it, so go back to the board's.
$INNER select-window -t proj:0 || exit 1

$TEST_AMUX_TODO set "$ID" done >/dev/null || fail "set failed"
wait_screen "✓ second task"

$INNER rename-session -t proj renamed || exit 1
$TEST_AMUX_TODO add 1 "after rename" >/dev/null || fail "add failed"
wait_screen "after rename"
screen | grep -q "first task" || fail "renaming the session lost its TODOs"

# Space cycles the selected card, j moves down, l and Tab leave the TODO
# column (the other columns are empty until GitHub sync), h comes back.
# The newest is on top: "after rename", "say hi", then "first task".
keys j j Space
wait_list 1 '"title":"first task","status":"doing"'
# 作業中 comes first and the cursor went with "first task", then 未着手, then
# 完了: "second task" is last.
keys j j j Space
wait_list 1 '"title":"second task","status":"todo"'
keys l Space
keys Tab Space
$TEST_AMUX_TODO list 1 | grep -q '"title":"second task","status":"todo"' ||
	fail "Space changed a TODO while another column was selected"
keys h h k k k Space
wait_list 1 '"title":"first task","status":"done"'

keys a
keys -l "typed task"
keys Enter
wait_list 1 "typed task"
wait_screen "typed task"

cat >"$HOME/.config/amux/settings.json" <<EOF
{"language": "ja", "keys": {"add": "n"}, "todo_width_percent": 50}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_width renamed 60
keys n
keys -l "from n"
keys Enter
wait_list 1 "from n"

$INNER switch-client -t other || exit 1
wait_screen "other task"
screen | grep -q "first task" && fail "previous session's TODO is still shown"

exit 0
