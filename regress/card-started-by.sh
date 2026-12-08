#!/bin/sh

# A board card shows who started its newest conversation (#55): "by Muse" from
# session start --by, AMUX_BY when --by is not given, "by #N" from an agent in
# card N's window, the MCP client's name, and "by schedule:NAME" from a
# schedule. amux-todo keeps it with the conversation, so the card still shows
# it after amux restarts. A conversation started on the board shows nothing.
# A PR card shows who started its linked Issue's conversation, as m lists it,
# and of two conversations recorded in the same second the later one counts.
# The home shows it on the cards it gathers too. A name that does not fit
# after the state starts the next row, and wraps when the column is narrower
# still. A name gets the colour settings.json gives it, or else one for its
# kind (an agent, a card, a schedule, the CLI), never the colour of 作業中.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
SHELL=/bin/sh
export PATH TERM LC_ALL SHELL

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
PATH=$(dirname "$TEST_AMUX_TODO"):$PATH
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja","card_icons":"none","started_by_colors":{"Grok Bot":"medium sea green"}}\n' \
    >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lstartedby -f/dev/null"
OUTER="$TEST_TMUX -Lstartedby-outer -f/dev/null"
FAKE_PID=

# A stand-in for Claude Code: it records its arguments and who amux says
# started it, by its own pid.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
printf '%s' "\${AMUX_STARTED_BY-}" >"$HOME/by-\$\$"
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
	echo "--- windows ---" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@conversation} #{@started_by}' >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$AMUX kill-server 2>/dev/null
	[ -n "$FAKE_PID" ] && kill "$FAKE_PID" 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

wait_for()
{
	i=0
	while [ "$i" -lt 100 ]; do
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

todo_running()
{
	[ -S "$SOCKET" ] && amux-todo list 1 >/dev/null 2>&1
}

json()
{
	python3 -c 'import json,sys; print(json.load(sys.stdin)[sys.argv[1]])' "$1"
}

todo_id()
{
	$AMUX todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"] if t["title"] == sys.argv[1]][0])
' "$1"
}

# A card's rows within its column, from one capture: the row above its title,
# the title, and the rows under it (two, or $2).
card_rows()
{
	screen | python3 -c '
import re, sys, unicodedata
def width(s):
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in s)
def cut(s, start, end):
    out, col = "", 0
    for c in s:
        if start <= col < end:
            out += c
        col += width(c)
    return out
lines = sys.stdin.read().split("\n")
title = re.compile("(?<=[ │])" + re.escape(sys.argv[1]) + "(?=[ │])")
for i, line in enumerate(lines):
    m = title.search(line)
    if not m:
        continue
    start = width(line[:line.rfind("│", 0, m.start()) + 1])
    right = line.find("│", m.end())
    end = width(line[:right]) if right != -1 else start + 1000
    for j in range(i - 1, i + 1 + int(sys.argv[2])):
        print(cut(lines[j], start, end) if 0 <= j < len(lines) else "")
    break
' "$1" "${2:-2}"
}

# The rows under a card's title: its state and who started it.
card_status()
{
	card_rows "$1" | tail -2
}

shows_by()
{
	card_status "$1" | grep -q "by $2"
}

# The foreground colour, as SGR parameters, that TEXT is drawn in after "by "
# on the board, or after the start of the row for "作業中".
colour_of()
{
	$OUTER capture-pane -ept outer | python3 -c '
import re, sys
text = sys.argv[1]
sgr = r"(?:\x1b\[[0-9;]*m)*"
pat = re.compile((r"by " + sgr if text != "作業中" else "") + re.escape(text))
for line in sys.stdin:
    m = pat.search(line)
    if not m:
        continue
    fg = "39"
    for params in re.findall(r"\x1b\[([0-9;]*)m", line[:m.end() - len(text)]):
        parts = params.split(";") if params else ["0"]
        i = 0
        while i < len(parts):
            p = parts[i]
            if p in ("38", "48") and i + 1 < len(parts):
                n = 5 if parts[i + 1] == "2" else 3
                if p == "38":
                    fg = ";".join(parts[i:i + n])
                i += n
                continue
            if p in ("0", "39"):
                fg = "39"
            elif p.isdigit() and (30 <= int(p) <= 37 or 90 <= int(p) <= 97):
                fg = p
            i += 1
    print(fg)
    break
' "$1"
}

