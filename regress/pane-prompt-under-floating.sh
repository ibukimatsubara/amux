#!/bin/sh

# A pane prompt (command-prompt -P) on a tiled pane is drawn on the pane's
# bottom row. Where a floating pane covers that row, the floating pane must
# stay visible, both when the prompt opens and after a full redraw.

. ./regress-common.inc

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
DIR=$(test_tmpdir) || exit 1
HOME=$DIR
TMUX_TMPDIR=$DIR
export HOME TMUX_TMPDIR
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

cleanup()
{
	$TMUX2 kill-server >/dev/null 2>&1
	$TMUX kill-server >/dev/null 2>&1
	cd /
	rm -rf "$DIR"
}
trap cleanup 0 1 15

fail()
{
	echo "$*" >&2
	exit 1
}

redraw_complete()
{
	[ -f "$2" ] || return 1
	perl -0777 -e '
		$needle = shift;
		$data = <>;
		exit($data =~ /\e\[\?2026h(?:(?!\e\[\?2026l).)*\Q$needle\E(?:(?!\e\[\?2026l).)*\e\[\?2026l/s ? 0 : 1);
	' "$1" "$2"
}

bottom_row()
{
	$TMUX2 capture-pane -pt outer:0.0 -S9 -E9
}

prompt_and_floating()
{
	bottom_row | grep -q 'PROMPTXXXXXXXX.*FFFFFFFFFFFFFF'
}

$TMUX new-session -d -s inner -x 40 -y 10 'exec sleep 100' || exit 1
$TMUX set -g status off || exit 1
$TMUX set -as terminal-features ",*:sync" || exit 1
$TMUX set -g window-size manual || exit 1
$TMUX set -g side-status off || exit 1
TILED=$($TMUX display -p -t inner '#{pane_id}') || exit 1
FLOAT=$($TMUX new-pane -d -t inner -PF '#{pane_id}' -x 16 -y 6 -X 20 -Y 5 \
    "sh -c 'i=0; while [ \$i -lt 10 ]; do printf \"\\\\nFFFFFFFFFFFFFF\"; \
i=\$((i+1)); done; exec sleep 100'") || exit 1

$TMUX2 new-session -d -s outer -x 40 -y 10 'sleep 100' || exit 1
$TMUX2 set -g status off || exit 1
$TMUX2 set -g side-status off || exit 1
$TMUX2 respawn-pane -k -t outer:0.0 "$TMUX attach -t inner" || exit 1
wait_for_clients 1 $TMUX || fail "inner client did not attach"
CLIENT=$($TMUX list-clients -F '#{client_name}') || exit 1

Y=$($TMUX display -p -t "$FLOAT" '#{pane_top}') || exit 1
H=$($TMUX display -p -t "$FLOAT" '#{pane_height}') || exit 1
[ $((Y + H)) -ge 10 ] || fail "floating pane does not reach the bottom row"
wait_for_text FFFFFFFFFFFFFF bottom_row ||
    fail "floating pane not on the bottom row before the prompt"

$TMUX select-pane -t "$TILED" || exit 1
$TMUX command-prompt -b -P -t "$CLIENT" \
    -p PROMPTXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX 'display -p %%' || exit 1
wait_for_text PROMPTX bottom_row || fail "prompt not on the bottom row"
prompt_and_floating ||
    fail "prompt covered the floating pane: $(bottom_row)"

$TMUX2 pipe-pane -O -t outer:0.0 "cat >'$DIR/redraw'" || exit 1
$TMUX refresh-client -t "$CLIENT" || exit 1
wait_until redraw_complete PROMPTX "$DIR/redraw" || fail "redraw output not received"
prompt_and_floating ||
    fail "prompt or floating pane lost after redraw: $(bottom_row)"

exit 0
