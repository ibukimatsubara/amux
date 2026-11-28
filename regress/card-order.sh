#!/bin/sh

# Each column puts the cards to look at on top: cards with an AI state (the
# latest change first), then 作業中, then 未着手, then 完了, the newest first
# within each (Issues and PRs by the larger number). The cursor follows its card when an AI state, GitHub
# or a new TODO moves it, and stays in place when a change by hand moves its card away,
# except 未着手 to 作業中: the cursor follows that TODO too.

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
INNER="$TEST_TMUX -Lorder-inner -f/dev/null"
OUTER="$TEST_TMUX -Lorder-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: each one records where it runs and what it is
# typed, by its own pid.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
pwd -P >"$HOME/cwd-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- windows ---" >&2
	$INNER list-windows -t proj -F '#{window_index} #{window_active} #{@card_kind} #{@card_id} #{pane_pid}' >&2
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
	printf '{"event":"cards","project":"1","banner":null,"cards":[%s]}\n' \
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

cards ""
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 30 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown"

add()
{
	$TEST_AMUX_TODO add 1 "$1" | sed -n 's/.*"id":\([0-9]*\).*/\1/p'
}
A=$(add alpha)
B=$(add beta)
C=$(add gamma)
D=$(add delta)
$TEST_AMUX_TODO set "$C" doing >/dev/null || fail "set failed"
$TEST_AMUX_TODO set "$D" done >/dev/null || fail "set failed"

# The board, without the right side.
board()
{
	screen | sed 's/│[^│]*$//'
}

# The TODO titles from top to bottom.
order()
{
	board | grep -oE 'alpha|beta|gamma|delta|epsilon' | paste -sd' ' -
}

# A Claude Code window for a TODO, standing in for one opened with Enter.
claude_for()
{
	$INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100"
}
ai()
{
	$INNER set -w -t "$1" @ai_state "$2" || exit 1
	sleep 1.1
}

# Without AI states: 作業中, then 未着手, then 完了.
wait_for '[ "$(order)" = "gamma beta alpha delta" ]' \
	"作業中, 未着手 and 完了 are not in order: $(order)"

# A card with an AI state goes to the top, the latest change first.
WA=$(claude_for)
$INNER set -w -t "$WA" @card_kind todo || exit 1
$INNER set -w -t "$WA" @card_id "$A" || exit 1
ai "$WA" replied
wait_for '[ "$(order)" = "alpha gamma beta delta" ]' \
	"a card with an AI state is not on top: $(order)"
# Before any key, the cursor is on the top card and follows it.
right | grep -q gamma || fail "the cursor did not follow the top card before any key"
WB=$(claude_for)
$INNER set -w -t "$WB" @card_kind todo || exit 1
$INNER set -w -t "$WB" @card_id "$B" || exit 1
ai "$WB" working
wait_for '[ "$(order)" = "beta alpha gamma delta" ]' \
	"the latest AI change is not first: $(order)"

# The cursor follows its card when an AI state moves it; h in the leftmost
# column does not move it.
keys k k k
keys j j
keys h
wait_for 'right | grep -q gamma' "j j did not select gamma"
WC=$(claude_for)
$INNER set -w -t "$WC" @card_kind todo || exit 1
$INNER set -w -t "$WC" @card_id "$C" || exit 1
ai "$WC" waiting
wait_for '[ "$(order)" = "gamma beta alpha delta" ]' \
	"the AI state did not move gamma up: $(order)"
[ "$(shown)" = "todo $C" ] || fail "the cursor did not follow gamma"

# 返答済み stays on top until the task is 完了; a change by hand keeps the
# cursor where it was, on the card that comes up into that place.
keys Space
wait_for '[ "$(order)" = "beta alpha delta gamma" ]' \
	"完了 by hand did not move gamma down to 完了: $(order)"
[ "$(shown)" = "todo $B" ] || fail "the cursor did not stay in place after a change by hand"

pr()
{
	printf '{"number":%s,"kind":"pr","title":"%s","column":"%s","issues":[%s],"pending":null,"failed":null}' \
	    "$1" "$2" "$3" "$4"
}

# A closed Claude Code takes its AI state with it; beta stays 作業中, which its
# AI made it when it began working.
$INNER kill-window -t "$WB" || exit 1
wait_for '[ "$(order)" = "alpha beta delta gamma" ]' \
	"closing beta's Claude Code did not move it out of the top: $(order)"

