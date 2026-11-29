#!/bin/sh

# A snippet in settings.json may name its agent, model and effort (#22), as a
# schedule does: {"text": ..., "agent": ..., "model": ..., "effort": ...}. A
# snippet that starts a card's conversation starts that agent with that model
# and effort; a plain string snippet starts the default agent as before. On
# the settings screen each snippet has an エージェント row, and モデル and
# effort rows once an agent is chosen, picked from the schedules' lists.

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
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$HOME/.codex" "$DIR/bin"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lsnipagent-inner -f/dev/null"
OUTER="$TEST_TMUX -Lsnipagent-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents: each records its arguments, one per line, in
# args-<agent>-<pid>. pi also lists its models.
for agent in claude codex pi; do
	cat >"$DIR/bin/$agent" <<EOF
#!/bin/sh
if [ "\$1" = --list-models ]; then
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

cat >"$HOME/.codex/models_cache.json" <<'EOF'
{"fetched_at": null, "models": [
 {"slug": "codex-model-a", "display_name": "Codex Model A",
  "description": "Fast model A.", "visibility": "list", "tags": [],
  "supported_reasoning_levels": [
   {"effort": "low", "description": "Fast"},
   {"effort": "medium", "description": "Balanced"}]},
 {"slug": "codex-model-b", "display_name": "Codex Model B",
  "description": "Slow model B.", "visibility": "list", "tags": [],
  "supported_reasoning_levels": [
   {"effort": "high", "description": "Slow"}]}
]}
EOF

cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "claude_models": [{"id": "glm-5.3", "name": "GLM 5.3 (OpenCode Go)"}],
 "snippets": ["既定のまま",
  {"text": "Codexで", "agent": "codex", "model": "codex-model-a",
   "effort": "low"},
  {"text": "GLMで", "agent": "claude", "model": "glm-5.3", "effort": "high"}]}
EOF

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- args ---" >&2
	for f in "$HOME"/args-*; do echo "$f:"; cat "$f"; done >&2 2>/dev/null
	echo "--- settings.json ---" >&2
	cat "$CONF/settings.json" >&2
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

