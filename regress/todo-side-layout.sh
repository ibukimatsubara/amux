#!/bin/sh

# Cards stay inside their column, the selected column is visible, and the
# selected card is scrolled into view before Space changes it.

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
INNER="$TEST_TMUX -Ltodo-layout-inner -f/dev/null"
OUTER="$TEST_TMUX -Ltodo-layout-outer -f/dev/null"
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
# The newest is on top: longtitle, then task 13 down to task 02.
n=2
while [ "$n" -le 13 ]; do
	$TEST_AMUX_TODO add 1 "$(printf 'task %02d' "$n")" >/dev/null || fail "add failed"
	n=$((n + 1))
done
$TEST_AMUX_TODO add 1 "longtitle overflowing the first column by far" >/dev/null ||
	fail "add failed"

$INNER new-session -d -s proj -x 80 -y 12 "exec sleep 100" || exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 80 -y 12 \
	"$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

wait_screen "longtitle"

screen | python3 -c '
import re, sys
lines = sys.stdin.read().splitlines()
head = next(l for l in lines if "TODO" in l and "実装" in l)
start = head.index("実装")
card = next(l for l in lines if "longtitle" in l)
# The right side may show the selected card; only the board counts.
rest = card[start:].split("\u2502")[0]
if re.search("[a-z]", rest):
	sys.exit("card spills into the next column: %r" % card)
' || fail "a long title is not cut at its column"

heading_selected()
{
	$OUTER capture-pane -ept outer | python3 -c '
import re, sys
want = sys.argv[1]
for l in sys.stdin.read().splitlines():
	if "TODO" in l and "実装" in l:
		pat = "\x1b\\[(?:[0-9;]*;)?(?:4[0-7]|10[0-7]|48;[25];[0-9;]+)m[^\x1b]*" + want
		sys.exit(0 if re.search(pat, l) else 1)
sys.exit(1)
' "$1"
}

keys l
heading_selected "実装" || fail "l does not show the 実装 column as selected"
AFTER_L=$($OUTER capture-pane -ept outer)
keys Tab
heading_selected "レビュー" || fail "Tab does not show the レビュー column as selected"
[ "$AFTER_L" = "$($OUTER capture-pane -ept outer)" ] &&
	fail "the screen after l and after Tab is the same"
keys h h

n=1
while [ "$n" -le 12 ]; do
	keys j
	n=$((n + 1))
done
wait_screen "task 02"
# Space moves task 02 up to 作業中; the cursor goes with it and the board
# keeps it in view.
keys Space
wait_list 1 '"title":"task 02","status":"doing"'
i=0
until $OUTER capture-pane -ept outer | python3 -c '
import re, sys
# task 02 has a background colour set before it and not reset in between.
def selected(l):
    i = l.find("task 02")
    if i < 0:
        return False
    codes = re.findall("\x1b\\[([0-9;]*)m", l[:i])
    bg = False
    for c in codes:
        for p in c.split(";"):
            if p in ("0", "", "49"):
                bg = False
            elif re.fullmatch("4[0-7]|10[0-7]|48", p):
                bg = True
    return bg
sys.exit(0 if any(selected(l) for l in sys.stdin.read().splitlines()) else 1)
'; do
	[ "$i" -lt 40 ] || fail "the selected task 02 is not shown after Space"
	sleep 0.05
	i=$((i + 1))
done

exit 0
