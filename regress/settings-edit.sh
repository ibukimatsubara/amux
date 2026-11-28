#!/bin/sh

# The settings screen picks the default agent (#58) and creates and edits
# schedules (#52): on 表示, Enter on 既定のエージェント moves to the next agent
# and saves it; on スケジュール, e edits the selected schedule and a adds one,
# each in $EDITOR, saved to schedules.json when the editor exits. An editor
# that changes nothing or fails saves nothing, and an edit that loading would
# discard is not saved and says why.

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
CONF=$HOME/.config/amux
mkdir -p "$CONF/themes" "$HOME/proj" "$HOME/proj2" "$DIR/bin"
printf '{"language":"ja"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lsedit-inner -f/dev/null"
OUTER="$TEST_TMUX -Lsedit-outer -f/dev/null"
TODO_PID=
FAKE_PID=

# Stand-ins for the agents, each recording that it started.
for a in claude codex; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
touch "$HOME/$a-started"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
	chmod +x "$DIR/bin/$a"
done
# An editor for one schedule: the existing one gets a new prompt, a new one a
# name and a prompt.
cat >"$DIR/bin/edit-normal" <<'EOF'
#!/bin/sh
exec python3 -c '
import json, sys
path = sys.argv[1]
s = json.load(open(path))
if s.get("name") == "夜の点検":
    s["prompt"] = "edited"
else:
    s["name"] = "added"
    s["prompt"] = "new"
json.dump(s, open(path, "w"), ensure_ascii=False)
' "$1"
EOF
chmod +x "$DIR/bin/edit-normal"
cp "$DIR/bin/edit-normal" "$DIR/bin/edit-schedule"
# An editor that closes without changing the file.
cat >"$DIR/bin/edit-unchanged" <<'EOF'
#!/bin/sh
touch "$HOME/editor-ran"
EOF
chmod +x "$DIR/bin/edit-unchanged"
# An editor that changes the file and then fails.
cat >"$DIR/bin/edit-fail" <<'EOF'
#!/bin/sh
python3 -c '
import json, sys
path = sys.argv[1]
s = json.load(open(path))
s["prompt"] = "failed"
json.dump(s, open(path, "w"), ensure_ascii=False)
' "$1"
touch "$HOME/editor-ran"
exit 1
EOF
chmod +x "$DIR/bin/edit-fail"
# An editor that removes the prompt loading needs.
cat >"$DIR/bin/edit-no-prompt" <<'EOF'
#!/bin/sh
python3 -c '
import json, sys
path = sys.argv[1]
s = json.load(open(path))
s.pop("prompt", None)
json.dump(s, open(path, "w"), ensure_ascii=False)
' "$1"
touch "$HOME/editor-ran"
EOF
chmod +x "$DIR/bin/edit-no-prompt"
# An editor that waits for a line typed into it and uses it as the prompt.
cat >"$DIR/bin/edit-typed" <<'EOF'
#!/bin/sh
IFS= read -r line
python3 -c '
import json, sys
path = sys.argv[1]
s = json.load(open(path))
s["prompt"] = sys.argv[2]
json.dump(s, open(path, "w"), ensure_ascii=False)
' "$1" "$line"
EOF
chmod +x "$DIR/bin/edit-typed"
# An editor for the prompt alone: it keeps what it was given and writes a new
# prompt as plain text, ending in a newline as editors do.
cat >"$DIR/bin/edit-prompt" <<'EOF'
#!/bin/sh
cp "$1" "$HOME/prompt-seen"
printf '直した\n二行目\n' >"$1"
EOF
chmod +x "$DIR/bin/edit-prompt"
EDITOR=$DIR/bin/edit-schedule
export EDITOR
PATH=$DIR/bin:$PATH
export PATH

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

use_editor()
{
	cp "$DIR/bin/$1" "$DIR/bin/edit-schedule" || exit 1
}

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

esc()
{
	$OUTER capture-pane -ept outer
}

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
}

# A value from a JSON file, by a Python expression on j.
jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
}

# The projects amux-todo keeps, in order, as "id name" lines.
projects()
{
	python3 - "$SOCKET" <<'EOF'
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
f = s.makefile("rwb", buffering=0)
f.write(b'{"op":"list_projects"}\n')
for p in json.loads(f.readline())["projects"]:
    if not p.get("archived"):
        print(p["id"], p["name"])
EOF
}

# The project row: the line with the numbered tabs.
tabs()
{
	screen | grep " proj " | head -1
}


cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [{"name": "夜の点検", "projects": [],
  "trigger": {"daily": "08:00"}, "prompt": "x"}]}
EOF

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"

# 表示 has the default agent, Claude Code until settings.json names another.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' "表示 has no default agent row"
screen | grep "既定のエージェント" | grep -q "Claude Code" ||
	fail "the default agent is not Claude Code"
keys l j j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"agent\")")" = codex ]' \
	"Enter on the default agent did not save codex"
wait_for 'screen | grep "既定のエージェント" | grep -q "Codex"' \
	"the default agent row does not show Codex"

# The board's Enter now opens Codex, without reload-settings.
keys Escape
wait_for 'board' "Escape does not go back to the board"
keys Enter
wait_for '[ -f "$HOME/codex-started" ]' "Enter does not open the new default agent"
[ -f "$HOME/claude-started" ] && fail "Enter opened Claude Code"
keys C-]
wait_for 'board' "C-] does not go back to the board"

# The operation dialog starts a new conversation with the default agent only:
# no row per agent (#58).
keys m
wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the operation dialog"
screen | grep -v "新しい会話を始める" | grep -q "で始める" &&
	fail "the dialog still has a row per agent"
