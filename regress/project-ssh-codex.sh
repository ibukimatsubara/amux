#!/bin/sh

# Codex on another machine (#45) gets the card through -c
# developer_instructions, which replaces the one in that machine's
# ~/.codex/config.toml. So it is added after the one there, whichever kind of
# TOML string holds it, and the one on this machine stays here.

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
DIR=$(cd "$DIR" && pwd -P)
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
XDG_CONFIG_HOME=$HOME/.config
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET XDG_CONFIG_HOME
unset ZDOTDIR
REMOTE=$DIR/remote
mkdir -p "$HOME/.config/amux" "$HOME/.codex" "$HOME/proj" "$DIR/bin" \
    "$REMOTE/.codex" "$REMOTE/work"
printf '{"language":"ja","agent":"codex"}\n' >"$HOME/.config/amux/settings.json"
printf 'developer_instructions = "here rules"\n' >"$HOME/.codex/config.toml"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lssh-codex-inner -f/dev/null"
OUTER="$TEST_TMUX -Lssh-codex-outer -f/dev/null"
TODO_PID=

# A stand-in for ssh: it runs the command as sshd would, with bash as the
# login shell and $DIR/remote as HOME.
cat >"$DIR/bin/ssh" <<'EOF'
#!/bin/sh
dir=$(cd "$(dirname "$0")/.." && pwd -P)
eval "command=\${$#}"
SHELL=$(command -v bash)
HOME=$dir/remote
export SHELL HOME
unset XDG_CONFIG_HOME
cd "$HOME" || exit 1
exec "$SHELL" -c "$command"
EOF
# A stand-in for Codex: it records its arguments. amux also runs it for other
# things than a conversation, which it leaves alone.
cat >"$DIR/bin/codex" <<'EOF'
#!/bin/sh
case $1 in debug|--version|login|exec) exit 0 ;; esac
dir=$(cd "$(dirname "$0")/.." && pwd -P)
for a; do printf '%s\0' "$a"; done >"$dir/codex-args"
stty -echo
exec cat >/dev/null
EOF
chmod +x "$DIR/bin/ssh" "$DIR/bin/codex"
printf 'export PATH=%s/bin:$PATH\n' "$DIR" >"$REMOTE/.bash_profile"
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	[ -f "$DIR/codex-args" ] && tr '\0' '\n' <"$DIR/codex-args" >&2
	exit 1
}

cleanup()
{
	$OUTER kill-server 2>/dev/null
	$INNER kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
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

board()
{
	screen | grep -q "TODO .*実装 .*レビュー .*承認済み"
}

# The developer_instructions Codex got with -c, as TOML reads it.
instructions()
{
	python3 - "$DIR/codex-args" <<'EOF'
import sys, tomllib
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
values = [args[i + 1] for i, a in enumerate(args[:-1])
    if a == "-c" and args[i + 1].startswith("developer_instructions=")]
print(tomllib.loads(values[-1])["developer_instructions"] if values else "")
EOF
}

# Codex got the instructions there, as TOML reads them, then the card.
kept_and_card()
{
	python3 - "$DIR/codex-args" "$REMOTE/.codex/config.toml" <<'EOF'
import sys, tomllib
args = open(sys.argv[1], "rb").read().decode().split("\0")[:-1]
values = [args[i + 1] for i, a in enumerate(args[:-1])
    if a == "-c" and args[i + 1].startswith("developer_instructions=")]
got = tomllib.loads(values[-1])["developer_instructions"] if values else ""
there = tomllib.load(open(sys.argv[2], "rb"))["developer_instructions"]
if not got.startswith(there + "\n\n") or "fix the bug" not in got[len(there):]:
    sys.exit("Codex there got %r, not %r and the card" % (got, there))
EOF
}

# A new conversation on the TODO from the board.
start()
{
	rm -f "$DIR/codex-args"
	keys m
	wait_for 'screen | grep -q "新しい会話を始める"' "m does not show the dialog"
	keys Enter
	wait_for '[ -f "$DIR/codex-args" ]' "新しい会話を始める did not start codex there"
	keys C-]
	wait_for 'board' "C-] does not go back to the board"
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s main -x 160 -y 20 "exec sleep 100" || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER project add "$HOME/proj" || fail "project add failed"
wait_for '$INNER has-session -t proj 2>/dev/null' "no proj session"
$INNER project ssh proj "fakehost:work" || fail "project ssh failed"
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for 'board' "the board is not shown"
wait_for 'screen | grep -q "fix the bug"' "the TODO is not shown"

# The instructions there come first, then the card; not the ones here.
printf 'model = "x"\ndeveloper_instructions = "there rules"\n[profiles.a]\n' \
    >"$REMOTE/.codex/config.toml"
start
got=$(instructions)
case $got in
"there rules

"*"fix the bug"*) ;;
*) fail "Codex there got the instructions: $got" ;;
esac

