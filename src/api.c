/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Commands for agents: "amux <object> <action> [--json]", "amux help" and the
 * MCP server "amux mcp", all made from one table.
 */

#include <sys/types.h>
#include <sys/wait.h>

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"

#define API_PROJECT_FILTER \
	{ "--project", API_STRING, 0, "Only this project (name or id)." }
#define API_TRIGGERS \
	{ "--every", API_STRING, 0, "Run every interval, like 5m, 2h or 30s." }, \
	{ "--daily", API_STRING, 0, "Run every day at HH:MM." }, \
	{ "--weekly", API_STRING, 0, "Run every week, like \"mon 09:00\"." }, \
	{ "--monthly", API_STRING, 0, "Run every month, like \"1 09:00\"." }, \
	{ "--github", API_STRING, 0, "Run on a GitHub event: pr_review_waiting, " \
	    "pr_fix_waiting, pr_ci_failed, issue_opened or issue_commented." }, \
	{ "--hook", API_STRING, 0, "Run when a card's conversation is " \
	    "replied or waiting." }

static const struct api_command api_commands[] = {
	{ "session list", "session list [--project P]",
	  "List the conversations on cards.", "SessionList",
	  todo_api_session_list, { API_PROJECT_FILTER } },
	{ "session show", "session show ID",
	  "Show a conversation with the text on its screen.", "Session",
	  todo_api_session_show,
	  { { "ID", API_STRING, 1, "The conversation id, like @12." } } },
	{ "session start",
	  "session start --project P --about issue:N|pr:N|todo:ID "
	  "[--agent A] [--model M] [--by NAME] [--delay D | --at TIME] "
	  "--message-stdin",
	  "Start a conversation on a card; the first message is read from "
	  "stdin. With --delay or --at, returns a PendingSession instead; "
	  "use its id to find it in session pending or cancel it with "
	  "session cancel ID.", "Session", todo_api_session_start,
	  { { "--project", API_STRING, 1, "The project (name or id)." },
	    { "--about", API_STRING, 1, "The card: issue:N, pr:N or todo:ID." },
	    { "--agent", API_STRING, 0, "The agent: claude, codex, pi, "
	        "dsh-tui or agy; settings.json's agent without it." },
	    { "--model", API_STRING, 0, "The agent's model, from the list "
	        "the settings screen and schedules use; settings.json's "
	        "agent_model for the default agent without it, otherwise the "
	        "agent's own." },
	    { "--by", API_STRING, 0, "Who starts it, like my-bot; without it "
	        "AMUX_BY, the card of the window that ran it (#N), the MCP "
	        "client's name, then CLI decides, and the card shows "
	        "\"by NAME\"." },
	    { "--delay", API_STRING, 0, "Start after a positive duration, "
	        "like 30s, 5m or 2h." },
	    { "--at", API_STRING, 0, "Start at a future time, "
	        "YYYY-MM-DDTHH:MM[:SS] with Z or +/-HH:MM." },
	    { "--message-stdin", API_FLAG, 1, "The first message." } } },
	{ "session pending", "session pending",
	  "List scheduled starts; they survive server restart (expired ones are skipped).",
	  "PendingSessionList", todo_api_session_pending,
	  { { NULL, API_FLAG, 0, NULL } } },
	{ "session cancel", "session cancel ID",
	  "Cancel a scheduled start.", "PendingSession", todo_api_session_cancel,
	  { { "ID", API_STRING, 1, "The scheduled start id." } } },
	{ "session send", "session send ID --message-stdin",
	  "Type a message into a conversation; it is read from stdin.",
	  "Session", todo_api_session_send,
	  { { "ID", API_STRING, 1, "The conversation id, like @12." },
	    { "--message-stdin", API_FLAG, 1, "The message." } } },
	{ "session stop", "session stop ID",
	  "Interrupt what a conversation is doing; it stays open.", "Session",
	  todo_api_session_stop,
	  { { "ID", API_STRING, 1, "The conversation id, like @12." } } },
	{ "project list", "project list", "List the projects.", "ProjectList",
	  todo_api_project_list, { { NULL, API_FLAG, 0, NULL } } },
	{ "project add", "project add DIR",
	  "Add a folder as a project and open its session.", "Project",
	  todo_api_project_add,
	  { { "DIR", API_STRING, 1, "The project folder." } } },
	{ "todo list", "todo list [--project P]", "List the TODO cards.",
	  "TodoList", todo_api_todo_list, { API_PROJECT_FILTER } },
	{ "todo show", "todo show ID",
	  "Show a TODO card with its conversations.", "Todo",
	  todo_api_todo_show,
	  { { "ID", API_STRING, 1, "The TODO id." } } },
	{ "todo add", "todo add TITLE [--project P] [--due DATE]",
	  "Add a TODO card; without --project it belongs to no project and "
	  "shows on the home. \"todo add\" with no title opens the title "
	  "prompt on the board.", "Todo", todo_api_todo_add,
	  { { "TITLE", API_STRING, 1, "The title." },
	    { "--project", API_STRING, 0, "The project (name or id)." },
	    { "--due", API_STRING, 0, "The due date, YYYY-MM-DD." } } },
	{ "todo due", "todo due ID [DATE | --clear]",
	  "Set a TODO's due date (YYYY-MM-DD), or clear it.", "Todo",
	  todo_api_todo_due,
	  { { "ID", API_STRING, 1, "The TODO id." },
	    { "DATE", API_STRING, 0, "The due date, YYYY-MM-DD." },
	    { "--clear", API_FLAG, 0, "Remove the due date." } } },
	{ "todo done", "todo done ID",
	  "Mark a TODO done; a TODO that is already done stays as it is.",
	  "Todo", todo_api_todo_done,
	  { { "ID", API_STRING, 1, "The TODO id." } } },
	{ "issue list", "issue list [--project P]", "List the Issue cards.",
	  "IssueList", todo_api_issue_list, { API_PROJECT_FILTER } },
	{ "issue show", "issue show NUMBER --project P",
	  "Show an Issue card with its conversations.", "Issue",
	  todo_api_issue_show,
	  { { "NUMBER", API_STRING, 1, "The Issue number." },
	    { "--project", API_STRING, 1, "The project (name or id)." } } },
	{ "pr list", "pr list [--project P]", "List the PR cards.",
	  "PrList", todo_api_pr_list, { API_PROJECT_FILTER } },
	{ "pr show", "pr show NUMBER --project P",
	  "Show a PR card with its checks and conversations.", "Pr",
	  todo_api_pr_show,
	  { { "NUMBER", API_STRING, 1, "The PR number." },
	    { "--project", API_STRING, 1, "The project (name or id)." } } },
	{ "schedule list", "schedule list [--project P]",
	  "List the schedules.", "ScheduleList", schedule_api_list,
	  { API_PROJECT_FILTER } },
	{ "schedule show", "schedule show NAME", "Show a schedule.",
	  "Schedule", schedule_api_show,
	  { { "NAME", API_STRING, 1, "The schedule name." } } },
	{ "schedule create",
	  "schedule create --name N --prompt-stdin TRIGGER [--project P] "
	  "[--agent A] [--model M] [--effort E]",
	  "Create a schedule; TRIGGER is one of --every, --daily, "
	  "--weekly, --monthly, --github or --hook, and the prompt is read "
	  "from stdin.", "Schedule", schedule_api_create,
	  { { "--name", API_STRING, 1, "The schedule name." },
	    { "--prompt-stdin", API_FLAG, 1, "The prompt to run." },
	    { "--project", API_STRING, 0, "The project to run in." },
	    { "--agent", API_STRING, 0, "The agent: claude, codex, pi, agy "
	        "or dsh-tui." },
	    { "--model", API_STRING, 0, "The agent's model; empty is the "
	        "default." },
	    { "--effort", API_STRING, 0, "The agent's effort; empty lets "
	        "the agent choose." },
	    API_TRIGGERS } },
	{ "schedule edit",
	  "schedule edit NAME [--rename N] [TRIGGER] [--project P] "
	  "[--prompt-stdin] [--agent A] [--model M] [--effort E]",
	  "Change a schedule; what is not given stays.", "Schedule",
	  schedule_api_edit,
	  { { "NAME", API_STRING, 1, "The schedule name." },
	    { "--rename", API_STRING, 0, "A new name." },
	    { "--prompt-stdin", API_FLAG, 0, "A new prompt." },
	    { "--project", API_STRING, 0, "The project to run in." },
	    { "--agent", API_STRING, 0, "The agent: claude, codex, pi, agy "
	        "or dsh-tui." },
	    { "--model", API_STRING, 0, "The agent's model; empty is the "
	        "default." },
	    { "--effort", API_STRING, 0, "The agent's effort; empty lets "
	        "the agent choose." },
	    API_TRIGGERS } },
	{ "schedule enable", "schedule enable NAME --project P",
	  "Turn a schedule on in a project.", "Schedule",
	  schedule_api_enable,
	  { { "NAME", API_STRING, 1, "The schedule name." },
	    { "--project", API_STRING, 1, "The project to run in." } } },
	{ "schedule disable", "schedule disable NAME --project P",
	  "Turn a schedule off in a project.", "Schedule",
	  schedule_api_disable,
	  { { "NAME", API_STRING, 1, "The schedule name." },
	    { "--project", API_STRING, 1, "The project to run in." } } }
};

