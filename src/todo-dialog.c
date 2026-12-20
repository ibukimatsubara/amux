/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * The action dialog the "m" key opens on a card.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <dirent.h>
#include <errno.h>
#include <event.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#endif

#include "tmux.h"
#include "todo.h"

/* The conversations the action dialog lists before a row for all of them. */
#define TODO_DIALOG_CONVERSATIONS 5

/* What a row of the action dialog does. */
enum todo_dialog_type {
	TODO_DIALOG_NONE,
	TODO_DIALOG_NEW,
	TODO_DIALOG_SHELL,
	TODO_DIALOG_CONVERSATION,
	TODO_DIALOG_ALL,
	TODO_DIALOG_ACTION,
	TODO_DIALOG_STATE,
	TODO_DIALOG_DUE,
	TODO_DIALOG_DEFER,
	TODO_DIALOG_MOVE,
	TODO_DIALOG_SNIPPET
};

struct todo_dialog_row {
	enum todo_dialog_type	 type;
	char			*session_id;	/* a conversation amux-todo keeps */
	u_int			 window;	/* or an open window without one */
	const char		*name;		/* the action or state */
	int64_t			 project_id;	/* or the project to move to */
	int			 deferred;	/* or put it under あとで判断 */
	char			*text;		/* the snippet */
	int			 agent_set;	/* and the agent it starts */
	enum todo_agent		 agent;
	char			*model;
	char			*effort;
};

/* The card the action dialog was opened on and what its rows do. */
struct todo_dialog_data {
	struct client		*c;
	struct todo_card	 card;
	int64_t			 project_id;	/* the project it was opened on */
	struct todo_dialog_row	*rows;
	u_int			 n;
	u_int			 chosen;
};

/* A conversation the dialog lists: kept by amux-todo, open, or both. */
struct todo_dialog_entry {
	struct todo_conversation *conv;
	struct winlink		*wl;
	time_t			 at;
};

static char *
todo_ago(time_t at);
static char *
todo_cut(const char *text, u_int width);
static int
todo_dialog_entry_cmp(const void *a0, const void *b0);
static void
todo_dialog_add_entry(struct todo_dialog_entry **list, u_int *n,
    struct todo_conversation *conv, struct winlink *wl, time_t at);
static void
todo_dialog_add_conversations(struct todo_dialog_entry **, u_int *,
    struct todo_project *, enum todo_card_kind, int64_t);
static u_int
todo_dialog_entries(struct session *sp, int64_t project_id,
    struct todo_card *card, const struct github_card *gc,
    struct todo_dialog_entry **listp);
static char *
todo_dialog_entry_text(struct todo_dialog_entry *e, u_int width);
static void
todo_dialog_add_row(char ***items, struct todo_dialog_row **rows, u_int *n,
    char *text, enum todo_dialog_type type);
static enum cmd_retval
todo_dialog_project(__unused struct cmdq_item *item, void *data);
static void
todo_dialog_free(struct todo_dialog_data *dd);
static void
todo_dialog_conversation(struct client *c, struct cmdq_item *item,
    struct session *sp, struct todo_card *card, struct todo_dialog_row *row);
static enum cmd_retval
todo_dialog_run(struct cmdq_item *item, void *data);
static void
todo_dialog_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data);
static void	todo_dialog_open(struct client *, int);
static void	todo_dialog_show(struct client *, struct todo_card *,
		    int64_t, char *, char **, struct todo_dialog_row *, u_int,
		    int);
static void	todo_due_prompt(struct client *, struct todo_card *,
		    int64_t);
static char	*todo_snippet_settings(const struct todo_snippet *, int);
static char	*todo_snippet_row(char *, const char *,
		    const struct todo_snippet *, u_int);

/* How long ago, in the words of the action dialog. */
static char *
todo_ago(time_t at)
{
	time_t	 d = time(NULL) - at;
	char	*out;

	if (d < 60)
		return (xstrdup(tr(MSG_AGO_NOW)));
	if (d < 3600)
		xasprintf(&out, tr(MSG_AGO_MIN), (long long)(d / 60));
	else if (d < 86400)
		xasprintf(&out, tr(MSG_AGO_HOUR), (long long)(d / 3600));
	else if (d < 2 * 86400)
		out = xstrdup(tr(MSG_AGO_YESTERDAY));
	else
		xasprintf(&out, tr(MSG_AGO_DAY), (long long)(d / 86400));
	return (out);
}

