/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Reload the amux settings file.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Reloads settings.json, the TODO keys and the TODO side status size, and
 * the schedules.
 */

static enum cmd_retval	cmd_reload_settings_exec(struct cmd *,
			    struct cmdq_item *);

const struct cmd_entry cmd_reload_settings_entry = {
	.name = "reload-settings",
	.description = "Reload the amux settings file.",
	.alias = NULL,

	.args = { "", 0, 0, NULL },
	.usage = "",

	.flags = 0,
	.exec = cmd_reload_settings_exec
};

static enum cmd_retval
cmd_reload_settings_exec(__unused struct cmd *self, struct cmdq_item *item)
{
	struct client	*c;

	todo_reload_settings(cmdq_get_client(item));
	schedule_reload_settings();
	recalculate_sizes();
	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			server_redraw_client(c);
	}
	return (CMD_RETURN_NORMAL);
}
