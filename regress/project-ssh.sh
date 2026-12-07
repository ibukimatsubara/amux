#!/bin/sh

# A project set to run on another machine (#45) starts its card's agents there
# with ssh -t, in the folder given, under that machine's login shell; the
# first message and the card's environment arrive unchanged, Claude Code's
# state and the conversation it switches to reach the card through the
# terminal, and --clear brings the next conversation back to this machine.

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
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
XDG_CONFIG_HOME=$HOME/.config
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET XDG_CONFIG_HOME
unset ZDOTDIR
REMOTE=$DIR/remote
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin" "$REMOTE/my work"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lproject-ssh -f/dev/null"
TODO_PID=

# A stand-in for ssh: it records its arguments and the -o options it reads
# with getopts, as ssh does, and runs the command as sshd would, with the
# login shell named in remote-shell and $DIR/remote as HOME. This machine's
# XDG_CONFIG_HOME does not cross, so fish reads its config.fish there.
cat >"$DIR/bin/ssh" <<'EOF'
#!/bin/sh
dir=$(cd "$(dirname "$0")/.." && pwd -P)
for a; do printf '%s\0' "$a"; done >"$dir/ssh-args"
while getopts to: opt; do
	[ "$opt" = o ] && printf '%s\n' "$OPTARG" >>"$dir/ssh-options"
done
eval "command=\${$#}"
SHELL=$(cat "$dir/remote-shell")
HOME=$dir/remote
export SHELL HOME
unset XDG_CONFIG_HOME
if [ -f "$dir/remote-cdpath" ]; then
	CDPATH=$(cat "$dir/remote-cdpath")
	export CDPATH
fi
cd "$HOME" || exit 1
exec "$SHELL" -c "$command"
EOF
# A stand-in for Claude Code: it records where and how it started, and runs
# the hooks of each event typed into it from its --settings. As in Claude
# Code, a hook has no controlling terminal and reads the event as JSON: the
# JSON typed after the event's name, or one without background tasks.
cat >"$DIR/bin/claude" <<'EOF'
#!/bin/sh
dir=$(cd "$(dirname "$0")/.." && pwd -P)
pwd -P >"$dir/claude-cwd"
printf '%s\n' "${FROM_RC-unset}" >"$dir/claude-rc"
printf '%s\n' "${AMUX_TODO_ID-unset}" >"$dir/claude-todo"
for a; do printf '%s\0' "$a"; done >"$dir/claude-args"
while IFS= read -r line; do
	python3 -c '
import json, subprocess, sys
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
settings = json.loads(args[args.index("--settings") + 1])
event, _, data = sys.argv[2].partition(" ")
for group in settings.get("hooks", {}).get(event, []):
    for hook in group["hooks"]:
        subprocess.run(hook["command"], shell=True, start_new_session=True,
            input=(data or "{\"background_tasks\":[]}").encode())
' "$dir/claude-args" "$line"
done
EOF
chmod +x "$DIR/bin/ssh" "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	$AMUX list-windows -a -F '#{window_id} #{@card_agent} #{@ai_state} #{pane_start_command}' >&2
	exit 1
}

