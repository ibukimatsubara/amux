/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * List and register projects with the amux-todo server.
 */

#include <sys/types.h>

#include "tmux.h"

static enum cmd_retval	cmd_project_exec(struct cmd *, struct cmdq_item *);

const struct cmd_entry cmd_project_entry = {
	.name = "project",
	.description = "List or register projects.",
	.alias = NULL,

	.args = { "", 1, -1, NULL },
	.usage = "list | add directory [--json]",

	.flags = 0,
	.exec = cmd_project_exec
};

static enum cmd_retval
cmd_project_exec(struct cmd *self, struct cmdq_item *item)
{
	return (api_exec(item, "project", cmd_get_args(self)));
}
