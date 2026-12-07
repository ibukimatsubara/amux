#!/bin/sh

# The default agent has a model and an effort too (#21). Under 既定のエージェント
# on 表示, a モデル and an effort row open the same lists as a schedule's, with
# the models of claude_models for Claude Code, and save to settings.json
# (agent_model, agent_effort). A card's conversation then starts with them,
# from its own Enter too; 既定 starts the agent with its own settings, and
# another agent drops them. A choice made against a list another client or the
# file has left behind - an effort list opened before the model changed, the
# same model without a list entry - does not save what the screen no longer
# shows. An agent changed in the file shows on the screen by itself.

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
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "claude_models": [{"id": "glm-5.3", "name": "GLM 5.3 (OpenCode Go)"}]}
EOF
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ldefmodel-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldefmodel-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents: each run writes its arguments, one per line, to
# args-<agent>-<n>, numbered in order.
for agent in claude codex; do
	cat >"$DIR/bin/$agent" <<EOF
#!/bin/sh
n=\$(ls "$HOME" | grep -c "^args-")
printf '%s\n' "\$@" >"$HOME/args-$agent-\$n"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
	chmod +x "$DIR/bin/$agent"
done
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- args ---" >&2
	for f in "$HOME"/args-*; do echo "$f:"; cat "$f"; done >&2 2>/dev/null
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
	while [ "$i" -lt 100 ]; do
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

screen()
{
	$OUTER capture-pane -pt outer
}

keys2()
{
	$OUTER send-keys -t outer2 "$@" || exit 1
	sleep 0.2
}

screen2()
{
	$OUTER capture-pane -pt outer2
}

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
}

jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
}

runs()
{
	ls "$HOME" | grep -c "^args-"
}

# The arguments of the newest run.
last_args()
{
	cat "$HOME/args-$1-$(($(runs) - 1))"
}

# Whether the arguments in $1 have $2 followed by $3.
has_pair()
{
	printf '%s\n' "$1" | awk -v a="$2" -v b="$3" '
		prev == a && $0 == b { found = 1 } { prev = $0 }
		END { exit !found }'
}

# Open a new conversation on the selected card with the default agent, wait
# for its run, and go back to the board.
new_chat()
{
	before=$(runs)
	keys m
	wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the operation dialog"
	keys Enter
	wait_for '[ "$(runs)" -gt "$before" ]' "no conversation started"
	keys C-]
	wait_for 'board' "C-] does not go back to the board"
}

printf '{"schedules": []}\n' >"$CONF/schedules.json"

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"
# A card the first new_chat has not touched, for the direct Enter below.
$TEST_AMUX_TODO add 1 "second bug" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 170 -y 40 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 170 -y 40 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"

# With nothing chosen, the card starts Claude Code with its own settings.
new_chat
last_args claude | grep -qx -- --model && fail "Claude Code was given a model with none chosen"
last_args claude | grep -qx -- --effort && fail "Claude Code was given an effort with none chosen"

# 表示 has モデル and effort rows under 既定のエージェント, at 既定.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen"
screen | grep -A1 "既定のエージェント" | grep -Eq "モデル +‹ 既定 ›" ||
	fail "no モデル row at 既定 under 既定のエージェント"
screen | grep -A2 "既定のエージェント" | grep -Eq "effort +‹ 既定 ›" ||
	fail "no effort row at 既定 under the モデル row"

# Enter on モデル lists Claude Code's models and those of claude_models.
keys l j j j Enter
wait_for 'screen | grep -q "Opus 5.5 · Best for everyday, complex tasks"' \
	"Enter on モデル does not list Claude Code's models"
screen | grep -q "GLM 5.3 (OpenCode Go)" || fail "the model list has no claude_models entry"
keys "GLM 5.3" Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_model\")")" = glm-5.3 ]' \
	"choosing GLM 5.3 did not save agent_model"
wait_for 'screen | grep -Eq "モデル +‹ GLM 5.3 \(OpenCode Go\) ›"' \
	"the モデル row does not show GLM 5.3 by name"

# Another default agent takes the chosen model out too.
keys k Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent\")")" = codex ]' \
	"Enter on 既定のエージェント did not move to codex with a model chosen"
[ "$(jq_ "$CONF/settings.json" '"agent_model" in j')" = False ] ||
	fail "changing the agent kept the old agent's model"
wait_for 'screen | grep -Eq "モデル +‹ 既定 ›"' \
	"the モデル row does not go back to 既定"
keys Enter Enter Enter Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent\")")" = claude ]' \
	"Enter does not cycle the agent back to Claude Code"
keys j Enter
wait_for 'screen | grep -q "┌─モデル"' "the model list does not open again"
keys "GLM 5.3" Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_model\")")" = glm-5.3 ]' \
	"choosing GLM 5.3 again did not save agent_model"

# Enter on effort lists the levels and saves the one chosen.
keys j Enter
wait_for 'screen | grep -q "xhigh"' "Enter on effort does not list the levels"
keys high Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_effort\")")" = high ]' \
	"choosing high did not save agent_effort"
wait_for 'screen | grep -Eq "effort +‹ high ›"' "the effort row does not show high"
[ "$(jq_ "$CONF/settings.json" 'j["claude_models"][0]["id"]')" = glm-5.3 ] ||
	fail "saving the model changed claude_models"

