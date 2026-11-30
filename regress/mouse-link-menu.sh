#!/bin/sh

# Issue #27: the pane menu's Open uses the link shown when the menu opened,
# even if the pane output changes behind the menu.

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
printf 'see https://a.example/x ok\r\n'
printf 'other line\r\n'
printf 'link \033]8;;https://example.com/a b'\''c"d\033\\\\TEXT\033]8;;\033\\\\ end\r\n'
printf '\033[?1002h\033[?1006h'
(
	while [ ! -f $TMP/change ]; do sleep 0.05; done
	printf '\033[1;5H\033[2Khttps://b.example/next ok\r\n'
) &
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

# Open the pane menu over the link, change the pane behind it, then choose
# Open.
mouse 10 5 1
i=0
while [ $i -lt 50 ]; do
	$TMUX2 capture-pane -p -t "$OUTER" | grep -q 'Open' && break
	sleep 0.1
	i=$((i + 1))
done
$TMUX2 capture-pane -p -t "$OUTER" | grep -q 'Open' ||
	fail "the pane menu has no Open item"
touch "$TMP/change"
i=0
while [ $i -lt 50 ]; do
	$TMUX capture-pane -p -t t | grep -q 'b.example' && break
	sleep 0.1
	i=$((i + 1))
done
$TMUX capture-pane -p -t t | grep -q 'b.example' ||
	fail "the pane did not change behind the menu"
$TMUX2 send-keys -t "$OUTER" o
sleep 1
[ "$(cat "$TMP/opened" 2>/dev/null)" = "https://a.example/x" ] ||
	fail "Open in the pane menu opened: $(cat "$TMP/opened" 2>/dev/null)"

# A link with spaces and both quote characters still arrives as one URL.
mouse 10 7 3
i=0
while [ $i -lt 50 ]; do
	$TMUX2 capture-pane -p -t "$OUTER" | grep -q 'Open' && break
	sleep 0.1
	i=$((i + 1))
done
$TMUX2 send-keys -t "$OUTER" o
sleep 1
[ "$(tail -1 "$TMP/opened")" = "https://example.com/a b'c\"d" ] ||
	fail "Open with quotes opened: $(tail -1 "$TMP/opened")"

cleanup
exit 0
