#!/bin/sh

# Issue #81: a conversation started without --agent / --model uses settings.json's
# agent and agent_model; a conversation keeps its model when the amux server
# restarts and opens it again, or when it is resumed from the m dialog, and a
# conversation without a saved model uses settings.json's agent_model.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
SHELL=/bin/sh
export PATH TERM LC_ALL SHELL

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
TODO_BIN=$(readlink -f "$TEST_AMUX_TODO")
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lmodels -f/dev/null"
INNER="$TEST_TMUX -Lmodels-inner -f/dev/null"
OUTER="$TEST_TMUX -Lmodels-outer -f/dev/null"

# Stand-ins for Claude Code (through claude-switch) and Codex: they record
# their arguments and wait for input. Claude also records the new conversation
# as the UserPromptSubmit hook does, with the model amux puts in the window's
# environment.
cat >"$DIR/bin/claude-switch" <<EOF
#!/bin/sh
name=\$(basename "\$0")
printf '%s\n' "\$@" >"\$HOME/args-\$name-\$\$"
sid=
fresh=0
while [ \$# -gt 0 ]; do
	case "\$1" in
	--session-id) sid=\$2; fresh=1; shift 2;;
	--resume) sid=\$2; fresh=0; shift 2;;
	*) shift;;
	esac
done
if [ "\$fresh" = 1 ] && [ -n "\$sid" ] && [ -n "\${AMUX_CARD_PROJECT-}" ]; then
	printf '{"session_id":"%s","prompt":"会話 %s"}' "\$sid" "\$sid" |
	    AMUX_CARD_MODEL="\${AMUX_CARD_MODEL-}" "$TODO_BIN" conversation-title \\
	    "\$AMUX_CARD_PROJECT" "\$AMUX_CARD_KIND" "\$AMUX_CARD_NUMBER" claude \\
	    >/dev/null 2>&1 || true
fi
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/claude-switch"
ln -s claude-switch "$DIR/bin/claude"
cat >"$DIR/bin/codex" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"\$HOME/args-codex-\$\$"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/codex"
PATH=$DIR/bin:$(dirname "$TODO_BIN"):$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- windows ---" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@conversation} #{@card_agent}' >&2
	echo "--- args ---" >&2
	for f in "$HOME"/args-*; do
		[ -f "$f" ] && { echo "$f:"; cat "$f"; } >&2
	done
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	$AMUX kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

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

todo_running()
{
	[ -S "$SOCKET" ] && "$TODO_BIN" list 1 >/dev/null 2>&1
}

ok()
{
	echo "ok: $*"
}

# Whether $1 has $2 as an argument, followed by $3 (ABSENT: $2 is missing).
args_has()
{
	python3 - "$1" "$2" "$3" <<'EOF'
import sys
path, opt, val = sys.argv[1:4]
a = open(path).read().split("\n")[:-1]
if val == "ABSENT":
    sys.exit(1 if opt in a else 0)
try:
    i = a.index(opt)
except ValueError:
    sys.exit(1)
sys.exit(0 if i + 1 < len(a) and a[i + 1] == val else 1)
EOF
}

# The newest arguments file that has $1 as an argument.
args_with()
{
	for f in "$HOME"/args-*; do
		[ -f "$f" ] || continue
		grep -qx -- "$1" "$f" && { printf '%s\n' "$f"; return 0; }
	done
	return 1
}

# The arguments file of a run that has $1 followed by $2.
args_with_pair()
{
	for f in "$HOME"/args-*; do
		[ -f "$f" ] || continue
		args_has "$f" "$1" "$2" && { printf '%s\n' "$f"; return 0; }
	done
	return 1
}

todo_id()
{
	$AMUX todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"] if t["title"] == sys.argv[1]][0])
' "$1"
}