# An effort list opened before another client changed the model does not save
# its choice for the new model. The other client sits on the main session: a
# list is of the window, so sharing proj's window would feed it the keys.
$OUTER new-session -d -s outer2 -x 170 -y 40 "$INNER attach -t main" || exit 1
keys Enter
wait_for 'screen | grep -q "┌─effort"' "Enter on effort does not open the list again"
keys2 ,
wait_for 'screen2 | grep -q "既定のエージェント"' \
	"the second client does not open the settings screen"
keys2 l j j j Enter
wait_for 'screen2 | grep -q "Opus 5.5"' \
	"the second client does not open the model list"
keys2 "Opus 5.5" Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_model\")")" = opus ]' \
	"the second client did not save the Opus model"
keys xhigh Enter
sleep 1
[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_effort\")")" = high ] ||
	fail "an effort chosen from the old list was saved for the new model"
wait_for 'screen | grep -Eq "effort +‹ high ›"' \
	"the effort row does not stay at high"
keys k Enter
wait_for 'screen | grep -q "┌─モデル"' "the model list does not open again"
keys "GLM 5.3" Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_model\")")" = glm-5.3 ]' \
	"choosing GLM 5.3 again did not save agent_model"

# A card's conversation starts with them, from the board and from the dialog.
keys Escape
wait_for 'board' "Escape does not go back to the board"
before=$(runs)
keys j
keys Enter
wait_for '[ "$(runs)" -gt "$before" ]' "Enter on the card did not start a conversation"
has_pair "$(last_args claude)" --model glm-5.3 ||
	fail "the card's Enter did not start Claude Code with --model glm-5.3"
has_pair "$(last_args claude)" --effort high ||
	fail "the card's Enter did not start Claude Code with --effort high"
keys C-]
wait_for 'board' "C-] does not go back to the board"
new_chat
has_pair "$(last_args claude)" --model glm-5.3 ||
	fail "the card did not start Claude Code with --model glm-5.3"
has_pair "$(last_args claude)" --effort high ||
	fail "the card did not start Claude Code with --effort high"

# They are read back from settings.json.
$INNER reload-settings || fail "reload-settings failed"
new_chat
has_pair "$(last_args claude)" --model glm-5.3 ||
	fail "after reload-settings the card did not start with --model glm-5.3"

# 既定 takes the model out again.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen again"
keys l j j j Enter
wait_for 'screen | grep -q "GLM 5.3"' "the model list does not open again"
keys 既定 Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "\"agent_model\" in j")" = False ]' \
	"choosing 既定 did not take agent_model out"
wait_for 'screen | grep -Eq "モデル +‹ 既定 ›"' "the モデル row does not go back to 既定"
keys Escape
wait_for 'board' "Escape does not go back to the board"
new_chat
last_args claude | grep -qx -- --model && fail "Claude Code was given a model at 既定"
has_pair "$(last_args claude)" --effort high || fail "taking the model out dropped the effort"

# An agent changed in the file shows on the open settings screen by itself
# (#62), and an effort chosen once the file is back is saved with it.
set_agent()
{
	python3 - "$CONF/settings.json" "$1" <<'EOF' || fail "could not change the agent in the file"
import json, sys
p = sys.argv[1]
with open(p) as f:
    j = json.load(f)
j["agent"] = sys.argv[2]
with open(p, "w") as f:
    json.dump(j, f)
EOF
}
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen again"
set_agent codex
wait_for 'screen | grep -Eq "既定のエージェント +‹ Codex ›"' \
	"the agent changed in the file did not show on the settings screen"
set_agent claude
wait_for 'screen | grep -Eq "既定のエージェント +‹ Claude Code ›"' \
	"the agent changed back in the file did not show on the settings screen"
keys l j j j j Enter
wait_for 'screen | grep -q "┌─effort"' "the effort list does not open"
keys xhigh Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent_effort\")")" = xhigh ]' \
	"the chosen effort was not saved"
[ "$(jq_ "$CONF/settings.json" "j.get(\"agent\")")" = claude ] ||
	fail "saving an effort changed the file's agent"
keys Escape
wait_for 'board' "Escape does not go back to the board"

# Another default agent drops the model and effort, which were Claude Code's.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen again"
keys l j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent\")")" = codex ]' \
	"Enter on 既定のエージェント did not move to codex"
[ "$(jq_ "$CONF/settings.json" '"agent_effort" in j')" = False ] ||
	fail "changing the agent kept the old agent's effort"
wait_for 'screen | grep -Eq "effort +‹ 既定 ›"' "the effort row does not go back to 既定"
keys Escape
wait_for 'board' "Escape does not go back to the board"
new_chat
codex_args=$(last_args codex) || fail "the card did not start Codex"
printf '%s\n' "$codex_args" | grep -q model_reasoning_effort &&
	fail "Codex was given an effort it was not chosen for"

# Choosing the same model again keeps its effort when no list has the model.
python3 - "$CONF/settings.json" <<'EOF' || fail "could not set the saved model"
import json, sys
p = sys.argv[1]
with open(p) as f:
    j = json.load(f)
j["agent_model"] = "gpt-5.4"
j["agent_effort"] = "high"
with open(p, "w") as f:
    json.dump(j, f)
EOF
$INNER reload-settings || fail "reload-settings failed"
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen again"
keys l j j j Enter
wait_for 'screen | grep -q "┌─モデル"' "the model list does not open"
keys gpt-5.4 Enter
sleep 1
[ "$(jq_ "$CONF/settings.json" '"agent_effort" in j')" = True ] ||
	fail "choosing the same model again dropped its effort"
wait_for 'screen | grep -Eq "effort +‹ high ›"' \
	"the effort row does not keep high"

exit 0