static const struct {
	const char	*error;
	int		 code;
} api_errors[] = {
	{ "unknown_command", 2 },
	{ "invalid_argument", 2 },
	{ "missing_argument", 2 },
	{ "project_not_found", 3 },
	{ "todo_not_found", 3 },
	{ "issue_not_found", 3 },
	{ "pr_not_found", 3 },
	{ "session_not_found", 3 },
	{ "schedule_not_found", 3 }
};

static const char api_mcp_help[] =
"MCP: amux has an MCP server built in (\"amux mcp\", over stdio), so there\n"
"is nothing to download. Each command above is a tool, named with _ for the\n"
"space (session_start).\n"
"\n"
"  Claude Code:\n"
"    claude mcp add amux -- amux mcp\n"
"\n"
"  Codex, in ~/.codex/config.toml:\n"
"    [mcp_servers.amux]\n"
"    command = \"amux\"\n"
"    args = [\"mcp\"]\n"
"\n"
"  From another machine, through ssh:\n"
"    claude mcp add amux -- ssh <host> amux mcp\n"
"\n"
"    [mcp_servers.amux]\n"
"    command = \"ssh\"\n"
"    args = [\"<host>\", \"amux\", \"mcp\"]\n";

static int
api_is_positional(const struct api_option *o)
{
	return (o->name[0] != '-');
}