/* The text cut to width cells. */
static char *
todo_cut(const char *text, u_int width)
{
	struct utf8_data	*ud;
	u_int			 i, used = 0;
	char			*out;

	ud = utf8_fromcstr(text);
	for (i = 0; ud[i].size != 0; i++) {
		if (used + ud[i].width > width)
			break;
		used += ud[i].width;
	}
	ud[i].size = 0;
	out = utf8_tocstr(ud);
	free(ud);
	return (out);
}

static char *
todo_cut_tail(const char *text, u_int width)
{
	struct utf8_data	*ud;
	u_int			 i, used = 0;
	char			*out;

	ud = utf8_fromcstr(text);
	i = utf8_strlen(ud);
	while (i > 0 && used + ud[i - 1].width <= width) {
		used += ud[i - 1].width;
		i--;
	}
	while (ud[i].size != 0 && ud[i].width == 0)
		i++;
	out = utf8_tocstr(&ud[i]);
	free(ud);
	return (out);
}

/*
 * Newest first, a total order so the newest comes first however the list
 * reaches the sort: at the same second, a window without a recorded
 * conversation comes before one with it; recorded conversations go by the
 * order amux-todo recorded them in, which compares across projects; windows
 * without one go by the newest id.
 */
static int
todo_dialog_entry_cmp(const void *a0, const void *b0)
{
	const struct todo_dialog_entry	*a = a0, *b = b0;

	if (a->at != b->at)
		return (a->at > b->at ? -1 : 1);
	if ((a->conv == NULL) != (b->conv == NULL))
		return (a->conv == NULL ? -1 : 1);
	if (a->conv != NULL)
		return (a->conv->order > b->conv->order ? -1 :
		    (a->conv->order < b->conv->order));
	if (a->wl->window->id != b->wl->window->id)
		return (a->wl->window->id > b->wl->window->id ? -1 : 1);
	return (0);
}

static void
todo_dialog_add_entry(struct todo_dialog_entry **list, u_int *n,
    struct todo_conversation *conv, struct winlink *wl, time_t at)
{
	struct todo_dialog_entry	*e;

	*list = xreallocarray(*list, *n + 1, sizeof **list);
	e = &(*list)[(*n)++];
	e->conv = conv;
	e->wl = wl;
	e->at = at;
}

/* Add one card's recorded conversations from a project's index. */
static void
todo_dialog_add_conversations(struct todo_dialog_entry **list, u_int *n,
    struct todo_project *p, enum todo_card_kind kind, int64_t number)
{
	struct todo_conversation	key, *tc;
	char			 empty[] = "";

	memset(&key, 0, sizeof key);
	key.kind = kind;
	key.number = number;
	key.order = INT64_MIN;
	key.session_id = empty;
	for (tc = RB_NFIND(todo_conversation_index, &p->conversation_index,
	    &key); tc != NULL && tc->kind == kind && tc->number == number;
	    tc = RB_NEXT(todo_conversation_index, &p->conversation_index, tc))
		todo_dialog_add_entry(list, n, tc, NULL, tc->created_at);
}

/*
 * A card's conversations, newest first: its own and, for a PR, its linked
 * Issues', each with its window if open, then open windows without one, such
 * as shells.
 */
static u_int
todo_dialog_entries(struct session *sp, int64_t project_id,
    struct todo_card *card, const struct github_card *gc,
    struct todo_dialog_entry **listp)
{
	struct todo_dialog_entry	*list = NULL;
	struct todo_project		*p = NULL;
	struct winlink			**wlp;
	struct options			*oo;
	const char			*id;
	u_int				 n = 0, count, i, j;

