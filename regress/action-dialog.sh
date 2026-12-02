#!/bin/sh

# m on the board opens a dialog in the middle of the screen over the board:
# a new conversation or shell, the card's conversations (also the ended ones,
# kept by amux-todo and resumed with claude --resume), then the card's
# operations. j and k pick a row, Enter runs it and Escape closes it.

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
INNER="$TEST_TMUX -Ldlg-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldlg-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: each one records where it runs, its arguments and
# what it is typed, by its own pid.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
pwd -P >"$HOME/cwd-\$\$"
printf '%s\\n' "\$@" >"$HOME/args-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
cat >"$DIR/bin/fakesh" <<EOF
#!/bin/sh
pwd -P >"$HOME/shcwd-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/fakesh"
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

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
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
path, event, requests = sys.argv[1:4]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                threading.Thread(target=push, args=(f,), daemon=True).start()
            else:
                with open(requests, "ab") as r:
                    r.write(line)
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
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
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" "$DIR/requests" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 24 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell "$DIR/bin/fakesh" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 24 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"

ID=$($TEST_AMUX_TODO add 1 "first todo" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'right | grep -q "first todo"' "the TODO's details are not shown"

pid()
{
	current '#{pane_pid}'
}

# The argument after the given one in a claude's arguments.
arg()
{
	sed -n "/^$2\$/{n;p;q;}" "$HOME/args-$1"
}

# Send one request to amux-todo, as amux and the hooks do.
todo_call()
{
	python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(sys.argv[2].encode() + b"\n")
print(s.makefile().readline(), end="")
' "$SOCKET" "$1"
}

# The dialog's border is as far from the right edge of the screen as from its
# left edge, and about as far from the bottom as from the top. Wide characters
# on the board beside it take two columns.
centred()
{
	screen | python3 -c '
import sys, unicodedata
width, height = int(sys.argv[1]), int(sys.argv[2])
rows = sys.stdin.read().split("\n")[:height]
def col(row, i):
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in row[:i])
top = [y for y, r in enumerate(rows) if "\u250c" in r and "\u2510" in r]
bottom = [y for y, r in enumerate(rows) if "\u2514" in r and "\u2518" in r]
if not top or not bottom:
    sys.exit(1)
r = rows[top[0]]
left = col(r, r.index("\u250c"))
right = width - 1 - col(r, r.rindex("\u2510"))
below = height - 1 - bottom[-1]
sys.exit(0 if abs(left - right) <= 1 and abs(top[0] - below) <= 2 else 1)
' 160 24
}

dialog()
{
	screen | grep -q "新しい会話を始める"
}

# Enter starts the card's first conversation with a session id of its own.
keys Enter
wait_for '[ "$(shown)" = "todo $ID" ]' "Enter did not open the TODO's window"
A=$(pid)
wait_for '[ -f "$HOME/args-$A" ]' "the first claude did not start"
SA=$(arg "$A" --session-id)
echo "$SA" | grep -Eq '^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$' ||
	fail "claude was not started with a session id: $(cat "$HOME/args-$A")"
grep -q "conversation-title 1 todo $ID" "$HOME/args-$A" ||
	fail "the hooks do not give the first prompt and the card to amux-todo"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# m opens the dialog in the middle, over the board, on the new conversation.
keys m
wait_for 'dialog' "m does not open the dialog"
board || fail "the board is not shown behind the dialog"
centred || fail "the dialog is not in the middle of the screen"
screen | grep -q "シェルを開く" || fail "the dialog has no shell row"
screen | grep -q "Claude Code" || fail "the dialog does not list the conversation"
screen | grep -q "GitHub に任せる" && fail "the dialog still has GitHub に任せる"
screen | grep -q "Esc 閉じる" || fail "the status line does not show the dialog's keys"

# Rows have no keys of their own: n does not start a conversation.
keys n
[ "$(windows)" -eq 2 ] || fail "n started a conversation from the dialog"
dialog || fail "n closed the dialog"

# Escape closes it and the card stays selected.
keys Escape
wait_for '! dialog' "Escape did not close the dialog"
board || fail "Escape did not go back to the board"
screen | grep -q "Esc 閉じる" && fail "the status line still shows the dialog's keys"
[ "$(shown)" = "todo $ID" ] || fail "the card is not selected after Escape"

