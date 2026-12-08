#!/bin/sh

# The board looks like herdr: thin lines instead of boxes, numbered project
# tabs, background colours instead of reverse video and a header over the
# agent pane. Colours come from roles in a theme file chosen in settings.json;
# without one, or with a missing one, the built-in github-dark theme is used.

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
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Ltheme-inner -f/dev/null"
OUTER="$TEST_TMUX -Ltheme-outer -f/dev/null"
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

esc()
{
	$OUTER capture-pane -ept outer
}

# The board line of the screen, with its escapes, that has $1 (not the header
# over the agent pane, which has the card title too).
esc_line()
{
	esc | grep -F -- "$1" | grep -v claude | head -1
}

# Columns are split by thin vertical lines, not boxes.
heading=$(screen | grep "承認済み" | head -1)
[ "$(printf '%s' "$heading" | grep -o '│' | wc -l)" -ge 4 ] ||
	fail "the columns are not split by vertical lines: $heading"
screen | grep -q '[┌└]' && fail "the board still draws boxes"

# A line under the project row and one over the status line.
[ "$(screen | grep -c '^[┬┴]─\{20,\}')" -ge 2 ] ||
	fail "there are no lines under the project row and over the status line"

# The project row shows numbered tabs; the current one has a background and
# an underline, and no reverse video anywhere.
screen | grep -q " 1 proj " || fail "the project row has no numbered tab"
esc_line " 1 proj " | grep -Eq '\[([0-9]+;)*4(;[0-9]+)*m' || fail "the current project is not underlined"
esc | grep -q '\[[0-9;]*;7m\|\[7m\|\[7;' && fail "reverse video is still used"

# The selected card has a background colour on its line.
esc_line "fix the bug" | grep -Eq '\[([0-9;]*;)?(4[0-7]|10[0-7]|48;[25];[0-9;]+)m' ||
	fail "the selected card has no background colour"

# Without a theme in settings.json, the built-in github-dark is used: the
# selected card has its selection background (#1f2a3a).
esc_line "fix the bug" | grep -q "48;2;31;42;58" ||
	fail "the default theme is not github-dark"

# The selected column heading and card stay readable: no dim text in the
# colour of the selection background (in terminal both are colour8).
esc | grep -q "$(printf '\033')\[90m$(printf '\033')\[100m" &&
	fail "dim text is drawn on a background of the same colour"

# The agent pane has a header with the AI state mark, the agent and the title.
keys Enter
wait_for 'screen | grep -q "claude  fix the bug"' \
	"the agent pane has no header with the agent and the card title"
keys C-]
wait_for 'screen | grep -q "claude  fix the bug"' \
	"the header goes away when the keys go back to the board"

# A state's word has the state's colour, not only its mark (github-dark's ok
# is #3fb950).
W=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind}' | sed -n 's/ todo$//p' | head -1)
$INNER set -w -t "$W" @ai_state replied || fail "set @ai_state failed"
wait_for 'esc | grep -q "38;2;63;185;80m✓返答済み"' \
	"the word of the replied state does not have the ok colour"

# Every built-in theme can be chosen by name, and terminal uses the terminal's
# own colours.
for t in github-dark:31,42,58 tokyo-night:40,52,87 catppuccin-mocha:69,71,90 \
    nord:59,66,82 gruvbox-dark:80,73,69 dracula:68,71,90 charcoal:46,46,46 \
    solarized-dark:7,54,66 rose-pine:42,39,56 kanagawa:45,79,103; do
	name=${t%%:*}
	rgb=$(printf '%s' "${t#*:}" | sed 's/,/;/g')
	printf '{"language": "ja", "theme": "%s"}\n' "$name" >"$HOME/.config/amux/settings.json"
	$INNER reload-settings || fail "reload-settings failed"
	wait_for 'esc_line "fix the bug" | grep -q "48;2;$rgb"' \
		"the built-in theme $name is not used"
done
[ "$($INNER show-messages | grep -c "theme not")" -eq 0 ] ||
	fail "a built-in theme is reported as missing"
# A theme file with a built-in theme's name overrides only the roles it names.
mkdir -p "$HOME/.config/amux/themes"
printf '{"colors": {"selection_bg": "#00ff00"}}\n' >"$HOME/.config/amux/themes/nord.json"
printf '{"language": "ja", "theme": "nord"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for 'esc_line "fix the bug" | grep -q "48;2;0;255;0"' \
	"a theme file does not override the built-in theme of its name"
