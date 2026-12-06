#!/bin/sh

. ./regress-common.inc

PATH=/bin:/usr/bin
SHELL=/bin/sh
TERM=screen
unset ENV
export SHELL TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
INNER="$TEST_TMUX -Lexplicit-inner$$ -f/dev/null"
OUTER="$TEST_TMUX -Lexplicit-outer$$ -f/dev/null"
DIR=$(test_tmpdir) || exit 1
HOME=$DIR/home
TMUX_TMPDIR=$DIR
AMUX_GITHUB_SOCKET=$DIR/github.sock
AMUX_GITHUB_DB=$DIR/github.db
export HOME TMUX_TMPDIR AMUX_GITHUB_SOCKET AMUX_GITHUB_DB
mkdir -p "$HOME"
OUT=$DIR/env
failures=0

cleanup()
{
	stop_server $OUTER
	stop_server $INNER
	rm -rf "$DIR"
}
trap cleanup 0 1 15

fail()
{
	echo "$*" >&2
	exit 1
}

check_window()
{
	client=$1
	key=$2
	want=$3
	label=$4
	rm -f "$OUT"
	$OUTER send-keys -t "$client" "$key" || fail "could not send $key to $client"
	wait_until test -f "$OUT" || fail "$label did not open a window"
	out=$(tr '\n' ' ' <"$OUT")
	if [ "$out" = "$want" ]; then
		echo "PASS: $label"
	else
		echo "FAIL: $label: expected '$want' but got '$out'"
		failures=$((failures + 1))
	fi
}

env SSH_CLIENT="10.0.0.1 50000 22" \
    SSH_CONNECTION="10.0.0.1 50000 10.0.0.2 22" SSH_TTY=/dev/pts/9 \
    $INNER new-session -d -s main -x 80 -y 24 "exec sleep 1000" ||
    fail "could not start SSH server"

$INNER bind-key -T root F5 new-session -s explicit -e SSH_CLIENT=explicit \
    "exec sleep 1000" || fail "could not bind F5"
$INNER bind-key -T root F6 new-window -d -t explicit \
    "env | grep -E '^SSH_(CLIENT|CONNECTION|TTY)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F6"
$INNER bind-key -T root F7 new-window -d -t main \
    "env | grep -E '^SSH_(CLIENT|CONNECTION|TTY)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "could not bind F7"

$OUTER new-session -d -s local -x 90 -y 30 \
    "env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $INNER attach -t main" ||
    fail "could not start local client"
wait_for_clients 1 $INNER || fail "local client did not attach"
$OUTER send-keys -t local F5 || fail "could not create explicit session"
wait_for_output explicit $INNER list-clients -F '#{client_session}' ||
    fail "local client did not switch to explicit session"
check_window local F6 "SSH_CLIENT=explicit " "new-session -e in second window"

$OUTER new-session -d -s ssh -x 90 -y 30 \
    "env SSH_CLIENT='10.0.0.3 50001 22' SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 $INNER attach -t main" ||
    fail "could not start SSH client"
wait_for_clients 2 $INNER || fail "SSH client did not attach"

rm -f "$OUT"
env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $INNER new-window -d -t main \
    "env | grep -E '^SSH_(CLIENT|CONNECTION|TTY)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "local CLI could not open a window"
wait_until test -f "$OUT" || fail "local CLI pane did not write its environment"
out=$(tr '\n' ' ' <"$OUT")
if [ -z "$out" ]; then
	echo "PASS: local CLI with SSH client attached"
else
	echo "FAIL: local CLI with SSH client attached: expected no SSH variables but got '$out'"
	failures=$((failures + 1))
fi

$OUTER new-session -d -s local-again -x 90 -y 30 \
    "env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $INNER attach -t main" ||
    fail "could not start another local client"
wait_for_clients 3 $INNER || fail "another local client did not attach"
rm -f "$OUT"
env SSH_CLIENT='10.0.0.3 50001 22' \
    SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 \
    $INNER new-window -d -t main \
    "env | grep -E '^SSH_(CLIENT|CONNECTION|TTY)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT" ||
    fail "SSH CLI could not open a window"
wait_until test -f "$OUT" || fail "SSH CLI pane did not write its environment"
out=$(tr '\n' ' ' <"$OUT")
ssh_want='SSH_CLIENT=10.0.0.3 50001 22 SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 '
if [ "$out" = "$ssh_want" ]; then
	echo "PASS: SSH CLI with local client attached"
else
	echo "FAIL: SSH CLI with local client attached: expected '$ssh_want' but got '$out'"
	failures=$((failures + 1))
fi

$INNER set-environment -t main SSH_CLIENT manual || fail "could not set SSH_CLIENT"
check_window ssh F7 \
    "SSH_CLIENT=manual SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 " \
    "explicit session value"
$INNER set-environment -rt main SSH_CONNECTION || fail "could not remove SSH_CONNECTION"
check_window ssh F7 "SSH_CLIENT=manual SSH_TTY=/dev/pts/8 " \
    "explicitly removed session value"
$INNER set-environment -ht main SSH_TTY hidden || fail "could not hide SSH_TTY"
check_window ssh F7 "SSH_CLIENT=manual " "hidden session value"

$INNER set-environment -ut main SSH_CLIENT || fail "could not unset SSH_CLIENT"
$INNER set-environment -ut main SSH_CONNECTION || fail "could not unset SSH_CONNECTION"
$INNER set-environment -ut main SSH_TTY || fail "could not unset SSH_TTY"
check_window ssh F7 "$ssh_want" "unset session values follow client"

$OUTER kill-session -t ssh || fail "could not detach SSH client"
wait_for_clients 2 $INNER || fail "SSH client did not detach"
$OUTER new-session -d -s ssh -x 90 -y 30 \
    "env SSH_CLIENT='10.0.0.3 50001 22' SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 $INNER attach -t main" ||
    fail "could not restart SSH client"
wait_for_clients 3 $INNER || fail "SSH client did not reattach"
$INNER customize-mode -t main:0 \
    -F 'CM #{?is_option,O,#{?is_environment,E,K}} #{option_name}#{environment_name}#{key}=#{option_value}#{environment_value}' \
    -f '#{==:#{environment_name},SSH_CLIENT}' || fail "could not open customize-mode"
wait_for_output 1 $INNER display-message -p -t main:0 '#{pane_in_mode}' ||
    fail "customize-mode did not open"
sleep 0.3
for key in j j j j j j Right j Enter; do
	$INNER send-keys -t main:0 "$key" || fail "could not select session environment"
done
sleep 0.3
$INNER send-keys -t main:0 C-u || fail "could not clear environment prompt"
$INNER send-keys -t main:0 -l manual || fail "could not enter environment value"
$INNER send-keys -t main:0 Enter || fail "could not save environment value"
wait_for_output SSH_CLIENT=manual $INNER show-environment -t main SSH_CLIENT ||
    fail "customize-mode did not save environment value"
$INNER send-keys -t main:0 q || fail "could not close customize-mode"
wait_for_output 0 $INNER display-message -p -t main:0 '#{pane_in_mode}' ||
    fail "customize-mode did not close"
check_window ssh F7 \
    "SSH_CLIENT=manual SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 " \
    "customize-mode session value"

[ "$failures" -eq 0 ] || exit 1