# The first prompt names the conversation.
printf '{"session_id":"%s","hook_event_name":"UserPromptSubmit","prompt":"一覧の列幅を直す\\n詳しく"}' \
    "$SA" | $TEST_AMUX_TODO conversation-title 1 todo "$ID" >/dev/null ||
	fail "conversation-title failed"
$INNER set -w -t "$($INNER list-windows -t proj -F '#{window_id} #{pane_pid}' |
    awk -v p="$A" '$2 == p { print $1 }')" @ai_state replied || exit 1

# Claude Code's conversation changes with /clear and /resume: SessionStart
# gives the window the new id at once and records it in amux-todo without
# keeping the first prompt waiting. The old conversation stays.
PANE=$($INNER list-panes -t proj -F '#{pane_id} #{pane_pid}' |
    awk -v p="$A" '$2 == p { print $1 }')
[ -n "$PANE" ] || fail "the conversation's pane is gone"
SETTINGS=$(arg "$A" --settings)
python3 -c '
import json, sys
hooks = json.loads(sys.argv[1])["hooks"]
submits = [h for g in hooks["UserPromptSubmit"] for h in g["hooks"]]
title = [h for h in submits if "conversation-title" in h["command"]]
state = [h for h in submits if "@ai_state" in h["command"]]
assert title and title[0].get("async") is True, "the title hook waits for the request"
assert state and not any(h.get("async") for h in state), "the state hook is asynchronous"
names = [h for h in submits if "name-todo" in h["command"]]
assert names and names[0].get("async") is True, "the naming hook waits for the request"
sessions = [h for g in hooks.get("SessionStart", []) for h in g["hooks"]]
set_options = [h for h in sessions if "@conversation" in h["command"]]
records = [h for h in sessions if "conversation-session" in h["command"]]
assert set_options and not any(h.get("async") for h in set_options), "the @conversation hook is asynchronous"
assert records and all(h.get("async") is True for h in records), "the record hook waits for amux-todo"
' "$SETTINGS" || fail "the hooks are not as expected"

hook_command()
{
	python3 -c '
import json, sys
hooks = json.loads(sys.argv[1])["hooks"]
for group in hooks.get(sys.argv[2], []):
    for h in group["hooks"]:
        if sys.argv[3] in h["command"]:
            print(h["command"])
            sys.exit(0)
sys.exit(1)
' "$(arg "$A" --settings)" "$1" "$2"
}

run_session_hook()
{
	cmd=$(hook_command SessionStart "$1") ||
		fail "no SessionStart hook for $1 in the settings"
	AMUX=$(current '#{socket_path}') AMUX_BIN=$TEST_TMUX AMUX_PANE=$PANE \
	    PATH=$(dirname "$TEST_AMUX_TODO"):$PATH sh -c "$cmd" <<EOF
$2
EOF
}

session_start()
{
	run_session_hook @conversation "$1"
	run_session_hook conversation-session "$1"
}

conversation_id()
{
	$INNER display -p -t "$PANE" '#{@conversation}'
}

conversations()
{
	todo_call '{"op":"list_conversations","project_id":1}'
}

# A second later, so the new conversation is the newer row in the dialog.
sleep 1
SB=00000000-0000-4000-8000-0000000000b1
SC=00000000-0000-4000-8000-0000000000b2
session_start "{\"session_id\":\"$SB\",\"hook_event_name\":\"SessionStart\",\"source\":\"clear\"}"
[ "$(conversation_id)" = "$SB" ] ||
	fail "/clear did not change the window's conversation"
conversations | grep -q "\"session_id\":\"$SA\"" ||
	fail "/clear lost the conversation it left"
conversations | grep -q "\"session_id\":\"$SB\"" ||
	fail "/clear did not record the new conversation"
conversations | grep -q "\"title\":\"一覧の列幅を直す\"" ||
	fail "/clear lost the old conversation's title"
conversations | grep -q "\"session_id\":\"$SB\",\"title\":null" ||
	fail "the new conversation was named before its first prompt"
printf '{"session_id":"%s","hook_event_name":"UserPromptSubmit","prompt":"別の依頼\\n詳しく"}' \
    "$SB" | $TEST_AMUX_TODO conversation-title 1 todo "$ID" >/dev/null ||
	fail "conversation-title failed for the new conversation"
conversations | grep -q "\"session_id\":\"$SB\",\"title\":\"別の依頼\"" ||
	fail "the new conversation is not named by its first prompt"