# Claude Code's UserPromptSubmit hook, run in the conversation's window: it
# records the conversation with amux-todo.
prompt_hook()
{
	w=$1
	pid=$($AMUX display -p -t "$w" '#{pane_pid}')
	wait_for '[ -f "$HOME/by-$pid" ]' "Claude Code did not start in $w"
	printf '{"session_id":"%s","prompt":"%s"}' \
	    "$($AMUX display -p -t "$w" '#{@conversation}')" "$2" |
	    AMUX_STARTED_BY=$(cat "$HOME/by-$pid") \
	    amux-todo conversation-title 1 todo \
	    "$($AMUX display -p -t "$w" '#{@card_id}')" claude ||
		fail "recording the conversation in $w failed"
}

# The same hook run by a conversation that has no window here: record KIND
# NUMBER SESSION_ID STARTED_BY.
record()
{
	printf '{"session_id":"%s","prompt":"p"}' "$3" |
	    AMUX_STARTED_BY=$4 amux-todo conversation-title 1 "$1" "$2" claude ||
		fail "recording conversation $3 failed"
}

cards()
{
	printf '{"event":"cards","project":"1","banner":null,"cards":[%s]}\n' \
	    "$1" >"$DIR/event.json.new"
	mv "$DIR/event.json.new" "$DIR/event.json"
}

# The board's colours come through as they are: RGB in a 256 colour terminal.
attach()
{
	$OUTER kill-server 2>/dev/null
	$AMUX set -as terminal-features ',tmux-256color:RGB' || exit 1
	$OUTER new-session -d -s outer -x 170 -y 40 \
	    "TERM=tmux-256color $AMUX attach -t proj" || exit 1
	$OUTER set -g status off || exit 1
	wait_for 'screen | grep -q "TODO .*実装"' "the board is not shown"
}

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path, event = sys.argv[1:3]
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
cards '{"number":10,"kind":"issue","title":"issue-ten","column":"implementation","issues":[],"pending":null,"failed":null}'
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" &
FAKE_PID=$!
wait_for '[ -S "$AMUX_GITHUB_SOCKET" ]' "the GitHub stand-in did not start"

$AMUX new-session -d -s main -x 170 -y 40 "exec sleep 100" || exit 1
$AMUX set -g status-interval 0 || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
for t in muse grok child mcp board late tie other long; do
	amux-todo add 1 "task-$t" >/dev/null || fail "adding task-$t failed"
done
wait_for '$AMUX todo list --json | grep -q task-tie' "the todos did not arrive"
MUSE=$(todo_id task-muse)
attach

# A conversation recorded by a window elsewhere shows on its card as soon as
# amux-todo has it, on a board where nothing else is moving.
record todo "$(todo_id task-late)" 00000000-0000-4000-8000-0000000000c1 Muse
wait_for 'shows_by task-late Muse' \
    "the card does not show who started a conversation amux-todo just recorded"

MW=$(printf 'muse task\n' | $AMUX session start --project proj \
    --about "todo:$MUSE" --by Muse --message-stdin --json | json id) ||
	fail "session start --by Muse failed"
wait_for 'shows_by task-muse Muse' \
    "the card started with --by Muse does not show by Muse"

GW=$(printf 'grok task\n' | AMUX_BY="Grok Bot" $AMUX session start \
    --project proj --about "todo:$(todo_id task-grok)" --message-stdin \
    --json | json id) || fail "session start with AMUX_BY failed"
wait_for 'shows_by task-grok "Grok Bot"' \
    "the card started with AMUX_BY=Grok Bot does not show by Grok Bot"
OW=$(printf 'override\n' | AMUX_BY="Grok Bot" $AMUX session start \
    --project proj --about "todo:$(todo_id task-grok)" --by Muse \
    --message-stdin --json | json id) ||
	fail "session start --by with AMUX_BY failed"
wait_for 'shows_by task-grok Muse' "--by does not win over AMUX_BY"
$AMUX kill-window -t "$OW" || exit 1
wait_for 'shows_by task-grok "Grok Bot"' \
    "closing the newest conversation did not show who started the one before"

SOCK=$($AMUX display -p '#{socket_path}')
CW=$(printf 'child task\n' | env AMUX="$SOCK,1,0" \
    AMUX_PANE=$($AMUX display -p -t "$MW" '#{pane_id}') \
    $AMUX session start --project proj --about "todo:$(todo_id task-child)" \
    --message-stdin --json | json id) ||
	fail "session start from a card's window failed"
wait_for "shows_by task-child '#$MUSE'" \
    "a conversation started from card $MUSE's window does not show by #$MUSE"

# A pane of another amux server is no card here, even if a pane here has its
# id.
printf 'other task\n' | env AMUX="$SOCK-elsewhere,1,0" \
    AMUX_PANE=$($AMUX display -p -t "$MW" '#{pane_id}') \
    $AMUX session start --project proj --about "todo:$(todo_id task-other)" \
    --message-stdin >/dev/null ||
	fail "session start from another server's window failed"
