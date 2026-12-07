#!/bin/sh

# On kitty and Ghostty, the usage at the right end of the bottom status line
# has the services' logos instead of cx, cc, ag and oc: amux sends them to the
# terminal as a Kitty graphics PNG with a virtual placement two cells wide,
# and draws it as two Unicode placeholder cells in the colour of its image id.
# Other terminals use the abbreviations and are sent no images.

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
mkdir -p "$HOME/proj"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lusage-logos -f/dev/null"
FAKE_PID=

fail()
{
	echo "$*" >&2
	exit 1
}

cleanup()
{
	$INNER kill-server 2>/dev/null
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

# A terminal that answers XTVERSION with the name given, and whose output is
# checked once the bottom line shows the usage.
cat >"$DIR/terminal.py" <<'EOF'
import base64, fcntl, os, pty, re, select, struct, sys, termios, time
name, logos = sys.argv[1], sys.argv[2] == "logos"
argv = sys.argv[3:]
pid, fd = pty.fork()
if pid == 0:
    os.environ["TERM"] = "xterm-256color"
    os.execvp(argv[0], argv)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 20, 240, 0, 0))
out = b""
placeholder = "\U0010EEEE".encode()
deadline = time.time() + 10
def done():
    if logos:
        return out.count(placeholder) >= 8
    return all(mark in out for mark in (b"cx 5h:7%", b"cc 5h:17%", b"ag 5h:13%", b"oc 5h:1%"))
while time.time() < deadline and not done():
    r, _, _ = select.select([fd], [], [], 0.1)
    if not r:
        continue
    try:
        data = os.read(fd, 65536)
    except OSError:
        break
    if b"\x1b[>q" in data:
        os.write(fd, b"\x1bP>|" + name.encode() + b"\x1b\\")
    out += data
time.sleep(0.3)
try:
    while select.select([fd], [], [], 0.1)[0]:
        out += os.read(fd, 65536)
except OSError:
    pass
os.kill(pid, 9)

def check(ok, what):
    if not ok:
        sys.stderr.write("%s: %s\n%r\n" % (name, what, out[-3000:]))
        sys.exit(1)

images = {}
current = None
for keys, payload in re.findall(rb"\x1b_G([^;\x1b]*);?([^\x1b]*)\x1b\\", out):
    opts = dict(kv.split(b"=", 1) for kv in keys.split(b",") if b"=" in kv)
    if b"a" in opts:
        current = int(opts[b"i"])
        check(current not in images, "image %d sent twice" % current)
        check(opts[b"a"] == b"T" and opts[b"U"] == b"1" and opts[b"f"] == b"100",
            "not a PNG with a virtual placement: %r" % keys)
        check(opts[b"c"] == b"2" and opts[b"r"] == b"1", "not two cells: %r" % keys)
        check(opts.get(b"q") == b"2", "the terminal is asked to answer: %r" % keys)
        images[current] = b""
    check(current is not None, "a chunk without an image")
    images[current] += payload
    if opts.get(b"m", b"0") == b"0":
        current = None

if not logos:
    check(not images, "images sent to a terminal without placeholders")
    sys.exit(0)

check(sorted(images) == [200, 201, 202, 203], "not the four logos: %r" % list(images))
for i, data in images.items():
    check(base64.b64decode(data).startswith(b"\x89PNG\r\n\x1a\n"),
        "image %d is not a PNG" % i)
text = out.decode("utf-8", "replace")
# The colour of each placeholder cell and the diacritics that follow it.
cells = {}
fg = None
for part in re.findall("\x1b\\[[0-9;]*[A-Za-z]|\U0010EEEE[\u0300-\u036f]*|.", text, re.S):
    m = re.fullmatch("\x1b\\[([0-9;]*)m", part)
    if m:
        p = m.group(1).split(";")
        if p[:2] == ["38", "5"]:
            fg = int(p[2])
        elif p == [""] or "0" in p or "39" in p:
            fg = None
    elif part.startswith("\U0010EEEE"):
        cells.setdefault(fg, []).append(part[1:])
for i in (200, 201, 202, 203):
    check(cells.get(i, [])[-2:] == ["\u0305\u0305", "\u0305\u030d"],
        "image %d is not drawn as row 0, columns 0 and 1: %r" % (i, cells))
# The status line may be drawn with abbreviations before the terminal names
# itself, but not after the logos are sent.
after = text[text.rindex("\x1b_G"):]
check(not any(mark in after for mark in ("cx 5h", "cc 5h", "ag 5h", "oc 5h")),
      "service text drawn with the logos")
check(" 5h:7% 3h" in text and " 7d:40% 2d" in text, "no usage next to the logos")
EOF

echo normal >"$DIR/phase"
python3 "$(dirname "$0")/usage-fixture.py" "$SOCKET" "$AMUX_GITHUB_SOCKET" \
    "$HOME/proj" "$DIR/phase" &
FAKE_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$INNER new-session -d -s main -x 240 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"

for t in "ghostty 1.2.3" "kitty(0.42.1)"; do
	python3 "$DIR/terminal.py" "$t" logos $INNER attach -t proj ||
		fail "no logos on $t"
done
python3 "$DIR/terminal.py" "WezTerm 20240203" text $INNER attach -t proj ||
	fail "the logos are not left out on WezTerm"

echo "PASS: all four logos draw on kitty and Ghostty, and other terminals use text"
exit 0
