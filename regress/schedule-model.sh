#!/bin/sh

# A schedule in schedules.json may name its agent (claude, codex or pi) and
# model (#104). A run starts that agent with that model and the prompt; a
# schedule with neither starts Claude Code with its own default model. On the
# settings screen, each schedule has an エージェント and a モデル row whose
# Enter opens a list to pick from, saved to schedules.json.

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
for agent in claude codex pi; do
	cat >"$DIR/bin/$agent" <<EOF
#!/bin/sh
if [ "\$1" = --list-models ]; then
	echo x >>"$HOME/list-models-calls"
	echo "provider      model         context  max-out  thinking  images"
	echo "prov-a        pi-model-one  1M       384K     yes       no"
	echo "prov-b        pi-model-two  1M       384K     yes       no"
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
 {"slug": "codex-model-a", "visibility": "list", "tags": ["fast"], "note": null},
 {"slug": "codex-hidden", "visibility": "hide"},
 {"slug": "codex-model-b", "visibility": "list", "tags": []}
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
 {"name": "既定", "enabled": true, "projects": ["proj"],
  "trigger": {"every": "2s"}, "prompt": "p-default"},
 {"name": "opus", "enabled": true, "projects": ["proj"], "agent": "claude",
  "model": "opus", "trigger": {"every": "2s"}, "prompt": "p-claude"},
 {"name": "codex", "enabled": true, "projects": ["proj"], "agent": "codex",
  "model": "codex-model-a", "trigger": {"every": "2s"}, "prompt": "p-codex"},
 {"name": "pi", "enabled": true, "projects": ["proj"], "agent": "pi",
  "model": "prov-b/pi-model-two", "trigger": {"every": "2s"},
  "prompt": "p-pi"},
 {"name": "pi 既定", "enabled": true, "projects": ["proj"], "agent": "pi",
  "trigger": {"every": "2s"}, "prompt": "p-pi-default"},
 {"name": "使えない", "enabled": true, "projects": ["proj"],
  "agent": "dsh-tui", "trigger": {"every": "2s"}, "prompt": "p-dsh"}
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
wait_for 'run_args pi p-pi >/dev/null' "the pi schedule did not start Pi with its prompt"
has_pair "$(run_args pi p-pi)" --model prov-b/pi-model-two ||
	fail "Pi was not started with --model prov-b/pi-model-two"
has_pair "$(run_args pi p-pi)" -- "TODO「pi」について" ||
	fail "Pi was not given its prompt after --"
wait_for 'run_args pi p-pi-default >/dev/null' "the pi schedule without a model did not start Pi"
run_args pi p-pi-default | grep -qx -- --model &&
	fail "Pi was given a model its schedule does not name"

# A schedule naming an agent it can not use is not loaded, so never runs.
sleep 0.5
grep -lqx p-dsh "$HOME"/args-* 2>/dev/null && fail "a dsh-tui schedule ran"

# The settings screen shows each schedule's agent and model under it, after
# this project's row. Turn the schedules off first so no more runs start.
cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "夜の点検", "enabled": false, "projects": [], "agent": "codex",
  "model": "codex-model-a", "trigger": {"daily": "08:00"}, "prompt": "x"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"

keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen"
keys j j
wait_for 'screen | grep -q "夜の点検"' "スケジュール does not list the schedule"
screen | grep -Eq "エージェント +Codex" || fail "the schedule has no エージェント row showing Codex"
screen | grep -Eq "モデル +codex-model-a" || fail "the schedule has no モデル row showing its model"

# Enter on モデル lists the agent's models (hidden ones left out) and saves
# the one chosen.
keys l j j j Enter
wait_for 'screen | grep -q "codex-model-b"' "Enter on モデル does not list Codex's models"
screen | grep -q "codex-hidden" && fail "the list has a model Codex hides"
screen | grep -q "既定" || fail "the model list has no 既定"
keys codex-model-b Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"model\")")" = codex-model-b ]' \
	"choosing a model did not save it"
wait_for 'screen | grep -Eq "モデル +codex-model-b"' "the モデル row does not show the chosen model"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["prompt"]')" = x ] ||
	fail "saving the model changed the prompt"

# Enter on エージェント lists the agents; another agent drops the old model.
keys k Enter
wait_for 'screen | grep -q "Pi"' "Enter on エージェント does not list the agents"
screen | grep -q "dsh-tui" && fail "the agent list has an agent schedules can not use"
keys Pi Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0].get(\"agent\")")" = pi ]' \
	"choosing an agent did not save it"
[ "$(jq_ "$CONF/schedules.json" '"model" in j["schedules"][0]')" = False ] ||
	fail "changing the agent kept the old agent's model"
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

# Saving a schedule from the CLI reloads the schedules but does not ask pi
# for its models again: that is left to startup and reload-settings.
calls=$(wc -l <"$HOME/list-models-calls")
$INNER schedule disable 夜の点検 >/dev/null || fail "schedule disable failed"
$INNER schedule enable 夜の点検 >/dev/null || fail "schedule enable failed"
sleep 1
[ "$(wc -l <"$HOME/list-models-calls")" = "$calls" ] ||
	fail "saving a schedule ran pi --list-models again"

exit 0