wait_for 'shows_by task-other CLI' \
    "a conversation started from another amux server's window names a card here"

cat >"$DIR/mcp.in" <<EOF
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test-client","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"session_start","arguments":{"project":"proj","about":"todo:$(todo_id task-mcp)","message":"mcp task"}}}
EOF
env -u AMUX -u TMUX -u AMUX_PANE $AMUX mcp <"$DIR/mcp.in" >"$DIR/mcp.out" ||
	fail "amux mcp failed"
wait_for 'shows_by task-mcp test-client' \
    "a conversation started over MCP does not show the client's name: $(cat "$DIR/mcp.out")"

printf 'cli task\n' | $AMUX session start --project proj \
    --about "todo:$(todo_id task-board)" --message-stdin >/dev/null ||
	fail "session start without a name failed"
wait_for 'shows_by task-board CLI' "a conversation started from the CLI does not show by CLI"

# "作業中 by Claude Duet Review Bot" is wider than the column: the name goes on
# the next row whole.
printf 'long task\n' | $AMUX session start --project proj \
    --about "todo:$(todo_id task-long)" --by "Claude Duet Review Bot" \
    --message-stdin >/dev/null || fail "session start with a long name failed"
wait_for 'shows_by task-long "Claude Duet Review Bot"' \
    "a name too long for the state's row is cut at the column's edge"
# A name that fits stays on the state's row; one that does not starts the next.
card_rows task-muse | sed -n 3p | grep -q "作業中 by Muse" ||
	fail "a name that fits is not on the state's row"
card_rows task-long | sed -n 3p | grep -q " by " &&
	fail "a name too long for the state's row is still on it"
card_rows task-long | sed -n 4p | grep -q "^ *by Claude Duet Review Bot" ||
	fail "a name too long for the state's row does not start the next row"

WORKING=$(colour_of 作業中)
[ -n "$WORKING" ] || fail "no 作業中 on the board"
AGENT=$(colour_of Muse)
[ "$AGENT" != "$WORKING" ] || fail "an agent's name is the colour of 作業中: $AGENT"
[ "$(colour_of test-client)" = "$AGENT" ] ||
	fail "two agents' names are not the same colour: $AGENT, $(colour_of test-client)"
[ "$(colour_of 'Grok Bot')" = "38;2;60;179;113" ] ||
	fail "Grok Bot is not in the colour settings.json gives it: $(colour_of 'Grok Bot')"
CARD=$(colour_of "#$MUSE")
[ "$CARD" != "$WORKING" ] && [ "$CARD" != "$AGENT" ] ||
	fail "a card's number is not a colour of its own: $CARD"
# The default theme's purple, pink and dim text.
[ "$AGENT" = "38;2;210;168;255" ] || fail "an agent's name is not purple: $AGENT"
[ "$CARD" = "38;2;247;120;186" ] || fail "a card's number is not pink: $CARD"
[ "$(colour_of CLI)" = "38;2;125;133;144" ] ||
	fail "CLI is not dim: $(colour_of CLI)"

# In a column too narrow for the name on a row of its own, the name wraps over
# the rows under the state and every letter of it shows.
$OUTER resize-window -t outer -x 80 -y 60 || exit 1
wait_for '[ "$($AMUX list-clients -F "#{client_width}")" = 80 ]' \
    "the board did not narrow"
long_name_shown()
{
	card_rows task-long 8 | tail -8 | tr -d ' \n' |
	    grep -q "作業中byClaudeDuetReviewBot"
}
wait_for long_name_shown "a name too long for the column is cut at its edge"
$OUTER resize-window -t outer -x 170 -y 40 || exit 1
wait_for 'card_rows task-long | sed -n 4p | grep -q "by Claude Duet Review Bot"' \
    "the board did not widen again"

[ "$(cat "$HOME/by-$($AMUX display -p -t "$MW" '#{pane_pid}')")" = Muse ] ||
	fail "Claude Code was not told who started it"
prompt_hook "$MW" "muse task"
prompt_hook "$GW" "grok task"

# The home gathers a replied conversation's card, with who started it.
$AMUX set -w -t "$MW" @ai_state replied || fail "set @ai_state failed"
$OUTER send-keys -t outer '[' || exit 1
wait_for '[ "$($AMUX list-clients -F "#{client_session}")" = home ]' \
    "the home is not shown"