static int
api_is_stdin(const struct api_option *o)
{
	size_t	len = strlen(o->name);

	return (o->type == API_FLAG && len > 6 &&
	    strcmp(o->name + len - 6, "-stdin") == 0);
}

static const struct api_command *
api_find(const char *name)
{
	u_int	i;

	for (i = 0; i < nitems(api_commands); i++) {
		if (strcmp(api_commands[i].name, name) == 0)
			return (&api_commands[i]);
	}
	return (NULL);
}

const char *
api_get(struct api_call *call, const char *name)
{
	u_int	i;

	for (i = 0; i < API_OPTIONS; i++) {
		if (call->cmd->options[i].name == NULL)
			break;
		if (strcmp(call->cmd->options[i].name, name) == 0)
			return (call->values[i]);
	}
	return (NULL);
}

/* Print command output, leaving JSON as UTF-8 whatever the client locale. */
static void
api_print_data(struct cmdq_item *item, struct evbuffer *evb, int utf8)
{
	struct client	*c = cmdq_get_client(item);
	uint64_t	 flags;

	if (!utf8 || c == NULL) {
		cmdq_print_data(item, evb);
		return;
	}
	flags = c->flags;
	c->flags |= CLIENT_UTF8;
	cmdq_print_data(item, evb);
	c->flags = flags;
}

/* A JSON string, or null. */
void
api_string(struct evbuffer *evb, const char *s)
{
	u_char	c;

	if (s == NULL) {
		evbuffer_add(evb, "null", 4);
		return;
	}
	evbuffer_add(evb, "\"", 1);
	for (; *s != '\0'; s++) {
		c = (u_char)*s;
		if (c == '"' || c == '\\')
			evbuffer_add_printf(evb, "\\%c", c);
		else if (c == '\n')
			evbuffer_add(evb, "\\n", 2);
		else if (c == '\r')
			evbuffer_add(evb, "\\r", 2);
		else if (c == '\t')
			evbuffer_add(evb, "\\t", 2);
		else if (c < 0x20 || c == 0x7f)
			evbuffer_add_printf(evb, "\\u%04x", c);
		else
			evbuffer_add(evb, s, 1);
	}
	evbuffer_add(evb, "\"", 1);
}

