#!/bin/sh

# Issue #27: only the URL itself opens, and a Ctrl+press owns its release.
#
# - A comma or bracket next to a URL stays with the application.
# - The URL inside a Markdown link opens; its label does not.
# - A Ctrl+press on a link is not passed on when the Ctrl is released before
#   the button: nothing opens and the application gets nothing.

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
printf 'https://example.com/plain, comma\r\n'
printf '[label](https://example.com/md) tail\r\n'
printf 'prefix https://example.com/cell suffix\r\n'
printf '\345\211\215https://example.com/zen\r\n'
printf 'https://example.com/\346\227\245\346\234\254, tail\r\n'
printf 'https://example.com/\346\227\245\346\234\254\343\200\202 tail\r\n'
printf '[md](https://example.com/\346\227\245\346\234\254\357\274\201) tail\r\n'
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

# The comma and the Markdown label stay with the application.
for at in "26 1" "2 2" "25 5" "25 6" "32 7"; do
	: >"$TMP/app.in"
	mouse 16 $at
	mouse 16 $at m
	sleep 0.5
	[ -s "$TMP/app.in" ] ||
		fail "Ctrl+click at $at was swallowed"
done
[ -s "$TMP/opened" ] && fail "a click next to the URL opened it"

# The URL inside the Markdown link, one after a word, one after a wide
# character, and one containing a wide character open.
mouse 16 12 2
mouse 16 12 2 m
mouse 16 10 3
mouse 16 10 3 m
mouse 16 6 4
mouse 16 6 4 m
mouse 16 22 5
mouse 16 22 5 m
mouse 16 22 6
mouse 16 22 6 m
mouse 16 10 7
mouse 16 10 7 m
sleep 1
cat >"$TMP/expected" <<EXPECTED
https://example.com/md
https://example.com/cell
https://example.com/zen
https://example.com/日本
https://example.com/日本
https://example.com/日本！
EXPECTED
cmp -s "$TMP/expected" "$TMP/opened" ||
	fail "Ctrl+click opened: $(cat "$TMP/opened" 2>/dev/null)"

# A Ctrl+press on a link owns the release: releasing the Ctrl first still
# opens it and gives the application nothing.
: >"$TMP/app.in"
mouse 16 5 1
mouse 0 5 1 m
sleep 0.5
[ "$(tail -1 "$TMP/opened")" = "https://example.com/plain" ] ||
	fail "releasing Ctrl first did not open the link"
[ -s "$TMP/app.in" ] &&
	fail "a release without Ctrl reached the application"

# A press without Ctrl keeps the release with the application, even if Ctrl
# appears before the button is released.
: >"$TMP/app.in"
mouse 0 5 1
mouse 16 5 1 m
sleep 0.5
[ -s "$TMP/app.in" ] ||
	fail "a release with Ctrl did not reach the application"
[ "$(tail -1 "$TMP/opened")" = "https://example.com/plain" ] ||
	fail "a press without Ctrl opened a link"

# Three Ctrl+clicks in a row on links (a second and a third click) open all
# three and give the application none of them.
: >"$TMP/app.in"
before=$(wc -l <"$TMP/opened")
$TMUX2 send-keys -t "$OUTER" -l \
    "$(printf '\033[<16;5;1M\033[<16;5;1m\033[<16;10;3M\033[<16;10;3m\033[<16;5;1M\033[<16;5;1m')"
sleep 1
[ "$(wc -l <"$TMP/opened")" = $((before + 3)) ] ||
	fail "quick Ctrl+clicks opened: $(tail -3 "$TMP/opened")"
[ -s "$TMP/app.in" ] && fail "quick Ctrl+clicks reached the application"

cleanup
exit 0