# On the home a card has its project's name above its title.
home_shows_by()
{
	rows=$(card_rows "$1")
	printf '%s\n' "$rows" | head -1 | grep -q "^proj" &&
	    printf '%s\n' "$rows" | tail -2 | grep -q "by $2"
}
wait_for 'home_shows_by task-muse Muse' \
    "the home card does not show who started its conversation"
attach

# Two conversations recorded in the same second: the later one is the newest,
# whatever their ids.
python3 -c 'import time; time.sleep(1 - time.time() % 1)'
record todo "$(todo_id task-tie)" 00000000-0000-4000-8000-0000000000d1 "Grok Bot"
record todo "$(todo_id task-tie)" ffffffff-ffff-4fff-bfff-ffffffffffd2 Muse
wait_for 'shows_by task-tie Muse' \
    "of two conversations recorded in the same second, the card shows the earlier"

# A PR takes over its linked Issue's conversations: with no window open, its
# card still shows who started the Issue's.
record issue 10 00000000-0000-4000-8000-0000000000e1 Muse
cards '{"number":20,"kind":"pr","title":"pr-twenty","column":"review","issues":[10],"pending":null,"failed":null}'
wait_for 'screen | grep -q pr-twenty' "the PR is not on the board"
wait_for 'shows_by pr-twenty Muse' \
    "the PR card does not show who started its linked Issue's conversation"

sleep 2
# The outer server shares amux-todo too; it goes first. The new server is
# started from a conversation Muse started, so its environment names Muse.
$OUTER kill-server
$AMUX kill-server
wait_for '! todo_running' "amux-todo did not stop with the amux server"
AMUX_STARTED_BY=Muse $AMUX new-session -d -s main -x 170 -y 40 \
    "exec sleep 100" || exit 1
$AMUX set -g status-interval 0 || exit 1
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session after the restart"
attach
wait_for 'shows_by task-muse Muse' "the card forgot by Muse after amux restarted"
wait_for 'shows_by task-grok "Grok Bot"' \
    "the card forgot by Grok Bot after amux restarted"
wait_for 'shows_by task-tie Muse' \
    "after amux restarted, the card shows the earlier of two conversations recorded in the same second"
wait_for 'shows_by pr-twenty Muse' \
    "the PR card forgot who started its linked Issue's conversation after amux restarted"

# The conversations amux opens again on its own name no one, even though the
# server's environment names Muse.
RW=$($AMUX list-windows -t proj -F '#{@card_id} #{window_id}' |
    awk -v id="$(todo_id task-board)" '$1 == id { print $2 }' | tail -1)
[ -n "$RW" ] || fail "the CLI's conversation did not open again"
RP=$($AMUX display -p -t "$RW" '#{pane_pid}')
wait_for '[ -f "$HOME/by-$RP" ]' "Claude Code did not start again"
[ -z "$(cat "$HOME/by-$RP")" ] ||
	fail "a conversation amux opened on its own was told $(cat "$HOME/by-$RP") started it"

# A conversation started on the board later is the card's newest: it names no
# one, so the card shows no one, even before its first prompt is recorded.
sleep 1
BW=$($AMUX new-window -d -P -F '#{window_id}' -t proj "exec cat") ||
	fail "opening a window failed"
$AMUX set -w -t "$BW" @card_kind todo \; set -w -t "$BW" @card_id "$MUSE" \; \
    set -w -t "$BW" @card_project 1 \; set -w -t "$BW" @card_agent claude \; \
    set -w -t "$BW" @conversation 00000000-0000-4000-8000-0000000000b1 ||
	fail "making the window a card's conversation failed"
wait_for '! card_status task-muse | grep -q " by "' \
    "the card shows who started an older conversation before the new one is recorded"
printf '{"session_id":"00000000-0000-4000-8000-0000000000b1","prompt":"board task"}' |
    amux-todo conversation-title 1 todo "$MUSE" claude ||
	fail "recording a board conversation failed"
wait_for '! card_status task-muse | grep -q " by "' \
    "the card still shows who started an older conversation"

cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "nightly", "projects": ["proj"],
  "trigger": {"every": "2s"}, "prompt": "p-nightly"}
]}
EOF
$AMUX reload-settings 2>/dev/null
wait_for '$AMUX list-windows -t proj -F "#{@started_by}" | grep -qx schedule:nightly' \
    "a schedule's conversation does not say by schedule:nightly"
wait_for '[ -n "$(colour_of schedule:)" ]' "the board does not show by schedule:nightly"
SCHEDULE=$(colour_of schedule:)
for c in "$WORKING" "$AGENT" "$CARD" "38;2;125;133;144"; do
	[ "$SCHEDULE" != "$c" ] ||
		fail "a schedule's name is not a colour of its own: $SCHEDULE"
done

exit 0
