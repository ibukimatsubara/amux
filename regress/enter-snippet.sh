#!/bin/sh

# Enter on a card with snippets in settings.json (#112) offers a new chat or a
# snippet, on a card without a conversation (#18); with one, Enter goes into
# it, and the right side shows it even after a shell was opened. A snippet
# starts a new conversation and the keys stay on the board. The action menu
# (m) offers the snippets too, whatever the card has. With no snippets Enter
# opens it at once. The settings screen's スニペット, after
# スケジュール, adds (a), edits (Enter) and removes (d) snippets.
# Codex, Pi and dsh-tui take the snippet after -- as Claude Code does (#117).
# A newline in a snippet is shown as ⏎ there and in the dialog (#118).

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
CONF=$HOME/.config/amux
mkdir -p "$CONF" "$HOME/proj" "$DIR/bin"
printf '{"language":"ja"}\n' >"$CONF/settings.json"
SOCKET=$DIR/amux-$(id -u)/todo.sock
INNER="$TEST_TMUX -Lsnippet-inner -f/dev/null"
OUTER="$TEST_TMUX -Lsnippet-outer -f/dev/null"
TODO_PID=

# Stand-ins for the agents: each records its arguments, one <> each, and
# what it is typed.
for a in claude codex pi dsh-tui; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
printf '<%s> ' "\$@" >>"$HOME/$a-args"
echo >>"$HOME/$a-args"
stty -echo
exec cat >>"$HOME/$a-input"
EOF
	chmod +x "$DIR/bin/$a"
done
PATH=$DIR/bin:$PATH
export PATH

fail()
{
	echo "$*" >&2
	echo "--- screen ---" >&2
	$OUTER capture-pane -pt outer >&2
	$INNER list-windows -t proj -F '#{window_index} #{@card_kind} #{@card_id} #{@card_shell} #{pane_start_command}' >&2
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

# The right side of the settings screen, one line each.
right()
{
	screen | sed -n 's/^[^│]*│\([^│]*\).*/\1/p'
}

# The right side joined, without spaces, for text wrapped over lines.
guide()
{
	right | tr -d ' \n'
}

snippets()
{
	python3 -c '
import json, sys
print("|".join(json.load(open(sys.argv[1])).get("snippets", [])))
' "$CONF/settings.json"
}

close_cards()
{
	$INNER list-windows -t proj -F '#{window_id} #{@card_kind}' |
		while read -r id kind; do
			[ -n "$kind" ] && $INNER kill-window -t "$id"
		done
}

# The keys are on the board: a opens its Title prompt, which C-c closes.
on_board()
{
	keys a
	wait_for 'screen | grep -q "Title:"' "$1"
	keys C-c
}

$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ]' "amux-todo did not start"
$TEST_AMUX_TODO add 1 "second" >/dev/null || fail "add failed"
$TEST_AMUX_TODO add 1 "fix the bug" >/dev/null || fail "add failed"

$INNER new-session -d -s proj -c "$HOME/proj" -x 160 -y 20 "exec sleep 100" ||
	exit 1
$INNER set -t proj @project_id 1 || exit 1
$INNER set -w -t proj @card_view 1 || exit 1
$INNER set -g status-interval 0 || exit 1
$INNER set -g default-shell /bin/sh || exit 1
$INNER set -s escape-time 0 || exit 1
$OUTER new-session -d -s outer -x 160 -y 20 "$INNER attach -t proj" || exit 1
$OUTER set -g status off || exit 1
$OUTER set -s escape-time 0 || exit 1
wait_for 'screen | grep -q "fix the bug"' "no TODO shown"

# With no snippets, Enter opens the conversation at once, as before.
keys Enter
wait_for '[ -f "$HOME/claude-args" ]' "Enter did not open claude with no snippets"
screen | grep -q "新規チャット" && fail "Enter showed the dialog with no snippets"
keys C-]
keys j

