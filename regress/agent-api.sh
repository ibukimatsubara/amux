#!/bin/sh

# Agents drive amux with "amux <object> <action> [--json]": help works without a
# server, cards, conversations, projects and schedules can be read and changed,
# errors come back as JSON with fixed exit codes, and "amux mcp" offers the
# same commands as MCP tools over stdio.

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
command -v python3 >/dev/null || PATH=$PATH:/usr/local/bin:/opt/homebrew/bin

DIR=$(mktemp -d) || exit 1
TMUX_TMPDIR=$DIR
HOME=$DIR/home
AMUX_GITHUB_SOCKET=$DIR/github.sock
export TMUX_TMPDIR HOME AMUX_GITHUB_SOCKET
mkdir -p "$HOME/.config/amux" "$HOME/proj" "$DIR/bin"
PROJ=$(cd "$HOME/proj" && pwd -P)
SOCKET=$DIR/amux-$(id -u)/todo.sock
AMUX="$TEST_TMUX -Lapi -f/dev/null"
TODO_PID=
FAKE_PID=

# A stand-in for Claude Code: it records its arguments and what it is typed.
cat >"$DIR/bin/claude" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$HOME/args-\$\$"
stty -echo -icanon min 1
exec cat >>"$HOME/in-\$\$"
EOF
chmod +x "$DIR/bin/claude"
# Stand-ins for Codex, Pi, agy and dsh-tui, recording their arguments the same
# way. Pi lists its models only once $HOME/pi-models exists, agy always lists
# one, and dsh-tui also records the HOME it runs with.
for a in codex pi agy dsh-tui; do
	cat >"$DIR/bin/$a" <<EOF
#!/bin/sh
case "$a \$1" in
"pi --list-models")
	echo "provider  model  context"
	[ -f "$HOME/pi-models" ] && echo "prov      m1     1M"
	exit 0;;
"agy models")
	printf 'agy-m1\tAgy M1\n'
	exit 0;;
esac
printf '%s\n' "\$HOME" >"$HOME/$a-home-\$\$"
printf '%s\n' "\$@" >"$HOME/$a-args-\$\$"
stty -echo -icanon min 1
exec cat >/dev/null
EOF
	chmod +x "$DIR/bin/$a"
done
PATH=$DIR/bin:$PATH
export PATH
# The models Codex lists, and the model dsh-tui's own /model picked.
mkdir -p "$HOME/.codex" "$HOME/.dsh-tui"
cat >"$HOME/.codex/models_cache.json" <<EOF
{"models":[{"slug":"gpt-test","display_name":"GPT Test","visibility":"list"}]}
EOF
cat >"$HOME/.dsh-tui/model.json" <<EOF
{"provider":"deepseek-official","model":"deepseek-v4.1-flash"}
EOF
echo '{"effort":"high"}' >"$HOME/.dsh-tui/effort.json"

fail()
{
	echo "$*" >&2
	echo "--- windows ---" >&2
	$AMUX list-windows -t proj -F '#{window_id} #{@card_kind} #{@card_id} #{@ai_state}' >&2
	exit 1
}

cleanup()
{
	$AMUX kill-server 2>/dev/null
	[ -n "$TODO_PID" ] && kill "$TODO_PID" 2>/dev/null
	[ -f "$DIR/todo.pid" ] && kill "$(cat "$DIR/todo.pid")" 2>/dev/null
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

# Whether a stand-in whose files start with $1 was started with the message $2,
# and its arguments, one per line in the list "a", pass the Python expression $3.
started()
{
	python3 - "$@" <<'EOF'
import glob, sys
prefix, message, expr = sys.argv[1:4]
for f in glob.glob(prefix + "*"):
    a = open(f).read().split("\n")[:-1]
    if message in a:
        sys.exit(0 if eval(expr) else 1)
sys.exit(1)
EOF
}

# Check a JSON document on stdin with a Python expression over "d".
check()
{
	python3 -c '
import json, sys
d = json.load(sys.stdin)
if not eval("(" + sys.argv[1] + ")"):
    print(json.dumps(d, ensure_ascii=False), file=sys.stderr)
    sys.exit(1)
' "$1"
}

# --- help needs no server ---

$AMUX help >"$DIR/help.txt" || fail "help failed"
for want in "session start" "session send" "session stop" "project list" \
    "schedule create" "todo list" "issue list" "pr show" \
    "claude mcp add amux -- amux mcp" "config.toml" "ssh"; do
	grep -q -- "$want" "$DIR/help.txt" || fail "help does not mention: $want"
done
$AMUX has-session 2>/dev/null && fail "help started a server"
$AMUX help --json | check 'd["api_version"] == 1 and
    {"session start", "session pending", "session cancel", "session send", "session stop", "session list",
     "session show", "project list", "project add", "todo list", "todo show",
     "issue list", "issue show", "pr list", "pr show", "schedule list",
     "schedule show", "schedule create", "schedule edit", "schedule enable",
     "schedule disable"} <= {c["name"] for c in d["commands"]}' ||
	fail "help --json does not list the commands"

# --- a project with a TODO, an issue and a PR ---

cat >"$DIR/fake-github.py" <<'EOF'
import os, socket, sys, threading, time
path = sys.argv[1]
delay_file = sys.argv[2]
cards = ('{"event":"cards","project":"1","banner":null,"cards":['
    '{"number":7,"kind":"issue","title":"Build the API","column":"implementation","issues":[],"pending":null,"failed":null,"state":"todo"},'
    '{"number":8,"kind":"pr","title":"Add the API","column":"review","issues":[7],"pending":null,"failed":null,"state":"review_waiting","ci":"success","conflict":"clean"},'
    '{"number":9,"kind":"pr","title":"Fold the API","column":"review","issues":[10],"pending":null,"failed":null,"state":"review_waiting","ci":"success","conflict":"clean"}'
    ']}\n').encode()
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen()
def serve(conn):
    f = conn.makefile("rwb", buffering=0)
    try:
        for line in f:
            if b'"subscribe"' in line:
                if os.path.exists(delay_file):
                    time.sleep(float(open(delay_file).read().strip()))
                f.write(cards)
            else:
                f.write(b'{"ok":true}\n')
    except OSError:
        pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
python3 "$DIR/fake-github.py" "$AMUX_GITHUB_SOCKET" "$DIR/github-delay" &
FAKE_PID=$!
$TEST_AMUX_TODO serve &
TODO_PID=$!
wait_for '[ -S "$SOCKET" ] && [ -S "$AMUX_GITHUB_SOCKET" ]' "servers did not start"

$AMUX new-session -d -s main -x 170 -y 30 "exec sleep 100" || exit 1
$AMUX project add "$HOME/proj" || fail "project add failed"
wait_for '$AMUX has-session -t proj 2>/dev/null' "no proj session"
$TEST_AMUX_TODO add 1 "Write the docs" >/dev/null || fail "todo add failed"
$TEST_AMUX_TODO add 1 "日本語の資料" >/dev/null || fail "todo add failed"

# --- projects ---

$AMUX project list --json | check "any(p['name'] == 'proj' and
    p['workspace'] == '$PROJ' and p['id'] == '1' for p in d['items'])" ||
	fail "project list does not return proj"
$AMUX project list | grep -q proj || fail "project list has no table"
out=$($AMUX project add "$HOME/nope" \; display-message -p after 2>&1)
[ $? -ne 0 ] || fail "a bad project add succeeded"
echo "$out" | grep -q after && fail "a bad project add ran the next command"

# --- cards ---

wait_for "$AMUX todo list --json | check \"any(t['title'] == 'Write the docs'
    for t in d['items'])\" 2>/dev/null" "todo list does not return the TODO"
TODO_ID=$($AMUX todo list --json | python3 -c '
import json, sys
print([t["id"] for t in json.load(sys.stdin)["items"]
    if t["title"] == "Write the docs"][0])')
$AMUX todo show "$TODO_ID" --json | check "d['title'] == 'Write the docs' and
    d['project']['name'] == 'proj' and d['board']['column'] == 'todo' and
    d['sessions'] == []" || fail "todo show is wrong"
wait_for "$AMUX issue list --json | check \"[i['number'] for i in
    d['items']] == [7, 10]\" 2>/dev/null" "issue list does not return #7 and #10"
$AMUX issue show 7 --project proj --json | check "d['title'] == 'Build the API'
    and d['board']['column'] == 'implementation' and d['ai'] is None" ||
	fail "issue show is wrong"
$AMUX issue show 10 --project proj --json | check "d['number'] == 10 and
    d['title'] == 'Fold the API'" ||
	fail "issue show does not find the Issue folded into a PR"
$AMUX pr list --project proj --json | check "[(p['number'], p['board']['column'],
    p['board']['status'], p['checks']['ci']) for p in d['items']] ==
    [(9, 'review', 'review_waiting', 'success'),
     (8, 'review', 'review_waiting', 'success')]" || fail "pr list is wrong"

