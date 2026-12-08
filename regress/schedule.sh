#!/bin/sh

# Schedules in ~/.config/amux/schedules.json start Claude Code with their
# prompt: on GitHub events for cards that meet their conditions, on a card's
# conversation replying, or on a timer. A run shows its state on the card at
# once, too many fixes go to a person, and a failed run says so.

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
printf '{"language":"ja","card_icons":"none"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lsched-inner -f/dev/null"
OUTER="$TEST_TMUX -Lsched-outer -f/dev/null"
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

# A stand-in for Claude Code that records its arguments; "crash" ends at once.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
printf '%s\n' "\$@" | grep -qx crash && exit 1
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"

# The prompts the stand-ins were started with, one per line.
prompts()
{
	cat "$HOME"/args-* 2>/dev/null | sort
}

card_windows()
{
	$INNER list-windows -t proj -F '#{@card_kind} #{@card_id}' | grep -c "^$1 $2$"
}

# The line $2 lines below the first line with $1, on the board only.
below()
{
	screen | sed 's/│[^│]*$//' | awk -v want="$1" -v n="$2" '
		found == 0 && index($0, want) { found = NR }
		found && NR == found + n { print; exit }'
}

gh()
{
	printf '{"number":%s,"kind":"%s","title":"%s","column":"%s","issues":[],"pending":null,"failed":null,"state":"%s","author":"%s","author_trusted":%s,"assignees":[%s]}' \
	    "$1" "$2" "$3" "$4" "$5" "$6" "$7" "$8"
}

cat >"$HOME/.config/amux/schedules.json" <<'EOF'
{"max_fix_runs": 1, "schedules": [
 {"name": "PR を自動でレビュー", "projects": ["proj"],
  "trigger": {"github": "pr_review_waiting"}, "when": {"author_trusted": true},
  "marks": "reviewing", "prompt": "review it"},
 {"name": "指摘を自動で修正", "projects": ["proj"],
  "trigger": {"github": "pr_fix_waiting"}, "when": {"author_trusted": true},
  "marks": "fixing", "prompt": "fix it"},
 {"name": "Issue を自動で実装", "projects": ["proj"],
  "trigger": {"github": "issue_opened"}, "when": {"assignee_me": true},
  "marks": "implementing", "prompt": "build it"},
 {"name": "返答のあとに", "projects": ["proj"],
  "trigger": {"hook": "replied"}, "prompt": "after reply"},
 {"name": "落ちる", "projects": ["proj"],
  "trigger": {"github": "pr_review_waiting"}, "when": {"labels": ["crash"]},
  "marks": "reviewing", "prompt": "crash"},
 {"name": "コメントで", "projects": ["proj"],
  "trigger": {"github": "issue_commented"}, "prompt": "on comment"},
 {"name": "条件なし", "projects": ["proj"],
  "trigger": {"github": "pr_ci_failed"}, "prompt": "nowhen"},
 {"name": "動いていない", "projects": [],
  "trigger": {"github": "pr_review_waiting"}, "prompt": "never"}
]}
EOF

# Cards that are there when amux starts do not start a schedule.
cards "$(gh 10 pr "Old pr" review review_waiting me true "")"

$INNER new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 170 -y 30 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "Old pr"' "the cards are not shown"
sleep 0.5
[ -z "$(prompts)" ] || fail "a card that was there at start started a schedule: $(prompts)"

# A new PR waiting for review by a trusted author starts the review schedule
# in a new conversation of its card, which shows レビュー中 at once.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 11 pr "New pr" review review_waiting me true "")"
wait_for 'prompts | grep -q "^review it$"' "the review schedule did not start Claude Code with its prompt"
prompts | grep -q "PR #11" || fail "the prompt does not say which PR it is for"
[ "$(card_windows pr 11)" -eq 1 ] || fail "the review did not open a conversation on the PR"
wait_for 'below "#11" 2 | grep -q "○レビュー中"' "the PR does not show レビュー中"
prompts | grep -q "^never$" && fail "a schedule with no projects ran"

# A PR by an untrusted author does not start it.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 11 pr "New pr" review review_waiting me true ""),$(gh 12 pr "Outside pr" review review_waiting stranger false "" | sed 's/"assignees"/"ci":"failure","assignees"/')"
wait_for 'screen | grep -q "Outside pr"' "the outside PR is not shown"
sleep 0.5
[ "$(card_windows pr 12)" -eq 0 ] || fail "an untrusted PR started a schedule"
prompts | grep -q "^nowhen$" && fail "a schedule without when ran on an untrusted PR"

# The verdict 修正待ち replaces レビュー中 and starts the fix schedule.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 11 pr "New pr" review fix_waiting me true "")"
wait_for 'prompts | grep -q "^fix it$"' "the fix schedule did not start"
wait_for 'below "#11" 2 | grep -q "○修正中"' "the PR does not show 修正中"
[ "$(card_windows pr 11)" -eq 2 ] || fail "the fix did not open another conversation"

