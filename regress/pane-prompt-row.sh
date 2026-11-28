#!/bin/sh

# With amux's own defaults (status-position split), a pane prompt is drawn on
# the pane's bottom row, the row its cursor and mouse clicks use.

. ./regress-common.inc

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f$(readlink -f upstream.conf)"

cleanup()
{
	$TMUX2 kill-server >/dev/null 2>&1
	$TMUX kill-server >/dev/null 2>&1
}
trap cleanup 0 1 15

fail()
{
	echo "$*" >&2
	$TMUX2 capture-pane -pt outer:0.0 >&2
	exit 1
}

$TMUX new-session -d -s inner -x 60 -y 12 'exec sleep 100' || exit 1
$TMUX2 new-session -d -s outer -x 60 -y 12 'sleep 100' || exit 1
$TMUX2 set -g status off || exit 1
$TMUX2 respawn-pane -k -t outer:0.0 "$TMUX attach -t inner" || exit 1
wait_for_clients 1 $TMUX || fail "inner client did not attach"
CLIENT=$($TMUX list-clients -F '#{client_name}') || exit 1

$TMUX command-prompt -b -P -t "$CLIENT" -p PROMPTX -I abcdef \
    'set -g @prompt_input "%%"' || exit 1
# Rows 0 and 1 are the header and project rows and row 11 is the status row,
# so the pane's bottom row is row 10.
bottom=10
wait_for_text PROMPTX $TMUX2 capture-pane -pt outer:0.0 -S$bottom -E$bottom ||
    fail "prompt not on the pane's bottom row ($bottom)"
wait_for_output "1 $bottom" $TMUX2 display -pt outer:0.0 \
    '#{cursor_flag} #{cursor_y}' || fail "cursor not on the prompt row"

exit 0