	/*
	 * A TODO's id is unique across the projects, and moving one does not
	 * rewrite the conversations, so look in every project for it.
	 */
	if (card->kind == TODO_CARD_TODO) {
		RB_FOREACH(p, todo_projects, &todo_projects)
			todo_dialog_add_conversations(&list, &n, p, card->kind,
			    card->id);
	} else if ((p = todo_find_project(project_id)) != NULL) {
		todo_dialog_add_conversations(&list, &n, p, card->kind,
		    card->id);
		if (card->kind == TODO_CARD_PR && gc != NULL) {
			for (i = 0; i < gc->nissues; i++)
				todo_dialog_add_conversations(&list, &n, p,
				    TODO_CARD_ISSUE, gc->issues[i]);
		}
	}
	count = todo_card_windows(sp, card, gc, &wlp);
	for (i = 0; i < count; i++) {
		oo = wlp[i]->window->options;
		id = NULL;
		if (options_get_only(oo, "@conversation") != NULL)
			id = options_get_string(oo, "@conversation");
		for (j = 0; id != NULL && j < n; j++) {
			if (list[j].wl == NULL &&
			    strcmp(list[j].conv->session_id, id) == 0)
				break;
		}
		if (id != NULL && j < n)
			list[j].wl = wlp[i];
		else {
			todo_dialog_add_entry(&list, &n, NULL, wlp[i],
			    wlp[i]->window->creation_time.tv_sec);
		}
	}
	free(wlp);
	if (n != 0)
		qsort(list, n, sizeof *list, todo_dialog_entry_cmp);
	*listp = list;
	return (n);
}

/*
 * Who started the card's newest conversation, or NULL when no one is named.
 * Shell windows are skipped. A conversation amux-todo keeps names the starter
 * it recorded; a window not recorded yet names the one on its @started_by,
 * which a window opened from the board does not have.
 */
const char *
todo_card_started_by(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct todo_dialog_entry	*list;
	struct options			*oo;
	const char			*by = NULL;
	int64_t				 project_id;
	u_int				 n, i;

	if (s == NULL || !todo_project_id(s, &project_id))
		return (NULL);
	n = todo_dialog_entries(s, project_id, card, gc, &list);
	for (i = 0; i < n; i++) {
		if (list[i].conv != NULL) {
			by = list[i].conv->started_by;
			break;
		}
		oo = list[i].wl->window->options;
		if (options_get_only(oo, "@card_shell") != NULL)
			continue;
		if (options_get_only(oo, "@started_by") != NULL)
			by = options_get_string(oo, "@started_by");
		break;
	}
	free(list);
	return (by);
}

/*
 * A conversation's row: how long ago, its title, then who started it and its
 * state. Only the title is cut to fit.
 */
static char *
todo_dialog_entry_text(struct todo_dialog_entry *e, u_int width)
{
	struct options	*oo = (e->wl != NULL) ? e->wl->window->options : NULL;
	const char	*title = "Claude Code", *state = "", *value, *agent;
	const char	*by = NULL;
	char		*ago, *cut, *out, *tail;
	u_int		 used, i;

	if (e->conv != NULL && e->conv->title != NULL &&
	    *e->conv->title != '\0')
		title = todo_display_title(e->conv->title);
	else if (oo != NULL) {
		if (options_get_only(oo, "@card_shell") != NULL)
			title = tr(MSG_AGENT_SHELL);
		else if (options_get_only(oo, "@card_agent") != NULL) {
			agent = options_get_string(oo, "@card_agent");
			for (i = 0; i < TODO_AGENT_COUNT; i++) {
				if (strcmp(agent, todo_agent_names[i]) == 0) {
					title = todo_agent_display_names[i];
					break;
				}
			}
		}
	}
	if (oo != NULL && options_get_only(oo, "@ai_state") != NULL) {
		value = options_get_string(oo, "@ai_state");
		if (strcmp(value, "working") == 0)
			state = tr(MSG_AI_WORKING);
		else if (strcmp(value, "waiting") == 0)
			state = tr(MSG_AI_WAITING);
		else if (strcmp(value, "replied") == 0)
			state = tr(MSG_AI_REPLIED);
	}
	ago = todo_ago(e->at);
	if (oo != NULL && options_get_only(oo, "@started_by") != NULL)
		by = options_get_string(oo, "@started_by");
	if (by == NULL && e->conv != NULL && e->conv->started_by != NULL)
		by = e->conv->started_by;
	xasprintf(&tail, "%s%s%s%s", by != NULL ? "  by " : "",
	    by != NULL ? by : "", *state != '\0' ? "  " : "", state);
	used = utf8_cstrwidth(ago) + 2 + utf8_cstrwidth(tail);
	cut = todo_cut(title, width > used ? width - used : 0);
	xasprintf(&out, "%s  %s%s", ago, cut, tail);
	free(cut);
	free(ago);
	free(tail);
	return (out);
}

static void
todo_dialog_add_row(char ***items, struct todo_dialog_row **rows, u_int *n,
    char *text, enum todo_dialog_type type)
{
	struct todo_dialog_row	*row;

	*items = xreallocarray(*items, *n + 1, sizeof **items);
	*rows = xreallocarray(*rows, *n + 1, sizeof **rows);
	(*items)[*n] = text;
	row = &(*rows)[(*n)++];
	memset(row, 0, sizeof *row);
	row->type = type;
}