# After max_fix_runs fixes, the next 修正待ち goes to a person as 判断待ち.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 11 pr "New pr" review review_waiting me true "")"
wait_for '[ "$(card_windows pr 11)" -eq 3 ]' "the second review did not start"
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 11 pr "New pr" review fix_waiting me true "")"
wait_for 'below "#11" 2 | grep -q "!判断待ち"' "too many fixes did not stop at 判断待ち"
sleep 0.5
[ "$(card_windows pr 11)" -eq 3 ] || fail "a fix ran past max_fix_runs"

# A new Issue assigned to me starts the implement schedule.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 20 issue "New issue" implementation todo me true '"me"')"
wait_for 'prompts | grep -q "^build it$"' "the implement schedule did not start"
wait_for 'below "#20" 2 | grep -q "○実装中"' "the Issue does not show 実装中"

# A conversation that replies starts the hook schedule on its card.
W=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id}' | awk '$2 == "issue" && $3 == 20 { print $1; exit }')
$INNER set -w -t "$W" @ai_state replied || exit 1
wait_for 'prompts | grep -q "^after reply$"' "the hook schedule did not start"
[ "$(card_windows issue 20)" -eq 2 ] || fail "the hook schedule did not open a conversation on the card"
# The conversation the hook schedule opened replying does not start it again.
W2=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id}' | awk '$2 == "issue" && $3 == 20 { w = $1 } END { print w }')
$INNER set -w -t "$W2" @ai_state replied || exit 1
sleep 0.5
[ "$(card_windows issue 20)" -eq 2 ] || fail "the hook schedule started itself again"

# A new comment on the Issue starts the comment schedule.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 20 issue "New issue" implementation todo me true '"me"' | sed 's/"assignees"/"comments":1,"assignees"/')"
wait_for 'prompts | grep -q "^on comment$"' "a new comment did not start the comment schedule"

# A schedule whose Claude Code fails shows it on the card and gives the state back.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 20 issue "New issue" implementation todo me true '"me"'),$(gh 30 pr "Crash pr" review review_waiting me true "" | sed 's/"assignees"/"labels":["crash"],"assignees"/')"
wait_for 'prompts | grep -q "^crash$"' "the failing schedule did not start"
wait_for 'below "#30" 2 | grep -q "!レビュー失敗"' "the failure is not shown on the card"
below "#30" 2 | grep -q "レビュー待ち" || fail "the state did not go back to レビュー待ち"

# A new push after the failure starts it again.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 20 issue "New issue" implementation todo me true '"me"'),$(gh 30 pr "Crash pr" review review_waiting me true "" | sed 's/"assignees"/"labels":["crash"],"head":"b","assignees"/')"
wait_for '[ "$(prompts | grep -cx crash)" -ge 2 ]' "a push after the failure did not start the schedule again"

# A review that ends without a verdict is a failure too.
cards "$(gh 10 pr "Old pr" review review_waiting me true ""),$(gh 40 pr "Quiet pr" review review_waiting me true "")"
wait_for '[ "$(card_windows pr 40)" -eq 1 ]' "the review of PR 40 did not start"
W4=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id}' | awk '$2 == "pr" && $3 == 40 { print $1; exit }')
$INNER set -w -t "$W4" @ai_state replied || exit 1
# Showing the window in another session and taking it away again, as the home
# does (#86), does not end the run: the window is still open.
$INNER new-session -d -s peek "exec sleep 1000" || exit 1
$INNER link-window -d -s "$W4" -t peek:9 || exit 1
$INNER unlink-window -t peek:9 || exit 1
sleep 0.5
below "#40" 2 | grep -q "!レビュー失敗" &&
	fail "taking the window away from another session ended the run"
$INNER kill-session -t peek || exit 1
$INNER kill-window -t "$W4" || exit 1
wait_for 'below "#40" 2 | grep -q "!レビュー失敗"' "a review without a verdict is not a failure"

# A time schedule makes a TODO card for each run and opens it there.
cat >"$HOME/.config/amux/schedules.json" <<'EOF'
{"schedules": [
 {"name": "毎回の点検", "projects": ["proj"],
  "trigger": {"every": "2s"}, "prompt": "\u30c1\u30a7\u30c3\u30af\nnow"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_for 'screen | grep -q "毎回の点検"' "the time schedule did not make a TODO card"
wait_for 'prompts | grep -q "^チェック$"' "the time schedule did not decode \\u in its prompt"
prompts | grep -q "^now$" || fail "the time schedule did not decode \\n in its prompt"

# With no schedules.json, amux writes the six default schedules, on in no
# project and with no ON/OFF of their own. Wait for the old server to exit,
# or the new session can reach it while it is shutting down and fail with
# "server exited unexpectedly".
INNER_PID=$($INNER display-message -p '#{pid}')
$INNER kill-server
wait_for '! kill -0 "$INNER_PID" 2>/dev/null' "the server did not exit"
rm -f "$HOME/.config/amux/schedules.json"
$INNER new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
wait_for '[ -f "$HOME/.config/amux/schedules.json" ]' "the default schedules.json was not written"
python3 - "$HOME/.config/amux/schedules.json" <<'EOF' || fail "the default schedules are not six, in no project, with no enabled"
import json, sys
s = json.load(open(sys.argv[1]))["schedules"]
assert len(s) == 6, len(s)
assert all(x["projects"] == [] and "enabled" not in x for x in s), s
EOF

exit 0
