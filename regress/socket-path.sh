#!/bin/sh

. ./regress-common.inc

# The socket directory must be an existing absolute path without "..". An
# empty $TMUX_TMPDIR is skipped.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
unset AMUX TMUX_TMPDIR

TMP=$(test_tmpdir) || exit 1
TMP=$(cd "$TMP" && pwd -P) || exit 1
L="testSP$$"
DEFAULT="$(cd /tmp && pwd -P)/amux-$(id -u)/$L"

cleanup()
{
	rm -rf "$TMP"
}
trap cleanup 0 1 15

# check_path expected env...
check_path()
{
	expected=$1; shift
	if actual=$(env "$@" "$TEST_TMUX" -N -L"$L" -f/dev/null \
	    display-message -p '#{socket_path}' 2>&1); then
		exit 1
	fi
	[ "$actual" = "error connecting to $expected (No such file or directory)" ] || exit 1
}

# check_error expected env...
check_error()
{
	expected=$1; shift
	if actual=$(env "$@" "$TEST_TMUX" -N -L"$L" -f/dev/null \
	    display-message -p '#{socket_path}' 2>&1); then
		exit 1
	fi
	[ "$actual" = "$expected" ] || exit 1
}

check_path "$DEFAULT" TMUX_TMPDIR=
check_path "$TMP/amux-$(id -u)/$L" TMUX_TMPDIR="$TMP"

check_error "socket directory tmp is not an absolute path" TMUX_TMPDIR=tmp
check_error "couldn't resolve socket directory $TMP/missing (No such file or directory)" \
    TMUX_TMPDIR="$TMP/missing"
check_error "socket directory $TMP/.. contains .." TMUX_TMPDIR="$TMP/.."
check_error "socket directory /../tmp contains .." TMUX_TMPDIR=/../tmp
check_error "socket directory $TMP/../.. contains .." TMUX_TMPDIR="$TMP/../.."

exit 0