session_start "{\"session_id\":\"$SA\",\"hook_event_name\":\"SessionStart\",\"source\":\"resume\"}"
[ "$(conversation_id)" = "$SA" ] ||
	fail "/resume did not change the window's conversation"
conversations | grep -q "\"session_id\":\"$SA\"" ||
	fail "/resume lost the resumed conversation"
conversations | grep -q "\"session_id\":\"$SB\"" ||
	fail "/resume lost the other conversation"
conversations | grep -q "\"title\":\"一覧の列幅を直す\"" ||
	fail "/resume lost the resumed conversation's title"
session_start "{\"session_id\":\"$SC\",\"hook_event_name\":\"SessionStart\",\"source\":\"compact\"}"
[ "$(conversation_id)" = "$SA" ] ||
	fail "a source other than clear and resume changed the conversation"
session_start "{\"session_id\":\"$SA\",\"hook_event_name\":\"SessionStart\",\"source\":\"startup\"}"
[ "$(conversation_id)" = "$SA" ] ||
	fail "startup changed the window's conversation"
conversations | grep -q "\"session_id\":\"$SC\"" &&
	fail "a source other than clear and resume recorded a conversation"

keys m
wait_for 'screen | grep "一覧の列幅を直す" | grep -q "返答済み"' \
	"the conversation row does not show its title and state"
screen | grep -q "詳しく" && fail "the title is more than the first line"

# Enter on the conversation row goes into its open window.
keys j j j Enter
wait_for '! dialog && [ "$(pid)" = "$A" ]' "Enter did not go into the conversation"
keys -l "a-one"
wait_for 'typed a-one' "keys do not reach the conversation"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# The conversation ends: its window closes, but the dialog still lists it, and
# Enter resumes it in the project folder.
kill "$A"
wait_for '[ "$(windows)" -eq 1 ]' "the ended conversation did not close"
keys m
wait_for 'screen | grep -q "一覧の列幅を直す"' "the ended conversation is not listed"
screen | grep "一覧の列幅を直す" | grep -q "返答済み" &&
	fail "the ended conversation still shows a state"
keys j j j Enter
wait_for '[ "$(windows)" -eq 2 ] && [ "$(shown)" = "todo $ID" ]' \
	"Enter did not resume the ended conversation"
R=$(pid)
wait_for '[ -f "$HOME/args-$R" ]' "the resumed claude did not start"
[ "$(arg "$R" --resume)" = "$SA" ] ||
	fail "the conversation was not resumed by its id: $(cat "$HOME/args-$R")"
[ "$(cat "$HOME/cwd-$R")" = "$PROJ" ] || fail "the resume is not in the project folder"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# A card that has never opened a conversation in this server still lists its
# past ones, kept by amux-todo. Its window is closed first, or the restarted
# server would open it again.
kill "$R"
wait_for '[ "$(windows)" -eq 1 ]' "the resumed conversation did not close"
sleep 1.5
$OUTER kill-server
$INNER kill-server
wait_for '! $INNER has-session 2>/dev/null' "the server did not stop"
# amux-todo ends with the last amux server (#55): start it again.
wait_for '! kill -0 "$TODO_PID" 2>/dev/null' "amux-todo did not end with the server"
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start again"
$INNER new-session -d -s main -x 160 -y 24 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell "$DIR/bin/fakesh" || exit 1
$INNER project add "$HOME/proj" || fail "project add failed after restart"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session after restart"
$OUTER new-session -d -s outer -x 160 -y 24 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown after restart"
[ "$(windows)" -eq 1 ] || fail "the card has a conversation window after restart"
keys m
wait_for 'screen | grep -q "一覧の列幅を直す"' \
	"a card with no window does not list its past conversation"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"

# Many conversations: the newest five, and a row for all of them after them.
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do
	n=$(printf %012d "$i")
	todo_call "{\"op\":\"add_conversation\",\"project_id\":1,\"kind\":\"todo\",\"number\":$ID,\"session_id\":\"00000000-0000-4000-8000-$n\",\"title\":\"old-$i\"}" |
	    grep -q '"ok":true' || fail "add_conversation failed"
done
keys m
wait_for 'screen | grep -q "すべての会話（18件）"' "the dialog does not offer all the conversations"
[ "$(screen | grep -c "old-\\|一覧の列幅を直す")" -eq 5 ] ||
	fail "the dialog does not list the newest five"
screen | grep -q "たった今" || fail "the conversation rows do not show how long ago"
keys j j j j j j j Enter
wait_for '[ "$(screen | grep -c "old-")" -ge 6 ]' "the row for all does not list all the conversations"

