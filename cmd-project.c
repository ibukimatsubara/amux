/*
 * Register a project with the amux-todo server.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Register a project folder. The session is created when the server replies.
 */

static enum cmd_retval	cmd_project_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_project_entry = {
	.name = "project",
	.description = "Register a project.",
	.alias = NULL,

	.args = { "", 2, 2, NULL },
	.usage = "add directory",

	.flags = 0,
	.exec = cmd_project_exec
};

static enum cmd_retval
cmd_project_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args	*args = cmd_get_args(self);
	struct client	*c = cmdq_get_client(item);
	const char	*action = args_string(args, 0);
	const char	*dir = args_string(args, 1);
	char		*path;

	if (strcmp(action, "add") != 0) {
		cmdq_error(item, "unknown project action: %s", action);
		return (CMD_RETURN_ERROR);
	}
	if ((path = todo_project_path(c, dir)) == NULL) {
		cmdq_error(item, "no such directory: %s", dir);
		return (CMD_RETURN_ERROR);
	}
	todo_add_project(path);
	free(path);
	return (CMD_RETURN_NORMAL);
}
