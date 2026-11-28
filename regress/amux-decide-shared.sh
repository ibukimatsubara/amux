#!/bin/sh

# amux servers in one HOME share one amux-decide (#138). Stopping one server
# must not leave the others without it, the last server stops it, and an
# amux-decide that could not start (its HTTP port taken) comes up once it can.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)

DIR=$(mktemp -d /tmp/amux138.XXXX) || exit 1
mkdir "$DIR/bin" "$DIR/home"
cp "$TEST_TMUX" "$DIR/bin/amux" || exit 1
for b in release debug; do
	f=$(readlink -f ../decide-server/target/$b/amux-decide)
	[ -x "$f" ] && cp "$f" "$DIR/bin/" && break
done
[ -x "$DIR/bin/amux-decide" ] || {
	echo "no amux-decide: build it with cargo build in decide-server" >&2
	exit 1
}

HOME=$DIR/home
TMUX_TMPDIR=$DIR
export HOME TMUX_TMPDIR
A="$DIR/bin/amux -Lone -f/dev/null"
B="$DIR/bin/amux -Ltwo -f/dev/null"
SOCK="$DIR/amux-$(id -u)/decide.sock"
PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')
mkdir -p "$HOME/.config/amux"
echo "{\"decide\":{\"listen\":\"127.0.0.1:$PORT\"}}" >"$HOME/.config/amux/settings.json"

decide()
{
	pgrep -f "$DIR/bin/amux-decide serve"
}

fail()
{
	echo "$*" >&2
	exit 1
}

cleanup()
{
	$A kill-server 2>/dev/null
	$B kill-server 2>/dev/null
	[ -n "$BLOCKER" ] && kill "$BLOCKER" 2>/dev/null
	pkill -f "$DIR/bin/amux-" 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

listening()
{
	python3 -c 'import socket,sys; s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])' \
		"$1" 2>/dev/null
}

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

$A new -d "exec sleep 100" || fail "first server did not start"
wait_for 'listening "$SOCK"' "the first server did not start amux-decide"

$B new -d "exec sleep 100" || fail "second server did not start"
sleep 1
$A kill-server
sleep 0.2
wait_for 'listening "$SOCK"' \
	"amux-decide was gone for the server still running"

$B kill-server
wait_for '! decide >/dev/null' \
	"amux-decide kept running after the last server stopped"

python3 -c 'import socket,sys,time; s=socket.socket(); s.bind(("127.0.0.1",int(sys.argv[1]))); s.listen(); time.sleep(100)' \
	"$PORT" &
BLOCKER=$!
sleep 0.3
$A new -d "exec sleep 100" || fail "the server did not start again"
sleep 1.5
listening "$SOCK" && fail "amux-decide served although its port was taken"
kill "$BLOCKER"
BLOCKER=
wait_for 'listening "$SOCK"' \
	"amux-decide did not come up once its port was free"
$A kill-server
wait_for '! decide >/dev/null' \
	"amux-decide kept running after the server stopped"

exit 0
