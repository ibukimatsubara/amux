#!/bin/sh

# A schedule on a quick TODO that still has its placeholder title names the
# card in its prompt by the title the screen shows, so English shows English.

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
printf '{"language":"en"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lschedwt-inner -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code that records its arguments.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

prompts()
{
	cat "$HOME"/args-* 2>/dev/null
}

fail()
{
	echo "$*" >&2
	echo "--- prompts ---" >&2
	prompts >&2
	exit 1
}

cleanup()
{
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

cat >"$HOME/.config/amux/schedules.json" <<'EOF'
{"schedules": [
 {"name": "after", "projects": ["proj"],
  "trigger": {"hook": "replied"}, "prompt": "after reply"}
]}
EOF

$INNER new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"

# The quick TODO's placeholder title is stored in Japanese whatever the language.
ID=$($TEST_AMUX_TODO add 1 "指示待ち" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
[ -n "$ID" ] || fail "add failed"
$INNER new-window -d -t proj "exec sleep 100" || exit 1
W=$($INNER list-windows -t proj -F '#{window_id}' | tail -1)
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$ID" || exit 1
$INNER set -w -t "$W" @ai_state replied || exit 1
wait_for 'prompts | grep -q "^after reply$"' "the hook schedule did not start"
prompts | grep -q 'About TODO "Waiting for instructions"' ||
	fail "the prompt does not name the TODO by its English title"
exit 0
