#!/bin/sh

# Issue #86: amux starts on the home, the "0 ホーム" tab at the left end of the
# project row, every time it starts. The home has the same columns as a
# project's board: TODO, 実装, レビュー and 承認済み. Each gathers the cards of
# that column of every project whose conversation is waiting (確認待ち) or
# replied (返答済み), not working and not done; TODO also holds the TODOs of no
# project, mixed in. A gathered card is drawn as on its project's board, with
# its marks and states, under a line with the project name. The right
# side shows the selected card's conversation and Enter goes into it. [ and ]
# go round the home and the projects.
# A TODO of no project is made with a on the home or with "amux todo add"
# without --project, and m moves it into a project with its conversation.
# A fake amux-github stands in for the real one.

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
PATH=$DIR/bin:$TODO_BIN:$PATH
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET PATH
mkdir -p "$HOME/.config/amux" "$HOME/Code/alpha" "$HOME/Code/beta" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
INNER="$TEST_TMUX -Lhome-inner -f/dev/null"
SOCKET=$DIR/amux-$(id -u)/todo.sock
OUTER="$TEST_TMUX -Lhome-outer -f/dev/null"
FAKE_PID=

# A stand-in for Claude Code: says where it runs and keeps what it is typed.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
echo "claude in \$(basename "\$PWD")"
stty -echo
exec cat >>"$HOME/claude-input"
EOF
chmod +x "$DIR/bin/claude"

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	echo "--- sessions ---" >&2
	$INNER list-sessions -F '#{session_name} #{@project_id} #{@home}' >&2
	$INNER list-windows -a -F '#{session_name} #{window_id} #{@card_kind} #{@card_id} #{@ai_state}' >&2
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

screen()
{
	$OUTER capture-pane -pt outer
}

keys()
{
	$OUTER send-keys -t outer "$@" || exit 1
	sleep 0.2
}

client_session()
{
	$INNER list-clients -F '#{client_session}'
}

# The home column (0 to 3) TEXT is drawn in, or "none": the column whose
# heading starts at or left of it, on the board left of the right side.
column_of()
{
	screen >"$DIR/screen"
	python3 - "$DIR/screen" "$1" <<'EOF'
import sys, unicodedata
def width(s):
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in s)
def xs(line, needle):
    out, i = [], line.find(needle)
    while i >= 0:
        out.append(width(line[:i]))
        i = line.find(needle, i + 1)
    return out
lines = open(sys.argv[1], encoding="utf-8").read().split("\n")
names = ["TODO", "実装", "レビュー", "承認済み"]
heads = [i for i, l in enumerate(lines) if all(n in l for n in names)]
if not heads:
    print("none")
    sys.exit()
h = lines[heads[0]]
starts = [xs(h, n)[0] for n in names]
end = starts[3] + (starts[1] - starts[0])
for i, l in enumerate(lines):
    if i <= heads[0]:
        continue
    for x in xs(l, sys.argv[2]):
        if starts[0] <= x < end:
            print(max(c for c, s in enumerate(starts) if s <= x))
            sys.exit()
print("none")
EOF
}

in_column()
{
	wait_for "[ \"\$(column_of '$1')\" = $2 ]" "$1 is not in home column $2"
}

not_on_home()
{
	wait_for "[ \"\$(column_of '$1')\" = none ]" "$1 is still on the home"
}

card_window()
{
	$INNER list-windows -t "$1" -F '#{window_id} #{@card_kind} #{@card_id}' |
		awk -v k="$2" -v i="$3" '$2 == k && $3 == i { print $1; exit }'
}

newest_window()
{
	$INNER list-windows -t "$1" -F '#{window_id} #{@card_kind} #{@card_id}' |
		awk -v k="$2" -v i="$3" '$2 == k && $3 == i { w = $1 } END { print w }'
}

ai()
{
	$INNER set -w -t "$1" @ai_state "$2" || fail "set @ai_state $2 failed"
}

