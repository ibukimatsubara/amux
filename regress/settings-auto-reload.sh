#!/bin/sh

# amux reads settings.json again by itself when the file changes, without
# reload-settings. A file that cannot be read as a JSON object keeps the
# settings in use (the defaults at start) and puts a warning in the header
# until a good file is read; reload-settings on a broken file does the same.

PATH=/bin:/usr/bin
TERM=screen
LC_ALL=C.UTF-8
export PATH TERM LC_ALL

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)

unset AMUX AMUX_PANE TMUX TMUX_PANE
DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
CONF=$HOME/.config/amux
mkdir -p "$CONF"
TMUX="$TEST_TMUX -Lsettings-reload -f/dev/null"

fail()
{
	echo "$*" >&2
	echo "--- header ---" >&2
	header >&2
	echo "--- keys ---" >&2
	$TMUX list-keys -T root 2>&1 | grep 'todo add' >&2
	exit 1
}

cleanup()
{
	$TMUX kill-server 2>/dev/null
	rm -rf "$DIR"
}
trap cleanup 0 1 15

# Write settings.json the way an editor saving a new file does.
write()
{
	printf '%s\n' "$1" >"$CONF/settings.json.new" &&
	    mv "$CONF/settings.json.new" "$CONF/settings.json"
}

header()
{
	$TMUX display-message -p '#{amux_header}'
}

# Whether "todo add" is bound to the key, and to no other.
bound()
{
	keys=$($TMUX list-keys -T root | grep ' todo add$' |
	    awk '{ print $(NF - 2) }')
	[ "$keys" = "$1" ]
}

warned()
{
	header | grep -q 'settings.json'
}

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

# A broken file at start uses the defaults and warns.
write '{"keys":'
$TMUX new-session -d -s main || exit 1
bound a || fail "a broken file at start did not use the default key"
warned || fail "no warning for a broken file at start"

write '{"keys":{"add":"F5"}}'
wait_for 'bound F5' "F5 is not bound after fixing the file"
warned && fail "warning shown for a good file"

# A change is read without reload-settings.
write '{"keys":{"add":"F6"}}'
wait_for 'bound F6' "the change to F6 was not read"

# A broken file keeps F6 and shows the warning.
write '{"keys":{"add":"F7"'
wait_for warned "no warning for a broken file"
bound F6 || fail "a broken file did not keep F6"

# Fixing it reads the new keys and takes the warning away.
write '{"keys":{"add":"F8"}}'
wait_for 'bound F8' "the fixed file was not read"
warned && fail "the warning stayed after the file was fixed"

for hooks in '{}' '[{"url":"https://:443/hook"}]' '["https://bad host/hook"]' \
    '[{"url":"https://example.org","events":"waiting"}]' \
    '[{"projects":["proj"]}]' '[{"url":"https://example.org","kinds":[1]}]'; do
	write "{\"webhooks\":$hooks}"
	$TMUX reload-settings || fail "reload-settings failed"
	warned || fail "no warning for $hooks"
	bound F8 || fail "invalid webhooks lost F8"
done

# reload-settings on a broken file keeps the settings too.
write '[1,'
wait_for warned "no warning for the second broken file"
$TMUX reload-settings || fail "reload-settings failed"
bound F8 || fail "reload-settings on a broken file did not keep F8"
warned || fail "reload-settings on a broken file took the warning away"

# A file that is JSON but not an object is broken as well.
write '[]'
$TMUX reload-settings || fail "reload-settings failed"
bound F8 || fail "an array did not keep F8"
warned || fail "no warning for an array"

# With no file at all, the defaults are used without a warning.
rm "$CONF/settings.json"
wait_for '! warned' "the warning stayed after the file was removed"
bound F8 && fail "F8 stayed after the file was removed"

# A file written in place again in the second it was read, at the same size,
# is still read.
printf '{"keys":{"add":"F5"}}\n' >"$CONF/settings.json"
$TMUX reload-settings || fail "reload-settings failed"
bound F5 || fail "F5 written in place was not read"
printf '{"keys":{"add":"F6"}}\n' >"$CONF/settings.json"
wait_for 'bound F6' "F6 written in place in the same second was not read"
exit 0
