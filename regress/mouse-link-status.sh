#!/bin/sh

# Issue #27: with the split status layout the pane starts below the top part
# of the status line, so a Ctrl+click opens the link on the row clicked.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -LtestA$$ -f/dev/null"
TMUX2="$TEST_TMUX -LtestB$$ -f/dev/null"

cleanup()
{
	$TMUX kill-server >/dev/null 2>&1
	$TMUX2 kill-server >/dev/null 2>&1
	[ -n "$TMP" ] && rm -rf "$TMP"
}
fail()
{
	echo "$1"
	cleanup
	exit 1
}

# mouse BUTTON COL ROW [m]
mouse()
{
	$TMUX2 send-keys -t "$OUTER" -l \
	    "$(printf '\033[<%s;%s;%s%s' "$1" "$2" "$3" "${4:-M}")"
	sleep 0.3
}

TMP=
cleanup
TMP=$(mktemp -d) || exit 1
mkdir "$TMP/bin" || exit 1
for opener in xdg-open open; do
	printf '#!/bin/sh\necho "$1" >>%s/opened\n' "$TMP" >"$TMP/bin/$opener"
	chmod +x "$TMP/bin/$opener"
done
PATH=$TMP/bin:$PATH
export PATH

cat >"$TMP/app.sh" <<APP
stty raw -echo
printf 'https://example.com/first\r\n'
printf 'https://example.com/second\r\n'
printf '\033[?1002h\033[?1006h'
exec cat >$TMP/app.in
APP

$TMUX new-session -d -s t -x 60 -y 16 "sh $TMP/app.sh" || fail "no session"
$TMUX set -g status 3
$TMUX set -g status-position split
$TMUX set -g side-status off
$TMUX set -g mouse on
$TMUX2 new-session -d -x 60 -y 16 "$TMUX attach -t t" || fail "no outer"
$TMUX2 set -g status off
OUTER=$($TMUX2 list-panes -F '#{pane_id}' | head -1)
sleep 1
[ "$($TMUX display -pt t '#{mouse_any_flag}')" = 1 ] ||
	fail "application did not take the mouse"

# The split status takes two rows at the top, so the second pane row is the
# fourth row of the client.
mouse 16 5 4
mouse 16 5 4 m
sleep 1
[ "$(cat "$TMP/opened" 2>/dev/null)" = "https://example.com/second" ] ||
	fail "Ctrl+click opened: $(cat "$TMP/opened" 2>/dev/null)"

# The bottom status line of the split layout reports its own line and range.
$TMUX set -g 'status-format[2]' '#[range=user|bottom]BOTTOM BOTTOM#[norange]' ||
	fail "no status format"
$TMUX bind -n MouseDown1Status run-shell \
    "printf '%s' '#{mouse_status_line} #{mouse_status_range}' >$TMP/sl" ||
	fail "no binding"
mouse 0 3 16
sleep 0.5
[ "$(cat "$TMP/sl" 2>/dev/null)" = "2 bottom" ] ||
	fail "bottom status reported: $(cat "$TMP/sl" 2>/dev/null)"
[ -s "$TMP/app.in" ] &&
	fail "Ctrl+click reached the application"

cleanup
exit 0