esc_line "fix the bug" | grep -q "38;2;236;239;244" ||
	fail "the roles a theme file leaves out do not keep the built-in theme's"
rm "$HOME/.config/amux/themes/nord.json"
printf '{"language": "ja", "theme": "terminal"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for '! esc_line "fix the bug" | grep -q "48;2;"' \
	"terminal still uses colours of its own"

# A theme file overrides only the roles it names, after reload-settings.
mkdir -p "$HOME/.config/amux/themes"
cat >"$HOME/.config/amux/themes/mine.json" <<'EOF'
{"colors": {"selection_bg": "#ff0000"}}
EOF
printf '{"language": "ja", "theme": "mine"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for 'esc_line "fix the bug" | grep -q "48;2;255;0;0"' \
	"the theme's selection_bg is not used after reload-settings"

# A theme that does not exist falls back to the default and says so once.
printf '{"language": "ja", "theme": "nothere"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for '! esc_line "fix the bug" | grep -q "48;2;255;0;0"' \
	"a missing theme does not fall back to the default"
[ "$($INNER show-messages | grep -c nothere)" -eq 1 ] ||
	fail "a missing theme is not reported once"

# The header row and the keys in the bottom row have no background of their
# own: the terminal shows through, as on the board.
nobg()
{
	! grep -q '\[\(.*;\)\{0,1\}\(4[0-7]\|10[0-7]\|48;\)'
}
# The header names the same version as amux -V, from configure.ac.
header="amux v$(sed -n 's/^AMUX_VERSION=//p' ../configure.ac)"
esc_line "$header" | grep -q . ||
	fail "the header row does not show $header"
esc_line "$header" | nobg ||
	fail "the header row has a background: $(esc_line "$header")"
esc_line "q 閉じる" | sed 's/.*board//' | nobg ||
	fail "the bottom row has a background: $(esc_line "q 閉じる")"

# The colours of the first character of $1 on the screen, as "fg bg" in the
# terms of the escapes ("default" for the terminal's own).
cell()
{
	esc | python3 -c '
import re, sys
for line in sys.stdin:
    fg = bg = "default"
    for part in re.split("(\x1b\\[[0-9;]*m)", line):
        if not part.startswith("\x1b["):
            if sys.argv[1] in part:
                print(fg, bg)
                sys.exit(0)
            continue
        p = part[2:-1].split(";")
        i = 0
        while i < len(p):
            n = int(p[i] or 0)
            if n in (38, 48):
                k = 5 if p[i + 1] == "2" else 3
                v = ";".join(p[i:i + k])
                i += k - 1
                if n == 38:
                    fg = v
                else:
                    bg = v
            elif n == 0:
                fg = bg = "default"
            elif n == 39:
                fg = "default"
            elif n == 49:
                bg = "default"
            elif 30 <= n <= 37 or 90 <= n <= 97:
                fg = str(n)
            elif 40 <= n <= 47 or 100 <= n <= 107:
                bg = str(n)
            i += 1
sys.exit(1)
' "$1"
}

# The dialog m opens has the board's colours, not tmux's menu colours: the
# theme's text on the terminal's own background, the selected row on the
# selection background, and the border in the accent, as around the part of
# the screen the keys are in. Another theme changes them, and terminal uses
# the terminal's own text colour, not tmux's.
dialog_colours()
{
	keys m
	wait_for 'screen | grep -q "新しい会話を始める"' "m does not open the dialog"
	[ "$(cell "新しい会話を始める")" = "$1 $2" ] ||
		fail "the selected row is $(cell "新しい会話を始める"), not the theme's text on its selection"
	[ "$(cell "シェルを開く")" = "$1 default" ] ||
		fail "a row is $(cell "シェルを開く"), not the theme's text"
	[ "$(cell "┌")" = "$3 default" ] ||
		fail "the border is $(cell "┌"), not the theme's accent"
	keys Escape
	wait_for '! screen | grep -q "新しい会話を始める"' "Escape did not close the dialog"
}
printf '{"language": "ja", "theme": "github-dark"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
dialog_colours "38;2;230;237;243" "48;2;31;42;58" "38;2;47;129;247"
printf '{"language": "ja", "theme": "nord"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
dialog_colours "38;2;236;239;244" "48;2;59;66;82" "38;2;136;192;208"
printf '{"language": "ja", "theme": "terminal"}\n' >"$HOME/.config/amux/settings.json"
$INNER reload-settings || fail "reload-settings failed"
dialog_colours default 100 36

exit 0