int
todo_is_action_key(enum todo_action action, key_code key)
{
	u_int	i;

	for (i = 0; i < TODO_KEYS_MAX; i++) {
		if (todo_settings.keys[action][i] == key)
			return (1);
	}
	return (0);
}

/* Whether the client's keys are on the settings screen. */
int
todo_ops(struct client *c)
{
	return (c->todo_mode == TODO_MODE_SETTINGS && !todo_typing(c));
}

/* Handle a key on the settings screen; other keys go on as on the board. */
int
todo_ops_key(struct client *c, __unused struct cmdq_item *item, key_code key)
{
	if (!todo_ops(c))
		return (0);
	return (todo_settings_key(c, key));
}

/* Open the project picker after the dialog has closed. */
static enum cmd_retval
todo_dialog_project(__unused struct cmdq_item *item, void *data)
{
	struct client	*c = data;

	if ((~c->flags & CLIENT_DEAD) && c->session != NULL)
		todo_open_picker(c);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

/*
 * The board's project key while the action dialog is open: close the dialog
 * and open the project picker, as the board does. The picker is opened on a
 * later queue turn, after the menu is gone, so it is not closed with it.
 */
int
todo_dialog_key(struct client *c, key_code key)
{
	if (!todo_is_action_key(TODO_ACTION_PROJECT, key))
		return (0);
	c->references++;
	cmdq_append(c, cmdq_get_callback(todo_dialog_project, c));
	return (1);
}

static void
todo_dialog_free(struct todo_dialog_data *dd)
{
	u_int	i;

	for (i = 0; i < dd->n; i++) {
		free(dd->rows[i].session_id);
		free(dd->rows[i].text);
		free(dd->rows[i].model);
		free(dd->rows[i].effort);
	}
	free(dd->rows);
	free(dd);
}

/* Enter the conversation of a row: its open window, or resume it. */
static void
todo_dialog_conversation(struct client *c, struct cmdq_item *item,
    struct session *sp, struct todo_card *card, struct todo_dialog_row *row)
{
	struct winlink	*wl;
	struct options	*oo;

	if (row->session_id == NULL) {
		wl = winlink_find_by_window_id(&sp->windows, row->window);
		if (wl != NULL)
			todo_enter_card(c, sp, wl);
		return;
	}
	RB_FOREACH(wl, winlinks, &sp->windows) {
		oo = wl->window->options;
		if (options_get_only(oo, "@conversation") != NULL &&
		    strcmp(options_get_string(oo, "@conversation"),
		    row->session_id) == 0) {
			todo_enter_card(c, sp, wl);
			return;
		}
	}
	wl = todo_spawn_card_common(sp, c, item, card, 0, row->agent,
	    NULL, row->model != NULL ? row->model :
	    todo_agent_default_model(row->agent), NULL, row->session_id,
	    sp != c->session, NULL);
	if (wl != NULL)
		todo_enter_card(c, sp, wl);
}

/* Start a new conversation on the card, beginning with the snippet. */
static void
todo_dialog_snippet(struct client *c, struct cmdq_item *item,
    struct session *sp, struct todo_card *card, struct todo_dialog_row *row)
{
	if (row->agent_set) {
		todo_spawn_card_common(sp, c, item, card, 0, row->agent,
		    row->text, row->model, row->effort, NULL,
		    sp != c->session, NULL);
	} else {
		todo_spawn_card_common(sp, c, item, card, 0,
		    todo_settings.agent, row->text, todo_settings.model,
		    todo_settings.effort, NULL, sp != c->session, NULL);
	}
}

/*
 * Enter the selected card's conversation, in the pane it started in.
 * Returns 0 when it has none.
 */
int
todo_card_enter_conversation(struct client *c)
{
	struct todo_card	 card;
	struct todo		 *t;
	struct github_card	 gc = { 0 };
	struct session		*sp;
	struct winlink		*wl;
	int64_t			 project_id;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return (0);
	wl = todo_card_window(sp, &card, &gc, 0);
	if (wl == NULL)
		return (0);
	window_set_active_pane(wl->window, todo_api_card_pane(wl->window), 1);
	todo_enter_card(c, sp, wl);
	return (1);
}

/* A due date being typed for the TODO the dialog was opened on. */
struct todo_due_prompt {
	struct todo_card	 card;
};

static enum prompt_result
todo_due_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_due_prompt	*dp = data;
	char			*due;

	if (s == NULL || (c->flags & CLIENT_DEAD))
		return (PROMPT_CLOSE);
	if (todo_date_input(s, &due) != 0) {
		status_message_set(c, -1, 1, 0, 0, "%s", tr(MSG_DUE_INVALID));
		return (PROMPT_CLOSE);
	}
	todo_set_due(dp->card.id, due);
	free(due);
	return (PROMPT_CLOSE);
}

