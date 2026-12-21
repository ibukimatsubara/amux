#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -z "$TEST_AMUX_TODO" ]; then
	for b in release debug; do
		f=$(readlink -f ../todo-server/target/$b/amux-todo)
		[ -x "$f" ] && TEST_AMUX_TODO=$f && break
	done
fi
[ -x "$TEST_AMUX_TODO" ] || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

PLAIN_TMUX=$(command -v tmux)
[ -x "$PLAIN_TMUX" ] || {
	echo "no plain tmux in PATH" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$HOME/proj2" "$HOME/proj3" "$DIR/bin" "$DIR/state"
printf '{"language":"ja","card_icons":"none"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lschedpre-inner -f/dev/null"
OUTER="$PLAIN_TMUX -Lschedpre-outer -f/dev/null"
TODO_PID=

cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$DIR/state/args-\$\$"
pwd -P >"$DIR/state/cwd-\$\$"
stty -echo -icanon min 1 2>/dev/null
exec cat >>"$DIR/state/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

cat >"$DIR/check.sh" <<EOF
#!/bin/sh
name=\$(basename "\$(pwd -P)")
state="$DIR/state"
count_file="\$state/count-\$name"
n=0
[ -f "\$count_file" ] && n=\$(cat "\$count_file")
echo \$((n + 1)) >"\$count_file"
pwd -P >>"\$state/precheck-cwd-\$name"
mode=\$(cat "\$state/mode-\$name" 2>/dev/null || echo 3)
case "\$mode" in
0)
	echo "noise stdout"
	echo "noise stderr" >&2
	exit 0
	;;
3)
	echo "no anomaly noise"
	exit 3
	;;
1)
	echo "python crash simulation" >&2
	exit 1
	;;
signal)
	kill -TERM \$\$
	sleep 1
	exit 3
	;;
timeout)
	(sleep 60) &
	echo \$! >"\$state/gc-timeout.pid"
	wait
	;;
overlap)
	touch "\$state/overlap-started-\$name"
	while [ ! -f "\$state/overlap-release-\$name" ]; do
		sleep 0.05
	done
	exit 3
	;;
reload-keep)
	(sleep 60) &
	echo \$! >"\$state/gc-keep-\$name.pid"
	touch "\$state/reload-started-\$name"
	while [ ! -f "\$state/reload-release-\$name" ]; do
		sleep 0.05
	done
	kill \$! 2>/dev/null || true
	exit 0
	;;
reload-cancel)
	(sleep 60) &
	echo \$! >"\$state/gc-cancel.pid"
	touch "\$state/cancel-started"
	while [ ! -f "\$state/cancel-release" ]; do
		sleep 0.05
	done
	exit 0
	;;
detached)
	sleep 2 </dev/null >/dev/null 2>&1 &
	echo \$! >"\$state/detached.pid"
	exit 3
	;;
inherit-0)
	sleep 8 &
	echo \$! >"\$state/inherit-0.pid"
	echo "MATCH"
	exit 0
	;;
inherit-3)
	sleep 8 &
	echo \$! >"\$state/inherit-3.pid"
	echo "SKIP"
	exit 3
	;;
wait-reload)
	touch "\$state/wait-reload-started"
	while [ ! -f "\$state/wait-reload-release" ]; do
		sleep 0.05
	done
	exit 0
	;;
shutdown)
	(sleep 60) &
	echo \$! >"\$state/gc-exit.pid"
	touch "\$state/shutdown-started"
	wait
	;;
*)
	exit 2
	;;
