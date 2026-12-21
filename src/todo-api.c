/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * The todo API, called from the CLI and MCP.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <event.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#endif

#include "tmux.h"
#include "todo.h"

static const char *todo_api_columns[TODO_COLUMNS] = {
	"todo",
	"implementation",
	"review",
	"approved"
};

static struct todo_project *
todo_api_find_project(const char *value);
static struct todo_project *
todo_api_project(struct cmdq_item *item, struct api_call *call);
static void
todo_api_add_project(struct evbuffer *evb, struct todo_project *p, int full);
static void
todo_api_add_ai(struct evbuffer *evb, struct window *w);
static int
todo_api_is_session(struct window *w, struct todo_card *card);
static int
todo_api_window_belongs(struct window *w, struct session *s);
static void
todo_api_add_screen(struct evbuffer *evb, struct window_pane *wp);
static void
todo_api_add_session(struct evbuffer *evb, struct winlink *wl,
    struct window_pane *wp);
static void
todo_webhook_head(struct evbuffer *, struct todo_project *);
static void
todo_webhook_tail(struct evbuffer *, const char *, const char *);
static void printflike(2, 3) todo_api_add_text(struct evbuffer *, const char *,
		    ...);
static void
todo_api_add_sessions(struct evbuffer *evb, struct session *s,
    struct todo_card *card, const struct github_card *gc);
static void
todo_api_add_todo(struct api_call *call, struct todo_project *p,
    struct todo *t, int show);
static void
todo_api_add_github(struct api_call *call, struct session *s,
    struct todo_project *p, struct github_card *gc, u_int column, int show);
static void
todo_api_list_issues(struct api_call *call, struct session *s,
    struct todo_project *p, int *comma);
static void
todo_api_list(struct cmdq_item *item, struct api_call *call,
    enum todo_card_kind kind);
static void
todo_api_show(struct cmdq_item *item, struct api_call *call, int is_pr);
static struct todo *
todo_api_find_todo(int64_t, struct todo_project **);
static struct winlink *
todo_api_session(struct cmdq_item *item, struct api_call *call);
static struct window_pane *
todo_api_session_pane(struct cmdq_item *item, struct api_call *call,
    struct winlink *wl);

static struct todo_project *
todo_api_find_project(const char *value)
{
	struct todo_project	*p;
	char			 id[32];

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL)
			continue;
		xsnprintf(id, sizeof id, "%lld", (long long)p->project_id);
		if (strcmp(p->name, value) == 0 || strcmp(id, value) == 0)
			return (p);
	}
	return (NULL);
}

/* A project's name from its name or id. */
int
todo_api_project_name(const char *value, const char **name)
{
	struct todo_project	*p;

	if ((p = todo_api_find_project(value)) == NULL)
		return (0);
	*name = p->name;
	return (1);
}

/* The project --project names; NULL after an error. */
static struct todo_project *
todo_api_project(struct cmdq_item *item, struct api_call *call)
{
	const char		*value = api_get(call, "--project");
	struct todo_project	*p;

	if ((p = todo_api_find_project(value)) == NULL) {
		api_error(item, call, "project_not_found", "no project: %s",
		    value);
	}
	return (p);
}

static void
todo_api_add_project(struct evbuffer *evb, struct todo_project *p, int full)
{
	evbuffer_add_printf(evb, "{\"id\":\"%lld\",\"name\":",
	    (long long)p->project_id);
	api_string(evb, p->name);
	if (full) {
		evbuffer_add(evb, ",\"workspace\":", 13);
		api_string(evb, p->dir);
	}
	evbuffer_add(evb, "}", 1);
}

static int
todo_webhook_matches(char **filter, const char *value)
{
	if (filter == NULL)
		return (1);
	if (value == NULL)
		return (0);
	for (; *filter != NULL; filter++) {
		if (strcmp(*filter, value) == 0)
			return (1);
	}
	return (0);
}

struct todo_webhook_batch {
	char	 *json;
	char	**urls;
	u_int	  count;
};

static void
todo_webhook_free(struct todo_webhook_batch *batch)
{
	u_int	i;

	for (i = 0; i < batch->count; i++)
		free(batch->urls[i]);
	free(batch->urls);
	free(batch->json);
	free(batch);
}

static void
todo_webhook_dispatch(__unused int fd, __unused short events, void *data)
{
	struct todo_webhook_batch	*batch = data;
	u_int				 i;

	if (fork() == 0) {
		signal(SIGCHLD, SIG_DFL);
		closefrom(STDERR_FILENO + 1);
		for (i = 0; i < batch->count; i++) {
			if (i + 1 < batch->count && fork() != 0)
				continue;
			execlp("curl", "curl", "-sS", "-m", "5", "-X", "POST",
			    "-H", "Content-Type: application/json",
			    "--data-binary", batch->json, "--url",
			    batch->urls[i], "-o", "/dev/null", (char *)NULL);
			_exit(1);
		}
		_exit(0);
	}
	todo_webhook_free(batch);
}

static void
todo_webhook_send(struct evbuffer *evb, struct todo_project *p,
    const char *kind, const char *to)
{
	struct todo_webhook_batch	*batch = NULL;
	struct todo_webhook		*hook;
	const char			*project = p == NULL ? NULL : p->name;
	u_int				 i, j;

	for (i = 0; i < todo_settings.nwebhooks; i++) {
		hook = &todo_settings.webhooks[i];
		if (!todo_webhook_matches(hook->projects, project) ||
		    !todo_webhook_matches(hook->kinds, kind) ||
		    !todo_webhook_matches(hook->events, to))
			continue;
		if (batch == NULL) {
			batch = xcalloc(1, sizeof *batch);
			batch->urls = xcalloc(todo_settings.nwebhooks,
			    sizeof *batch->urls);
			batch->json = xstrndup((char *)EVBUFFER_DATA(evb),
			    EVBUFFER_LENGTH(evb));
		}
		for (j = 0; j < batch->count; j++) {
			if (strcmp(batch->urls[j], hook->url) == 0)
				break;
		}
		if (j == batch->count)
			batch->urls[batch->count++] = xstrdup(hook->url);
	}
	if (batch != NULL && event_once(-1, EV_TIMEOUT, todo_webhook_dispatch,
	    batch, NULL) == -1)
		todo_webhook_free(batch);
}

/* The fields every webhook carries up to the target object. */
static void
todo_webhook_head(struct evbuffer *evb, struct todo_project *p)
{
	evbuffer_add(evb, "{\"event\":\"state_changed\","
	    "\"server_socket\":", 41);
	api_string(evb, socket_path);
	evbuffer_add_printf(evb, ",\"at\":%lld,\"project\":",
	    (long long)time(NULL));
	if (p != NULL && p->name != NULL)
		todo_api_add_project(evb, p, 0);
	else
		evbuffer_add(evb, "null", 4);
	evbuffer_add(evb, ",\"target\":", 10);
}

/* The old and new state, closing the webhook body. */
static void
todo_webhook_tail(struct evbuffer *evb, const char *from, const char *to)
{
	evbuffer_add(evb, ",\"from\":", 8);
	api_string(evb, from);
	evbuffer_add(evb, ",\"to\":", 6);
	api_string(evb, to);
	evbuffer_add(evb, "}", 1);
}

/* A conversation starting to wait or replying, with the card it belongs to. */
void
todo_webhook_ai_state(struct session *s, struct window *w, const char *from,
    const char *to)
{
	struct evbuffer		*evb;
	struct todo_project	*p;
	struct todo_card	 card;
	struct github_card	 gc;
	const char		*title = NULL, *value;
	int64_t			 project_id = 0;
	u_int			 column;

	if (todo_settings.nwebhooks == 0 || w == NULL ||
	    !todo_window_card(w, &card))
		return;
	if (options_get_only(w->options, "@card_project") != NULL) {
		value = options_get_string(w->options, "@card_project");
		project_id = strtoll(value, NULL, 10);
	} else if (s != NULL)
		todo_project_id(s, &project_id);
	p = todo_find_project(project_id);
	if (p != NULL && p->name == NULL)
		p = NULL;

	if (card.kind == TODO_CARD_TODO)
		title = todo_todo_title(project_id, card.id);
	else if (p != NULL && github_card_find(p->project_id,
	    card.kind == TODO_CARD_PR, card.id, &gc))
		title = gc.title;
	else if (p != NULL && card.kind == TODO_CARD_ISSUE && s != NULL &&
	    todo_api_github_find(s, 0, card.id, &gc, &column))
		title = gc.title;

	if ((evb = evbuffer_new()) == NULL)
		return;
	todo_webhook_head(evb, p);
	evbuffer_add_printf(evb, "{\"type\":\"session\",\"id\":\"@%u\","
	    "\"about\":{\"kind\":\"%s\",", w->id,
	    todo_card_kind_names[card.kind]);
	if (card.kind == TODO_CARD_TODO)
		evbuffer_add_printf(evb, "\"id\":\"%lld\"",
		    (long long)card.id);
	else
		evbuffer_add_printf(evb, "\"number\":%lld",
		    (long long)card.id);
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, title);
	evbuffer_add(evb, "}}", 2);
	todo_webhook_tail(evb, from, to);
	todo_webhook_send(evb, p, todo_card_kind_names[card.kind], to);
	evbuffer_free(evb);
}

