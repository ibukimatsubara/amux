#!/bin/sh

# The machine a project runs on (#45) is set on the settings screen: s on
# a project row asks for host:folder, shown on the row, and an empty answer
# runs it here again. Set, a card's Pi conversation and shell open there with
# ssh -t, in that folder, and Pi gets amux's extension written on that machine:
# one that only reports the state, beside the one an amux there writes. While
# amux-todo is away, a card still opens on the machine set.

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
printf '{"language":"ja","agent":"pi"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lssh-board-inner -f/dev/null"
OUTER="$TEST_TMUX -Lssh-board-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for ssh: it records its arguments and runs the command as sshd
# would, with bash as the login shell and $DIR/remote as HOME.
cat >"$DIR/bin/ssh" <<'EOF'
#!/bin/sh
dir=$(cd "$(dirname "$0")/.." && pwd -P)
for a; do printf '%s\0' "$a"; done >"$dir/ssh-args"
eval "command=\${$#}"
SHELL=$(command -v bash)
HOME=$dir/remote
export SHELL HOME
cd "$HOME" || exit 1
exec "$SHELL" -c "$command"
EOF
# A stand-in for Pi: it records where it ran and its arguments. amux also
# runs it with --list-models when it starts, which is not a conversation.
cat >"$DIR/bin/pi" <<'EOF'
#!/bin/sh
[ "$1" = --list-models ] && exit 0
dir=$(cd "$(dirname "$0")/.." && pwd -P)
pwd -P >"$dir/pi-cwd"
for a; do printf '%s\0' "$a"; done >"$dir/pi-args"
stty -echo
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/ssh" "$DIR/bin/pi"
printf 'export PATH=%s/bin:$PATH\n' "$DIR" >"$REMOTE/.bash_profile"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_id} #{@card_agent} #{pane_start_command}' >&2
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

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
}

# The project's machine as "host dir", or "none".
project_ssh()
{
	$INNER project list --json | python3 -c '
import json, sys
p = [p for p in json.load(sys.stdin)["items"] if p["name"] == "proj"][0]
print("none" if p.get("ssh") is None else p["ssh"]["host"] + " " + p["ssh"]["dir"])'
}

# ssh was given -t and fakehost.
ssh_to_fakehost()
{
	python3 - "$DIR/ssh-args" <<'EOF'
import sys
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
sys.exit(0 if "-t" in args[:-2] and args[-2] == "fakehost" else 1)
EOF
}

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
cards = ('{"event":"cards","project":"1","banner":null,"cards":['
    '{"number":7,"kind":"issue","title":"the remote bug","column":"implementation","issues":[],"pending":null,"failed":null}'
    ']}\n').encode()
srv = socket.socket(socket.AF_UNIX)
srv.bind(sys.argv[1])
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                f.write(cards)
            else:
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"
wait_for 'screen | grep -q "the remote bug"' "the Issue is not shown"

# s on the project row asks for the machine and shows it on the row.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' "the settings screen did not open"
keys j l s
wait_for 'screen | grep -q "ホスト:フォルダ"' "s on a project does not ask for its machine"
keys -l "fakehost:~/my work"
keys Enter
wait_for '[ "$(project_ssh)" = "fakehost ~/my work" ]' \
    "the machine typed was not saved: $(project_ssh)"
wait_for 'screen | grep " proj " | grep -q "fakehost:~/my work"' \
    "the project row does not show its machine"
keys Escape
wait_for 'board' "Escape does not go back to the board"

# Pi starts there, with the extension written on that machine, not over the
# one an amux running there uses.
mkdir -p "$REMOTE/.local/state/amux"
printf '// the amux there\n' >"$REMOTE/.local/state/amux/pi-extension.ts"
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog"
keys Enter
wait_for '[ -f "$DIR/pi-args" ]' "新しい会話を始める did not start pi"
ssh_to_fakehost || fail "pi did not start over ssh -t fakehost"
[ "$(cat "$DIR/pi-cwd")" = "$REMOTE/my work" ] ||
	fail "pi ran in $(cat "$DIR/pi-cwd"), not the project's folder there"