todos()
{
	amux-todo list "$1" | python3 -c '
import json, sys
print("\n".join(t["title"] for t in json.load(sys.stdin)["todos"]))'
}

cat >"$DIR/event.json" <<'EOF'
{"event":"cards","project":"1","banner":null,"cards":[{"number":3,"kind":"issue","title":"Add login","column":"implementation","issues":[],"pending":null,"failed":null,"state":"todo"},{"number":10,"kind":"pr","title":"Fix crash","column":"review","issues":[],"pending":null,"failed":null,"state":"review_waiting"},{"number":11,"kind":"pr","title":"Ship it","column":"approved","issues":[],"pending":null,"failed":null,"state":"merge_waiting"}]}
EOF
cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
path, event, requests = sys.argv[1:4]
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                f.write(open(event, "rb").read().replace(b"\n", b"") + b"\n")
            else:
                with open(requests, "ab") as r:
                    r.write(line)
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
: >"$DIR/requests"
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/event.json" \
	"$DIR/requests" &
FAKE_PID=$!
wait_for '[ -S "$AMUX_GITHUB_SOCKET" ]' "the fake amux-github did not start"

$INNER new-session -d -s setup "exec sleep 1000" || exit 1
$INNER set -g status-interval 0 || exit 1
for r in alpha beta; do
	$INNER project add "$HOME/Code/$r" || fail "project add $r failed"
	wait_for "$INNER has-session -t $r 2>/dev/null" "no $r session"
done
amux-todo add 1 "fix login" >/dev/null || fail "add fix login failed"
amux-todo add 1 "idle todo" >/dev/null || fail "add idle todo failed"
for about in todo:1 issue:3 pr:10 pr:11; do
	echo hi | $INNER session start --project alpha --about $about \
		--message-stdin >/dev/null || fail "session start $about failed"
done
wait_for '[ -n "$(card_window alpha pr 11)" ]' "no conversation for pr 11"
TODO1=$(card_window alpha todo 1)
ISSUE3=$(card_window alpha issue 3)
PR10=$(card_window alpha pr 10)
PR11=$(card_window alpha pr 11)

# Plain amux opens the home and closes the session it made to start.
$OUTER new-session -d -s outer -x 200 -y 40 "$INNER new-session" || exit 1
$OUTER set -g status off || exit 1
wait_for '[ "$(client_session)" = home ]' "amux did not start on the home"
[ "$($INNER display -p -t home '#{@home}')" = 1 ] || fail "home has no @home"
wait_for '[ "$($INNER list-sessions -F x | wc -l)" -eq 4 ]' \
	"the session plain amux made was not closed"
wait_for 'screen | grep -q " 0 ホーム .* 1 alpha .* 2 beta "' \
	"the project row does not start with 0 ホーム"
wait_for 'screen | grep -q "承認済み"' "no home columns"
screen | grep -q " home " || fail "the status line does not say home"
screen | grep -q "プロジェクトなし" && fail "the home has its own TODO column"

# Only waiting and replied conversations come home, in the column they have
# on their project's board, drawn as there under the project name.
not_on_home "fix login"
not_on_home "Add login"
ai "$TODO1" waiting
in_column "fix login" 0
in_column "?確認待ち" 0
in_column "alpha" 0
ai "$ISSUE3" replied
in_column "Add login" 1
in_column "$(printf '\357\220\233')3" 1
in_column "✓返答済み" 1
ai "$PR10" waiting
in_column "Fix crash" 2
in_column "$(printf '\357\220\207')10" 2
in_column "レビュー待ち" 2
ai "$PR11" waiting
in_column "Ship it" 3
in_column "マージ待ち" 3
not_on_home "idle todo"
ai "$TODO1" working
not_on_home "fix login"
ai "$TODO1" replied
in_column "fix login" 0
# A done TODO leaves the home. Its conversation waits for an answer, so it
# stays open and the TODO comes back when it is no longer done.
ai "$TODO1" waiting
amux-todo set 1 done >/dev/null || fail "set done failed"
not_on_home "fix login"
amux-todo set 1 todo >/dev/null || fail "set todo failed"
in_column "fix login" 0