void
todo_webhook_card_state(int64_t project_id, int64_t number, const char *title,
    const char *from, const char *to)
{
	struct evbuffer		*evb;
	struct todo_project	*p;

	if (todo_settings.nwebhooks == 0 || (evb = evbuffer_new()) == NULL)
		return;
	p = todo_find_project(project_id);
	todo_webhook_head(evb, p);
	evbuffer_add_printf(evb, "{\"type\":\"card\",\"kind\":\"pr\","
	    "\"number\":%lld,\"title\":", (long long)number);
	api_string(evb, title);
	evbuffer_add(evb, "}", 1);
	todo_webhook_tail(evb, from, to);
	todo_webhook_send(evb, p, todo_card_kind_names[TODO_CARD_PR], to);
	evbuffer_free(evb);
}

static void
todo_api_add_ai(struct evbuffer *evb, struct window *w)
{
	const char	*state = NULL;

	if (w != NULL && options_get_only(w->options, "@ai_state") != NULL) {
		state = options_get_string(w->options, "@ai_state");
		if (strcmp(state, "waiting") == 0)
			state = "needs_confirmation";
		else if (strcmp(state, "replied") == 0)
			state = "done";
		else if (strcmp(state, "working") != 0)
			state = NULL;
	}
	if (state == NULL) {
		evbuffer_add(evb, "null", 4);
		return;
	}
	evbuffer_add_printf(evb, "{\"state\":\"%s\",\"session_id\":\"@%u\"}",
	    state, w->id);
}

static int
todo_api_is_session(struct window *w, struct todo_card *card)
{
	return (todo_window_card(w, card) &&
	    options_get_only(w->options, "@card_shell") == NULL);
}

/* A window is listed on the session its card belongs to, not every link. */
static int
todo_api_window_belongs(struct window *w, struct session *s)
{
	const char	*value;
	int64_t		 project_id, session_project;

	if (!todo_board_project(s, &session_project))
		return (1);
	if (options_get_only(w->options, "@card_project") == NULL)
		return (1);
	value = options_get_string(w->options, "@card_project");
	project_id = strtoll(value, NULL, 10);
	return (project_id == session_project);
}

static void
todo_api_add_screen(struct evbuffer *evb, struct window_pane *wp)
{
	struct grid	*gd = wp->base.grid;
	struct evbuffer	*screen;
	char		*line;
	u_int		 i;

	screen = evbuffer_new();
	for (i = 0; i < gd->sy; i++) {
		line = grid_string_cells(gd, 0, gd->hsize + i,
		    screen_size_x(&wp->base), NULL, GRID_STRING_TRIM_SPACES,
		    &wp->base);
		evbuffer_add_printf(screen, "%s\n", line);
		free(line);
	}
	evbuffer_add(screen, "", 1);
	api_string(evb, EVBUFFER_DATA(screen));
	evbuffer_free(screen);
}

/*
 * Find a card by number. An Issue folded into a PR is found through the PR's
 * issues; the PR's title and column stand in because its own card is gone.
 */
int
todo_api_github_find(struct session *s, int is_pr, int64_t number,
    struct github_card *out, u_int *column)
{
	struct github_card	 gc;
	u_int			 c, row, i;

	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (gc.is_pr != is_pr || gc.number != number)
				continue;
			*out = gc;
			*column = c;
			return (1);
		}
	}
	if (is_pr)
		return (0);
	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (!gc.is_pr)
				continue;
			for (i = 0; i < gc.nissues; i++) {
				if (gc.issues[i] != number)
					continue;
				*out = gc;
				out->is_pr = 0;
				out->number = number;
				*column = c;
				return (1);
			}
		}
	}
	return (0);
}

/*
 * The pane the conversation was started in; NULL once it has closed or left
 * the window.
 */
struct window_pane *
todo_api_card_pane(struct window *w)
{
	struct window_pane	*wp;
	const char		*value, *errstr;
	u_int			 id;

	if (options_get_only(w->options, "@card_pane") == NULL)
		return (NULL);
	value = options_get_string(w->options, "@card_pane");
	id = strtonum(value, 0, UINT_MAX, &errstr);
	if (errstr != NULL)
		return (NULL);
	if ((wp = window_pane_find_by_id(id)) == NULL || wp->window != w)
		return (NULL);
	return (wp);
}

static void
todo_api_add_session(struct evbuffer *evb, struct winlink *wl,
    struct window_pane *wp)
{
	struct window		*w = wl->window;
	struct todo_project	*p = NULL;
	struct todo_card	 card;
	struct github_card	 gc;
	const char		*title = NULL, *agent = NULL;
	int64_t			 project_id = 0;
	u_int			 column;

	todo_window_card(w, &card);
	if (options_get_only(w->options, "@card_project") != NULL) {
		project_id = strtoll(options_get_string(w->options,
		    "@card_project"), NULL, 10);
	} else
		todo_project_id(wl->session, &project_id);
	p = todo_find_project(project_id);
	if (p != NULL && p->name == NULL)
		p = NULL;
	evbuffer_add_printf(evb, "{\"id\":\"@%u\",\"project\":", w->id);
	if (p != NULL)
		todo_api_add_project(evb, p, 0);
	else
		evbuffer_add(evb, "null", 4);
	evbuffer_add_printf(evb, ",\"about\":{\"kind\":\"%s\",",
	    todo_card_kind_names[card.kind]);
	if (card.kind == TODO_CARD_TODO) {
		evbuffer_add_printf(evb, "\"id\":\"%lld\"", (long long)card.id);
		title = todo_todo_title(project_id, card.id);
	} else {
		evbuffer_add_printf(evb, "\"number\":%lld",
		    (long long)card.id);
		if (p != NULL && github_card_find(p->project_id,
		    card.kind == TODO_CARD_PR, card.id, &gc))
			title = gc.title;
		else if (p != NULL && card.kind == TODO_CARD_ISSUE &&
		    todo_api_github_find(wl->session, 0, card.id, &gc, &column))
			title = gc.title;
	}
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, title);
	if (options_get_only(w->options, "@card_agent") != NULL)
		agent = options_get_string(w->options, "@card_agent");
	evbuffer_add(evb, "},\"agent\":", 10);
	api_string(evb, agent);
	evbuffer_add(evb, ",\"ai\":", 6);
	todo_api_add_ai(evb, w);
	evbuffer_add(evb, ",\"can_send\":true,\"can_stop\":true", 32);
	if (wp != NULL) {
		evbuffer_add(evb, ",\"screen\":", 10);
		todo_api_add_screen(evb, wp);
	}
	evbuffer_add(evb, "}", 1);
}

static void
todo_api_add_text(struct evbuffer *text, const char *fmt, ...)
{
	va_list	ap;

	if (EVBUFFER_LENGTH(text) != 0)
		evbuffer_add(text, "\n", 1);
	va_start(ap, fmt);
	evbuffer_add_vprintf(text, fmt, ap);
	va_end(ap);
}

/* The card's conversations, newest first. */
static void
todo_api_add_sessions(struct evbuffer *evb, struct session *s,
    struct todo_card *card, const struct github_card *gc)
{
	struct winlink		**wlp;
	struct todo_card	 card1;
	u_int			 i, n = 0;
	int			 comma = 0;

	evbuffer_add(evb, ",\"sessions\":[", 13);
	if (s != NULL)
		n = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < n; i++) {
		if (!todo_api_is_session(wlp[i]->window, &card1))
			continue;
		if (comma)
			evbuffer_add(evb, ",", 1);
		todo_api_add_session(evb, wlp[i], NULL);
		comma = 1;
	}
	if (n != 0)
		free(wlp);
	evbuffer_add(evb, "]", 1);
}

static void
todo_api_add_todo(struct api_call *call, struct todo_project *p,
    struct todo *t, int show)
{
	static const char	*statuses[] = { "todo", "implementing", "done" };
	struct evbuffer		*evb = call->json;
	struct session		*s;
	struct winlink		*wl = NULL;
	struct todo_card	 card;
	const char		*status;

	card.kind = TODO_CARD_TODO;
	card.id = t->id;
	if (t->status == TODO_STATUS_DONE)
		status = statuses[TODO_STATUS_DONE];
	else if ((status = schedule_todo_state(p->project_id, t->id)) == NULL)
		status = statuses[t->status];
	if (p->project_id == 0)
		s = todo_home_session();
	else
		s = todo_project_session(p->project_id);
	if (s != NULL)
		wl = todo_card_ai_window(s, &card, NULL);
	evbuffer_add_printf(evb, "{\"id\":\"%lld\",\"project\":",
	    (long long)t->id);
	if (p->name != NULL)
		todo_api_add_project(evb, p, 0);
	else
		evbuffer_add(evb, "null", 4);
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, t->title);
	evbuffer_add(evb, ",\"due\":", 7);
	api_string(evb, t->due);
	evbuffer_add_printf(evb, ",\"board\":{\"column\":\"todo\","
	    "\"status\":\"%s\"},\"ai\":", status);
	todo_api_add_ai(evb, wl == NULL ? NULL : wl->window);
	if (show)
		todo_api_add_sessions(evb, s, &card, NULL);
	evbuffer_add(evb, "}", 1);
	todo_api_add_text(call->text, "%lld\t%s\t%s\t%s", (long long)t->id,
	    p->name != NULL ? p->name : "-", status, t->title);
}

static void
todo_api_add_github(struct api_call *call, struct session *s,
    struct todo_project *p, struct github_card *gc, u_int column, int show)
{
	const struct todo_state_info	*info;
	struct evbuffer			*evb = call->json;
	struct winlink			*wl;
	struct todo_card		 card;
	const char			*status = NULL;

