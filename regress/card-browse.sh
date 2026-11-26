#!/bin/sh

# o on an Issue or PR card opens its GitHub page in the browser; o on a TODO
# card opens nothing. A fake xdg-open (open on macOS) writes down the URL it is
# given, and a fake amux-github stands in for the real one.

TERM=screen
LC_ALL=C.UTF-8
export TERM LC_ALL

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
PATH=$DIR/bin:/bin:/usr/bin
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET PATH
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
for b in xdg-open open; do
	printf '#!/bin/sh\necho "$1" >>"%s/opened"\n' "$DIR" >"$DIR/bin/$b"
	chmod +x "$DIR/bin/$b"
done
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lbr-inner -f/dev/null"
OUTER="$TEST_TMUX -Lbr-outer -f/dev/null"
TODO_PID=
FAKE_PID=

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

screen()
{
	$OUTER capture-pane -pt outer
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

opened()
{
	cat "$DIR/opened" 2>/dev/null
}

# Issue 3 in the Issue column and PR 10 in the review column of acme/app.
cat >"$DIR/event.json" <<EOF
{"event":"cards","project":"1","repo":"acme/app","banner":null,"cards":[{"number":3,"kind":"issue","title":"Add login","column":"implementation","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo"},{"number":10,"kind":"pr","title":"Fix crash","column":"review","issues":[],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":[],"ci":null,"conflict":null,"state":"todo"}]}
EOF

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
            f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
        else:
            f.write(b'{"ok":true}\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"
$TEST_AMUX_TODO add 1 "local todo" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 200 -y 20 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 200 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

wait_for 'screen | grep -q "Fix crash"' "GitHub cards are not shown"
wait_for 'screen | grep -q "local todo"' "the TODO card is not shown"

# The cursor starts on the TODO card; o opens nothing there.
keys o
sleep 0.3
[ -z "$(opened)" ] || fail "o on a TODO card opened $(opened)"

# o on the Issue card opens the Issue's page.
keys l o
wait_for 'opened | grep -qx "https://github.com/acme/app/issues/3"' \
	"o on the Issue card does not open its page"

# o on the PR card opens the PR's page.
: >"$DIR/opened"
keys l o
wait_for 'opened | grep -qx "https://github.com/acme/app/pull/10"' \
	"o on the PR card does not open its page"
[ "$(opened | wc -l)" -eq 1 ] || fail "o opened more than one page"

exit 0
