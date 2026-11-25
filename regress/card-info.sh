#!/bin/sh

# Cards are laid out like wodker's: a TODO card is its state mark and title, an
# Issue or PR card is its numbers and labels, its title, its task state and the
# line of its column (conflict, CI and people). m on an Issue or PR card also
# sets the task state by hand; amux-todo keeps it until it is set back or the
# card leaves the board. A fake amux-github stands in for the real one.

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
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lci-inner -f/dev/null"
OUTER="$TEST_TMUX -Lci-outer -f/dev/null"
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

# Every subscriber gets the cards in $DIR/event.json, again whenever the file
# changes. Requests are appended to $DIR/requests. $1 adds PR 10 when set, $2
# and $3 are PR 11's pending and failed.
cards()
{
	pr10=
	[ -n "$1" ] && pr10='{"number":10,"kind":"pr","title":"Fix crash","column":"review","issues":[4,40,41,42,43,44,45,46,47],"pending":null,"failed":null,"labels":[],"assignees":[],"reviewers":["bob","carol"],"ci":"failure","conflict":"none","state":"fix_waiting"},'
	cat >"$DIR/event.json.new" <<EOF
{"event":"cards","project":"1","banner":null,"cards":[
{"number":3,"kind":"issue","title":"Add login","column":"implementation","issues":[],"pending":null,"failed":null,"labels":["bug"],"assignees":["alice"],"reviewers":[],"ci":null,"conflict":null,"state":"todo"},
$pr10
{"number":11,"kind":"pr","title":"Ship it","column":"approved","issues":[],"pending":$2,"failed":$3,"labels":[],"assignees":["dave"],"reviewers":[],"ci":"success","conflict":"conflict","state":"action_needed"}]}
EOF
	mv "$DIR/event.json.new" "$DIR/event.json"
}

# The line $2 lines below the first line with $1.
below()
{
	screen | awk -v want="$1" -v n="$2" '
		found == 0 && index($0, want) { found = NR }
		found && NR == found + n { print; exit }'
}

# The card states amux-todo keeps for project 1, as kind:number:state lines.
states()
{
	python3 - "$SOCKET" <<'EOF'
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b'{"op":"list_card_states","project_id":1}\n')
r = json.loads(s.makefile().readline())
for c in r.get("states") or []:
    print("%s:%s:%s" % (c["kind"], c["number"], c["state"]))
EOF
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
                f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
        except OSError:
            return
        time.sleep(0.05)
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

cards 1 null null
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" \
	"$DIR/requests" &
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

wait_for 'screen | grep -q "Ship it"' "GitHub cards are not shown"

# A TODO card is its state mark and title.
screen | grep -q -- "- local todo" || fail "the TODO card has no state mark"

# An Issue card: numbers and labels, title, task state, people.
below "#3" 0 | grep -q "#3 bug" || fail "the Issue's labels are not next to its number"
below "#3" 1 | grep -q "Add login" || fail "the Issue's title is not on its second line"
below "#3" 2 | grep -q "未着手" || fail "the Issue's task state is not on its third line"
below "#3" 3 | grep -q "@alice" || fail "the Issue's assignee is not on its fourth line"

# A PR card in review: its linked Issue, task state, conflict, CI, reviewers.
below "#10" 0 | grep -q "#10 #4" || fail "the PR's linked Issue is not next to its number"
below "#10" 0 | grep -q "#10 #4 .* +[0-9]" ||
	fail "linked Issues that do not fit are not counted as +N"
below "#10" 1 | grep -q "Fix crash" || fail "the PR's title is not on its second line"
below "#10" 2 | grep -q "?修正待ち" || fail "the PR's task state is not on its third line"
below "#10" 3 | grep -q "✓競合 !CI @bob +1" ||
	fail "the review line does not show conflict, CI and the reviewers"

# A PR card in 承認済み shows its assignee instead of reviewers.
below "#11" 2 | grep -q "?対応が必要" || fail "the approved PR's task state is not shown"
below "#11" 3 | grep -q "!競合 ✓CI @dave" ||
	fail "the approved line does not show conflict, CI and the assignee"

# A GitHub action in flight and its failure are on the task state line.
cards 1 '"merge"' null
wait_for 'below "#11" 2 | grep -q "マージ中"' "the merge in flight is not shown"
cards 1 null '"Pull request is not mergeable"'
wait_for 'below "#11" 2 | grep -q "!マージ失敗"' "the failed merge is not shown"
cards 1 null null

# m on the PR in review sets レビュー中 by hand; amux-todo keeps it.
keys l l
keys m
wait_for 'screen | grep -q "レビュー中"' "m does not offer the review column's states"
keys 2
wait_for 'below "#10" 2 | grep -q "○レビュー中"' "the state set by hand is not shown"
wait_for 'states | grep -q "^pr:10:reviewing$"' "amux-todo does not keep the state set by hand"

# A state set by hand wins over GitHub's until it is given back with 0.
cards 1 null null
sleep 0.3
below "#10" 2 | grep -q "○レビュー中" || fail "GitHub's state replaced the one set by hand"
keys m
wait_for 'screen | grep -q "GitHub に任せる"' "m does not offer to give the state back"
keys 0
wait_for 'below "#10" 2 | grep -q "?修正待ち"' "GitHub's state does not come back"
wait_for '[ -z "$(states)" ]' "amux-todo still keeps the state given back"

# A card that leaves the board takes its state set by hand with it.
keys m
wait_for 'screen | grep -q "判断待ち"' "m does not open again"
keys 5
wait_for 'below "#10" 2 | grep -q "!判断待ち"' "判断待ち is not shown"
wait_for 'states | grep -q "^pr:10:decision$"' "amux-todo does not keep 判断待ち"
# Before amux-github has the repo's data it sends no cards; the state set by
# hand is kept.
printf '{"event":"cards","project":"1","banner":null,"loaded":false,"cards":[]}\n' \
    >"$DIR/event.json.new"
mv "$DIR/event.json.new" "$DIR/event.json"
sleep 0.3
states | grep -q "^pr:10:decision$" ||
	fail "the state set by hand was dropped before amux-github had the data"
cards 1 null null
wait_for 'below "#10" 2 | grep -q "!判断待ち"' "判断待ち does not come back with the cards"

cards "" null null
wait_for '! screen | grep -q "Fix crash"' "the merged PR stays on the board"
wait_for '[ -z "$(states)" ]' "the state of a card that left the board is kept"

exit 0