# Start a conversation on TODO $1 with the prompt $2 and the remaining options.
start()
{
	tid=$1 prompt=$2
	shift 2
	printf '%s\n' "$prompt" | $AMUX session start --project proj \
	    --about "todo:$tid" "$@" --message-stdin --json >"$DIR/start.json" ||
	    { cat "$DIR/start.json" >&2; fail "session start failed"; }
	python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])' \
	    <"$DIR/start.json"
}

settings()
{
	cat >"$CONF/settings.json"
	$AMUX reload-settings || fail "reload-settings failed"
}

close_window()
{
	$AMUX kill-window -t "$1" 2>/dev/null || true
	sleep 0.3
}

# Restart the server and its amux-todo, as amux does when the server stops.
restart()
{
	$AMUX kill-server
	wait_for '! todo_running' "amux-todo did not stop with the amux server"
	sleep 1
	rm -f "$HOME"/args-*
	$AMUX new-session -d -s main "exec sleep 100" || exit 1
	wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session after restart"
}

window_conversation()
{
	$AMUX list-windows -t proj -F '#{window_id} #{@conversation}' |
	    awk -v c="$1" '$2 == c { print $1; exit }'
}

card_windows()
{
	$AMUX list-windows -t proj -F '#{@card_kind}' 2>/dev/null | grep -c todo
}

$AMUX new-session -d -s main "exec sleep 100" || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
for t in default codex agent model restart override unrecorded fallback; do
	"$TODO_BIN" add 1 "$t" >/dev/null || fail "adding $t failed"
done
wait_for '$AMUX todo list --json | grep -q unrecorded' "the todos did not arrive"

# --- session start defaults: settings.json's agent and agent_model (#81) ---

settings <<'EOF'
{"language":"ja","agent":"claude","agent_model":"deepseek-v4.1-flash-1214",
 "claude_command":"claude-switch"}
EOF
W=$(start "$(todo_id default)" "default claude")
wait_for 'f=$(args_with "default claude") && [ -n "$f" ] &&
    case "$f" in */args-claude-switch-*) args_has "$f" --model deepseek-v4.1-flash-1214;; *) false;; esac' \
    "an omitted session start did not pass settings.json's agent_model to claude-switch"
ok "session start without --agent/--model started claude-switch with settings.json's agent_model"
close_window "$W"

settings <<'EOF'
{"language":"ja","agent":"codex","agent_model":"gpt-test",
 "claude_command":"claude-switch"}
EOF
W=$(start "$(todo_id codex)" "codex default")
wait_for 'f=$(args_with "codex default") && [ -n "$f" ] &&
    case "$f" in */args-codex-*) args_has "$f" -m gpt-test;; *) false;; esac' \
    "an omitted session start did not use settings.json's agent and agent_model for Codex"
ok "session start without --agent/--model used settings.json's agent (codex) and agent_model"
close_window "$W"

settings <<'EOF'
{"language":"ja","agent":"claude","agent_model":"deepseek-v4.1-flash-1214",
 "claude_command":"claude-switch"}
EOF
W=$(start "$(todo_id agent)" "explicit codex" --agent codex)
wait_for 'f=$(args_with "explicit codex") && [ -n "$f" ] &&
    case "$f" in */args-codex-*) args_has "$f" -m ABSENT;; *) false;; esac' \
    "--agent codex inherited the default agent's model"
ok "--agent codex did not inherit the default agent's model"
close_window "$W"

W=$(start "$(todo_id model)" "explicit model" --model sonnet)
wait_for 'f=$(args_with "explicit model") && [ -n "$f" ] &&
    args_has "$f" --model sonnet' \
    "--model did not override settings.json's agent_model"
ok "an explicit --model overrode settings.json's agent_model"
close_window "$W"
sleep 2

# --- restart: a conversation keeps the model it was started with ---

settings <<'EOF'
{"language":"ja","agent":"claude","agent_model":"deepseek-v4.1-flash-1214",
 "claude_command":"claude-switch",
 "claude_models":[{"id":"deepseek-v4.1-flash-1214","name":"DeepSeek"}]}
