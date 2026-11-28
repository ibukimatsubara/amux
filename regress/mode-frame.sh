#!/bin/sh

# The part of the screen the keys go to is outlined in the accent colour: the
# selected column on the board, the agent pane after Enter. The status line at
# the bottom starts with a board or shell label and the keys of that mode.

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
mkdir -p "$HOME/.config/amux/themes" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
cat >"$HOME/.config/amux/themes/t.json" <<'EOF2'
{"colors": {"accent": "#00ff00", "separator": "#0000ff"}}
EOF2
printf '{"language": "ja", "theme": "t"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lmode-inner -f/dev/null"
OUTER="$TEST_TMUX -Lmode-outer -f/dev/null"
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

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'screen | grep -q "承認済み"' "the board is not shown"
ID=$($TEST_AMUX_TODO add 1 "fix the bug" | sed -n 's/.*"id":\([0-9]*\).*/\1/p')
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"

ACCENT="0;255;0"

cat >"$DIR/cells.py" <<'EOF2'
import re, sys
# On the first line matching argv[1], print the foreground colour of: the
# first character of a text ("text T"), the Nth vertical line ("bar N") or the
# Nth character ("char N"), counting from 1.
pattern, what, arg = sys.argv[1:4]
lines = sys.stdin.read().split("\n")
def plain(l):
    return re.sub(r"\x1b\[[0-9;]*m", "", l)
line = next((l for l in lines if re.search(pattern, plain(l))), "")
cells = []
fg = "default"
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
        elif p[i] in (38, 48) and i + 1 < len(p):
            n = 4 if p[i + 1] == 2 else 2
            if p[i] == 38:
                fg = ";".join(map(str, p[i + 2:i + 1 + n])) if n == 4 \
                    else "colour%d" % p[i + 2]
            i += n
        elif 30 <= p[i] <= 37 or 90 <= p[i] <= 97:
            fg = str(p[i])
        i += 1
text = "".join(c for c, _ in cells)
if what == "text":
    i = text.find(arg)
    print(cells[i][1] if i >= 0 else "missing")
elif what == "bar":
    bars = [f for c, f in cells if c == "│"]
    n = int(arg)
    print(bars[n - 1] if len(bars) >= n else "missing")
else:
    n = int(arg)
    print(cells[n - 1][1] if len(cells) >= n else "missing")
EOF2

esc()
{
	$OUTER capture-pane -ept outer
}

fg_of()
{
	esc | python3 "$DIR/cells.py" "$1" text "$2"
}

bar_fg()
{
	esc | python3 "$DIR/cells.py" "$1" bar "$2"
}

char_fg()
{
	esc | python3 "$DIR/cells.py" "$1" char "$2"
}

# The status line at the bottom of the screen.
last_line()
{
	screen | tail -1
}

# The screen columns of the characters $2 on the first line matching $1, and
# the last of them, as "0 16 32 ┐".
marks()
{
	screen | python3 -c '
import re, sys, unicodedata
pattern, chars = sys.argv[1:3]
line = next((l for l in sys.stdin.read().split("\n") if re.search(pattern, l)), "")
x, at, last = 0, [], "none"
for c in line:
    if c in chars:
        at.append(x)
        last = c
    x += 2 if unicodedata.east_asian_width(c) in "WF" else 1
print(*at, last)
' "$1" "$2"
}

HEAD='TODO.*承認済み'

# The board: the selected column is outlined and its heading is accented, the
# line to the agent pane is not, and a line runs down the left edge.
screen | grep -q "^│TODO" || fail "there is no line down the left edge"

# The lines over and under the board join the column lines and the line to
# the agent pane: no half-cell gap where they meet.
BARS=$(marks "$HEAD" '│' | sed 's/ │$//')
[ "$(marks '^[─┬]' '┬┐┼')" = "$BARS ┐" ] ||
	fail "the line over the board does not join the column lines: $(marks '^[─┬]' '┬┐┼') (bars at $BARS)"
[ "$(marks '^[─┴]' '┴┘┼')" = "$BARS ┘" ] ||
	fail "the line under the board does not join the column lines: $(marks '^[─┴]' '┴┘┼') (bars at $BARS)"
screen | grep -q '[┌└]' && fail "the board is boxed on the left"

# Under a GitHub banner the column lines start below the banner row, so the
# line over the board only joins the line to the agent pane.
printf '{"event":"cards","project":"1","banner":"GitHub に届きません","cards":[]}\n' \
    >"$DIR/event.json.new"
mv "$DIR/event.json.new" "$DIR/event.json"
wait_for 'screen | grep -q "GitHub に届きません"' "the banner is not shown"
[ "$(marks '^[─┬]' '┬┐┼')" = "${BARS##* } ┐" ] ||
	fail "the line over the banner has junctions that join nothing: $(marks '^[─┬]' '┬┐┼')"