void
api_error(struct cmdq_item *item, struct api_call *call, const char *error,
    const char *fmt, ...)
{
	struct client	*c = cmdq_get_client(item);
	struct evbuffer	*evb;
	va_list		 ap;
	char		*reason;
	int		 code = 1;
	u_int		 i;

	va_start(ap, fmt);
	xvasprintf(&reason, fmt, ap);
	va_end(ap);
	for (i = 0; i < nitems(api_errors); i++) {
		if (strcmp(api_errors[i].error, error) == 0)
			code = api_errors[i].code;
	}
	call->failed = 1;
	if (call->as_json) {
		evb = evbuffer_new();
		evbuffer_add(evb, "{\"error\":", 9);
		api_string(evb, error);
		evbuffer_add(evb, ",\"reason\":", 10);
		api_string(evb, reason);
		evbuffer_add_printf(evb, ",\"retryable\":false,\"details\":{},"
		    "\"exitCode\":%d}", code);
		api_print_data(item, evb, 1);
		evbuffer_free(evb);
	} else
		cmdq_error(item, "%s", reason);
	if (c != NULL && c->session == NULL)
		c->retval = code;
	free(reason);
}

static enum cmd_retval
api_run(struct cmdq_item *item, struct api_call *call)
{
	struct evbuffer	*out;
	enum cmd_retval	 retval = CMD_RETURN_NORMAL;

	if (!call->failed)
		call->cmd->exec(item, call);
	if (!call->failed) {
		out = call->as_json ? call->json : call->text;
		if (EVBUFFER_LENGTH(out) == 0)
			out = call->json;
		if (EVBUFFER_LENGTH(out) != 0)
			api_print_data(item, out, out == call->json);
	}
	if (call->error_return && call->failed)
		retval = CMD_RETURN_ERROR;
	evbuffer_free(call->json);
	evbuffer_free(call->text);
	free(call->input);
	free(call);
	return (retval);
}

static void
api_read_done(__unused struct client *c, __unused const char *path,
    int error, int closed, struct evbuffer *buffer, void *data)
{
	struct api_call		*call = data;
	struct cmdq_item	*item = call->item;
	size_t			 len;

	if (!closed)
		return;
	/* The client went away mid-read: never act on half a message. */
	if (error != 0) {
		api_error(item, call, "unexpected", "stdin: %s",
		    strerror(error));
		api_run(item, call);
		cmdq_continue(item);
		return;
	}
	len = EVBUFFER_LENGTH(buffer);
	call->input = xmalloc(len + 1);
	memcpy(call->input, EVBUFFER_DATA(buffer), len);
	call->input[len] = '\0';
	while (len > 0 && (call->input[len - 1] == '\n' ||
	    call->input[len - 1] == '\r'))
		call->input[--len] = '\0';
	api_run(item, call);
	cmdq_continue(item);
}

/*
 * Run "<object> <action> ...". The args template is empty, so every word after
 * the object, flags included, arrives as a positional argument.
 */
