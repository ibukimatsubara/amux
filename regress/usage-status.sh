#!/bin/sh

# The subscription usage of Codex (cx) and Claude Code (cc) is at the right
# end of the bottom status line: each window's used share and the time to its
# reset, in the theme's attention colour from 80% and its error colour from
# 95%. A window whose reset has passed is not shown, a narrow screen drops the
# reset times, and a service whose read failed has its name in the error
# colour. Claude Code opened from a card gets amux's statusLine, which saves
# the rate limits Claude Code gives it.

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
XDG_DATA_HOME=$HOME/.local/share
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME XDG_DATA_HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux/themes" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
cat >"$HOME/.config/amux/themes/t.json" <<'EOF'
{"colors": {"text_dim": "#808080", "attention": "#ffff00", "error": "#ff0000"}}
EOF
printf '{"language": "ja", "theme": "t"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lusage-inner -f/dev/null"
OUTER="$TEST_TMUX -Lusage-outer -f/dev/null"
TODO_PID=
FAKE_PID=
NOW=$(date +%s)

# A stand-in for Claude Code that records its arguments, one per line.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
for a in "\$@"; do printf '%s\n' "\$a"; done >"$HOME/claude-args"
exec sleep 100
EOF
chmod +x "$DIR/bin/claude"

# A stand-in for `codex app-server`, signed in with ChatGPT: 7% of the five
# hours used with 3h30m left, 92% of the week with 3d12h left. With
# $DIR/codex-fail the usage request fails.
cat >"$DIR/bin/codex" <<EOF
#!/usr/bin/env python3
import json, os, sys
now = $NOW
for line in sys.stdin:
    msg = json.loads(line)
    if "id" not in msg:
        continue
    method = msg["method"]
    reply = {"result": {}}
    if method == "account/read":
        reply = {"result": {"account": {"type": "chatgpt"}}}
    elif method == "account/rateLimits/read":
        if os.path.exists("$DIR/codex-fail"):
            reply = {"error": {"code": -32603, "message": "down"}}
        else:
            reply = {"result": {"rateLimitsByLimitId": {"codex": {
                "limitId": "codex",
                "primary": {"usedPercent": 7, "windowDurationMins": 300,
                    "resetsAt": now + 3 * 3600 + 1800},
                "secondary": {"usedPercent": 92,
                    "windowDurationMins": 10080,
                    "resetsAt": now + 3 * 86400 + 43200}}}}}
    reply.update(id=msg["id"], jsonrpc="2.0")
    print(json.dumps(reply), flush=True)
EOF
chmod +x "$DIR/bin/codex"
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

# Claude Code ran amux's statusLine: the five hours reset an hour ago, 97% of
# the week is used with 2d12h left.
printf '{"workspace":{"project_dir":"%s"},"rate_limits":{"five_hour":{"used_percentage":50,"resets_at":%s},"seven_day":{"used_percentage":97,"resets_at":%s}}}' \
    "$PROJ" $((NOW - 3600)) $((NOW + 2 * 86400 + 43200)) |
    $TEST_AMUX_TODO statusline || exit 1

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
wait_for 'screen | grep -q "承認済み"' "the board is not shown"

FULL='cx 5h:7% 3h 7d:92% 3d · cc 7d:97% 2d'
wait_for 'last_line | grep -q "  $FULL\$"' \
	"the usage is not at the right end: $(last_line)"
last_line | grep -q "^ *board .*Enter 会話" ||
	fail "the board keys are gone from the left: $(last_line)"

DIM="128;128;128"
YELLOW="255;255;0"
RED="255;0;0"
[ "$(fg_of 'cx 5h')" = "$DIM" ] || fail "cx is not in the dim text colour"
[ "$(fg_of '5h:7%')" = "$DIM" ] || fail "7% is not in the dim text colour"
[ "$(fg_of '7d:92%')" = "$YELLOW" ] || fail "92% is not in the attention colour"
[ "$(fg_of '7d:97%')" = "$RED" ] || fail "97% is not in the error colour"
[ "$(fg_of '3d ·')" = "$DIM" ] || fail "the reset time is not in the dim text colour"

# Without room for everything, the reset times are left out.
$OUTER resize-window -t outer -x 100 || exit 1
wait_for 'last_line | grep -q "  cx 5h:7% 7d:92% · cc 7d:97%\$"' \
	"the narrow usage is not as expected: $(last_line)"
last_line | grep -q "^ *board " || fail "the board label is cut: $(last_line)"

# On a screen narrower than the keys and the usage, the keys are cut instead
# of the usage.
$OUTER resize-window -t outer -x 80 || exit 1
wait_for 'last_line | grep -q " cx 5h:7% 7d:92% · cc 7d:97%\$"' \
	"the usage is cut on 80 columns: $(last_line)"
last_line | grep -q "^ *board .*Enter 会話" || fail "the keys are not kept on the left: $(last_line)"
$OUTER resize-window -t outer -x 160 || exit 1
wait_for 'last_line | grep -q "  $FULL\$"' "the reset times do not come back"

# Claude Code opened from a card gets amux's statusLine.
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || exit 1
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"
$OUTER send-keys -t outer Enter || exit 1
wait_for '[ -s "$HOME/claude-args" ]' "claude did not start"
python3 -c '
import json, sys
args = open(sys.argv[1]).read().split("\n")
settings = json.loads(args[args.index("--settings") + 1])
line = settings["statusLine"]
assert line["type"] == "command", line
assert line["command"].split()[-1] == "statusline", line
assert "amux-todo" in line["command"], line
assert "hooks" in settings, settings
' "$HOME/claude-args" || fail "claude is not given the statusLine"
$OUTER send-keys -t outer C-] || exit 1

# A failed read: the name in the error colour, without values.
touch "$DIR/codex-fail"
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for 'last_line | grep -q "  cx · cc 7d:97% 2d\$"' \
	"the failed Codex is not shown: $(last_line)"
[ "$(fg_of 'cx ·')" = "$RED" ] || fail "the failed cx is not in the error colour"

exit 0
