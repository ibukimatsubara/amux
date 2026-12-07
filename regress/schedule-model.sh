#!/bin/sh

# A schedule in schedules.json may name its agent (claude, codex, pi, agy or
# dsh-tui), model and effort (#104, #140). A run starts that agent with that
# model, effort and the prompt; a schedule with none starts Claude Code with
# its own defaults. On the settings screen, each schedule has an エージェント,
# a モデル and an effort row whose Enter opens a list to pick from, saved to
# schedules.json. The model list shows each model's name and description as
# the agent itself does (Claude Code's /model), and Claude Code can be started
# through another command (claude_command) with more models (claude_models).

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
mkdir -p "$CONF" "$HOME/proj" "$HOME/.codex" "$DIR/bin"
printf '{"language":"ja"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lschedmodel-inner -f/dev/null"
OUTER="$TEST_TMUX -Lschedmodel-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents: each records its arguments, one per line, in
# args-<agent>-<pid>. pi also lists its models.
for agent in claude claude-switch codex pi agy dsh-tui; do
	cat >"$DIR/bin/$agent" <<EOF
#!/bin/sh
if [ "\$1" = --list-models ]; then
	echo x >>"$HOME/list-models-calls"
	echo "provider      model         context  max-out  thinking  images"
	echo "prov-a        pi-model-one  1M       384K     yes       no"
	echo "prov-b        pi-model-two  1M       384K     yes       no"
	exit 0
fi
if [ "\$1" = models ]; then
	echo x >>"$HOME/agy-models-calls"
	printf 'agy-model-one\tAgy Model One (High)\n'
	printf 'agy-model-two\tAgy Model Two (Low)\n'
	exit 0
fi
printf '%s\n' "\$@" >"$HOME/args-$agent-\$\$"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
	chmod +x "$DIR/bin/$agent"
done
PATH=$DIR/bin:$PATH
export PATH

# As Codex writes it: string arrays and nulls among the fields.
cat >"$HOME/.codex/models_cache.json" <<'EOF'
{"fetched_at": null, "models": [
 {"slug": "codex-model-a", "display_name": "Codex Model A",
  "description": "Fast model A.", "visibility": "list", "tags": ["fast"],
  "note": null, "supported_reasoning_levels": [
   {"effort": "low", "description": "Fast"},
   {"effort": "medium", "description": "Balanced"}]},
 {"slug": "codex-hidden", "visibility": "hide"},
 {"slug": "codex-model-b", "display_name": "Codex Model B",
  "description": "Careful model B.", "visibility": "list", "tags": [],
  "supported_reasoning_levels": [
   {"effort": "low", "description": "Fast"},
   {"effort": "high", "description": "Deep"},
   {"effort": "xhigh", "description": "Deepest"}]}
]}
EOF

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

jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
}

# The arguments of the agent run that was given the prompt line $2.
run_args()
{
	for f in "$HOME"/args-$1-*; do
		[ -f "$f" ] && grep -qx "$2" "$f" && cat "$f" && return 0
	done
	return 1
}

# Whether the arguments in $1 have $2 followed by $3.
has_pair()
{
	printf '%s\n' "$1" | awk -v a="$2" -v b="$3" '
		prev == a && $0 == b { found = 1 } { prev = $0 }
		END { exit !found }'
}

cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "既定", "projects": ["proj"],
  "trigger": {"every": "2s"}, "prompt": "p-default"},
 {"name": "opus", "projects": ["proj"], "agent": "claude",
  "model": "opus", "trigger": {"every": "2s"}, "prompt": "p-claude"},
 {"name": "codex", "projects": ["proj"], "agent": "codex",
  "model": "codex-model-a", "trigger": {"every": "2s"}, "prompt": "p-codex"},
 {"name": "pi", "projects": ["proj"], "agent": "pi",
  "model": "prov-b/pi-model-two", "trigger": {"every": "2s"},
  "prompt": "p-pi"},
 {"name": "pi 既定", "projects": ["proj"], "agent": "pi",
  "trigger": {"every": "2s"}, "prompt": "p-pi-default"},
 {"name": "effort", "projects": ["proj"], "agent": "claude",
  "effort": "high", "trigger": {"every": "2s"}, "prompt": "p-claude-effort"},
 {"name": "codex effort", "projects": ["proj"], "agent": "codex",
  "effort": "medium", "trigger": {"every": "2s"}, "prompt": "p-codex-effort"},
 {"name": "pi effort", "projects": ["proj"], "agent": "pi",
  "effort": "low", "trigger": {"every": "2s"}, "prompt": "p-pi-effort"},
 {"name": "agy", "projects": ["proj"], "agent": "agy",
  "model": "agy-model-two", "effort": "xhigh", "trigger": {"every": "2s"},
  "prompt": "p-agy"},
 {"name": "dsh", "projects": ["proj"], "agent": "dsh-tui",
  "trigger": {"every": "2s"}, "prompt": "p-dsh"},
 {"name": "dsh モデル", "projects": ["proj"], "agent": "dsh-tui",
  "model": "deepseek-official/deepseek-v4-pro", "trigger": {"every": "2s"},
  "prompt": "p-dsh-model"},
 {"name": "使えない", "projects": ["proj"],
  "agent": "nope", "trigger": {"every": "2s"}, "prompt": "p-nope"}
]}
EOF

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"