enum cmd_retval
api_exec(struct cmdq_item *item, const char *object, struct args *args)
{
	struct api_call			*call;
	const struct api_option		*o;
	const char			*word;
	char				*name;
	u_int				 i, j, n = args_count(args);

	call = xcalloc(1, sizeof *call);
	call->item = item;
	call->json = evbuffer_new();
	call->text = evbuffer_new();
	for (i = 0; i < n; i++) {
		if (strcmp(args_string(args, i), "--json") == 0)
			call->as_json = 1;
	}
	xasprintf(&name, "%s %s", object, n == 0 ? "" : args_string(args, 0));
	call->cmd = api_find(name);
	if (call->cmd == NULL) {
		api_error(item, call, "unknown_command", "unknown command: %s",
		    name);
		free(name);
		goto out;
	}
	/* A failed project add stops the following commands in its group. */
	if (strcmp(call->cmd->name, "project add") == 0)
		call->error_return = 1;
	free(name);

	for (i = 1; i < n; i++) {
		word = args_string(args, i);
		if (strcmp(word, "--json") == 0)
			continue;
		for (j = 0; j < API_OPTIONS; j++) {
			o = &call->cmd->options[j];
			if (o->name == NULL)
				break;
			if (word[0] == '-' && word[1] == '-') {
				if (strcmp(o->name, word) == 0)
					break;
			} else if (api_is_positional(o) &&
			    call->values[j] == NULL)
				break;
		}
		if (j == API_OPTIONS || call->cmd->options[j].name == NULL) {
			api_error(item, call, "invalid_argument",
			    "unexpected argument: %s", word);
			goto out;
		}
		if (o->type == API_FLAG)
			call->values[j] = "";
		else if (api_is_positional(o))
			call->values[j] = word;
		else if (i + 1 == n ||
		    strncmp(args_string(args, i + 1), "--", 2) == 0) {
			api_error(item, call, "missing_argument",
			    "%s needs a value", word);
			goto out;
		} else
			call->values[j] = args_string(args, ++i);
	}
	for (j = 0; j < API_OPTIONS; j++) {
		o = &call->cmd->options[j];
		if (o->name == NULL)
			break;
		if (o->required && call->values[j] == NULL) {
			api_error(item, call, "missing_argument",
			    "missing %s", o->name);
			goto out;
		}
	}
	for (j = 0; j < API_OPTIONS; j++) {
		o = &call->cmd->options[j];
		if (o->name == NULL)
			break;
		if (api_is_stdin(o) && call->values[j] != NULL) {
			file_read(cmdq_get_client(item), "-", api_read_done,
			    call);
			return (CMD_RETURN_WAIT);
		}
	}
	return (api_run(item, call));

out:
	evbuffer_free(call->json);
	evbuffer_free(call->text);
	if (call->error_return) {
		free(call);
		return (CMD_RETURN_ERROR);
	}
	free(call);
	return (CMD_RETURN_NORMAL);
}

static enum cmd_retval
api_cmd_exec(struct cmd *self, struct cmdq_item *item)
{
	return (api_exec(item, cmd_get_entry(self)->name, cmd_get_args(self)));
}

const struct cmd_entry cmd_session_entry = {
	.name = "session",
	.description = "Start, list and drive card conversations.",
	.args = { "", 0, -1, NULL },
	.usage = "action [arguments] [--json]",
	.exec = api_cmd_exec
};

const struct cmd_entry cmd_issue_entry = {
	.name = "issue",
	.description = "List and show Issue cards.",
	.args = { "", 0, -1, NULL },
	.usage = "action [arguments] [--json]",
	.exec = api_cmd_exec
};

const struct cmd_entry cmd_pr_entry = {
	.name = "pr",
	.description = "List and show PR cards.",
	.args = { "", 0, -1, NULL },
	.usage = "action [arguments] [--json]",
	.exec = api_cmd_exec
};

const struct cmd_entry cmd_schedule_entry = {
	.name = "schedule",
	.description = "List, create and change schedules.",
	.args = { "", 0, -1, NULL },
	.usage = "action [arguments] [--json]",
	.exec = api_cmd_exec
};

/* The MCP property for an option: "--message-stdin" is "message". */
static char *
api_mcp_name(const struct api_option *o)
{
	char	*name, *cp;
	size_t	 len;

	name = xstrdup(o->name + strspn(o->name, "-"));
	if (api_is_stdin(o)) {
		len = strlen(name);
		name[len - 6] = '\0';
	}
	for (cp = name; *cp != '\0'; cp++) {
		if (*cp == '-')
			*cp = '_';
		else if (api_is_positional(o))
			*cp = tolower((u_char)*cp);
	}
	return (name);
}