env -u AMUX -u TMUX LC_ALL=C LANG=C LC_CTYPE=C \
    $AMUX todo list --json >"$DIR/utf8.json" ||
	fail "todo list --json failed under a non-UTF-8 locale"
python3 - "$DIR/utf8.json" <<'EOF' || fail "JSON output is not UTF-8"
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
assert "日本語の資料" in [t["title"] for t in d["items"]], d
EOF

# --- conversations ---

printf -- '- implement it\n' | $AMUX session start --project proj \
    --about issue:7 --message-stdin --json >"$DIR/start.json" ||
	fail "session start failed: $(cat "$DIR/start.json")"
check "d['id'].startswith('@') and d['ai']['state'] == 'working' and
    d['about']['kind'] == 'issue' and d['about']['number'] == 7 and
    d['agent'] == 'claude' and d['project']['name'] == 'proj'" \
    <"$DIR/start.json" || fail "session start returned the wrong session"
SID=$(python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])' \
    <"$DIR/start.json")
[ "$($AMUX display -p -t "$SID" '#{@card_kind} #{@card_id}')" = "issue 7" ] ||
	fail "the conversation is not on issue 7"
wait_for 'cat "$HOME"/args-* 2>/dev/null | grep -qx -- "- implement it"' \
    "Claude Code was not started with the message"
$AMUX issue show 7 --project proj --json | check "d['ai']['state'] ==
    'working' and [s['id'] for s in d['sessions']] == ['$SID']" ||
	fail "the issue does not show its new conversation at once"

$AMUX session list --json | check "[s['id'] for s in d['items']] == ['$SID']" ||
	fail "session list does not return the conversation"
$AMUX session show "$SID" --json | check "d['id'] == '$SID' and
    isinstance(d['screen'], str)" || fail "session show is wrong"

AGENT_PANE=$($AMUX display -p -t "$SID" '#{pane_id}')
PID=$($AMUX display -p -t "$SID" '#{pane_pid}')
$AMUX split-window -t "$SID" "exec cat >>'$HOME/shell-in'" ||
	fail "split-window failed"
SHELL_PANE=$($AMUX display -p -t "$SID" '#{pane_id}')
[ "$SHELL_PANE" != "$AGENT_PANE" ] ||
	fail "the split did not make the shell pane active"
printf 'and test it\n' | $AMUX session send "$SID" --message-stdin --json |
    check "d['id'] == '$SID'" || fail "session send failed"
wait_for 'grep -q "and test it" "$HOME/in-$PID"' "the message was not typed"
[ -f "$HOME/shell-in" ] && grep -q "and test it" "$HOME/shell-in" &&
	fail "session send typed into the shell pane"
$AMUX session stop "$SID" --json | check "d['id'] == '$SID'" ||
	fail "session stop failed"
wait_for 'grep -q "$(printf "\033")" "$HOME/in-$PID"' "stop did not press Escape"
[ -f "$HOME/shell-in" ] && grep -q "$(printf "\033")" "$HOME/shell-in" &&
	fail "session stop pressed Escape in the shell pane"
$AMUX has-session -t "$SID" 2>/dev/null || fail "stop closed the conversation"
$AMUX session show "$SID" --json | check "d['ai'] is None" ||
	fail "the stopped conversation still shows an AI state"

$AMUX kill-pane -t "$AGENT_PANE" || fail "kill-pane failed"
$AMUX session show "$SID" --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "show does not fail without the agent pane"
check "d['error'] == 'session_not_found'" <"$DIR/err.json" ||
	fail "show does not name a missing agent pane"
printf 'lost\n' | $AMUX session send "$SID" --message-stdin --json \
    >"$DIR/err.json"
[ $? -eq 3 ] || fail "send does not fail without the agent pane"
check "d['error'] == 'session_not_found'" <"$DIR/err.json" ||
	fail "send does not name a missing agent pane"
[ -f "$HOME/shell-in" ] && grep -q lost "$HOME/shell-in" &&
	fail "send fell back to the shell pane"
$AMUX session stop "$SID" --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "stop does not fail without the agent pane"
check "d['error'] == 'session_not_found'" <"$DIR/err.json" ||
	fail "stop does not name a missing agent pane"

# --- errors ---

$AMUX session show @999 --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing conversation does not exit 3"
check "d['error'] == 'session_not_found' and d['exitCode'] == 3" \
    <"$DIR/err.json" || fail "a missing conversation is not session_not_found"
$AMUX session start --project nope --about issue:7 --message-stdin --json \
    </dev/null >"$DIR/err.json"
rc=$?
[ $rc -eq 2 ] || [ $rc -eq 3 ] || fail "a bad session start did not fail"
check "d['error'] in ('missing_argument', 'project_not_found')" \
    <"$DIR/err.json" || fail "a bad session start has no error code"
$AMUX session bogus --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "an unknown action does not exit 2"
check "d['error'] == 'unknown_command'" <"$DIR/err.json" ||
	fail "an unknown action is not unknown_command"

# A conversation can start on an Issue that is only in a PR's issues.
printf -- '- fold it\n' | $AMUX session start --project proj \
    --about issue:10 --message-stdin --json >"$DIR/fold.json" ||
	fail "session start on a folded Issue failed: $(cat "$DIR/fold.json")"
check "d['about']['kind'] == 'issue' and d['about']['number'] == 10 and
    d['about']['title'] == 'Fold the API'" \
    <"$DIR/fold.json" || fail "session start on a folded Issue is wrong"
wait_for 'started "$HOME/args-" "- fold it" True' \
    "Claude Code was not started on the folded Issue"
started "$HOME/args-" "- fold it" '"--model" not in a' ||
	fail "a session start without --model gave Claude Code a model"

# --- choosing the agent and model (#67) ---

# --agent and --model pick them for this one conversation, with the names the
# settings use; the model reaches the agent's command line.
printf 'review it\n' | $AMUX session start --project proj --about pr:8 \
    --agent codex --model gpt-test --by Favi --message-stdin --json \
    >"$DIR/codex.json" ||
	fail "session start with codex failed: $(cat "$DIR/codex.json")"
check "d['agent'] == 'codex' and d['about']['kind'] == 'pr' and
    d['about']['number'] == 8" <"$DIR/codex.json" ||
	fail "session start with codex returned the wrong session"
CID=$(python3 -c 'import json,sys; print(json.load(sys.stdin)["id"])' \
    <"$DIR/codex.json")
[ "$($AMUX display -p -t "$CID" '#{@started_by}')" = Favi ] ||
	fail "--by is lost with --agent"
wait_for 'started "$HOME/codex-args-" "review it" True' \
    "Codex was not started with the message"
started "$HOME/codex-args-" "review it" \
    'a[a.index("-m") + 1] == "gpt-test" and a[a.index("--") + 1] == "review it"' ||
	fail "Codex was not given the model"

# --agent alone starts the agent on its own default model.
printf 'codex default\n' | $AMUX session start --project proj --about pr:8 \
    --agent codex --message-stdin --json | check "d['agent'] == 'codex'" ||
	fail "session start with --agent codex alone failed"
wait_for 'started "$HOME/codex-args-" "codex default" True' \
    "Codex was not started without a model"
started "$HOME/codex-args-" "codex default" '"-m" not in a' ||
	fail "Codex was given a model nobody asked for"

# --model alone is a Claude Code model.
printf 'claude opus\n' | $AMUX session start --project proj --about issue:7 \
    --model opus --message-stdin --json | check "d['agent'] == 'claude'" ||
	fail "session start with --model opus failed"
wait_for 'started "$HOME/args-" "claude opus" True' \
    "Claude Code was not started with --model opus"
started "$HOME/args-" "claude opus" 'a[a.index("--model") + 1] == "opus"' ||
	fail "Claude Code was not given the model"

# dsh-tui takes no model on its command line and runs on the one its own /model
# saved. With --model it runs on a HOME of its own whose .dsh-tui has every file
# but model.json, and a patch names the model; the DSH backend is opened, not
# one /kernel kept. A bare model name takes the provider /model saved.
for m in deepseek-v4.1-flash deepseek-official/deepseek-v4.1-flash; do
	printf 'widget %s\n' "$m" | $AMUX session start --project proj \
	    --about issue:7 --agent dsh-tui --model "$m" --message-stdin \
	    --json >"$DIR/dsh.json" ||
		fail "session start with dsh-tui and $m failed: $(cat "$DIR/dsh.json")"
	check "d['agent'] == 'dsh-tui'" <"$DIR/dsh.json" ||
		fail "session start with dsh-tui returned the wrong session"
	wait_for 'started "$HOME/dsh-tui-args-" "widget $m" True' \
	    "dsh-tui was not started with $m"
	started "$HOME/dsh-tui-args-" "widget $m" \
	    '"--model" not in a and "-m" not in a' ||
		fail "dsh-tui was given a model on its command line"
	started "$HOME/dsh-tui-args-" "widget $m" \
	    'a[a.index("--backend") + 1] == "dsh"' ||
		fail "dsh-tui was not told to open the DSH backend for $m"