EOF
W=$(start "$(todo_id restart)" "explicit opus" --model opus)
wait_for 'f=$(args_with "explicit opus") && [ -n "$f" ] &&
    args_has "$f" --model opus' "the conversation did not start with --model opus"
SID=$($AMUX display -p -t "$W" '#{@conversation}')
[ -n "$SID" ] || fail "the conversation has no id"
OLD=$(start "$(todo_id restart)" "old reservation" --delay 30m) || exit 1
sleep 2
restart
$AMUX session pending --json | python3 -c 'import json, sys; assert sys.argv[1] in [r["id"] for r in json.load(sys.stdin)["items"]]' "$OLD" ||
	fail "a reservation did not survive restart"
NEW=$(start "$(todo_id restart)" "new reservation" --delay 30m) || exit 1
[ "$OLD" != "$NEW" ] || fail "a restarted server reused a reservation id"
$AMUX session cancel "$OLD" >/dev/null || fail "the restored reservation could not be cancelled"
$AMUX session cancel "$NEW" >/dev/null || fail "the new reservation is missing"
$AMUX session pending --json | python3 -c 'import json, sys; assert not json.load(sys.stdin)["items"]' ||
	fail "cancelled reservations remained pending"
ok "reservations survive restart without id collisions"
wait_for '[ "$(card_windows)" -eq 1 ]' "the open conversation was not reopened"
wait_for 'f=$(args_with_pair --resume "$SID") && [ -n "$f" ] &&
    args_has "$f" --model opus' \
    "a restarted server reopened the conversation without its --model opus"
ok "a restarted server reopened the conversation with its --model opus"
W=$(window_conversation "$SID")
[ -n "$W" ] || fail "the reopened conversation is not on the window"
close_window "$W"
sleep 2

# --- restart: /resume in another conversation's window keeps the resumed
# conversation's model, not the window's ---

SID_A=aaaaaaaa-1111-4111-8111-aaaaaaaaaaaa
printf '{"session_id":"%s","prompt":"deepseek の会話"}' "$SID_A" |
    AMUX_CARD_MODEL=deepseek-v4.1-flash-1214 "$TODO_BIN" conversation-title \
    1 todo "$(todo_id override)" claude || fail "could not record the resumed conversation"
W=$(start "$(todo_id override)" "opus window" --model opus)
wait_for 'f=$(args_with "opus window") && [ -n "$f" ] &&
    args_has "$f" --model opus' "the window did not start with --model opus"
$AMUX set -w -t "$W" @conversation "$SID_A" || fail "could not set @conversation"
sleep 2
restart
wait_for 'f=$(args_with_pair --resume "$SID_A") && [ -n "$f" ] &&
    args_has "$f" --model deepseek-v4.1-flash-1214' \
    "a restarted server used the window's model for the resumed conversation"
ok "a restarted server reopened the resumed conversation with its own model"
W=$(window_conversation "$SID_A")
[ -n "$W" ] || fail "the resumed conversation is not on the window"
close_window "$W"
sleep 2

# --- restart: /resume from another model's window into a conversation with no
# saved model falls back to settings.json's agent_model, not the window's ---

SID_U=bbbbbbbb-2222-4222-8222-bbbbbbbbbbbb
printf '{"session_id":"%s","prompt":"モデル未記録の会話"}' "$SID_U" |
    env -u AMUX_CARD_MODEL "$TODO_BIN" conversation-title \
    1 todo "$(todo_id unrecorded)" claude || fail "could not record the unrecorded conversation"
W=$(start "$(todo_id unrecorded)" "opus to unrecorded" --model opus)
wait_for 'f=$(args_with "opus to unrecorded") && [ -n "$f" ] &&
    args_has "$f" --model opus' "the window did not start with --model opus"
$AMUX set -w -t "$W" @conversation "$SID_U" || fail "could not set @conversation"
sleep 2
restart
wait_for 'f=$(args_with_pair --resume "$SID_U") && [ -n "$f" ] &&
    args_has "$f" --model deepseek-v4.1-flash-1214' \
    "a restarted server used the window's model for a conversation with no saved model"