	card.kind = gc->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	card.id = gc->number;
	info = todo_card_state(s, gc->is_pr, gc->number, gc->state);
	if (info != NULL)
		status = info->name;
	wl = todo_card_ai_window(s, &card, gc);
	evbuffer_add_printf(evb, "{\"number\":%lld,\"project\":",
	    (long long)gc->number);
	todo_api_add_project(evb, p, 0);
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, gc->title);
	evbuffer_add(evb, ",\"due\":", 7);
	api_string(evb, gc->due);
	evbuffer_add_printf(evb, ",\"board\":{\"column\":\"%s\",\"status\":",
	    todo_api_columns[column]);
	api_string(evb, status);
	evbuffer_add(evb, "},\"ai\":", 7);
	todo_api_add_ai(evb, wl == NULL ? NULL : wl->window);
	if (gc->is_pr) {
		evbuffer_add(evb, ",\"checks\":{\"conflict\":", 22);
		api_string(evb, gc->conflict);
		evbuffer_add(evb, ",\"ci\":", 6);
		api_string(evb, gc->ci);
		evbuffer_add(evb, "}", 1);
	}
	if (show)
		todo_api_add_sessions(evb, s, &card, gc);
	evbuffer_add(evb, "}", 1);
	todo_api_add_text(call->text, "#%lld\t%s\t%s\t%s",
	    (long long)gc->number, p->name, status == NULL ? "-" : status,
	    gc->title);
}

/* List the Issues, including those folded into a PR. */
static void
todo_api_list_issues(struct api_call *call, struct session *s,
    struct todo_project *p, int *comma)
{
	struct github_card	 gc, gc1;
	int64_t			*seen = NULL;
	u_int			 nseen = 0, c, row, i, j;

	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (gc.is_pr) {
				for (i = 0; i < gc.nissues; i++) {
					for (j = 0; j < nseen; j++) {
						if (seen[j] == gc.issues[i])
							break;
					}
					if (j != nseen)
						continue;
					gc1 = gc;
					gc1.is_pr = 0;
					gc1.number = gc.issues[i];
					if ((*comma)++)
						evbuffer_add(call->json, ",", 1);
					todo_api_add_github(call, s, p, &gc1, c, 0);
					seen = xreallocarray(seen, nseen + 1,
					    sizeof *seen);
					seen[nseen++] = gc1.number;
				}
				continue;
			}
			for (j = 0; j < nseen; j++) {
				if (seen[j] == gc.number)
					break;
			}
			if (j != nseen)
				continue;
			if ((*comma)++)
				evbuffer_add(call->json, ",", 1);
			todo_api_add_github(call, s, p, &gc, c, 0);
			seen = xreallocarray(seen, nseen + 1, sizeof *seen);
			seen[nseen++] = gc.number;
		}
	}
	free(seen);
}

/* The cards of a kind in --project, or in every project. */
static void
todo_api_list(struct cmdq_item *item, struct api_call *call,
    enum todo_card_kind kind)
{
	struct todo_project	*p, *only = NULL;
	struct session		*s;
	struct todo		*t;
	struct github_card	 gc;
	u_int			 column, row;
	int			 comma = 0;

	if (api_get(call, "--project") != NULL &&
	    (only = todo_api_project(item, call)) == NULL)
		return;
	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (only != NULL) {
			if (p != only)
				continue;
		} else if (p->name == NULL || p->dir == NULL) {
			if (kind != TODO_CARD_TODO || p->project_id != 0)
				continue;
		}
		s = todo_project_session(p->project_id);
		if (kind == TODO_CARD_TODO) {
			TAILQ_FOREACH(t, &p->todos, entry) {
				if (comma++)
					evbuffer_add(call->json, ",", 1);
				todo_api_add_todo(call, p, t, 0);
			}
			continue;
		}
		if (s == NULL)
			continue;
		if (kind == TODO_CARD_ISSUE) {
			todo_api_list_issues(call, s, p, &comma);
			continue;
		}
		for (column = 1; column < TODO_COLUMNS; column++) {
			for (row = 0; github_card_at(s, column, row, &gc);
			    row++) {
				if (gc.is_pr != (kind == TODO_CARD_PR))
					continue;
				if (comma++)
					evbuffer_add(call->json, ",", 1);
				todo_api_add_github(call, s, p, &gc, column, 0);
			}
		}
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

static void
todo_api_show(struct cmdq_item *item, struct api_call *call, int is_pr)
{
	struct todo_project	*p;
	struct session		*s;
	struct github_card	 gc;
	const char		*value = api_get(call, "NUMBER"), *errstr;
	const char		*kind = is_pr ? "pr" : "issue";
	int64_t			 number;
	u_int			 column;

	number = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr != NULL) {
		api_error(item, call, "invalid_argument", "bad number: %s",
		    value);
		return;
	}
	if ((p = todo_api_project(item, call)) == NULL)
		return;
	if ((s = todo_project_session(p->project_id)) != NULL &&
	    todo_api_github_find(s, is_pr, number, &gc, &column)) {
		todo_api_add_github(call, s, p, &gc, column, 1);
		return;
	}
	api_error(item, call, is_pr ? "pr_not_found" : "issue_not_found",
	    "no %s #%lld in %s", kind, (long long)number, p->name);
}

void
todo_api_project_list(__unused struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	int			 comma = 0;

	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL)
			continue;
		if (comma++)
			evbuffer_add(call->json, ",", 1);
		todo_api_add_project(call->json, p, 1);
		todo_api_add_text(call->text, "%lld\t%s\t%s",
		    (long long)p->project_id, p->name, p->dir);
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

/* The project may be registered later; say what is known now. */
void
todo_api_project_add(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	const char		*dir = api_get(call, "DIR"), *name;
	char			*path;

	if ((path = todo_project_path(cmdq_get_client(item), dir)) == NULL) {
		api_error(item, call, "invalid_argument",
		    "no such directory: %s", dir);
		return;
	}
	p = todo_find_project_dir(path);
	todo_add_project(path);
	if (call->as_json) {
		if (p != NULL) {
			evbuffer_add_printf(call->json, "{\"id\":\"%lld\"",
			    (long long)p->project_id);
			name = p->name;
		} else {
			evbuffer_add(call->json, "{\"id\":null", 10);
			name = (name = strrchr(path, '/')) == NULL ? path :
			    name + 1;
		}
		evbuffer_add(call->json, ",\"name\":", 8);
		api_string(call->json, name);
		evbuffer_add(call->json, ",\"workspace\":", 13);
		api_string(call->json, path);
		evbuffer_add_printf(call->json, ",\"created\":%s}",
		    p == NULL ? "true" : "false");
	}
	free(path);
}

void
todo_api_todo_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_TODO);
}

/* A TODO of any project, the home's included, and the project that has it. */
static struct todo *
todo_api_find_todo(int64_t id, struct todo_project **found)
{
	struct todo_project	*p;
	struct todo		*t;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL) {
			if (p->project_id != 0)
				continue;
		}
		TAILQ_FOREACH(t, &p->todos, entry) {
			if (t->id == id) {
				*found = p;
				return (t);
			}
		}
	}
	return (NULL);
}

void
todo_api_todo_show(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	struct todo		*t;
	const char		*value = api_get(call, "ID"), *errstr;
	int64_t			 id;

	id = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr == NULL && (t = todo_api_find_todo(id, &p)) != NULL) {
		todo_api_add_todo(call, p, t, 1);
		return;
	}
	api_error(item, call, "todo_not_found", "no TODO: %s", value);
}

/* A TODO to make now; amux-todo gives it its id. No project is the home. */
void
todo_api_todo_add(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p = NULL;
	const char		*title = api_get(call, "TITLE");
	const char		*due = api_get(call, "--due");
	int64_t			 project_id = 0;

	if (title == NULL || *title == '\0') {
		api_error(item, call, "invalid_argument", "title is empty");
		return;
	}
	if (due != NULL && !todo_date_valid(due)) {
		api_error(item, call, "invalid_argument", "bad due date: %s",
		    due);
		return;
	}
	if (api_get(call, "--project") != NULL &&
	    (p = todo_api_project(item, call)) == NULL)
		return;
	if (todo_event == NULL) {
		api_error(item, call, "unexpected",
		    "amux-todo is not connected");
		return;
	}
	if (p != NULL)
		project_id = p->project_id;
	todo_add_due(project_id, title, due);
	if (call->as_json) {
		evbuffer_add(call->json, "{\"id\":null,\"title\":", 19);
		api_string(call->json, title);
		evbuffer_add(call->json, ",\"due\":", 7);
		api_string(call->json, due);
		evbuffer_add(call->json, ",\"project\":", 11);
		if (p != NULL)
			todo_api_add_project(call->json, p, 1);
		else
			evbuffer_add(call->json, "null", 4);
		evbuffer_add(call->json, "}", 1);
	}
}