done
printf 'widget default\n' | $AMUX session start --project proj --about issue:7 \
    --agent dsh-tui --message-stdin --json | check "d['agent'] == 'dsh-tui'" ||
	fail "session start with --agent dsh-tui alone failed"
wait_for 'started "$HOME/dsh-tui-args-" "widget default" True' \
    "dsh-tui was not started without a model"
started "$HOME/dsh-tui-args-" "widget default" '"--backend" not in a' ||
	fail "dsh-tui without --model did not keep its own backend"

# A combination that would start another model fails with the reason, and
# starts nothing.
WINDOWS=$($AMUX list-windows -t proj | wc -l | tr -d ' ')
bad_start()
{
	printf 'never\n' | $AMUX session start --project proj --about issue:7 \
	    "$@" --message-stdin --json >"$DIR/err.json"
	rc=$?
	[ $rc -eq 2 ] || fail "session start $* exited $rc, not 2"
	check "d['error'] == 'invalid_argument'" <"$DIR/err.json" ||
		fail "session start $* is not invalid_argument"
}
bad_start --agent dsh-tui --model deepseek-official/
bad_start --agent dsh-tui --model /deepseek-v4-pro
bad_start --agent codex --model gpt-nope
check "'gpt-test' in d['reason']" <"$DIR/err.json" ||
	fail "the Codex error does not name the models Codex offers"
bad_start --model gpt-test
check "'claude' in d['reason']" <"$DIR/err.json" ||
	fail "a --model without --agent does not say it is Claude Code's"
bad_start --agent nope
bad_start --agent pi --model prov/m
check "'reload-settings' in d['reason'] and 'Codex' not in d['reason']" \
    <"$DIR/err.json" ||
	fail "an empty Pi model list does not say how to read it again"
mv "$HOME/.dsh-tui/model.json" "$HOME/.dsh-tui/model.json.away"
bad_start --agent dsh-tui --model deepseek-v4.1-flash
mv "$HOME/.dsh-tui/model.json.away" "$HOME/.dsh-tui/model.json"
[ "$($AMUX list-windows -t proj | wc -l | tr -d ' ')" -eq "$WINDOWS" ] ||
	fail "a refused session start opened a window"

# The choice was for those conversations only: the next one is Claude Code
# again, with no model.
printf 'plain again\n' | $AMUX session start --project proj --about issue:7 \
    --message-stdin --json | check "d['agent'] == 'claude'" ||
	fail "a plain session start after --agent is not Claude Code"
wait_for 'started "$HOME/args-" "plain again" True' \
    "Claude Code was not started after --agent"
started "$HOME/args-" "plain again" '"--model" not in a' ||
	fail "a plain session start after --agent gave Claude Code a model"

# --- schedules ---

printf 'check the nightly build\n' | $AMUX schedule create --name nightly \
    --daily 08:00 --project proj --prompt-stdin --json |
    check "d['name'] == 'nightly' and 'enabled' not in d and
    d['projects'] == ['proj'] and d['trigger'] == {'daily': '08:00'}" ||
	fail "schedule create failed"
python3 -c '
import json, sys
s = [s for s in json.load(open(sys.argv[1]))["schedules"] if s["name"] == "nightly"]
assert s and s[0]["prompt"] == "check the nightly build", s
' "$HOME/.config/amux/schedules.json" || fail "schedule create did not save it"
$AMUX schedule list --json | check "'nightly' in [s['name'] for s in
    d['items']]" || fail "schedule list does not return it"
$AMUX schedule edit nightly --weekly "mon 09:00" --json |
    check "d['trigger'] == {'weekly': 'mon 09:00'} and
    d['prompt'] == 'check the nightly build'" || fail "schedule edit failed"
$AMUX schedule disable nightly --json >/dev/null 2>&1 &&
	fail "schedule disable without --project did not fail"
$AMUX schedule disable nightly --project proj --json |
    check "d['projects'] == [] and 'enabled' not in d" ||
	fail "schedule disable --project did not take proj out"
$AMUX schedule show nightly --json | check "d['projects'] == [] and
    d['trigger'] == {'weekly': 'mon 09:00'}" ||
	fail "schedule show does not see the edits"
$AMUX schedule enable nightly --project proj --json |
    check "d['projects'] == ['proj']" ||
	fail "schedule enable --project did not put proj in"
$AMUX schedule enable nightly --project proj --json |
    check "d['projects'] == ['proj']" ||
	fail "schedule enable --project twice added proj twice"
$AMUX schedule edit nightly --rename weekly --json | check "d['name'] ==
    'weekly'" || fail "schedule edit --rename failed"
$AMUX schedule edit weekly --rename nightly >/dev/null || fail "rename back failed"
$AMUX schedule edit nightly --rename --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "a missing --rename value does not exit 2"
check "d['error'] == 'missing_argument'" <"$DIR/err.json" ||
	fail "a missing --rename value is not missing_argument"
$AMUX schedule show nightly --json | check "d['name'] == 'nightly'" ||
	fail "a missing --rename value changed the schedule"
$AMUX schedule show nope --json >"$DIR/err.json"
[ $? -eq 3 ] || fail "a missing schedule does not exit 3"

# A schedule names its agent and model (#104); none means Claude Code with
# its own default model. Changing the agent drops the old agent's model, and
# an empty --model goes back to the default.
printf 'review\n' | $AMUX schedule create --name pick --daily 09:00 \
    --agent codex --model gpt-test --prompt-stdin --json |
    check "d['agent'] == 'codex' and d['model'] == 'gpt-test'" ||
	fail "schedule create does not take --agent and --model"
$AMUX schedule show pick --json | check "d['agent'] == 'codex' and
    d['model'] == 'gpt-test'" || fail "schedule show does not show the agent and model"
$AMUX schedule edit pick --model gpt-other --json |
    check "d['agent'] == 'codex' and d['model'] == 'gpt-other'" ||
	fail "schedule edit --model failed"
$AMUX schedule edit pick --agent codex --model gpt-keep >/dev/null || fail "setting a codex model failed"
$AMUX schedule edit pick --agent codex --json | check "d['model'] == 'gpt-keep'" ||
	fail "naming the same agent again dropped the model"
$AMUX schedule edit pick --agent pi --json |
    check "d['agent'] == 'pi' and 'model' not in d" ||
	fail "schedule edit --agent kept the old agent's model"
$AMUX schedule edit pick --model prov/m --json | check "d['model'] == 'prov/m'" ||
	fail "schedule edit --model for pi failed"
$AMUX schedule edit pick --model '' --json | check "'model' not in d" ||
	fail "an empty --model does not go back to the default"
$AMUX schedule edit pick --agent nope --json >"$DIR/err.json"
[ $? -eq 2 ] || fail "an agent amux does not know does not exit 2"
check "d['error'] == 'invalid_argument'" <"$DIR/err.json" ||
	fail "an agent amux does not know is not invalid_argument"
$AMUX schedule show pick --json | check "d['agent'] == 'pi'" ||
	fail "a bad --agent changed the schedule"
$AMUX schedule show nightly --json | check "'agent' not in d and 'model' not in d" ||
	fail "a schedule without --agent got an agent"

# --- MCP ---

