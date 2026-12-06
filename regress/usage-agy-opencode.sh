#!/bin/sh

# The Antigravity CLI (ag) and OpenCode Go (oc) usage is at the right end of
# the bottom status line after Codex and Claude Code, in the same form: each
# window's used share and the time to its reset. OpenCode Go has a month
# window too. A failed read has the name in the error colour.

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
mkdir -p "$HOME/.config/amux/themes" "$HOME/proj" "$DIR/bin" \
    "$HOME/.local/share/opencode"
cat >"$HOME/.config/amux/themes/t.json" <<'EOF'
{"colors": {"text_dim": "#808080", "attention": "#ffff00", "error": "#ff0000"}}
EOF
printf '{"language": "ja", "theme": "t"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lusage-ag-inner -f/dev/null"
OUTER="$TEST_TMUX -Lusage-ag-outer -f/dev/null"
TODO_PID=
FAKE_PID=
NOW=$(date +%s)

iso()
{
	python3 -c 'import sys, datetime as d; print(d.datetime.fromtimestamp(int(sys.argv[1]), d.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.000Z"))' "$1"
}

# Antigravity CLI: Gemini at 13% of the five hours with 2h30m left and 3% of
# the week with 6d12h left; the other group was never used. With
# $DIR/agy-fail it answers with an error.
cat >"$DIR/bin/agy" <<EOF
#!/bin/sh
if [ -e "$DIR/agy-fail" ]; then
	echo '{"status":"ERROR"}'
	exit 1
fi
cat <<'JSON'
{"status":"SUCCESS","command":{"name":"usage","data":{"groups":[
{"name":"Gemini Models","buckets":[
 {"window":"weekly","remaining_fraction":0.97,"reset_time":"$(iso $((NOW + 6 * 86400 + 43200)))"},
 {"window":"5h","remaining_fraction":0.87,"reset_time":"$(iso $((NOW + 2 * 3600 + 1800)))"}]},
{"name":"Claude and GPT models","buckets":[
 {"window":"weekly","remaining_fraction":1,"reset_time":"1970-01-01T00:00:00Z"},
 {"window":"5h","remaining_fraction":1,"reset_time":"1970-01-01T00:00:00Z"}]}]}}}
JSON
EOF
chmod +x "$DIR/bin/agy"

# OpenCode Go, logged in to OpenCode: 1% of the five hours with 4h30m left,
# 74% of the week with 1d12h left, 90% of the month with 13d12h left.
python3 - "$HOME/.local/share/opencode/opencode.db" <<'EOF'
import json, sqlite3, sys
db = sqlite3.connect(sys.argv[1])
db.execute("CREATE TABLE credential (id TEXT PRIMARY KEY, integration_id TEXT NOT NULL, label TEXT, value TEXT NOT NULL, connector_id TEXT, method_id TEXT, active INTEGER, time_created INTEGER, time_updated INTEGER)")
db.execute("INSERT INTO credential (id, integration_id, label, value, active) VALUES ('c1', 'opencode-go', 'Personal', ?, 1)",
    (json.dumps({"type": "api", "key": "sk_go"}),))
db.commit()
EOF
cat >"$DIR/bin/curl" <<EOF
#!/bin/sh
cat >/dev/null
printf '%s' '{"usage":{"rolling":{"status":"ok","percent":1,"resetsAt":"$(iso $((NOW + 4 * 3600 + 1800)))"},"weekly":{"status":"ok","percent":74,"resetsAt":"$(iso $((NOW + 86400 + 43200)))"},"monthly":{"status":"ok","percent":90,"resetsAt":"$(iso $((NOW + 13 * 86400 + 43200)))"}}}'
printf '\n200'
EOF
chmod +x "$DIR/bin/curl"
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
	while [ "$i" -lt 200 ]; do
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

last_line()
{
	screen | tail -1
}

# The foreground colour of the first character of a text on the bottom line.
fg_of()
{
	$OUTER capture-pane -ept outer | tail -1 | python3 -c '
import re, sys
line, text = sys.stdin.read(), sys.argv[1]
cells, fg = [], "default"
for part in re.split(r"(\x1b\[[0-9;]*m)", line):
    m = re.fullmatch(r"\x1b\[([0-9;]*)m", part)
    if not m:
        cells += [(ch, fg) for ch in part]
        continue
    p = [int(x) if x else 0 for x in m.group(1).split(";")]
    i = 0
    while i < len(p):
        if p[i] in (0, 39):
            fg = "default"
        elif p[i] == 38 and i + 1 < len(p):
            n = 4 if p[i + 1] == 2 else 2
            fg = ";".join(map(str, p[i + 2:i + 1 + n]))
            i += n
        elif p[i] in (48,) and i + 1 < len(p):
            i += 4 if p[i + 1] == 2 else 2
        i += 1
plain = "".join(c for c, _ in cells)
i = plain.rfind(text)
print(cells[i][1] if i >= 0 else "missing")
' "$1"
}

cat >"$DIR/fake-github.py" <<'EOF'
import socket, sys, threading
srv = socket.socket(socket.AF_UNIX)
srv.bind(sys.argv[1])
srv.listen()
def serve(conn):
    for line in conn.makefile("rb"):
        if b'"subscribe"' not in line:
            conn.sendall(b'{"ok":true}\n')
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF

python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

FULL='ag 5h:13% 2h 7d:3% 6d · oc 5h:1% 4h 7d:74% 1d 30d:90% 13d'
wait_for 'last_line | grep -q "  $FULL\$"' \
	"the usage is not at the right end: $(last_line)"
[ "$(fg_of 'ag 5h')" = "128;128;128" ] || fail "ag is not in the dim text colour"
[ "$(fg_of '30d:90%')" = "255;255;0" ] ||
	fail "90% of the month is not in the attention colour"

# A failed read keeps the last values and has the name in the error colour.
touch "$DIR/agy-fail"
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for 'last_line | grep -q "  ag · oc 5h:1% 4h"' \
	"the failed Antigravity CLI is not shown: $(last_line)"
[ "$(fg_of 'ag ·')" = "255;0;0" ] || fail "the failed ag is not in the error colour"

exit 0
