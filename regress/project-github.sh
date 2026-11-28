#!/bin/sh

# A project registered with amux project add is handed to amux-github, and
# when its Claude Code replies (@ai_state becomes replied) amux asks
# amux-github to check that project at once. A fake amux-github records the
# requests.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -n "$TEST_AMUX_TODO" ]; then
	PATH=$(dirname "$TEST_AMUX_TODO"):$PATH
else
	for b in release debug; do
		d=$(readlink -f ../todo-server/target/$b)
		[ -x "$d/amux-todo" ] && PATH=$d:$PATH && break
	done
fi
export PATH
command -v amux-todo >/dev/null || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/myproj"
AMUX="$TEST_TMUX -Lprojgh -f/dev/null"
FAKE_PID=

fail()
{
	echo "$*" >&2
	echo "--- requests ---" >&2
	cat "$DIR/requests" >&2
	exit 1
}

cleanup()
{
	$AMUX kill-server 2>/dev/null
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

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
path, log = sys.argv[1:3]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        with open(log, "ab") as l:
            l.write(line)
        if b'"subscribe"' not in line:
            f.write(b'{"ok":true}\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/requests" &
FAKE_PID=$!
wait_for '[ -S "$AMUX_GITHUB_SOCKET" ]' "the fake amux-github did not start"

$AMUX new-session -d -s main "exec sleep 100" || exit 1
$AMUX project add "$HOME/myproj" || fail "project add failed"
wait_for '$AMUX has-session -t myproj 2>/dev/null' "no myproj session"
ID=$($AMUX show -v -t myproj @project_id)

wait_for 'grep "\"set_projects\"" "$DIR/requests" | tail -1 |
	grep -q "\"id\":\"$ID\",\"dir\":\"$(cd "$HOME/myproj" && pwd -P)\""' \
	"the new project was not handed to amux-github"

$AMUX set -w -t myproj @ai_state replied || exit 1
wait_for 'grep "\"sync\"" "$DIR/requests" | grep -q "\"project\":\"$ID\""' \
	"a reply did not ask amux-github to check the project"

exit 0