PATH=$(dirname "$TEST_TMUX"):$PATH
mkdir -p "$HOME/dir;"
SEMI_DIR=$(cd "$HOME/dir;" && pwd -P)
cat >"$DIR/mcp.in" <<EOF
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"project_list","arguments":{}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"session_send","arguments":{"id":"@999","message":"hi"}}}
{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"schedule_edit","arguments":{"name":"nightly","rename":"daily"}}}
{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"project_add","arguments":{"dir":"$SEMI_DIR"}}}
{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"project_add","arguments":{"dir":""}}}
{"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"todo_list","arguments":{}}}
{"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"noseparator","arguments":{}}}
{"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"session_start","arguments":{"project":"proj","about":"pr:8","agent":"codex","model":"gpt-test","by":"Favi","message":"from mcp"}}}
{"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"session_start","arguments":{"project":"proj","about":"issue:7","agent":"codex","model":"gpt-nope","message":"never from mcp"}}}
EOF
env -u AMUX -u TMUX LC_ALL=C LANG=C LC_CTYPE=C \
    $AMUX mcp <"$DIR/mcp.in" >"$DIR/mcp.out" || fail "amux mcp failed"
python3 - "$DIR/mcp.out" "$SEMI_DIR" <<'EOF' || fail "amux mcp answered wrongly: $(cat "$DIR/mcp.out")"
import json, sys
r = {m["id"]: m for m in map(json.loads, open(sys.argv[1])) if "id" in m}
assert set(r) == {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, r
assert r[1]["result"]["serverInfo"]["name"] == "amux"
tools = {t["name"]: t for t in r[2]["result"]["tools"]}
assert {"session_start", "session_send", "session_stop", "project_list",
        "schedule_edit", "todo_list", "session_pending", "session_cancel"} <= set(tools)
assert "message" in tools["session_start"]["inputSchema"]["properties"]
assert "message" in tools["session_start"]["inputSchema"]["required"]
assert "by" in tools["session_start"]["inputSchema"]["properties"]
assert "by" not in tools["session_start"]["inputSchema"]["required"]
for name in ("agent", "model", "delay", "at"):
    assert name in tools["session_start"]["inputSchema"]["properties"], name
    assert name not in tools["session_start"]["inputSchema"]["required"], name
out = json.loads(r[3]["result"]["content"][0]["text"])
assert [p["name"] for p in out["items"]] == ["proj"], out
assert not r[3]["result"].get("isError")
assert r[4]["result"]["isError"] is True
assert "session_not_found" in r[4]["result"]["content"][0]["text"]
assert {"name", "rename"} <= set(tools["schedule_edit"]["inputSchema"]["properties"])
assert json.loads(r[5]["result"]["content"][0]["text"])["name"] == "daily", r[5]

# A trailing semicolon is data, not the start of another command.
assert not r[6]["result"].get("isError"), r[6]
out = json.loads(r[6]["result"]["content"][0]["text"])
assert out["workspace"] == sys.argv[2] and out["created"] is True, out
# An empty argument is an error with the call's id, not a parse error.
assert r[7]["result"]["isError"] is True, r[7]
assert "invalid_argument" in r[7]["result"]["content"][0]["text"], r[7]
# JSON keeps UTF-8 even when the client's locale is not UTF-8.
out = json.loads(r[8]["result"]["content"][0]["text"])
assert "日本語の資料" in [t["title"] for t in out["items"]], out
assert r[9]["error"]["message"] == "unknown tool", r[9]
# session_start takes the agent and model as the CLI does.
assert not r[10]["result"].get("isError"), r[10]
assert json.loads(r[10]["result"]["content"][0]["text"])["agent"] == "codex", r[10]
assert r[11]["result"]["isError"] is True, r[11]
assert "invalid_argument" in r[11]["result"]["content"][0]["text"], r[11]
assert "gpt-test" in r[11]["result"]["content"][0]["text"], r[11]
EOF
wait_for 'started "$HOME/codex-args-" "from mcp" True' \
    "session_start over MCP did not start Codex"
started "$HOME/codex-args-" "from mcp" 'a[a.index("-m") + 1] == "gpt-test"' ||
	fail "session_start over MCP did not give Codex the model"
started "$HOME/codex-args-" "never from mcp" True &&
	fail "a refused session_start over MCP started Codex"

bad_start --delay 0s
bad_start --delay -1m
bad_start --delay 30min
bad_start --delay 999999999999999999999h
bad_start --at 2000-01-01T00:00Z
bad_start --at 2099-02-29T16:00+09:00
bad_start --at 2099-01-01T16:00+25:00
bad_start --delay 30m --at 2099-01-01T16:00+09:00

env -u AMUX -u TMUX -u AMUX_BY python3 - "$HOME" $AMUX <<'EOF' || fail "scheduled session start"
import datetime, json, pathlib, subprocess, sys, time
home, *cmd = sys.argv[1:]

def cli(*args, message=""):
    return json.loads(subprocess.check_output(cmd + ["session", *args, "--json"],
                                              input=message, text=True))

def mcp(action, error=False, **args):
    requests = [{"id": 1, "method": "initialize", "params": {
        "protocolVersion": "2025-06-18", "capabilities": {},
        "clientInfo": {"name": "scheduler", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {
            "name": "session_" + action, "arguments": args}}]
    data = "".join(json.dumps(dict(r, jsonrpc="2.0")) + "\n" for r in requests)
    out = subprocess.check_output(cmd + ["mcp"], input=data, text=True)
    result = json.loads(out.splitlines()[-1])["result"]
    assert bool(result.get("isError")) == error, result
    if not error:
        return json.loads(result["content"][0]["text"])

def starts(message):
    return [p.read_text().splitlines() for p in pathlib.Path(home).glob("codex-args-*")
            if message in p.read_text().splitlines()]

args = dict(project="proj", about="issue:7", agent="codex", model="gpt-test")
later = cli("start", "--project", "proj", "--about", "issue:7", "--delay", "30m",
            "--message-stdin", message="later")
assert later["id"] in [r["id"] for r in mcp("pending")["items"]]
mcp("cancel", id=later["id"])
for invalid in ({"delay": None}, {"at": False}, {"delay": "bad"}):
    mcp("start", error=True, **args, **invalid, message="invalid reservation")
at = "2099-12-20T16:00+09:00"
future = mcp("start", **args, at=at, message="future")
assert datetime.datetime.fromisoformat(future["at"].replace("Z", "+00:00")) == datetime.datetime.fromisoformat(at)
cli("cancel", future["id"])
cancelled = mcp("start", **args, delay="1s", message="cancelled")
cli("cancel", cancelled["id"])
mcp("cancel", error=True, id=cancelled["id"])
now = time.monotonic()
one = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
          "--model", "gpt-test", "--by", "scheduled-bot", "--delay", "2s",
          "--message-stdin", message="scheduled once")
due = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=4)
two = mcp("start", **args, at=due.isoformat(timespec="seconds"), message="scheduled twice")
assert {r["id"] for r in cli("pending")["items"]} == {one["id"], two["id"]}
assert not starts("scheduled once") and not starts("scheduled twice")
route = pathlib.Path(home) / ".dsh-tui/model.json"
original = route.read_text()
mcp("start", project="proj", about="issue:7", agent="dsh-tui", model="deepseek-v4-pro",
    delay="1s", message="scheduled provider", by="route-test")
route.write_text('{"provider":"another","model":"another"}')
time.sleep(max(0, 1.5 - (time.monotonic() - now)))
assert not starts("scheduled once")
time.sleep(3.5)
route.write_text(original)
argv, = [p.read_text().splitlines() for p in pathlib.Path(home).glob("dsh-tui-args-*")
         if "scheduled provider" in p.read_text().splitlines()]
assert any('provider: "deepseek-official"' in pathlib.Path(argv[i + 1]).read_text()
           for i, arg in enumerate(argv) if arg == "--patch"), "scheduled provider changed"
assert not cli("pending")["items"]
for msg in ("invalid reservation", "cancelled", "future"):
    assert not starts(msg), msg
for msg in ("scheduled once", "scheduled twice"):
    argv, = starts(msg)
    assert argv[argv.index("-m") + 1] == "gpt-test", argv
by = subprocess.check_output(cmd + ["list-windows", "-t", "proj", "-F", "#{@started_by}"],
                             text=True).splitlines()
assert by.count("scheduled-bot") == by.count("scheduler") == 1, by
mcp("cancel", error=True, id=one["id"])
EOF

env -u AMUX -u TMUX -u AMUX_BY python3 - "$HOME" "$DIR" "$TEST_AMUX_TODO" "$SOCKET" "$TODO_PID" $AMUX <<'EOF' || fail "pending session persistence"
import datetime, json, os, pathlib, signal, stat, subprocess, sys, time
home, workdir, todo_bin, todo_sock, initial_todo_pid, *cmd = sys.argv[1:]
home_path = pathlib.Path(home)
delay_file = pathlib.Path(workdir) / "github-delay"
todo_pid_file = pathlib.Path(workdir) / "todo.pid"
todo_procs = []
first_todo_pid = int(initial_todo_pid)

def wait_pid_gone(pid):
    for _ in range(100):
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return
        time.sleep(0.05)

def stop_todos():
    global first_todo_pid
    if first_todo_pid is not None:
        try:
            os.kill(first_todo_pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        wait_pid_gone(first_todo_pid)
        first_todo_pid = None
    while todo_procs:
        proc = todo_procs.pop()
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()

def run_amux(*args, check=True, input_text=None):
    return subprocess.run(cmd + list(args), input=input_text, text=True,
                          capture_output=True, check=check)

def cli(*args, message=""):
    return json.loads(subprocess.check_output(cmd + ["session", *args, "--json"],
                                              input=message, text=True))

def mcp(action, error=False, **args):
    requests = [{"id": 1, "method": "initialize", "params": {
        "protocolVersion": "2025-06-18", "capabilities": {},
        "clientInfo": {"name": "persist-mcp", "version": "1"}}},
        {"method": "notifications/initialized"},
        {"id": 2, "method": "tools/call", "params": {
            "name": "session_" + action, "arguments": args}}]
    data = "".join(json.dumps(dict(r, jsonrpc="2.0")) + "\n" for r in requests)
    out = subprocess.check_output(cmd + ["mcp"], input=data, text=True)
    result = json.loads(out.splitlines()[-1])["result"]
    assert bool(result.get("isError")) == error, result
    if not error:
        return json.loads(result["content"][0]["text"])

def restart():
    run_amux("kill-server", check=False)
    for _ in range(100):
        if run_amux("has-session", check=False).returncode != 0:
            break
        time.sleep(0.05)
    stop_todos()
    pathlib.Path(todo_sock).unlink(missing_ok=True)
    proc = subprocess.Popen([todo_bin, "serve"],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    todo_procs.append(proc)
    todo_pid_file.write_text(str(proc.pid), encoding="utf-8")
    for _ in range(100):
        if os.path.exists(todo_sock):
            break
        time.sleep(0.05)
    else:
        raise AssertionError("restarted amux-todo did not create socket")
    run_amux("new-session", "-d", "-s", "main", "-x", "170", "-y", "30", "exec sleep 100")
    for _ in range(100):
        if run_amux("has-session", "-t", "proj", check=False).returncode == 0:
            break
        time.sleep(0.05)
    else:
        raise AssertionError("proj session did not return after restart")

def wait_until(pred, msg, timeout=10.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if pred():
            return
        time.sleep(0.05)
    raise AssertionError(msg)

def pending_file_path():
    sock = run_amux("display", "-p", "#{socket_path}").stdout.strip()
    assert sock, "empty socket_path"
    return home_path / ".local/state/amux/pending" / (sock.encode("utf-8").hex() + ".json")

def read_persisted(path):
    return json.loads(path.read_text(encoding="utf-8"))

def starts(prefix, message):
    return [p.read_text(encoding="utf-8") for p in home_path.glob(prefix + "*")
            if message in p.read_text(encoding="utf-8")]

def messages():
    return run_amux("show-messages", check=False).stdout

pending_path = pending_file_path()
pending_dir = pending_path.parent
other_path = pending_dir / (b"/tmp/other-amux-socket".hex() + ".json")
other_body = json.dumps({"items": [{
    "id": "other-server-1",
    "due_sec": int(time.time()) + 3600,
    "due_usec": 0,
    "clock": "at",
    "project_id": 1,
    "project": "proj",
    "kind": "issue",
    "number": 7,
    "agent": "codex",
    "by": "other",
    "message": "belongs to another server",
}]})

p_delay = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
              "--model", "gpt-test", "--by", "persist-bot", "--delay", "30m",
              "--message-stdin", message="kept delay")
p_at = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
           "--at", "2099-12-20T16:00+09:00", "--message-stdin", message="kept at null model")
assert p_at["model"] is None, p_at
rich_msg = "日本語の予約\n\"quote\" \\slash"
p_mcp = mcp("start", project="proj", about="issue:7", agent="codex", model="gpt-test",
            delay="3s", message=rich_msg)
p_cancel = mcp("start", project="proj", about="issue:7", agent="codex", model="gpt-test",
               delay="30m", message="cancelled before restart")
cli("cancel", p_cancel["id"])

route_file = home_path / ".dsh-tui/model.json"
orig_route = route_file.read_text(encoding="utf-8")
p_dsh = mcp("start", project="proj", about="issue:7", agent="dsh-tui",
            model="deepseek-v4-pro", delay="3s", message="persisted dsh route", by="route-persist")
route_file.write_text('{"provider":"another","model":"another"}', encoding="utf-8")

wait_until(lambda: pending_path.exists() and len(read_persisted(pending_path)["items"]) == 4,
           "pending file did not record 4 live reservations")
assert stat.S_IMODE(pending_dir.stat().st_mode) == 0o700, oct(pending_dir.stat().st_mode)
assert stat.S_IMODE(pending_path.stat().st_mode) == 0o600, oct(pending_path.stat().st_mode)
other_path.write_text(other_body, encoding="utf-8")

restart()
restored = {r["id"]: r for r in cli("pending")["items"]}
assert set(restored) == {p_delay["id"], p_at["id"], p_mcp["id"], p_dsh["id"]}, restored
assert "other-server-1" not in restored
assert restored[p_delay["id"]]["model"] == "gpt-test"
assert restored[p_delay["id"]]["by"] == "persist-bot"
assert restored[p_at["id"]]["model"] is None
assert restored[p_at["id"]]["at"] == p_at["at"]
assert restored[p_mcp["id"]]["by"] == "persist-mcp"
assert other_path.read_text(encoding="utf-8") == other_body

wait_until(lambda: starts("codex-args-", rich_msg) and starts("dsh-tui-args-", "persisted dsh route"),
           "restored reservations did not launch")
route_file.write_text(orig_route, encoding="utf-8")
assert len(starts("codex-args-", rich_msg)) == 1, "rich message did not round-trip intact"
dsh_argv = starts("dsh-tui-args-", "persisted dsh route")[0].splitlines()
assert any('provider: "deepseek-official"' in pathlib.Path(dsh_argv[i + 1]).read_text()
           for i, arg in enumerate(dsh_argv) if arg == "--patch"), "restored dsh provider changed"
wait_until(lambda: {r["id"] for r in read_persisted(pending_path)["items"]} == {p_delay["id"], p_at["id"]},
           "launched reservations were not deleted from pending file")

restart()
assert {r["id"] for r in cli("pending")["items"]} == {p_delay["id"], p_at["id"]}
assert len(starts("codex-args-", rich_msg)) == 1, "launched reservation fired twice after restart"
cli("cancel", p_delay["id"])
cli("cancel", p_at["id"])
wait_until(lambda: read_persisted(pending_path)["items"] == [],
           "cancelled reservations were not removed from pending file")

expired_id = "expired-persist-1"
pending_path.write_text(json.dumps({"items": [{
    "id": expired_id,
    "due_sec": int(time.time()) - 60,
    "due_usec": 0,
    "clock": "at",
    "project_id": 1,
    "project": "proj",
    "kind": "issue",
    "number": 7,
    "agent": "codex",
    "by": "expire-test",
    "message": "expired must not run",
}]}), encoding="utf-8")
os.chmod(pending_path, 0o600)
restart()
assert not cli("pending")["items"]
assert not starts("codex-args-", "expired must not run")
wait_until(lambda: read_persisted(pending_path)["items"] == [],
           "expired reservation was not deleted from pending file")
msgs = messages()
assert expired_id in msgs and "expired" in msgs, msgs

delay_file.write_text("2.5\n", encoding="utf-8")
try:
    p_sync = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "1s", "--message-stdin",
                 message="wait for github sync")
    wait_until(lambda: any(r["id"] == p_sync["id"] for r in read_persisted(pending_path)["items"]),
               "sync test reservation was not saved")
    restart()
    time.sleep(1.5)
    assert any(r["id"] == p_sync["id"] for r in cli("pending")["items"]), \
        "restored reservation was dropped before GitHub cards loaded"
    wait_until(lambda: starts("codex-args-", "wait for github sync"),
               "restored reservation did not launch after delayed GitHub sync", timeout=8.0)
    wait_until(lambda: read_persisted(pending_path)["items"] == [],
               "sync test reservation stayed in pending file after launch")
finally:
    delay_file.unlink(missing_ok=True)

p_exit = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
             "--model", "gpt-test", "--delay", "1s", "--message-stdin",
             message="must survive exiting server")
wait_until(lambda: any(r["id"] == p_exit["id"] for r in read_persisted(pending_path)["items"]),
           "exit test reservation was not saved")
run_amux("run-shell", "-b", "sleep 2")
run_amux("kill-server")
for _ in range(100):
    if run_amux("has-session", check=False).returncode != 0:
        break
    time.sleep(0.05)
time.sleep(2.2)
assert any(r["id"] == p_exit["id"] for r in read_persisted(pending_path)["items"]), \
    "exiting server deleted pending reservation on timer tick"
assert not starts("codex-args-", "must survive exiting server")
restart()
assert not cli("pending")["items"]
assert p_exit["id"] in messages() and "expired" in messages(), messages()

corrupt_backup = pathlib.Path(str(pending_path) + ".corrupt")
corrupt_backup.unlink(missing_ok=True)
pending_path.write_text("{broken", encoding="utf-8")
os.chmod(pending_path, 0o600)
restart()
assert not cli("pending")["items"]
assert corrupt_backup.read_text(encoding="utf-8") == "{broken"
assert "could not load scheduled starts" in messages(), messages()

if os.geteuid() != 0:
    corrupt_backup.unlink(missing_ok=True)
    pending_path.write_text('{"items":[]}', encoding="utf-8")
    os.chmod(pending_path, 0o000)
    try:
        restart()
        assert not cli("pending")["items"]
        assert not corrupt_backup.exists(), "unreadable file was treated as corrupt"
        assert "could not read scheduled starts" in messages(), messages()
    finally:
        os.chmod(pending_path, 0o600)

    secret_msg = "do-not-leak-message-body"
    p_fail = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message=secret_msg)
    wait_until(lambda: any(r["id"] == p_fail["id"] for r in read_persisted(pending_path)["items"]),
               "save-failure test reservation was not saved")
    os.chmod(pending_dir, 0o500)
    try:
        cli("cancel", p_fail["id"])
        wait_until(lambda: "could not save scheduled starts" in messages(),
                   "save failure was not logged")
        assert secret_msg not in messages(), "message body leaked into show-messages"
    finally:
        os.chmod(pending_dir, 0o700)
    restart()
    assert not cli("pending")["items"], "cancelled reservation came back after save failure"
    assert read_persisted(pending_path)["items"] == []

def server_pid():
    return int(run_amux("display", "-p", "#{pid}").stdout.strip())

def writer_pids():
    spid = server_pid()
    try:
        sexe = os.readlink(f"/proc/{spid}/exe")
    except OSError:
        return []
    found = []
    for entry in pathlib.Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        cpid = int(entry.name)
        if cpid == spid:
            continue
        try:
            stat_text = (entry / "stat").read_text(encoding="utf-8")
            ppid = int(stat_text.rsplit(")", 1)[1].split()[1])
            if ppid == spid and os.readlink(entry / "exe") == sexe:
                found.append(cpid)
        except OSError:
            continue
    return found

def todo_rpc(req):
    import socket as sock_mod
    with sock_mod.socket(sock_mod.AF_UNIX, sock_mod.SOCK_STREAM) as s:
        s.connect(todo_sock)
        s.sendall((json.dumps(req) + "\n").encode("utf-8"))
        buf = b""
        while b"\n" not in buf:
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
    resp = json.loads(buf.decode("utf-8").splitlines()[0])
    assert resp.get("ok"), (req, resp)
    return resp

def project_id(name):
    for p in todo_rpc({"op": "list_projects"})["projects"]:
        if p["name"] == name:
            return p["id"]
    raise AssertionError(f"project not found: {name}")

if pathlib.Path("/proc").is_dir():
    w_list = writer_pids()
    assert len(w_list) == 1, f"expected one async pending writer child, got {w_list}"
    wpid = w_list[0]
    bulk_ids = []
    os.kill(wpid, signal.SIGSTOP)
    try:
        for i in range(20):
            body = f"bulk-{i}-" + ("x" * 1024)
            p = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                    "--model", "gpt-test", "--delay", "30m", "--message-stdin", message=body)
            bulk_ids.append(p["id"])
        listed = {r["id"] for r in cli("pending")["items"]}
        assert set(bulk_ids).issubset(listed), listed
        cli("cancel", bulk_ids.pop())
    finally:
        os.kill(wpid, signal.SIGCONT)
    wait_until(lambda: set(bulk_ids).issubset({r["id"] for r in read_persisted(pending_path)["items"]}),
               "paused writer did not flush bulk reservations after SIGCONT")
    for bid in bulk_ids:
        cli("cancel", bid)
    wait_until(lambda: read_persisted(pending_path)["items"] == [],
               "bulk cancelled reservations remained in pending file")

if os.geteuid() != 0:
    old_live = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                   "--model", "gpt-test", "--delay", "8s", "--message-stdin",
                   message="old live recovered without restart")
    old_keep = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                   "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                   message="old keep secret body")
    wait_until(lambda: {r["id"] for r in read_persisted(pending_path)["items"]} ==
               {old_live["id"], old_keep["id"]},
               "old reservations were not saved before unreadable restart")
    os.chmod(pending_path, 0o000)
    try:
        restart()
        assert not cli("pending")["items"]
        assert not corrupt_backup.exists()
        new_blocked = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                          "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                          message="new while unreadable secret")
        wait_until(lambda: "could not save scheduled starts" in messages(),
                   "save failure during unreadable file was not logged")
        assert "new while unreadable secret" not in messages()
    finally:
        os.chmod(pending_path, 0o600)
    saved_after_unreadable = {r["id"] for r in read_persisted(pending_path)["items"]}
    assert {old_live["id"], old_keep["id"]}.issubset(saved_after_unreadable), saved_after_unreadable
    wait_until(lambda: {old_keep["id"], new_blocked["id"]}.issubset(
        {r["id"] for r in cli("pending")["items"]}),
        "existing reservations were not restored into parent timers after permission recovery without new changes",
        timeout=8.0)
    new_ok = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message="new after permission restored")
    wait_until(lambda: {old_keep["id"], new_blocked["id"], new_ok["id"]}.issubset(
        {r["id"] for r in cli("pending")["items"]}),
        "existing reservations were not restored into parent timers after permission recovery")
    wait_until(lambda: starts("codex-args-", "old live recovered without restart"),
               "recovered reservation did not fire without another restart", timeout=14.0)
    wait_until(lambda: {old_keep["id"], new_blocked["id"], new_ok["id"]} ==
               {r["id"] for r in read_persisted(pending_path)["items"]},
               "merged reservations were not persisted accurately")
    for rid in (old_keep["id"], new_blocked["id"], new_ok["id"]):
        cli("cancel", rid)
    wait_until(lambda: read_persisted(pending_path)["items"] == [],
               "recovered reservations were not deleted after cancel")