/* Set or clear a TODO's due date at once; amux-todo is told behind. */
void
todo_api_todo_due(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*found;
	struct todo		*todo;
	const char		*value = api_get(call, "ID"), *date, *errstr;
	int64_t			 id;

	id = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr != NULL) {
		api_error(item, call, "invalid_argument", "bad id: %s", value);
		return;
	}
	date = api_get(call, "DATE");
	if (date == NULL && api_get(call, "--clear") == NULL) {
		api_error(item, call, "invalid_argument",
		    "a date or --clear is needed");
		return;
	}
	if (date != NULL && api_get(call, "--clear") != NULL) {
		api_error(item, call, "invalid_argument",
		    "a date and --clear cannot both be given");
		return;
	}
	if (date != NULL && !todo_date_valid(date)) {
		api_error(item, call, "invalid_argument", "bad due date: %s",
		    date);
		return;
	}
	if ((todo = todo_api_find_todo(id, &found)) == NULL) {
		api_error(item, call, "todo_not_found", "no TODO: %s", value);
		return;
	}
	todo_set_due(id, date);
	todo_api_add_todo(call, found, todo, 1);
}

/* Mark a TODO done at once; amux-todo is told behind. */
void
todo_api_todo_done(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*found;
	struct todo		*todo;
	const char		*value = api_get(call, "ID"), *errstr;
	int64_t			 id;

	id = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr != NULL) {
		api_error(item, call, "invalid_argument", "bad id: %s", value);
		return;
	}
	if ((todo = todo_api_find_todo(id, &found)) == NULL) {
		api_error(item, call, "todo_not_found", "no TODO: %s", value);
		return;
	}
	todo_set_done(id);
	todo_api_add_todo(call, found, todo, 1);
}

void
todo_api_issue_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_ISSUE);
}

void
todo_api_issue_show(struct cmdq_item *item, struct api_call *call)
{
	todo_api_show(item, call, 0);
}

void
todo_api_pr_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_PR);
}

void
todo_api_pr_show(struct cmdq_item *item, struct api_call *call)
{
	todo_api_show(item, call, 1);
}

void
todo_api_session_list(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p, *only = NULL;
	struct session		*s;
	struct winlink		*wl;
	struct todo_card	 card;
	int			 comma = 0;

	if (api_get(call, "--project") != NULL &&
	    (only = todo_api_project(item, call)) == NULL)
		return;
	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (only != NULL && p != only)
			continue;
		if ((s = todo_project_session(p->project_id)) == NULL)
			continue;
		RB_FOREACH(wl, winlinks, &s->windows) {
			if (!todo_api_is_session(wl->window, &card))
				continue;
			if (only == NULL &&
			    !todo_api_window_belongs(wl->window, s))
				continue;
			if (comma++)
				evbuffer_add(call->json, ",", 1);
			todo_api_add_session(call->json, wl, NULL);
			todo_api_add_text(call->text, "@%u\t%s\t%s:%lld",
			    wl->window->id, p->name,
			    todo_card_kind_names[card.kind],
			    (long long)card.id);
		}
	}
	if (only == NULL && (s = todo_home_session()) != NULL) {
		RB_FOREACH(wl, winlinks, &s->windows) {
			if (!todo_api_is_session(wl->window, &card))
				continue;
			if (!todo_api_window_belongs(wl->window, s))
				continue;
			if (comma++)
				evbuffer_add(call->json, ",", 1);
			todo_api_add_session(call->json, wl, NULL);
			todo_api_add_text(call->text, "@%u\t%s\t%s:%lld",
			    wl->window->id, "-",
			    todo_card_kind_names[card.kind],
			    (long long)card.id);
		}
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

/* The conversation the ID names; NULL after an error. */
static struct winlink *
todo_api_session(struct cmdq_item *item, struct api_call *call)
{
	const char		*id = api_get(call, "ID");
	struct window		*w;
	struct todo_card	 card;

	w = window_find_by_id_str(id);
	if (w == NULL || !todo_api_is_session(w, &card) ||
	    TAILQ_EMPTY(&w->winlinks)) {
		api_error(item, call, "session_not_found",
		    "no conversation: %s", id);
		return (NULL);
	}
	return (TAILQ_FIRST(&w->winlinks));
}

/* The pane to send to, or NULL after an error when it has closed. */
static struct window_pane *
todo_api_session_pane(struct cmdq_item *item, struct api_call *call,
    struct winlink *wl)
{
	struct window_pane	*wp;

	if ((wp = todo_api_card_pane(wl->window)) == NULL) {
		api_error(item, call, "session_not_found",
		    "the pane of conversation %s is gone", api_get(call, "ID"));
	}
	return (wp);
}

void
todo_api_session_show(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;

	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) != NULL)
		todo_api_add_session(call->json, wl, wp);
}

enum todo_pending_clock { TODO_PENDING_DELAY, TODO_PENDING_AT };

struct todo_pending_start {
	TAILQ_ENTRY(todo_pending_start) entry;
	struct event		 timer;
	struct timeval		 due;
	enum todo_pending_clock	 clock;
	int			 restored;
	char			 id[64];
	char			 at[21];
	int64_t			 project_id;
	char			 *project, *project_dir;
	struct todo_card	 card;
	enum todo_agent		 agent;
	char			 *model, *by, *message, *todo_uid;
};
static TAILQ_HEAD(, todo_pending_start) todo_pending =
    TAILQ_HEAD_INITIALIZER(todo_pending);

enum todo_pending_op { OP_PUT, OP_DEL };

struct todo_pending_frame {
	enum todo_pending_op	 op;
	uint64_t		 gen;
	char			 id[64];
	struct timeval		 due;
	enum todo_pending_clock	 clock;
	int64_t			 project_id;
	struct todo_card	 card;
	enum todo_agent		 agent;
	size_t			 project, project_dir;
	size_t			 model, by, message, todo_uid;
};

struct todo_pending_deleted {
	LIST_ENTRY(todo_pending_deleted) entry;
	char id[64];
};
static LIST_HEAD(, todo_pending_deleted) todo_pending_deleted_ids =
    LIST_HEAD_INITIALIZER(todo_pending_deleted_ids);
static int todo_pending_dirty, todo_pending_load_failed;
static uint64_t todo_pending_gen;
static pid_t todo_pending_writer_pid = -1;
static int todo_pending_writer_fd = -1;
static struct bufferevent *todo_pending_writer;
static char *todo_pending_last_error;

static void todo_pending_changed(enum todo_pending_op, struct todo_pending_start *);

static void
todo_pending_deleted(const char *id)
{
	struct todo_pending_deleted *deleted;

	if (!todo_pending_load_failed)
		return;
	deleted = xmalloc(sizeof *deleted);
	strlcpy(deleted->id, id, sizeof deleted->id);
	LIST_INSERT_HEAD(&todo_pending_deleted_ids, deleted, entry);
}

static void
todo_pending_loaded(void)
{
	struct todo_pending_deleted *deleted;

	todo_pending_load_failed = 0;
	while ((deleted = LIST_FIRST(&todo_pending_deleted_ids)) != NULL) {
		LIST_REMOVE(deleted, entry);
		free(deleted);
	}
}

static char *
todo_pending_path(int create)
{
	const char	*home = find_home();
	char		*dir, *hex, *path;
	size_t		 i, len;

	if (home == NULL || socket_path == NULL)
		return (NULL);
	xasprintf(&dir, "%s/.local/state/amux/pending", home);
	if (create)
		todo_make_dir(dir);
	len = strlen(socket_path);
	hex = xcalloc(2 * len + 1, 1);
	for (i = 0; i < len; i++)
		xsnprintf(hex + 2 * i, 3, "%02x", (u_char)socket_path[i]);
	xasprintf(&path, "%s/%s.json", dir, hex);
	free(hex);
	free(dir);
	return (path);
}

static void
todo_pending_json(struct evbuffer *json, struct todo_pending_start *start)
{
	evbuffer_add(json, "{\"id\":", 6);
	api_string(json, start->id);
	evbuffer_add_printf(json, ",\"due_sec\":%lld,\"due_usec\":%ld,"
	    "\"clock\":", (long long)start->due.tv_sec,
	    (long)start->due.tv_usec);
	api_string(json, start->clock == TODO_PENDING_AT ? "at" : "delay");
	evbuffer_add_printf(json, ",\"project_id\":%lld,\"project\":",
	    (long long)start->project_id);
	api_string(json, start->project);
	if (start->project_dir != NULL) {
		evbuffer_add(json, ",\"project_dir\":", 15);
		api_string(json, start->project_dir);
	}
	if (start->todo_uid != NULL) {
		evbuffer_add(json, ",\"todo_uid\":", 12);
		api_string(json, start->todo_uid);
	}
	evbuffer_add(json, ",\"kind\":", 8);
	api_string(json, todo_card_kind_names[start->card.kind]);
	evbuffer_add_printf(json, ",\"number\":%lld,\"agent\":",
	    (long long)start->card.id);
	api_string(json, todo_agent_names[start->agent]);
	if (start->model != NULL) {
		evbuffer_add(json, ",\"model\":", 9);
		api_string(json, start->model);
	}
	evbuffer_add(json, ",\"by\":", 6);
	api_string(json, start->by);
	evbuffer_add(json, ",\"message\":", 11);
	api_string(json, start->message);
	evbuffer_add(json, "}", 1);
}

