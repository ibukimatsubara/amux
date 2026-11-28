#!/bin/sh

# With no registered project, amux opens the project picker on start, as a
# dialog in the middle of the screen. The picker lists the repos from agent history and ~/Code, filters them as you
# type (j and a type into the filter instead of driving the TODO side), and
# Enter registers the folder, opens its session and moves the client there.
# P opens the picker again; choosing a registered project only moves. A
# session that already has the project's name makes the new one name-2.
# "project add" expands ~ and refuses a folder that does not exist (#23).

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -n "$TEST_AMUX_TODO" ]; then
	PATH=$(dirname "$TEST_AMUX_TODO"):$PATH
else
	for b in release debug; do
		d=$(readlink -f ../todo-server/target/$b)
		[ -x "$d/amux-todo" ] && PATH=$d:$PATH && break
	done
fi
export PATH
command -v amux-todo >/dev/null || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
# The long name makes a row wider than the window beside the TODO side; the
# dialog is over the TODO side, so the row is shown whole.
for r in alpha beta gamma a-repository-with-a-name-longer-than-the-window; do
	mkdir -p "$HOME/Code/$r/.git"
done
mkdir -p "$HOME/.claude/projects/-x"
mkdir -p "$HOME/.config/amux"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
printf '{"type":"user","cwd":"%s"}\n' "$HOME/Code/beta" \
	>"$HOME/.claude/projects/-x/1.jsonl"
INNER="$TEST_TMUX -Lpicker-inner -f/dev/null"
OUTER="$TEST_TMUX -Lpicker-outer -f/dev/null"

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-sessions -F '#{session_name} #{@project_id}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

screen()
{
	$OUTER capture-pane -pt outer
}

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

wait_screen()
{
	pat=$1
	wait_for 'screen | grep -q -- "$pat"' "screen does not show: $1"
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

TITLE="プロジェクトを開く"

shown()
{
	screen | grep -q "$TITLE"
}

# The dialog's bottom border is as far from the right edge of the screen as
# from its left edge: it is over the TODO side, not in the window beside it.
# Wide characters on the TODO side take two columns.
centred()
{
	screen | /usr/bin/python3 -c '
import sys, unicodedata
rows = sys.stdin.read().split("\n")
def col(row, i):
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in row[:i])
for r in rows:
    if "\u2514" in r and "\u2518" in r:
        left = col(r, r.index("\u2514"))
        right = 239 - col(r, r.rindex("\u2518"))
        sys.exit(0 if abs(left - right) <= 1 else 1)
sys.exit(1)'
}

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

project_sessions()
{
	$INNER list-sessions -F '#{@project_id}' | grep -c .
}

$OUTER new-session -d -s outer -x 240 -y 30 "$INNER new-session -s main" ||
	exit 1
$OUTER set -g status off || exit 1

wait_screen "press any key"
$INNER copy-mode -q -t main || exit 1
keys P
wait_for shown "no picker on the first start"
wait_screen "beta"
wait_screen "alpha"
screen | grep -n "beta" | head -1 | cut -d: -f1 >"$DIR/b"
screen | grep -n "alpha" | head -1 | cut -d: -f1 >"$DIR/a"
[ "$(cat "$DIR/b")" -lt "$(cat "$DIR/a")" ] ||
	fail "the repo from history is not above the ~/Code one"
centred || fail "the picker is not in the middle of the screen"
screen | grep -q "~/Code/a-repository-with-a-name-longer-than-the-window *~/Code" ||
	fail "the long row is cut although the screen has room for it"

# The wide picker reaches over the window beside the TODO side: output in the
# window's pane goes on behind it and does not draw over it.
PTY=$($INNER display -p '#{pane_tty}')
[ -w "$PTY" ] || fail "no pane tty to write to"
i=0
while [ "$i" -lt 40 ]; do
	printf '%s\n' XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX >"$PTY"
	i=$((i + 1))
done
sleep 0.5
screen | /usr/bin/python3 -c '
import sys, unicodedata
rows = sys.stdin.read().split("\n")
def cells(row):
    out, x = {}, 0
    for c in row:
        out[x] = c
        x += 2 if unicodedata.east_asian_width(c) in "WF" else 1
    return out