# An action on a gathered PR goes to the PR's project, not to the home.
keys l l
keys m
wait_for 'screen | grep -q "Approve"' "m on alpha #10 does not offer approve"
keys j j j Enter
wait_for 'grep -q "\"approve\"" "$DIR/requests"' "Approve was not sent"
grep '"approve"' "$DIR/requests" | grep -q '"project":"1","number":10,' ||
	fail "Approve did not go to alpha #10: $(cat "$DIR/requests")"
keys h h

# The right side shows the selected card's conversation; Enter goes into it.
wait_for 'screen | grep -q "claude in alpha"' \
	"the right side does not show the TODO's conversation"

# A conversation linked into the home still reports to its project: the
# card leaves the home when it starts working and comes back when it waits.
ai "home:$TODO1" working
not_on_home "fix login"
ai "$TODO1" waiting
in_column "fix login" 0
wait_for 'screen | grep -q "claude in alpha"' \
	"the right side does not show the TODO's conversation again"
keys Enter
wait_for 'screen | grep -q " shell "' "Enter did not go into the conversation"
[ "$($INNER display -p -t home '#{@card_kind} #{@card_id}')" = "todo 1" ] ||
	fail "Enter went into another window"
keys -l ping
keys Enter
wait_for 'grep -qx ping "$HOME/claude-input" 2>/dev/null' \
	"the keys did not reach the conversation"
keys C-]
wait_for 'screen | grep -q " home "' "C-] did not come back to the home"
keys l
wait_for '[ -n "$(card_window home issue 3)" ]' \
	"the right side does not show the selected Issue's conversation"
[ -z "$(card_window home todo 1)" ] ||
	fail "the home kept the conversation of a card not selected"
[ -n "$(card_window alpha todo 1)" ] ||
	fail "the conversation left its project"
keys h

# A new conversation on a replied card is not replied yet: the card leaves
# the home until the new conversation waits or replies.
keys "]"
wait_for '[ "$(client_session)" = alpha ]' "] did not go to alpha"
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m did not open the dialog"
keys Enter
wait_for '[ "$(newest_window alpha todo 1)" != "$TODO1" ]' \
	"no new conversation for fix login"
keys C-]
keys "["
wait_for '[ "$(client_session)" = home ]' "[ did not go to the home"
not_on_home "fix login"
ai "$(newest_window alpha todo 1)" replied
in_column "fix login" 0

# Two terminals on the home showing different cards settle down.
$OUTER new-session -d -s outer2 -x 200 -y 40 "$INNER attach -t home" ||
	exit 1
wait_for '[ "$($INNER list-clients -t home | wc -l)" -eq 2 ]' \
	"no second client on the home"
keys l
$OUTER send-keys -t outer2 l l l || exit 1
sleep 0.3
$INNER set-hook -g window-unlinked "run-shell -b 'echo x >>$DIR/unlinked'" ||
	exit 1
sleep 0.5
before=$(cat "$DIR/unlinked" 2>/dev/null | wc -l)
sleep 0.5
after=$(cat "$DIR/unlinked" 2>/dev/null | wc -l)
[ "$before" -eq "$after" ] ||
	fail "two clients on the home keep linking and unlinking ($before, $after)"
$INNER set-hook -gu window-unlinked || exit 1
$OUTER send-keys -t outer2 q || exit 1
wait_for '[ "$($INNER list-clients | wc -l)" -eq 1 ]' \
	"the second client did not detach"
keys h
keys h