static void
todo_due_free(void *data)
{
	free(data);
}

static void
todo_due_prompt(struct client *c, struct todo_card *card,
    int64_t project_id)
{
	struct todo_due_prompt	*dp;
	struct todo		*t;

	dp = xmalloc(sizeof *dp);
	dp->card = *card;
	t = todo_find_todo(project_id, card->id);
	status_prompt_set(c, NULL, tr(MSG_DUE_PROMPT),
	    t == NULL ? NULL : t->due, todo_due_callback, todo_due_free, dp,
	    0, PROMPT_TYPE_COMMAND);
}

/*
 * Run the chosen row on a later queue turn, as the menu key handling still
 * uses the window a conversation may replace. Only on the card the dialog
 * was opened on: if it has left the board, nothing happens.
 */
static enum cmd_retval
todo_dialog_run(struct cmdq_item *item, void *data)
{
	struct todo_dialog_data	*dd = data;
	struct todo_dialog_row	*row = &dd->rows[dd->chosen];
	struct client		*c = dd->c;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	struct session		*sp = NULL;
	int64_t			 project_id = 0;

	if ((~c->flags & CLIENT_DEAD) && c->session != NULL &&
	    todo_selected_card(c, &card, &t, &gc, &sp, &project_id) &&
	    project_id == dd->project_id &&
	    card.kind == dd->card.kind && card.id == dd->card.id) {
		switch (row->type) {
		case TODO_DIALOG_NONE:
			break;
		case TODO_DIALOG_NEW:
			todo_new(c, item, 0);
			break;
		case TODO_DIALOG_SHELL:
			todo_new(c, item, 1);
			break;
		case TODO_DIALOG_CONVERSATION:
			todo_dialog_conversation(c, item, sp, &card, row);
			break;
		case TODO_DIALOG_ALL:
			todo_dialog_open(c, 1);
			break;
		case TODO_DIALOG_ACTION:
			todo_action(c, row->name);
			break;
		case TODO_DIALOG_STATE:
			todo_set_card_state(c, row->name);
			break;
		case TODO_DIALOG_DUE:
			todo_due_prompt(c, &card, project_id);
			break;
		case TODO_DIALOG_DEFER:
			todo_set_deferred(c, row->deferred);
			break;
		case TODO_DIALOG_MOVE:
			todo_move_project(c, &card, row->project_id);
			break;
		case TODO_DIALOG_SNIPPET:
			todo_dialog_snippet(c, item, sp, &card, row);
			break;
		}
		c->flags |= CLIENT_REDRAWSTATUS;
		if (row->type != TODO_DIALOG_ALL)
			todo_show(c);
	}
	server_client_unref(c);
	todo_dialog_free(dd);
	return (CMD_RETURN_NORMAL);
}

/* Called once however the dialog closes: a choice, Escape, or its window. */
static void
todo_dialog_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data)
{
	struct todo_dialog_data	*dd = data;
	struct client		*c = dd->c;

	c->flags &= ~CLIENT_TODO_DIALOG;
	c->flags |= CLIENT_REDRAWSTATUS;
	if (idx != UINT_MAX && (~c->flags & CLIENT_DEAD)) {
		dd->chosen = idx;
		cmdq_append(c, cmdq_get_callback(todo_dialog_run, dd));
		return;
	}
	server_client_unref(c);
	todo_dialog_free(dd);
}

