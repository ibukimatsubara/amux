#!/bin/sh

# amux servers in one HOME share one amux-todo and one amux-github (#55).
# Stopping the server that started them leaves them running for the other,
# and they end with the last server.

PATH=/bin:/usr/bin
TERM=screen
export PATH TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)

DIR=$(mktemp -d /tmp/amux55.XXXX) || exit 1
mkdir "$DIR/bin" "$DIR/home"
cp "$TEST_TMUX" "$DIR/bin/amux" || exit 1
for n in todo github; do
	for b in release debug; do
		f=$(readlink -f ../$n-server/target/$b/amux-$n)
		[ -x "$f" ] && cp "$f" "$DIR/bin/" && break
	done
	[ -x "$DIR/bin/amux-$n" ] || {
		echo "no amux-$n: build it with cargo build in $n-server" >&2
		exit 1
	}
done

HOME=$DIR/home
TMUX_TMPDIR=$DIR
export HOME TMUX_TMPDIR
unset AMUX_GITHUB_SOCKET AMUX_GITHUB_DB
A="$DIR/bin/amux -Lone -f/dev/null"
B="$DIR/bin/amux -Ltwo -f/dev/null"

helper()
{
	pgrep -f "$DIR/bin/amux-$1 serve"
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
wait_for 'helper todo >/dev/null && helper github >/dev/null' \
	"the first server did not start its helpers"
wait_for 'listening "$DIR/amux-$(id -u)/todo.sock" &&
	listening "$HOME/.local/state/amux/github.sock"' \
	"the helpers did not start listening"
TODO=$(helper todo)
GITHUB=$(helper github)

$B new -d "exec sleep 100" || fail "second server did not start"
sleep 1
$A kill-server
sleep 1

[ "$(helper todo)" = "$TODO" ] || \
	fail "amux-todo did not outlive the server that started it: $(helper todo)"
[ "$(helper github)" = "$GITHUB" ] || \
	fail "amux-github did not outlive the server that started it: $(helper github)"

$B kill-server
wait_for '! helper todo >/dev/null && ! helper github >/dev/null' \
	"the helpers kept running after the last server stopped"

# A server that ends before it ever reaches its helpers stops them.
$A new -d "exec sleep 100" || fail "the server did not start again"
$A kill-server
wait_for '! helper todo >/dev/null && ! helper github >/dev/null' \
	"helpers nobody reached kept running"

exit 0