ext=$(python3 -c '
import sys
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
print(args[args.index("-e") + 1] if "-e" in args else "")' "$DIR/pi-args")
case $ext in
"$REMOTE"/*) ;;
*) fail "pi's extension is $ext, not on the machine it runs on" ;;
esac
grep -q 7501 "$ext" || fail "pi's extension there does not report its state"
[ "$(cat "$REMOTE/.local/state/amux/pi-extension.ts")" = "// the amux there" ] ||
	fail "pi's extension took the place of the one the amux there uses"
grep -q 'spawn(' "$ext" &&
	fail "pi's extension there runs programs, which reach the amux-todo there"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# A shell opens there too, in the folder.
rm -f "$DIR/ssh-args"
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not show the dialog"
keys Down Enter
wait_for '[ -f "$DIR/ssh-args" ]' "シェルを開く did not go through ssh"
ssh_to_fakehost || fail "the shell did not open over ssh -t fakehost"
keys -l "pwd -P >\"$DIR/shell-cwd\""
keys Enter
wait_for '[ -s "$DIR/shell-cwd" ]' "the shell does not run commands"
[ "$(cat "$DIR/shell-cwd")" = "$REMOTE/my work" ] ||
	fail "the shell opened in $(cat "$DIR/shell-cwd"), not the project's folder there"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# A TODO from A whose conversation ran there stays when it closes: amux
# cannot see there whether a message was sent.
keys A
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_agent}" | grep -c pi)" = 2 ]' \
    "A did not start a conversation"
keys C-d
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_agent}" | grep -c pi)" = 1 ]' \
    "the conversation from A did not close"
sleep 0.5
$INNER todo list --json | grep -q "指示待ち" ||
	fail "the TODO from A was removed when its conversation there closed"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# The prompt shows the saved machine as it is, not as a format.
$INNER project ssh proj "fakehost:/srv/%Y-#{session_name}" ||
	fail "project ssh failed"
keys ,
wait_for 'screen | grep -q "既定のエージェント"' "the settings screen did not open"
keys j l s
wait_for 'screen | grep -q "ホスト:フォルダ"' "s on a project does not ask again"
keys Enter
sleep 0.5
[ "$(project_ssh)" = "fakehost /srv/%Y-#{session_name}" ] ||
	fail "opening and keeping the machine saved $(project_ssh)"
keys Escape
wait_for 'board' "Escape does not go back to the board"

# An empty answer runs the project here again.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' "the settings screen did not open"
keys j l s
wait_for 'screen | grep -q "ホスト:フォルダ"' "s on a project does not ask again"
keys C-u Enter
wait_for '[ "$(project_ssh)" = none ]' "an empty answer left $(project_ssh)"
wait_for '! screen | grep " proj " | grep -q fakehost' \
    "the project row still shows the machine"
keys Escape
wait_for 'board' "Escape does not go back to the board"

# While amux-todo is away, the project still runs there: the Issue's
# conversation does not start on this machine instead.
$INNER project ssh proj "fakehost:~/my work" || fail "project ssh failed"
wait_for '[ "$(project_ssh)" = "fakehost ~/my work" ]' "the machine was not set again"
kill "$TODO_PID"
TODO_PID=
wait_for '! $INNER todo list --json 2>/dev/null | grep -q "fix the bug"' \
    "amux still has the TODOs after amux-todo stopped"
rm -f "$DIR"/ssh-args "$DIR"/pi-cwd "$DIR"/pi-args
keys l m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog on the Issue"
keys Enter
wait_for '[ -f "$DIR/pi-cwd" ]' "the Issue's conversation did not start"
[ -f "$DIR/ssh-args" ] ||
	fail "with amux-todo away, the Issue's conversation ran in $(cat "$DIR/pi-cwd"), not over ssh"
[ "$(cat "$DIR/pi-cwd")" = "$REMOTE/my work" ] ||
	fail "with amux-todo away, pi ran in $(cat "$DIR/pi-cwd"), not the project's folder there"

exit 0