# [ and ] go round the home and the projects.
keys "]"
wait_for '[ "$(client_session)" = alpha ]' "] did not go to alpha"
keys "]"
wait_for '[ "$(client_session)" = beta ]' "] did not go to beta"
keys "]"
wait_for '[ "$(client_session)" = home ]' "] did not come round to the home"
keys "["
wait_for '[ "$(client_session)" = beta ]' "[ did not go round to beta"
keys "]"
wait_for '[ "$(client_session)" = home ]' "] did not go to the home"

# A TODO of no project: a on the home and amux todo add without --project.
keys a
wait_for 'screen | grep -q "Title:"' "a did not ask for a title"
keys -l "buy milk"
keys Enter
in_column "buy milk" 0
wait_for 'todos 0 | grep -qx "buy milk"' "buy milk has a project"
$INNER todo add "call mom" >/dev/null || fail "todo add failed"
in_column "call mom" 0
wait_for 'todos 0 | grep -qx "call mom"' "call mom has a project"
$INNER todo add "for alpha" --project alpha >/dev/null ||
	fail "todo add --project failed"
wait_for 'todos 1 | grep -qx "for alpha"' "for alpha is not in alpha"
not_on_home "for alpha"
$INNER todo add "" >/dev/null 2>&1 && fail "todo add took an empty title"
$INNER todo list --json | python3 -c '
import json, sys
items = [t for t in json.load(sys.stdin)["items"] if t["title"] == "call mom"]
sys.exit(0 if len(items) == 1 and items[0]["project"] is None else 1)' ||
	fail "todo list does not show call mom with no project"
CALL=$(amux-todo list 0 | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["todos"]
       if t["title"] == "call mom"][0])')
$INNER todo show "$CALL" --json | grep -q '"title":"call mom"' ||
	fail "todo show does not show a TODO of no project"

# Its conversation runs on the home; m moves it and its conversation.
# The TODO column has fix login, then call mom and buy milk.
MILK=$(amux-todo list 0 | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["todos"]
       if t["title"] == "buy milk"][0])')
keys k k k
keys j j
keys Enter
wait_for '[ -n "$(card_window home todo $MILK)" ]' \
	"Enter did not open buy milk's conversation on the home"
wait_for 'screen | grep -q "claude in home"' \
	"buy milk's conversation does not run in the home folder"
MILKW=$(card_window home todo $MILK)
$INNER session list --json | python3 -c '
import json, sys
items = [i for i in json.load(sys.stdin)["items"] if i["id"] == sys.argv[1]]
sys.exit(0 if len(items) == 1 and items[0]["project"] is None else 1)' \
	"$MILKW" || fail "session list does not show buy milk's conversation"
# Its AI starting work makes it 作業中, as on a project's board.
ai "$MILKW" working
wait_for 'amux-todo list 0 |
    grep -q "\"title\":\"buy milk\",\"status\":\"doing\""' \
	"the AI working did not make buy milk 作業中"
keys C-]
keys m
wait_for 'screen | grep -q "プロジェクトへ移す"' \
	"m on a TODO of no project does not offer to move it"
keys j
keys j
keys j
keys Enter
not_on_home "buy milk"
wait_for 'todos 1 | grep -qx "buy milk"' "buy milk did not move to alpha"
todos 0 | grep -qx "buy milk" && fail "buy milk stayed without a project"
wait_for '[ -n "$(card_window alpha todo $MILK)" ]' \
	"buy milk's conversation did not move to alpha"

# A move made elsewhere (another amux, a script) takes the conversation too.
keys k k k
keys j
keys Enter
wait_for '[ -n "$(card_window home todo $CALL)" ]' \
	"Enter did not open call mom's conversation on the home"
keys C-]
python3 -c '
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall((json.dumps({"op": "set_project", "id": int(sys.argv[2]),
                       "project_id": 2}) + "\n").encode())
sys.exit(0 if json.loads(s.makefile().readline())["ok"] else 1)' \
	"$SOCKET" "$CALL" || fail "set_project failed"
wait_for '[ -n "$(card_window beta todo $CALL)" ]' \
	"call mom's conversation did not follow it to beta"