/* Open a dialog of rows on a card; takes the title, items and rows. */
static void
todo_dialog_show(struct client *c, struct todo_card *card, int64_t project_id,
    char *title, char **items, struct todo_dialog_row *rows, u_int n,
    int choice)
{
	struct todo_dialog_data	*dd;
	u_int			 i;

	dd = xcalloc(1, sizeof *dd);
	dd->c = c;
	c->references++;
	dd->card = *card;
	dd->project_id = project_id;
	dd->rows = rows;
	dd->n = n;
	amux_dialog_open(c, title, items, n, MENU_NOMOUSE|MENU_TODO_DIALOG,
	    choice, todo_dialog_callback, dd);
	/* After opening: a dialog it replaced clears the flag as it closes. */
	c->flags |= (CLIENT_TODO_DIALOG|CLIENT_REDRAWSTATUS);
	for (i = 0; i < n; i++)
		free(items[i]);
	free(items);
	free(title);
}

/*
 * Open the action dialog on the selected card: its column and state, a new
 * conversation, a snippet, or a shell, the other agents, its conversations
 * (the newest few, or all), then for an Issue or PR its GitHub actions and its
 * column's states.
 */
static void
todo_dialog_open(struct client *c, int all)
{
	static const enum todo_message board_heading_msgs[TODO_COLUMNS] = {
		MSG_COL_TODO, MSG_COL_IMPLEMENT, MSG_COL_REVIEW,
		MSG_COL_APPROVED
	};
	struct todo_dialog_row		*rows = NULL;
	struct todo_dialog_entry	*list;
	struct todo_project		**projects;
	struct todo_card		 card;
	struct todo			*t;
	struct github_card		 gc = { 0 };
	const struct todo_state_info	*info;
	const char			*state = NULL, **states;
	const char			*headings[TODO_COLUMNS];
	struct todo_snippet		*sn;
	char				**items = NULL, *title, *text, *label;
	char				*settings;
	struct session			*sp = NULL;
	int64_t				 project_id = 0;
	u_int				 n = 0, count, shown, i, width, wx;
	u_int				 nprojects, board_column;

	if (!todo_is_board(c->session))
		return;
	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return;
	for (i = 0; i < TODO_COLUMNS; i++)
		headings[i] = tr(board_heading_msgs[i]);
	board_column = c->todo_column;
	if (card.kind == TODO_CARD_TODO) {
		title = xstrdup(todo_display_title(t->title));
		if (t->status == TODO_STATUS_DOING)
			state = tr(MSG_AI_WORKING);
		else if (t->status == TODO_STATUS_DONE)
			state = tr(MSG_STATUS_DONE);
		else
			state = tr(MSG_STATE_TODO);
	} else {
		xasprintf(&title, "#%lld %s", (long long)gc.number, gc.title);
		info = todo_card_state(sp != NULL ? sp : c->session,
		    gc.is_pr, gc.number, gc.state);
		if (info != NULL)
			state = tr(info->text);
	}
	if (state != NULL)
		xasprintf(&text, "-%s · %s", headings[c->todo_column], state);
	else
		xasprintf(&text, "-%s", headings[c->todo_column]);
	todo_dialog_add_row(&items, &rows, &n, text, TODO_DIALOG_NONE);
	todo_dialog_add_row(&items, &rows, &n,
	    xstrdup(tr(MSG_DIALOG_NEW_CONV)), TODO_DIALOG_NEW);
	/* The dialog is as wide as the window less its border. */
	wx = c->session->curw->window->sx;
	width = (wx > 6) ? wx - 6 : 1;

	/* A snippet also starts a new conversation, with its text in it. */
	for (i = 0; i < todo_settings.nsnippets; i++) {
		sn = &todo_settings.snippets[i];
		label = todo_snippet_label(sn->text);
		if (*label == '-') {
			xasprintf(&text, " %s", label);
			free(label);
			label = text;
		}
		settings = todo_snippet_settings(sn, 0);
		text = todo_snippet_row(label, settings, sn, width);
		free(settings);
		todo_dialog_add_row(&items, &rows, &n, text,
		    TODO_DIALOG_SNIPPET);
		rows[n - 1].text = xstrdup(sn->text);
		rows[n - 1].agent_set = sn->agent_set;
		rows[n - 1].agent = sn->agent;
		if (sn->model != NULL)
			rows[n - 1].model = xstrdup(sn->model);
		if (sn->effort != NULL)
			rows[n - 1].effort = xstrdup(sn->effort);
	}
	todo_dialog_add_row(&items, &rows, &n,
	    xstrdup(tr(MSG_DIALOG_OPEN_SHELL)), TODO_DIALOG_SHELL);

	count = todo_dialog_entries(sp != NULL ? sp : c->session,
	    project_id, &card, &gc, &list);
	if (count != 0) {
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_CONVERSATIONS)), TODO_DIALOG_NONE);
	}
	shown = count;
	if (!all && shown > TODO_DIALOG_CONVERSATIONS)
		shown = TODO_DIALOG_CONVERSATIONS;
	for (i = 0; i < shown; i++) {
		todo_dialog_add_row(&items, &rows, &n,
		    todo_dialog_entry_text(&list[i], width),
		    TODO_DIALOG_CONVERSATION);
		if (list[i].conv != NULL) {
			rows[n - 1].session_id =
			    xstrdup(list[i].conv->session_id);
			rows[n - 1].agent = list[i].conv->agent;
			if (list[i].conv->model != NULL)
				rows[n - 1].model =
				    xstrdup(list[i].conv->model);
		} else
			rows[n - 1].window = list[i].wl->window->id;
	}
	if (shown < count) {
		xasprintf(&text, tr(MSG_DIALOG_ALL_CONV), count);
		todo_dialog_add_row(&items, &rows, &n, text, TODO_DIALOG_ALL);
	}
	free(list);

	if (card.kind != TODO_CARD_TODO) {
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_ACTIONS)), TODO_DIALOG_NONE);
		if (card.kind == TODO_CARD_PR) {
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup("Approve"), TODO_DIALOG_ACTION);
			rows[n - 1].name = "approve";
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup(tr(MSG_DIALOG_MERGE)), TODO_DIALOG_ACTION);
			rows[n - 1].name = "merge";
		}
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_CLOSE)), TODO_DIALOG_ACTION);
		rows[n - 1].name = "close";
		states = todo_column_states[board_column];
		for (i = 0; states[i] != NULL; i++) {
			if ((info = todo_state_find(states[i])) == NULL)
				continue;
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup(tr(info->text)), TODO_DIALOG_STATE);
			rows[n - 1].name = info->name;
		}
	}
	if (card.kind == TODO_CARD_TODO && project_id == 0) {
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_MOVE_PROJECT)), TODO_DIALOG_NONE);
		nprojects = todo_ordered_projects(&projects);
		for (i = 0; i < nprojects; i++) {
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup(projects[i]->name), TODO_DIALOG_MOVE);
			rows[n - 1].project_id = projects[i]->project_id;
		}
		free(projects);
	}
	if (card.kind == TODO_CARD_TODO) {
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_ACTIONS)), TODO_DIALOG_NONE);
		todo_dialog_add_row(&items, &rows, &n,
		    xstrdup(tr(MSG_DIALOG_SET_DUE)), TODO_DIALOG_DUE);
	}
	todo_dialog_add_row(&items, &rows, &n,
	    xstrdup(todo_card_deferred(&card, project_id) ?
	    tr(MSG_DIALOG_BACK_LIST) : tr(MSG_DIALOG_MOVE_DEFERRED)),
	    TODO_DIALOG_DEFER);
	rows[n - 1].deferred = !todo_card_deferred(&card, project_id);

	todo_dialog_show(c, &card, project_id, title, items, rows, n, 1);
}