# Instructions on several lines, with quotes, escapes, a line-ending
# backslash and a line that starts like a table, as a multi-line basic string.
cat >"$REMOTE/.codex/config.toml" <<'EOF'
model = "x"
developer_instructions = """
Keep "these" rules.\tTabbed, one \\ backslash, \u00e9 and ""two"".
[Important] a line that starts with a bracket.
Joined \
    here.
"""
[profiles.a]
EOF
start
kept_and_card || fail "the multi-line basic string there was not kept"

# The same as multi-line and one-line literal strings, where \ and " are
# only characters.
cat >"$REMOTE/.codex/config.toml" <<'EOF'
developer_instructions = '''
Use C:\path and "quotes"
on two lines'''
EOF
start
kept_and_card || fail "the multi-line literal string there was not kept"
printf '%s\n' "developer_instructions = 'raw \\n and \"q\"'" \
    >"$REMOTE/.codex/config.toml"
start
kept_and_card || fail "the literal string there was not kept"

# Another setting's text on several lines may look like a table or like the
# key; only the setting itself is read.
cat >"$REMOTE/.codex/config.toml" <<'EOF'
compact_prompt = """
  [Summary]
  developer_instructions = "Not a setting."
"""
developer_instructions = "Keep me."
EOF
start
kept_and_card || fail "another setting's text was read as the instructions there"

# Three quotes in a comment, or escaped in another setting's text, do not
# start or end a string.
cat >"$REMOTE/.codex/config.toml" <<'EOF'
# Multiline strings use """
developer_instructions = "Keep me."
EOF
start
kept_and_card || fail "three quotes in a comment hid the instructions there"
cat >"$REMOTE/.codex/config.toml" <<'EOF'
compact_prompt = """
Write \""" here
"developer_instructions" = "Not a setting."
"""
developer_instructions = "Keep me."
EOF
start
kept_and_card || fail "escaped quotes in another setting's text were read as its end"

# Text on several lines inside an array, or under a dotted and quoted key,
# is a value too, whatever its lines look like.
cat >"$REMOTE/.codex/config.toml" <<'EOF'
notify = ["sh", "-c", """
  [ -n "$1" ] || exit 0
""", "codex-notify"]
developer_instructions = "Keep me."
EOF
start
kept_and_card || fail "text on several lines in an array hid the instructions there"
cat >"$REMOTE/.codex/config.toml" <<'EOF'
mcp_servers."docs".env.PROMPT = """
[Context]
developer_instructions = "Not a setting."
"""
developer_instructions = "Keep me."
EOF
start
kept_and_card || fail "text on several lines under a dotted key hid the instructions there"

# Lines ending in CRLF, blanks after a line-ending backslash, and a quoted key
# are TOML too.
printf "developer_instructions = '''\r\nline one\r\nline two'''\r\n" \
    >"$REMOTE/.codex/config.toml"
start
kept_and_card || fail "the instructions there with CRLF were not kept"
printf 'developer_instructions = """\nJoined \\  \t\n    here."""\n' \
    >"$REMOTE/.codex/config.toml"
start
kept_and_card || fail "the line-ending backslash with blanks after it was not kept"
printf '"developer_instructions" = "Keep me."\n' >"$REMOTE/.codex/config.toml"
start
kept_and_card || fail "the instructions under a quoted key there were not kept"

# With none there, the card alone, still not the ones here.
printf 'model = "x"\n' >"$REMOTE/.codex/config.toml"
start
got=$(instructions)
case $got in
*"here rules"*|"") fail "Codex there got the instructions: $got" ;;
*"fix the bug"*) ;;
*) fail "Codex there did not get the card: $got" ;;
esac

exit 0
