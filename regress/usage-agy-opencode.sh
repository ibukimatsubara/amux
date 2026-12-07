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
DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
XDG_DATA_HOME=$HOME/.local/share
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME XDG_DATA_HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux/themes" "$HOME/proj"
cat >"$HOME/.config/amux/themes/t.json" <<'EOF'
{"colors": {"text_dim": "#808080", "attention": "#ffff00", "error": "#ff0000", "accent": "#13579b"}}
EOF
printf '{"language": "ja", "theme": "t"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lusage-ag-inner -f/dev/null"
OUTER="$TEST_TMUX -Lusage-ag-outer -f/dev/null"
FAKE_PID=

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

colour_of()
{
	$OUTER capture-pane -ept outer | tail -1 | python3 -c '
import re, sys
line, text, channel = sys.stdin.read(), sys.argv[1], int(sys.argv[2])
cells, colour = [], "default"
for part in re.split(r"(\x1b\[[0-9;]*m)", line):
    m = re.fullmatch(r"\x1b\[([0-9;]*)m", part)
    if not m:
        cells += [(ch, colour) for ch in part]
        continue
    p = [int(x) if x else 0 for x in m.group(1).split(";")]
    i = 0
    while i < len(p):
        if p[i] in (0, channel + 1):
            colour = "default"
        elif p[i] in (38, 48) and i + 1 < len(p):
            n = 4 if p[i + 1] == 2 else 2
            if p[i] == channel:
                colour = ";".join(map(str, p[i + 2:i + 1 + n]))
            i += n
        i += 1
plain = "".join(c for c, _ in cells)
i = plain.rfind(text)
print(cells[i][1] if i >= 0 else "missing")
' "$1" "$2"
}

echo normal >"$DIR/phase"
python3 "$(dirname "$0")/usage-fixture.py" "$SOCKET" "$AMUX_GITHUB_SOCKET" \
    "$HOME/proj" "$DIR/phase" &
FAKE_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 240 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$OUTER new-session -d -s outer -x 240 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1

FULL='ag 5h:13% 2h 7d:3% 6d · oc 5h:1% 4h 7d:74% 1d 30d:90% 13d'
wait_for 'last_line | grep -q "$FULL\$"' \
	"the usage is not at the right end: $(last_line)"
[ "$(colour_of 'ag 5h' 38)" = "128;128;128" ] || fail "ag is not in the dim text colour"
[ "$(colour_of '30d:90%' 38)" = "255;255;0" ] ||
	fail "90% of the month is not in the attention colour"

# A failed read keeps the last values on the same connection.
echo failed >"$DIR/next-phase"
mv "$DIR/next-phase" "$DIR/phase"
wait_for '[ "$(colour_of "ag 5h" 38)" = "255;0;0" ] && [ "$(colour_of "oc 5h" 38)" = "255;0;0" ]' \
    "the failed services are not in the error colour"
last_line | grep -q "$FULL\$" || fail "a failed service lost its previous values"
echo "PASS: failed services keep their previous values in the status line"

echo narrow >"$DIR/next-phase"
mv "$DIR/next-phase" "$DIR/phase"
wait_for 'last_line | grep -q "oc 5h:100%"' "the nine limits did not update"
$OUTER resize-window -t outer -x 80 -y 20 || exit 1
wait_for 'last_line | grep -q "board .*cx .*cc .*ag .*oc .*30d" &&
    [ "$(last_line | grep -o 100 | wc -l)" -eq 9 ]' \
    "the 80-column status line cuts off the mode or a limit"
echo "PASS: the mode and all nine limits fit in 80 columns"

echo near-full >"$DIR/next-phase"
mv "$DIR/next-phase" "$DIR/phase"
wait_for 'last_line | grep -q "board .*cx .*cc .*ag .*oc .*30d[^0-9]*9%" &&
    [ "$(last_line | grep -o 50 | wc -l)" -eq 8 ]' \
    "usage that fills 80 columns leaves no room for the mode"
echo "PASS: usage leaves room for the mode even when the limits alone fit"

echo narrow >"$DIR/next-phase"
mv "$DIR/next-phase" "$DIR/phase"
wait_for 'last_line | grep -q "30d100%"' "the limits did not update before opening settings"
$OUTER send-keys -t outer , || exit 1
wait_for 'last_line | grep -q "settings .*cx"' "the settings label or Codex limit is missing"
[ "$(colour_of settings 48)" = "19;87;155" ] || fail "the settings label lost its accent"
[ "$(colour_of 'cx 5h' 48)" != "19;87;155" ] || fail "usage inherited the settings background"
echo "PASS: the 80-column usage keeps its own background in settings"

exit 0