cleanup()
{
	$AMUX kill-server 2>/dev/null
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

# The project's machine as "host dir", or "none".
project_ssh()
{
	$AMUX project list --json | python3 -c '
import json, sys
p = [p for p in json.load(sys.stdin)["items"] if p["name"] == "proj"][0]
print("none" if p.get("ssh") is None else p["ssh"]["host"] + " " + p["ssh"]["dir"])'
}

# The newest Claude Code window.
newest()
{
	$AMUX list-windows -t proj -F '#{window_id} #{@card_agent}' |
	    awk '$2 == "claude" { w = $1 } END { print w }'
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"

$AMUX new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
$TEST_AMUX_TODO add 1 "Write the docs" >/dev/null || fail "todo add failed"
wait_for '$AMUX todo list --json 2>/dev/null | grep -q "Write the docs"' \
    "todo list does not return the TODO"
TODO_ID=$($AMUX todo list --json | python3 -c '
import json, sys
print(json.load(sys.stdin)["items"][0]["id"])')

[ "$(project_ssh)" = none ] || fail "a new project does not run here"
$AMUX project ssh proj nohost >/dev/null 2>&1 &&
	fail "project ssh took a machine without a folder"
$AMUX project ssh proj "fakehost:~/my work" || fail "project ssh failed"
[ "$(project_ssh)" = "fakehost ~/my work" ] ||
	fail "project list shows $(project_ssh), not the machine just set"

MESSAGE="- a  b
it's \"q\" \$HOME \\ end"

printf 'export PATH=%s/bin:$PATH FROM_RC=zsh\n' "$DIR" >"$REMOTE/.zshrc"
printf 'export PATH=%s/bin:$PATH FROM_RC=bash\n' "$DIR" >"$REMOTE/.bash_profile"
mkdir -p "$REMOTE/.config/fish"
printf 'set -gx PATH %s/bin $PATH\nset -gx FROM_RC fish\n' "$DIR" \
    >"$REMOTE/.config/fish/config.fish"

for sh in fish zsh bash; do
	path=$(command -v $sh) || continue
	printf '%s\n' "$path" >"$DIR/remote-shell"
	rm -f "$DIR"/ssh-args "$DIR"/claude-*
	printf '%s' "$MESSAGE" | $AMUX session start --project proj \
	    --about todo:$TODO_ID --message-stdin --json >/dev/null ||
		fail "session start failed with $sh"
	wait_for '[ -f "$DIR/claude-args" ]' "Claude Code did not start over ssh with $sh"
	python3 - "$DIR/ssh-args" <<'EOF' || fail "$sh: ssh got $(tr '\0' ' ' <"$DIR/ssh-args")"
import sys
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
if "-t" not in args[:-2] or args[-2] != "fakehost":
    sys.exit(1)
EOF
	[ "$(cat "$DIR/claude-cwd")" = "$REMOTE/my work" ] ||
		fail "$sh: Claude Code ran in $(cat "$DIR/claude-cwd"), not the project's folder there"
	[ "$(cat "$DIR/claude-rc")" = $sh ] ||
		fail "$sh: Claude Code got FROM_RC=$(cat "$DIR/claude-rc"), not from the login shell there"
	[ "$(cat "$DIR/claude-todo")" = "$TODO_ID" ] ||
		fail "$sh: AMUX_TODO_ID did not cross ssh"
	python3 - "$MESSAGE" "$DIR/claude-args" <<'EOF' ||
import sys
args = open(sys.argv[2], "rb").read().decode().split("\0")[:-1]
if args[-1] != sys.argv[1]:
    sys.exit("the message is %r, not %r" % (args[-1], sys.argv[1]))
context = args[args.index("--append-system-prompt") + 1]
if "~/my work" not in context:
    sys.exit("the context names %r, not the folder there" % context)
EOF
		fail "$sh: the message or the folder did not reach Claude Code as they were"
done

# The hooks report the state through the terminal, so the card follows it.
w=$(newest)
for step in "Stop replied" "UserPromptSubmit working" \
    "Notification waiting" "Stop replied"; do
	event=${step% *}
	state=${step#* }
	$AMUX send-keys -t "$w" "$event" Enter || fail "send-keys failed"
	wait_for '[ "$($AMUX show -wv -t "$w" @ai_state 2>/dev/null)" = $state ]' \
	    "$event did not make the card $state"
done

# /clear and /resume start another conversation in the same window, so a
# restart of amux resumes that one, not the one the window started with.
before=$($AMUX show -wv -t "$w" @conversation)
for step in "clear 4a2f0c1e-6b7d-4e8a-9c3b-1d2e3f405162" \
    "resume 5b3a1d2f-7c8e-4f9b-8d4c-2e3f40516273"; do
	src=${step% *}
	id=${step#* }
	$AMUX send-keys -t "$w" -l \
	    "SessionStart {\"source\":\"$src\",\"session_id\":\"$id\"}" ||
		fail "send-keys failed"
	$AMUX send-keys -t "$w" Enter || fail "send-keys failed"
	wait_for '[ "$($AMUX show -wv -t "$w" @conversation 2>/dev/null)" = $id ]' \
	    "after $src the window still resumes $($AMUX show -wv -t "$w" @conversation), not $id"
done
[ "$before" != "$id" ] || fail "the window started with the resumed id"

# Only the agent's own pane speaks for the conversation: what another pane in
# the window prints, even the one selected, does not change the one a restart
# resumes.
other=$($AMUX split-window -P -F '#{pane_id}' -t "$w" \
    "printf '\\033]7501;conversation=not-this-one\\033\\\\'; exec cat") ||
	fail "split-window failed"
sleep 0.5
[ "$($AMUX show -wv -t "$w" @conversation)" = "$id" ] ||
	fail "another pane made the window resume $($AMUX show -wv -t "$w" @conversation)"
$AMUX kill-pane -t "$other"

# A relative folder starting with - is a folder there, not an option of cd.
mkdir -p "$REMOTE/-dash"
$AMUX project ssh proj "fakehost:-dash" || fail "project ssh failed"
rm -f "$DIR"/claude-*
printf 'x' | $AMUX session start --project proj --about todo:$TODO_ID \
    --message-stdin --json >/dev/null || fail "session start failed"
wait_for '[ -f "$DIR/claude-cwd" ]' "Claude Code did not start in -dash there"
[ "$(cat "$DIR/claude-cwd")" = "$REMOTE/-dash" ] ||
	fail "Claude Code ran in $(cat "$DIR/claude-cwd"), not -dash there"

# A relative folder is the one under the home there, even with CDPATH set.
mkdir -p "$REMOTE/elsewhere/my work"
printf '%s\n' "$REMOTE/elsewhere" >"$DIR/remote-cdpath"
$AMUX project ssh proj "fakehost:~/my work" || fail "project ssh failed"
rm -f "$DIR"/claude-*
printf 'x' | $AMUX session start --project proj --about todo:$TODO_ID \
    --message-stdin --json >/dev/null || fail "session start failed"
wait_for '[ -f "$DIR/claude-cwd" ]' "Claude Code did not start with CDPATH there"
[ "$(cat "$DIR/claude-cwd")" = "$REMOTE/my work" ] ||
	fail "with CDPATH there, Claude Code ran in $(cat "$DIR/claude-cwd")"
rm -f "$DIR/remote-cdpath"

# A machine that looks like an ssh option is still only a machine name, as an
# agent may set it through MCP.
$AMUX project ssh proj "-oProxyCommand=touch $DIR/pwned:~/my work" ||
	fail "project ssh failed"
rm -f "$DIR"/ssh-options "$DIR"/claude-*
printf 'x' | $AMUX session start --project proj --about todo:$TODO_ID \
    --message-stdin --json >/dev/null || fail "session start failed"
wait_for '[ -f "$DIR/claude-args" ]' "Claude Code did not start"
[ -f "$DIR/ssh-options" ] &&
	fail "ssh read the machine as the option $(cat "$DIR/ssh-options")"

# Cleared, the next conversation starts here again.
$AMUX project ssh proj --clear || fail "project ssh --clear failed"
[ "$(project_ssh)" = none ] || fail "--clear left $(project_ssh)"
printf 'export PATH=%s/bin:$PATH\n' "$DIR" >"$HOME/.bash_profile"
$AMUX set -g default-shell "$(command -v bash)" || fail "set default-shell failed"
rm -f "$DIR"/ssh-args "$DIR"/claude-*
printf 'here' | $AMUX session start --project proj --about todo:$TODO_ID \
    --message-stdin --json >/dev/null || fail "session start failed here"
wait_for '[ -f "$DIR/claude-args" ]' "Claude Code did not start here"
[ -f "$DIR/ssh-args" ] && fail "a cleared project still went through ssh"
[ "$(cat "$DIR/claude-cwd")" = "$(cd "$HOME/proj" && pwd -P)" ] ||
	fail "Claude Code ran in $(cat "$DIR/claude-cwd"), not the project here"

exit 0