static time_t
todo_api_parse_at(const char *at)
{
	struct tm	 tm = { 0 };
	char		 check[32];
	const char	*zone;
	time_t		 when;
	int		 h, m, offset = 0;
	size_t		 len;

	if (strlen(at) < 17 || sscanf(at, "%4d-%2d-%2dT%2d:%2d",
	    &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
	    &tm.tm_min) != 5)
		return (-1);
	tm.tm_year -= 1900;
	tm.tm_mon--;
	len = 16;
	if (at[len] == ':') {
		if (sscanf(at + len, ":%2d", &tm.tm_sec) != 1)
			return (-1);
		len += 3;
	}
	when = timegm(&tm);
	if (when == -1 || strftime(check, sizeof check,
	    len == 16 ? "%Y-%m-%dT%H:%M" : "%Y-%m-%dT%H:%M:%S", &tm) != len ||
	    strncmp(check, at, len) != 0)
		return (-1);
	zone = at + len;
	if (strcmp(zone, "Z") != 0) {
		if ((*zone != '+' && *zone != '-') ||
		    sscanf(zone + 1, "%2d:%2d", &h, &m) != 2 ||
		    h < 0 || h > 23 || m < 0 || m > 59)
			return (-1);
		xsnprintf(check, sizeof check, "%02d:%02d", h, m);
		if (strcmp(check, zone + 1) != 0)
			return (-1);
		offset = (h * 60 + m) * 60;
		if (*zone == '-')
			offset = -offset;
	}
	return (when - offset);
}

static int
todo_api_format_at(time_t when, char at[21])
{
	struct tm	 tm;

	if (gmtime_r(&when, &tm) == NULL ||
	    strftime(at, 21, "%Y-%m-%dT%H:%M:%SZ", &tm) != 20)
		return (-1);
	return (0);
}

static int
todo_api_start_time(const char *delay, const char *at, struct timeval *wait,
    struct todo_pending_start *start)
{
	struct timeval	 now, due = { 0 };
	char		*end;
	long long	 n;
	int		 unit;

	gettimeofday(&now, NULL);
	if (delay != NULL) {
		if (at != NULL || *delay < '0' || *delay > '9')
			return (-1);
		n = strtoll(delay, &end, 10);
		if (strcmp(end, "s") == 0)
			unit = 1;
		else if (strcmp(end, "m") == 0)
			unit = 60;
		else if (strcmp(end, "h") == 0)
			unit = 3600;
		else
			return (-1);
		if (n < 1 || n > INT_MAX / unit)
			return (-1);
		due = now;
		due.tv_sec += n * unit;
		start->clock = TODO_PENDING_DELAY;
	} else {
		due.tv_sec = todo_api_parse_at(at);
		start->clock = TODO_PENDING_AT;
	}
	if (!timercmp(&due, &now, >) ||
	    todo_api_format_at(due.tv_sec, start->at) != 0)
		return (-1);
	start->due = due;
	timersub(&due, &now, wait);
	return (0);
}

static const char *
todo_api_card_error(int64_t project_id, struct todo_card card)
{
	if (card.kind == TODO_CARD_TODO) {
		if (todo_todo_title(project_id, card.id) == NULL)
			return ("todo_not_found");
	} else if (!github_card_exists_project(project_id,
	    card.kind == TODO_CARD_PR, card.id))
		return (card.kind == TODO_CARD_PR ? "pr_not_found" :
		    "issue_not_found");
	return (NULL);
}

static struct winlink *
todo_api_launch(struct session *s, struct todo_card *card, enum todo_agent agent,
    const char *message, const char *model, const char *by)
{
	struct winlink	*wl;
	struct options	*oo;

	wl = todo_spawn_card_common(s, NULL, NULL, card, 0, agent,
	    message, model, NULL, NULL,
	    TODO_SPAWN_DETACHED|TODO_SPAWN_DSH_ROUTE, by);
	if (wl == NULL)
		return (NULL);
	/* Show it working now; the agent reports its own state from here. */
	oo = wl->window->options;
	options_set_string(oo, "@ai_state", 0, "working");
	window_ai_state_changed(oo, s, wl->window, NULL, "working", 1);
	return (wl);
}

static void
todo_api_free_pending(struct todo_pending_start *start)
{
	free(start->project);
	free(start->project_dir);
	free(start->todo_uid);
	free(start->model);
	free(start->by);
	free(start->message);
	free(start);
}

static int
todo_api_arm_start(struct todo_pending_start *start, struct timeval *wait)
{
	if (start->clock == TODO_PENDING_AT && wait->tv_sec >= 1) {
		wait->tv_sec = 1;
		wait->tv_usec = 0;
	}
	return (evtimer_add(&start->timer, wait));
}

static void
todo_api_start_timer(__unused int fd, __unused short events, void *data)
{
	struct todo_pending_start	*start = data;
	struct todo_project		*p;
	struct session			*s;
	struct timeval			 now, wait;
	const char			*error, *uid;

	if (server_is_exiting())
		return;
	gettimeofday(&now, NULL);
	if (start->clock == TODO_PENDING_AT) {
		if (timercmp(&now, &start->due, <)) {
			timersub(&start->due, &now, &wait);
			if (todo_api_arm_start(start, &wait) == 0)
				return;
			error = "could not rearm timer";
			goto done;
		}
	}
	p = todo_find_project(start->project_id);
	s = todo_project_session(start->project_id);
	if (start->restored && now.tv_sec - start_time.tv_sec < 30 &&
	    (p == NULL || s == NULL ||
	    (start->card.kind == TODO_CARD_TODO && !p->has_todos) ||
	    (start->card.kind != TODO_CARD_TODO &&
	    !github_cards_loaded(start->project_id)))) {
		wait.tv_sec = 1;
		wait.tv_usec = 0;
		if (todo_api_arm_start(start, &wait) == 0)
			return;
		error = "could not rearm timer";
		goto done;
	}
	if (p == NULL)
		error = "project not found";
	else if (start->project_dir != NULL && (p->dir == NULL ||
	    strcmp(p->dir, start->project_dir) != 0))
		error = "project was replaced";
	else if (s == NULL)
		error = "project has no session";
	else {
		error = todo_api_card_error(start->project_id, start->card);
		if (error == NULL && start->card.kind == TODO_CARD_TODO) {
			uid = todo_todo_uid(start->project_id, start->card.id);
			if ((uid == NULL) != (start->todo_uid == NULL) ||
			    (uid != NULL && strcmp(uid, start->todo_uid) != 0))
				error = "todo was replaced";
		}
		if (error == NULL && todo_api_launch(s, &start->card,
		    start->agent, start->message, start->model, start->by) == NULL)
			error = "could not start agent";
	}

done:
	TAILQ_REMOVE(&todo_pending, start, entry);
	todo_pending_changed(OP_DEL, start);
	if (error != NULL)
		server_add_message("scheduled start %s failed: %s", start->id,
		    error);
	todo_api_free_pending(start);
}

static char *
todo_pending_string(struct json_node *item, const char *key)
{
	const char	*raw;
	char		*value;

	if (json_find_string(item, key, &raw, NULL) != 0)
		return (NULL);
	value = json_decode_string(raw);
	if (*value != '\0')
		return (value);
	free(value);
	return (NULL);
}

static struct todo_pending_start *
todo_pending_parse(struct json_node *item)
{
	struct todo_pending_start	*start, *other;
	struct todo_pending_deleted	*deleted;
	struct json_node		*model;
	char				*id, *clock, *kind, *agent, *value;
	int64_t				 sec, usec;
	u_int				 i;

	start = xcalloc(1, sizeof *start);
	id = todo_pending_string(item, "id");
	clock = todo_pending_string(item, "clock");
	kind = todo_pending_string(item, "kind");
	agent = todo_pending_string(item, "agent");
	if (id == NULL || strlcpy(start->id, id, sizeof start->id) >=
	    sizeof start->id || clock == NULL || kind == NULL || agent == NULL)
		goto invalid;
	LIST_FOREACH(deleted, &todo_pending_deleted_ids, entry) {
		if (strcmp(deleted->id, id) == 0)
			goto invalid;
	}
	TAILQ_FOREACH(other, &todo_pending, entry) {
		if (strcmp(other->id, id) == 0)
			goto invalid;
	}
	if (json_find_number(item, "due_sec", &sec, NULL) != 0 || sec <= 0 ||
	    json_find_number(item, "due_usec", &usec, NULL) != 0 ||
	    usec < 0 || usec >= 1000000 ||
	    json_find_number(item, "project_id", &start->project_id, NULL) != 0 ||
	    start->project_id < 0 ||
	    json_find_number(item, "number", &start->card.id, NULL) != 0 ||
	    start->card.id < 1)
		goto invalid;
	start->due.tv_sec = sec;
	start->due.tv_usec = usec;
	if (start->due.tv_sec != sec || todo_api_format_at(sec, start->at) != 0)
		goto invalid;
	if (strcmp(clock, "delay") == 0)
		start->clock = TODO_PENDING_DELAY;
	else if (strcmp(clock, "at") == 0)
		start->clock = TODO_PENDING_AT;
	else
		goto invalid;
	for (i = 0; i < nitems(todo_card_kind_names); i++) {
		if (strcmp(kind, todo_card_kind_names[i]) == 0)
			break;
	}
	if (i == nitems(todo_card_kind_names))
		goto invalid;
	start->card.kind = i;
	for (i = 0; i < TODO_AGENT_COUNT; i++) {
		if (strcmp(agent, todo_agent_names[i]) == 0)
			break;
	}
	if (i == TODO_AGENT_COUNT)
		goto invalid;
	start->agent = i;
	start->project = todo_pending_string(item, "project");
	start->by = todo_pending_string(item, "by");
	start->message = todo_pending_string(item, "message");
	if (start->project == NULL || start->by == NULL || start->message == NULL)
		goto invalid;
	if (json_find(item, "project_dir") != NULL) {
		start->project_dir = todo_pending_string(item, "project_dir");
		if (start->project_dir == NULL)
			goto invalid;
	}
	if (json_find(item, "todo_uid") != NULL) {
		start->todo_uid = todo_pending_string(item, "todo_uid");
		if (start->todo_uid == NULL)
			goto invalid;
	}
	model = json_find(item, "model");
	if (model != NULL) {
		start->model = todo_pending_string(item, "model");
		if (start->model == NULL) {
			value = json_to_string(model);
			if (strcmp(value, "null") != 0) {
				free(value);
				goto invalid;
			}
			free(value);
		}
	}
	goto out;

invalid:
	todo_api_free_pending(start);
	start = NULL;
out:
	free(id);
	free(clock);
	free(kind);
	free(agent);
	return (start);
}