ok "a restarted server used settings.json's agent_model for a resumed conversation with no saved model"
W=$(window_conversation "$SID_U")
[ -n "$W" ] || fail "the resumed conversation is not on the window"
close_window "$W"
sleep 2

# --- restart: a conversation with no saved model uses settings.json's
# agent_model ---

settings <<'EOF'
{"language":"ja","agent":"claude","claude_command":"claude-switch"}
EOF
W=$(start "$(todo_id fallback)" "no model")
wait_for 'f=$(args_with "no model") && [ -n "$f" ] &&
    args_has "$f" --model ABSENT' "the conversation was given a model nobody set"
SID=$($AMUX display -p -t "$W" '#{@conversation}')
[ -n "$SID" ] || fail "the conversation has no id"
sleep 2
cat >"$CONF/settings.json" <<'EOF'
{"language":"ja","agent":"claude","agent_model":"deepseek-v4.1-flash-1214",
 "claude_command":"claude-switch"}
EOF
restart
wait_for 'f=$(args_with_pair --resume "$SID") && [ -n "$f" ] &&
    args_has "$f" --model deepseek-v4.1-flash-1214' \
    "a restarted server did not fall back to settings.json's agent_model"
ok "a conversation without a saved model reopened with settings.json's agent_model"
W=$(window_conversation "$SID")
[ -n "$W" ] || fail "the reopened conversation is not on the window"
close_window "$W"
sleep 2

# --- resuming a closed conversation from the m dialog keeps its model ---

"$TODO_BIN" add 2 "dialog task" >/dev/null || fail "adding the dialog TODO failed"
$INNER new-session -d -s main "exec sleep 100" || exit 1
wait_for '$INNER has-session -t proj 2>/dev/null' \
    "the inner server did not create the project session"
$INNER resize-window -t proj -x 160 -y 24 || exit 1
$INNER set -t proj @project_id 2 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 24 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

screen()
{
	$OUTER capture-pane -pt outer
}

wait_for 'screen | grep -q "dialog task"' "the dialog TODO is not shown"
settings <<'EOF'
{"language":"ja","agent":"claude","agent_model":"deepseek-v4.1-flash-1214",
 "claude_command":"claude-switch",
 "claude_models":[{"id":"deepseek-v4.1-flash-1214","name":"DeepSeek"}]}
EOF
$INNER reload-settings || fail "inner reload-settings failed"
rm -f "$HOME"/args-*
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m did not open the dialog"
keys Enter
wait_for '$INNER list-windows -t proj -F "#{@conversation}" | grep -q .' \
    "the dialog conversation did not open"
W_D=$($INNER list-windows -t proj -F '#{window_id} #{@conversation}' |
    awk '$2 != "" { print $1; exit }')
SID_D=$($INNER display -p -t "$W_D" '#{@conversation}')
[ -n "$SID_D" ] || fail "the dialog conversation has no id"
sleep 0.5
keys C-]
printf '{"language":"ja","agent":"claude","agent_model":"sonnet","claude_command":"claude-switch"}\n' \
    >"$CONF/settings.json"
$INNER reload-settings || fail "inner reload-settings failed"
$INNER kill-window -t "$W_D" || fail "could not close the dialog conversation"
wait_for '[ -z "$($INNER list-windows -t proj -F "#{@conversation}" | grep .)" ]' \
    "the dialog conversation is still open"
sleep 0.5
rm -f "$HOME"/args-*
keys m
wait_for 'screen | grep -q "会話 $SID_D"' "the dialog does not list the closed conversation"
keys j j Enter
wait_for 'f=$(args_with_pair --resume "$SID_D") && [ -n "$f" ] &&
    args_has "$f" --model deepseek-v4.1-flash-1214' \
    "the m dialog resumed the conversation without its model"
ok "the m dialog resumed the conversation with its own model"

exit 0