static void
api_help_json(void)
{
	const struct api_command	*cmd;
	const struct api_option		*o;
	struct evbuffer			*evb;
	u_int				 i, j;

	evb = evbuffer_new();
	evbuffer_add_printf(evb, "{\"api_version\":1,\"version\":");
	api_string(evb, getversion());
	evbuffer_add_printf(evb, ",\"commands\":[");
	for (i = 0; i < nitems(api_commands); i++) {
		cmd = &api_commands[i];
		evbuffer_add_printf(evb, "%s{\"name\":", i == 0 ? "" : ",");
		api_string(evb, cmd->name);
		evbuffer_add_printf(evb, ",\"synopsis\":");
		api_string(evb, cmd->synopsis);
		evbuffer_add_printf(evb, ",\"summary\":");
		api_string(evb, cmd->summary);
		evbuffer_add_printf(evb, ",\"options\":[");
		for (j = 0; j < API_OPTIONS; j++) {
			o = &cmd->options[j];
			if (o->name == NULL)
				break;
			evbuffer_add_printf(evb, "%s{\"name\":",
			    j == 0 ? "" : ",");
			api_string(evb, o->name);
			evbuffer_add_printf(evb, ",\"type\":\"%s\","
			    "\"required\":%s,\"description\":",
			    o->type == API_FLAG ? "flag" : "string",
			    o->required ? "true" : "false");
			api_string(evb, o->description);
			evbuffer_add(evb, "}", 1);
		}
		evbuffer_add_printf(evb, "],\"output\":");
		api_string(evb, cmd->output);
		evbuffer_add(evb, "}", 1);
	}
	evbuffer_add_printf(evb, "],\"exit_codes\":{\"0\":\"ok\","
	    "\"1\":\"unexpected\",\"2\":\"usage\",\"3\":\"not_found\"}}\n");
	fwrite(EVBUFFER_DATA(evb), 1, EVBUFFER_LENGTH(evb), stdout);
	evbuffer_free(evb);
}

/* "amux help": runs in the client and needs no server. */
int
api_help(int json)
{
	const struct api_command	*cmd;
	const struct api_option		*o;
	u_int				 i, j;

	if (json) {
		api_help_json();
		return (0);
	}
	printf("Commands for agents. Add --json to any of them to get JSON.\n"
	    "\n");
	for (i = 0; i < nitems(api_commands); i++) {
		cmd = &api_commands[i];
		printf("  amux %s\n      %s\n", cmd->synopsis, cmd->summary);
		for (j = 0; j < API_OPTIONS; j++) {
			o = &cmd->options[j];
			if (o->name == NULL)
				break;
			printf("        %-16s %s\n", o->name, o->description);
		}
	}
	printf("\nExit codes: 0 ok, 1 unexpected error, 2 usage error, "
	    "3 not found. With --json an error is printed as\n"
	    "{\"error\", \"reason\", \"retryable\", \"details\", "
	    "\"exitCode\"}.\n\n%s", api_mcp_help);
	return (0);
}

static void
api_mcp_reply(const char *id, struct evbuffer *result)
{
	printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%.*s}\n", id,
	    (int)EVBUFFER_LENGTH(result), EVBUFFER_DATA(result));
	fflush(stdout);
}

static void
api_mcp_error(const char *id, int code, const char *message)
{
	printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,"
	    "\"message\":\"%s\"}}\n", id, code, message);
	fflush(stdout);
}

static void
api_mcp_tools(struct evbuffer *evb)
{
	const struct api_command	*cmd;
	const struct api_option		*o;
	char				*name;
	u_int				 i, j, required;

	evbuffer_add_printf(evb, "{\"tools\":[");
	for (i = 0; i < nitems(api_commands); i++) {
		cmd = &api_commands[i];
		name = xstrdup(cmd->name);
		name[strcspn(name, " ")] = '_';
		evbuffer_add_printf(evb, "%s{\"name\":\"%s\",\"description\":",
		    i == 0 ? "" : ",", name);
		free(name);
		api_string(evb, cmd->summary);
		evbuffer_add_printf(evb, ",\"inputSchema\":{\"type\":\"object\","
		    "\"properties\":{");
		for (j = 0; j < API_OPTIONS; j++) {
			o = &cmd->options[j];
			if (o->name == NULL)
				break;
			name = api_mcp_name(o);
			evbuffer_add_printf(evb, "%s\"%s\":{\"type\":\"%s\","
			    "\"description\":", j == 0 ? "" : ",", name,
			    (o->type == API_FLAG && !api_is_stdin(o)) ?
			    "boolean" : "string");
			free(name);
			api_string(evb, o->description);
			evbuffer_add(evb, "}", 1);
		}
		evbuffer_add_printf(evb, "},\"required\":[");
		required = 0;
		for (j = 0; j < API_OPTIONS; j++) {
			o = &cmd->options[j];
			if (o->name == NULL)
				break;
			if (!o->required)
				continue;
			name = api_mcp_name(o);
			evbuffer_add_printf(evb, "%s\"%s\"",
			    required++ == 0 ? "" : ",", name);
			free(name);
		}
		evbuffer_add(evb, "]}}", 3);
	}
	evbuffer_add(evb, "]}", 2);
}

