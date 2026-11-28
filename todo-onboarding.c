/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * The first-run screens: welcome, agents, import and result.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "todo.h"

enum todo_onboarding_stage {
	TODO_ONBOARDING_WELCOME,
	TODO_ONBOARDING_AGENTS,
	TODO_ONBOARDING_IMPORT,
	TODO_ONBOARDING_RESULT
};

enum todo_onboarding_status {
	TODO_ONBOARDING_CREATED,
	TODO_ONBOARDING_EXISTING,
	TODO_ONBOARDING_FAILED
};

/* A folder on the import screen, as the candidates were when it opened. */
struct todo_onboarding_row {
	char			*dir;
	char			*name;
	int			 checked;
};

struct todo_onboarding_result {
	char			*dir;
	char			*name;
	enum todo_onboarding_status status;
	char			*reason;
};

struct todo_onboarding_data {
	struct screen		 screen;
	enum todo_onboarding_stage stage;
	struct todo_onboarding_row *rows;
	u_int			 nrows;
	u_int			 cursor;
	u_int			 offset;
	struct todo_onboarding_result *results;
	u_int			 nresults;
	char			*message;
};

struct todo_onboarding_line {
	char			*text;
	enum todo_colour_role	 role;
	int			 list;
};

struct todo_onboarding_lines {
	struct todo_onboarding_line *list;
	u_int			 n;
};

struct todo_onboarding_prompt {
	u_int			 wp_id;
};

static struct screen *todo_onboarding_init(struct window_mode_entry *,
		     struct cmdq_item *, struct cmd_find_state *,
		     struct args *);
static void	todo_onboarding_free(struct window_mode_entry *);
static void	todo_onboarding_resize(struct window_mode_entry *, u_int,
		     u_int);
static void	todo_onboarding_key(struct window_mode_entry *, struct client *,
		     struct session *, struct winlink *, key_code,
		     struct mouse_event *);

static enum cmd_retval
todo_onboarding_continue_callback(__unused struct cmdq_item *, void *);
static enum cmd_retval
todo_onboarding_recalculate_callback(__unused struct cmdq_item *, void *);
static enum prompt_result
todo_onboarding_prompt_callback(struct client *, void *, const char *,
    enum prompt_key_result);
static void	todo_onboarding_draw(struct window_mode_entry *);
static void	todo_onboarding_enter_import(struct window_mode_entry *);
static void	todo_onboarding_import(struct window_mode_entry *,
		     struct client *);
static void	todo_onboarding_move(struct window_mode_entry *, int);
static void	todo_onboarding_prompt(struct window_mode_entry *,
		     struct client *);
static enum todo_onboarding_status
todo_onboarding_register(const char *);
static void	todo_onboarding_toggle(struct window_mode_entry *);

const struct window_mode todo_onboarding_mode = {
	.name = "todo-onboarding",

	.init = todo_onboarding_init,
	.free = todo_onboarding_free,
	.resize = todo_onboarding_resize,
	.key = todo_onboarding_key,
};

static void
todo_onboarding_add(struct todo_onboarding_lines *lines,
    enum todo_colour_role role, const char *fmt, ...)
{
	va_list	 ap;
	char	*text;

	va_start(ap, fmt);
	xvasprintf(&text, fmt, ap);
	va_end(ap);

	lines->list = xreallocarray(lines->list, lines->n + 1,
	    sizeof *lines->list);
	lines->list[lines->n].text = text;
	lines->list[lines->n].role = role;
	lines->list[lines->n].list = 0;
	lines->n++;
}

/* Line the last line up with the lines of the list it follows. */
static void
todo_onboarding_in_list(struct todo_onboarding_lines *lines)
{
	lines->list[lines->n - 1].list = 1;
}

static void
todo_onboarding_lines_free(struct todo_onboarding_lines *lines)
{
	u_int	i;

	for (i = 0; i < lines->n; i++)
		free(lines->list[i].text);
	free(lines->list);
}

static void
todo_onboarding_message_set(struct todo_onboarding_data *data,
    const char *message)
{
	free(data->message);
	data->message = NULL;
	if (message != NULL)
		data->message = xstrdup(message);
}