# P on the dialog opens the project picker, as on the board.
keys P
wait_for 'screen | grep -q "プロジェクトを開く"' "P on the dialog does not open the project picker"
keys Escape
wait_for '! screen | grep -q "プロジェクトを開く"' "Escape does not close the project picker"

# スケジュール: e edits the selected schedule in $EDITOR.
keys ,
wait_for 'screen | grep -q "既定のエージェント"' ", does not open the settings screen again"
keys j j
wait_for 'screen | grep -q "夜の点検"' "スケジュール does not list the schedule"
keys l e
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"prompt\"]")" = edited ]' \
	"e did not save the edited schedule"
[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"name\"]")" = 夜の点検 ] ||
	fail "editing changed the schedule's name"

# a adds a schedule from $EDITOR, listed at once.
keys a
wait_for '[ "$(jq_ "$CONF/schedules.json" "len(j[\"schedules\"])")" = 2 ]' \
	"a did not add a schedule"
[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][1][\"name\"]")" = added ] ||
	fail "the added schedule is not the one from the editor"
wait_for 'screen | grep -q "added"' "the added schedule is not listed"

# a with an editor that changes nothing adds nothing.
use_editor edit-unchanged
rm -f "$HOME/editor-ran"
keys a
wait_for '[ -f "$HOME/editor-ran" ]' "the unchanged editor did not run"
sleep 0.2
[ "$(jq_ "$CONF/schedules.json" "len(j[\"schedules\"])")" = 2 ] ||
	fail "a added a schedule the editor did not change"

# The keys go to the editor while it is open, not to the settings screen.
use_editor edit-typed
keys e
sleep 0.5
keys -l "typed-prompt"
keys Enter
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"prompt\"]")" = typed-prompt ]' \
	"keys typed into the editor did not reach it"

# An editor that fails saves nothing, even after changing the file.
BEFORE=$(cat "$CONF/schedules.json")
use_editor edit-fail
rm -f "$HOME/editor-ran"
keys e
wait_for 'screen | grep -q "the editor failed"' \
	"a failed editor did not show a reason"
[ "$(cat "$CONF/schedules.json")" = "$BEFORE" ] ||
	fail "a failed editor saved its changes"
path=$(screen | grep -o '/tmp/amux-schedule\.[A-Za-z0-9]*' | tail -1)
[ -n "$path" ] && [ -f "$path" ] ||
	fail "the failed editor's edit has no temporary file"
rm -f "$path"

# An edit loading would discard (no prompt) is not saved; the reason and the
# kept temporary file are shown.
use_editor edit-no-prompt
rm -f "$HOME/editor-ran"
keys e
wait_for 'screen | grep -q "no prompt"' \
	"an edit with no prompt did not show a reason"
[ "$(cat "$CONF/schedules.json")" = "$BEFORE" ] ||
	fail "an edit with no prompt was saved"
path=$(screen | grep -o '/tmp/amux-schedule\.[A-Za-z0-9]*' | tail -1)
[ -n "$path" ] && [ -f "$path" ] ||
	fail "the edit that was not saved has no temporary file"
rm -f "$path"

# With no schedules, a on the left category still adds one.
cat >"$CONF/schedules.json" <<'EOF'
{"schedules": []}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_for '! screen | grep -q "夜の点検"' "the empty schedules.json is not shown"
use_editor edit-normal
keys h a
wait_for '[ "$(jq_ "$CONF/schedules.json" "len(j[\"schedules\"])")" = 1 ]' \
	"a did not add a schedule when there were none"
[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"name\"]")" = added ] ||
	fail "the schedule added from an empty file is not the one from the editor"


# Each schedule is one block, a line apart from the next, and shows its prompt
# on a 依頼文 row with newlines as ⏎. Enter on 依頼文 opens the prompt alone
# in $EDITOR and saves what it leaves as the new prompt (#142).
cat >"$CONF/schedules.json" <<'EOF'
{"schedules": [
 {"name": "夜の点検", "projects": [], "trigger": {"daily": "08:00"},
  "prompt": "一行目\n二行目"},
 {"name": "朝の点検", "projects": [], "trigger": {"daily": "07:00"},
  "prompt": "y"}
]}
EOF
$INNER reload-settings || fail "reload-settings failed"
wait_for 'screen | grep -q "朝の点検"' "the two schedules are not shown"
screen | grep "依頼文" | grep -q "一行目⏎二行目" ||
	fail "the 依頼文 row does not show the prompt with ⏎"
screen | awk '/夜の点検/ { a = 1 } a && /朝の点検/ { exit } a && /────/ { found = 1 }
    END { exit !found }' ||
	fail "no line between the two schedules"
use_editor edit-prompt
keys l j j j j j Enter
WANT=$(printf '直した\n二行目')
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"prompt\"]+\"|\"")" = "$WANT|" ]' \
	"Enter on 依頼文 did not save the edited prompt without the trailing newline"
[ "$(cat "$HOME/prompt-seen")" = "$(printf '一行目\n二行目')" ] ||
	fail "the editor was not given the prompt alone: $(cat "$HOME/prompt-seen")"
[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"name\"]")" = 夜の点検 ] ||
	fail "editing the prompt changed the schedule's name"
wait_for 'screen | grep "依頼文" | grep -q "直した⏎二行目"' \
	"the 依頼文 row does not show the new prompt"

# The line between the schedules is not a row: j from 依頼文 goes to the next
# schedule, so e edits 朝の点検.
use_editor edit-normal
keys j e
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][1][\"name\"]")" = added ]' \
	"j from 依頼文 did not move to the next schedule"

exit 0
