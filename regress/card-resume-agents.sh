#!/bin/sh

# A Codex, Pi or dsh-tui conversation is kept from its first prompt, like
# Claude Code's: after its window closes, the card's m dialog still lists it,
# and picking it resumes it in the same agent.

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
[ -x "$NODE" ] || {
	echo "no node: Pi's extension and dsh-tui's plugin run on node" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lresume-inner -f/dev/null"
OUTER="$TEST_TMUX -Lresume-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents. Each records its arguments, and takes each typed
# line as a prompt the way the real agent tells amux about it:
# - codex runs the UserPromptSubmit commands of ~/.codex/hooks.json with the
#   session id and the prompt on stdin.
# - pi runs before_agent_start of the extension it is given with -e.
# - dsh-tui gives the plugin of the --patch overlay a user/message event.
# - claude runs the Codex hooks too, as a Codex started inside Claude Code
#   (by a plugin, say) does with the environment of Claude Code's window.
cat >"$DIR/pi-prompt.mjs" <<'EOF'
import { copyFileSync } from "node:fs";
const [ext, sid, prompt] = process.argv.slice(2);
copyFileSync(ext, `${ext}.mjs`);
const handlers = {};
(await import(`${ext}.mjs`)).default({ on: (name, f) => { handlers[name] = f; } });
await handlers.before_agent_start({ type: "before_agent_start",
	messageType: "user", prompt }, { sessionManager: { getSessionId: () => sid } });
await new Promise((r) => setTimeout(r, 500));
EOF
cat >"$DIR/dsh-prompt.mjs" <<'EOF'
import { readFileSync } from "node:fs";
const [patch, sid, prompt] = process.argv.slice(2);
const plugin = readFileSync(patch, "utf8").match(/name: *"(.*)"/)[1];
const handlers = {};
(await import(plugin)).apply({ on: (name, f) => { handlers[name] = f; } });
handlers["session/event"]({ id: sid }, { type: "user/message",
	data: { source: { kind: "user" }, content: prompt } });
await new Promise((r) => setTimeout(r, 500));
EOF
for a in claude codex pi dsh-tui; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
printf '%s\n' "\$*" >"$HOME/$a-args"
stty -echo
n=0
while IFS= read -r line; do
	n=\$((n + 1))
	sid=$a-sid-\$n
	case $a in
	claude|codex)
		python3 -c '
import json, subprocess, sys
hooks = json.load(open(sys.argv[1]))["hooks"].get("UserPromptSubmit", [])
data = json.dumps({"session_id": sys.argv[2], "prompt": sys.argv[3]}).encode()
for group in hooks:
    for h in group["hooks"]:
        subprocess.run(h["command"], shell=True, input=data)
' "$HOME/.codex/hooks.json" "\$sid" "\$line"
		;;
	pi)
		ext=\$(printf '%s\n' "\$*" | sed -n 's/.*-e \([^ ]*\).*/\1/p')
		"$NODE" "$DIR/pi-prompt.mjs" "\$ext" "\$sid" "\$line"
		;;
	dsh-tui)
		patch=\$(printf '%s\n' "\$*" | sed -n 's/.*--patch \([^ ]*\).*/\1/p')
		"$NODE" "$DIR/dsh-prompt.mjs" "\$patch" "\$sid" "\$line"
		;;
	esac
	printf '%s\n' "\$sid" >"$HOME/$a-prompted"
done
EOF
	chmod +x "$DIR/bin/$a"
done
PATH=$DIR/bin:$(dirname "$TEST_AMUX_TODO"):$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{@card_agent} #{@conversation} #{pane_start_command}' >&2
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

# Escape and then m within the escape time would reach amux as M-m.
close_dialog()
{
	keys Escape
	wait_for '! screen | grep -q "新しい会話を始める"' "Escape did not close the dialog"
	sleep 0.6
}

agent()
{
	printf '{"language": "ja", "agent": "%s"}\n' "$1" \
	    >"$HOME/.config/amux/settings.json"
	$INNER reload-settings || fail "reload-settings failed"
}

# The window of the TODO running agent $1: its id and @conversation.
agent_window()
{
	$INNER list-windows -t proj -F '#{window_id} #{@card_agent} #{@conversation}' |
	    awk -v a="$1" '$2 == a { print $1, $3 }'
}

printf '{"language": "ja"}\n' >"$HOME/.config/amux/settings.json"
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 24 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 24 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "fix the bug"' "no TODO shown"