static void
todo_onboarding_rows_free(struct todo_onboarding_data *data)
{
	u_int	i;

	for (i = 0; i < data->nrows; i++) {
		free(data->rows[i].dir);
		free(data->rows[i].name);
	}
	free(data->rows);
	data->rows = NULL;
	data->nrows = 0;
	data->cursor = 0;
	data->offset = 0;
}

static void
todo_onboarding_results_free(struct todo_onboarding_data *data)
{
	u_int	i;

	for (i = 0; i < data->nresults; i++) {
		free(data->results[i].dir);
		free(data->results[i].name);
		free(data->results[i].reason);
	}
	free(data->results);
	data->results = NULL;
	data->nresults = 0;
}

static void
todo_onboarding_result_add(struct todo_onboarding_data *data, const char *dir,
    const char *name, enum todo_onboarding_status status, const char *reason)
{
	struct todo_onboarding_result	*r;

	data->results = xreallocarray(data->results, data->nresults + 1,
	    sizeof *data->results);
	r = &data->results[data->nresults++];
	r->dir = xstrdup(dir);
	r->name = xstrdup(name);
	r->status = status;
	r->reason = NULL;
	if (reason != NULL)
		r->reason = xstrdup(reason);
}

/* The folder name a project added by hand is shown by. */
static char *
todo_onboarding_basename(const char *dir)
{
	const char	*slash;

	if ((slash = strrchr(dir, '/')) != NULL && slash[1] != '\0')
		return (xstrdup(slash + 1));
	return (xstrdup(dir));
}

static u_int
todo_onboarding_history_count(void)
{
	struct todo_candidate	*candidates;
	u_int			 n, i;

	n = todo_history_candidates(&candidates);
	for (i = 0; i < n; i++) {
		free(candidates[i].dir);
		free(candidates[i].name);
	}
	free(candidates);
	return (n);
}

static u_int
todo_onboarding_checked(struct todo_onboarding_data *data)
{
	u_int	i, n = 0;

	for (i = 0; i < data->nrows; i++) {
		if (data->rows[i].checked)
			n++;
	}
	return (n);
}

static int
todo_onboarding_done(struct todo_onboarding_data *data)
{
	u_int	i;

	for (i = 0; i < data->nresults; i++) {
		if (data->results[i].status != TODO_ONBOARDING_FAILED)
			return (1);
	}
	return (0);
}

static void
todo_onboarding_build_welcome(struct todo_onboarding_lines *lines)
{
	todo_onboarding_add(lines, TODO_ROLE_ACCENT, "amux");
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM, "press any key");
}

static void
todo_onboarding_build_agents(struct todo_onboarding_lines *lines)
{
	char	*path;
	u_int	 i, n;

	todo_onboarding_add(lines, TODO_ROLE_ACCENT, tr(MSG_ONBOARD_AGENTS));
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	for (i = 0; i < 3; i++) {
		if ((path = todo_path_search(todo_agent_names[i])) != NULL) {
			todo_onboarding_add(lines, TODO_ROLE_OK,
			    tr(MSG_ONBOARD_INSTALLED),
			    todo_agent_display_names[i]);
			free(path);
			todo_onboarding_in_list(lines);
		} else {
			todo_onboarding_add(lines, TODO_ROLE_TEXT,
			    tr(MSG_ONBOARD_MISSING), todo_agent_display_names[i]);
			todo_onboarding_in_list(lines);
		}
	}
	n = todo_onboarding_history_count();
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	todo_onboarding_add(lines, TODO_ROLE_TEXT,
	    tr(MSG_ONBOARD_FOUND), n);
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
	    tr(MSG_ONBOARD_AGENTS_KEYS));
}

static void
todo_onboarding_build_import(struct todo_onboarding_data *data,
    struct todo_onboarding_lines *lines, u_int sy)
{
	struct todo_onboarding_row	*row;
	u_int				 avail, checked, fixed, i, visible;
	char				*dir;

