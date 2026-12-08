#!/bin/sh

# Codex, Pi, dsh-tui and agy open from a card like Claude Code: settings.json
# "agent" picks the one Enter opens, the m dialog starts any of them, the
# header names the agent, and each one's state shows on the card.

NODE=$(command -v node)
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
INNER="$TEST_TMUX -Lagents-inner -f/dev/null"
OUTER="$TEST_TMUX -Lagents-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents. Each records its arguments and what it is typed.
# A typed line names something for it to do:
# - codex: run the ~/.codex/hooks.json commands for that event (UserPromptSubmit,
#   PermissionRequest, Stop), as Codex does, with a JSON object on stdin.
# - dsh-tui: print OSC 7501 with that state (working, blocked, done).
for a in claude codex pi dsh-tui; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
printf '%s\n' "\$*" >"$HOME/$a-args"
printf '%s\n' "\${AMUX_NAME_TODO-}" >"$HOME/$a-name"
stty -echo
while IFS= read -r line; do
	printf '%s\n' "\$line" >>"$HOME/$a-input"
	case $a in
	codex)
		python3 -c '
import json, subprocess, sys
hooks = json.load(open(sys.argv[1]))["hooks"].get(sys.argv[2], [])
for group in hooks:
    for h in group["hooks"]:
        subprocess.run(h["command"], shell=True, input=b"{}")
' "$HOME/.codex/hooks.json" "\$line"
		;;
	dsh-tui)
		printf '\033]7501;state=%s:app=dsh-tui\033\\\\' "\$line"
		;;
	esac
done
EOF
	chmod +x "$DIR/bin/$a"
done
PATH=$DIR/bin:$(dirname "$TEST_AMUX_TODO"):$PATH
export PATH
[ -x "$NODE" ] || {
	echo "no node: Pi's extension and dsh-tui's plugin run on node" >&2
	exit 1
}

# Someone's own Codex hook, which amux must keep.
mkdir -p "$HOME/.codex"
cat >"$HOME/.codex/hooks.json" <<'EOF'
{"hooks": {"Stop": [{"hooks": [{"type": "command", "command": "echo mine >>$HOME/mine"}]}]}}
EOF

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{@ai_state} #{pane_start_command}' >&2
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

screen()
{
	$OUTER capture-pane -pt outer
}

# The @ai_state of the window running $1.
state()
{
	$INNER list-windows -t proj -F '#{@ai_state} #{pane_start_command}' |
		sed -n "s/^\([a-z]*\) .*$1.*/\1/p" | head -1
}

# Type a line into the agent the keys are on.
titles()
{
	$TEST_AMUX_TODO list 1
}

type_line()
{
	keys -l "$1"
	keys Enter
}

printf '{"language": "ja", "agent": "codex"}\n' >"$HOME/.config/amux/settings.json"

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 20 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "fix the bug"' "no TODO shown"

# Enter opens the settings' agent, Codex, with its name in the header.
keys Enter
wait_for '[ -f "$HOME/codex-args" ]' "Enter did not open codex from settings.json"
[ -f "$HOME/claude-args" ] && fail "Enter opened claude, not the settings' agent"
wait_for 'screen | grep -q "codex  fix the bug"' "the header does not name codex"
# Someone opening a card can answer Codex's hook review, so it stays (#69).
grep -q -- --dangerously-bypass-hook-trust "$HOME/codex-args" &&
	fail "a card's Codex skips the hook review"

# amux adds its hooks to ~/.codex/hooks.json once and keeps the user's own:
# one for the state of each event, one that names a TODO made with A, and one
# that records the conversation.
python3 -c '
import json, sys
hooks = json.load(open(sys.argv[1]))["hooks"]
for event, want in (("UserPromptSubmit", 3), ("PermissionRequest", 1), ("Stop", 1)):
    n = sum(1 for g in hooks.get(event, []) for h in g["hooks"]
        if "AMUX_PANE" in h["command"])
    if n != want:
        sys.exit("%s has %d amux hooks" % (event, n))
if not any("mine" in h["command"] for g in hooks["Stop"] for h in g["hooks"]):
    sys.exit("the user hook is gone")
' "$HOME/.codex/hooks.json" || fail "the amux hooks are not in ~/.codex/hooks.json"

# Codex's hooks set the card's state.
type_line UserPromptSubmit
wait_for '[ "$(state codex)" = working ]' "codex's UserPromptSubmit did not set working"
type_line PermissionRequest
wait_for '[ "$(state codex)" = waiting ]' "codex's PermissionRequest did not set waiting"
type_line Stop
wait_for '[ "$(state codex)" = replied ]' "codex's Stop did not set replied"
wait_for 'grep -q mine "$HOME/mine" 2>/dev/null' "the user's own hook did not run"

