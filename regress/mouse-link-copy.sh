#!/bin/sh

# Issue #27: links and drag copy should work as in a plain terminal.
#
# - An application's OSC 52 copy reaches the clipboard (set-clipboard on).
# - Shift+drag selects and copies with amux even when the application has
#   the mouse, and the application gets none of it.
# - Ctrl+click opens the link under the mouse (OSC 8 or plain URL, including
#   one wrapped over two rows) and is not passed to the application. What the
#   opener prints does not cover the pane, so later clicks still work.
# - A URL ends at a space (also a full-width one or one left at the end of a
#   wrapped row, or after a wide character moved to the next row), keeps a
#   closing bracket that has its opening one and a trailing ! or ?.
# - Open in the pane menu passes the URL unchanged to the opener.
# - Applications cannot read the clipboard by default (get-clipboard off).
#
# A real client is attached inside an outer tmux pane and mouse sequences are
# written to it, as in format-mouse.sh.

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
TMP=$(mktemp -d)
mkdir "$TMP/bin"
for opener in xdg-open open; do
	printf '#!/bin/sh\necho "$1" >>%s/opened\necho Opening in existing browser session.\necho warn >&2\n' \
	    "$TMP" >"$TMP/bin/$opener"
	chmod +x "$TMP/bin/$opener"
done
PATH=$TMP/bin:$PATH
export PATH

[ "$($TMUX -f/dev/null start \; show -sv set-clipboard)" = on ] ||
	fail "set-clipboard default is not on"
[ "$($TMUX -f/dev/null start \; show -sv get-clipboard)" = off ] ||
	fail "get-clipboard default is not off"
$TMUX kill-server >/dev/null 2>&1

cat >"$TMP/app.sh" <<EOF
stty raw -echo
printf 'SHIFTTEXT here\r\n'
printf 'see https://example.com/plain, ok\r\n'
printf 'link \033]8;;https://example.com/osc8\033\\\\LINK8\033]8;;\033\\\\ end\r\n'
printf '%30shttps://example.com/wrapped/0123456789abcdef\r\n'
printf '%38shttps://example.com/a suffix\r\n'
printf 'https://example.com/b\343\200\200x\r\n'
printf '(https://example.com/Go_(game)), (https://example.com/c).\r\n'
printf 'https://example.com/q?a=1&b=2;c\r\n'
printf 'https://example.com/Hello!\r\n'
printf '\343\200\200https://example.com/space\r\n'
printf '%39shttps://example.com/\346\227\245\346\234\254\r\n'
printf '\033[?1002h\033[?1006h'
exec cat >$TMP/app.in
EOF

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

$TMUX run-shell -t t "printf '\\033]52;c;QVBQQ09QWQ==\\007' >#{pane_tty}"
sleep 0.5
[ "$($TMUX show-buffer 2>/dev/null)" = APPCOPY ] ||
	fail "application OSC 52 copy did not reach a buffer"

mouse 4 1 1
mouse 36 5 1
mouse 36 10 1
mouse 4 10 1 m
sleep 0.5
[ "$($TMUX show-buffer 2>/dev/null)" = SHIFTTEXT ] ||
	fail "Shift+drag did not copy: '$($TMUX show-buffer 2>/dev/null)'"
[ -s "$TMP/app.in" ] &&
	fail "Shift+drag reached the application: $(od -c "$TMP/app.in")"

# A second and third Shift+drag soon after the first are not passed on either.
$TMUX2 send-keys -t "$OUTER" -l "$(printf '\033[<4;1;1M\033[<36;5;1M\033[<4;5;1m\033[<4;1;1M\033[<36;5;1M\033[<4;5;1m\033[<4;1;1M\033[<36;5;1M\033[<4;5;1m')"
sleep 1
[ -s "$TMP/app.in" ] &&
	fail "quick Shift+drags reached the application: $(od -c "$TMP/app.in")"

: >"$TMP/app.in"
mouse 16 10 2
mouse 16 10 2 m
mouse 16 10 3
mouse 16 10 3 m
mouse 16 55 4
mouse 16 55 4 m
mouse 16 5 5
mouse 16 5 5 m
mouse 16 45 6
mouse 16 45 6 m
mouse 16 5 8
mouse 16 5 8 m
mouse 16 5 9
mouse 16 5 9 m
mouse 16 40 9
mouse 16 40 9 m
mouse 16 20 11
mouse 16 20 11 m
mouse 16 50 13
mouse 16 50 13 m
mouse 16 2 14
mouse 16 2 14 m
sleep 1
cat >"$TMP/expected" <<EOF
https://example.com/plain
https://example.com/osc8
https://example.com/wrapped/0123456789abcdef
https://example.com/wrapped/0123456789abcdef
https://example.com/a
https://example.com/b
https://example.com/Go_(game)
https://example.com/c
https://example.com/Hello!
https://example.com/日本
https://example.com/日本
EOF
cmp -s "$TMP/expected" "$TMP/opened" ||
	fail "Ctrl+click opened: $(cat "$TMP/opened" 2>/dev/null)"
[ "$($TMUX display -pt t '#{pane_in_mode}')" = 0 ] ||
	fail "opener output put the pane in a mode"
[ -s "$TMP/app.in" ] &&
	fail "Ctrl+click on a link reached the application"

for at in "4 2" "3 16" "3 7" "2 12"; do
	: >"$TMP/app.in"
	mouse 16 $at
	mouse 16 $at m
	sleep 0.5
	[ -s "$TMP/app.in" ] ||
		fail "Ctrl+click off a link at $at did not reach the application"
done
cmp -s "$TMP/expected" "$TMP/opened" ||
	fail "Ctrl+click off a link opened: $(cat "$TMP/opened")"

mouse 10 5 10
$TMUX2 send-keys -t "$OUTER" o
sleep 1
echo 'https://example.com/q?a=1&b=2;c' >>"$TMP/expected"
cmp -s "$TMP/expected" "$TMP/opened" ||
	fail "Open in the pane menu opened: $(tail -1 "$TMP/opened")"

cleanup
exit 0
