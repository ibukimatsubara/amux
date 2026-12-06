#!/bin/sh

# A project can start its card conversations in another folder than the one
# it tracks (#56): Enter on a project in the settings screen's プロジェクト
# asks for the folder. A relative folder is taken from the project's, it shows
# on the row, amux-todo keeps it, and the next conversation starts there. An
# empty answer goes back to the project's own folder.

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
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/work/app" "$HOME/work/marketing" \
    "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lagentdir-inner -f/dev/null"
OUTER="$TEST_TMUX -Lagentdir-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code that writes down the folder it started in.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
pwd -P >>"$HOME/started-in"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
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

# The start folder amux-todo keeps for the project.
kept()
{
	python3 - "$SOCKET" <<'EOF'
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
f = s.makefile("rwb", buffering=0)
f.write(b'{"op":"list_projects"}\n')
print(json.loads(f.readline())["projects"][0]["agent_dir"])
EOF
}

started()
{
	[ "$(wc -l <"$HOME/started-in" 2>/dev/null)" -eq "$1" ]
}

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
srv = socket.socket(socket.AF_UNIX)
srv.bind(sys.argv[1])
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                f.write(b'{"event":"cards","project":"1","banner":null,"cards":[]}\n')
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
$TEST_AMUX_TODO add 1 "first todo" >/dev/null || fail "add failed"
$TEST_AMUX_TODO add 1 "second todo" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell /bin/sh || exit 1
$INNER project add "$HOME/work/marketing" || fail "project add failed"
wait_for '$INNER has-session -t marketing 2>/dev/null' "no marketing session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t marketing" ||
    exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "first todo"' "the TODOs are not shown"

# Settings, プロジェクト, the first project: Enter asks for the folder.
keys , j l Enter
wait_for 'screen | grep -q "会話を始めるフォルダ"' \
    "Enter on a project does not ask for the start folder"
keys -l ".."
keys Enter
wait_for '[ "$(kept)" = "$HOME/work" ]' "amux-todo does not keep ~/work"
wait_for 'screen | grep -q "marketing .*会話は ~/work で開始"' \
    "the project row does not show the start folder"

# A folder that does not exist is refused and the setting stays.
keys Enter C-u
keys -l "~/nowhere"
keys Enter
wait_for 'screen | grep -q "フォルダではありません: ~/nowhere"' \
    "a missing folder is not refused"
[ "$(kept)" = "$HOME/work" ] || fail "a refused folder changed the setting"

# The conversation of a TODO starts in ~/work.
keys Escape
wait_for 'screen | grep -q "first todo"' "Escape does not go back to the board"
keys Enter
wait_for 'started 1' "the conversation did not start"
[ "$(sed -n 1p "$HOME/started-in")" = "$HOME/work" ] ||
	fail "the conversation started in $(sed -n 1p "$HOME/started-in")"

# An empty answer goes back to the project's own folder.
keys C-]
keys , j l Enter C-u Enter
wait_for '[ -z "$(kept)" ]' "an empty answer does not clear the setting"
screen | grep -q "会話は" && fail "the row still shows a start folder"
keys Escape
wait_for 'screen | grep -q "first todo"' "Escape does not go back to the board"
keys j
keys Enter
wait_for 'started 2' "the second conversation did not start"
[ "$(sed -n 2p "$HOME/started-in")" = "$HOME/work/marketing" ] ||
	fail "the conversation started in $(sed -n 2p "$HOME/started-in")"

exit 0