void
todo_menu(struct client *c)
{
	todo_dialog_open(c, 0);
}

static char *
todo_snippet_model(enum todo_agent agent, const char *id, int id_only)
{
	struct todo_model	*models;
	const char		*name;
	char			*out;
	u_int			 n, i;
	int			 duplicate = 0;

	if ((name = todo_agent_model_name(agent, id)) == NULL)
		return (xstrdup(id));
	n = todo_agent_models(agent, &models);
	for (i = 0; i < n; i++) {
		if (strcmp(models[i].id, id) != 0 &&
		    models[i].name != NULL &&
		    strcmp(models[i].name, name) == 0) {
			duplicate = 1;
			break;
		}
	}
	todo_agent_models_free(models);
	if (!duplicate)
		return (xstrdup(name));
	if (id_only)
		return (xstrdup(id));
	xasprintf(&out, "%s (%s)", name, id);
	return (out);
}

/* What a snippet's row shows of the agent, model and effort it starts. */
static char *
todo_snippet_settings(const struct todo_snippet *sn, int id_only)
{
	char		*model, *out;

	if (!sn->agent_set)
		return (NULL);
	model = NULL;
	if (sn->model != NULL)
		model = todo_snippet_model(sn->agent, sn->model, id_only);
	if (model != NULL && sn->effort != NULL)
		xasprintf(&out, "  %s · %s · %s",
		    todo_agent_display_names[sn->agent], model, sn->effort);
	else if (model != NULL)
		xasprintf(&out, "  %s · %s",
		    todo_agent_display_names[sn->agent], model);
	else if (sn->effort != NULL)
		xasprintf(&out, "  %s · %s",
		    todo_agent_display_names[sn->agent], sn->effort);
	else
		xasprintf(&out, "  %s", todo_agent_display_names[sn->agent]);
	free(model);
	return (out);
}

