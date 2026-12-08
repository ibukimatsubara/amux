#!/bin/sh

# An agent opened from a card is told, in its system prompt, which Issue, PR or
# TODO the conversation is for: Claude Code and Pi with --append-system-prompt,
# Codex with -c developer_instructions=..., dsh-tui with DSH_TUI_PERSONA and
# with a system prompt section of its own (AMUX_CARD_CONTEXT), because the
# agent preset replaces the persona. An Issue or PR also tells it to read the
# body and comments with gh first.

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
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lcontext-inner -f/dev/null"
OUTER="$TEST_TMUX -Lcontext-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# Stand-ins for the agents: each records its arguments, DSH_TUI_PERSONA and
# AMUX_CARD_CONTEXT.
for a in claude codex pi dsh-tui; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
if [ "$a" = pi ] && [ "\$1" = --list-models ]; then
    exit 0
fi
python3 -c '
import json, os, sys
json.dump({"args": sys.argv[1:],
    "persona": os.environ.get("DSH_TUI_PERSONA"),
    "card_context": os.environ.get("AMUX_CARD_CONTEXT")},
    open(sys.argv[0] if False else "$HOME/$a.json", "w"), ensure_ascii=False)
' "\$@"
stty -echo
exec cat >/dev/null
EOF
	chmod +x "$DIR/bin/$a"
done

# Stand-in for agy: like agy, it runs the SessionStart hooks of
# ~/.gemini/config/hooks.json and keeps the system messages they inject.
cat >"$DIR/bin/agy" <<EOF
#!/bin/sh
if [ "\$1" = models ]; then
    exit 0
fi
python3 -c '
import json, subprocess
hooks = json.load(open("$HOME/.gemini/config/hooks.json"))
told = []
for spec in hooks.values():
    for h in spec.get("SessionStart", []):
        out = subprocess.run(["sh", "-c", h["command"]], capture_output=True,
            input=b"{\\"hookEventName\\":\\"SessionStart\\"}").stdout
        for step in json.loads(out).get("injectSteps", []):
            told.append(step["systemMessage"]["systemMessage"])
json.dump({"args": [], "persona": "\\n".join(told)},
    open("$HOME/agy.json", "w"), ensure_ascii=False)
'
stty -echo
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/agy"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- windows ---" >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{pane_dead} #{pane_current_command} #{pane_start_command}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
	[ -n "$FAKE_PID" ] && kill "$FAKE_PID" 2>/dev/null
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

# What the right side shows: the active pane of the project session.
right()
{
	$INNER capture-pane -p -t proj
}

current()
{
	$INNER display -p -t proj "$1"
}

windows()
{
	$INNER list-windows -t proj -F x | wc -l
}

# The card the window on the right belongs to, as "kind id".
shown()
{
	current '#{@card_kind} #{@card_id}'
}

typed()
{
	pid=$(current '#{pane_pid}')
	grep -q "$1" "$HOME/in-$pid" 2>/dev/null
}

cards()
{
	printf '{"event":"cards","project":"1","repo":"o/r","banner":null,"cards":[%s]}\n' \
	    "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

issue()
{
	printf '{"number":%s,"kind":"issue","title":"%s","column":"implementation","issues":[],"pending":null,"failed":null}' \
	    "$1" "$2"
}

pr()
{
	printf '{"number":%s,"kind":"pr","title":"%s","column":"%s","issues":[%s],"pending":null,"failed":null}' \
	    "$1" "$2" "$3" "$4"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path, event = sys.argv[1:3]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        if b'"subscribe"' in line:
            threading.Thread(target=push, args=(f,), daemon=True).start()
        else:
            f.write(b'{"ok":true}\n')
def push(f):
    last = None
    while True:
        try:
            st = os.stat(event).st_mtime_ns
            if st != last:
                last = st
                f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
        except OSError:
            return
        time.sleep(0.05)
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF


# The text an agent got in its system prompt.
told()
{
	python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
args = d["args"]
if sys.argv[2] == "persona":
    print(d["persona"] or "")
elif sys.argv[2] == "card_context":
    print(d["card_context"] or "")
elif sys.argv[2] == "codex":
    print("\n".join(a.split("=", 1)[1] for a in args
        if a.startswith("developer_instructions=")))
else:
    print(args[args.index("--append-system-prompt") + 1]
        if "--append-system-prompt" in args else "")
' "$HOME/$1.json" "$2" 2>/dev/null
}

# Wait until $1 has been started and told everything in $3 (lines of text).
check()
{
	name=$1
	format=$2
	wait_for 'got=$(told "$name" "$format") && [ -n "$got" ]' "$name did not report its arguments"
	printf '%s\n' "$3" | while IFS= read -r want; do
		printf '%s\n' "$got" | grep -qF -- "$want" || {
			echo "$name was not told: $want" >&2
			echo "--- got ---" >&2
			printf '%s\n' "$got" >&2
			exit 1
		}
	done || fail "$name is not told the card"
}

agent()
{
	printf '{"language": "ja", "agent": "%s"}\n' "$1" >"$HOME/.config/amux/settings.json"
	$INNER reload-settings || fail "reload-settings failed"
}

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
cards "$(issue 53 "the dialog"),$(issue 54 "the cli"),$(issue 55 "the bug"),$(issue 56 "the agy"),$(issue 52 "the antigravity"),$(pr 11 "fix it" review "")"
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"
$TEST_AMUX_TODO add 1 "my todo" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 160 -y 30 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "the dialog"' "the Issue cards are not shown"
wait_for 'screen | grep -q "my todo"' "the TODO is not shown"

ISSUE_TAIL="プロジェクトのフォルダ: ~/proj
worktreeを切って実装を行う"

# The line telling the agent to read the body and comments with gh first.
read_first()
{
	printf 'はじめに `gh %s view %s -R o/r --comments` で本文とコメントを読む' "$1" "$2"
}

# Claude Code on Issue #53, at the bottom: the larger number is on top.
agent claude
keys l j j j Enter
check claude claude "対象: o/r の Issue #53
タイトル: the dialog
URL: https://github.com/o/r/issues/53
$(read_first issue 53)
$ISSUE_TAIL"

# Codex on Issue #54, after the developer_instructions already in the user's
# Codex config, which -c would otherwise replace.
mkdir -p "$HOME/.codex"
printf 'model = "x"\ndeveloper_instructions = "keep the user rule"\n\n[tui]\nfoo = 1\n' \
    >"$HOME/.codex/config.toml"
keys C-]
agent codex
keys k Enter
check codex codex "対象: o/r の Issue #54
タイトル: the cli
URL: https://github.com/o/r/issues/54
$(read_first issue 54)
$ISSUE_TAIL"
told codex codex | grep -qF '"keep the user rule\n\n対象: o/r の Issue #54' ||
	fail "codex lost the developer_instructions of its config"

# Pi on Issue #55.
keys C-]
agent pi
keys k Enter
check pi pi "対象: o/r の Issue #55
タイトル: the bug
URL: https://github.com/o/r/issues/55
$(read_first issue 55)
$ISSUE_TAIL"

