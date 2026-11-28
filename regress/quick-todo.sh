#!/bin/sh

# A on the board adds a TODO named 指示待ち and opens its conversation with the
# settings' agent. The first prompt has the agent name the TODO; a
# conversation left without a prompt takes its TODO away when it closes.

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
export TMUX_TMPDIR HOME
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$HOME/.config/amux/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lquick-inner -f/dev/null"
OUTER="$TEST_TMUX -Lquick-outer -f/dev/null"
TODO_PID=

# A stand-in for Codex. "codex exec" is the one-shot call that names a TODO:
# it answers with a short title. Otherwise each typed line is a prompt, handed
# to the UserPromptSubmit hooks of ~/.codex/hooks.json as Codex does; /quit
# ends the conversation.
cat >"$DIR/bin/codex" <<EOF
#!/bin/sh
if [ "\$1" = exec ]; then
	cat >"$HOME/codex-exec-input"
	printf 'ログの出力先を変える\n'
	exit 0
fi
printf '%s\n' "\$*" >>"$HOME/codex-args"
stty -echo
while IFS= read -r line; do
	[ "\$line" = /quit ] && exit 0
	python3 -c '
import json, subprocess, sys
hooks = json.load(open(sys.argv[1]))["hooks"].get("UserPromptSubmit", [])
for group in hooks:
    for h in group["hooks"]:
        subprocess.run(h["command"], shell=True,
            input=json.dumps({"prompt": sys.argv[2]}).encode())
' "$HOME/.codex/hooks.json" "\$line"
done
EOF
chmod +x "$DIR/bin/codex"
# The agents' hooks find amux-todo on PATH, as next to amux once installed.
# While $HOME/no-todo exists it fails, so amux cannot start one on its own.
cat >"$DIR/bin/amux-todo" <<EOF
#!/bin/sh
[ -f "$HOME/no-todo" ] && exit 1
exec "$TEST_AMUX_TODO" "\$@"
EOF
chmod +x "$DIR/bin/amux-todo"
PATH=$DIR/bin:$(dirname "$TEST_AMUX_TODO"):$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{pane_start_command}' >&2
	$TEST_AMUX_TODO list 1 >&2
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
	while [ "$i" -lt 100 ]; do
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

board()
{
	$TEST_AMUX_TODO list 1
}

type_line()
{
	keys -l "$1"
	keys Enter
}

printf '{"language": "ja", "agent": "codex"}\n' >"$HOME/.config/amux/settings.json"

# amux's hooks from before A, already in ~/.codex/hooks.json.
mkdir -p "$HOME/.codex"
cat >"$HOME/.codex/hooks.json" <<'EOF2'
{"hooks": {"UserPromptSubmit": [{"hooks": [{"type": "command", "command": "[ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ] && \"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" @ai_state working >/dev/null 2>&1; :"}]}]}}
EOF2

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 20 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
wait_for '$OUTER capture-pane -pt outer | grep -q "fix the bug"' "no TODO shown"

# A adds 指示待ち and opens it with the settings' agent, keys in it.
keys A
wait_for 'board | grep -q "指示待ち"' "A did not add a TODO named 指示待ち"
wait_for '[ -f "$HOME/codex-args" ]' "A did not open the settings' agent"
id=$(board | sed -n 's/.*"id":\([0-9]*\),[^}]*"title":"指示待ち".*/\1/p')
[ -n "$id" ] || fail "no id for 指示待ち"
[ "$($INNER display -p -t proj '#{@card_kind} #{@card_id}')" = "todo $id" ] ||
	fail "the window shown is not the new TODO's conversation"

# The first prompt has the agent name the TODO.
type_line "ログの出力先を ~/logs に変えてほしい。理由は…"
wait_for 'board | grep -q "ログの出力先を変える"' "the first prompt did not name the TODO"
board | grep -q "指示待ち" && fail "the TODO kept its placeholder name"
grep -q "ログの出力先を ~/logs に変えてほしい" "$HOME/codex-exec-input" ||
	fail "the naming call was not given the prompt"

keys C-]
wait_for '$OUTER capture-pane -pt outer | grep -q "^ *board .*Enter 会話"' \
	"C-] did not go back to the board"
wait_for '[ "$($INNER display -p -t proj "#{@card_kind} #{@card_id}")" = "todo $id" ]' \
	"back on the board, the right side is not the conversation A opened"

# A conversation closed without a prompt takes its TODO away.
keys A
wait_for 'board | grep -q "指示待ち"' "the second A did not add a TODO"
type_line /quit
wait_for '! board | grep -q "指示待ち"' "the TODO of a conversation closed without a prompt stayed"
board | grep -q "ログの出力先を変える" || fail "the named TODO went away too"

# A conversation whose AI showed a state was given a prompt, even when its hook
# could not say so (dsh-tui, a Codex hook not trusted yet): its TODO stays.
keys C-]
keys A
wait_for 'board | grep -q "指示待ち"' "the third A did not add a TODO"
wait_for '[ "$($INNER display -p -t proj "#{@card_kind}")" = todo ]' \
	"the third A did not open its conversation"
$INNER set -w -t proj @ai_state working || exit 1
type_line /quit
sleep 1
board | grep -q "指示待ち" ||
	fail "the TODO of a conversation that had an AI state went away"

# A pressed while amux-todo is away adds nothing, so a 指示待ち made later
# by someone else does not pull this client into its conversation.
keys C-]
wait_for '$OUTER capture-pane -pt outer | grep -q "^ *board .*Enter 会話"' \
	"C-] did not go back to the board before amux-todo went away"
touch "$HOME/no-todo"
kill "$TODO_PID"
wait "$TODO_PID" 2>/dev/null
TODO_PID=
wait_for '! $OUTER capture-pane -pt outer | grep -q "ログの出力先を変える"' \
	"the board did not notice amux-todo went away"
# Count the conversations Codex was started for; app-server is not one.
opened=$(grep -vc '^app-server' "$HOME/codex-args")
keys A
$TEST_AMUX_TODO serve &
TODO_PID=$!
rm -f "$HOME/no-todo"
wait_for '$OUTER capture-pane -pt outer | grep -q "ログの出力先を変える"' \
	"the board did not come back with amux-todo"
$TEST_AMUX_TODO add 1 "指示待ち" >/dev/null || fail "add failed"
wait_for '[ "$(board | grep -o 指示待ち | wc -l)" = 2 ]' \
	"the 指示待ち added later is not there"
sleep 1
[ "$(grep -vc '^app-server' "$HOME/codex-args")" = "$opened" ] ||
	fail "an A that could not reach amux-todo opened a TODO added later"

exit 0