esac
EOF
chmod +x "$DIR/check.sh"

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2 2>/dev/null || true
	echo "--- messages ---" >&2
	$INNER show-messages >&2 2>/dev/null || true
	echo "--- counts ---" >&2
	head -n 20 "$DIR"/state/* 2>/dev/null || true
	exit 1
}

cleanup()
{
	for pf in "$DIR"/state/*.pid; do
		[ -f "$pf" ] || continue
		p=$(cat "$pf" 2>/dev/null)
		[ -n "$p" ] && kill -KILL "$p" 2>/dev/null || true
	done
	$OUTER kill-server 2>/dev/null || true
	$INNER kill-server 2>/dev/null || true
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null || true
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 120 ]; do
		eval "$1" && return 0
		sleep 0.05
		i=$((i + 1))
	done
	fail "timed out: $2"
}

screen()
{
	$OUTER capture-pane -pt outer
}

header()
{
	screen | sed -n '1p'
}

messages()
{
	$INNER show-messages 2>/dev/null || true
}

prompt_count()
{
	grep -l -- "$1" "$DIR"/state/args-* 2>/dev/null | wc -l | tr -d ' '
}

todo_count()
{
	$INNER todo list --project "$1" --json 2>/dev/null |
	    python3 -c 'import json,sys; print(len(json.load(sys.stdin)["items"]))'
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"

cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "no-precheck", "projects": [],
  "trigger": {"every": "1s"}, "prompt": "plain-prompt"},
 {"name": "watch-dual", "projects": [],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "dual-prompt"}
]}
EOF

$INNER new-session -d -s main -x 170 -y 30 "exec sleep 120" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add proj failed"
$INNER project add "$HOME/proj2" || fail "project add proj2 failed"
$INNER project add "$HOME/proj3" || fail "project add proj3 failed"
wait_for '$INNER has-session -t proj 2>/dev/null && $INNER has-session -t proj2 2>/dev/null' "project sessions did not start"
$OUTER new-session -d -s outer -x 170 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'header | grep -q "amux v"' "header did not draw"

cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "no-precheck", "projects": ["proj"],
  "trigger": {"every": "1s"}, "prompt": "plain-prompt"}
]}
EOF
$INNER reload-settings || fail "reload no-precheck failed"
wait_for '[ "$(prompt_count plain-prompt)" -ge 1 ]' "schedule without precheck did not launch AI"

echo 0 >"$DIR/state/mode-proj"
echo 3 >"$DIR/state/mode-proj2"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-dual", "projects": ["proj", "proj2"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "dual-prompt"}
]}
EOF
rm -f "$DIR/state/count-proj" "$DIR/state/count-proj2" "$DIR"/state/args-*
$INNER reload-settings || fail "reload dual 1s failed"
wait_for '[ -f "$DIR/state/count-proj" ] && [ -f "$DIR/state/count-proj2" ]' "dual precheck did not run"
wait_for '[ "$(prompt_count dual-prompt)" -ge 1 ]' "exit 0 precheck did not start AI"
echo 3 >"$DIR/state/mode-proj"
sleep 0.3
[ "$(todo_count proj2)" -eq 0 ] || fail "exit 3 created a TODO in proj2"
[ "$(cat "$DIR/state/precheck-cwd-proj" | head -n 1)" = "$(cd "$HOME/proj" && pwd -P)" ] || fail "precheck did not run in proj dir"
[ "$(cat "$DIR/state/precheck-cwd-proj2" | head -n 1)" = "$(cd "$HOME/proj2" && pwd -P)" ] || fail "precheck did not run in proj2 dir"
[ "$(prompt_count dual-prompt)" -eq 1 ] || fail "exit 3 started extra AI: $(prompt_count dual-prompt)"
messages | grep -q "schedule precheck failed" && fail "exit 3 logged failure"
header | grep -q "事前チェック失敗" && fail "exit 3 showed failure in header"

echo 1 >"$DIR/state/mode-proj"
rm -f "$DIR/state/count-proj" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-fail", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "1s", "prompt": "fail-prompt"}
]}
EOF
$INNER reload-settings || fail "reload fail failed"
wait_for 'messages | grep -q "schedule precheck failed (watch-fail, proj): exit code 1"' "exit 1 failure not logged"
wait_for 'header | grep -q "事前チェック失敗"' "header did not show precheck failure"
sleep 1.2
[ "$(cat "$DIR/state/count-proj" 2>/dev/null || echo 0)" -ge 2 ] || fail "exit 1 did not rerun"
[ "$(messages | grep -c "schedule precheck failed (watch-fail, proj): exit code 1")" -eq 1 ] || fail "identical exit 1 failure spammed show-messages"
[ "$(prompt_count fail-prompt)" -eq 0 ] || fail "exit 1 launched AI"

$OUTER send-keys -t outer ,
sleep 0.2
$OUTER send-keys -t outer j j Enter
sleep 0.3
wait_for 'screen | grep -q "終了コード 1"' "settings screen did not show exit code 1 failure"
$OUTER send-keys -t outer Escape
sleep 0.2

cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-missing", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/no-such-cmd",
  "precheck_timeout": "1s", "prompt": "missing-prompt"}
]}
EOF
$INNER reload-settings || fail "reload missing failed"
wait_for 'messages | grep -q "schedule precheck failed (watch-missing, proj): exit code 127"' "missing command failure not logged"
[ "$(prompt_count missing-prompt)" -eq 0 ] || fail "missing command launched AI"

echo signal >"$DIR/state/mode-proj"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-sig", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "sig-prompt"}
]}
EOF
$INNER reload-settings || fail "reload signal failed"
wait_for 'messages | grep -q "schedule precheck failed (watch-sig, proj): signal "' "signal failure not logged"
[ "$(prompt_count sig-prompt)" -eq 0 ] || fail "signal failure launched AI"

echo timeout >"$DIR/state/mode-proj"
rm -f "$DIR/state/gc-timeout.pid"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-timeout", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "1s", "prompt": "timeout-prompt"}
]}
EOF
$INNER reload-settings || fail "reload timeout failed"
wait_for 'messages | grep -q "schedule precheck failed (watch-timeout, proj): timed out after 1s"' "timeout failure not logged"
wait_for '[ -f "$DIR/state/gc-timeout.pid" ]' "timeout grandchild pid missing"
GC=$(cat "$DIR/state/gc-timeout.pid")
wait_for '! kill -0 "$GC" 2>/dev/null' "timeout did not kill grandchild process group"
[ "$(prompt_count timeout-prompt)" -eq 0 ] || fail "timeout launched AI"
$OUTER send-keys -t outer ,
sleep 0.2
$OUTER send-keys -t outer j j Enter
wait_for 'screen | grep -q "時間切れ"' "settings screen did not show timeout"
$OUTER send-keys -t outer Escape
sleep 0.2

echo 3 >"$DIR/state/mode-proj"
wait_for 'messages | grep -q "schedule precheck recovered (watch-timeout, proj)"' "recovery after failure not logged"
wait_for '! header | grep -q "事前チェック失敗"' "header failure warning did not clear on recovery"
[ "$(prompt_count timeout-prompt)" -eq 0 ] || fail "recovery with exit 3 launched AI"

echo overlap >"$DIR/state/mode-proj"
rm -f "$DIR/state/count-proj" "$DIR/state/overlap-started-proj" "$DIR/state/overlap-release-proj"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-overlap", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "5s", "prompt": "overlap-prompt"}
]}
EOF
$INNER reload-settings || fail "reload overlap failed"
wait_for '[ -f "$DIR/state/overlap-started-proj" ]' "overlap precheck did not start"
sleep 2.2
[ "$(cat "$DIR/state/count-proj")" -eq 1 ] || fail "overlapping precheck started while previous was running: $(cat "$DIR/state/count-proj")"
touch "$DIR/state/overlap-release-proj"
sleep 0.3

echo reload-keep >"$DIR/state/mode-proj"
echo reload-keep >"$DIR/state/mode-proj2"
rm -f "$DIR/state/reload-started-proj" "$DIR/state/reload-release-proj" "$DIR/state/gc-keep-proj.pid" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-keep", "projects": ["proj", "proj2"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "keep-prompt"}
]}
EOF
$INNER reload-settings || fail "reload keep failed"
wait_for '[ -f "$DIR/state/reload-started-proj" ]' "reload-keep precheck did not start"
KEEP_GC=$(cat "$DIR/state/gc-keep-proj.pid")
$INNER schedule disable watch-keep --project proj2 || fail "schedule disable proj2 failed"
sleep 0.2
kill -0 "$KEEP_GC" 2>/dev/null || fail "disabling proj2 killed proj's running precheck"
touch "$DIR/state/reload-release-proj"
wait_for '[ "$(prompt_count keep-prompt)" -ge 1 ]' "surviving precheck did not launch AI after unrelated disable"

echo reload-cancel >"$DIR/state/mode-proj"
rm -f "$DIR/state/cancel-started" "$DIR/state/cancel-release" "$DIR/state/gc-cancel.pid" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-cancel", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "cancel-prompt"}
]}
EOF
$INNER reload-settings || fail "reload cancel failed"
wait_for '[ -f "$DIR/state/cancel-started" ]' "cancel precheck did not start"
CANCEL_GC=$(cat "$DIR/state/gc-cancel.pid")
$INNER schedule disable watch-cancel --project proj || fail "schedule disable proj failed"
wait_for '! kill -0 "$CANCEL_GC" 2>/dev/null' "disabling proj did not kill its running precheck grandchild"
touch "$DIR/state/cancel-release"
sleep 0.3
[ "$(prompt_count cancel-prompt)" -eq 0 ] || fail "cancelled precheck launched AI"

echo detached >"$DIR/state/mode-proj"
rm -f "$DIR/state/detached.pid" "$DIR/state/count-proj"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-detached", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "5s", "prompt": "detached-prompt"}
]}
EOF
$INNER reload-settings || fail "reload detached failed"
wait_for '[ -f "$DIR/state/detached.pid" ]' "detached precheck did not run"
sleep 0.3
DET_PID=$(cat "$DIR/state/detached.pid")
kill -0 "$DET_PID" 2>/dev/null || fail "normal exit 3 killed detached background child"

echo inherit-0 >"$DIR/state/mode-proj"
rm -f "$DIR/state/inherit-0.pid" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-inherit-0", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "inherit-0-prompt"}
]}
EOF
$INNER reload-settings || fail "reload inherit-0 failed"
wait_for '[ -f "$DIR/state/inherit-0.pid" ]' "inherit-0 precheck did not run"
wait_for '[ "$(prompt_count inherit-0-prompt)" -ge 1 ]' "exit 0 with stdout-inheriting child did not launch AI"
messages | grep -q "schedule precheck failed (watch-inherit-0, proj)" && fail "exit 0 with stdout-inheriting child failed"

echo inherit-3 >"$DIR/state/mode-proj"
rm -f "$DIR/state/inherit-3.pid" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-inherit-3", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "inherit-3-prompt"}
]}
EOF
$INNER reload-settings || fail "reload inherit-3 failed"
wait_for '[ -f "$DIR/state/inherit-3.pid" ]' "inherit-3 precheck did not run"
sleep 2.3
messages | grep -q "schedule precheck failed (watch-inherit-3, proj)" && fail "exit 3 with stdout-inheriting child timed out or failed"
[ "$(prompt_count inherit-3-prompt)" -eq 0 ] || fail "exit 3 with stdout-inheriting child launched AI"

echo wait-reload >"$DIR/state/mode-proj"
rm -f "$DIR/state/wait-reload-started" "$DIR/state/wait-reload-release" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-resched", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "old-resched-prompt"}
]}
EOF
$INNER reload-settings || fail "reload resched failed"
wait_for '[ -f "$DIR/state/wait-reload-started" ]' "watch-resched did not start"
printf 'new-resched-prompt\n' | $INNER schedule edit watch-resched --every 720h --prompt-stdin >/dev/null || fail "schedule edit watch-resched failed"
touch "$DIR/state/wait-reload-release"
sleep 0.4
[ "$(prompt_count new-resched-prompt)" -eq 0 ] || fail "reloaded schedule ran early with new prompt from old precheck"

rm -f "$DIR/state/wait-reload-started" "$DIR/state/wait-reload-release" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "dup-watch", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-first-prompt"},
 {"name": "dup-watch", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-second-prompt"}
]}
EOF
$INNER reload-settings || fail "reload dup-watch failed"
wait_for '[ -f "$DIR/state/wait-reload-started" ]' "dup-watch did not start"
sleep 0.2
$INNER reload-settings || fail "second reload dup-watch failed"
touch "$DIR/state/wait-reload-release"
wait_for '[ "$(prompt_count dup-first-prompt)" -ge 1 ] && [ "$(prompt_count dup-second-prompt)" -ge 1 ]' "duplicate schedule checks did not transfer 1-to-1"
sleep 0.3
echo 3 >"$DIR/state/mode-proj"
[ "$(prompt_count dup-first-prompt)" -eq 1 ] && [ "$(prompt_count dup-second-prompt)" -eq 1 ] || fail "duplicate schedule checks collapsed: first=$(prompt_count dup-first-prompt) second=$(prompt_count dup-second-prompt)"

echo wait-reload >"$DIR/state/mode-proj"
echo wait-reload >"$DIR/state/mode-proj2"
rm -f "$DIR/state/wait-reload-started" "$DIR/state/wait-reload-release" "$DIR/state/count-proj" "$DIR/state/count-proj2" "$DIR"/state/args-*
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "dup-swap", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-swap-prompt"},
 {"name": "dup-swap", "projects": ["proj2"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-swap-prompt"}
]}
EOF
$INNER reload-settings || fail "reload dup-swap failed"
wait_for '[ -f "$DIR/state/count-proj" ] && [ -f "$DIR/state/count-proj2" ]' "dup-swap did not start on both projects"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "dup-swap", "projects": ["proj2"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-swap-prompt"},
 {"name": "dup-swap", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "10s", "prompt": "dup-swap-prompt"}
]}
EOF
$INNER reload-settings || fail "second reload dup-swap failed"
touch "$DIR/state/wait-reload-release"
wait_for '[ "$(prompt_count dup-swap-prompt)" -ge 2 ]' "swapped duplicate schedules cancelled unchanged checks"
echo 3 >"$DIR/state/mode-proj"
echo 3 >"$DIR/state/mode-proj2"
messages | grep -q "schedule precheck cancelled (dup-swap" && fail "swapped duplicate schedules logged cancellation"

rmdir "$HOME/proj3" || exit 1
rm -f "$DIR/state/badcwd-ran"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-badcwd", "projects": ["proj3"],
  "trigger": {"every": "1s"}, "precheck": "pwd -P >\"$DIR/state/badcwd-ran\"; exit 0",
  "precheck_timeout": "2s", "prompt": "badcwd-prompt"}
]}
EOF
$INNER reload-settings || fail "reload badcwd failed"
wait_for 'messages | grep -q "schedule precheck failed (watch-badcwd, proj3): "' "missing project dir failure not logged"
[ ! -f "$DIR/state/badcwd-ran" ] || fail "precheck ran outside missing project dir"

cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "bad-empty", "projects": [],
  "trigger": {"every": "1m"}, "precheck": "   ", "prompt": "x"},
 {"name": "bad-type", "projects": [],
  "trigger": {"every": "1m"}, "precheck": 123, "prompt": "x"},
 {"name": "bad-github", "projects": [],
  "trigger": {"github": "issue_opened"}, "precheck": "true", "prompt": "x"},
 {"name": "bad-timeout-fmt", "projects": [],
  "trigger": {"every": "1m"}, "precheck": "true", "precheck_timeout": "30", "prompt": "x"},
 {"name": "bad-timeout-alone", "projects": [],
  "trigger": {"every": "1m"}, "precheck_timeout": "10s", "prompt": "x"},
 {"name": "valid-quote", "projects": [],
  "trigger": {"every": "1s"}, "precheck": "printf '%s' \"ok\" >/dev/null; exit 3",
  "precheck_timeout": "2s", "prompt": "quote-prompt"}
]}
EOF
$INNER reload-settings || fail "reload invalid mix failed"
wait_for 'messages | grep -q "bad-empty"' "bad-empty ignore message missing"
messages | grep -q "bad-type" || fail "bad-type ignore message missing"
messages | grep -q "bad-github" || fail "bad-github ignore message missing"
messages | grep -q "bad-timeout-fmt" || fail "bad-timeout-fmt ignore message missing"
messages | grep -q "bad-timeout-alone" || fail "bad-timeout-alone ignore message missing"
$INNER schedule enable bad-timeout-fmt --project proj >/dev/null 2>&1 && fail "schedule enable allowed invalid precheck_timeout"
$INNER schedule edit bad-timeout-fmt --project proj >/dev/null 2>&1 && fail "schedule edit --project allowed invalid precheck_timeout"
$INNER schedule edit valid-quote --github issue_opened >/dev/null 2>&1 && fail "schedule edit allowed github trigger with precheck"
$INNER schedule edit valid-quote --rename valid-quote-2 >/dev/null || fail "schedule edit rename failed"
$INNER schedule show valid-quote-2 --json | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["precheck"] == "printf \x27%s\x27 \"ok\" >/dev/null; exit 3", d' || fail "precheck quoting was corrupted by edit"

echo 1 >"$DIR/state/mode-proj2"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-archive", "projects": ["proj2"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "2s", "prompt": "archive-prompt"}
]}
EOF
$INNER reload-settings || fail "reload watch-archive failed"
wait_for 'header | grep -q "事前チェック失敗"' "header did not show proj2 failure before removal"
$OUTER send-keys -t outer ,
sleep 0.2
$OUTER send-keys -t outer j l j d
sleep 0.2
$OUTER send-keys -t outer y Enter
sleep 0.2
$OUTER send-keys -t outer Escape
wait_for '! header | grep -q "事前チェック失敗"' "header kept failure count after removing project"

echo shutdown >"$DIR/state/mode-proj"
rm -f "$DIR/state/shutdown-started" "$DIR/state/gc-exit.pid"
cat >"$CONF/schedules.json" <<EOF
{"schedules": [
 {"name": "watch-shutdown", "projects": ["proj"],
  "trigger": {"every": "1s"}, "precheck": "$DIR/check.sh",
  "precheck_timeout": "30s", "prompt": "shutdown-prompt"}
]}
EOF
$INNER reload-settings || fail "reload shutdown failed"
wait_for '[ -f "$DIR/state/shutdown-started" ]' "shutdown precheck did not start"
EXIT_GC=$(cat "$DIR/state/gc-exit.pid")
INNER_PID=$($INNER display-message -p '#{pid}')
$INNER kill-server || fail "kill-server failed"
wait_for '! kill -0 "$INNER_PID" 2>/dev/null' "amux server did not exit with active precheck"
wait_for '! kill -0 "$EXIT_GC" 2>/dev/null' "kill-server left precheck grandchild alive"

exit 0
