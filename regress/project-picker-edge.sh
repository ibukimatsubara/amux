#!/bin/sh

# Edge cases of the project picker dialog: the first candidates do not reset
# a picker that is already open; a reply that arrives late does not pull the
# client away from a project it chose since; the filter matches the whole
# row even when the window is too narrow to show it; in a short window the
# chosen row is the one on screen; a candidate whose folder has gone is not
# registered.

PATH=/bin:/usr/bin:/usr/sbin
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
LONG=x-repository-with-a-long-name-that-ends-with-needlez
for r in alpha beta $LONG repo00 repo01 repo02 repo03 repo04 repo05 repo06 \
    repo07 repo08 repo09 repo10 repo11; do
	mkdir -p "$HOME/Code/$r/.git"
done
# The scan blocks on this pipe until the test writes to it, so the first
# candidates arrive only when the test says.
mkdir -p "$HOME/.codex/sessions"
mkdir -p "$HOME/.config/amux"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
FIFO=$HOME/.codex/sessions/slow.jsonl
mkfifo "$FIFO" || exit 1
INNER="$TEST_TMUX -Lpicker-edge-inner -f/dev/null"
OUTER="$TEST_TMUX -Lpicker-edge-outer -f/dev/null"
STOPPED=

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-sessions -F '#{session_name} #{session_path} #{@project_id}' >&2
	exit 1
}

cleanup()
{
	[ -n "$STOPPED" ] && kill -CONT "$STOPPED" 2>/dev/null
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

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

session_at()
{
	$INNER list-sessions -F '#{session_name} #{session_path}' |
	    grep " $1\$" | cut -d' ' -f1
}

pick()
{
	keys P
	wait_for shown "P did not open the picker"
	keys -l "$1"
	keys Enter
}

$OUTER new-session -d -s outer -x 240 -y 30 "$INNER new-session -s main" ||
	exit 1
$OUTER set -g status off || exit 1
wait_for '[ "$(client_session)" = "main" ]' "inner client did not start"

# The first candidates arrive while the picker opened with P has text typed.
keys P
wait_for shown "P did not open the picker"
keys -l "typed"
printf '{"type":"session_meta","payload":{"cwd":"%s"}}\n' "$HOME/Code/alpha" \
	>"$FIFO" &
wait $!
sleep 0.5
screen | grep -q "> typed" ||
	fail "the first candidates reset the open picker"
keys Escape
wait_for '! shown' "Escape did not close the picker"

pick alpha
wait_for '[ -n "$(session_at "$HOME/Code/alpha")" ]' "alpha was not registered"
wait_for '[ "$(client_session)" = "$(session_at "$HOME/Code/alpha")" ]' \
	"client did not move to alpha"

# A registration that is answered late must not pull the client back from a
# project it chose in the meantime.
$INNER switch-client -t main || exit 1
STOPPED=$(lsof -t "$DIR/amux-$(id -u)/todo.sock" 2>/dev/null | head -1)
[ -n "$STOPPED" ] || fail "no amux-todo to pause"
kill -STOP "$STOPPED"
pick repo05
pick alpha
wait_for '[ "$(client_session)" = "$(session_at "$HOME/Code/alpha")" ]' \
	"client did not move to alpha while amux-todo was paused"
kill -CONT "$STOPPED"
STOPPED=
wait_for '[ -n "$(session_at "$HOME/Code/repo05")" ]' "repo05 was not registered"
sleep 0.5
[ "$(client_session)" = "$(session_at "$HOME/Code/alpha")" ] ||
	fail "the late reply for repo05 pulled the client away from alpha"

# In a narrow window the end of a long name is cut from the row but still
# matches the filter.
$OUTER resize-window -t outer -x 120 -y 30 || exit 1
sleep 0.3
pick needlez
wait_for '[ "$(client_session)" = "$LONG" ]' \
	"typing the cut-off end of a long name did not find it"

# In a short window the row chosen is the one shown as selected.
$OUTER resize-window -t outer -x 240 -y 9 || exit 1
sleep 0.3
keys P
wait_for shown "P did not open the picker"
keys Down Down Down Down Down Down Down Down
screen >"$DIR/short"
keys Enter
wait_for '[ "$(client_session)" != "$LONG" ]' "Enter did not choose a project"
grep -q "$(client_session)" "$DIR/short" ||
	fail "the chosen project $(client_session) was not on screen"

# A candidate whose folder has gone since the list was made is refused.
$OUTER resize-window -t outer -x 240 -y 30 || exit 1
$INNER switch-client -t main || exit 1
sleep 0.3
keys P
wait_for shown "P did not open the picker"
keys -l "beta"
mv "$HOME/Code/beta" "$HOME/Code/moved" || exit 1
keys Enter
wait_for 'screen | grep -q "no such directory"' "no message for the moved folder"
[ "$(client_session)" = "main" ] || fail "choosing a moved folder left main"
$INNER list-sessions -F '#{session_path}' | grep -q "/beta\$" &&
	fail "a moved folder was registered"

exit 0