/* Run this amux with argv, giving it input on stdin; returns the exit code. */
static int
api_mcp_run(char **argv, const char *input, struct evbuffer *out)
{
	int	in[2], fd[2], status;
	pid_t	pid;
	char	buf[8192];
	ssize_t	n;
	size_t	len, done;

	if (pipe(in) != 0 || pipe(fd) != 0)
		return (1);
	switch (pid = fork()) {
	case -1:
		return (1);
	case 0:
		dup2(in[0], STDIN_FILENO);
		dup2(fd[1], STDOUT_FILENO);
		close(in[0]);
		close(in[1]);
		close(fd[0]);
		close(fd[1]);
		execvp(argv[0], argv);
		_exit(1);
	}
	close(in[0]);
	close(fd[1]);
	if (input != NULL) {
		len = strlen(input);
		for (done = 0; done < len; done += n) {
			n = write(in[1], input + done, len - done);
			if (n <= 0)
				break;
		}
	}
	close(in[1]);
	while ((n = read(fd[0], buf, sizeof buf)) != 0) {
		if (n == -1) {
			if (errno == EINTR)
				continue;
			break;
		}
		evbuffer_add(out, buf, n);
	}
	close(fd[0]);
	while (waitpid(pid, &status, 0) == -1 && errno == EINTR)
		;
	if (!WIFEXITED(status))
		return (1);
	return (WEXITSTATUS(status));
}

static const struct api_command *
api_mcp_find(const char *tool)
{
	char	*name;
	const struct api_command *cmd;
	size_t	 len;

	name = xstrdup(tool);
	if ((len = strcspn(name, "_")) == strlen(name)) {
		free(name);
		return (NULL);
	}
	name[len] = ' ';
	cmd = api_find(name);
	free(name);
	return (cmd);
}

static void
api_mcp_call(const char *id, struct json_node *params, const char *socket)
{
	const struct api_command	*cmd;
	const struct api_option		*o;
	struct json_node		*arguments = NULL, *value;
	struct evbuffer			*out, *result;
	const char			*tool, *s;
	char				**argv = NULL, *name, *input = NULL;
	char				*text;
	u_int				 argc = 0, i;
	int64_t				 number;
	int				 flag, code;

	if (params == NULL ||
	    json_find_string(params, "name", &tool, NULL) != 0 ||
	    (cmd = api_mcp_find(tool)) == NULL) {
		api_mcp_error(id, -32602, "unknown tool");
		return;
	}
	if ((value = json_find(params, "arguments")) != NULL)
		json_get_object(value, &arguments);

	argv = xreallocarray(argv, 2 * API_OPTIONS + 8, sizeof *argv);
	if ((argv[argc] = todo_self_path()) == NULL)
		argv[argc] = xstrdup(getprogname());
	argc++;
	argv[argc++] = xstrdup("-S");
	argv[argc++] = xstrdup(socket);
	argv[argc++] = xstrdup("-A");
	argv[argc++] = xstrndup(cmd->name, strcspn(cmd->name, " "));
	argv[argc++] = xstrdup(strchr(cmd->name, ' ') + 1);
	for (i = 0; i < API_OPTIONS; i++) {
		o = &cmd->options[i];
		if (o->name == NULL)
			break;
		name = api_mcp_name(o);
		value = arguments == NULL ? NULL : json_find(arguments, name);
		free(name);
		if (value == NULL)
			continue;
		if (o->type == API_FLAG && !api_is_stdin(o)) {
			if (json_get_boolean(value, &flag) == 0 && flag)
				argv[argc++] = xstrdup(o->name);
			continue;
		}
		if (json_get_string(value, &s) == 0)
			text = json_decode_string(s);
		else if (strcmp(o->name, "--delay") == 0 ||
		    strcmp(o->name, "--at") == 0) {
			out = evbuffer_new();
			evbuffer_add_printf(out, "{\"error\":\"invalid_argument\","
			    "\"reason\":\"%s must be a string\",\"retryable\":false,"
			    "\"details\":{},\"exitCode\":2}", o->name);
			code = 2;
			goto reply;
		} else if (json_get_number(value, &number) == 0)
			xasprintf(&text, "%lld", (long long)number);
		else
			continue;
		if (api_is_stdin(o)) {
			free(input);
			input = text;
			argv[argc++] = xstrdup(o->name);
		} else if (api_is_positional(o))
			argv[argc++] = text;
		else {
			argv[argc++] = xstrdup(o->name);
			argv[argc++] = text;
		}
	}
	argv[argc++] = xstrdup("--json");
	argv[argc] = NULL;

	out = evbuffer_new();
	code = api_mcp_run(argv, input, out);
	if (code != 0 && EVBUFFER_LENGTH(out) == 0)
		evbuffer_add_printf(out, "amux exited %d; is the amux server "
		    "running?", code);
reply:
	evbuffer_add(out, "", 1);
	result = evbuffer_new();
	evbuffer_add_printf(result, "{\"content\":[{\"type\":\"text\","
	    "\"text\":");
	api_string(result, EVBUFFER_DATA(out));
	evbuffer_add_printf(result, "}],\"isError\":%s}",
	    code != 0 ? "true" : "false");
	api_mcp_reply(id, result);
	evbuffer_free(result);
	evbuffer_free(out);
	cmd_free_argv(argc, argv);
	free(input);
}