# With no snippets, スニペット says so and how to add one (#15). The keys and
# how a snippet is used on the board stay shown once there is one, and the
# empty line comes back when the last one is removed. The guide wraps to the
# right side, so all of it is read on an 80-column terminal.
keys ,
wait_for 'screen | grep -q "スニペット"' "the settings screen has no スニペット"
$OUTER resize-window -t outer -x 80 || fail "resize-window failed"
keys j j j
wait_for 'guide | grep -q "スニペットはまだありません。aで追加します。"' \
	"スニペット does not say there are none"
guide | grep -q "a追加Enter直すd消す" || fail "スニペット does not show its keys"
guide | grep -q "看板のカードで、会話のないときはEnter、いつでもmで選べて、スニペットを新しい会話として始められます。" ||
	fail "スニペット does not say how to use a snippet"
keys a
wait_for 'screen | grep -q "スニペット:"' "a does not ask for the first snippet"
keys -l "最初の一件"
keys Enter
wait_for '[ "$(snippets)" = "最初の一件" ]' \
	"a did not save the first snippet: $(snippets)"
wait_for 'screen | grep -q "最初の一件"' "スニペット does not list the first snippet"
guide | grep -q "スニペットはまだありません" &&
	fail "スニペット still says there are none"
guide | grep -q "a追加Enter直すd消す" ||
	fail "スニペット hides its keys once there is a snippet"
guide | grep -q "看板のカードで、会話のないときはEnter、いつでもmで選べて、スニペットを新しい会話として始められます。" ||
	fail "スニペット hides how to use a snippet once there is one"
keys l d
wait_for '[ -z "$(snippets)" ]' "d did not remove the snippet: $(snippets)"
wait_for 'guide | grep -q "スニペットはまだありません"' \
	"スニペット does not say there are none after the last one is removed"
# The keys are back on the categories: j goes to ショートカットキー.
keys j
wait_for 'right | grep -q "設定を開く"' \
	"j after removing the last snippet did not go to ショートカットキー"
[ -z "$(snippets)" ] || fail "a key on the guide changed the snippets: $(snippets)"
keys Escape
wait_for 'screen | grep -q "承認済み"' "Escape did not go back to the board"
$OUTER resize-window -t outer -x 160 || fail "resize-window failed"

# A list longer than the side still shows the guide once the last snippet is
# picked.
python3 -c '
import json, sys
json.dump({"language": "ja",
    "snippets": ["snippet %d" % i for i in range(1, 31)]},
    open(sys.argv[1], "w"))
' "$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
keys ,
wait_for 'screen | grep -q "スニペット"' "the settings screen has no スニペット"
keys j j j l
wait_for 'right | grep -q "snippet 1"' "スニペット does not list the snippets"
keys j j j j j j j j j j j j j j j j j j j j j j j j j j j j j j
wait_for 'right | grep -q "snippet 30"' "j does not reach the last snippet"
guide | grep -q "看板のカードで、会話のないときはEnter、いつでもmで選べて、スニペットを新しい会話として始められます。" ||
	fail "the last snippet does not show the guide under a long list"
keys Escape
wait_for 'screen | grep -q "承認済み"' "Escape did not go back to the board"

printf '{"language": "ja", "snippets": ["実装して PR 出しておいて", "レビューして"]}\n' \
	>"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"

# Enter with no conversation shows the choice. A snippet starts a new
# conversation, and the keys stay on the board.
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "実装して PR 出しておいて" || fail "the dialog lacks a snippet"
screen | grep -q "レビューして" || fail "the dialog lacks the second snippet"
keys Down Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 2 ]' \
	"the snippet did not start a conversation"
tail -1 "$HOME/claude-args" | grep -q "<--> <レビューして> $" ||
	fail "the conversation did not start with the snippet: $(tail -1 "$HOME/claude-args")"
on_board "the keys left the board after a snippet started a conversation"