# More rows than the screen holds: the dialog scrolls, so the selected row is
# always one on the screen. From the new conversation row: the shell, then
# the 18 conversations.
keys j j j j j j j j j j j j j j j j j j j
# A taller screen shows more of the list, still within it.
$OUTER resize-window -t outer -y 40 || exit 1
wait_for '[ "$(screen | grep -c "old-[0-9]\\|一覧の列幅を直す")" -eq 17 ]' \
	"the dialog does not show the whole list on a taller screen"
$INNER has-session -t proj 2>/dev/null || fail "the server died when the screen grew"
$OUTER resize-window -t outer -y 24 || exit 1
wait_for '[ "$(screen | wc -l)" -le 24 ]' "the screen did not shrink back"
last=$(screen | grep -o "old-[0-9]*\\|一覧の列幅を直す" | tail -1)
[ -n "$last" ] || fail "no conversation row is shown after scrolling"
case $last in
一覧の列幅を直す) want=$SA ;;
*) want=00000000-0000-4000-8000-$(printf %012d "${last#old-}") ;;
esac
keys Enter
wait_for '[ "$(windows)" -eq 2 ]' "Enter at the bottom did not resume a conversation"
R=$(pid)
wait_for '[ -f "$HOME/args-$R" ]' "the resumed claude did not start"
[ "$(arg "$R" --resume)" = "$want" ] ||
	fail "Enter resumed a conversation that was not on the screen ($last shown)"
keys C-]
wait_for 'board' "C-] does not go back to the board"
kill "$R"
wait_for '[ "$(windows)" -eq 1 ]' "the resumed conversation did not close"

# A conversation ended before its first prompt is not kept: Claude Code has
# nothing to resume.
keys m
wait_for 'dialog' "m does not open the dialog"
keys Enter
wait_for '[ "$(windows)" -eq 2 ]' "the new conversation did not start"
N=$(pid)
wait_for '[ -f "$HOME/args-$N" ]' "the new claude did not start"
keys C-]
wait_for 'board' "C-] does not go back to the board"
kill "$N"
wait_for '[ "$(windows)" -eq 1 ]' "the unprompted conversation did not close"
keys m
wait_for 'screen | grep -q "すべての会話（18件）"' \
	"the conversation ended before its first prompt is listed"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"

sleep 1
MW=$(printf 'muse task\n' | $INNER session start --project proj \
    --about "todo:$ID" --by Muse --message-stdin) ||
	fail "session start --by failed: $MW"
LONG=$(printf 'とても長い依頼の名前%.0s' 1 2 3 4 5 6 7 8)
todo_call "{\"op\":\"add_conversation\",\"project_id\":1,\"kind\":\"todo\",\"number\":$ID,\"session_id\":\"$($INNER display -p -t "$MW" '#{@conversation}')\",\"title\":\"$LONG\"}" |
    grep -q '"ok":true' || fail "add_conversation failed"
CW=$(printf 'cli task\n' | $INNER session start --project proj \
    --about "todo:$ID" --message-stdin) || fail "session start failed: $CW"
keys m
wait_for 'dialog' "m does not open the dialog"
keys Enter
wait_for '[ "$(windows)" -eq 4 ]' "the board did not start a conversation"
keys C-]
wait_for 'board' "C-] does not go back to the board"
keys m
wait_for 'screen | grep -q "とても長い"' "the conversation started by Muse is not listed"
screen | grep "とても長い" | grep "by Muse" | grep -q "作業中" ||
	fail "the long-titled row does not keep by Muse and its state"
screen | grep "Claude Code" | grep "by CLI" | grep -q "作業中" ||
	fail "a conversation started without --by does not say by CLI"
[ "$(screen | grep -c " by ")" -eq 2 ] ||
	fail "a conversation started on the board says who started it"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"
BOARD_PANE=$PANE
PANE=$($INNER display -p -t "$MW" '#{pane_id}')
run_session_hook @conversation "{\"session_id\":\"$($INNER display -p -t "$MW" '#{@conversation}')\",\"hook_event_name\":\"SessionStart\",\"source\":\"startup\"}"
keys m
wait_for 'screen | grep -q "とても長い"' "the conversation started by Muse is not listed"
screen | grep "とても長い" | grep -q "by Muse" ||
	fail "Claude Code starting up forgot who started the conversation"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"