/*
 * "amux mcp": an MCP server over stdio, one JSON-RPC message a line. Each tool
 * runs this amux with the command and --json against the same server socket.
 */
int
api_mcp(const char *socket)
{
	struct json_node	*root, *node, *client;
	struct evbuffer		*result;
	const char		*method, *version, *name;
	char			*line = NULL, *id, *decoded;
	size_t			 size = 0;
	ssize_t			 len;

	signal(SIGPIPE, SIG_IGN);
	while ((len = getline(&line, &size, stdin)) != -1) {
		while (len > 0 && (line[len - 1] == '\n' ||
		    line[len - 1] == '\r'))
			line[--len] = '\0';
		if (len == 0)
			continue;
		if ((root = json_parse_extended(line, NULL)) == NULL) {
			api_mcp_error("null", -32700, "parse error");
			continue;
		}
		if ((node = json_find(root, "id")) == NULL ||
		    json_find_string(root, "method", &method, NULL) != 0) {
			json_destroy_node(root);
			continue;
		}
		id = json_to_string(node);
		node = json_find(root, "params");
		result = evbuffer_new();
		if (strcmp(method, "initialize") == 0) {
			if (node != NULL && (client = json_find(node,
			    "clientInfo")) != NULL && json_find_string(client,
			    "name", &name, NULL) == 0) {
				decoded = json_decode_string(name);
				if (*decoded != '\0')
					setenv("AMUX_MCP_CLIENT", decoded, 1);
				free(decoded);
			}
			if (node == NULL || json_find_string(node,
			    "protocolVersion", &version, NULL) != 0)
				version = "2025-06-18";
			evbuffer_add_printf(result, "{\"protocolVersion\":\"%s\","
			    "\"capabilities\":{\"tools\":{}},\"serverInfo\":"
			    "{\"name\":\"amux\",\"version\":", version);
			api_string(result, getversion());
			evbuffer_add(result, "}}", 2);
			api_mcp_reply(id, result);
		} else if (strcmp(method, "ping") == 0) {
			evbuffer_add(result, "{}", 2);
			api_mcp_reply(id, result);
		} else if (strcmp(method, "tools/list") == 0) {
			api_mcp_tools(result);
			api_mcp_reply(id, result);
		} else if (strcmp(method, "tools/call") == 0)
			api_mcp_call(id, node, socket);
		else
			api_mcp_error(id, -32601, "method not found");
		evbuffer_free(result);
		free(id);
		json_destroy_node(root);
	}
	free(line);
	return (0);
}