$INNER new-session -d -s main -x 170 -y 40 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 170 -y 40 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

# A schedule with no agent and model starts Claude Code with no --model.
wait_for 'run_args claude p-default >/dev/null' "the plain schedule did not start Claude Code"
run_args claude p-default | grep -qx -- --model &&
	fail "the plain schedule gave Claude Code a model"

# Each schedule starts its own agent with its model and the prompt.
wait_for 'run_args claude p-claude >/dev/null' "the claude schedule did not start Claude Code"
has_pair "$(run_args claude p-claude)" --model opus ||
	fail "Claude Code was not started with --model opus"
wait_for 'run_args codex p-codex >/dev/null' "the codex schedule did not start Codex with its prompt"
has_pair "$(run_args codex p-codex)" -m codex-model-a ||
	fail "Codex was not started with -m codex-model-a"
# No one is there to answer Codex's hook review, which a schedule's Codex
# meets when amux has just added its hooks to ~/.codex/hooks.json (#69).
# It goes before the prompt, where Codex reads it as an option.
[ "$(run_args codex p-codex | head -n 1)" = --dangerously-bypass-hook-trust ] ||
	fail "the codex schedule did not start Codex with --dangerously-bypass-hook-trust first"
wait_for 'run_args pi p-pi >/dev/null' "the pi schedule did not start Pi with its prompt"
has_pair "$(run_args pi p-pi)" --model prov-b/pi-model-two ||
	fail "Pi was not started with --model prov-b/pi-model-two"
has_pair "$(run_args pi p-pi)" -- "TODO「pi」について" ||
	fail "Pi was not given its prompt after --"
wait_for 'run_args pi p-pi-default >/dev/null' "the pi schedule without a model did not start Pi"
run_args pi p-pi-default | grep -qx -- --model &&
	fail "Pi was given a model its schedule does not name"

# The effort goes to each agent its own way.
wait_for 'run_args claude p-claude-effort >/dev/null' "the effort schedule did not start Claude Code"
has_pair "$(run_args claude p-claude-effort)" --effort high ||
	fail "Claude Code was not started with --effort high"
run_args claude p-default | grep -qx -- --effort &&
	fail "the plain schedule gave Claude Code an effort"
wait_for 'run_args codex p-codex-effort >/dev/null' "the codex effort schedule did not start Codex"
has_pair "$(run_args codex p-codex-effort)" -c 'model_reasoning_effort="medium"' ||
	fail "Codex was not started with -c model_reasoning_effort=\"medium\""
wait_for 'run_args pi p-pi-effort >/dev/null' "the pi effort schedule did not start Pi"
has_pair "$(run_args pi p-pi-effort)" --thinking low ||
	fail "Pi was not started with --thinking low"

# agy and dsh-tui run schedules too: agy with its model and effort, dsh-tui
# with the prompt and what dsh-tui itself last chose.
wait_for 'grep -lq "p-agy" "$HOME"/args-agy-* 2>/dev/null' "the agy schedule did not start agy"
agy_args=$(cat $(grep -l "p-agy" "$HOME"/args-agy-*))
has_pair "$agy_args" --model agy-model-two ||
	fail "agy was not started with --model agy-model-two"
has_pair "$agy_args" --effort xhigh || fail "agy was not started with --effort xhigh"
wait_for 'run_args dsh-tui p-dsh >/dev/null' "the dsh-tui schedule did not start dsh-tui with its prompt"
# A model a schedule keeps for dsh-tui stays unused, as before #67: only
# session start gives dsh-tui a home, patch and backend of amux's.
wait_for 'run_args dsh-tui p-dsh-model >/dev/null' \
    "the dsh-tui schedule with a model did not start dsh-tui"
dsh_args=$(run_args dsh-tui p-dsh-model)
printf '%s\n' "$dsh_args" | grep -qx -- --backend &&
	fail "a dsh-tui schedule's model opened a backend of amux's"
[ "$(printf '%s\n' "$dsh_args" | grep -cx -- --patch)" -eq 1 ] ||
	fail "a dsh-tui schedule's model added a patch: $dsh_args"