# With the conversation open, Enter goes into it, without the dialog.
keys Enter
wait_for 'screen | grep -q " shell "' "Enter did not go into the conversation"
screen | grep -q "新規チャット" &&
	fail "Enter still offers snippets with a conversation"
keys -l "hello"
keys Enter
wait_for 'grep -q hello "$HOME/claude-input"' "the keys did not reach the conversation"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

# The action menu offers the snippets with a conversation too. One picked
# there starts a new conversation, and the keys stay on the board.
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not offer the action menu"
screen | grep -q "実装して PR 出しておいて" || fail "the menu lacks the snippets"
keys Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 3 ]' \
	"a snippet from the menu did not start a new conversation: $(grep -c . "$HOME/claude-args")"
tail -1 "$HOME/claude-args" | grep -q "<--> <実装して PR 出しておいて> $" ||
	fail "the menu's conversation did not start with the snippet: $(tail -1 "$HOME/claude-args")"
on_board "the keys left the board after the menu started a conversation"

# The shell is still in the menu, past the snippets.
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not offer a shell"
keys Down Down Down Enter
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_shell}" | grep -c 1)" -eq 1 ]' \
	"the shell did not open"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

# The shell is newer than the conversation, but the right side shows the
# conversation, and Enter goes into it, not the shell.
wait_for '[ -z "$($INNER display -p -t proj "#{@card_shell}")" ] &&
    [ -n "$($INNER display -p -t proj "#{@card_kind}")" ]' \
	"the right side shows the shell, not the conversation"
keys Enter
wait_for 'screen | grep -q " shell "' "Enter did not go into a window"
keys -l "again"
keys Enter
wait_for 'grep -q again "$HOME/claude-input"' \
	"Enter went into the shell, not the conversation"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

# A conversation split in two whose agent pane has closed is a conversation
# no more: Enter offers the snippets again, and one starts a new conversation.
close_cards
wait_for 'screen | grep -q " board "' "the keys are not on the board after closing"
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
keys Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 4 ]' \
	"the snippet did not start a conversation to split"
on_board "the keys left the board after a snippet started a conversation"
W=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind}' |
    awk '$2 != "" { print $1 }')
AGENT_PANE=$($INNER display -p -t "$W" '#{pane_id}')

# Split with the shell pane active, Enter still types into the agent pane.
$INNER split-window -t "$W" "exec cat >>'$HOME/split-input'" ||
	fail "split-window failed"
[ "$($INNER display -p -t "$W" '#{pane_id}')" != "$AGENT_PANE" ] ||
	fail "the split did not make the shell pane active"
keys Enter
wait_for 'screen | grep -q " shell "' "Enter did not go into the conversation"
keys -l "split-typed"
keys Enter
wait_for 'grep -q split-typed "$HOME/claude-input"' \
	"the keys did not reach the agent pane of a split conversation"
grep -q split-typed "$HOME/split-input" 2>/dev/null &&
	fail "the keys reached the shell pane of a split conversation"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

$INNER kill-pane -t "$AGENT_PANE" || fail "kill-pane failed"
keys Enter
wait_for 'screen | grep -q "新規チャット"' \
	"Enter skipped the snippets once the agent pane had closed"
keys Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 5 ]' \
	"the snippet did not start a new conversation after the agent pane closed"
on_board "the keys left the board after the snippet started a conversation"

# With two conversations, the right side shows the newer. Once its agent pane
# closes and a shell is left, the right side moves to the older one before
# any key, and Enter goes into it.
OLD=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_pane}' |
    awk -v w="$W" '$2 != "" && $3 != "" && $1 != w { print $1 }')
[ -n "$OLD" ] || fail "no conversation is left on the card"
keys m
wait_for 'screen | grep -q "シェルを開く"' "m does not offer the action menu"
keys Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 6 ]' \
	"the menu did not start a second conversation"