if os.geteuid() != 0:
    corrupt_backup.unlink(missing_ok=True)
    pending_path.write_text("{broken-keep", encoding="utf-8")
    os.chmod(pending_path, 0o600)
    os.chmod(pending_dir, 0o500)
    try:
        restart()
        assert not cli("pending")["items"]
        assert not corrupt_backup.exists()
        assert "could not load scheduled starts" in messages(), messages()
        assert pending_path.read_text(encoding="utf-8") == "{broken-keep"
    finally:
        os.chmod(pending_dir, 0o700)
    p_after_corrupt = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                          "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                          message="saved after corrupt backup recovered")
    wait_until(lambda: corrupt_backup.exists() and pending_path.exists() and any(
        r["id"] == p_after_corrupt["id"] for r in read_persisted(pending_path)["items"]),
        "writer did not move corrupt file aside and save new reservation after permission recovery",
        timeout=8.0)
    assert corrupt_backup.read_text(encoding="utf-8") == "{broken-keep"
    restart()
    assert any(r["id"] == p_after_corrupt["id"] for r in cli("pending")["items"]), \
        "reservation saved after corrupt recovery vanished on restart"
    cli("cancel", p_after_corrupt["id"])
    wait_until(lambda: read_persisted(pending_path)["items"] == [],
               "after-corrupt reservation was not removed on cancel")

