#!/bin/sh

# A 完了 TODO leaves the board todo_done_hours after it was done (6 by
# default), even when nothing else changes, and only the newest
# todo_done_limit 完了 TODOs of a project stay on it. Both can be changed on the
# settings screen's 表示 rows, and the board follows at once.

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
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$CONF/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
DB=$HOME/.local/state/amux/todo.db
INNER="$TEST_TMUX -Ldone-hide-inner -f/dev/null"
OUTER="$TEST_TMUX -Ldone-hide-outer -f/dev/null"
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

# The board, without the right side.
board()
{
	screen | sed 's/│[^│]*$//'
}

shown()
{
	board | grep -q "$1"
}

# A value from a JSON file, by a Python expression on j.
jq_()
{
	python3 -c 'import json, sys; j = json.load(open(sys.argv[1])); print(eval(sys.argv[2]))' "$1" "$2"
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

# amux-todo makes its tables; the TODOs done hours ago are put in after it.
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
TODO_PID=
rm -f "$SOCKET"
python3 - "$DB" "$PROJ" <<'EOF' || exit 1
import sqlite3, sys, time
db, proj = sys.argv[1:3]
now = int(time.time())
c = sqlite3.connect(db)
c.execute("INSERT INTO projects (id, name, dir) VALUES (1, 'proj', ?)", (proj,))
for id, title, status, at in [
        (1, "agedtask", "done", now - 7 * 3600),
        (2, "freshtask", "done", now - 3600),
        (3, "soontask", "done", now - 6 * 3600 + 15),
        (4, "opentask", "todo", now)]:
    c.execute("INSERT INTO todos (id, project_id, title, status, created_at,"
              " updated_at) VALUES (?, 1, ?, ?, ?, ?)",
              (id, title, status, at - 60, at))
c.commit()
EOF

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 40 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 40 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'shown opentask' "the board does not show the TODOs"

# By default a TODO done 6 hours ago or more is not on the board.
shown freshtask || fail "a TODO done an hour ago is not on the board"
shown soontask || fail "a TODO done under 6 hours ago is not on the board"
shown agedtask && fail "a TODO done 7 hours ago is still on the board"

# A TODO leaves the board when it reaches 6 hours, without any other change.
i=0
while shown soontask; do
	[ "$i" -lt 250 ] ||
		fail "a TODO did not leave the board at 6 hours after it was done"
	sleep 0.1
	i=$((i + 1))
done
shown freshtask || fail "freshtask left the board with soontask"

# The settings screen shows both values and changes them in place: the board
# follows at once and settings.json keeps them.
keys ,
wait_for 'screen | grep -q "ショートカットキー"' ", does not open the settings screen"
screen | grep "完了を隠すまで" | grep -q "6時間" ||
	fail "表示 does not show the hours row at 6時間"
screen | grep "完了を出す数" | grep -q "10件" ||
	fail "表示 does not show the limit row at 10件"
keys l j j j j j Enter
wait_for 'screen | grep "完了を隠すまで" | grep -q "12時間"' \
	"Enter does not move the hours to 12時間"
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"todo_done_hours\")")" = 12 ]' \
	"the hours are not saved to settings.json"
keys j Enter
wait_for 'screen | grep "完了を出す数" | grep -q "20件"' \
	"Enter does not move the limit to 20件"
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"todo_done_limit\")")" = 20 ]' \
	"the limit is not saved to settings.json"
keys Escape
wait_for 'shown agedtask' "a TODO done 7 hours ago is not back with 12時間"
shown soontask || fail "soontask is not back with 12時間"

# Only the newest todo_done_limit 完了 TODOs stay, the oldest done going first,
# and reload-settings applies a new limit at once. A TODO column scrolled down
# comes back up when the hidden TODOs leave room.
add_done()
{
	id=$($TEST_AMUX_TODO add 1 "$1" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
	$TEST_AMUX_TODO set "$id" done >/dev/null || fail "set $1 done failed"
}
printf '{"language": "ja", "todo_done_hours": 12, "todo_done_limit": 0}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
for n in $(seq -w 1 20); do
	add_done "bulk$n"
done
wait_for 'shown bulk20' "the new 完了 TODOs are not on the board"
keys j j j j j j j j j j j j j j j j j j j j j j j j j j j j j j
wait_for '! shown opentask' "j did not scroll the TODO column down"
printf '{"language": "ja", "todo_done_hours": 12, "todo_done_limit": 2}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for '! shown freshtask' \
	"reload-settings did not hide the 完了 TODOs over the limit of 2"
wait_for 'shown opentask' \
	"the TODO column did not come back up when the hidden TODOs left room"
shown bulk20 && shown bulk19 ||
	fail "the two newest 完了 TODOs are not on the board"
shown bulk18 && fail "a third 完了 TODO is on the board with a limit of 2"

exit 0