cards ""
wait_for '! screen | grep -q "GitHub に届きません"' "the banner does not go away"

# The outline of the selected column is closed by the line under the board.
[ "$(char_fg '^┴' 1)" = "$ACCENT" ] ||
	fail "the line under the selected column is not accented"
[ "$(char_fg '^┴' 100)" = "$ACCENT" ] &&
	fail "the line under the other columns is accented"

[ "$(bar_fg "$HEAD" 1)" = "$ACCENT" ] ||
	fail "the left line of the selected column is not accented"
[ "$(fg_of "$HEAD" TODO)" = "$ACCENT" ] ||
	fail "the selected column heading is not accented"
[ "$(bar_fg "$HEAD" 2)" = "$ACCENT" ] ||
	fail "the right line of the selected column is not accented"
[ "$(bar_fg "$HEAD" 3)" = "$ACCENT" ] &&
	fail "a line away from the selected column is accented"
[ "$(fg_of "$HEAD" 実装)" = "$ACCENT" ] &&
	fail "a heading that is not selected is accented"
[ "$(bar_fg "$HEAD" 5)" = "$ACCENT" ] &&
	fail "the line to the agent pane is accented on the board"
[ "$(char_fg '^┬' 4)" = "$ACCENT" ] ||
	fail "the line over the selected column is not accented"

# The column lines run down to the bottom line, also under the last card.
EMPTY='^│ +│ +│ +│ +│'
screen | grep -Eq "$EMPTY" || fail "the column lines stop under the last card"
[ "$(bar_fg "$EMPTY" 1)" = "$ACCENT" ] ||
	fail "the outline stops under the last card"
[ "$(char_fg '^┬' 100)" = "$ACCENT" ] &&
	fail "the line over the other columns is accented"

# The status line starts with the board label and the keys of the board.
last_line | grep -q "^ *board .*Enter 会話.*m 操作.*a 追加.*\[ \] プロジェクト.*q 閉じる" ||
	fail "the status line has no board label and board keys: $(last_line)"

# The outline follows the selected column.
keys l
wait_for '[ "$(fg_of "$HEAD" 実装)" = "$ACCENT" ]' \
	"the outline does not move with l"
[ "$(fg_of "$HEAD" TODO)" = "$ACCENT" ] &&
	fail "the old column heading stays accented after l"
[ "$(bar_fg "$HEAD" 1)" = "$ACCENT" ] &&
	fail "the old column left line stays accented after l"
[ "$(bar_fg "$HEAD" 3)" = "$ACCENT" ] ||
	fail "the new column right line is not accented after l"

# The last column's right line is the line to the agent pane: it is part of
# the outline when that column is selected.
keys l l
wait_for '[ "$(fg_of "$HEAD" 承認済み)" = "$ACCENT" ]' \
	"the outline does not reach the last column"
[ "$(bar_fg "$HEAD" 5)" = "$ACCENT" ] ||
	fail "the last column has no right line in the outline"
keys h h h

# In the agent pane: the agent pane is outlined, the board is not.
keys Enter
wait_for 'last_line | grep -q "^ *shell .*Ctrl+\] 看板へ戻る"' \
	"the status line has no shell label and its key: $(last_line)"
last_line | grep -q "Enter 会話" && fail "the board keys are shown in the pane"
[ "$(bar_fg "$HEAD" 5)" = "$ACCENT" ] ||
	fail "the line to the agent pane is not accented in the pane"
[ "$(fg_of "$HEAD" TODO)" = "$ACCENT" ] &&
	fail "the column heading is accented in the pane"
[ "$(bar_fg "$HEAD" 1)" = "$ACCENT" ] &&
	fail "the column lines are accented in the pane"
[ "$(fg_of 'claude  fix the bug' 'claude')" = "$ACCENT" ] ||
	fail "the agent pane header is not accented in the pane"
[ "$(char_fg '^┬' 4)" = "$ACCENT" ] &&
	fail "the line over the columns is accented in the pane"

# The header line over the agent pane goes on from the line over the board.
[ "$(marks '^[─┬]' '┬┐┼')" = "$BARS ┬" ] ||
	fail "the line over the board does not join the agent pane header: $(marks '^[─┬]' '┬┐┼')"

# Back on the board, at once.
keys C-]
wait_for 'last_line | grep -q "^ *board "' "the board label does not come back"
[ "$(fg_of "$HEAD" TODO)" = "$ACCENT" ] ||
	fail "the column outline does not come back"
[ "$(bar_fg "$HEAD" 5)" = "$ACCENT" ] &&
	fail "the line to the agent pane stays accented on the board"

exit 0