# dsh-tui on Issue #56, after its default first sentence.
keys C-]
agent dsh-tui
keys k Enter
check dsh-tui persona "You are a coding agent.
対象: o/r の Issue #56
URL: https://github.com/o/r/issues/56
$(read_first issue 56)
$ISSUE_TAIL"
told dsh-tui persona | head -1 | grep -qx "You are a coding agent." ||
	fail "dsh-tui's persona does not start with its default sentence"

# dsh-tui also gets the card text on its own, for a system prompt section: the
# agent preset replaces the persona slot the text above goes to. Run the plugin
# the way dsh-tui loads it, so a plugin that registers nothing fails here.
[ -n "$NODE" ] || fail "no node: the dsh-tui plugin runs on node"
"$NODE" --input-type=module -e '
const fs = await import("node:fs");
const plugin = await import("file://" + process.argv[1]);
const card = JSON.parse(fs.readFileSync(process.argv[2], "utf8")).card_context;
if (!card) { console.error("no AMUX_CARD_CONTEXT"); process.exit(1); }
process.env.AMUX_CARD_CONTEXT = card;
let got = null;
plugin.apply({
	on: () => {},
	inject: (deps, cb) => cb({ systemPrompt: { section: (s) => { got = s; } } }),
});
if (!got || got.name !== "amux:card" || got.order !== 60 ||
    got.interpolate !== false || got.text !== card) {
	console.error("section", got, "card", card);
	process.exit(1);
}
' "$HOME/.local/state/amux/dsh-plugin.mjs" "$HOME/dsh-tui.json" ||
	fail "the dsh-tui plugin does not put the card text in a prompt section"

# agy on Issue #52, through a SessionStart hook added next to the user's own,
# which may use an empty matcher for every tool.
mkdir -p "$HOME/.gemini/config"
printf '{"mine":{"SessionStart":[{"command":"cat >/dev/null; echo {}"}],"PreToolUse":[{"matcher":"","hooks":[]}]}}\n' \
    >"$HOME/.gemini/config/hooks.json"
keys C-]
agent agy
keys j j j j Enter
check agy persona "対象: o/r の Issue #52
タイトル: the antigravity
URL: https://github.com/o/r/issues/52
$(read_first issue 52)
$ISSUE_TAIL"
grep -q '"mine"' "$HOME/.gemini/config/hooks.json" ||
	fail "the user's own agy hook was removed"

# Claude Code on PR #11 works on the PR's branch.
keys C-]
rm "$HOME/claude.json"
agent claude
keys l Enter
check claude claude "対象: o/r の PR #11
タイトル: fix it
URL: https://github.com/o/r/pull/11
プロジェクトのフォルダ: ~/proj
$(read_first pr 11)
PRのブランチで作業を行う"
told claude claude | grep -q worktree && fail "the PR card is told to make a worktree"

# A TODO gives its title and the folder only.
keys C-]
rm "$HOME/claude.json"
keys h h Enter
check claude claude "対象: TODO「my todo」
プロジェクトのフォルダ: ~/proj"
told claude claude | grep -q -e worktree -e ブランチ -e 'gh ' &&
	fail "the TODO card is told more than its title and folder"

exit 0
