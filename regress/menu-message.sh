#!/bin/sh

# With the status line off, a message is shown on the last line of the
# terminal, over a menu that reaches it: the message is drawn after menus in
# the window. The terminal is a pane of a second server.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest$$ -f/dev/null"
TMUX2="$TEST_TMUX -Ltest2$$ -f/dev/null"
trap '$TMUX kill-server 2>/dev/null; $TMUX2 kill-server 2>/dev/null' 0 1 15

$TMUX new -d -x 80 -y 20 'sleep 1000' || exit 1
$TMUX set -g status off || exit 1
$TMUX set -g side-status off || exit 1
$TMUX2 new -d -x 80 -y 20 "unset TMUX; exec $TMUX attach" || exit 1
$TMUX2 set -g status off || exit 1
n=0
while [ -z "$($TMUX lsc 2>/dev/null)" ]; do
	n=$((n + 1))
	[ $n -gt 100 ] && exit 1
	sleep 0.1
done
C=$($TMUX lsc -F '#{client_name}')

$TMUX display-menu -c "$C" -x 0 -y '#{window_height}' one 1 '' two 2 '' ||
	exit 1
sleep 0.3
$TMUX2 capture-pane -p | grep -q "one" || {
	echo "the menu is not shown"
	exit 1
}
$TMUX display-message -c "$C" -d 0 "a-message-over-the-menu" || exit 1
sleep 0.3
$TMUX2 capture-pane -p | tail -1 | grep -q "^a-message-over-the-menu" || {
	echo "the menu covers the message: $($TMUX2 capture-pane -p | tail -1)"
	exit 1
}
exit 0