# Outside amux the hooks do nothing and do not fail Codex.
python3 -c '
import json, os, subprocess, sys
env = dict(os.environ)
env.pop("AMUX_PANE", None)
env.pop("TMUX", None)
hooks = json.load(open(sys.argv[1]))["hooks"]
for event in ("UserPromptSubmit", "PermissionRequest", "Stop"):
    for g in hooks[event]:
        for h in g["hooks"]:
            if "AMUX_PANE" in h["command"]:
                r = subprocess.run(h["command"], shell=True, input=b"{}",
                    env=env, capture_output=True)
                if r.returncode != 0 or r.stdout or r.stderr:
                    sys.exit("%s: %r" % (event, r))
' "$HOME/.codex/hooks.json" || fail "the amux hooks fail outside amux"

# The dialog has no row per agent (#58): a new conversation uses the default
# agent, which settings.json picks.
agent()
{
	printf '{"language": "ja", "agent": "%s"}\n' "$1" >"$HOME/.config/amux/settings.json"
	$INNER reload-settings || fail "reload-settings failed"
}
keys C-]
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog"
screen | grep -v "新しい会話を始める" | grep -q "で始める" &&
	fail "the dialog still has a row per agent"
keys Escape

# Pi runs with amux's extension, which reports its state with OSC 7501 as
# dsh-tui does (the real Pi runs it; the stand-in only checks it is there).
agent pi
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog for pi"
keys Enter
wait_for '[ -f "$HOME/pi-args" ]' "新しい会話を始める did not start pi"
ext=$(sed -n 's/.*-e \([^ ]*\).*/\1/p' "$HOME/pi-args")
[ -n "$ext" ] && [ -f "$ext" ] || fail "pi is not given an extension: $(cat "$HOME/pi-args")"
for event in agent_start agent_settled; do
	grep -q "$event" "$ext" || fail "the pi extension does not handle $event"
done
grep -q 7501 "$ext" || fail "the pi extension does not report its state with OSC 7501"

wait_for 'screen | grep -q "pi  fix the bug"' "the header does not name pi"
[ -z "$(cat "$HOME/pi-name")" ] || fail "a named TODO has Pi name it"

# dsh-tui reports its state with OSC 7501. It is always given amux's plugin,
# which also records its conversation.
keys C-]
agent dsh-tui
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog for dsh-tui"
keys Enter
wait_for '[ -f "$HOME/dsh-tui-args" ]' "新しい会話を始める did not start dsh-tui"
[ -z "$(cat "$HOME/dsh-tui-name")" ] || fail "a named TODO has dsh-tui name it"
type_line working
wait_for '[ "$(state dsh-tui)" = working ]' "dsh-tui's working did not set working"
type_line blocked
wait_for '[ "$(state dsh-tui)" = waiting ]' "dsh-tui's blocked did not set waiting"
type_line done
wait_for '[ "$(state dsh-tui)" = replied ]' "dsh-tui's done did not set replied"

# A on the board opens a TODO waiting for its first prompt. With Pi, the
# extension asks Pi's own model for a name with the prompt Pi took, and hands
# amux-todo the finished name. It asks once, with streamSimple, which routes a
# virtual model such as local/ds. A reply cut short by an error names nothing.
keys C-]
agent pi
keys A
wait_for '[ -n "$(cat "$HOME/pi-name" 2>/dev/null)" ]' "A did not have Pi name its TODO"
cp "$(sed -n 's/.*-e \([^ ]*\).*/\1/p' "$HOME/pi-args")" "$DIR/pi-extension.mjs"
pi_names()
{
	AMUX_NAME_TODO=$(cat "$HOME/pi-name") "$NODE" --input-type=module -e '
const ext = await import(process.argv[1]);
const handlers = {};
ext.default({ on: (name, f) => { handlers[name] = f; } });
const asked = [];
const ctx = {
	model: { id: "test-model" },
	modelRegistry: {
		streamSimple: (model, context) => {
			asked.push(context.messages[0].content[0].text);
			return { result: async () => JSON.parse(process.argv[2]) };
		},
	},
};
const start = (prompt) => handlers.before_agent_start({
	type: "before_agent_start", messageType: "user", prompt,
}, ctx);
await start("一覧の列幅がずれているので直してほしい");
await start("もう一つ");
await new Promise((r) => setTimeout(r, 200));
if (asked.length !== 1 || !asked[0].includes("列幅")) {
	console.error("asked", asked);
	process.exit(1);
}
' "$DIR/pi-extension.mjs" "$1" >/dev/null
}
pi_names '{"stopReason": "error", "content": [{"type": "text", "text": "列幅"}]}' ||
	fail "the pi extension did not ask its model once with the first prompt"
sleep 0.5
titles | grep -q "指示待ち" || fail "a reply cut short by an error named the TODO"
pi_names '{"stopReason": "stop", "content": [{"type": "text", "text": "列幅を直す"}]}' ||
	fail "the pi extension did not ask its model once with the first prompt"
wait_for 'titles | grep -q "列幅を直す"' "the pi extension did not name the TODO"
titles | grep -q "指示待ち" && fail "the TODO kept its placeholder name"

