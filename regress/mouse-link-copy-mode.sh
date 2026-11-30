#!/bin/sh

# Issue #27: in copy mode the URL under the mouse is read from the backing
# grid, so a URL that wraps still opens whole.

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
printf '%30shttps://example.com/wrapped/0123456789abcdef\r\n'
printf 'plain https://example.com/plain\r\n'
printf 'tail\r\n'
printf '\033[?1002h\033[?1006h'
exec cat >$TMP/app.in
APP

$TMUX new-session -d -s t -x 60 -y 16 "sh $TMP/app.sh" || fail "no session"
$TMUX set -g status off
$TMUX set -g side-status off
$TMUX set -g mouse on
$TMUX2 new-session -d -x 60 -y 16 "$TMUX attach -t t" || fail "no outer"
$TMUX2 set -g status off
OUTER=$($TMUX2 list-panes -F '#{pane_id}' | head -1)
sleep 1
[ "$($TMUX display -pt t '#{mouse_any_flag}')" = 1 ] ||
	fail "application did not take the mouse"

wait_opened()
{
	i=0
	while [ $i -lt 100 ]; do
		[ "$(wc -l <"$TMP/opened" 2>/dev/null)" -ge "$1" ] && return 0
		sleep 0.1
		i=$((i + 1))
	done
	return 1
}

$TMUX copy-mode -t t || fail "no copy mode"
i=0
while [ $i -lt 50 ]; do
	[ "$($TMUX display -pt t '#{pane_mode}')" = "copy-mode" ] && break
	sleep 0.1
	i=$((i + 1))
done
[ "$($TMUX display -pt t '#{pane_mode}')" = "copy-mode" ] ||
	fail "copy mode did not start"
# The second row of the wrapped URL.
mouse 16 5 2
mouse 16 5 2 m
wait_opened 1 || fail "Ctrl+click in copy mode did not open"
[ "$(cat "$TMP/opened" 2>/dev/null)" = \
    "https://example.com/wrapped/0123456789abcdef" ] ||
	fail "Ctrl+click opened: $(cat "$TMP/opened" 2>/dev/null)"

# With line numbers, the margin is not part of the line, and the URL text is
# shifted by it.
$TMUX send-keys -t t -X line-numbers-on || fail "no line numbers"
sleep 0.5
# The second row is the wrapped part of the URL, so column 2 is inside the
# URL unless the line number margin is taken off.
mouse 16 2 2
mouse 16 2 2 m
sleep 0.5
[ "$(wc -l <"$TMP/opened")" = 1 ] ||
	fail "Ctrl+click on the line number opened: $(tail -1 "$TMP/opened")"
: >"$TMP/opened"
mouse 16 6 2
mouse 16 6 2 m
wait_opened 1 || fail "Ctrl+click with line numbers did not open"
sleep 0.5
[ "$(wc -l <"$TMP/opened")" = 1 ] ||
	fail "a late opener was counted: $(cat "$TMP/opened")"
[ "$(tail -1 "$TMP/opened")" = \
    "https://example.com/wrapped/0123456789abcdef" ] ||
	fail "Ctrl+click with line numbers opened: $(tail -1 "$TMP/opened")"

cleanup
exit 0