# A TODO added from elsewhere comes on top of 未着手, under 作業中; the cursor
# stays on its card.
keys k k k k
keys j
wait_for 'right | grep -q beta' "j did not select beta"
E=$(add epsilon)
wait_for '[ "$(order)" = "alpha beta epsilon delta gamma" ]' \
	"a new 未着手 is not under 作業中: $(order)"
sleep 0.2
right | grep -q beta || fail "adding a TODO moved the cursor off beta"

# 未着手 to 作業中 by hand keeps the cursor on its card where it moves to;
# 作業中 to 完了 and 完了 to 未着手 leave the cursor in place.
keys k k k k k
keys j j
wait_for 'right | grep -q epsilon' "j j did not select epsilon"
keys Space
wait_for '[ "$(order)" = "alpha epsilon beta delta gamma" ]' \
	"作業中 by hand did not move epsilon up: $(order)"
wait_for 'right | grep -q epsilon' "the cursor did not stay on epsilon when it began"
keys Space
wait_for '[ "$(order)" = "alpha beta epsilon delta gamma" ]' \
	"完了 by hand did not move epsilon down: $(order)"
wait_for 'right | grep -q beta' "the cursor did not stay in place when epsilon was done"
add zeta >/dev/null
wait_for 'board | grep -q zeta' "zeta is not shown"
sleep 0.2
right | grep -q beta ||
	fail "adding a TODO after a change by hand moved the cursor off beta"
$TEST_AMUX_TODO set "$B" done >/dev/null || fail "set failed"
wait_for '[ "$(order)" = "alpha epsilon delta gamma beta" ]' \
	"完了 from elsewhere did not move beta down: $(order)"
wait_for 'right | grep -q zeta' "the cursor did not stay in place when beta was done elsewhere"
O=$(add omega)
wait_for 'board | grep -q omega' "omega is not shown"
sleep 0.2
right | grep -q zeta ||
	fail "adding a TODO after a change from elsewhere moved the cursor off zeta"
keys j j
wait_for 'right | grep -q delta' "j j did not select delta"
keys Space
wait_for '[ "$(order)" = "alpha delta epsilon gamma beta" ]' \
	"未着手 by hand did not move delta up: $(order)"
wait_for 'right | grep -q epsilon' "the cursor did not stay in place when delta was reopened"

# GitHub cards: a state set by hand (作業中) comes above 未着手, which has the
# larger number first.
cards "$(pr 20 "first pr" review ""),$(pr 21 "second pr" review "")"
wait_for 'screen | grep -q "first pr"' "the PR cards are not shown"
prs()
{
	board | grep -oE 'first pr|second pr' | paste -sd' ' -
}
[ "$(prs)" = "second pr first pr" ] || fail "PRs are not by the larger number first: $(prs)"
keys l l j
wait_for 'right | grep -q "first pr"' "l l j did not select the first PR"
# From the new conversation row: shell, Approve, マージ,
# クローズ, then the review states from レビュー待ち.
keys m
wait_for 'screen | grep -q "レビュー中"' "m does not offer the review states"
keys j j j j j j Enter
wait_for '[ "$(prs)" = "first pr second pr" ]' "レビュー中 by hand did not move the PR up: $(prs)"
wait_for 'right | grep -q "second pr"' "the cursor did not stay in place after a change by hand"

# A terminal that has not pressed a key yet: m opens on the top card, and a
# TODO added elsewhere while the dialog is open does not take the card away.
$INNER kill-window -t "$WA" || exit 1
$TEST_AMUX_TODO set "$E" done >/dev/null || fail "set failed"
wait_for '[ "$(order)" = "delta alpha epsilon gamma beta" ]' \
	"alpha did not leave the top: $(order)"
# Wait for the old server to exit, or the new session can reach it while it
# is shutting down and fail with "server exited unexpectedly".
OUTER_PID=$($OUTER display-message -p '#{pid}')
$OUTER kill-server
wait_for '! kill -0 "$OUTER_PID" 2>/dev/null' "the outer server did not exit"
$OUTER new-session -d -s outer -x 160 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown in a new terminal"
wait_for 'right | grep -q omega' "a new terminal is not on the top card"
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the dialog"
add sigma >/dev/null
wait_for 'board | grep -q sigma' "sigma is not shown"
sleep 0.2
keys Enter
wait_for '[ "$(shown)" = "todo $O" ]' \
	"the dialog did not act on omega after a TODO was added"

exit 0