NEW=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_pane}' |
    awk -v w="$W" -v o="$OLD" '$2 != "" && $3 != "" && $1 != w && $1 != o { print $1 }')
[ -n "$NEW" ] || fail "the second conversation has no window"
wait_for '[ "$($INNER display -p -t proj "#{window_id}")" = "$NEW" ]' \
	"the right side does not show the newer conversation"
NEW_PANE=$($INNER display -p -t "$NEW" '#{pane_id}')
$INNER split-window -d -t "$NEW" "exec cat" || fail "split-window failed"
$INNER kill-pane -t "$NEW_PANE" || fail "kill-pane failed"
wait_for '[ "$($INNER display -p -t proj "#{window_id}")" = "$OLD" ]' \
	"the right side still shows the conversation whose agent pane closed"
keys Enter
wait_for 'screen | grep -q " shell "' "Enter did not go into the conversation"
[ "$($INNER display -p -t proj "#{window_id}")" = "$OLD" ] ||
	fail "Enter did not go into the conversation the right side shows"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

# A conversation whose agent pane was broken out to a window of its own is a
# conversation no more: Enter offers the snippets again.
close_cards
wait_for 'screen | grep -q " board "' "the keys are not on the board after closing"
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
keys Down Enter
wait_for '[ "$(grep -c . "$HOME/claude-args")" -eq 7 ]' \
	"the snippet did not start a conversation to break"
on_board "the keys left the board after a snippet started a conversation"
W=$($INNER list-windows -t proj -F '#{window_id} #{@card_kind}' |
    awk '$2 != "" { print $1 }')
AGENT_PANE=$($INNER display -p -t "$W" '#{pane_id}')
$INNER split-window -d -t "$W" "exec cat" || fail "split-window failed"
BROKEN=$($INNER break-pane -d -P -F '#{window_id}' -s "$AGENT_PANE") ||
	fail "break-pane failed"
keys Enter
wait_for 'screen | grep -q "新規チャット"' \
	"Enter skipped the snippets once the agent pane was broken out"
keys Escape
$INNER kill-window -t "$BROKEN" || fail "kill-window failed"

# The settings screen: a adds, Enter edits and d removes a snippet.
keys ,
wait_for 'screen | grep -q "スニペット"' "the settings screen has no スニペット"
keys j j j
wait_for 'screen | grep -q "レビューして"' "スニペット does not list the snippets"
keys a
wait_for 'screen | grep -q "スニペット:"' "a does not ask for a snippet"
keys -l "マージして"
keys Enter
wait_for '[ "$(snippets)" = "実装して PR 出しておいて|レビューして|マージして" ]' \
	"a did not save the snippet: $(snippets)"
keys l Enter
wait_for 'screen | grep -q "スニペット:"' "Enter does not edit the snippet"
keys C-u
keys -l "実装して"
keys Enter
wait_for '[ "$(snippets)" = "実装して|レビューして|マージして" ]' \
	"Enter did not save the edit: $(snippets)"
keys j d
wait_for '[ "$(snippets)" = "実装して|マージして" ]' \
	"d did not remove the snippet: $(snippets)"

# An edit starts from the snippet as written, not expanded as a format.
keys a
wait_for 'screen | grep -q "スニペット:"' "a does not ask for a snippet"
keys -l '#{pane_id} を見て'
keys Enter
wait_for '[ "$(snippets)" = "実装して|マージして|#{pane_id} を見て" ]' \
	"a did not save the snippet: $(snippets)"
keys j Enter
wait_for 'screen | grep -q "スニペット:"' "Enter does not edit the snippet"
keys Enter
sleep 0.5
[ "$(snippets)" = "実装して|マージして|#{pane_id} を見て" ] ||
	fail "an unchanged edit changed the snippet: $(snippets)"
keys j d
wait_for '[ "$(snippets)" = "実装して|マージして" ]' \
	"d did not remove the snippet: $(snippets)"
keys Escape

# The board uses the snippets as they are now, on a card without a
# conversation.
CARD_ID=$($INNER display -p -t proj '#{@card_id}')
close_cards
wait_for 'screen | grep -q " board "' "the keys are not on the board after closing"
keys Enter
wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat"
screen | grep -q "マージして" || fail "the dialog does not show the added snippet"
screen | grep -q "レビューして" && fail "the dialog still shows the removed snippet"

# 新規チャット starts a new conversation even when one has started on the
# card while the dialog was open (as amux session start would).
W=$($INNER new-window -d -P -F '#{window_id}' -t proj "exec cat") ||
	fail "could not open a conversation on the card"
P=$($INNER display -p -t "$W" '#{pane_id}')
$INNER set -w -t "$W" @card_kind todo \; set -w -t "$W" @card_id "$CARD_ID" \; \
    set -w -t "$W" @card_pane "${P#%}" ||
	fail "could not put the conversation on the card"
keys Enter
wait_for '[ "$($INNER list-windows -t proj -F "#{@card_kind}" | grep -c .)" -eq 2 ]' \
	"新規チャット did not start a new conversation: $($INNER list-windows -t proj -F "#{@card_kind}")"
keys C-]
wait_for 'screen | grep -q " board "' "C-] did not come back to the board"