	fixed = 6 + (data->message != NULL ? 1 : 0);
	todo_onboarding_add(lines, TODO_ROLE_ACCENT,
	    tr(MSG_ONBOARD_IMPORT));
	todo_onboarding_add(lines, TODO_ROLE_TEXT,
	    tr(MSG_ONBOARD_IMPORT_DESC));
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	if (data->nrows == 0) {
		todo_onboarding_add(lines, TODO_ROLE_TEXT,
		    tr(MSG_ONBOARD_NONE));
	} else {
		avail = sy > fixed ? sy - fixed : 1;
		if (data->cursor >= data->nrows)
			data->cursor = data->nrows - 1;
		if (data->nrows <= avail) {
			data->offset = 0;
			visible = data->nrows;
		} else {
			if (data->cursor < data->offset)
				data->offset = data->cursor;
			if (data->cursor >= data->offset + avail)
				data->offset = data->cursor - avail + 1;
			visible = avail;
		}
		for (i = data->offset; i < data->offset + visible; i++) {
			row = &data->rows[i];
			dir = todo_short_dir(row->dir);
			todo_onboarding_add(lines, i == data->cursor ?
			    TODO_ROLE_ACCENT : TODO_ROLE_TEXT,
			    "%s [%c] %s  %s", i == data->cursor ? "›" : " ",
			    row->checked ? 'x' : ' ', row->name, dir);
			todo_onboarding_in_list(lines);
			free(dir);
		}
	}
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	checked = todo_onboarding_checked(data);
	todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
	    tr(MSG_ONBOARD_SELECT), checked);
	if (data->message != NULL)
		todo_onboarding_add(lines, TODO_ROLE_TEXT, "%s", data->message);
}

static void
todo_onboarding_build_result(struct todo_onboarding_data *data,
    struct todo_onboarding_lines *lines, u_int sy)
{
	struct todo_onboarding_result	*r;
	u_int				 avail, created = 0, existing = 0, failed = 0;
	u_int				 i, shown;
	char				*dir;

	for (i = 0; i < data->nresults; i++) {
		switch (data->results[i].status) {
		case TODO_ONBOARDING_CREATED:
			created++;
			break;
		case TODO_ONBOARDING_EXISTING:
			existing++;
			break;
		case TODO_ONBOARDING_FAILED:
			failed++;
			break;
		}
	}

	todo_onboarding_add(lines, TODO_ROLE_ACCENT,
	    tr(MSG_ONBOARD_RESULT));
	todo_onboarding_add(lines, TODO_ROLE_TEXT,
	    tr(MSG_ONBOARD_COUNTS), created, existing, failed);
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");

	/* Keep the heading, the counts and the keys when the rows overflow. */
	avail = sy > 5 ? sy - 5 : 1;
	shown = data->nresults;
	if (shown > avail / 2)
		shown = avail > 1 ? (avail - 1) / 2 : 0;
	for (i = 0; i < shown; i++) {
		r = &data->results[i];
		dir = todo_short_dir(r->dir);
		switch (r->status) {
		case TODO_ONBOARDING_CREATED:
			todo_onboarding_add(lines, TODO_ROLE_OK,
			    tr(MSG_ONBOARD_CREATED), r->name);
			todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
			    "%s", dir);
			break;
		case TODO_ONBOARDING_EXISTING:
			todo_onboarding_add(lines, TODO_ROLE_TEXT,
			    tr(MSG_ONBOARD_EXISTING), r->name);
			todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
			    "%s", dir);
			break;
		case TODO_ONBOARDING_FAILED:
			todo_onboarding_add(lines, TODO_ROLE_ERROR,
			    tr(MSG_ONBOARD_FAILED), r->name);
			if (r->reason != NULL)
				todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
				    "%s  (%s)", dir, r->reason);
			else
				todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
				    "%s", dir);
			break;
		}
		free(dir);
	}
	if (shown < data->nresults)
		todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
		    tr(MSG_ONBOARD_MORE), data->nresults - shown);
	todo_onboarding_add(lines, TODO_ROLE_TEXT, " ");
	if (todo_onboarding_done(data)) {
		todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
		    tr(MSG_ONBOARD_CONTINUE));
	} else {
		todo_onboarding_add(lines, TODO_ROLE_TEXT_DIM,
		    tr(MSG_ONBOARD_BACK));
	}
}