if pathlib.Path("/proc").is_dir():
    p_kill = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message="cancel after writer crash")
    wait_until(lambda: any(r["id"] == p_kill["id"] for r in read_persisted(pending_path)["items"]),
               "writer-crash reservation was not saved")
    w_list = writer_pids()
    assert len(w_list) == 1, w_list
    os.kill(w_list[0], signal.SIGKILL)
    wait_pid_gone(w_list[0])
    wait_until(lambda: "writer exited unexpectedly" in messages(),
               "writer crash was not logged")
    cli("cancel", p_kill["id"])
    restart()
    assert not cli("pending")["items"], "cancelled reservation came back after writer crash"
    assert read_persisted(pending_path)["items"] == []

    p_flush_kill = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                       "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                       message="cancel during flush writer crash")
    wait_until(lambda: any(r["id"] == p_flush_kill["id"] for r in read_persisted(pending_path)["items"]),
               "flush-crash reservation was not saved")
    w_list = writer_pids()
    assert len(w_list) == 1, w_list
    wpid = w_list[0]
    os.kill(wpid, signal.SIGSTOP)
    cli("cancel", p_flush_kill["id"])
    killer = subprocess.Popen(cmd + ["kill-server"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.2)
    os.kill(wpid, signal.SIGKILL)
    killer.wait(timeout=10)
    restart()
    assert not cli("pending")["items"], "cancelled reservation came back after writer died during flush"
    assert read_persisted(pending_path)["items"] == []

    old_f7 = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message="must survive flush retry after L")
    wait_until(lambda: any(r["id"] == old_f7["id"] for r in read_persisted(pending_path)["items"]),
               "f7 old reservation was not saved")
    os.chmod(pending_path, 0o000)
    try:
        restart()
        assert not cli("pending")["items"]
        w_list = writer_pids()
        assert len(w_list) == 1, w_list
        wpid = w_list[0]
        os.kill(wpid, signal.SIGSTOP)
        new_f7_ids = []
        for i in range(60):
            p = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                    "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                    message=f"f7-new-{i}-" + ("z" * 4096))
            new_f7_ids.append(p["id"])
        os.chmod(pending_path, 0o600)
        spid = server_pid()
        orig_ino = pending_path.stat().st_ino
        killer = subprocess.Popen(cmd + ["kill-server"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(0.15)
        os.kill(wpid, signal.SIGCONT)
        killed_mid_flush = False
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            try:
                cur_ino = pending_path.stat().st_ino
            except OSError:
                continue
            if cur_ino != orig_ino:
                time.sleep(0.005)
                try:
                    os.kill(wpid, signal.SIGKILL)
                    killed_mid_flush = True
                except ProcessLookupError:
                    pass
                break
            try:
                os.kill(spid, 0)
            except ProcessLookupError:
                break
        killer.wait(timeout=10)
        wait_pid_gone(spid)
    finally:
        if pending_path.exists():
            os.chmod(pending_path, 0o600)
    assert killed_mid_flush, "did not hit mid-flush window after L recovery"
    restart()
    after_f7 = {r["id"] for r in cli("pending")["items"]}
    assert old_f7["id"] in after_f7, f"old reservation lost on flush retry after L: {len(after_f7)} items"
    for rid in list(after_f7):
        cli("cancel", rid)
    wait_until(lambda: read_persisted(pending_path)["items"] == [],
               "f7 cleanup failed")

if os.geteuid() != 0:
    os.chmod(pending_dir, 0o500)
    try:
        for i in range(40):
            p = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                    "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                    message=f"err-flood-{i}-" + ("y" * 512))
            cli("cancel", p["id"])
        wait_until(lambda: "could not save scheduled starts" in messages(),
                   "repeated save failure was not logged")
        run_amux("kill-server")
        for _ in range(100):
            if run_amux("has-session", check=False).returncode != 0:
                break
            time.sleep(0.05)
        else:
            raise AssertionError("server deadlocked on shutdown after repeated save failures")
    finally:
        os.chmod(pending_dir, 0o700)
    restart()

proj_id = project_id("proj")
proj2_dir = home_path / "proj2"
proj2_dir.mkdir(exist_ok=True)
run_amux("project", "add", str(proj2_dir))
wait_until(lambda: any(p["name"] == "proj2" for p in todo_rpc({"op": "list_projects"})["projects"]),
           "proj2 was not registered")
proj2_id = project_id("proj2")

moved = todo_rpc({"op": "add", "project_id": proj_id, "title": "move me"})["todo"]
wait_until(lambda: any(t["id"] == str(moved["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
    "movable TODO did not appear in proj")
p_move = cli("start", "--project", "proj", "--about", f"todo:{moved['id']}", "--agent", "codex",
             "--model", "gpt-test", "--delay", "30m", "--message-stdin",
             message="survive project move")
todo_rpc({"op": "set_project", "id": moved["id"], "project_id": proj2_id})
wait_until(lambda: any(t["id"] == str(moved["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj2", "--json").stdout)["items"]),
    "movable TODO did not move to proj2")
time.sleep(0.3)
assert any(r["id"] == p_move["id"] for r in cli("pending")["items"]), \
    "moving TODO to another project cancelled its reservation"
todo_rpc({"op": "set_project", "id": moved["id"], "project_id": proj_id})
wait_until(lambda: any(t["id"] == str(moved["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
    "movable TODO did not move back to proj")
cli("cancel", p_move["id"])

w_move_del = todo_rpc({"op": "add", "project_id": proj_id, "title": "指示待ち", "waiting": True})["todo"]
wait_until(lambda: any(t["id"] == str(w_move_del["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
    "move-delete waiting TODO did not appear")
p_move_del = cli("start", "--project", "proj", "--about", f"todo:{w_move_del['id']}", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message="cancel after move and delete")
todo_rpc({"op": "set_project", "id": w_move_del["id"], "project_id": proj2_id})
wait_until(lambda: any(t["id"] == str(w_move_del["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj2", "--json").stdout)["items"]),
    "move-delete TODO did not move to proj2")
todo_rpc({"op": "discard_waiting", "id": w_move_del["id"]})
wait_until(lambda: all(r["id"] != p_move_del["id"] for r in cli("pending")["items"]),
           "discarding moved TODO in destination project did not cancel its reservation")
assert p_move_del["id"] in messages() and "todo was removed" in messages(), messages()

w_live = todo_rpc({"op": "add", "project_id": proj_id, "title": "指示待ち", "waiting": True})["todo"]
wait_until(lambda: any(t["id"] == str(w_live["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
    "live waiting TODO did not appear")
p_live = cli("start", "--project", "proj", "--about", f"todo:{w_live['id']}", "--agent", "codex",
             "--model", "gpt-test", "--delay", "30m", "--message-stdin",
             message="cancel on live removal secret")
todo_rpc({"op": "discard_waiting", "id": w_live["id"]})
wait_until(lambda: all(r["id"] != p_live["id"] for r in cli("pending")["items"]),
           "discarding waiting TODO did not cancel its reservation")
assert p_live["id"] in messages() and "todo was removed" in messages(), messages()
assert "cancel on live removal secret" not in messages()

w_reuse = todo_rpc({"op": "add", "project_id": proj_id, "title": "指示待ち", "waiting": True})["todo"]
wait_until(lambda: any(t["id"] == str(w_reuse["id"]) for t in json.loads(
    run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
    "reuse waiting TODO did not appear")
p_reuse = cli("start", "--project", "proj", "--about", f"todo:{w_reuse['id']}", "--agent", "codex",
              "--model", "gpt-test", "--delay", "6s", "--message-stdin",
              message="must not run on replacement")
wait_until(lambda: any(r["id"] == p_reuse["id"] for r in read_persisted(pending_path)["items"]),
           "reuse test reservation was not saved")
import socket as sock_mod
holder = sock_mod.socket(sock_mod.AF_UNIX, sock_mod.SOCK_STREAM)
holder.connect(todo_sock)
holder.sendall(b'{"op":"subscribe"}\n')
try:
    run_amux("kill-server")
    for _ in range(100):
        if run_amux("has-session", check=False).returncode != 0:
            break
        time.sleep(0.05)
    todo_rpc({"op": "discard_waiting", "id": w_reuse["id"]})
    time.sleep(0.3)
finally:
    holder.close()
stop_todos()
pathlib.Path(todo_sock).unlink(missing_ok=True)
proc = subprocess.Popen([todo_bin, "serve"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
todo_procs.append(proc)
todo_pid_file.write_text(str(proc.pid), encoding="utf-8")
for _ in range(100):
    if os.path.exists(todo_sock):
        break
    time.sleep(0.05)
else:
    raise AssertionError("restarted amux-todo did not create socket for reuse test")
replacement = todo_rpc({"op": "add", "project_id": proj_id, "title": "Replacement"})["todo"]
assert replacement["id"] > w_reuse["id"], (w_reuse, replacement)
run_amux("new-session", "-d", "-s", "main", "-x", "170", "-y", "30", "exec sleep 100")
for _ in range(100):
    if run_amux("has-session", "-t", "proj", check=False).returncode == 0:
        break
    time.sleep(0.05)
wait_until(lambda: all(r["id"] != p_reuse["id"] for r in cli("pending")["items"]),
           "stale reservation after TODO removal was not cleared", timeout=12.0)
assert not starts("codex-args-", "must not run on replacement")
assert p_reuse["id"] in messages() and "todo_not_found" in messages(), messages()

import sqlite3
todo_db = home_path / ".local/state/amux/todo.db"
lock_conn = sqlite3.connect(str(todo_db), isolation_level=None)
try:
    lock_conn.execute("BEGIN EXCLUSIVE")
    w_unflushed = todo_rpc({"op": "add", "project_id": proj_id, "title": "指示待ち", "waiting": True})["todo"]
    wait_until(lambda: any(t["id"] == str(w_unflushed["id"]) for t in json.loads(
        run_amux("todo", "list", "--project", "proj", "--json").stdout)["items"]),
        "unflushed waiting TODO did not appear")
    p_unflushed = cli("start", "--project", "proj", "--about", f"todo:{w_unflushed['id']}", "--agent", "codex",
                      "--model", "gpt-test", "--delay", "6s", "--message-stdin",
                      message="must not run on unflushed replacement")
    wait_until(lambda: any(r["id"] == p_unflushed["id"] for r in read_persisted(pending_path)["items"]),
               "unflushed reuse reservation was not saved")
    holder = sock_mod.socket(sock_mod.AF_UNIX, sock_mod.SOCK_STREAM)
    holder.connect(todo_sock)
    holder.sendall(b'{"op":"subscribe"}\n')
    try:
        run_amux("kill-server")
        for _ in range(100):
            if run_amux("has-session", check=False).returncode != 0:
                break
            time.sleep(0.05)
        todo_rpc({"op": "discard_waiting", "id": w_unflushed["id"]})
        if todo_pid_file.exists():
            os.kill(int(todo_pid_file.read_text(encoding="utf-8")), signal.SIGKILL)
        stop_todos()
    finally:
        holder.close()
    lock_conn.execute("ROLLBACK")
finally:
    lock_conn.close()
pathlib.Path(todo_sock).unlink(missing_ok=True)
proc = subprocess.Popen([todo_bin, "serve"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
todo_procs.append(proc)
todo_pid_file.write_text(str(proc.pid), encoding="utf-8")
for _ in range(100):
    if os.path.exists(todo_sock):
        break
    time.sleep(0.05)
else:
    raise AssertionError("restarted amux-todo did not create socket for unflushed reuse test")
unflushed_rep = todo_rpc({"op": "add", "project_id": proj_id, "title": "Unflushed Replacement"})["todo"]
assert unflushed_rep["id"] == w_unflushed["id"], (w_unflushed, unflushed_rep)
run_amux("new-session", "-d", "-s", "main", "-x", "170", "-y", "30", "exec sleep 100")
for _ in range(100):
    if run_amux("has-session", "-t", "proj", check=False).returncode == 0:
        break
    time.sleep(0.05)
wait_until(lambda: all(r["id"] != p_unflushed["id"] for r in cli("pending")["items"]),
           "stale reservation after unflushed ID reuse was not cleared", timeout=12.0)
assert not starts("codex-args-", "must not run on unflushed replacement"), \
    "stale reservation fired on a different TODO with reused id"
assert p_unflushed["id"] in messages() and "todo was replaced" in messages(), messages()

proj_real = str((home_path / "proj").resolve())
p_proj_dir = cli("start", "--project", "proj", "--about", "issue:7", "--agent", "codex",
                 "--model", "gpt-test", "--delay", "30m", "--message-stdin",
                 message="records project dir")
wait_until(lambda: any(r["id"] == p_proj_dir["id"] for r in read_persisted(pending_path)["items"]),
           "project_dir reservation was not saved")
saved_proj_dir = [r for r in read_persisted(pending_path)["items"] if r["id"] == p_proj_dir["id"]][0]
assert saved_proj_dir.get("project_dir") == proj_real, saved_proj_dir
cli("cancel", p_proj_dir["id"])
wait_until(lambda: read_persisted(pending_path)["items"] == [],
           "project_dir test reservation was not removed")

wrong_proj_id = "wrong-project-dir-1"
pending_path.write_text(json.dumps({"items": [{
    "id": wrong_proj_id,
    "due_sec": int(time.time()) + 3,
    "due_usec": 0,
    "clock": "at",
    "project_id": proj_id,
    "project": "proj",
    "project_dir": str(home_path / "alpha"),
    "kind": "issue",
    "number": 7,
    "agent": "codex",
    "by": "proj-check",
    "message": "must not run on wrong project dir",
}]}), encoding="utf-8")
os.chmod(pending_path, 0o600)
restart()
wait_until(lambda: all(r["id"] != wrong_proj_id for r in cli("pending")["items"]),
           "wrong project_dir reservation was not cleared", timeout=10.0)
assert not starts("codex-args-", "must not run on wrong project dir"), \
    "reservation launched on a different project directory"
assert wrong_proj_id in messages() and "project was replaced" in messages(), messages()

assert other_path.read_text(encoding="utf-8") == other_body
other_path.unlink(missing_ok=True)
EOF

# --- every agent picks its model per conversation, through CLI and MCP ---

touch "$HOME/pi-models"
$AMUX reload-settings || fail "reload-settings failed"
wait_for 'printf "x\n" | $AMUX session start --project proj --about issue:7 \
    --agent pi --model nope --message-stdin --json 2>/dev/null |
    grep -q "prov/m1"' "Pi's model list was not read again"
bad_start --agent pi --model nope
bad_start --agent agy --model nope
check "'agy-m1' in d['reason']" <"$DIR/err.json" ||
	fail "the agy error does not name the models agy offers"

# Start through $1 (cli or mcp) agent $2 with model $3 (empty: none) and the
# message $4.
start_with()
{
	if [ "$1" = cli ]; then
		printf '%s\n' "$4" | $AMUX session start --project proj \
		    --about issue:7 ${2:+--agent "$2"} ${3:+--model "$3"} \
		    --message-stdin --json >"$DIR/start1.json" ||
			fail "session start $2 $3 failed: $(cat "$DIR/start1.json")"
		return
	fi
	python3 - "$2" "$3" "$4" >"$DIR/mcp1.in" <<'EOF'
import json, sys
agent, model, message = sys.argv[1:4]
args = {"project": "proj", "about": "issue:7", "message": message}
if agent:
    args["agent"] = agent
if model:
    args["model"] = model
print(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize",
    "params": {"protocolVersion": "2025-06-18", "capabilities": {},
    "clientInfo": {"name": "test", "version": "1"}}}))
print(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}))
print(json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
    "params": {"name": "session_start", "arguments": args}}))
EOF
	env -u AMUX -u TMUX $AMUX mcp <"$DIR/mcp1.in" | python3 -c '
import json, sys
r = [m for m in map(json.loads, sys.stdin) if m.get("id") == 2][0]["result"]
sys.exit(1 if r.get("isError") else 0)' ||
		fail "session_start $2 $3 over MCP failed"
}

# Check what agent $1 (its argument files start with $2) got for message $3:
# the Python expression $4 over its arguments "a".
started_with()
{
	sw_files=$2
	sw_message=$3
	wait_for 'started "$HOME/$sw_files" "$sw_message" True' 	    "$1 was not started with: $3"
	started "$HOME/$2" "$3" "$4" || fail "$1 got the wrong arguments for: $3"
}

for via in cli mcp; do
	start_with $via claude sonnet "claude explicit $via"
	started_with claude args- "claude explicit $via" \
	    'a[a.index("--model") + 1] == "sonnet"'
	start_with $via claude "" "claude default $via"
	started_with claude args- "claude default $via" '"--model" not in a'

	start_with $via codex gpt-test "codex explicit $via"
	started_with codex codex-args- "codex explicit $via" \
	    'a[a.index("-m") + 1] == "gpt-test"'
	start_with $via codex "" "codex default $via"
	started_with codex codex-args- "codex default $via" '"-m" not in a'

	start_with $via pi prov/m1 "pi explicit $via"
	started_with pi pi-args- "pi explicit $via" \
	    'a[a.index("--model") + 1] == "prov/m1"'
	start_with $via pi "" "pi default $via"
	started_with pi pi-args- "pi default $via" '"--model" not in a'

	start_with $via agy agy-m1 "agy explicit $via"
	started_with agy agy-args- "--prompt-interactive=agy explicit $via" \
	    'a[a.index("--model") + 1] == "agy-m1"'
	start_with $via agy "" "agy default $via"
	started_with agy agy-args- "--prompt-interactive=agy default $via" \
	    '"--model" not in a'

	for m in deepseek-official/deepseek-v4-pro deepseek-v4-pro; do
		start_with $via dsh-tui $m "dsh explicit $via $m"
		started_with dsh-tui dsh-tui-args- "dsh explicit $via $m" \
		    'a[a.index("--backend") + 1] == "dsh" and a.count("--patch") == 2'
		python3 - "$HOME" "dsh explicit $via $m" <<'EOF' ||
import glob, os, sys
home, message = sys.argv[1:3]
for f in glob.glob(home + "/dsh-tui-args-*"):
    a = open(f).read().split("\n")[:-1]
    if message in a:
        break
run_home = open(f.replace("-args-", "-home-")).read().strip()
assert run_home != home, run_home
# model.json is a directory, so no /model in another conversation on this
# route can put a model there before dsh-tui reads it.
pref = run_home + "/.dsh-tui/model.json"
assert os.path.isdir(pref) and not os.path.islink(pref), run_home
assert os.path.realpath(run_home + "/.dsh-tui/effort.json") == \
    os.path.realpath(home + "/.dsh-tui/effort.json"), run_home
assert os.path.realpath(run_home + "/.codex") == \
    os.path.realpath(home + "/.codex"), run_home
patches = [a[i + 1] for i, x in enumerate(a) if x == "--patch"]
route = [open(p).read() for p in patches if "deepseek" in open(p).read()]
assert len(route) == 1, patches
assert "provider: \"deepseek-official\"" in route[0], route
assert "model: \"deepseek-v4-pro\"" in route[0], route
assert "backend: \"dsh\"" in route[0], route
EOF
			fail "dsh-tui with $m did not run on its own HOME and model"
	done
	start_with $via dsh-tui "" "dsh default $via"
	started_with dsh-tui dsh-tui-args- "dsh default $via" \
	    '"--backend" not in a and a.count("--patch") == 1'
	python3 - "$HOME" "dsh default $via" <<'EOF' ||
import glob, sys
home, message = sys.argv[1:3]
for f in glob.glob(home + "/dsh-tui-args-*"):
    if message in open(f).read().split("\n"):
        assert open(f.replace("-args-", "-home-")).read().strip() == home
        break
else:
    sys.exit(1)
EOF
		fail "dsh-tui without --model did not run on the real HOME"
done
grep -q deepseek-v4.1-flash "$HOME/.dsh-tui/model.json" ||
	fail "a dsh-tui --model changed dsh-tui's own /model"

exit 0