# Codex, Pi and dsh-tui start with the snippet as their first message.
snippet_starts()
{
	agent=$1
	printf '{"language": "ja", "agent": "%s", "snippets": ["実装して", "マージして"]}\n' "$1" \
		>"$CONF/settings.json"
	$INNER reload-settings || fail "reload-settings failed"
	close_cards
	keys Enter
	wait_for 'screen | grep -q "新規チャット"' "Enter does not offer a new chat for $1"
	keys Down Enter
	wait_for 'tail -1 "$HOME/$agent-args" 2>/dev/null | grep -q "<--> <実装して> $"' \
		"$1 did not start with the snippet: $(tail -1 "$HOME/$1-args" 2>/dev/null)"
	on_board "the keys left the board after a snippet started $1"
}
snippet_starts codex
snippet_starts pi
snippet_starts dsh-tui

# A TODO still named 指示待ち gives dsh-tui amux's patch before the snippet.
$TEST_AMUX_TODO add 1 "指示待ち" >/dev/null || fail "add failed"
wait_for 'screen | grep -q "指示待ち"' "the TODO 指示待ち is not shown"
keys k k k
: >"$HOME/dsh-tui-args"
snippet_starts dsh-tui
tail -1 "$HOME/dsh-tui-args" | grep -q "^<--patch> <[^>]*> <--> <実装して> \$" ||
	fail "dsh-tui lost its patch with the snippet: $(tail -1 "$HOME/dsh-tui-args")"

# A snippet with a newline, written by hand in settings.json, keeps to one row
# with the newline shown as ⏎, in the dialog and on the settings screen. The
# card the keys are on has a conversation, so close it to reach the dialog.
close_cards
printf '{"language": "ja", "snippets": ["一行目\\n二行目", "次の行"]}\n' >"$CONF/settings.json"
$INNER reload-settings || fail "reload-settings failed"
keys Enter
wait_for 'screen | grep -q "一行目⏎二行目"' \
	"the dialog does not show the newline as ⏎"
screen | grep -q "次の行" || fail "the dialog lacks the snippet after it"
keys Escape
keys , j j j
wait_for 'screen | grep -q "一行目⏎二行目"' \
	"スニペット does not show the newline as ⏎"
screen | grep -q "次の行" || fail "スニペット lacks the snippet after it"

# The key list of the settings screen shows Enter to edit a snippet.
$OUTER resize-window -t outer -y 60 || fail "resize-window failed"
keys j
wait_for 'screen | grep "スニペットを直す" | grep -q "Enter"' \
	"ショートカットキー does not list Enter to edit a snippet"
keys Escape

exit 0