static void
todo_pending_error(int fd, const char *fmt, ...)
{
	va_list	 ap;
	char	*text, *line;
	int	 len;

	va_start(ap, fmt);
	xvasprintf(&text, fmt, ap);
	va_end(ap);
	if (fd == -1) {
		server_add_message("%s", text);
		free(text);
		return;
	}
	if (todo_pending_last_error != NULL &&
	    strcmp(todo_pending_last_error, text) == 0) {
		free(text);
		return;
	}
	free(todo_pending_last_error);
	todo_pending_last_error = text;
	len = xasprintf(&line, "\nE %s\n", text);
	send(fd, line, len, MSG_DONTWAIT);
	free(line);
}

static void
todo_pending_reply(int fd, const char *data, size_t len)
{
	ssize_t n;

	while (len != 0) {
		n = write(fd, data, len);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			_exit(1);
		data += n;
		len -= n;
	}
}

static int
todo_pending_arm(struct todo_pending_start *start)
{
	struct timeval now, wait;

	gettimeofday(&now, NULL);
	if (!timercmp(&start->due, &now, >)) {
		server_add_message("scheduled start %s expired while server "
		    "was stopped (%s)", start->id, start->at);
		return (-1);
	}
	start->restored = 1;
	timersub(&start->due, &now, &wait);
	evtimer_set(&start->timer, todo_api_start_timer, start);
	if (todo_api_arm_start(start, &wait) != 0) {
		server_add_message("could not restore scheduled start %s", start->id);
		return (-1);
	}
	TAILQ_INSERT_TAIL(&todo_pending, start, entry);
	return (0);
}

static int
todo_pending_load(int fd, int exiting)
{
	struct todo_pending_start	*start;
	struct json_node		*root, *items, *item;
	struct evbuffer			*line;
	struct timeval			 now;
	char				*path, *input, *corrupt;
	int				 failed = 0;

	if ((path = todo_pending_path(0)) == NULL)
		return (-1);
	if ((input = todo_read_file(path)) == NULL) {
		if (errno != ENOENT) {
			failed = -1;
			if (fd == -1)
				todo_pending_error(fd, "could not read scheduled "
				    "starts from %s: %s", path, strerror(errno));
			else
				todo_pending_error(fd, "could not save scheduled "
				    "starts to %s: %s", path, strerror(errno));
		}
		free(path);
		return (failed);
	}
	root = json_parse_extended(input, NULL);
	free(input);
	if (root == NULL || json_find_array(root, "items", &items, NULL) != 0) {
		xasprintf(&corrupt, "%s.corrupt", path);
		failed = rename(path, corrupt);
		free(corrupt);
		todo_pending_error(fd, "could not load scheduled starts from %s",
		    path);
		goto out;
	}
	gettimeofday(&now, NULL);
	for (item = json_array_first(items); item != NULL;
	    item = json_array_next(item)) {
		start = todo_pending_parse(item);
		if (start == NULL) {
			if (fd == -1)
				server_add_message("invalid scheduled start in %s", path);
			todo_pending_dirty = 1;
			continue;
		}
		if (fd == -1) {
			if (todo_pending_arm(start) != 0) {
				todo_api_free_pending(start);
				todo_pending_dirty = 1;
			}
			continue;
		}
		if (!exiting && !timercmp(&start->due, &now, >)) {
			todo_pending_error(fd, "scheduled start %s expired while "
			    "server was stopped (%s)", start->id, start->at);
			todo_api_free_pending(start);
			continue;
		}
		TAILQ_INSERT_TAIL(&todo_pending, start, entry);
		if (!exiting) {
			line = evbuffer_new();
			evbuffer_add(line, "\nI ", 3);
			todo_pending_json(line, start);
			evbuffer_add(line, "\n", 1);
			todo_pending_reply(fd, EVBUFFER_DATA(line), EVBUFFER_LENGTH(line));
			evbuffer_free(line);
		}
	}
out:
	json_destroy_node(root);
	free(path);
	return (failed);
}

static void
todo_pending_save(int fd, int exiting)
{
	struct todo_pending_start	*start;
	struct evbuffer			*json;
	char				*path, reply[64];
	int				 len;

	if (todo_pending_load_failed) {
		if (todo_pending_load(fd, exiting) != 0)
			return;
		todo_pending_loaded();
		todo_pending_reply(fd, "\nL\n", 3);
	}
	if ((path = todo_pending_path(1)) == NULL)
		return;
	json = evbuffer_new();
	evbuffer_add(json, "{\"items\":[", 10);
	TAILQ_FOREACH(start, &todo_pending, entry) {
		if (start != TAILQ_FIRST(&todo_pending))
			evbuffer_add(json, ",", 1);
		todo_pending_json(json, start);
	}
	evbuffer_add(json, "]}", 3);
	if (todo_write_private_file(path, EVBUFFER_DATA(json)) == 0) {
		todo_pending_dirty = 0;
		free(todo_pending_last_error);
		todo_pending_last_error = NULL;
		len = xsnprintf(reply, sizeof reply, "\nS %llu\n",
		    (unsigned long long)todo_pending_gen);
		todo_pending_reply(fd, reply, len);
	} else
		todo_pending_error(fd, "could not save scheduled starts to %s: %s",
		    path, strerror(errno));
	evbuffer_free(json);
	free(path);
}

static int
todo_pending_recv_all(int fd, void *data, size_t len)
{
	char	*buf = data;
	ssize_t	 n;

	while (len != 0) {
		n = recv(fd, buf, len, 0);
		if (n == -1 && errno == EINTR)
			continue;
		if (n == 0 && buf == data)
			return (0);
		if (n <= 0)
			_exit(1);
		buf += n;
		len -= n;
	}
	return (1);
}

static char *
todo_pending_receive(int fd, size_t len)
{
	char *s;

	if (len == 0)
		return (NULL);
	s = xmalloc(len);
	if (!todo_pending_recv_all(fd, s, len))
		_exit(1);
	return (s);
}

static void
todo_pending_writer_loop(int fd)
{
	struct todo_pending_frame	 frame;
	struct todo_pending_start	*start;
	struct pollfd			 pfd = { .fd = fd, .events = POLLIN };
	int				 n;

	if (todo_pending_dirty)
		todo_pending_save(fd, 0);
	for (;;) {
		if (todo_pending_load_failed) {
			n = poll(&pfd, 1, 1000);
			if (n == -1 && errno == EINTR)
				continue;
			if (n == -1)
				_exit(1);
			if (n == 0) {
				todo_pending_save(fd, 0);
				continue;
			}
		}
		if (!todo_pending_recv_all(fd, &frame, sizeof frame))
			break;
		if (frame.op == OP_DEL) {
			todo_pending_deleted(frame.id);
			TAILQ_FOREACH(start, &todo_pending, entry) {
				if (strcmp(start->id, frame.id) != 0)
					continue;
				TAILQ_REMOVE(&todo_pending, start, entry);
				todo_api_free_pending(start);
				break;
			}
		} else {
			start = xcalloc(1, sizeof *start);
			strlcpy(start->id, frame.id, sizeof start->id);
			start->due = frame.due;
			start->clock = frame.clock;
			start->project_id = frame.project_id;
			start->card = frame.card;
			start->agent = frame.agent;
			start->project = todo_pending_receive(fd, frame.project);
			start->project_dir = todo_pending_receive(fd,
			    frame.project_dir);
			start->model = todo_pending_receive(fd, frame.model);
			start->by = todo_pending_receive(fd, frame.by);
			start->message = todo_pending_receive(fd, frame.message);
			start->todo_uid = todo_pending_receive(fd, frame.todo_uid);
			TAILQ_INSERT_TAIL(&todo_pending, start, entry);
		}
		todo_pending_gen = frame.gen;
		todo_pending_dirty = 1;
		todo_pending_save(fd, 0);
	}
	if (todo_pending_dirty || todo_pending_load_failed)
		todo_pending_save(fd, 1);
	_exit(0);
}

static void
todo_pending_read(struct bufferevent *bev, void *flushing)
{
	struct todo_pending_start	*start;
	struct json_node		*item;
	char				*line;

	while ((line = evbuffer_readln(bev->input, NULL, EVBUFFER_EOL_LF)) != NULL) {
		if (strncmp(line, "E ", 2) == 0)
			server_add_message("%s", line + 2);
		else if (strcmp(line, "L") == 0 && flushing == NULL &&
		    !server_is_exiting())
			todo_pending_loaded();
		else if (strncmp(line, "S ", 2) == 0) {
			if (strtoull(line + 2, NULL, 10) >= todo_pending_gen)
				todo_pending_dirty = 0;
		} else if (strncmp(line, "I ", 2) == 0 && flushing == NULL &&
		    !server_is_exiting()) {
			item = json_parse_extended(line + 2, NULL);
			start = item == NULL ? NULL : todo_pending_parse(item);
			json_destroy_node(item);
			if (start != NULL && todo_pending_arm(start) != 0) {
				todo_pending_changed(OP_DEL, start);
				todo_api_free_pending(start);
			}
		}
		free(line);
	}
}