static void
todo_onboarding_draw(struct window_mode_entry *wme)
{
	struct todo_onboarding_data	*data = wme->data;
	struct todo_onboarding_lines	 lines = { NULL, 0 };
	struct screen			*s = &data->screen;
	struct screen_write_ctx		 ctx;
	struct grid_cell		 gc;
	int				 colour;
	u_int				 i, j, sx, sy, width, x, y;
	u_int				 w, listwidth = 0;

	sx = screen_size_x(s);
	sy = screen_size_y(s);
	switch (data->stage) {
	case TODO_ONBOARDING_WELCOME:
		todo_onboarding_build_welcome(&lines);
		break;
	case TODO_ONBOARDING_AGENTS:
		todo_onboarding_build_agents(&lines);
		break;
	case TODO_ONBOARDING_IMPORT:
		todo_onboarding_build_import(data, &lines, sy);
		break;
	case TODO_ONBOARDING_RESULT:
		todo_onboarding_build_result(data, &lines, sy);
		break;
	}

	screen_write_start(&ctx, s);
	screen_write_clearscreen(&ctx, 8);
	y = sy > lines.n ? (sy - lines.n) / 2 : 0;
	for (i = 0; i < lines.n; i++) {
		if (y + i >= sy)
			continue;
		width = utf8_cstrwidth(lines.list[i].text);
		if (lines.list[i].list) {
			if (i == 0 || !lines.list[i - 1].list) {
				listwidth = 0;
				for (j = i; j < lines.n && lines.list[j].list;
				    j++) {
					w = utf8_cstrwidth(lines.list[j].text);
					if (w > listwidth)
						listwidth = w;
				}
			}
			width = listwidth;
		}
		x = width < sx ? (sx - width) / 2 : 0;
		if (x >= sx)
			continue;
		memcpy(&gc, &grid_default_cell, sizeof gc);
		gc.flags |= GRID_FLAG_NOPALETTE;
		colour = colour_fromstring(todo_colour(lines.list[i].role));
		if (colour != -1)
			gc.fg = colour;
		screen_write_cursormove(&ctx, x, y + i, 0);
		screen_write_nputs(&ctx, (ssize_t)(sx - x), &gc, "%s",
		    lines.list[i].text);
	}
	screen_write_stop(&ctx);
	todo_onboarding_lines_free(&lines);
}

/*
 * Sizes cannot change while a mode is being set up or torn down, so wait for
 * a later queue turn to let the side status come and go.
 */
static void
todo_onboarding_recalculate(void)
{
	cmdq_append(NULL, cmdq_get_callback(
	    todo_onboarding_recalculate_callback, NULL));
}

static struct screen *
todo_onboarding_init(struct window_mode_entry *wme,
    __unused struct cmdq_item *item, __unused struct cmd_find_state *fs,
    __unused struct args *args)
{
	struct window_pane		*wp = wme->wp;
	struct todo_onboarding_data	*data;
	struct screen			*s;

	wme->data = data = xcalloc(1, sizeof *data);
	data->stage = TODO_ONBOARDING_WELCOME;

	s = &data->screen;
	screen_init(s, screen_size_x(&wp->base), screen_size_y(&wp->base), 0);
	s->mode &= ~MODE_CURSOR;

	todo_onboarding_draw(wme);
	todo_onboarding_recalculate();

	return (s);
}

static void
todo_onboarding_free(struct window_mode_entry *wme)
{
	struct todo_onboarding_data	*data = wme->data;

	screen_free(&data->screen);
	todo_onboarding_rows_free(data);
	todo_onboarding_results_free(data);
	free(data->message);
	free(data);

	todo_onboarding_recalculate();
}

static void
todo_onboarding_resize(struct window_mode_entry *wme, u_int sx, u_int sy)
{
	struct todo_onboarding_data	*data = wme->data;

	screen_resize(&data->screen, sx, sy, 0);
	todo_onboarding_draw(wme);
}

