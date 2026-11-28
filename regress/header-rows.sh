#!/bin/sh

# Two rows on top (the header with the app name and version, then every
# project as a tab with the current one highlighted) and one empty row at the
# bottom take three rows from the windows. P on the TODO side registers a
# project from a typed folder.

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
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/alpha" "$HOME/beta" "$HOME/gamma"
INNER="$TEST_TMUX -Lrows-inner -f/dev/null"
OUTER="$TEST_TMUX -Lrows-outer -f/dev/null"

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

screen()
{
	$OUTER capture-pane -pt outer
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

# The project row with its highlighted tab, as "name*" for the current one.
project_row()
{
	$OUTER capture-pane -ept outer | sed -n 2p | python3 -c '
import re, sys
line = sys.stdin.read()
out = []
rev = False
for m in re.finditer(r"(\x1b\[[0-9;]*m)|([^\x1b]+)", line):
    if m.group(1):
        codes = m.group(1)[2:-1].split(";")
        if codes in ([""], ["0"]) or "27" in codes:
            rev = False
        if "7" in codes:
            rev = True
        continue
    for w in m.group(2).split():
        out.append(w + ("*" if rev else ""))
print(" ".join(out))
'
}

$INNER new-session -d -s main -x 120 -y 14 "exec sleep 100" || exit 1
wait_for 'amux-todo list 1 >/dev/null 2>&1' "the amux server did not start amux-todo"
$INNER project add "$HOME/alpha" || exit 1
$INNER project add "$HOME/beta" || exit 1
wait_for '$INNER has-session -t alpha 2>/dev/null && $INNER has-session -t beta 2>/dev/null' \
	"projects have no sessions"
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 120 -y 14 "$INNER attach -t alpha" || exit 1
$OUTER set -g status off || exit 1

wait_for 'screen | sed -n 1p | grep -q "^ *amux v[0-9]"' \
	"the header row does not start with the app name and version"
screen | sed -n 1p | grep -q "alpha" && fail "the header row shows the project"
wait_for 'screen | sed -n 2p | grep -q "alpha" && screen | sed -n 2p | grep -q "beta"' \
	"the project row does not list every project"
project_row | grep -q "alpha\*" || fail "alpha is not highlighted: $(project_row)"
project_row | grep -q "beta\*" && fail "beta is highlighted while in alpha"
screen | sed -n 3p | grep -q "TODO" || fail "the TODO side does not start on row 3"
[ -z "$(screen | tail -1 | tr -d ' ')" ] || fail "the bottom row is not empty"
[ "$($INNER display -p -t alpha '#{window_height}')" -eq 11 ] ||
	fail "the window is not 3 rows shorter: $($INNER display -p -t alpha '#{window_height}')"

$INNER switch-client -t beta || exit 1
wait_for 'project_row | grep -q "beta\*"' "the highlight did not move to beta"
project_row | grep -q "alpha\*" && fail "alpha is still highlighted"

keys P
keys -l "$HOME/gamma"
keys Enter
wait_for '$INNER has-session -t gamma 2>/dev/null' "P did not register gamma"
wait_for 'screen | sed -n 2p | grep -q gamma' "gamma is not in the project row"

exit 0
