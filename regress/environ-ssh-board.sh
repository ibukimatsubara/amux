#!/bin/sh

. ./regress-common.inc

PATH=/bin:/usr/bin
SHELL=/bin/sh
TERM=screen
LC_ALL=C.UTF-8
unset ENV
export SHELL TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
if [ -z "$TEST_AMUX_TODO" ]; then
	for build in release debug; do
		candidate=$(readlink -f "../todo-server/target/$build/amux-todo")
		[ -x "$candidate" ] && TEST_AMUX_TODO=$candidate && break
	done
fi
[ -x "$TEST_AMUX_TODO" ] || {
	echo "no amux-todo: build it with cargo build in todo-server" >&2
	exit 1
}

DIR=$(test_tmpdir) || exit 1
HOME=$DIR/home
TMUX_TMPDIR=$DIR
AMUX_GITHUB_SOCKET=$DIR/github.sock
AMUX_GITHUB_DB=$DIR/github.db
PATH=$DIR/bin:$(dirname "$TEST_AMUX_TODO"):$PATH
export HOME TMUX_TMPDIR AMUX_GITHUB_SOCKET AMUX_GITHUB_DB PATH
mkdir -p "$HOME/.config/amux" "$HOME/project" "$DIR/bin"
printf '{"language":"ja","agent":"agy"}\n' >"$HOME/.config/amux/settings.json"
INNER="$TEST_TMUX -Lboard-inner -f/dev/null"
OUTER="$TEST_TMUX -Lboard-outer -f/dev/null"

cat >"$DIR/bin/agy" <<'AGY'
#!/bin/sh
[ "${1-}" = models ] && exit 0
env | grep '^SSH_\(CLIENT\|CONNECTION\|TTY\)=' | sort >"$HOME/agy-env.tmp"
mv "$HOME/agy-env.tmp" "$HOME/agy-env"
while IFS= read -r line; do
	printf '%s\n' "$line" >>"$HOME/agy-input"
done
AGY
chmod +x "$DIR/bin/agy"

cleanup()
{
	stop_server $OUTER
	stop_server $INNER
	rm -rf "$DIR"
}
trap cleanup 0 1 15

fail()
{
	echo "$*" >&2
	exit 1
}

screen()
{
	$OUTER capture-pane -pt local
}

project_ready()
{
	$INNER has-session -t project 2>/dev/null
}

env SSH_CLIENT="10.0.0.1 50000 22" \
    SSH_CONNECTION="10.0.0.1 50000 10.0.0.2 22" SSH_TTY=/dev/pts/9 \
    $INNER new-session -d -s setup -x 160 -y 30 "exec sleep 1000" ||
    fail "could not start SSH server"
$INNER project add "$HOME/project" || fail "could not add project"
wait_until project_ready || fail "project did not load"
$INNER todo add "SSH environment check" || fail "could not add card"
$INNER todo add "SSH project check" --project project || fail "could not add project card"
$OUTER new-session -d -s local -x 160 -y 30 \
    "env -u SSH_CLIENT -u SSH_CONNECTION -u SSH_TTY $INNER new-session" ||
    fail "could not start local amux"
wait_for_output home $INNER list-clients -F '#{client_session}' ||
    fail "local client did not reach the home board"
wait_for_text "SSH environment check" screen || fail "card not shown on home"
$OUTER send-keys -t local Enter || fail "could not open card"
wait_until test -f "$HOME/agy-env" || fail "card did not start agy"
out=$(tr '\n' ' ' <"$HOME/agy-env")
[ -z "$out" ] || fail "local board card: agy sees SSH variables: '$out'"
$OUTER send-keys -t local -l "input accepted" || fail "could not type in agy"
$OUTER send-keys -t local Enter || fail "could not submit input to agy"
wait_for_text "input accepted" cat "$HOME/agy-input" ||
    fail "agy did not receive input"

$OUTER send-keys -t local C-] || fail "could not return to board"
$OUTER send-keys -t local ']' || fail "could not switch to project"
wait_for_output project $INNER list-clients -F '#{client_session}' ||
    fail "local client did not reach the project board"
wait_for_text "SSH project check" screen || fail "card not shown on project"
rm -f "$HOME/agy-env"
$OUTER send-keys -t local Enter || fail "could not open project card"
wait_until test -f "$HOME/agy-env" || fail "project card did not start agy"
out=$(tr '\n' ' ' <"$HOME/agy-env")
[ -z "$out" ] || fail "local project card: agy sees SSH variables: '$out'"
echo "PASS: local home and project cards start agy without SSH variables and accept input"