box = [y for y, r in enumerate(rows) if "\u250c" in r or "\u2514" in r]
if len(box) != 2:
    sys.exit(1)
top = cells(rows[box[0]])
left = min(x for x, c in top.items() if c == "\u250c")
right = max(x for x, c in top.items() if c == "\u2510")
for y in range(box[0], box[1] + 1):
    row = cells(rows[y])
    if any(c == "X" for x, c in row.items() if left <= x <= right):
        sys.exit(1)
    if row.get(left) not in ("\u250c", "\u2502", "\u251c", "\u2514") or \
       row.get(right) not in ("\u2510", "\u2502", "\u2524", "\u2518"):
        sys.exit(1)
' || fail "output in the pane drew over the picker"
screen | grep -q XXXXXXXX || fail "the pane output is not shown beside the picker"

# A copy to the clipboard (OSC 52) from the pane behind the picker still
# reaches the terminal, also when the pane draws in the same write: only the
# drawing waits for the redraw.
$INNER set -g set-clipboard on || exit 1
$OUTER set -g set-clipboard on || exit 1
printf '\033[2J\033]52;c;%s\007' \
    "$(printf copied-behind-the-picker | base64)" >"$PTY"
wait_for '$OUTER show-buffer 2>/dev/null | grep -q copied-behind-the-picker' \
	"a copy from the pane behind the picker did not reach the terminal"

keys -l "ja"
shown || fail "typing left the picker"
screen | grep -q "ja" || fail "j and a did not go into the filter"
keys BSpace BSpace
keys -l "gam"
wait_for '! screen | grep -q "beta"' "filter did not hide beta"
keys Enter
wait_for '[ "$(client_session)" = "gamma" ]' "client did not move to gamma"
[ -n "$($INNER show -v -t gamma @project_id)" ] || fail "gamma has no @project_id"
[ "$($INNER display -p -t gamma '#{pane_current_path}')" = "$HOME/Code/gamma" ] ||
	fail "gamma session does not start in its folder"
shown && fail "picker still open in gamma"

$INNER switch-client -t main || exit 1
keys P
wait_for shown "P did not open the picker"
keys -l "gam"
keys Enter
wait_for '[ "$(client_session)" = "gamma" ]' "client did not move back to gamma"
[ "$(project_sessions)" -eq 1 ] || fail "choosing gamma again made another project"

$INNER new-session -d -s alpha "exec sleep 100" || exit 1
keys P
wait_for shown "P did not open the picker"
keys -l "alpha"
keys Enter
wait_for '[ "$(client_session)" = "alpha-2" ]' "no alpha-2 session for alpha"
[ -n "$($INNER show -v -t alpha-2 @project_id)" ] || fail "alpha-2 has no @project_id"
[ -z "$($INNER show -v -t alpha @project_id)" ] || fail "the plain alpha session got @project_id"

$INNER new-session -d -s scratch "exec sleep 100" || exit 1
$INNER switch-client -t scratch || exit 1
wait_for '[ "$(client_session)" = "scratch" ]' "client did not move to scratch"
$INNER set -g destroy-unattached on || exit 1
keys P
wait_for shown "P did not open the picker"
keys -l "gam"
keys Enter
wait_for '[ "$(client_session)" = "gamma" ]' \
	"client did not move to gamma with destroy-unattached on"
$INNER has-session -t gamma || fail "the server died after leaving scratch"
$INNER has-session -t scratch 2>/dev/null && fail "scratch was not destroyed"
$INNER set -g destroy-unattached off || exit 1

$INNER project add '~/Code/beta' || fail "project add ~/Code/beta failed"
wait_for '[ "$($INNER list-sessions -F "#{session_path}" | grep -c "^$HOME/Code/beta\$")" -eq 1 ]' \
	"~/Code/beta did not open a session in $HOME/Code/beta"
$INNER project add "$HOME/nope" 2>"$DIR/err" && fail "project add of a missing folder succeeded"
grep -q "nope" "$DIR/err" || fail "no message for the missing folder"
sleep 0.3
$INNER list-sessions -F '#{session_path}' | grep -q nope &&
	fail "a missing folder got a session"

exit 0
