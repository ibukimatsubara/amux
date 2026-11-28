#!/bin/sh

# , on the board turns the left side into the settings screen: categories on
# the left, the selected category's rows on the right. j and k pick a
# category, l and Enter go into its rows, h comes back and Escape goes back to
# the board. Enter on a row changes the value in place and saves it at once,
# without reload-settings.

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
INNER="$TEST_TMUX -Lsettings-inner -f/dev/null"
OUTER="$TEST_TMUX -Lsettings-outer -f/dev/null"
TODO_PID=
FAKE_PID=

cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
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

# The projects the first schedule runs in, joined with commas.
schedule_projects()
{
	jq_ "$CONF/schedules.json" '",".join(j["schedules"][0]["projects"])'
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

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading
srv = socket.socket(socket.AF_UNIX)
srv.bind(sys.argv[1])
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                f.write(b'{"event":"cards","project":"1","banner":null,"cards":[]}\n')
            else:
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

# Settings the screen must keep when it saves: another key and an unknown key.
printf '{"language": "ja", "keys": {"add": "A"}, "extra": 1}\n' >"$CONF/settings.json"
printf '{"colors": {"selection_bg": "#ff0000"}}\n' >"$CONF/themes/dark.json"
printf '{"colors": {"selection_bg": "#00ff00"}}\n' >"$CONF/themes/mine.json"
# A prompt with a newline, quotes and a backslash must survive the save.
cat >"$CONF/schedules.json" <<'EOF'
{
  "schedules": [
    {
      "name": "夜の点検",
      "enabled": false,
      "projects": ["other"],
      "trigger": {"daily": "08:00"},
      "prompt": "一行目\n\"引用\" と \\ を含む"
    }
  ]
}
EOF
PROMPT=$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["prompt"]')

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
$INNER project add "$HOME/proj2" || fail "project add proj2 failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
wait_for '$INNER has-session -t proj2 2>/dev/null' "no proj2 session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"
PROJ2_ID=$(projects | awk '$2 == "proj2" { print $1 }')
[ -n "$PROJ2_ID" ] || fail "proj2 is not registered"
WIDTH=$($INNER display -p -t proj '#{pane_width}')

# , opens the settings screen on the first category, 表示.
keys ,
wait_for 'screen | grep -q "ショートカットキー"' ", does not open the settings screen"
board && fail "the board is still shown with the settings screen"
for c in 表示 プロジェクト スケジュール スニペット; do
	screen | grep -q "$c" || fail "the settings screen has no category $c"
done
screen | grep -q "テーマ" || fail "表示 does not show the theme row"
screen | grep -q "TODO 欄の幅" || fail "表示 does not show the TODO width row"

# j and k on the left switch what the right shows, wrapping around.
keys j
wait_for 'screen | grep -q "proj2"' "プロジェクト does not list the projects"
screen | grep -q "テーマ" && fail "the theme row is still shown on プロジェクト"
keys j
wait_for 'screen | grep -q "夜の点検"' "スケジュール does not list the schedules"
screen | grep "夜の点検" | grep -q "OFF" || fail "the schedule does not show OFF"
screen | grep -Eq "OFF +夜の点検" || fail "OFF is not at the start of the schedule row"
screen | grep "夜の点検" | grep -q "08:00" || fail "the schedule does not show its trigger"
keys j
wait_for '! screen | grep -q "夜の点検"' "j on スケジュール does not move to スニペット"
keys j
wait_for 'screen | grep "設定を開く" | grep -q ","' "ショートカットキー does not list , for the settings screen"
keys j
wait_for 'screen | grep -q "テーマ"' "j on the last category does not wrap to 表示"
keys k
wait_for 'screen | grep -q "設定を開く"' "k on the first category does not wrap to ショートカットキー"
keys j

# The theme row starts at the default github-dark; Enter moves to the next
# built-in theme and uses it at once.
screen | grep "テーマ" | grep -q "github-dark" || fail "the theme row does not show github-dark"
keys l Enter
wait_for 'screen | grep "テーマ" | grep -q "tokyo-night"' "Enter does not change the theme to tokyo-night"
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"theme\")")" = tokyo-night ]' \
	"the theme is not saved to settings.json"
wait_for 'esc | grep -q "48;2;40;52;87"' "tokyo-night is not used without reload-settings"
# After the built-in themes come terminal, then the theme files.
for t in catppuccin-mocha nord gruvbox-dark dracula charcoal solarized-dark \
    rose-pine kanagawa terminal dark; do
	keys Enter
	wait_for "screen | grep テーマ | grep -q '$t'" "Enter does not move on to $t"