static void
todo_onboarding_enter_import(struct window_mode_entry *wme)
{
	struct todo_onboarding_data	*data = wme->data;
	struct todo_candidate		*candidates;
	u_int				 n, i;

	todo_onboarding_rows_free(data);
	n = todo_history_candidates(&candidates);
	if (n != 0) {
		data->rows = xcalloc(n, sizeof *data->rows);
		for (i = 0; i < n; i++) {
			data->rows[i].dir = candidates[i].dir;
			data->rows[i].name = candidates[i].name;
			data->rows[i].checked = 0;
		}
		data->nrows = n;
	}
	free(candidates);
	todo_onboarding_message_set(data, NULL);
	data->stage = TODO_ONBOARDING_IMPORT;
}

static void
todo_onboarding_move(struct window_mode_entry *wme, int delta)
{
	struct todo_onboarding_data	*data = wme->data;

	if (data->nrows == 0)
		return;
	if (delta < 0 && data->cursor > 0)
		data->cursor--;
	else if (delta > 0 && data->cursor + 1 < data->nrows)
		data->cursor++;
}

static void
todo_onboarding_toggle(struct window_mode_entry *wme)
{
	struct todo_onboarding_data	*data = wme->data;

	if (data->nrows == 0)
		return;
	data->rows[data->cursor].checked =
	    !data->rows[data->cursor].checked;
}

static enum todo_onboarding_status
todo_onboarding_register(const char *path)
{
	if (todo_find_project_dir(path) != NULL)
		return (TODO_ONBOARDING_EXISTING);
	todo_add_project(path);
	return (TODO_ONBOARDING_CREATED);
}

static void
todo_onboarding_import(struct window_mode_entry *wme, struct client *c)
{
	struct todo_onboarding_data	*data = wme->data;
	struct todo_onboarding_row	*row;
	enum todo_onboarding_status	 status;
	char				*path;
	u_int				 i;

	todo_onboarding_results_free(data);
	for (i = 0; i < data->nrows; i++) {
		row = &data->rows[i];
		if (!row->checked)
			continue;
		path = todo_project_path(c, row->dir);
		if (path == NULL) {
			todo_onboarding_result_add(data, row->dir, row->name,
			    TODO_ONBOARDING_FAILED, tr(MSG_ONBOARD_NO_FOLDER));
			continue;
		}
		status = todo_onboarding_register(path);
		todo_onboarding_result_add(data, path, row->name, status,
		    NULL);
		free(path);
	}
	data->stage = TODO_ONBOARDING_RESULT;
}

static void
todo_onboarding_prompt(struct window_mode_entry *wme, struct client *c)
{
	struct todo_onboarding_prompt	*prompt;

	if (c == NULL)
		return;
	prompt = xmalloc(sizeof *prompt);
	prompt->wp_id = wme->wp->id;
	status_prompt_set(c, NULL, tr(MSG_ONBOARD_FOLDER_PROMPT), NULL,
	    todo_onboarding_prompt_callback, free, prompt, 0,
	    PROMPT_TYPE_COMMAND);
}

static enum prompt_result
todo_onboarding_prompt_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_onboarding_prompt	*prompt = data;
	struct todo_onboarding_data	*od;
	struct window_mode_entry	*wme;
	struct window_pane		*wp;
	enum todo_onboarding_status	 status;
	char				*path, *name;

	if (c == NULL || s == NULL || *s == '\0' ||
	    (c->flags & CLIENT_DEAD))
		return (PROMPT_CLOSE);
	if ((wp = window_pane_find_by_id(prompt->wp_id)) == NULL)
		return (PROMPT_CLOSE);
	if ((wme = TAILQ_FIRST(&wp->modes)) == NULL ||
	    wme->mode != &todo_onboarding_mode)
		return (PROMPT_CLOSE);

	if ((path = todo_project_path(c, s)) == NULL) {
		status_message_set(c, -1, 1, 0, 0, "no such directory: %s", s);
		return (PROMPT_CLOSE);
	}
	od = wme->data;
	name = todo_onboarding_basename(path);
	status = todo_onboarding_register(path);
	todo_onboarding_results_free(od);
	todo_onboarding_result_add(od, path, name, status, NULL);
	od->stage = TODO_ONBOARDING_RESULT;
	todo_onboarding_message_set(od, NULL);
	todo_onboarding_draw(wme);
	wp->flags |= PANE_REDRAW;
	free(name);
	free(path);
	return (PROMPT_CLOSE);
}