# $1 is the agent, $2 the option it resumes with, $3 the first prompt.
check()
{
	a=$1 option=$2 prompt=$3
	agent "$a"
	rm -f "$HOME/$a-args" "$HOME/$a-prompted"
	keys m
	wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the dialog for $a"
	keys Enter
	wait_for '[ -f "$HOME/$a-args" ]' "新しい会話を始める did not start $a"
	keys -l "$prompt"
	keys Enter
	wait_for '[ -f "$HOME/$a-prompted" ]' "$a did not take the prompt"
	wait_for '[ "$(agent_window "$a" | cut -d" " -f2)" = "$a-sid-1" ]' \
	    "the $a window does not hold the conversation it is in"
	keys C-]

	# The first prompt names the conversation, so the open window is one
	# row with that name.
	keys m
	wait_for 'screen | grep -q "$prompt"' "the dialog does not name the $a conversation"
	[ "$(screen | grep -c "$prompt")" -eq 1 ] ||
		fail "the open $a conversation is listed twice"
	close_dialog

	$INNER kill-window -t "$(agent_window "$a" | cut -d" " -f1)" ||
		fail "could not close the $a window"
	wait_for '[ -z "$(agent_window "$a")" ]' "the $a window did not close"

	# The closed conversation is still listed, and resumes in its agent
	# even when another agent is the default.
	agent claude
	rm -f "$HOME/$a-args"
	keys m
	wait_for 'screen | grep -q "$prompt"' "the closed $a conversation is not listed"
	keys j j Enter
	wait_for '[ -f "$HOME/$a-args" ]' "picking the $a conversation did not start $a"
	grep -q -- "$option $a-sid-1" "$HOME/$a-args" ||
		fail "$a did not resume its conversation: $(cat "$HOME/$a-args")"
	wait_for '[ "$(agent_window "$a" | cut -d" " -f2)" = "$a-sid-1" ]' \
	    "the resumed $a window does not hold its conversation"
	keys C-]
	keys m
	wait_for 'screen | grep -q "$prompt"' "the resumed $a conversation is not listed"
	[ "$(screen | grep -c "$prompt")" -eq 1 ] ||
		fail "the resumed $a conversation is listed twice"
	close_dialog
	$INNER kill-window -t "$(agent_window "$a" | cut -d" " -f1)" ||
		fail "could not close the resumed $a window"
	wait_for '[ -z "$(agent_window "$a")" ]' "the resumed $a window did not close"
	# The next conversation is newer by its time, so it is listed first.
	sleep 1.1
}

check codex "resume" "Codex の依頼"
check pi "--session" "Pi の依頼"
# DSH keeps this conversation, so it resumes on DSH even when /kernel or the
# profile picked another backend for dsh-tui.
mkdir -p "$HOME/.dsh/sessions/--proj--/dsh-tui-sid-1"
check dsh-tui "--resume" "dsh の依頼"
python3 - "$HOME/dsh-tui-args" <<'EOF' ||
import sys
a = open(sys.argv[1]).read().split()
assert a[a.index("--backend") + 1] == "dsh", a
patches = [open(a[i + 1]).read() for i, x in enumerate(a) if x == "--patch"]
assert any('backend: "dsh"' in p for p in patches), patches
EOF
	fail "a DSH conversation did not resume on DSH: $(cat "$HOME/dsh-tui-args")"

# A Codex run inside Claude Code's window is not the card's conversation: the
# window keeps its own, and nothing is kept for the card.
agent claude
rm -f "$HOME/claude-args" "$HOME/claude-prompted"
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the dialog for claude"
keys Enter
wait_for '[ -f "$HOME/claude-args" ]' "新しい会話を始める did not start claude"
before=$(agent_window claude | cut -d" " -f2)
keys -l "Codex inside Claude"
keys Enter
wait_for '[ -f "$HOME/claude-prompted" ]' "claude did not take the prompt"
sleep 0.5
[ "$(agent_window claude | cut -d" " -f2)" = "$before" ] ||
	fail "a Codex inside Claude Code replaced the window's conversation"
keys C-]
keys m
wait_for 'screen | grep -q "Pi の依頼"' "the dialog does not list the conversations"
screen | grep -q "Codex inside Claude" &&
	fail "a Codex inside Claude Code was kept as the card's conversation"
close_dialog

# dsh-tui can go back to a conversation it had in the same window: the
# window then holds that one again.
PANE=$($INNER new-window -d -P -F '#{pane_id}' -t proj "exec sleep 100") ||
	exit 1
printf '#!/bin/sh\nexec %s "$@"\n' "$INNER" >"$DIR/inner"
chmod +x "$DIR/inner"
AMUX_CARD_PROJECT=1 AMUX_CARD_KIND=todo AMUX_CARD_NUMBER=1 \
    AMUX_CARD_AGENT=dsh-tui AMUX_BIN=$DIR/inner AMUX_PANE=$PANE "$NODE" --input-type=module -e '
import { readFileSync } from "node:fs";
const plugin = readFileSync(process.argv[1], "utf8").match(/name: *"(.*)"/)[1];
const handlers = {};
(await import(plugin)).apply({ on: (name, f) => { handlers[name] = f; } });
const say = async (id, content = id) => {
	handlers["session/event"]({ id }, { type: "user/message",
	    data: { source: { kind: "user" }, content } });
	await new Promise((r) => setTimeout(r, 500));
};
await say("dsh-c", "");
await say("dsh-c", "dsh-c の次の依頼");
await say("dsh-a");
await say("dsh-b");
await say("dsh-a");
' "$(sed -n 's/.*--patch \([^ ]*\).*/\1/p' "$HOME/dsh-tui-args")" ||
	fail "the dsh-tui plugin failed"
[ "$($INNER display -p -t "$PANE" '#{@conversation}')" = dsh-a ] ||
	fail "going back to a dsh-tui conversation did not put it on the window: $($INNER display -p -t "$PANE" '#{@conversation}')"

# A first prompt with no text (an image, say) does not name the conversation,
# so the next prompt records it.
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the dialog"
screen | grep -q "dsh-c の次の依頼" ||
	fail "a dsh-tui conversation whose first prompt had no text was not kept"
close_dialog

exit 0