# A schedule naming an agent amux does not know is not loaded, so never runs.
sleep 0.5
grep -lqx p-nope "$HOME"/args-* 2>/dev/null && fail "a schedule with an unknown agent ran"

# With claude_command, Claude Code is started through that command, and the
# models of claude_models are listed after Claude Code's own.
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "claude_command": "claude-switch",
 "claude_models": [{"id": "glm-5.3", "name": "GLM 5.3 (OpenCode Go)"}]}
EOF
cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "glm", "projects": ["proj"], "agent": "claude", "model": "glm-5.3",
  "trigger": {"every": "2s"}, "prompt": "p-glm"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_for 'run_args claude-switch p-glm >/dev/null' "claude_command did not start claude-switch"
has_pair "$(run_args claude-switch p-glm)" --model glm-5.3 ||
	fail "claude-switch was not started with --model glm-5.3"
grep -lqx p-glm "$HOME"/args-claude-[0-9]* 2>/dev/null &&
	fail "claude_command still started claude"

# The settings screen shows each schedule's agent and model under it, after
# this project's row. Turn the schedules off first so no more runs start.
cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "夜の点検", "projects": [], "agent": "codex",
  "model": "codex-model-a", "trigger": {"daily": "08:00"}, "prompt": "x"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"

keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen"
keys j j
wait_for 'screen | grep -q "夜の点検"' "スケジュール does not list the schedule"
screen | grep -Eq "エージェント +Codex" || fail "the schedule has no エージェント row showing Codex"
screen | grep -Eq "モデル +Codex Model A" || fail "the schedule has no モデル row showing its model's name"
screen | grep -Eq "effort +既定" || fail "the schedule has no effort row showing 既定"

# Enter on モデル lists the agent's models (hidden ones left out) and saves
# the one chosen.
keys l j j j Enter
wait_for 'screen | grep -q "Codex Model B"' "Enter on モデル does not list Codex's models by name"
screen | grep -q "Careful model B." || fail "the model list does not show the description"
screen | grep -q "codex-hidden" && fail "the list has a model Codex hides"
screen | grep -q "既定" || fail "the model list has no 既定"
keys "Codex Model B" Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = codex-model-b ]' \
	"choosing a model did not save it"
wait_for 'screen | grep -Eq "モデル +Codex Model B"' "the モデル row does not show the chosen model"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["prompt"]')" = x ] ||
	fail "saving the model changed the prompt"

# Enter on effort lists the levels and saves the one chosen.
keys j Enter
wait_for 'screen | grep -q "xhigh"' "Enter on effort does not list the levels"
keys high Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"effort\")")" = high ]' \
	"choosing an effort did not save it"
wait_for 'screen | grep -Eq "effort +high"' "the effort row does not show the chosen effort"
keys k

# A model that does not take the chosen effort drops it: Codex Model A has
# only low and medium.
keys Enter
wait_for 'screen | grep -q "Codex Model A"' "the model list does not open again"
keys "Codex Model A" Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "\"effort\" in j[\"schedules\"][0]")" = False ]' \
	"a model without the chosen effort kept it"
wait_for 'screen | grep -Eq "effort +既定"' "the effort row does not go back to 既定"

# An effort list opened before the model changed does not save its choice for
# the new model. Codex Model B does not take medium, which Model A does.
keys j Enter
wait_for 'screen | grep -q "┌─effort"' "the effort list does not open again"
python3 - "$CONF/schedules.json" <<'EOF' || fail "could not change the model in the file"
import json, sys
p = sys.argv[1]
with open(p) as f:
    j = json.load(f)
j["schedules"][0]["model"] = "codex-model-b"
with open(p, "w") as f:
    json.dump(j, f)
EOF
$INNER reload-settings || fail "reload-settings failed"
keys medium Enter
sleep 1
[ "$(jq_ "$CONF/schedules.json" '"effort" in j["schedules"][0]')" = False ] ||
	fail "an effort chosen from the old list was saved for the new model"
keys k

# Enter on エージェント lists the agents, agy and dsh-tui among them; another
# agent drops the old model and effort.
keys k Enter
wait_for 'screen | grep -q "Pi"' "Enter on エージェント does not list the agents"
screen | grep -q "dsh-tui" || fail "the agent list has no dsh-tui"
screen | grep -q "Antigravity CLI" || fail "the agent list has no Antigravity CLI"
keys Pi Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"agent\")")" = pi ]' \
	"choosing an agent did not save it"
[ "$(jq_ "$CONF/schedules.json" '"model" in j["schedules"][0]')" = False ] ||
	fail "changing the agent kept the old agent's model"