static enum cmd_retval
todo_onboarding_continue_callback(__unused struct cmdq_item *item, void *data)
{
	struct client	*c = data;
	struct session	*first;

	/* Only the session plain amux made is closed when the user moves on. */
	if (c->session != NULL &&
	    options_get_only(c->session->options, "@amux_start") != NULL)
		todo_open_home(c);
	else if ((~c->flags & CLIENT_DEAD) &&
	    (first = todo_first_project_session()) != NULL)
		server_client_set_session(c, first);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

static enum cmd_retval
todo_onboarding_recalculate_callback(__unused struct cmdq_item *item,
    __unused void *data)
{
	struct client	*c;

	recalculate_sizes();
	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			server_redraw_client(c);
	}
	return (CMD_RETURN_NORMAL);
}

static void
todo_onboarding_key(struct window_mode_entry *wme, struct client *c,
    __unused struct session *s, __unused struct winlink *wl, key_code key,
    __unused struct mouse_event *m)
{
	struct todo_onboarding_data	*data = wme->data;
	struct window_pane		*wp = wme->wp;
	u_int				 i;

	if (KEYC_IS_MOUSE(key))
		return;
	todo_onboarding_message_set(data, NULL);

	switch (data->stage) {
	case TODO_ONBOARDING_WELCOME:
		data->stage = TODO_ONBOARDING_AGENTS;
		break;
	case TODO_ONBOARDING_AGENTS:
		if (key == '\r')
			todo_onboarding_enter_import(wme);
		else if (key == 'q') {
			if (c != NULL)
				server_client_detach(c, MSG_DETACH);
			return;
		}
		break;
	case TODO_ONBOARDING_IMPORT:
		if (key == 'j' || key == KEYC_DOWN)
			todo_onboarding_move(wme, 1);
		else if (key == 'k' || key == KEYC_UP)
			todo_onboarding_move(wme, -1);
		else if (key == ' ')
			todo_onboarding_toggle(wme);
		else if (key == '\r') {
			if (todo_onboarding_checked(data) == 0) {
				todo_onboarding_message_set(data,
				    tr(MSG_ONBOARD_PICK));
				break;
			}
			todo_onboarding_import(wme, c);
		} else if (key == 'a')
			todo_onboarding_prompt(wme, c);
		else if (key == 'q') {
			if (c != NULL)
				server_client_detach(c, MSG_DETACH);
			return;
		}
		break;
	case TODO_ONBOARDING_RESULT:
		if (key == '\r') {
			if (todo_onboarding_done(data)) {
				window_pane_reset_mode(wp);
				if (c != NULL && (~c->flags & CLIENT_DEAD)) {
					c->references++;
					cmdq_append(NULL, cmdq_get_callback(
					    todo_onboarding_continue_callback,
					    c));
				}
				return;
			}
			for (i = 0; i < data->nrows; i++)
				data->rows[i].checked = 0;
			data->stage = TODO_ONBOARDING_IMPORT;
		} else if (key == 'a')
			todo_onboarding_prompt(wme, c);
		else if (key == 'q') {
			if (c != NULL)
				server_client_detach(c, MSG_DETACH);
			return;
		}
		break;
	}

	todo_onboarding_draw(wme);
	wp->flags |= PANE_REDRAW;
}

/* Whether the client's active pane shows the first-run screens. */
int
todo_onboarding(struct client *c)
{
	struct window_mode_entry	*wme;
	struct window_pane		*wp;

	if (c == NULL || c->session == NULL || c->session->curw == NULL)
		return (0);
	wp = c->session->curw->window->active;
	TAILQ_FOREACH(wme, &wp->modes, entry) {
		if (wme->mode == &todo_onboarding_mode)
			return (1);
	}
	return (0);
}
