#!/bin/sh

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
INNER="$TEST_TMUX -Linner$$ -f/dev/null"
OUTER="$TEST_TMUX -Louter$$ -f/dev/null"

cleanup()
{
	$OUTER kill-server >/dev/null 2>&1
	$INNER kill-server >/dev/null 2>&1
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
	$OUTER capture-pane -pt outer:0.0 -S9 -E9
}

prompt_closed()
{
	! bottom_row | grep -q Z
}

$INNER new-session -d -s inner -x40 -y10 'sh -c "seq 50; exec sleep 100"' || exit 1
$INNER set -g status off || exit 1
$INNER set -as terminal-features ",*:sync" || exit 1
$INNER set -g side-status off || exit 1
$INNER set -g window-size manual || exit 1
$INNER setw pane-scrollbars-position left || exit 1
$INNER setw pane-scrollbars-timeout 60000 || exit 1
$OUTER new-session -d -s outer -x40 -y10 'sleep 100' || exit 1
$OUTER set -g status off || exit 1
$OUTER set -g side-status off || exit 1
$OUTER respawn-pane -k -t outer:0.0 "$INNER attach -t inner" || exit 1
wait_for_clients 1 $INNER || fail 'inner client did not attach'
CLIENT=$($INNER list-clients -F '#{client_name}') || exit 1
for mode in auto-hide modal; do
	$INNER setw pane-scrollbars "$mode" || exit 1
	$INNER copy-mode -H || exit 1
	$INNER send-keys -X history-top || exit 1
	$INNER send-keys -X page-down || exit 1
	$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/open-$mode'" || exit 1
	$INNER command-prompt -b -P -I Z -t "$CLIENT" || exit 1
	wait_until redraw_complete Z "$DIR/open-$mode" || fail "$mode: prompt output not completed"
	$OUTER pipe-pane -t outer:0.0 || exit 1
	case $(bottom_row) in
		:Z*) ;;
		*) fail "$mode: default prompt hidden by scrollbar: $(bottom_row)" ;;
	esac
	$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/redraw-$mode'" || exit 1
	$INNER refresh-client -t "$CLIENT" || exit 1
	wait_until redraw_complete Z "$DIR/redraw-$mode" || fail "$mode: redraw output not received"
	case $(bottom_row) in
		:Z*) ;;
		*) fail "$mode: default prompt hidden after redraw: $(bottom_row)" ;;
	esac
	$OUTER pipe-pane -t outer:0.0 || exit 1
	$OUTER send-keys -t outer:0.0 Escape || exit 1
	wait_until prompt_closed || fail "$mode: prompt did not close"
	$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/open-wide-$mode'" || exit 1
	$INNER command-prompt -b -P -p '中' -I Z -t "$CLIENT" || exit 1
	wait_until redraw_complete Z "$DIR/open-wide-$mode" || fail "$mode: wide prompt output not completed"
	$OUTER pipe-pane -t outer:0.0 || exit 1
	case $(bottom_row) in
		'中 Z'*) ;;
		*) fail "$mode: wide prompt hidden by scrollbar: $(bottom_row)" ;;
	esac
	$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/redraw-wide-$mode'" || exit 1
	$INNER refresh-client -t "$CLIENT" || exit 1
	wait_until redraw_complete Z "$DIR/redraw-wide-$mode" || fail "$mode: wide redraw output not received"
	case $(bottom_row) in
		'中 Z'*) ;;
		*) fail "$mode: wide prompt hidden after redraw: $(bottom_row)" ;;
	esac
	$OUTER pipe-pane -t outer:0.0 || exit 1
	$OUTER send-keys -t outer:0.0 Escape || exit 1
	wait_until prompt_closed || fail "$mode: wide prompt did not close"
	$INNER send-keys -X cancel || exit 1
	echo "$mode: prompt visible before and after redraw"
done


$INNER new-window -n damage 'printf OUTSIDE; exec sleep 100' || exit 1
$INNER setw pane-scrollbars auto-hide || exit 1
$INNER setw pane-scrollbars-position left || exit 1
$INNER setw pane-scrollbars-timeout 60000 || exit 1
RIGHT=$($INNER split-window -h -l 20 -PF '#{pane_id}' \
    "sh -c 'stty -echo; read ignored; printf \"\\033]4;1;rgb:11/22/33\\033\\\\DAMAGE\"; exec sleep 100'") || exit 1
RIGHT_X=$($INNER display -pt "$RIGHT" '#{pane_left}') || exit 1
FLOAT=$($INNER new-pane -d -PF '#{pane_id}' -x 12 -y 6 -X "$((RIGHT_X - 2))" -Y 3 \
    'sh -c "seq 50; exec sleep 100"') || exit 1
FLOAT_X=$($INNER display -pt "$FLOAT" '#{pane_left}') || exit 1
[ "$RIGHT_X" -eq "$((FLOAT_X + 1))" ] || fail 'damage does not cross the wide character'
ROW=$($INNER display -pt "$FLOAT" '#{e|+:#{pane_top},#{pane_height}}') || exit 1
ROW=$((ROW - 1))
float_row()
{
	$OUTER capture-pane -pt outer:0.0 -S"$ROW" -E"$ROW"
}
wait_for_text OUTSIDE $OUTER capture-pane -pt outer:0.0 || fail 'damage window not displayed'
$INNER select-pane -t "$FLOAT" || exit 1
$INNER copy-mode -H -t "$FLOAT" || exit 1
$INNER send-keys -t "$FLOAT" -X history-top || exit 1
$INNER send-keys -t "$FLOAT" -X page-down || exit 1
$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/damage-open'" || exit 1
$INNER command-prompt -b -P -p '中' -I Z -t "$CLIENT" || exit 1
wait_until redraw_complete Z "$DIR/damage-open" || fail 'damage prompt output not completed'
wait_for_text '中 Z' float_row || fail "damage prompt not visible: $(float_row)"
$OUTER pipe-pane -O -t outer:0.0 "cat >'$DIR/damage'" || exit 1
$INNER send-keys -t "$RIGHT" Enter || exit 1
wait_until redraw_complete DAMAGE "$DIR/damage" || fail 'partial redraw output not completed'
! grep -q OUTSIDE "$DIR/damage" || fail 'damage caused a full redraw'
case $(float_row) in
	*'中 Z'*) ;;
	*) fail "wide prompt hidden after partial redraw: $(float_row)" ;;
esac
echo 'partial redraw: wide prompt visible'

exit 0
