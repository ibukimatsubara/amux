#!/bin/sh

. ./regress-common.inc

# A server started from an SSH login keeps SSH_CLIENT, SSH_CONNECTION and
# SSH_TTY in its global environment. When a local terminal attaches later, a
# new pane must not see them: tools such as agy read SSH_CLIENT to decide they
# run over SSH and then skip the OS keyring, so they appear logged out (#28).
# When an SSH client attaches, the pane must still see them.
#
# As in environ-update.sh, a second server hosts the pane that runs the
# attaching client, so its environment can be controlled.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
OUT=$(mktemp)

cleanup()
{
	stop_server $TMUX || exit 1
	stop_server $TMUX2 || exit 1
	rm -f "$OUT"
}
fail()
{
	echo "$1"
	cleanup
	exit 1
}

# pane_ssh
#
# Open a window in the session and print the SSH variables its pane sees.
pane_ssh()
{
	rm -f "$OUT"
	$TMUX new-window -d -t main "env >$OUT.tmp; mv $OUT.tmp $OUT" ||
	    fail "could not open window"
	wait_until test -s "$OUT" || fail "pane did not write its environment"
	grep '^SSH_\(CLIENT\|CONNECTION\|TTY\)=' "$OUT" | sort | tr '\n' ' '
}

stop_server $TMUX || exit 1
stop_server $TMUX2 || exit 1

env SSH_CLIENT="10.0.0.1 50000 22" \
    SSH_CONNECTION="10.0.0.1 50000 10.0.0.2 22" SSH_TTY=/dev/pts/9 \
    $TMUX new-session -d -s main -x 80 -y 24 || exit 1

# --- a local client attaches ---------------------------------------------
$TMUX2 new-session -d -x 90 -y 30 \
	"env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $TMUX attach -t main" \
	|| fail "could not start local client"
wait_for_clients 1 $TMUX || fail "local client did not attach"

out=$(pane_ssh)
[ -z "$out" ] || fail "local client: pane sees SSH variables: '$out'"

# --- an SSH client attaches ----------------------------------------------
stop_server $TMUX2 || exit 1
wait_for_clients 0 $TMUX || fail "local client did not detach"

$TMUX2 new-session -d -x 90 -y 30 \
	"env SSH_CLIENT='10.0.0.3 50001 22' SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 $TMUX attach -t main" \
	|| fail "could not start SSH client"
wait_for_clients 1 $TMUX || fail "SSH client did not attach"

out=$(pane_ssh)
want="SSH_CLIENT=10.0.0.3 50001 22 SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 "
[ "$out" = "$want" ] || fail "SSH client: expected '$want' but got '$out'"

cleanup
exit 0
