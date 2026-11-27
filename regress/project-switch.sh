#!/bin/sh

# amux has no prefix key (#43): C-b is not a prefix. On the TODO side, ] moves
# the client to the next project of the project row and [ to the previous one.
# The home comes before the first project and after the last (#86), and a
# session with no project (main) is skipped.
# q detaches the client and leaves every session running.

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
for r in alpha beta gamma; do
	mkdir -p "$HOME/Code/$r"
done
INNER="$TEST_TMUX -Lswitch-inner -f/dev/null"
OUTER="$TEST_TMUX -Lswitch-outer -f/dev/null"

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

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

at()
{
	wait_for "[ \"\$(client_session)\" = $1 ]" "the client is not in $1"
}

$INNER new-session -d -s main "exec sleep 100" || exit 1
for r in alpha beta gamma; do
	$INNER project add "$HOME/Code/$r" || fail "project add $r failed"
	wait_for '$INNER has-session -t $r 2>/dev/null' "no $r session"
done

[ "$($INNER show -gv prefix)" = "None" ] || fail "the prefix is not None"
[ "$($INNER show -gv prefix2)" = "None" ] || fail "prefix2 is not None"

$OUTER new-session -d -s outer -x 200 -y 30 "$INNER attach -t alpha" ||
	exit 1
$OUTER set -g status off || exit 1
at alpha

keys C-b
keys "("
at alpha

keys "]"
at beta
keys "]"
at gamma
keys "]"
at home
keys "]"
at alpha
keys "["
at home
keys "["
at gamma
keys "["
at beta

keys q
wait_for '[ -z "$(client_session)" ]' "q did not detach the client"
[ "$($INNER list-sessions -F x | wc -l)" -eq 5 ] ||
	fail "q did not keep the sessions"

exit 0
