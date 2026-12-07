#!/bin/sh

# Space on the home changes a TODO of no project as on a project's board:
# 作業中 to 完了 leaves the cursor in place, on the card that comes up into it,
# and 未着手 to 作業中 keeps the cursor on its TODO where it moves to. Moving
# a TODO to あとで判断 also leaves the cursor in place. A gathered card that
# leaves the home when its conversation closes leaves the cursor on its card.

PATH=/bin:/usr/bin
SHELL=/bin/sh
TERM=screen
LC_ALL=C.UTF-8
export PATH SHELL TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -n "$TEST_AMUX_TODO" ]; then
	TODO_BIN=$(dirname "$TEST_AMUX_TODO")
else
	for b in release debug; do
		d=$(readlink -f ../todo-server/target/$b)
		[ -x "$d/amux-todo" ] && TODO_BIN=$d && break
	done
fi
[ -x "$TODO_BIN/amux-todo" ] || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

DIR=$(mktemp -d) || exit 1
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
PATH=$TODO_BIN:$PATH
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET PATH
mkdir -p "$HOME/.config/amux" "$HOME/proj"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
INNER="$TEST_TMUX -Lhome-cycle-inner -f/dev/null"
OUTER="$TEST_TMUX -Lhome-cycle-outer -f/dev/null"
FAKE_PID=

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- todos ---" >&2
	amux-todo list 0 >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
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

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

add()
{
	amux-todo add 0 "$1" | sed -n 's/.*"id":\([0-9]*\).*/\1/p'
}

status()
{
	amux-todo list 0 | python3 -c '
import json, sys
print([t["status"] for t in json.load(sys.stdin)["todos"]
       if t["title"] == sys.argv[1]][0])' "$1"
}

# The titles of no project on the home, from top to bottom, without the
# right side.
order()
{
	screen | sed 's/│[^│]*$//' | grep -oE 'alpha|beta|gamma|delta|epsilon|あとで判断' | paste -sd' ' -
}

# The right side: what is drawn right of the board.
right()
{
	screen | sed -n 's/^.*[│┐]//p'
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
            if b'"subscribe"' not in line:
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
wait_for '[ -S "$AMUX_GITHUB_SOCKET" ]' "the fake amux-github did not start"

$INNER new-session -d -s setup "exec sleep 1000" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for "$INNER has-session -t proj 2>/dev/null" "no proj session"
$OUTER new-session -d -s outer -x 200 -y 40 "$INNER new-session" || exit 1
$OUTER set -g status off || exit 1
wait_for '[ "$(client_session)" = home ]' "amux did not start on the home"

add alpha >/dev/null
add beta >/dev/null
add gamma >/dev/null
amux-todo set 1 doing >/dev/null || fail "set alpha doing failed"
wait_for '[ "$(order)" = "alpha gamma beta" ]' \
	"作業中 and 未着手 are not in order on the home: $(order)"

# 作業中 to 完了: the cursor stays on top, on gamma, which came up; the next
# Space begins gamma and does not reopen alpha.
keys k k
keys Space
wait_for '[ "$(status alpha)" = done ]' "Space did not make alpha 完了"
wait_for '[ "$(order)" = "gamma beta alpha" ]' \
	"完了 did not move alpha down: $(order)"
keys Space
wait_for '[ "$(status gamma)" = doing ]' \
	"the second Space did not begin gamma, which came up under the cursor"
[ "$(status alpha)" = done ] || fail "the second Space reopened alpha"

# 未着手 to 作業中: the cursor follows beta up, so the next Space finishes it.
add delta >/dev/null
wait_for '[ "$(order)" = "gamma delta beta alpha" ]' \
	"delta is not on top of 未着手: $(order)"
keys k k k k
keys j j
keys Space
wait_for '[ "$(status beta)" = doing ]' "Space did not begin beta"
wait_for '[ "$(order)" = "gamma beta delta alpha" ]' \
	"作業中 did not move beta up: $(order)"
keys Space
wait_for '[ "$(status beta)" = done ]' \
	"the cursor did not follow beta when it began"
[ "$(status delta)" = todo ] || fail "Space began delta, not beta"

# あとで判断 from the m dialog: the cursor stays on top, on delta, which came
# up; Space begins delta and does not finish gamma.
wait_for '[ "$(order)" = "gamma delta beta alpha" ]' \
	"the order after beta is done is not shown: $(order)"
keys k k k k
keys m
wait_for 'screen | grep -q "あとで判断へ移動"' "m does not offer あとで判断へ移動"
keys Up Enter
wait_for '[ "$(order)" = "delta beta alpha あとで判断 gamma" ]' \
	"gamma did not go under あとで判断: $(order)"
keys Space
wait_for '[ "$(status delta)" = doing ]' \
	"Space did not begin delta, which came up under the cursor"
[ "$(status gamma)" = doing ] || fail "Space after あとで判断 changed gamma"

# A TODO of proj whose conversation waits comes on top. When the conversation
# closes and the card leaves, the board is drawn again with the cursor still
# on delta, and the right side shows delta: Space finishes delta, not beta,
# which came up into its row.
E=$(amux-todo add 1 epsilon | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100") ||
	fail "new-window failed"
$INNER set -w -t "$W" @card_kind todo || exit 1
$INNER set -w -t "$W" @card_id "$E" || exit 1
$INNER set -w -t "$W" @ai_state waiting || exit 1
wait_for '[ "$(order)" = "epsilon delta beta alpha あとで判断 gamma" ]' \
	"epsilon is not gathered on top: $(order)"
keys k k k k k k
keys j
wait_for 'right | grep -q "^delta *$"' "j did not select delta"
$INNER kill-window -t "$W" || exit 1
wait_for '[ "$(order)" = "delta beta alpha あとで判断 gamma" ]' \
	"the board was not drawn again when epsilon left: $(order)"
wait_for 'right | grep -q "^delta *$"' \
	"the right side does not show delta after epsilon left"
keys Space
wait_for '[ "$(status delta)" = done ]' \
	"Space after epsilon left did not finish delta, which was selected"
[ "$(status beta)" = done ] || fail "Space after epsilon left changed beta"

exit 0