[ "$(jq_ "$CONF/schedules.json" '"effort" in j["schedules"][0]')" = False ] ||
	fail "changing the agent kept the old agent's effort"
wait_for 'screen | grep -Eq "モデル +既定"' "the モデル row does not go back to 既定"

# Picking the agent it already has keeps its model.
keys j Enter
wait_for 'screen | grep -q "prov-a/pi-model-one"' "the model list does not open for Pi"
keys pi-model-one Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = prov-a/pi-model-one ]' \
	"choosing pi-model-one did not save it"
keys k Enter
wait_for 'screen | grep -q "Claude Code"' "Enter on エージェント does not open the list again"
keys Pi Enter
sleep 0.5
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0].get("model")')" = prov-a/pi-model-one ] ||
	fail "picking the same agent again dropped the model"

# Pi's list comes from pi --list-models, as provider/model.
keys j Enter
wait_for 'screen | grep -q "prov-a/pi-model-one"' "the model list does not have Pi's models"
keys pi-model-two Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = prov-b/pi-model-two ]' \
	"choosing a Pi model did not save it"

# 既定 takes the model out again.
keys Enter
wait_for 'screen | grep -q "prov-a/pi-model-one"' "the model list does not open again"
keys 既定 Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "\"model\" in j[\"schedules\"][0]")" = False ]' \
	"choosing 既定 did not take the model out"

# reload-settings asks pi for its models again.
keys Escape
sed -i 's/pi-model-two/pi-model-new/' "$DIR/bin/pi"
$INNER reload-settings || fail "reload-settings failed"
sleep 1
keys , j j
wait_for 'screen | grep -q "夜の点検"' "スケジュール is not shown again"
keys l j j j Enter
wait_for 'screen | grep -q "prov-b/pi-model-new"' "reload-settings did not list pi's new model"

# Claude Code's models are listed as its /model lists them, then the models
# of claude_models.
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "claude_models": [{"id": "glm-5.3", "name": "GLM 5.3 (OpenCode Go)"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys Escape
sleep 0.6
keys Escape
keys , j j
wait_for 'screen | grep -q "夜の点検"' "スケジュール is not shown for Claude Code"
keys l j j Enter
wait_for 'screen | grep -q "Claude Code"' "the agent list does not open"
keys "Claude Code" Enter
keys j Enter
wait_for 'screen | grep -q "Opus 5.5 · Best for everyday, complex tasks"' \
	"the Claude Code model list does not show /model's names and descriptions"
screen | grep -q "Fable 5.2" || fail "the Claude Code model list has no Fable"
screen | grep -q "GLM 5.3 (OpenCode Go)" || fail "the Claude Code model list has no claude_models entry"
keys "GLM 5.3" Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = glm-5.3 ]' \
	"choosing GLM 5.3 did not save glm-5.3"
wait_for 'screen | grep -Eq "モデル +GLM 5.3 \(OpenCode Go\)"' "the モデル row does not show GLM 5.3 by name"

# agy's models come from agy models, by name.
keys k Enter
wait_for 'screen | grep -q "Antigravity CLI"' "the agent list does not open for agy"
keys "Antigravity CLI" Enter
keys j Enter
wait_for 'screen | grep -q "Agy Model Two (Low)"' "the agy model list does not have agy's models"
keys "Agy Model Two" Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = agy-model-two ]' \
	"choosing an agy model did not save it"

# dsh-tui keeps the model and effort it chose itself: its rows say so.
keys k Enter
wait_for 'screen | grep -q "dsh-tui"' "the agent list does not open for dsh-tui"
keys dsh-tui Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"agent\")")" = dsh-tui ]' \
	"choosing dsh-tui did not save it"
wait_for 'screen | grep -E "モデル +" | grep -q "dsh-tui"' "the モデル row does not say dsh-tui chooses it"
keys Escape

# Saving a schedule from the CLI reloads the schedules but does not ask pi
# for its models again: that is left to startup and reload-settings.
calls=$(wc -l <"$HOME/list-models-calls")
$INNER schedule disable 夜の点検 --project proj >/dev/null || fail "schedule disable failed"
$INNER schedule enable 夜の点検 --project proj >/dev/null || fail "schedule enable failed"
sleep 1
[ "$(wc -l <"$HOME/list-models-calls")" = "$calls" ] ||
	fail "saving a schedule ran pi --list-models again"

# The CLI sets the effort and takes the new agents.
$INNER schedule edit 夜の点検 --agent agy --effort low >/dev/null ||
	fail "schedule edit --agent agy --effort low failed"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0].get("effort")')" = low ] ||
	fail "schedule edit --effort did not save it"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0].get("agent")')" = agy ] ||
	fail "schedule edit --agent agy did not save it"

exit 0
