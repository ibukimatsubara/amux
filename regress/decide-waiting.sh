#!/bin/sh

# While decisions wait for a person (state human in amux-decide), the right end
# of the header row says how many and the address of the page that answers
# them, as decide.listen gives it (#20). With none waiting it says nothing, and
# an amux-decide restarted on another address shows the new one.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
for b in release debug; do
	d=$(readlink -f ../todo-server/target/$b)
	[ -x "$d/amux-todo" ] && PATH=$d:$PATH && break
done
export PATH
command -v amux-todo >/dev/null || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

unset AMUX AMUX_PANE AMUX_BIN AMUX_TODO_ID TMUX TMUX_PANE
DIR=$(mktemp -d /tmp/amux20.XXXX) || exit 1
DIR=$(cd "$DIR" && pwd -P)
mkdir "$DIR/bin"
# The amux server prefers the amux-decide beside its own executable, so run
# the copied one: TEST_TMUX and the amux-decide both point into $DIR/bin.
cp "$TEST_TMUX" "$DIR/bin/amux" || exit 1
TEST_TMUX=$DIR/bin/amux
for b in release debug; do
	f=$(readlink -f ../decide-server/target/$b/amux-decide)
	[ -x "$f" ] && cp "$f" "$DIR/bin/" && break
done
[ -x "$DIR/bin/amux-decide" ] || {
	echo "no amux-decide: build it with cargo build in decide-server" >&2
	exit 1
}
PATH=$DIR/bin:$PATH
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/proj"
INNER="$TEST_TMUX -Lwaiting-inner -f/dev/null"
OUTER="$TEST_TMUX -Lwaiting-outer -f/dev/null"
DECIDE=$DIR/amux-$(id -u)/decide.sock

port()
{
	python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'
}

settings()
{
	echo "{\"language\":\"ja\",\"decide\":{\"listen\":\"127.0.0.1:$1\"}}" \
	    >"$HOME/.config/amux/settings.json"
}

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	pkill -f "$DIR/bin/amux-decide serve" 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 100 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

header()
{
	$OUTER capture-pane -pt outer | sed -n 1p
}

# Ask a card from a pane and hand it to the person; prints the card's id.
waiting()
{
	id=$(AMUX_PANE=%0 AMUX="$DIR/x,1,0" amux-decide ask --question q \
	    --context c --option A --option B |
	    sed -n 's/.*"id":\([0-9]*\).*/\1/p')
	[ -n "$id" ] || fail "ask did not make a card"
	post "$id" human '{}'
	echo "$id"
}

post()
{
	python3 - "$LISTEN" "$1" "$2" "$3" <<'EOF' || fail "POST $2 $3 failed"
import sys, urllib.request
listen, id, action, body = sys.argv[1:5]
req = urllib.request.Request(f"http://{listen}/api/decisions/{id}/{action}",
    data=body.encode(), headers={"Content-Type": "application/json"})
urllib.request.urlopen(req).read()
EOF
}

PORT=$(port)
LISTEN=127.0.0.1:$PORT
settings "$PORT"

$INNER new-session -d -s main -x 120 -y 14 "exec sleep 100" || exit 1
[ "$($INNER display -p '#{socket_path}')" = "$DIR/amux-$(id -u)/waiting-inner" ] ||
	fail "the test amux is not the one under $DIR"
wait_for '[ -S "$DECIDE" ]' "the amux server did not start amux-decide"
$INNER project add "$HOME/proj" || exit 1
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 120 -y 14 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'header | grep -q "amux v[0-9]"' "no header row"
sleep 0.3
header | grep -q "判断" && fail "the header says decisions while none wait"

ONE=$(waiting)
wait_for 'header | grep -q "判断 1件 $LISTEN *$"' \
	"one waiting decision is not on the right of the header"
header | grep -q "^ *amux v[0-9]" || fail "the app name moved off the left"

# Shorten the name if that makes room for both the count and address.
$OUTER resize-window -t outer -x 35 || exit 1
wait_for 'header | grep -q "^ *amux  *判断 1件 $LISTEN *$"' \
	"the address is missing even though it fits with the short name"

# Too narrow even with the short name: keep the count and omit the address.
$OUTER resize-window -t outer -x 28 || exit 1
wait_for 'header | grep -q "^ *amux v[0-9.]*  *判断 1件 *$"' \
	"a narrow header does not keep the count apart from the app name"
$OUTER resize-window -t outer -x 120 || exit 1
wait_for 'header | grep -q "判断 1件 $LISTEN *$"' \
	"the address did not come back on a wide header"

TWO=$(waiting)
wait_for 'header | grep -q "判断 2件 $LISTEN *$"' "the count did not go to 2"

# A card the AI still holds is not the person's.
AMUX_PANE=%0 AMUX="$DIR/x,1,0" amux-decide ask --question q --context c \
    --option A >/dev/null || fail "ask failed"
sleep 0.3
header | grep -q "判断 2件" || fail "a card the AI holds was counted"

post "$ONE" answer '{"option":"A","by":"human"}'
wait_for 'header | grep -q "判断 1件 $LISTEN *$"' "answering did not lower the count"
post "$TWO" answer '{"option":"B","by":"muse"}'
wait_for '! header | grep -q "判断"' "the header still says decisions when none wait"

# Stopped, amux-decide takes its count off the header. A new address takes
# effect when it starts again, and amux shows it with the card still waiting.
waiting >/dev/null
wait_for 'header | grep -q "判断 1件 $LISTEN *$"' "the count did not go to 1"
PORT=$(port)
LISTEN=127.0.0.1:$PORT
settings "$PORT"
# Moved aside, amux-decide cannot be started again until it is put back.
mv "$DIR/bin/amux-decide" "$DIR/amux-decide"
pkill -f "$DIR/bin/amux-decide serve"
wait_for '! header | grep -q "判断"' \
	"the header still says decisions after amux-decide stopped"
mv "$DIR/amux-decide" "$DIR/bin/amux-decide"
wait_for 'python3 -c "import socket; socket.create_connection((\"127.0.0.1\", $PORT))" 2>/dev/null' \
	"amux-decide did not come back on the new address"
wait_for 'header | grep -q "判断 1件 $LISTEN *$"' \
	"the header does not show the new address"

exit 0