run_session_hook @conversation '{"session_id":"00000000-0000-4000-8000-0000000000c1","hook_event_name":"SessionStart","source":"clear"}'
PANE=$BOARD_PANE
keys m
wait_for 'screen | grep -q "とても長い"' "the conversation Muse started is not listed after /clear"
screen | grep -q "by CLI" || fail "/clear in another window lost by CLI"
[ "$(screen | grep -c " by ")" -eq 1 ] ||
	fail "the conversation /clear started says Muse started it"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"
for w in $($INNER list-windows -t proj -F '#{window_id} #{@card_agent}' |
    awk '$2 == "claude" { print $1 }'); do
	$INNER kill-window -t "$w" || exit 1
done
wait_for '[ "$(windows)" -eq 1 ]' "the started conversations did not close"

# An Issue offers close and its column's states; a PR also approve and merge.
cards "$(issue 3 "Add login")"
wait_for 'screen | grep -q "Add login"' "the Issue card is not shown"
keys l
wait_for 'right | grep -q "Add login"' "the Issue card is not selected"
keys m
wait_for 'screen | grep -q "クローズ"' "the Issue does not offer close"
screen | grep -q "#3 Add login" || fail "the dialog does not name the card"
screen | grep -q "実装中" || fail "the Issue does not offer its column's states"
screen | grep -Eq "マージ|Approve" && fail "the Issue offers PR actions"
keys Escape
wait_for '! dialog' "Escape did not close the dialog"

cards "$(pr 7 "Linked pr" review "")"
wait_for 'screen | grep -q "Linked pr"' "the PR card is not shown"
keys l
wait_for 'right | grep -q "Linked pr"' "the PR card is not selected"
keys m
wait_for 'screen | grep -q "Approve"' "the PR does not offer approve"
screen | grep -q "マージ" || fail "the PR does not offer merge"
screen | grep -q "GitHub に任せる" && fail "the PR still has GitHub に任せる"
# From the new conversation row: shell, Approve, マージ.
keys j j j Enter
wait_for '! dialog' "Enter on マージ did not close the dialog"
wait_for 'grep -q "\"merge\"" "$DIR/requests" && grep -q "\"number\":7" "$DIR/requests"' \
	"Enter on マージ did not merge the PR"

# The board can change under the dialog: the chosen row still acts on the card
# it was opened on.
cards "$(pr 7 "Linked pr" review ""),$(pr 8 "Other pr" review "")"
wait_for 'screen | grep -q "Other pr"' "the second PR is not shown"
wait_for 'right | grep -q "Linked pr"' "the first PR is not selected"
keys m
wait_for 'screen | grep -q "#7 Linked pr"' "m does not open on the first PR"
: >"$DIR/requests"
# A conversation of PR 8 starts working, which moves PR 8 above PR 7.
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec sleep 100") || exit 1
$INNER set -w -t "$W" @card_kind pr || exit 1
$INNER set -w -t "$W" @card_id 8 || exit 1
$INNER set -w -t "$W" @ai_state working || exit 1
wait_for 'screen | grep -o "│#[78] " | head -1 | grep -q "#8"' \
	"PR 8 did not move above PR 7"
keys j j j Enter
wait_for 'grep "\"action\"" "$DIR/requests" | grep -q "\"number\":7"' \
	"the choice did not act on the card the dialog was opened on"
grep -q '"number":8' "$DIR/requests" && fail "the choice acted on the card that took its place"

# A menu taller than the window scrolls. A click on its bottom border is not a
# row: it must not choose a row that the window does not show.
$INNER set -g mouse on || exit 1
$INNER set -g @menu-hit none || exit 1
H=$($INNER display -p -t proj '#{window_height}')
[ -n "$H" ] || fail "the window has no height"
set --
i=0
while [ "$i" -lt 30 ]; do
	set -- "$@" "item-$i" "" "set -g @menu-hit $i"
	i=$((i + 1))
done
$INNER display-menu -M -t proj -x 1 -y "$H" "$@" || exit 1
sleep 0.3
screen | grep -q "item-0" || fail "the long menu is not shown"
screen | grep -q "item-29" && fail "the long menu is not scrolled"
seq=$(printf '\033[<0;2;%sM\033[<0;2;%sm' "$H" "$H")
$OUTER send-keys -t outer -l "$seq" || exit 1
sleep 0.3
[ "$($INNER show -gv @menu-hit)" = none ] ||
	fail "a click on the bottom border chose a hidden row"

exit 0
