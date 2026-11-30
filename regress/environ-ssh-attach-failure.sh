#!/bin/sh

. ./regress-common.inc

PATH=/bin:/usr/bin
SHELL=/bin/sh
TERM=screen
unset AMUX TMUX ENV
export SHELL TERM

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
DIR=$(test_tmpdir) || exit 1
HOME=$DIR/home
TMUX_TMPDIR=$DIR
AMUX_GITHUB_SOCKET=$DIR/github.sock
AMUX_GITHUB_DB=$DIR/github.db
export HOME TMUX_TMPDIR AMUX_GITHUB_SOCKET AMUX_GITHUB_DB
mkdir -p "$HOME"
TMUX="$TEST_TMUX -Lattach-failure$$ -f/dev/null"
OUT=$DIR/env

cleanup()
{
	stop_server $TMUX
	rm -rf "$DIR"
}
trap cleanup 0 1 15
fail()
{
	echo "$*" >&2
	exit 1
}

env SSH_CLIENT='10.0.0.1 50000 22' \
    SSH_CONNECTION='10.0.0.1 50000 10.0.0.2 22' SSH_TTY=/dev/pts/9 \
    $TMUX new-session -dE -s main 'exec sleep 1000' ||
    fail 'could not start server'

{
	printf '%s\n' 'attach-session -E -t main'
	printf 'new-window -d -t main "%s"\n' \
	    "env | grep -E '^SSH_(CLIENT|CONNECTION|TTY)=' | sort >$OUT.tmp; mv $OUT.tmp $OUT"
} | env SSH_CLIENT='10.0.0.3 50001 22' \
    SSH_CONNECTION='10.0.0.3 50001 10.0.0.2 22' SSH_TTY=/dev/pts/8 \
    $TMUX source-file - >"$DIR/error" 2>&1

grep -q 'open terminal failed' "$DIR/error" || fail 'attach did not fail as expected'
wait_until test -f "$OUT" || fail 'following window was not created'
out=$(tr '\n' ' ' <"$OUT")
want='SSH_CLIENT=10.0.0.3 50001 22 SSH_CONNECTION=10.0.0.3 50001 10.0.0.2 22 SSH_TTY=/dev/pts/8 '
[ "$out" = "$want" ] || fail "failed attach -E: expected '$want' but got '$out'"

echo 'PASS: failed attach -E preserves the issuing client environment'
