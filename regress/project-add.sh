#!/bin/sh

# amux project add registers a folder as a project and opens its session with
# @project_id; the amux server starts amux-todo itself and stops it on exit, and
# a restarted server recreates the sessions of every registered project.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -n "$TEST_AMUX_TODO" ]; then
	PATH=$(dirname "$TEST_AMUX_TODO"):$PATH
else
	for b in release debug; do
		d=$(readlink -f ../todo-server/target/$b)
		[ -x "$d/amux-todo" ] && PATH=$d:$PATH && break
	done
fi
export PATH
command -v amux-todo >/dev/null || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
mkdir -p "$HOME/Code/myproj" "$HOME/Code/second"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lproject -f/dev/null"

fail()
{
	echo "$*" >&2
	$AMUX list-sessions -F '#{session_name} #{@project_id}' >&2
	exit 1
}

cleanup()
{
	$AMUX kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

todo_running()
{
	[ -S "$SOCKET" ] && amux-todo list 1 >/dev/null 2>&1
}

wait_for()
{
	i=0
	while [ "$i" -lt 60 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

$AMUX new-session -d -s main "exec sleep 100" || exit 1
wait_for todo_running "the amux server did not start amux-todo"

(cd "$HOME/Code" && $AMUX project add myproj) || fail "project add failed"
wait_for '$AMUX has-session -t myproj 2>/dev/null' "no myproj session"
ID=$($AMUX show -v -t myproj @project_id)
[ -n "$ID" ] && [ "$ID" -ge 1 ] || fail "myproj has no @project_id"
[ "$($AMUX display -p -t myproj '#{session_path}')" = "$(cd "$HOME/Code/myproj" && pwd -P)" ] ||
	fail "myproj session does not start in its folder"

$AMUX project add "$HOME/Code/myproj" || fail "second project add failed"
sleep 0.3
[ "$($AMUX list-sessions -F x | wc -l)" -eq 2 ] ||
	fail "adding the same folder again made another session"

$AMUX project add "$HOME/Code/second" || fail "project add failed"
wait_for '$AMUX has-session -t second 2>/dev/null' "no second session"

$AMUX kill-server
wait_for '! todo_running' "amux-todo did not stop with the amux server"

$AMUX new-session -d -s main "exec sleep 100" || exit 1
wait_for '$AMUX has-session -t myproj 2>/dev/null' "myproj was not recreated"
wait_for '$AMUX has-session -t second 2>/dev/null' "second was not recreated"
[ "$($AMUX show -v -t myproj @project_id)" = "$ID" ] ||
	fail "recreated myproj lost its @project_id"

exit 0