# The i-th snippet of settings.json as JSON, a string or an object.
snippet()
{
	python3 -c '
import json, sys
s = json.load(open(sys.argv[1])).get("snippets", [])
i = int(sys.argv[2])
print(json.dumps(s[i], ensure_ascii=False, sort_keys=True) if i < len(s) else "")
' "$CONF/settings.json" "$1"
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

close_cards()
{
	$INNER list-windows -t proj -F '#{window_id} #{@card_kind}' |
		while read -r id kind; do
			[ -n "$kind" ] && $INNER kill-window -t "$id"
		done
	sleep 0.2
}

# Start the card's conversation with the snippet $2 rows below the chat row.
start_snippet()
{
	keys Enter
	wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
	n=0
	while [ "$n" -lt "$1" ]; do
		keys Down
		n=$((n + 1))
	done
	keys Enter
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 40 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell /bin/sh || exit 1
$INNER set -s escape-time 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 40 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
$OUTER set -s escape-time 0 || exit 1
wait_for 'screen | grep -q "fix the bug"' "no TODO shown"

# A snippet with an agent, model and effort starts that agent with them.
start_snippet 2
wait_for 'run_args codex Codexで >/dev/null' "the snippet did not start Codex"
has_pair "$(run_args codex Codexで)" -m codex-model-a ||
	fail "Codex was not started with the snippet's model"
has_pair "$(run_args codex Codexで)" -c 'model_reasoning_effort="low"' ||
	fail "Codex was not started with the snippet's effort"

# With the card's conversation open, a snippet is only sent to it, so its row
# shows no agent, model or effort.
keys Enter
wait_for 'screen | grep -q "会話を開く"' "Enter does not offer the card's conversation"
screen | grep -q "Codex · Codex Model A" &&
	fail "a snippet sent to the open conversation shows the agent it would start"
keys Escape
wait_for '! screen | grep -q "会話を開く"' "the picker did not close on Escape"
close_cards

# Claude Code takes the models of claude_models too.
start_snippet 3
wait_for 'run_args claude GLMで >/dev/null' "the snippet did not start Claude Code"
has_pair "$(run_args claude GLMで)" --model glm-5.3 ||
	fail "Claude Code was not started with the snippet's model"
has_pair "$(run_args claude GLMで)" --effort high ||
	fail "Claude Code was not started with the snippet's effort"
close_cards

# A plain snippet starts the default agent with its own defaults.
start_snippet 1
wait_for 'run_args claude 既定のまま >/dev/null' "the plain snippet did not start Claude Code"
run_args claude 既定のまま | grep -qx -- --model &&
	fail "the plain snippet gave Claude Code a model"
run_args claude 既定のまま | grep -qx -- --effort &&
	fail "the plain snippet gave Claude Code an effort"
close_cards

# The new-chat list shows what each snippet starts, so rows with the same text
# can be told apart.
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "Codexで  Codex · Codex Model A · low" ||
	fail "the Codex snippet's row does not show its agent, model and effort"
screen | grep -q "GLMで  Claude Code · GLM 5.3 (OpenCode Go) · high" ||
	fail "the GLM snippet's row does not show its agent, model and effort"
screen | grep -Eq "既定のまま +[^ │]" &&
	fail "the plain snippet's row shows a setting it does not have"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"

cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "claude_models": [{"id": "custom-sonnet", "name": "Sonnet"}],
 "snippets": [
  {"text": "同じ指示", "agent": "claude", "model": "sonnet", "effort": "high"},
  {"text": "同じ指示", "agent": "claude", "model": "custom-sonnet", "effort": "high"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -Eq '同じ指示.*Sonnet \(sonnet\).*high' ||
	fail "the built-in Sonnet row does not show its model ID"
screen | grep -Eq '同じ指示.*Sonnet \(custom-sonnet\).*high' ||
	fail "the custom Sonnet row does not show its model ID"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"

cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "claude_models": [
 {"id": "claude-sonnet-4-5-20250929", "name": "Claude Sonnet 4"},
 {"id": "claude-sonnet-4-20250514", "name": "Claude Sonnet 4"}],
 "snippets": [
 {"text": "同じ長い本文が先頭から続きます。これはレビューのための長い共通部分です。 結末 A", "agent": "claude", "model": "claude-sonnet-4-5-20250929", "effort": "high"},
 {"text": "同じ長い本文が先頭から続きます。これはレビューのための長い共通部分です。 結末 A", "agent": "claude", "model": "claude-sonnet-4-20250514", "effort": "high"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
$OUTER resize-window -t outer -x 80 || fail "resize-window failed"
sleep 0.3
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -Eq '同じ長い.*….*結末 A.*claude-sonnet-4-5-20250929.*high' ||
	fail "the first long snippet with a same-name model does not show its ending and model ID"
screen | grep -Eq '同じ長い.*….*結末 A.*claude-sonnet-4-20250514.*high' ||
	fail "the second long snippet with a same-name model does not show its ending and model ID"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"
$OUTER resize-window -t outer -x 160 || fail "resize-window failed"
sleep 0.3

cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "snippets": [
 {"text": "同じ長い本文が先頭から続きます。これはレビューのための長い共通部分です。 結末 A", "agent": "codex", "model": "codex-model-a", "effort": "low"},
 {"text": "同じ長い本文が先頭から続きます。これはレビューのための長い共通部分です。 結末 B", "agent": "codex", "model": "codex-model-a", "effort": "low"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
$OUTER resize-window -t outer -x 80 || fail "resize-window failed"
sleep 0.3
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -Eq '同じ長い.*….*結末 A.*Codex · Codex Model A · low' ||
	fail "the first long snippet does not show its ending and settings"
screen | grep -Eq '同じ長い.*….*結末 B.*Codex · Codex Model A · low' ||
	fail "the second long snippet does not show its ending and settings"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"
$OUTER resize-window -t outer -x 160 || fail "resize-window failed"
sleep 0.3

cat >"$CONF/settings.json" <<'EOF'
{"language":"ja", "snippets":[{"text":"Please examine all changes thoroughly and ❤️ then use parser rules","agent":"claude","model":"sonnet","effort":"high"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
$OUTER resize-window -t outer -x 80 || fail "resize-window failed"
sleep 0.3
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -Fq 'then use parser rules  Claude Code · Sonnet · high' ||
	fail "a combining character after the ellipsis cuts off the effort"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"
$OUTER resize-window -t outer -x 160 || fail "resize-window failed"
sleep 0.3

# A snippet too long for the terminal is cut to keep its agent, model and
# effort in view.
long=$(printf 'あ%.0s' $(seq 1 90))
printf '{"language": "ja", "snippets": [{"text": "%s", "agent": "codex", "model": "codex-model-a", "effort": "low"}]}\n' \
	"$long" >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "Codex · Codex Model A · low" ||
	fail "a long snippet's row does not show its agent, model and effort"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"

# In a terminal too narrow to cut it and keep the settings, the label is kept
# whole and the end of the row is cut instead.
printf '{"language": "ja", "snippets": [{"text": "レビューして", "agent": "codex", "model": "codex-model-a", "effort": "low"}]}\n' \
	>"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
$OUTER resize-window -t outer -x 40 || fail "resize-window failed"
sleep 0.3
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "レビューして" ||
	fail "a narrow terminal cut the snippet's label"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"
$OUTER resize-window -t outer -x 160 || fail "resize-window failed"
sleep 0.3
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "claude_models": [{"id": "glm-5.3", "name": "GLM 5.3 (OpenCode Go)"}],
 "snippets": ["既定のまま",
  {"text": "Codexで", "agent": "codex", "model": "codex-model-a",
   "effort": "low"},
  {"text": "GLMで", "agent": "claude", "model": "glm-5.3", "effort": "high"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"

# The settings screen shows each snippet's agent, and the model and effort of
# one with an agent.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen"
keys j j j
wait_for 'screen | grep -q "Codexで"' "スニペット does not list the snippets"
screen | grep -Eq "エージェント +既定（Claude Code）" ||
	fail "the plain snippet's エージェント row does not show 既定（Claude Code）"
screen | grep -Eq "エージェント +Codex" || fail "no エージェント row shows Codex"
screen | grep -Eq "モデル +Codex Model A" || fail "no モデル row shows Codex Model A"
screen | grep -Eq "effort +low" || fail "no effort row shows low"
screen | grep -Eq "モデル +GLM 5.3 \(OpenCode Go\)" ||
	fail "no モデル row shows GLM 5.3 by name"
[ "$(screen | grep -Ec "モデル +")" -eq 2 ] ||
	fail "the plain snippet has a モデル row"

# Enter on the plain snippet's エージェント lists 既定 and the schedules'
# agents; choosing one saves the snippet as an object.
keys l j Enter
wait_for 'screen | grep -q "Pi"' "Enter on エージェント does not list the agents"
screen | grep -q "Antigravity CLI" || fail "the agent list has no Antigravity CLI"
keys Pi Enter
wait_for '[ "$(snippet 0)" = "{\"agent\": \"pi\", \"text\": \"既定のまま\"}" ]' \
	"choosing Pi did not save it: $(snippet 0)"
wait_for 'screen | grep -Eq "エージェント +Pi"' "the エージェント row does not show Pi"

# Now it has モデル and effort rows, saved as chosen.
keys j Enter
wait_for 'screen | grep -q "prov-b/pi-model-two"' "Enter on モデル does not list Pi's models"
keys pi-model-two Enter
wait_for '[ "$(snippet 0)" = "{\"agent\": \"pi\", \"model\": \"prov-b/pi-model-two\", \"text\": \"既定のまま\"}" ]' \
	"choosing a model did not save it: $(snippet 0)"
keys j Enter
wait_for 'screen | grep -q "low"' "Enter on effort does not list the levels"
keys low Enter
wait_for '[ "$(snippet 0)" = "{\"agent\": \"pi\", \"effort\": \"low\", \"model\": \"prov-b/pi-model-two\", \"text\": \"既定のまま\"}" ]' \
	"choosing an effort did not save it: $(snippet 0)"

# Back to 既定: the model and effort go with it, and it is a string again.
keys k k Enter
wait_for 'screen | grep -q "Antigravity CLI"' "the agent list does not open again"
keys 既定 Enter
wait_for '[ "$(snippet 0)" = "\"既定のまま\"" ]' \
	"choosing 既定 did not make it a plain snippet: $(snippet 0)"
wait_for '[ "$(screen | grep -Ec "モデル +")" -eq 2 ]' \
	"the モデル row stays after choosing 既定"

# Editing a snippet's text keeps its agent, model and effort.
keys k j j Enter
wait_for 'screen | grep -q "スニペット:"' "Enter does not edit the Codex snippet"
keys C-u
keys -l "Codexでやって"
keys Enter
wait_for '[ "$(snippet 1)" = "{\"agent\": \"codex\", \"effort\": \"low\", \"model\": \"codex-model-a\", \"text\": \"Codexでやって\"}" ]' \
	"editing the text lost the agent: $(snippet 1)"
keys Escape

# Of two snippets with the same text, the one whose row was used changes.
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "snippets": ["同じ", "同じ"]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys , j j j
wait_for 'screen | grep -q "同じ"' "スニペット does not list the same snippets"
keys l j j j Enter
wait_for 'screen | grep -q "Antigravity CLI"' "the second snippet's agent list does not open"
keys Codex Enter
wait_for '[ "$(snippet 1)" = "{\"agent\": \"codex\", \"text\": \"同じ\"}" ]' \
	"the second snippet did not get Codex: $(snippet 1)"
[ "$(snippet 0)" = '"同じ"' ] || fail "the first snippet changed: $(snippet 0)"
keys Escape

# Same-text snippets differ in the new-chat list by what they start.
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "同じ  Codex" ||
	fail "the picker does not show which same-text snippet starts Codex"
keys Escape
wait_for '! screen | grep -q "新規チャット"' "the picker did not close on Escape"

# An effort list opened for one model does not save when another terminal has
# changed the model while it was open.
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "snippets": [{"text": "指定で", "agent": "codex", "model": "codex-model-a"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys , j j j l j j j Enter
wait_for 'screen | grep -q "┌─effort"' "the effort list does not open"
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja",
 "snippets": [{"text": "指定で", "agent": "codex", "model": "codex-model-b"}]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys low Enter
wait_for '! screen | grep -q "┌─effort"' "low was not chosen from the effort list"
wait_for '[ "$(snippet 0)" = "{\"agent\": \"codex\", \"model\": \"codex-model-b\", \"text\": \"指定で\"}" ]' \
	"an effort chosen for the old model was saved: $(snippet 0)"
keys Escape

# An agent list opened for one row does not save when another terminal has
# deleted a row while it was open, even if a same-text row now sits at the
# index.
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "snippets": ["同じ", "同じ", "同じ"]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys , j j j l j j j Enter
wait_for 'screen | grep -q "Antigravity CLI"' "the second snippet's agent list does not open"
cat >"$CONF/settings.json" <<'EOF'
{"language": "ja", "snippets": ["同じ", "同じ"]}
EOF
$INNER reload-settings || fail "reload-settings failed"
keys Codex Enter
wait_for '! screen | grep -q "Antigravity CLI"' "Codex was not chosen from the agent list"
wait_for '[ "$(snippet 0)" = "\"同じ\"" -a "$(snippet 1)" = "\"同じ\"" ]' \
	"a choice meant for a deleted row was saved: $(snippet 0) $(snippet 1)"

exit 0
