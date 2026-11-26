#!/bin/sh

# A card's agent starts through the login shell (default-shell), so changes to
# its startup files reach the next conversation without restarting amux, and a
# message with spaces, quotes and newlines reaches the agent as one argument.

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
XDG_CONFIG_HOME=$HOME/.config
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET XDG_CONFIG_HOME
unset ZDOTDIR
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Llogin-shell -f/dev/null"
TODO_PID=

# A stand-in for Claude Code: it records its arguments and $FROM_RC.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\${FROM_RC-unset}" >"$HOME/rc-\$\$"
for a; do printf '%s\0' "\$a"; done >"$HOME/args-\$\$"
exec sleep 100
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{pane_start_command}' >&2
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

MESSAGE="- a  b
it's \"q\" \$HOME"

# The startup files are written after the server started, as if edited later.
printf 'export FROM_RC=zsh\n' >"$HOME/.zshrc"
printf 'export FROM_RC=bash\n' >"$HOME/.bash_profile"
mkdir -p "$HOME/.config/fish"
printf 'set -gx FROM_RC fish\n' >"$HOME/.config/fish/config.fish"

for sh in zsh bash fish; do
	path=$(command -v $sh) || continue
	rm -f "$HOME"/rc-* "$HOME"/args-*
	$AMUX set -g default-shell "$path" || fail "set default-shell $sh failed"
	printf '%s' "$MESSAGE" | $AMUX session start --project proj \
	    --about todo:$TODO_ID --message-stdin --json >/dev/null ||
		fail "session start failed with $sh"
	wait_for 'cat "$HOME"/args-* >/dev/null 2>&1' "Claude Code did not start with $sh"
	[ "$(cat "$HOME"/rc-*)" = $sh ] ||
		fail "$sh: Claude Code got FROM_RC=$(cat "$HOME"/rc-*), not from the startup file"
	python3 - "$MESSAGE" "$HOME"/args-* <<'EOF' ||
import sys
args = open(sys.argv[2], "rb").read().decode().split("\0")[:-1]
if args[-1] != sys.argv[1]:
    sys.exit("the message is %r, not %r" % (args[-1], sys.argv[1]))
EOF
		fail "$sh: the message did not reach Claude Code as it was"
done

exit 0
