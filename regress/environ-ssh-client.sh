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
SHELL=/bin/sh
TERM=screen
unset ENV
export SHELL TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"
DIR=$(test_tmpdir) || exit 1
HOME=$DIR/home
TMUX_TMPDIR=$DIR
AMUX_GITHUB_SOCKET=$DIR/github.sock
AMUX_GITHUB_DB=$DIR/github.db
export HOME TMUX_TMPDIR AMUX_GITHUB_SOCKET AMUX_GITHUB_DB
mkdir -p "$HOME"
OUT=$DIR/env

cleanup()
{
	stop_server $TMUX || exit 1
	stop_server $TMUX2 || exit 1
	rm -rf "$DIR"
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
	"$@" $TMUX new-window -d -t main "env | grep '^SSH_\\(CLIENT\\|CONNECTION\\|TTY\\)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
	    fail "could not open window"
	wait_until test -f "$OUT" || fail "pane did not write its environment"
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

out=$(pane_ssh env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY)
[ -z "$out" ] || fail "local client: pane sees SSH variables: '$out'"

# --- an SSH client attaches ----------------------------------------------
stop_server $TMUX2 || exit 1
wait_for_clients 0 $TMUX || fail "local client did not detach"

$TMUX2 new-session -d -s ssh -x 90 -y 30 \
	"env SSH_CLIENT='10.0.0.3 50001 22' SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 $TMUX attach -t main" \
	|| fail "could not start SSH client"
wait_for_clients 1 $TMUX || fail "SSH client did not attach"

out=$(pane_ssh env SSH_CLIENT='10.0.0.3 50001 22' \
    SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8)
want="SSH_CLIENT=10.0.0.3 50001 22 SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 "
[ "$out" = "$want" ] || fail "SSH client: expected '$want' but got '$out'"

# Both clients stay attached to the same session. F6 opens a detached window
# from the client whose terminal received the key.
$TMUX bind-key -T root F6 new-window -d -t main \
    "env | grep '^SSH_\\(CLIENT\\|CONNECTION\\|TTY\\)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F6"
$TMUX2 new-session -d -s local -x 90 -y 30 \
    "env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $TMUX attach -t main" ||
    fail "could not start second local client"
wait_for_clients 2 $TMUX || fail "both clients did not attach"

for client in ssh local ssh local; do
    rm -f "$OUT"
    $TMUX2 send-keys -t "$client" F6 || fail "could not send F6 to $client"
    wait_until test -f "$OUT" || fail "$client did not open a window"
    out=$(tr '\n' ' ' <"$OUT")
    if [ "$client" = ssh ]; then
        [ "$out" = "$want" ] || fail "simultaneous SSH client: expected '$want' but got '$out'"
    else
        [ -z "$out" ] || fail "simultaneous local client: pane sees SSH variables: '$out'"
    fi
done

$TMUX bind-key -T root F7 new-window -d -t main -e SSH_CLIENT=explicit \
    "env | grep '^SSH_\\(CLIENT\\|CONNECTION\\|TTY\\)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F7"
rm -f "$OUT"
$TMUX2 send-keys -t ssh F7 || fail "could not send F7 to ssh"
wait_until test -f "$OUT" || fail "SSH client did not open an explicit environment window"
out=$(tr '\n' ' ' <"$OUT")
explicit="SSH_CLIENT=explicit SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 "
[ "$out" = "$explicit" ] || fail "explicit -e: expected '$explicit' but got '$out'"

# new-session builds the first pane's environment itself, so -e and -E
# must hold there too.
$TMUX bind-key -T root F8 new-session -d -s explicit-new -e SSH_CLIENT=explicit \
    "env | grep '^SSH_\\(CLIENT\\|CONNECTION\\|TTY\\)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F8"
rm -f "$OUT"
$TMUX2 send-keys -t ssh F8 || fail "could not send F8 to ssh"
wait_until test -f "$OUT" || fail "SSH client did not open an explicit new session"
out=$(tr '\n' ' ' <"$OUT")
[ "$out" = "$explicit" ] || fail "new-session -e: expected '$explicit' but got '$out'"

$TMUX bind-key -T root F9 new-session -dE -s no-update-new \
    "env | grep '^SSH_\\(CLIENT\\|CONNECTION\\|TTY\\)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F9"
rm -f "$OUT"
$TMUX2 send-keys -t local F9 || fail "could not send F9 to local"
wait_until test -f "$OUT" || fail "local client did not open a -E new session"
out=$(tr '\n' ' ' <"$OUT")
server="SSH_CLIENT=10.0.0.1 50000 22 SSH_CONNECTION=10.0.0.1 50000 10.0.0.2 22 SSH_TTY=/dev/pts/9 "
[ "$out" = "$server" ] || fail "new-session -E: expected '$server' but got '$out'"

$TMUX set -g update-environment "SSH_CONNECTION SSH_TTY" || fail "could not set update-environment"
$TMUX set-environment -g SSH_CLIENT kept || fail "could not set global environment"
$TMUX set-environment -u -t main SSH_CLIENT || fail "could not unset session environment"
rm -f "$OUT"
$TMUX2 send-keys -t local F6 || fail "could not send F6 to local"
wait_until test -f "$OUT" || fail "local client did not open a window"
out=$(tr '\n' ' ' <"$OUT")
[ "$out" = "SSH_CLIENT=kept " ] || fail "custom update-environment: expected SSH_CLIENT=kept but got '$out'"

$TMUX set -g update-environment "SSH_CLIENT SSH_CONNECTION SSH_TTY" || fail "could not reset update-environment"
$TMUX set-environment -g SSH_CLIENT manual || fail "could not set global environment"
$TMUX set-environment -g SSH_CONNECTION manual || fail "could not set global environment"
$TMUX set-environment -g SSH_TTY manual || fail "could not set global environment"
$TMUX set-environment -u -t main SSH_CLIENT || fail "could not unset session environment"
$TMUX set-environment -u -t main SSH_CONNECTION || fail "could not unset session environment"
$TMUX set-environment -u -t main SSH_TTY || fail "could not unset session environment"
$TMUX2 new-session -d -s no-update -x 90 -y 30 \
    "env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $TMUX attach -E -t main" ||
    fail "could not start -E client"
wait_for_clients 3 $TMUX || fail "-E client did not attach"
rm -f "$OUT"
$TMUX2 send-keys -t no-update F6 || fail "could not send F6 to -E client"
wait_until test -f "$OUT" || fail "-E client did not open a window"
out=$(tr '\n' ' ' <"$OUT")
[ "$out" = "SSH_CLIENT=manual SSH_CONNECTION=manual SSH_TTY=manual " ] ||
    fail "attach -E: expected session SSH variables but got '$out'"

echo "PASS: local and SSH clients receive their own SSH variables"
cleanup
exit 0