# A on the home adds a 指示待ち TODO of no project and opens its conversation
# on the home.
keys A
wait_for 'todos 0 | grep -qx "指示待ち"' \
	"A on the home did not add 指示待ち with no project"
QUICK=$(amux-todo list 0 | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["todos"]
       if t["title"] == "指示待ち"][0])')
wait_for '[ "$($INNER display -p -t home "#{@card_kind} #{@card_id}")" = "todo $QUICK" ]' \
	"A on the home did not open the conversation of 指示待ち"
wait_for 'screen | grep -q "claude in home"' \
	"the conversation of 指示待ち does not run in the home folder"
keys C-]
sleep 0.3
[ "$($INNER display -p -t home '#{@card_kind} #{@card_id}')" = "todo $QUICK" ] ||
	fail "after A the cursor is not on 指示待ち"

# With snippets, Enter on a gathered card with a conversation goes into it,
# and the menu's snippet starts a new conversation in the card's project.
printf '{"language": "ja", "snippets": ["スニペットを送る"]}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
keys k k k
in_column "fix login" 0
keys Enter
wait_for 'screen | grep -q " shell "' \
	"Enter with snippets did not go into fix login's conversation"
screen | grep -q "会話を開く" &&
	fail "Enter with snippets still offers the dialog on the home"
keys -l ping2
keys Enter
wait_for 'grep -qx ping2 "$HOME/claude-input" 2>/dev/null' \
	"the keys did not reach fix login's conversation"
keys C-]
wait_for 'screen | grep -q " home "' "C-] did not come back to the home"
OLD=$(newest_window alpha todo 1)
keys m
wait_for 'screen | grep -q "スニペットを送る"' \
	"the action menu does not offer the snippet on the home"
keys Down Enter
wait_for '[ "$(newest_window alpha todo 1)" != "$OLD" ]' \
	"the snippet from the menu did not start a new conversation"
[ -n "$(card_window alpha todo 1)" ] ||
	fail "the new conversation is not in alpha"
printf '{"language": "ja"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"

# A gathered card's title wraps onto as many lines as card_title_lines says.
amux-todo add 1 "a long title that goes on past the column WRAPPED" \
	>/dev/null || fail "add the long title failed"
LONG=$(amux-todo list 1 | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["todos"]
       if t["title"].startswith("a long title")][0])')
echo hi | $INNER session start --project alpha --about todo:$LONG \
	--message-stdin >/dev/null || fail "session start todo:$LONG failed"
wait_for '[ -n "$(card_window alpha todo $LONG)" ]' "no conversation for the long title"
ai "$(card_window alpha todo $LONG)" waiting
in_column "a long title" 0
[ "$(column_of WRAPPED)" = none ] || fail "one title line showed WRAPPED"
printf '{"language": "ja", "card_title_lines": 2}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
in_column WRAPPED 0
printf '{"language": "ja"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"

# Starting again opens the home again.
keys q
wait_for '[ -z "$(client_session)" ]' "q did not detach"
$OUTER kill-server
$OUTER new-session -d -s outer -x 200 -y 40 "$INNER new-session" || exit 1
wait_for '[ "$(client_session)" = home ]' \
	"starting amux again did not open the home"
wait_for '[ "$($INNER list-sessions -F x | wc -l)" -eq 4 ]' \
	"starting amux again left a session"

# Closing a project closes the conversation the home was showing, also when
# no client is on the home.
keys k k k
wait_for 'screen | grep -q "claude in alpha"' \
	"the right side does not show fix login's conversation"
keys "]"
wait_for '[ "$(client_session)" = alpha ]' "] did not go to alpha"
keys "]"
wait_for '[ "$(client_session)" = beta ]' "] did not go to beta"
$INNER kill-session -t alpha || exit 1
wait_for '[ -z "$(card_window home todo 1)$(card_window home todo $LONG)" ]' \
	"the home kept a conversation of a closed project"

exit 0
