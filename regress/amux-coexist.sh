#!/bin/sh

. ./regress-common.inc

# amux runs beside tmux: it ignores the TMUX and TMUX_PANE variables of an
# outer tmux, uses its own socket directory and configuration files, and
# gives its panes AMUX and AMUX_PANE instead.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)

OUT=$(test_tmpdir)
OUT=$(cd "$OUT" && pwd -P)
SOCK="$OUT/amux-$(id -u)/default"

HOME=$OUT
TMUX_TMPDIR=$OUT
TMUX="$OUT/tmux-$(id -u)/default,1,0"
TMUX_PANE=%0
export HOME TMUX_TMPDIR TMUX TMUX_PANE
unset XDG_CONFIG_HOME AMUX AMUX_PANE

cleanup()
{
	stop_server "$TEST_TMUX" -S "$SOCK" || exit 1
	rm -rf "$OUT"
}
trap cleanup 0 1 15

fail()
{
	echo "$*" >&2
	exit 1
}

echo 'set -g @amux_conf yes' >"$OUT/.amux.conf"
echo 'set -g @tmux_conf yes' >"$OUT/.tmux.conf"

$TEST_TMUX new -d "env >$OUT/env.tmp && mv $OUT/env.tmp $OUT/env; sleep 60" || \
	fail "new-session failed"
[ -S "$SOCK" ] || fail "no socket at $SOCK"

wait_until [ -s "$OUT/env" ] || fail "pane did not write its environment"

grep -q "^AMUX=$SOCK,[0-9]*,0\$" "$OUT/env" || fail "pane has no AMUX"
grep -q '^AMUX_PANE=%0$' "$OUT/env" || fail "pane has no AMUX_PANE"
grep -q '^TMUX=' "$OUT/env" && fail "pane kept the outer TMUX"
grep -q '^TMUX_PANE=' "$OUT/env" && fail "pane kept the outer TMUX_PANE"

$TEST_TMUX -S "$SOCK" run-shell "env >$OUT/job" || fail "run-shell failed"
grep -q '^AMUX=' "$OUT/job" || fail "job has no AMUX"
grep -q '^TMUX=' "$OUT/job" && fail "job kept the outer TMUX"
grep -q '^TMUX_PANE=' "$OUT/job" && fail "job kept the outer TMUX_PANE"

[ "$($TEST_TMUX -S "$SOCK" show -gv @amux_conf)" = yes ] || \
	fail "~/.amux.conf was not loaded"
[ -z "$($TEST_TMUX -S "$SOCK" show -gqv @tmux_conf)" ] || \
	fail "~/.tmux.conf was loaded"

exit 0
