#!/bin/sh

# With no registered project, amux starts with the first-run screens of
# wodker instead of the project picker (#88): a welcome that any key leaves,
# the agents found on PATH with the number of project folders in the agent
# history, the history folders to pick with Space and import with Enter (or a
# to add one by hand), and the import result, whose Enter goes on to the
# projects. While these screens are up, the board keys (j, Space, a, q, P) go
# to them, and a project the import registers does not take the client away.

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
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
export TMUX_TMPDIR

mkdir -p "$DIR/bin"
for a in claude pi; do
	printf '#!/bin/sh\nexec sleep 100\n' >"$DIR/bin/$a"
	chmod +x "$DIR/bin/$a"
done
PATH=$DIR/bin:$PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-clients -F '#{client_session}' >&2
	$INNER list-sessions -F '#{session_name} #{@project_id}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

screen()
{
	$OUTER capture-pane -pt outer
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

wait_screen()
{
	pat=$1
	wait_for 'screen | grep -q -- "$pat"' "screen does not show: $1"
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

project_session()
{
	$INNER list-sessions -F '#{@project_id} #{session_path}' |
	    grep -q "^[0-9][0-9]* $HOME/Code/$1\$"
}

# A fresh HOME with ~/Code/alpha (not in any history) and ~/Code/beta and
# ~/Code/gamma in the Claude Code history, beta used last.
start()
{
	HOME=$DIR/$1
	export HOME
	mkdir -p "$HOME/.config/amux"
	printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
	for r in alpha beta gamma; do
		mkdir -p "$HOME/Code/$r/.git"
	done
	mkdir -p "$HOME/.claude/projects/-x"
	printf '{"type":"user","cwd":"%s"}\n' "$HOME/Code/gamma" \
	    >"$HOME/.claude/projects/-x/1.jsonl"
	touch -d '2 hours ago' "$HOME/.claude/projects/-x/1.jsonl"
	printf '{"type":"user","cwd":"%s"}\n' "$HOME/Code/beta" \
	    >"$HOME/.claude/projects/-x/2.jsonl"
	INNER="$TEST_TMUX -L$1-inner -f/dev/null"
	OUTER="$TEST_TMUX -L$1-outer -f/dev/null"
	$OUTER new-session -d -s outer -x 160 -y 40 \
	    "$INNER new-session -s main" || exit 1
	$OUTER set -g status off || exit 1
}

# Into the import screen through the welcome and the agents screens.
to_import()
{
	wait_screen "press any key"
	screen | grep -q "プロジェクトを開く" &&
		fail "the project picker opened on the first start"
	keys x
	wait_screen "エージェントの確認"
	keys Enter
	wait_screen "プロジェクトの取り込み"
}

start first
wait_screen "press any key"
screen | grep -q "プロジェクトを開く" &&
	fail "the project picker opened on the first start"
sleep 0.5
screen | grep -q "press any key" || fail "the welcome went away by itself"

[ "$($INNER display -p -t main '#{window_width}')" -eq 160 ] ||
	fail "the board takes room beside the first-run screens"
keys x
wait_screen "エージェントの確認"
screen | grep -q "見つけました。" || fail "the agents screen cuts its lines"
screen | grep "Claude Code" | grep -q "✓" || fail "Claude Code is not ✓"
screen | grep "Pi" | grep -q "✓" || fail "Pi is not ✓"
screen | grep "Codex" | grep -q "未検出" || fail "Codex is not 未検出"
screen | grep -q "2 件" || fail "the agents screen does not count 2 history folders"

keys Enter
wait_screen "プロジェクトの取り込み"
wait_screen "beta"
screen | grep -q "gamma" || fail "gamma from the history is not listed"
screen | grep -q "alpha" && fail "alpha, which is not in the history, is listed"
screen | grep -n "beta" | head -1 | cut -d: -f1 >"$DIR/b"
screen | grep -n "gamma" | head -1 | cut -d: -f1 >"$DIR/g"
[ "$(cat "$DIR/b")" -lt "$(cat "$DIR/g")" ] ||
	fail "beta, used last, is not above gamma"

keys Enter
wait_screen "space で選んで"
screen | grep -q "取り込み結果" && fail "Enter with nothing chosen imported"

keys Space
screen | grep "beta" | grep -q "\[x\]" || fail "Space did not choose beta"
screen | grep "gamma" | grep -q "\[ \]" || fail "Space chose gamma too"
keys j Space
screen | grep "gamma" | grep -q "\[x\]" || fail "j Space did not choose gamma"
keys Space
screen | grep "gamma" | grep -q "\[ \]" || fail "Space again did not unchoose gamma"
keys Space
[ "$(client_session)" = "main" ] || fail "the board keys moved the client"

rm -rf "$HOME/Code/gamma"
keys Enter
wait_screen "取り込み結果"
screen | grep -q "新規 1件 / 登録済み 0件 / 失敗 1件" ||
	fail "the result does not count 1 new and 1 failed"
screen | grep "beta" | grep -q "✓" || fail "beta is not shown as registered"
screen | grep "gamma" | grep -q "✗" || fail "gamma is not shown as failed"
wait_for 'project_session beta' "beta did not get a project session"
sleep 0.3
[ "$(client_session)" = "main" ] ||
	fail "the new project took the client away from the result"
screen | grep -q "取り込み結果" || fail "the result went away by itself"

keys Enter
wait_for '[ "$(client_session)" != "main" ]' "Enter on the result did not move on"
[ -n "$($INNER show -v -t "$(client_session)" @project_id)" ] ||
	fail "Enter on the result did not move to a project"
$INNER has-session -t main ||
	fail "the session made with new-session -s main was closed"
screen | grep -q "取り込み結果" && fail "the result is still shown"
[ "$($INNER display -p '#{window_width}')" -lt 160 ] ||
	fail "the board did not come back after the first-run screens"

$OUTER kill-server 2>/dev/null
$INNER kill-server 2>/dev/null

start second
to_import
keys a
wait_screen "フォルダ"
keys -l "~/nope"
keys Enter
wait_screen "no such directory"
screen | grep -q "取り込み結果" && fail "a missing folder went to the result"
project_session nope && fail "a missing folder got a session"
keys a
wait_screen "フォルダ"
keys -l "~/Code/alpha"
keys Enter
wait_screen "取り込み結果"
screen | grep -q "新規 1件 / 登録済み 0件 / 失敗 0件" ||
	fail "adding alpha by hand does not count 1 new"
screen | grep "alpha" | grep -q "✓" || fail "alpha is not shown as registered"
wait_for 'project_session alpha' "alpha did not get a project session"
keys Enter
wait_for '[ "$(client_session)" != "main" ]' "Enter on the result did not move on"

$OUTER kill-server 2>/dev/null
$INNER kill-server 2>/dev/null

start third
to_import
rm -rf "$HOME/Code/beta"
keys Space Enter
wait_screen "取り込み結果"
screen | grep -q "新規 0件 / 登録済み 0件 / 失敗 1件" ||
	fail "the result does not count 1 failed"
keys Enter
wait_screen "プロジェクトの取り込み"
screen | grep -q "取り込み結果" && fail "Enter after only failures did not go back"
[ "$(client_session)" = "main" ] || fail "only failures moved the client"

exit 0
