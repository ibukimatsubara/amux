#!/bin/sh

# f on a card enters its conversation with the board hidden, so the window takes
# the whole width; the bottom status row stays. C-] brings the board back at the
# usual width. Enter keeps the board beside the window.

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
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lfull-inner -f/dev/null"
OUTER="$TEST_TMUX -Lfull-outer -f/dev/null"
TODO_PID=

cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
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

width()
{
	$INNER display -p -t proj '#{window_width}'
}

last_line()
{
	$OUTER capture-pane -pt outer | tail -1
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
ID=$($TEST_AMUX_TODO add 1 "fix the bug" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')

$INNER new-session -d -s proj -c "$HOME/proj" -x 120 -y 12 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 120 -y 12 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "fix the bug"' "no TODO shown"
SPLIT=$(width)
[ "$SPLIT" -lt 120 ] || fail "the board does not take part of the width ($SPLIT)"
last_line | grep -q "f 全画面" || fail "the board keys do not show f: $(last_line)"

keys f
wait_for '[ -f "$HOME/claude-input" ]' "f did not start claude"
[ "$($INNER display -p -t proj '#{@card_kind} #{@card_id}')" = "todo $ID" ] ||
	fail "f did not open the TODO's window"
wait_for '[ "$(width)" -eq 120 ]' "f did not give the window the whole width ($(width))"
$OUTER capture-pane -pt outer | grep -q "承認済み" &&
	fail "the board is still shown"
last_line | grep -q "shell" || fail "the status row is gone: $(last_line)"
$OUTER capture-pane -pt outer | head -1 | grep -q "amux v" || fail "the header row is gone"
keys -l "wide"
keys Enter
wait_for 'grep -q wide "$HOME/claude-input"' "keys do not reach claude after f"

keys C-]
wait_for '[ "$(width)" -eq "$SPLIT" ]' "C-] did not bring the board back ($(width))"
wait_for '$OUTER capture-pane -pt outer | grep -q "承認済み"' "the board is not shown after C-]"

# Enter on the same card goes into its window beside the board.
keys Enter
sleep 0.2
[ "$(width)" -eq "$SPLIT" ] || fail "Enter changed the width ($(width))"
keys -l "narrow"
keys Enter
wait_for 'grep -q narrow "$HOME/claude-input"' "keys do not reach claude after Enter"

# f on a card that already has a window widens that window.
keys C-]
keys f
wait_for '[ "$(width)" -eq 120 ]' "f on an open window did not widen it ($(width))"
[ "$($INNER list-windows -t proj -F '#{@card_kind}' | grep -c todo)" -eq 1 ] ||
	fail "f opened another window"
keys C-q
wait_for '[ "$(width)" -eq "$SPLIT" ]' "C-q did not bring the board back ($(width))"
exit 0