# With dsh-tui, amux's plugin comes as a --patch overlay so the user's dsh
# profile is left alone. The plugin hands amux-todo the title dsh-tui's own
# model made for the session of the first prompt, and not the stand-in title
# dsh makes when that model fails, nor another session's title.
keys C-]
agent dsh-tui
keys A
wait_for '[ -n "$(cat "$HOME/dsh-tui-name" 2>/dev/null)" ]' "A did not have dsh-tui name its TODO"
patch=$(sed -n 's/^--patch \([^ ]*\).*/\1/p' "$HOME/dsh-tui-args")
[ -n "$patch" ] && [ -f "$patch" ] ||
	fail "dsh-tui is not given a patch: $(cat "$HOME/dsh-tui-args")"
plugin=$(sed -n 's/^ *name: *"\(.*\)"$/\1/p' "$patch")
[ -n "$plugin" ] && [ -f "$plugin" ] || fail "the patch names no plugin: $(cat "$patch")"
AMUX_NAME_TODO=$(cat "$HOME/dsh-tui-name") "$NODE" --input-type=module -e '
const plugin = await import(process.argv[1]);
const handlers = {};
plugin.apply({ on: (name, f) => { handlers[name] = f; } });
const first = { id: "session-first" };
const other = { id: "session-other" };
const event = (session, type, data) => handlers["session/event"](session, { type, data });
const title = (session, text, kind) => event(session, "session/title", {
	title: text, messageSeqs: [1], source: { kind },
});
event(other, "user/message", { source: { kind: "agent-message" } });
event(first, "user/message", { source: { kind: "user" } });
event(other, "user/message", { source: { kind: "user" } });
title(other, "別の会話の名前", "provider");
title(first, "一覧の列幅が", "fallback");
title(first, "テストを足す", "provider");
title(first, "後の名前", "provider");
' "$plugin" || fail "the dsh-tui plugin failed"
wait_for 'titles | grep -q "テストを足す"' "the dsh-tui plugin did not name the TODO"
titles | grep -q "別の会話の名前\|一覧の列幅が\|後の名前" &&
	fail "the dsh-tui plugin named it from another title"

# Claude Code still opens with its hooks.
keys C-]
agent claude
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog for claude"
keys Enter
wait_for '[ -f "$HOME/claude-args" ]' "新しい会話を始める did not start claude"
grep -q -- "--settings" "$HOME/claude-args" || fail "claude is not given its hooks"

# Opening Codex again does not add the hooks twice.
keys C-]
agent codex
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog a fourth time"
rm "$HOME/codex-args"
keys Enter
wait_for '[ -f "$HOME/codex-args" ]' "新しい会話を始める did not start codex"
python3 -c '
import json, sys
hooks = json.load(open(sys.argv[1]))["hooks"]
n = sum(1 for g in hooks["Stop"] for h in g["hooks"] if "AMUX_PANE" in h["command"])
sys.exit(0 if n == 1 else "Stop has %d amux hooks" % n)
' "$HOME/.codex/hooks.json" || fail "the amux hooks were added twice"

# Antigravity CLI (agy) reports its own state with OSC 7501 once amux answers
# its check. It reads a first message only from --prompt-interactive and
# fails on one after --.
cat >"$DIR/bin/agy" <<EOF
#!/bin/sh
[ "\$1" = models ] && exit 0
printf '<%s> ' "\$@" >>"$HOME/agy-args"
echo >>"$HOME/agy-args"
stty -echo
while IFS= read -r line; do
	printf '\033]7501;state=%s:app=antigravity\033\\\\' "\$line"
done
EOF
chmod +x "$DIR/bin/agy"
keys C-]
agent agy
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog for agy"
keys Enter
wait_for '[ -f "$HOME/agy-args" ]' "新しい会話を始める did not start agy"
[ "$(head -1 "$HOME/agy-args")" = "<> " ] ||
	fail "a new conversation gave agy arguments: $(head -1 "$HOME/agy-args")"
wait_for 'screen | grep -q -- "- agy  テストを足す"' "the header does not name agy"
type_line working
wait_for '[ "$(state "sh agy")" = working ]' "agy's working did not set working"
type_line blocked
wait_for '[ "$(state "sh agy")" = waiting ]' "agy's blocked did not set waiting"
type_line done
wait_for '[ "$(state "sh agy")" = replied ]' "agy's done did not set replied"
keys C-]
wait_for 'screen | grep -q "board  Enter"' "C-] did not leave agy for the board"

# A snippet starts agy with it as the first message.
printf '{"language": "ja", "agent": "agy", "snippets": ["- 実装して"]}\n' \
	>"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
$INNER list-windows -t proj -F '#{window_id} #{@card_kind}' |
	while read -r id kind; do
		[ -n "$kind" ] && $INNER kill-window -t "$id"
	done
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat for agy"
keys Down Enter
wait_for 'tail -1 "$HOME/agy-args" 2>/dev/null | grep -q "^<--prompt-interactive=- 実装して> \$"' \
	"agy did not start with the snippet: $(tail -1 "$HOME/agy-args")"

exit 0
