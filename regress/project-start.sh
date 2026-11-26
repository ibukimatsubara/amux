#!/bin/sh

# Starting amux opens the home (#86) instead of the session with no project
# that plain amux creates, and that session is closed, so ] and [ work from the
# start (#46). This holds each time amux starts, also after q while the server
# keeps running.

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
for r in alpha beta; do
	mkdir -p "$HOME/Code/$r"
done
INNER="$TEST_TMUX -Lstart-inner -f/dev/null"
OUTER="$TEST_TMUX -Lstart-outer -f/dev/null"

fail()
{
	echo "$*" >&2
	$INNER list-clients -F '#{client_session}' >&2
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

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

$INNER new-session -d -s setup "exec sleep 100" || exit 1
for r in alpha beta; do
	$INNER project add "$HOME/Code/$r" || fail "project add $r failed"
	wait_for "$INNER has-session -t $r 2>/dev/null" "no $r session"
done
$INNER kill-server
wait_for "! $INNER has-session 2>/dev/null" "the server did not stop"

$OUTER new-session -d -s outer -x 200 -y 30 "$INNER new-session" || exit 1
wait_for '[ "$(client_session)" = home ]' "amux did not start on the home"
wait_for "! $INNER has-session -t 0 2>/dev/null" \
	"the session with no project was not closed"

# The home opens before amux-todo has sent the projects.
wait_for "$INNER has-session -t alpha 2>/dev/null" "no alpha session"
$OUTER send-keys -t outer "]"
wait_for '[ "$(client_session)" = alpha ]' "] did not move to the first project"

$OUTER send-keys -t outer q
wait_for '[ -z "$(client_session)" ]' "q did not detach"
$OUTER kill-server
$OUTER new-session -d -s outer -x 200 -y 30 "$INNER new-session" || exit 1
wait_for '[ "$(client_session)" = home ]' \
	"starting amux again did not open the home"
wait_for '[ "$($INNER list-sessions -F x | wc -l)" -eq 3 ]' \
	"starting amux again left a session with no project"

# Attaching to a session the user made keeps the client there.
$INNER new-session -d -s work "exec sleep 1000" || exit 1
$OUTER send-keys -t outer q
wait_for '[ -z "$(client_session)" ]' "q did not detach"
$OUTER kill-server
$OUTER new-session -d -s outer -x 200 -y 30 "$INNER attach -t work" || exit 1
wait_for '[ "$(client_session)" = work ]' "attach did not reach work"
# Past amux-todo's reconnect, which q can cause.
sleep 2
[ "$(client_session)" = work ] || fail "attaching to work moved the client"

# A client that switched to work stays there when amux-todo reconnects.
$INNER switch-client -t alpha || exit 1
$INNER switch-client -t work || exit 1
SOCK=$DIR/amux-$(id -u)/todo.sock
TODO=$(/usr/sbin/lsof -t "$SOCK" 2>/dev/null | head -1)
[ -n "$TODO" ] || fail "no amux-todo for this server"
kill "$TODO"
wait_for '! /usr/sbin/lsof -t "$SOCK" 2>/dev/null | grep -q "^$TODO\$"' \
	"amux-todo did not stop"
(amux-todo serve >/dev/null 2>&1 &)
# amux retries the connection every second.
sleep 2
[ "$(client_session)" = work ] || fail "reconnecting moved the client from work"
$INNER has-session -t work 2>/dev/null || fail "work was closed"

exit 0