done
wait_for 'esc | grep -q "48;2;255;0;0"' "the dark theme file is not used without reload-settings"

# Enter on the width row moves to the next width and resizes the board at once.
keys j Enter
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"todo_width_percent\")")" = 75 ]' \
	"the TODO width is not saved as 75"
screen | grep "TODO 欄の幅" | grep -q "75" || fail "the width row does not show 75"
wait_for '[ "$($INNER display -p -t proj "#{pane_width}")" -lt "$WIDTH" ]' \
	"the agent pane did not get narrower"
[ "$(jq_ "$CONF/settings.json" 'j["keys"]["add"]')" = A ] ||
	fail "saving dropped the other keys"
[ "$(jq_ "$CONF/settings.json" 'j["extra"]')" = 1 ] ||
	fail "saving dropped an unknown setting"

# A settings.json that is not valid JSON is refused, not overwritten.
printf 'not json\n' >"$CONF/settings.json"
keys Enter
wait_for 'screen | grep -q "not valid JSON"' \
	"a broken settings.json does not say why it was not saved"
[ "$(cat "$CONF/settings.json")" = "not json" ] ||
	fail "saving over a broken settings.json changed it"

# J moves a project down; the project row and amux-todo follow.
keys h j l
wait_for 'tabs | grep -q "proj .*proj2"' "the project row is not in the first order"
keys J
wait_for 'tabs | grep -q "proj2 .*proj "' "J did not move proj after proj2 on the project row"
wait_for '[ "$(projects | awk "{ print \$2 }" | tr "\n" " ")" = "proj2 proj " ]' \
	"the new order is not saved to amux-todo"
keys K
wait_for 'tabs | grep -q "proj .*proj2"' "K did not move proj back up"
keys J

# d asks first; y takes the project off the row and closes its session.
keys k d
wait_for 'screen | grep -q "外す"' "d does not ask before taking the project off"
$INNER has-session -t proj2 2>/dev/null || fail "proj2 closed before the answer"
keys y
wait_for '! $INNER has-session -t proj2 2>/dev/null' "y did not close proj2's session"
wait_for '! tabs | grep -q "proj2"' "proj2 is still on the project row"
projects | grep -q "proj2" && fail "proj2 is still registered in amux-todo"

# Enter on a schedule turns it on and keeps the rest of the file.
keys h j l Enter
wait_for 'screen | grep "夜の点検" | grep -q "ON"' "Enter does not show the schedule ON"
screen | grep -Eq "ON +夜の点検" || fail "ON is not at the start of the schedule row"
wait_for '[ "$(jq_ "$CONF/schedules.json" "j[\"schedules\"][0][\"enabled\"]")" = True ]' \
	"the schedule is not saved as enabled"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["prompt"]')" = "$PROMPT" ] ||
	fail "saving changed the schedule's prompt"

# The row under the schedule is this session's project, proj: OFF while proj
# is not in projects. Enter adds proj, Enter again takes it out; a project
# name that is not registered stays, and so does the schedule's own ON.
screen | grep -Eq "OFF +proj( |$)" ||
	fail "the schedule has no OFF row for this session's project"
keys j Enter
wait_for 'screen | grep -Eq "ON +proj( |$)"' "Enter does not show the schedule ON for proj"
wait_for '[ "$(schedule_projects)" = other,proj ]' \
	"proj is not saved to the schedule's projects"
screen | grep -Eq "ON +夜の点検" || fail "turning proj on turned the schedule off"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["enabled"]')" = True ] ||
	fail "turning proj on changed the schedule's enabled"
[ "$(jq_ "$CONF/schedules.json" 'j["schedules"][0]["prompt"]')" = "$PROMPT" ] ||
	fail "saving proj changed the schedule's prompt"
keys Enter
wait_for 'screen | grep -Eq "OFF +proj( |$)"' "Enter again does not show the schedule OFF for proj"
wait_for '[ "$(schedule_projects)" = other ]' \
	"proj is not taken out of the schedule's projects"

# Escape goes back to the board.
keys Escape
wait_for 'board' "Escape does not go back to the board"

# Adding the folder again brings the project back with the same id.
$INNER project add "$HOME/proj2" || fail "project add proj2 again failed"
wait_for '$INNER has-session -t proj2 2>/dev/null' "proj2 did not come back"
[ "$(projects | awk '$2 == "proj2" { print $1 }')" = "$PROJ2_ID" ] ||
	fail "proj2 came back with another id"

exit 0
