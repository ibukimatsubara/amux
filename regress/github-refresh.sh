#!/bin/sh

# r on the board asks amux-github to check the current project again, shows a
# spinner by the 実装 heading until amux-github says the check finished, and
# ignores further r for 10 seconds. The settings screen lists the key. A fake
# amux-github stands in for the real one.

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
mkdir -p "$HOME/.config/amux" "$HOME/proj"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lghr-inner -f/dev/null"
OUTER="$TEST_TMUX -Lghr-outer -f/dev/null"
TODO_PID=
FAKE_PID=

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- requests ---" >&2
	cat "$DIR/requests" >&2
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

# Every subscriber gets the lines in $DIR/event.json, again whenever the file
# changes. Requests are appended to $DIR/requests.
CARDS='{"event":"cards","project":"1","repo":"me/proj","cards":[{"number":3,"kind":"issue","title":"Add login","column":"implementation","issues":[],"pending":null,"failed":null,"state":"todo"}]}'
events()
{
	printf '%s\n' "$@" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path, event, log = sys.argv[1:4]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    for line in f:
        with open(log, "ab") as l:
            l.write(line)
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
                f.write(open(event, "rb").read())
        except OSError:
            return
        time.sleep(0.05)
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

events "$CARDS"
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" \
	"$DIR/requests" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 14 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 14 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

syncs()
{
	grep -c '"op":"sync","project":"1"' "$DIR/requests"
}
spinning()
{
	screen | grep "実装" | grep -q "[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]"
}

wait_for 'screen | grep -q "Add login"' "GitHub cards are not shown"
spinning && fail "the spinner is shown before r"
[ "$(syncs)" -eq 0 ] || fail "a sync was sent before r"

keys r
wait_for '[ "$(syncs)" -eq 1 ]' "r did not ask amux-github to check the project"
wait_for spinning "no spinner by 実装 while the check runs"
keys r
[ "$(syncs)" -eq 1 ] || fail "a second r during the check sent another sync"

events "$CARDS" '{"event":"checked","project":"2"}'
sleep 0.3
spinning || fail "a finished check of another project stopped the spinner"
events "$CARDS" '{"event":"checked","project":"1"}'
wait_for '! spinning' "the spinner does not go away when the check finishes"

keys r
[ "$(syncs)" -eq 1 ] || fail "r within 10 seconds sent another sync"
spinning && fail "r within 10 seconds showed the spinner"

sleep 10
keys r
wait_for '[ "$(syncs)" -eq 2 ]' "r after 10 seconds did not check again"
wait_for spinning "no spinner for the second check"

keys ,
wait_for 'screen | grep -q "ショートカットキー"' ", does not open the settings screen"
keys k
wait_for 'screen | grep "GitHub を読み込み直す" | grep -q "r"' \
	"the settings screen does not list r for reloading GitHub"

exit 0
