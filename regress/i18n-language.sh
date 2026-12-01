#!/bin/sh

# The board's fixed words follow settings.json's language: English with "en",
# Japanese with "ja", and English when it is not set and the locale is not
# Japanese. The settings screen switches it and saves it.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL
unset LANG LC_MESSAGES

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
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Li18n-inner -f/dev/null"
OUTER="$TEST_TMUX -Li18n-outer -f/dev/null"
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

# True when the screen has Japanese: kana or kanji.
has_japanese()
{
	screen | python3 -c 'import re, sys; sys.exit(0 if re.search("[\u3040-\u30ff\u4e00-\u9fff]", sys.stdin.read()) else 1)'
}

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

# No language set and a C locale: English.
wait_for 'screen | grep -q "In progress"' \
	"no language and a C locale does not show the English columns"
screen | grep -q "実装" && fail "a Japanese column is shown in English"
screen | grep -q "承認済み" && fail "a Japanese column is shown in English"

# "ja" in settings.json: Japanese, as before.
printf '{"language":"ja"}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for 'screen | grep -q "承認済み"' "language ja does not show the Japanese columns"
screen | grep -q "In progress" && fail "an English column is shown in Japanese"

# "en" in settings.json: English, with no Japanese fixed words on the board.
printf '{"language":"en"}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
wait_for 'screen | grep -q "Approved"' "language en does not show the English columns"
has_japanese && fail "Japanese fixed words are left on the English board"

# The settings screen is English too and shows the language.
keys ,
wait_for 'screen | grep -q "Language"' ", does not show a Language row"
has_japanese && fail "Japanese fixed words are left on the English settings screen"
screen | grep "Language" | grep -q "English" ||
	fail "the Language row does not show English"

# Enter on the Language row, the last row of Display, switches to Japanese at
# once and saves it.
keys l j j j j j j j j j j Enter
wait_for 'screen | grep -q "テーマ"' "Enter on Language does not switch the screen to Japanese"
wait_for '[ "$(jq_ "$CONF/settings.json" "j.get(\"language\")")" = ja ]' \
	"the language is not saved to settings.json"
exit 0