/* The fewest cells of a snippet's label left when cutting it. */
#define TODO_SNIPPET_LABEL_MIN 10

static char *
todo_snippet_row(char *label, const char *settings,
    const struct todo_snippet *sn, u_int width)
{
	char	*cut, *id_settings, *tail, *out;
	u_int	 label_width, settings_width, room, head_width, tail_width;

	if (settings == NULL)
		return (label);
	label_width = utf8_cstrwidth(label);
	settings_width = utf8_cstrwidth(settings);
	id_settings = NULL;
	if (label_width + settings_width > width &&
	    width < settings_width + 1 + TODO_SNIPPET_LABEL_MIN) {
		id_settings = todo_snippet_settings(sn, 1);
		if (id_settings != NULL) {
			settings = id_settings;
			settings_width = utf8_cstrwidth(settings);
		}
	}
	/*
	 * With too little room left for the label, keep it whole and let the
	 * menu cut the end of the row as before.
	 */
	if (label_width + settings_width <= width ||
	    width < settings_width + 1 + TODO_SNIPPET_LABEL_MIN) {
		xasprintf(&out, "%s%s", label, settings);
		free(label);
		free(id_settings);
		return (out);
	}
	room = width - settings_width - 1;
	head_width = (room + 1) / 2;
	tail_width = room - head_width;
	cut = todo_cut(label, head_width);
	tail = todo_cut_tail(label, tail_width);
	xasprintf(&out, "%s…%s%s", cut, tail, settings);
	free(cut);
	free(tail);
	free(label);
	free(id_settings);
	return (out);
}

/*
 * Enter with snippets on a card without a conversation: a new chat, then each
 * snippet. On a card with a conversation, Enter goes into it instead (todo.c).
 */
void
todo_snippet_dialog(struct client *c)
{
	struct todo_dialog_row		*rows = NULL;
	struct todo_card		 card;
	struct todo			*t;
	struct github_card		 gc = { 0 };
	struct session			*sp;
	struct window			*w;
	struct todo_snippet		*sn;
	char				**items = NULL, *title, *item, *label;
	char				*settings, *prefixed;
	enum box_lines			 lines;
	int64_t				 project_id;
	u_int				 limit, n = 0, i;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return;
	if (card.kind == TODO_CARD_TODO)
		title = xstrdup(todo_display_title(t->title));
	else
		xasprintf(&title, "#%lld %s", (long long)gc.number, gc.title);

	/* The width amux_dialog_open leaves for a row's text. */
	w = c->session->curw->window;
	lines = options_get_number(w->options, "menu-border-lines");
	limit = (lines == BOX_LINES_NONE) ? 4 : 6;
	limit = (c->tty.sx > limit) ? c->tty.sx - limit : 1;

	todo_dialog_add_row(&items, &rows, &n,
	    xstrdup(tr(MSG_DIALOG_NEW_CHAT)), TODO_DIALOG_NEW);
	for (i = 0; i < todo_settings.nsnippets; i++) {
		sn = &todo_settings.snippets[i];
		/* A row starting with - could not be chosen. */
		label = todo_snippet_label(sn->text);
		if (*label == '-') {
			xasprintf(&prefixed, " %s", label);
			free(label);
			label = prefixed;
		}
		settings = todo_snippet_settings(sn, 0);
		item = todo_snippet_row(label, settings, sn, limit);
		free(settings);
		todo_dialog_add_row(&items, &rows, &n, item,
		    TODO_DIALOG_SNIPPET);
		rows[n - 1].text = xstrdup(sn->text);
		rows[n - 1].agent_set = sn->agent_set;
		rows[n - 1].agent = sn->agent;
		if (sn->model != NULL)
			rows[n - 1].model = xstrdup(sn->model);
		if (sn->effort != NULL)
			rows[n - 1].effort = xstrdup(sn->effort);
	}
	todo_dialog_show(c, &card, project_id, title, items, rows, n, 0);
}