static void
todo_pending_writer_close(void)
{
	bufferevent_free(todo_pending_writer);
	close(todo_pending_writer_fd);
	todo_pending_writer = NULL;
	todo_pending_writer_fd = -1;
	todo_pending_writer_pid = -1;
}

static void
todo_pending_writer_error(__unused struct bufferevent *bev, short events,
    __unused void *data)
{
	if (events & (EVBUFFER_EOF|EVBUFFER_ERROR)) {
		todo_pending_writer_close();
		if (!server_is_exiting())
			server_add_message("scheduled starts writer exited unexpectedly");
	}
}

static void
todo_pending_writer_spawn(void)
{
	int		 fds[2];
	pid_t		 pid;
	sigset_t	 set, oldset;

	if (socketpair(AF_UNIX, SOCK_STREAM, PF_UNSPEC, fds) != 0)
		goto fail;
	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, &oldset);
	pid = fork();
	if (pid == 0) {
		proc_clear_signals(server_proc, 1);
		signal(SIGINT, SIG_IGN);
		signal(SIGTERM, SIG_IGN);
		signal(SIGPIPE, SIG_IGN);
		sigprocmask(SIG_SETMASK, &oldset, NULL);
		close(fds[0]);
		if (dup2(fds[1], STDIN_FILENO) == -1)
			_exit(1);
		close(STDOUT_FILENO);
		close(STDERR_FILENO);
		closefrom(STDERR_FILENO + 1);
		todo_pending_writer_loop(STDIN_FILENO);
	}
	sigprocmask(SIG_SETMASK, &oldset, NULL);
	close(fds[1]);
	if (pid == -1) {
		close(fds[0]);
		goto fail;
	}
	setblocking(fds[0], 0);
	todo_pending_writer = bufferevent_new(fds[0], todo_pending_read, NULL,
	    todo_pending_writer_error, NULL);
	if (todo_pending_writer == NULL) {
		close(fds[0]);
		goto fail;
	}
	todo_pending_writer_fd = fds[0];
	todo_pending_writer_pid = pid;
	bufferevent_enable(todo_pending_writer, EV_READ|EV_WRITE);
	return;

fail:
	server_add_message("could not start scheduled starts writer: %s",
	    strerror(errno));
}

void
todo_pending_restore(void)
{
	todo_pending_load_failed = (todo_pending_load(-1, 0) != 0);
	todo_pending_writer_spawn();
}

static void
todo_pending_changed(enum todo_pending_op op, struct todo_pending_start *start)
{
	struct todo_pending_frame frame = { 0 };

	todo_pending_dirty = 1;
	frame.gen = ++todo_pending_gen;
	if (op == OP_DEL)
		todo_pending_deleted(start->id);
	if (todo_pending_writer_pid == -1) {
		todo_pending_writer_spawn();
		return;
	}
	frame.op = op;
	strlcpy(frame.id, start->id, sizeof frame.id);
	if (op == OP_DEL) {
		bufferevent_write(todo_pending_writer, &frame, sizeof frame);
		return;
	}
	frame.due = start->due;
	frame.clock = start->clock;
	frame.project_id = start->project_id;
	frame.card = start->card;
	frame.agent = start->agent;
	frame.project = strlen(start->project) + 1;
	if (start->project_dir != NULL)
		frame.project_dir = strlen(start->project_dir) + 1;
	if (start->model != NULL)
		frame.model = strlen(start->model) + 1;
	frame.by = strlen(start->by) + 1;
	frame.message = strlen(start->message) + 1;
	if (start->todo_uid != NULL)
		frame.todo_uid = strlen(start->todo_uid) + 1;
	bufferevent_write(todo_pending_writer, &frame, sizeof frame);
	bufferevent_write(todo_pending_writer, start->project, frame.project);
	if (frame.project_dir != 0)
		bufferevent_write(todo_pending_writer, start->project_dir,
		    frame.project_dir);
	if (frame.model != 0)
		bufferevent_write(todo_pending_writer, start->model, frame.model);
	bufferevent_write(todo_pending_writer, start->by, frame.by);
	bufferevent_write(todo_pending_writer, start->message, frame.message);
	if (frame.todo_uid != 0)
		bufferevent_write(todo_pending_writer, start->todo_uid, frame.todo_uid);
}

void
todo_pending_flush(void)
{
	struct pollfd		 pfd;
	struct bufferevent	*bev;
	pid_t			 pid;
	int			 status, n, writing, retried = 0;

retry:
	writing = 1;
	if (todo_pending_writer_pid == -1 && todo_pending_dirty)
		todo_pending_writer_spawn();
	if ((pid = todo_pending_writer_pid) == -1)
		return;
	bev = todo_pending_writer;
	bufferevent_disable(bev, EV_READ|EV_WRITE);
#ifdef HAVE_EVENT2_EVENT_H
	evbuffer_unfreeze(bev->output, 1);
	evbuffer_unfreeze(bev->input, 0);
#endif
	pfd.fd = todo_pending_writer_fd;
	for (;;) {
		if (writing && EVBUFFER_LENGTH(bev->output) == 0) {
			shutdown(pfd.fd, SHUT_WR);
			writing = 0;
		}
		pfd.events = POLLIN | (writing ? POLLOUT : 0);
		if (poll(&pfd, 1, -1) == -1) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pfd.revents & (POLLIN|POLLHUP|POLLERR)) {
			n = evbuffer_read(bev->input, pfd.fd, -1);
			if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))
				break;
			todo_pending_read(bev, &pfd);
		}
		if ((pfd.revents & POLLOUT) && evbuffer_write(bev->output,
		    pfd.fd) == -1 && errno != EAGAIN && errno != EINTR)
			break;
	}
	todo_pending_writer_close();
	do {
		n = waitpid(pid, &status, 0);
	} while (n == -1 && errno == EINTR);
	if (n == -1 && errno != ECHILD) {
		server_add_message("could not wait for scheduled starts writer: %s",
		    strerror(errno));
		return;
	}
	if (todo_pending_dirty && !retried && (n == -1 || WIFSIGNALED(status) ||
	    (WIFEXITED(status) && WEXITSTATUS(status) != 0))) {
		retried = 1;
		goto retry;
	}
}

void
todo_pending_todos_updated(int64_t project_id, struct todo_items *old_todos,
    struct todo_items *new_todos)
{
	struct todo_pending_start *start, *next;
	struct todo_project *other;

	if (TAILQ_EMPTY(&todo_pending))
		return;
	TAILQ_FOREACH_SAFE(start, &todo_pending, entry, next) {
		if (start->card.kind != TODO_CARD_TODO ||
		    todo_item_find(old_todos, start->card.id) == NULL ||
		    todo_item_find(new_todos, start->card.id) != NULL)
			continue;
		RB_FOREACH(other, todo_projects, &todo_projects) {
			if (other->project_id != project_id &&
			    todo_item_find(&other->todos, start->card.id) != NULL)
				break;
		}
		if (other != NULL)
			continue;
		evtimer_del(&start->timer);
		TAILQ_REMOVE(&todo_pending, start, entry);
		todo_pending_changed(OP_DEL, start);
		server_add_message("scheduled start %s cancelled: todo was removed",
		    start->id);
		todo_api_free_pending(start);
	}
}

static void
todo_api_add_pending(struct api_call *call, struct todo_pending_start *start)
{
	struct evbuffer	*json = call->json;
	const char	*kind = todo_card_kind_names[start->card.kind];
	const char	*agent = todo_agent_names[start->agent];

	evbuffer_add(json, "{\"id\":", 6);
	api_string(json, start->id);
	evbuffer_add_printf(json, ",\"at\":\"%s\",\"project\":", start->at);
	api_string(json, start->project);
	evbuffer_add_printf(json, ",\"about\":\"%s:%lld\",\"agent\":", kind,
	    (long long)start->card.id);
	api_string(json, agent);
	evbuffer_add(json, ",\"model\":", 9);
	api_string(json, start->model);
	evbuffer_add(json, ",\"by\":", 6);
	api_string(json, start->by);
	evbuffer_add(json, "}", 1);
	todo_api_add_text(call->text, "%s\t%s\t%s\t%s:%lld\t%s\t%s\t%s",
	    start->id, start->at, start->project, kind, (long long)start->card.id,
	    agent, start->model == NULL ? "-" : start->model, start->by);
}

