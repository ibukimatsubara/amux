#!/bin/sh

# amux -V names amux's own version and the tmux it is based on, while
# #{version} keeps the tmux version that tmux.conf files compare against.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest$$ -f/dev/null"
trap '$TMUX kill-server 2>/dev/null' 0

amux_version=$(sed -n 's/^AMUX_VERSION=//p' ../configure.ac)
tmux_version=$(sed -n 's/^AC_INIT(\[tmux\], *\(.*\))$/\1/p' ../configure.ac)

out=$($TEST_TMUX -V)
[ "$out" = "amux $amux_version (tmux $tmux_version)" ] || {
	echo "amux -V printed: $out"
	exit 1
}

$TMUX new-session -d || exit 1
format=$($TMUX display-message -p '#{version}')
[ "$format" = "$tmux_version" ] || {
	echo "#{version} is $format, want $tmux_version"
	exit 1
}
exit 0
