#!/bin/sh

# Claude Code opened from a TODO gets hooks through --settings that write
# @ai_state on its window, and the TODO card shows 作業中, 確認待ち and 返答済み
# on the line under its title.
# A Stop while background work (a subagent, a background shell) still runs
# keeps 作業中; the Stop after the work is done shows 返答済み. A Notification
# only shows 確認待ち for a permission prompt, not for idle prompts.
# The window stays after a reply and the state goes away with the window.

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

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lstate-inner -f/dev/null"
OUTER="$TEST_TMUX -Lstate-outer -f/dev/null"
TODO_PID=

# A stand-in for Claude Code: runs the hook of the event typed on each line,
# taken from the --settings JSON it was started with, and exits on "exit".
cat >"$DIR/bin/claude" <<'EOF'
#!/bin/sh
exec python3 -c '
import json, os, re, subprocess, sys
args = sys.argv[1:]
settings = args[args.index("--settings") + 1]
if os.path.exists(settings):
    settings = open(settings).read()
hooks = json.loads(settings)["hooks"]
task = {"id": "a1", "type": "subagent", "status": "running",
    "description": "edit tmux.h", "agent_type": "general-purpose"}
cron = {"id": "c1", "type": "cron", "status": "pending",
    "description": "wake up"}
events = {
    "prompt": ("UserPromptSubmit", {}),
    "notify": ("Notification", {"notification_type": "permission_prompt"}),
    "idle": ("Notification", {"notification_type": "idle_prompt"}),
    "stopbg": ("Stop", {"background_tasks": [task], "session_crons": []}),
    "stop": ("Stop", {"background_tasks": [], "session_crons": [cron]}),
}
for line in sys.stdin:
    word = line.strip()
    if word == "exit":
        sys.exit(0)
    name, data = events.get(word, ("", {}))
    data = dict(data, hook_event_name=name)
    payload = json.dumps(data, separators=(",", ":")).encode()
    for group in hooks.get(name, []):
        matcher = group.get("matcher")
        if matcher and not re.search(matcher,
                data.get("notification_type", "")):
            continue
        for h in group["hooks"]:
            subprocess.run(h["command"], shell=True, input=payload)
    with open(os.path.join(os.environ["HOME"], "claude-events"), "a") as f:
        f.write(word + "\n")
' "$@"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{@ai_state}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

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

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

# The card's lines: its title and the AI state line under it.
card()
{
	$OUTER capture-pane -pt outer | grep -A1 "fix the bug"
}

claude_windows()
{
	$INNER list-windows -t proj -F '#{@card_kind}' | grep -c .
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"
DONE=$($TEST_AMUX_TODO add 1 "already done" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
$TEST_AMUX_TODO set "$DONE" done >/dev/null || fail "set failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 120 -y 12 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 120 -y 12 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'card >/dev/null' "no TODO shown"
card | grep -q -e 作業中 -e 確認待ち -e 返答済み && fail "a state before claude runs"

keys Enter
wait_for '[ "$(claude_windows)" -eq 1 ]' "no claude window"

for step in "prompt 作業中 working" "stopbg 作業中 working" \
    "idle 作業中 working" "notify 確認待ち waiting" "stop 返答済み replied"; do
	set -- $step
	keys -l "$1"
	keys Enter
	wait_for "grep -qx $1 \"\$HOME/claude-events\"" "claude did not get $1"
	wait_for "card | grep -q $2" "$1 does not show $2"
	[ "$($INNER display -p -t proj '#{@ai_state}')" = "$3" ] ||
		fail "@ai_state is not $3 after $1"
	# The AI starting work makes a 未着手 TODO 作業中.
	[ "$1" = prompt ] && wait_for '$TEST_AMUX_TODO list 1 |
	    grep -q "\"title\":\"fix the bug\",\"status\":\"doing\""' \
	    "the AI working did not make the TODO 作業中"
done
# A 完了 TODO stays 完了 when its AI works.
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100")
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$DONE" || exit 1
$INNER set -w -t "$W" @ai_state working || exit 1
sleep 0.5
$TEST_AMUX_TODO list 1 | grep -q '"title":"already done","status":"done"' ||
	fail "the AI working changed a 完了 TODO"
$INNER kill-window -t "$W" || exit 1
[ "$(claude_windows)" -eq 1 ] ||
	fail "the window closed after a reply"

keys -l exit
keys Enter
wait_for '[ "$(claude_windows)" -eq 0 ]' \
	"the window did not close when claude exited"
wait_for '! card | grep -q 返答済み' "the state stayed after the window closed"

exit 0