void
todo_api_session_pending(__unused struct cmdq_item *item, struct api_call *call)
{
	struct todo_pending_start	*start;

	evbuffer_add(call->json, "{\"items\":[", 10);
	TAILQ_FOREACH(start, &todo_pending, entry) {
		if (start != TAILQ_FIRST(&todo_pending))
			evbuffer_add(call->json, ",", 1);
		todo_api_add_pending(call, start);
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

void
todo_api_session_cancel(struct cmdq_item *item, struct api_call *call)
{
	struct todo_pending_start	*start;
	const char			*id = api_get(call, "ID");

	TAILQ_FOREACH(start, &todo_pending, entry) {
		if (strcmp(start->id, id) != 0)
			continue;
		evtimer_del(&start->timer);
		TAILQ_REMOVE(&todo_pending, start, entry);
		todo_pending_changed(OP_DEL, start);
		todo_api_add_pending(call, start);
		todo_api_free_pending(start);
		return;
	}
	api_error(item, call, "session_not_found", "no scheduled start: %s", id);
}

/* Start an agent on a card in the background, like a schedule does. */
void
todo_api_session_start(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	struct session		*s;
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo_pending_start *start;
	struct timeval		 wait;
	const char		*delay = api_get(call, "--delay");
	const char		*at = api_get(call, "--at");
	int			 scheduled = delay != NULL || at != NULL;
	static unsigned long long next_id;
	struct client		*c = cmdq_get_client(item);
	struct environ_entry	*ee;
	struct window_pane	*wp;
	const char		*about = api_get(call, "--about"), *errstr;
	const char		*by = api_get(call, "--by");
	const char		*name = api_get(call, "--agent");
	const char		*requested = api_get(call, "--model");
	const char		*model;
	const char		*error, *value, *uid;
	enum todo_agent		 agent;
	char			*kind, *reason, *card_by = NULL;
	u_int			 i;

	kind = xstrndup(about, strcspn(about, ":"));
	for (i = 0; i < nitems(todo_card_kind_names); i++) {
		if (strcmp(kind, todo_card_kind_names[i]) == 0)
			break;
	}
	free(kind);
	errstr = "missing";
	if (strchr(about, ':') != NULL)
		card.id = strtonum(strchr(about, ':') + 1, 1, LLONG_MAX,
		    &errstr);
	if (i == nitems(todo_card_kind_names) || errstr != NULL) {
		api_error(item, call, "invalid_argument",
		    "--about is issue:N, pr:N or todo:ID, not %s", about);
		return;
	}
	card.kind = i;
	if (call->input == NULL || *call->input == '\0') {
		api_error(item, call, "missing_argument",
		    "no message on stdin");
		return;
	}
	/*
	 * Omitted --agent and --model start the default agent on the model
	 * settings.json gives it, as the board does. That model is used as it
	 * is, since settings.json can name one its agent does not list; any
	 * other agent or explicit model is checked.
	 */
	if (name == NULL || *name == '\0')
		name = todo_agent_names[todo_settings.agent];
	if (requested == NULL || *requested == '\0')
		requested = NULL;
	if (scheduled &&
	    strcmp(name, todo_agent_names[TODO_AGENT_DSH_TUI]) == 0) {
		agent = TODO_AGENT_DSH_TUI;
		model = requested != NULL ? requested :
		    todo_agent_default_model(agent);
		reason = NULL;
	} else if (requested == NULL &&
	    strcmp(name, todo_agent_names[todo_settings.agent]) == 0) {
		reason = todo_agent_resolve(name, NULL, &agent, &model);
		if (reason == NULL)
			model = todo_agent_default_model(agent);
	} else
		reason = todo_agent_resolve(name, requested, &agent, &model);
	if (reason != NULL) {
		api_error(item, call, "invalid_argument", "%s", reason);
		free(reason);
		return;
	}
	if ((p = todo_api_project(item, call)) == NULL)
		return;
	if ((s = todo_project_session(p->project_id)) == NULL) {
		api_error(item, call, "project_not_found",
		    "project %s has no session", p->name);
		return;
	}
	error = todo_api_card_error(p->project_id, card);
	if (error != NULL) {
		api_error(item, call, error, "no %s in %s", about, p->name);
		return;
	}
	if (by == NULL || *by == '\0') {
		by = NULL;
		if (c != NULL && (ee = environ_find(c->environ,
		    "AMUX_BY")) != NULL && ee->value != NULL &&
		    *ee->value != '\0')
			by = ee->value;
		/* A pane id means a card here only when AMUX is here too. */
		if (by == NULL && c != NULL && (ee = environ_find(c->environ,
		    "AMUX")) != NULL && ee->value != NULL &&
		    socket_path != NULL && (value = strchr(ee->value,
		    ',')) != NULL && (size_t)(value - ee->value) ==
		    strlen(socket_path) && memcmp(ee->value, socket_path,
		    (size_t)(value - ee->value)) == 0 &&
		    (ee = environ_find(c->environ, "AMUX_PANE")) != NULL &&
		    (wp = window_pane_find_by_id_str(
		    ee->value)) != NULL && options_get_only(wp->window->options,
		    "@card_id") != NULL) {
			value = options_get_string(wp->window->options,
			    "@card_id");
			xasprintf(&card_by, "#%s", value);
			by = card_by;
		}
		if (by == NULL && c != NULL && (ee = environ_find(c->environ,
		    "AMUX_MCP_CLIENT")) != NULL && ee->value != NULL &&
		    *ee->value != '\0')
			by = ee->value;
		if (by == NULL)
			by = "CLI";
	}
	if (scheduled) {
		char	*provider, *chosen;

		start = xcalloc(1, sizeof *start);
		if (todo_api_start_time(delay, at, &wait, start) != 0) {
			free(start);
			free(card_by);
			api_error(item, call, "invalid_argument",
			    "use either --delay (like 30s) or a future --at "
			    "(YYYY-MM-DDTHH:MM[:SS] with Z or +/-HH:MM)");
			return;
		}
		if (agent == TODO_AGENT_DSH_TUI && model != NULL) {
			reason = todo_dsh_tui_route(model, &provider, &chosen);
			if (reason != NULL) {
				free(start);
				free(card_by);
				api_error(item, call, "invalid_argument", "%s",
				    reason);
				free(reason);
				return;
			}
			xasprintf(&start->model, "%s/%s", provider, chosen);
			free(provider);
			free(chosen);
		} else if (model != NULL)
			start->model = xstrdup(model);
		xsnprintf(start->id, sizeof start->id, "%lld-%06ld-%llu",
		    (long long)start_time.tv_sec, (long)start_time.tv_usec,
		    ++next_id);
		start->project_id = p->project_id;
		start->project = xstrdup(p->name);
		start->project_dir = xstrdup(p->dir);
		start->card = card;
		if (card.kind == TODO_CARD_TODO) {
			uid = todo_todo_uid(p->project_id, card.id);
			if (uid != NULL)
				start->todo_uid = xstrdup(uid);
		}
		start->agent = agent;
		start->by = xstrdup(by);
		start->message = xstrdup(call->input);
		free(card_by);
		evtimer_set(&start->timer, todo_api_start_timer, start);
		if (todo_api_arm_start(start, &wait) != 0) {
			todo_api_free_pending(start);
			api_error(item, call, "unexpected", "could not schedule %s",
			    about);
			return;
		}
		TAILQ_INSERT_TAIL(&todo_pending, start, entry);
		todo_pending_changed(OP_PUT, start);
		todo_api_add_pending(call, start);
		return;
	}
	wl = todo_api_launch(s, &card, agent, call->input, model, by);
	free(card_by);
	if (wl == NULL) {
		api_error(item, call, "unexpected", "could not start %s", about);
		return;
	}
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}

/* Type text into a pane as a paste, then Enter. */
void
todo_pane_paste(struct window_pane *wp, const char *text)
{
	const char	*data, *end, *line;
	char		*cp;
	size_t		 n;
	int		 bracket;

	if (wp->fd == -1 || (wp->flags & PANE_INPUTOFF))
		return;
	bracket = (wp->screen->mode & MODE_BRACKETPASTE);
	if (bracket)
		bufferevent_write(wp->event, "\033[200~", 6);
	data = text;
	end = data + strlen(data);
	for (;;) {
		line = memchr(data, '\n', end - data);
		n = utf8_stravisx(&cp, data,
		    (line == NULL ? end : line) - data,
		    VIS_SAFE|VIS_NOSLASH);
		bufferevent_write(wp->event, cp, n);
		free(cp);
		if (line == NULL)
			break;
		bufferevent_write(wp->event, "\r", 1);
		data = line + 1;
	}
	if (bracket)
		bufferevent_write(wp->event, "\033[201~", 6);
	bufferevent_write(wp->event, "\r", 1);
	/* Sent text stays until the agent takes it and answers. */
	window_pane_card_draft(wp, "sent");
}

/* Type text into a conversation as a paste, then Enter. */
void
todo_api_session_send(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;

	if (call->input == NULL || *call->input == '\0') {
		api_error(item, call, "missing_argument",
		    "no message on stdin");
		return;
	}
	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) == NULL)
		return;
	todo_pane_paste(wp, call->input);
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}

/* Escape interrupts the turn; the conversation stays. */
void
todo_api_session_stop(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;
	struct options		*oo;
	struct options_entry	*o;
	char			*old;

	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) == NULL)
		return;
	if (wp->fd != -1 && (~wp->flags & PANE_INPUTOFF))
		bufferevent_write(wp->event, "\033", 1);
	/* Claude Code runs no hook when interrupted, so clear the state here. */
	oo = wl->window->options;
	if ((o = options_get_only(oo, "@ai_state")) != NULL) {
		old = xstrdup(options_get_string(oo, "@ai_state"));
		options_remove_or_default(o, NULL, NULL);
		window_ai_state_changed(oo, wl->session, wl->window, old, NULL,
		    1);
		free(old);
	}
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}
