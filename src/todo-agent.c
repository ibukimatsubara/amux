/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Card windows and the agents started in them: Claude, Codex and Pi.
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

static struct winlink *todo_view_window(struct session *, struct client *);
static int	todo_card_exists(struct session *, struct todo_card *);
static char	*todo_amux_path(void);
static char	*todo_hook_command(const char *, const char *);
static char	*todo_claude_settings(const char *, int64_t,
		    const struct todo_card *);
static char	*todo_claude_remote_settings(void);
static char	*todo_uuid(void);
static char *
todo_codex_hook_command(const char *state);
static char *
todo_codex_name_command(const char *name_todo);
static char *
todo_codex_conversation_command(const char *amux_todo);
static int
todo_codex_hook_found(struct json_node *event, const char *marker);
static void
todo_codex_hook_add(struct json_node *event, const char *command);
static void	todo_codex_hooks(struct client *);
static void	todo_agy_hooks(struct client *);
static char	*todo_agy_session_start(const char *);
static void	todo_agy_hook_add(struct json_node *);
static char	*todo_pi_extension(void);
static char	*todo_pi_extension_text(void);
static char	*todo_pi_remote_extension_text(void);
static char	*todo_dsh_tui_route(const char *, char **, char **);
static char	*todo_dsh_tui_home(const char *, const char *, char **);
static char	*todo_dsh_tui_patch(void);
static char	*todo_dsh_tui_backend_patch(void);
static int	todo_dsh_tui_keeps(const char *);
static int	todo_write_if_changed(const char *, const char *);
static char *
todo_toml_escape(const char *s);
static char *
todo_card_context(struct session *s, struct todo_card *card);
static void
todo_codex_option(char **option, const char *escaped);
static char	*todo_helper_path(const char *);
static void	todo_login_shell_argv(const char *, u_int *, char ***);
static char	*todo_ssh_command(const char *, struct environ *, char **, u_int,
		    int);
static u_int	todo_claude_listed_models(const struct todo_model **);
static u_int	todo_claude_efforts(const char *, const char ***);
static u_int	todo_pi_efforts(const char *, const char ***);
static u_int	todo_agy_efforts(const char *, const char ***);
static void	todo_agent_options(char ***, u_int *, enum todo_agent,
		    const char *, const char *);

/* The models Claude Code's /model screen names, in its order. */
static const struct todo_model todo_claude_named_models[] = {
	{ "opus", "Opus",
	  "Opus 5.5 · Best for everyday, complex tasks" },
	{ "fable", "Fable",
	  "Fable 5.2 · Most capable for your hardest and longest-running "
	  "tasks" },
	{ "sonnet", "Sonnet", "Sonnet 5.5 · Efficient for routine tasks" },
	{ "haiku", "Haiku", "Haiku 5.5 · Fastest for quick answers" }
};

static const char *todo_claude_effort_names[] =
    { "low", "medium", "high", "xhigh", "max" };

static const char *todo_pi_effort_names[] =
    { "off", "minimal", "low", "medium", "high", "xhigh", "max" };

static const char *todo_agy_effort_names[] =
    { "low", "medium", "high", "xhigh", "max" };

const struct todo_agent_info todo_agents[TODO_AGENT_COUNT] = {
	{
		.model_option = "--model",
		.effort_option = "--effort",
		.effort_prefix = "",
		.effort_suffix = "",
		.named = todo_claude_named_models,
		.nnamed = nitems(todo_claude_named_models),
		.listed = todo_claude_listed_models,
		.efforts = todo_claude_efforts
	},
	{
		.model_option = "-m",
		.effort_option = "-c",
		.effort_prefix = "model_reasoning_effort=\"",
		.effort_suffix = "\"",
		.listed = schedule_codex_models,
		.efforts = schedule_codex_efforts
	},
	{
		.model_option = "--model",
		.effort_option = "--thinking",
		.effort_prefix = "",
		.effort_suffix = "",
		.listed = schedule_pi_models,
		.efforts = todo_pi_efforts
	},
	{
		.listed = NULL,
		.efforts = NULL
	},
	{
		.model_option = "--model",
		.effort_option = "--effort",
		.effort_prefix = "",
		.effort_suffix = "",
		.listed = schedule_agy_models,
		.efforts = todo_agy_efforts
	}
};

/* The custom models settings.json adds to Claude Code's own. */
static u_int
todo_claude_listed_models(const struct todo_model **listp)
{
	*listp = todo_settings.claude_models;
	return (todo_settings.nclaude_models);
}

static u_int
todo_claude_efforts(__unused const char *model, const char ***listp)
{
	*listp = todo_claude_effort_names;
	return (nitems(todo_claude_effort_names));
}

static u_int
todo_pi_efforts(__unused const char *model, const char ***listp)
{
	*listp = todo_pi_effort_names;
	return (nitems(todo_pi_effort_names));
}

static u_int
todo_agy_efforts(__unused const char *model, const char ***listp)
{
	*listp = todo_agy_effort_names;
	return (nitems(todo_agy_effort_names));
}

void
todo_agent_models_free(struct todo_model *models)
{
	free(models);
}

u_int
todo_agent_models(enum todo_agent agent, struct todo_model **listp)
{
	const struct todo_agent_info	*info = &todo_agents[agent];
	const struct todo_model		*listed;
	struct todo_model		*models = NULL;
	u_int				 n = 0, count, i;

	if (info->nnamed != 0) {
		models = xreallocarray(models, n + info->nnamed,
		    sizeof *models);
		for (i = 0; i < info->nnamed; i++)
			models[n++] = info->named[i];
	}
	if (info->listed != NULL) {
		count = info->listed(&listed);
		if (count != 0) {
			models = xreallocarray(models, n + count,
			    sizeof *models);
			for (i = 0; i < count; i++)
				models[n++] = listed[i];
		}
	}
	*listp = models;
	return (n);
}

const char *
todo_agent_model_name(enum todo_agent agent, const char *id)
{
	const struct todo_agent_info	*info = &todo_agents[agent];
	const struct todo_model		*models;
	u_int				 n, i;

	if (info->named != NULL) {
		for (i = 0; i < info->nnamed; i++) {
			if (strcmp(info->named[i].id, id) == 0)
				return (info->named[i].name);
		}
	}
	if (info->listed != NULL) {
		n = info->listed(&models);
		for (i = 0; i < n; i++) {
			if (strcmp(models[i].id, id) == 0)
				return (models[i].name);
		}
	}
	return (NULL);
}

/*
 * Split dsh-tui's model into the provider and model of its route. A bare name
 * takes the provider dsh-tui's own /model saved. Returns the reason the model
 * cannot be used, or NULL with *providerp and *modelp set (the caller frees
 * both).
 */
static char *
todo_dsh_tui_route(const char *model, char **providerp, char **modelp)
{
	const char		*home, *slash, *provider;
	struct json_node	*root;
	char			*path, *input;

	*providerp = NULL;
	*modelp = NULL;
	if ((slash = strchr(model, '/')) != NULL) {
		if (slash == model || slash[1] == '\0') {
			return (xstrdup("dsh-tui models are provider/model, "
			    "like deepseek-official/deepseek-v4.1-flash"));
		}
		*providerp = xstrndup(model, slash - model);
		*modelp = xstrdup(slash + 1);
		return (NULL);
	}
	home = find_home();
	path = NULL;
	if (home != NULL)
		xasprintf(&path, "%s/.dsh-tui/model.json", home);
	input = (path == NULL) ? NULL : todo_read_file(path);
	free(path);
	root = (input == NULL) ? NULL : json_parse_extended(input, NULL);
	free(input);
	if (root == NULL ||
	    json_find_string(root, "provider", &provider, NULL) != 0 ||
	    *provider == '\0') {
		if (root != NULL)
			json_destroy_node(root);
		return (xstrdup("amux could not read which provider "
		    "dsh-tui's /model saved; give the model as "
		    "provider/model, like "
		    "deepseek-official/deepseek-v4.1-flash"));
	}
	*providerp = xstrdup(provider);
	*modelp = xstrdup(model);
	json_destroy_node(root);
	return (NULL);
}

char *
todo_agent_resolve(const char *name, const char *model,
    enum todo_agent *agentp, const char **modelp)
{
	struct todo_model	*models;
	char			*reason, *list, *next;
	char			*provider, *chosen;
	enum todo_agent		 agent;
	u_int			 i, n;

	if (name == NULL || *name == '\0')
		agent = TODO_AGENT_CLAUDE;
	else {
		for (agent = 0; agent < TODO_AGENT_COUNT; agent++) {
			if (strcmp(name, todo_agent_names[agent]) == 0)
				break;
		}
		if (agent == TODO_AGENT_COUNT) {
			xasprintf(&reason, "unknown agent: %s; use claude, "
			    "codex, pi, dsh-tui or agy", name);
			return (reason);
		}
	}
	*agentp = agent;
	*modelp = NULL;
	if (model == NULL || *model == '\0')
		return (NULL);

	if (agent == TODO_AGENT_DSH_TUI) {
		if ((reason = todo_dsh_tui_route(model, &provider,
		    &chosen)) != NULL)
			return (reason);
		free(provider);
		free(chosen);
		*modelp = model;
		return (NULL);
	}

	n = todo_agent_models(agent, &models);
	for (i = 0; i < n; i++) {
		if (strcmp(model, models[i].id) == 0) {
			*modelp = model;
			break;
		}
	}
	if (i != n) {
		todo_agent_models_free(models);
		return (NULL);
	}
	list = NULL;
	for (i = 0; i < n; i++) {
		xasprintf(&next, "%s%s%s", list == NULL ? "" : list,
		    list == NULL ? "" : ", ", models[i].id);
		free(list);
		list = next;
	}
	if (n == 0) {
		xasprintf(&reason, "amux has no model list for %s yet; it "
		    "is read when the server starts and on amux "
		    "reload-settings, so run that%s or start without --model",
		    todo_agent_names[agent], agent == TODO_AGENT_CODEX ?
		    " (after Codex has written its cache)" : "");
	} else {
		xasprintf(&reason, "%s has no model %s; it offers %s%s",
		    todo_agent_names[agent], model, list,
		    (name == NULL || *name == '\0') ? " (no --agent, so it "
		    "was checked as claude)" : "");
	}
	todo_agent_models_free(models);
	free(list);
	return (reason);
}

u_int
todo_agent_efforts(enum todo_agent agent, const char *model,
    const char ***listp)
{
	if (todo_agents[agent].efforts == NULL) {
		*listp = NULL;
		return (0);
	}
	return (todo_agents[agent].efforts(model, listp));
}

int
todo_window_card(struct window *w, struct todo_card *card)
{
	const char	*value, *errstr;
	u_int		 i;

	if (options_get_only(w->options, "@card_kind") == NULL ||
	    options_get_only(w->options, "@card_id") == NULL)
		return (0);
	value = options_get_string(w->options, "@card_kind");
	for (i = 0; i < nitems(todo_card_kind_names); i++) {
		if (strcmp(value, todo_card_kind_names[i]) == 0)
			break;
	}
	if (i == nitems(todo_card_kind_names))
		return (0);
	card->kind = i;
	value = options_get_string(w->options, "@card_id");
	card->id = strtonum(value, 0, LLONG_MAX, &errstr);
	return (errstr == NULL);
}

/*
 * The windows of a card, newest first. A PR counts the windows of its linked
 * Issues as its own, because the Issue's card turned into the PR's card. A PR
 * without its own windows still uses the lowest-numbered Issue's first.
 */
u_int
todo_card_windows(struct session *s, struct todo_card *card,
    const struct github_card *gc, struct winlink ***wlp)
{
	struct winlink		*wl, **list = NULL, *swap;
	struct todo_card	 card1;
	int64_t			 lowest = 0, session_project = 0;
	int64_t			 window_project;
	u_int			 n = 0, i, j, m;
	int			 own = 0, have_session_project;

	if (s == NULL) {
		*wlp = NULL;
		return (0);
	}
	have_session_project = todo_board_project(s, &session_project);
	RB_FOREACH(wl, winlinks, &s->windows) {
		if (!todo_window_card(wl->window, &card1))
			continue;
		if (options_get_only(wl->window->options,
		    "@card_project") != NULL) {
			window_project = strtoll(options_get_string(
			    wl->window->options, "@card_project"), NULL, 10);
			if (!have_session_project ||
			    window_project != session_project)
				continue;
		}
		if (card1.kind == card->kind && card1.id == card->id)
			own = 1;
		else {
			/* A PR also counts its linked Issues' windows. */
			if (card->kind != TODO_CARD_PR || gc == NULL ||
			    card1.kind != TODO_CARD_ISSUE)
				continue;
			for (i = 0; i < gc->nissues; i++) {
				if (gc->issues[i] == card1.id)
					break;
			}
			if (i == gc->nissues)
				continue;
			if (lowest == 0 || card1.id < lowest)
				lowest = card1.id;
		}
		list = xreallocarray(list, n + 1, sizeof *list);
		list[n++] = wl;
	}
	/* Window ids are handed out in creation order and never reused. */
	for (i = 1; i < n; i++) {
		swap = list[i];
		for (j = i; j > 0 && list[j - 1]->window->id < swap->window->id;
		    j--)
			list[j] = list[j - 1];
		list[j] = swap;
	}
	if (card->kind == TODO_CARD_PR && !own && lowest != 0) {
		/* The lowest-numbered Issue's windows come first. */
		m = 0;
		for (i = 0; i < n; i++) {
			if (!todo_window_card(list[i]->window, &card1) ||
			    card1.kind != TODO_CARD_ISSUE ||
			    card1.id != lowest)
				continue;
			swap = list[i];
			for (j = i; j > m; j--)
				list[j] = list[j - 1];
			list[m++] = swap;
		}
	}
	*wlp = list;
	return (n);
}

int
todo_selected_card(struct client *c, struct todo_card *card, struct todo **tp,
    struct github_card *gc, struct session **sp, int64_t *project_id)
{
	struct todo_home_item	 item;
	struct todo		*t;
	struct session		*s;
	int64_t			 board_project;

	*tp = NULL;
	if (sp != NULL)
		*sp = c->session;
	if (c->session == NULL)
		return (0);
	todo_clamp_selection(c);
	if (todo_is_home(c->session)) {
		if (!todo_home_card(c->todo_column, c->todo_row, &item))
			return (0);
		*card = item.card;
		if (tp != NULL && item.card.kind == TODO_CARD_TODO)
			*tp = todo_find_todo(item.project_id, item.card.id);
		if (gc != NULL && item.card.kind != TODO_CARD_TODO) {
			github_card_find(item.project_id,
			    item.card.kind == TODO_CARD_PR, item.card.id, gc);
		}
		if (project_id != NULL)
			*project_id = item.project_id;
		if (sp != NULL) {
			if (item.project_id == 0)
				*sp = c->session;
			else {
				s = todo_project_session(item.project_id);
				*sp = (s != NULL) ? s : c->session;
			}
		}
		return (1);
	}
	if (c->todo_column == 0) {
		if ((t = todo_selected(c)) == NULL)
			return (0);
		*tp = t;
		card->kind = TODO_CARD_TODO;
		card->id = t->id;
		if (todo_board_project(c->session, &board_project) &&
		    project_id != NULL)
			*project_id = board_project;
		return (1);
	}
	if (!github_card_at(c->session, c->todo_column, c->todo_row, gc))
		return (0);
	card->kind = gc->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	card->id = gc->number;
	if (project_id != NULL)
		todo_project_id(c->session, project_id);
	return (1);
}

/*
 * A card's newest conversation, the window Enter goes into and the right side
 * shows: not a shell, with the pane it started in still open. With no
 * conversation, its newest window when shell is set, else NULL.
 */
struct winlink *
todo_card_window(struct session *s, struct todo_card *card,
    const struct github_card *gc, int shell)
{
	struct winlink	**wlp, *wl = NULL;
	u_int		 n, i;

	n = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < n; i++) {
		if (options_get_only(wlp[i]->window->options,
		    "@card_shell") == NULL &&
		    todo_api_card_pane(wlp[i]->window) != NULL) {
			wl = wlp[i];
			break;
		}
	}
	if (wl == NULL && shell && n != 0)
		wl = wlp[0];
	free(wlp);
	return (wl);
}

/* The window showing the selected card's details, made on first use. */
static struct winlink *
todo_view_window(struct session *s, struct client *c)
{
	struct winlink		*wl;
	struct spawn_context	 sc = { 0 };
	char			*cause = NULL;

	RB_FOREACH(wl, winlinks, &s->windows) {
		if (options_get_only(wl->window->options, "@card_view") != NULL)
			return (wl);
	}
	sc.s = s;
	sc.tc = c;
	sc.idx = -1;
	sc.flags = SPAWN_EMPTY|SPAWN_DETACHED;
	if ((wl = spawn_window(&sc, &cause)) == NULL) {
		free(cause);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_view", 0, "1");
	return (wl);
}

/*
 * The home shows the windows of other sessions it has linked; let go of the
 * ones no longer shown and of those whose project is gone.
 */
static void
todo_unlink_stale(struct client *c)
{
	struct session	*s = c->session;
	struct winlink	*wl, *wl1;
	struct window	*cur;
	struct client	*c1;
	const char	*value;
	int64_t		 project_id;
	int		 used;

	cur = (s->curw != NULL) ? s->curw->window : NULL;
	RB_FOREACH_SAFE(wl, winlinks, &s->windows, wl1) {
		if (options_get_only(wl->window->options,
		    "@card_project") == NULL)
			continue;
		value = options_get_string(wl->window->options,
		    "@card_project");
		project_id = strtoll(value, NULL, 10);
		if (project_id < 1)
			continue;
		used = 0;
		TAILQ_FOREACH(c1, &clients, entry) {
			if ((c1->flags & CLIENT_TODO_WINDOW) &&
			    c1->todo_window == wl->window->id) {
				used = 1;
				break;
			}
		}
		if (used)
			continue;
		if (wl->window == cur &&
		    todo_project_session(project_id) != NULL)
			continue;
		todo_set_unlinking(1);
		server_unlink_window(s, wl);
		todo_set_unlinking(0);
	}
}

/*
 * Show the selected card on the right: its window, or its details. Only looks
 * at what amux already holds; the keys stay on the board.
 */
void
todo_show_card(struct client *c)
{
	struct session		*s = c->session, *sp = NULL;
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	int64_t			 project_id = 0;
	u_int			 column = c->todo_column;
	int			 found;

	if (s == NULL || !todo_is_board(s) || todo_others_typing(s, c))
		return;
	found = todo_selected_card(c, &card, &t, &gc, &sp, &project_id);
	wl = NULL;
	if (found && sp != NULL) {
		wl = todo_card_window(sp, &card, &gc, 1);
		if (wl != NULL && sp != s)
			wl = todo_link_window(s, wl);
	}
	if (wl == NULL) {
		if ((wl = todo_view_window(s, c)) == NULL)
			return;
		todo_draw_view(sp != NULL ? sp : s, wl,
		    found ? &card : NULL, t, &gc, column);
	}
	if (session_set_current(s, wl) == 0) {
		wl->window->latest = c;
		recalculate_sizes();
		server_redraw_session(s);
	}
	if (todo_is_home(s))
		todo_unlink_stale(c);
}

/* Show the selected card unless the client's keys are in a window. */
void
todo_show(struct client *c)
{
	if (!todo_typing(c))
		todo_show_card(c);
}

static int
todo_card_exists(struct session *s, struct todo_card *card)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 project_id;

	if (card->kind != TODO_CARD_TODO)
		return (github_card_exists(s, card->kind == TODO_CARD_PR,
		    card->id));
	if (todo_is_home(s)) {
		/* Until amux-todo sends the list, keep every TODO's window. */
		if ((p = todo_find_project(0)) == NULL || !p->has_todos)
			return (1);
		return (todo_todo_exists(card->id));
	}
	/* Until amux-todo sends the list, keep every TODO's window. */
	if (!todo_project_id(s, &project_id) ||
	    (p = todo_find_project(project_id)) == NULL || !p->has_todos)
		return (1);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id == card->id)
			return (1);
	}
	return (0);
}

/*
 * Close the windows of cards that left the board. A window a client entered
 * stays until that client's keys come back to the board.
 */
void
todo_close_gone(struct session *s)
{
	struct winlink		 *wl;
	struct client		 *c;
	struct todo_card	  card;
	struct window		**gone = NULL;
	const char		 *value;
	u_int			  n = 0, i;

	if (s == NULL || !todo_is_board(s))
		return;
	RB_FOREACH(wl, winlinks, &s->windows) {
		if (!todo_window_card(wl->window, &card))
			continue;
		if (todo_is_home(s) &&
		    options_get_only(wl->window->options,
		    "@card_project") != NULL) {
			value = options_get_string(wl->window->options,
			    "@card_project");
			if (strtoll(value, NULL, 10) != 0)
				continue;
		}
		if (todo_card_exists(s, &card))
			continue;
		TAILQ_FOREACH(c, &clients, entry) {
			if ((c->flags & CLIENT_TODO_WINDOW) &&
			    c->todo_window == wl->window->id)
				break;
		}
		if (c != NULL)
			continue;
		gone = xreallocarray(gone, n + 1, sizeof *gone);
		gone[n++] = wl->window;
	}
	/* Keep a window so the session survives the last card window. */
	if (n != 0)
		todo_view_window(s, NULL);
	for (i = 0; i < n; i++)
		server_kill_window(gone[i], 0);
	free(gone);
}

/* Whether the window is the board's preview: a card's window or details. */
int
todo_preview_window(struct window *w)
{
	struct todo_card	card;

	return (options_get_only(w->options, "@card_view") != NULL ||
	    todo_window_card(w, &card));
}

/* The absolute path of the running amux, or NULL. */
char *
todo_self_path(void)
{
	char	path[PATH_MAX];
#ifdef __APPLE__
	if (proc_pidpath(getpid(), path, sizeof path) > 0)
		return (xstrdup(path));
#elif defined(__linux__)
	ssize_t	n;

	n = readlink("/proc/self/exe", path, sizeof path - 1);
	if (n > 0) {
		path[n] = '\0';
		return (xstrdup(path));
	}
#endif
	return (NULL);
}

/* A program installed next to amux, or NULL. */
char *
todo_sibling_path(const char *name)
{
	char	*self, *slash, *path;

	if ((self = todo_self_path()) == NULL)
		return (NULL);
	if ((slash = strrchr(self, '/')) != NULL)
		*slash = '\0';
	xasprintf(&path, "%s/%s", self, name);
	free(self);
	if (access(path, X_OK) == 0)
		return (path);
	free(path);
	return (NULL);
}

static char *
todo_amux_path(void)
{
	char	*path;

	if ((path = todo_self_path()) != NULL)
		return (path);
	return (xstrdup(getprogname()));
}

static char *
todo_hook_command(const char *amux, const char *state)
{
	char	*command;

	xasprintf(&command, "'%s' set -w -t \"$AMUX_PANE\" @ai_state %s",
	    amux, state);
	return (command);
}

/*
 * Claude Code's hooks: the AI state for the card, the first prompt names
 * the conversation in amux-todo, and SessionStart replaces the window's
 * conversation when /clear or /resume starts another one. The hook is told
 * which card it belongs to.
 */
static char *
todo_claude_settings(const char *amux, int64_t project_id,
    const struct todo_card *card)
{
	char	*command, *working, *title, *waiting, *stop, *settings;
	char	*session_set, *session_record, *statusline;
	char	*name = NULL, *names;
	char	*path;

	command = todo_hook_command(amux, "working");
	working = todo_json_escape(command);
	free(command);
	if ((path = todo_helper_path("amux-todo")) == NULL)
		path = xstrdup("amux-todo");
	xasprintf(&command, "'%s' conversation-title %lld %s %lld || true", path,
	    (long long)project_id, todo_card_kind_names[card->kind],
	    (long long)card->id);
	free(path);
	title = todo_json_escape(command);
	free(command);
	if (card->kind == TODO_CARD_TODO) {
		if ((path = todo_helper_path("amux-todo")) == NULL)
			path = xstrdup("amux-todo");
		xasprintf(&command, "'%s' name-todo %lld claude || true", path,
		    (long long)card->id);
		free(path);
		name = todo_json_escape(command);
		free(command);
	}
	if (name != NULL)
		xasprintf(&names, ",{\"type\":\"command\","
		    "\"command\":\"%s\",\"async\":true}", name);
	else
		names = xstrdup("");
	free(name);
	if ((path = todo_helper_path("amux-todo")) == NULL)
		path = xstrdup("amux-todo");
	xasprintf(&command, "'%s' conversation-session %lld %s %lld || true", path,
	    (long long)project_id, todo_card_kind_names[card->kind],
	    (long long)card->id);
	free(path);
	session_record = todo_json_escape(command);
	free(command);
	xasprintf(&command,
	    "if [ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ]; then "
	    "input=$(cat); "
	    "src=$(printf '%%s\\n' \"$input\" | sed -n "
	    "'s/.*\"source\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "case \"$src\" in startup|clear|resume) "
	    "new=$(printf '%%s\\n' \"$input\" | sed -n "
	    "'s/.*\"session_id\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "if [ -n \"$new\" ]; then case \"$src\" in startup) "
	    "\"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" @conversation \"$new\" "
	    ">/dev/null 2>&1;; *) \"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" "
	    "@conversation \"$new\" \\; set -wu -t \"$AMUX_PANE\" @started_by "
	    ">/dev/null 2>&1;; esac; fi;; esac; fi; :");
	session_set = todo_json_escape(command);
	free(command);
	command = todo_hook_command(amux, "waiting");
	waiting = todo_json_escape(command);
	free(command);
	xasprintf(&command, "if grep -q '\"background_tasks\":\\[{'; "
	    "then s=working; else s=replied; fi; "
	    "'%s' set -w -t \"$AMUX_PANE\" @ai_state \"$s\"", amux);
	stop = todo_json_escape(command);
	free(command);
	if ((path = todo_helper_path("amux-todo")) == NULL)
		path = xstrdup("amux-todo");
	xasprintf(&command, "'%s' statusline", path);
	free(path);
	statusline = todo_json_escape(command);
	free(command);

	xasprintf(&settings,
	    "{\"statusLine\":{\"type\":\"command\","
	    "\"command\":\"%s\"},\"hooks\":{"
	    "\"UserPromptSubmit\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"},{\"type\":\"command\","
	    "\"command\":\"%s\",\"async\":true}%s]}],"
	    "\"SessionStart\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"},{\"type\":\"command\","
	    "\"command\":\"%s\",\"async\":true}]}],"
	    "\"Notification\":[{\"matcher\":\"permission_prompt\","
	    "\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}],"
	    "\"Stop\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}]}}", statusline, working, title,
	    names, session_set, session_record, waiting, stop);
	free(statusline);
	free(working);
	free(title);
	free(names);
	free(session_set);
	free(session_record);
	free(waiting);
	free(stop);
	return (settings);
}

/*
 * Claude Code's settings when the conversation runs on another machine: there
 * is no amux or amux-todo there, so the hooks report the state and the
 * conversation through the terminal, which input.c turns into the card's.
 */
static char *
todo_claude_remote_settings(void)
{
	char	*working, *blocked, *stop, *session_set, *settings, *command;

	command = xstrdup("printf '\\033]7501;state=working:app=claude\\033"
	    "\\\\' >\"$AMUX_TTY\"");
	working = todo_json_escape(command);
	free(command);
	command = xstrdup("printf '\\033]7501;state=blocked:app=claude\\033"
	    "\\\\' >\"$AMUX_TTY\"");
	blocked = todo_json_escape(command);
	free(command);
	command = xstrdup("input=$(cat); "
	    "src=$(printf '%s\\n' \"$input\" | sed -n "
	    "'s/.*\"source\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "case \"$src\" in startup|clear|resume) "
	    "new=$(printf '%s\\n' \"$input\" | sed -n "
	    "'s/.*\"session_id\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "if [ -n \"$new\" ]; then printf "
	    "'\\033]7501;conversation=%s\\033\\\\' \"$new\" >\"$AMUX_TTY\"; "
	    "fi;; esac; :");
	session_set = todo_json_escape(command);
	free(command);
	command = xstrdup("if grep -q '\"background_tasks\":\\[{'; then "
	    "s=working; else s=done; fi; printf "
	    "'\\033]7501;state=%s:app=claude\\033\\\\' \"$s\" "
	    ">\"$AMUX_TTY\"");
	stop = todo_json_escape(command);
	free(command);
	xasprintf(&settings,
	    "{\"hooks\":{"
	    "\"UserPromptSubmit\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}],"
	    "\"SessionStart\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}],"
	    "\"Notification\":[{\"matcher\":\"permission_prompt\","
	    "\"hooks\":[{\"type\":\"command\",\"command\":\"%s\"}]}],"
	    "\"Stop\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}]}}", working, session_set, blocked,
	    stop);
	free(working);
	free(blocked);
	free(session_set);
	free(stop);
	return (settings);
}

/* A random (version 4) UUID, the session id Claude Code is started with. */
static char *
todo_uuid(void)
{
	u_char	 b[16];
	char	*out;

	arc4random_buf(b, sizeof b);
	b[6] = (b[6] & 0x0f) | 0x40;
	b[8] = (b[8] & 0x3f) | 0x80;
	xasprintf(&out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
	    "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5],
	    b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	return (out);
}

/* A Codex hook that only does anything inside an amux card pane. */
static char *
todo_codex_hook_command(const char *state)
{
	char	*command;

	xasprintf(&command,
	    "[ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ] && "
	    "\"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" @ai_state %s "
	    ">/dev/null 2>&1; cat >/dev/null 2>&1; :", state);
	return (command);
}

static char *
todo_codex_name_command(const char *name_todo)
{
	char	*command;

	xasprintf(&command,
	    "if [ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ] && "
	    "[ -n \"${AMUX_TODO_ID-}\" ]; then "
	    "'%s' name-todo \"$AMUX_TODO_ID\" codex || true; "
	    "else cat >/dev/null 2>&1; fi; :", name_todo);
	return (command);
}

/*
 * Each prompt records the conversation it is in, so one that /new or
 * /resume starts in Codex is kept too, and puts its id on the window.
 */
static char *
todo_codex_conversation_command(const char *amux_todo)
{
	char	*command;

	xasprintf(&command,
	    "if [ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ] && "
	    "[ \"${AMUX_CARD_AGENT-}\" = codex ]; then "
	    "input=$(cat); "
	    "printf '%%s\\n' \"$input\" | '%s' conversation-title "
	    "\"$AMUX_CARD_PROJECT\" \"$AMUX_CARD_KIND\" "
	    "\"$AMUX_CARD_NUMBER\" codex >/dev/null 2>&1; "
	    "new=$(printf '%%s\\n' \"$input\" | sed -n "
	    "'s/.*\"session_id\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "if [ -n \"$new\" ]; then \"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" "
	    "@conversation \"$new\" >/dev/null 2>&1; fi; "
	    "else cat >/dev/null 2>&1; fi; :", amux_todo);
	return (command);
}

/* Whether a Codex event already holds the hook for marker. */
static int
todo_codex_hook_found(struct json_node *event, const char *marker)
{
	struct json_node	*group, *hooks, *hook;
	const char		*command;

	for (group = json_array_first(event); group != NULL;
	    group = json_array_next(group)) {
		if (json_find_array(group, "hooks", &hooks, NULL) != 0)
			continue;
		for (hook = json_array_first(hooks); hook != NULL;
		    hook = json_array_next(hook)) {
			if (json_find_string(hook, "command", &command,
			    NULL) == 0 && strstr(command, marker) != NULL)
				return (1);
		}
	}
	return (0);
}

static void
todo_codex_hook_add(struct json_node *event, const char *command)
{
	struct json_node	*group, *hooks, *hook;

	group = json_add_object(event, NULL);
	hooks = json_add_array(group, "hooks");
	hook = json_add_object(hooks, NULL);
	json_add_string(hook, "type", "command");
	json_add_string(hook, "command", command);
}

/*
 * Add amux's hooks to ~/.codex/hooks.json, keeping the user's own. A file
 * that cannot be read as JSON is left alone and reported.
 */
static void
todo_codex_hooks(struct client *c)
{
	static const struct {
		const char	*event;
		const char	*state;
	} events[] = {
		{ "UserPromptSubmit", "working" },
		{ "PermissionRequest", "waiting" },
		{ "Stop", "replied" }
	};
	const char		*home = find_home();
	struct json_node	*root, *hooks, *event;
	char			*dir, *path, *input, *output, *name_todo = NULL;
	char			*command;
	u_int			 i;
	int			 changed = 0;

	if (home == NULL)
		return;
	xasprintf(&dir, "%s/.codex", home);
	xasprintf(&path, "%s/hooks.json", dir);
	input = todo_read_file(path);
	if (input == NULL) {
		if (access(path, F_OK) == 0)
			goto unreadable;
		todo_make_dir(dir);
		root = json_parse("{\"hooks\":{}}", NULL);
	} else {
		root = json_parse(input, NULL);
		free(input);
		if (root == NULL)
			goto unreadable;
	}
	if (json_find_object(root, "hooks", &hooks, NULL) != 0) {
		if (json_find(root, "hooks") != NULL)
			goto unreadable_root;
		hooks = json_add_object(root, "hooks");
	}
	for (i = 0; i < nitems(events); i++) {
		event = json_find(hooks, events[i].event);
		if (event == NULL)
			event = json_add_array(hooks, events[i].event);
		else if (json_get_array(event, &event) != 0)
			goto unreadable_root;
		if (todo_codex_hook_found(event, "@ai_state"))
			continue;
		command = todo_codex_hook_command(events[i].state);
		todo_codex_hook_add(event, command);
		free(command);
		changed = 1;
	}
	if ((name_todo = todo_helper_path("amux-todo")) == NULL)
		name_todo = xstrdup("amux-todo");
	event = json_find(hooks, "UserPromptSubmit");
	if (!todo_codex_hook_found(event, "name-todo")) {
		command = todo_codex_name_command(name_todo);
		todo_codex_hook_add(event, command);
		free(command);
		changed = 1;
	}
	if (!todo_codex_hook_found(event, "conversation-title")) {
		command = todo_codex_conversation_command(name_todo);
		todo_codex_hook_add(event, command);
		free(command);
		changed = 1;
	}
	if (changed) {
		output = json_to_string(root);
		if (todo_write_file(path, output) != 0)
			log_debug("could not write %s", path);
		free(output);
	}
	json_destroy_node(root);
	goto out;

unreadable_root:
	json_destroy_node(root);
unreadable:
	if (c != NULL) {
		status_message_set(c, -1, 1, 0, 0,
		    "codex hooks not readable: %s", path);
	}
out:
	free(name_todo);
	free(path);
	free(dir);
}

static int
todo_write_if_changed(const char *path, const char *data)
{
	char	*old;
	int	 error = 0;

	old = todo_read_file(path);
	if (old == NULL || strcmp(old, data) != 0) {
		if (todo_write_file(path, data) != 0) {
			log_debug("could not write %s", path);
			error = -1;
		}
	}
	free(old);
	return (error);
}

/* The SessionStart output that tells agy which card the conversation is for. */
static char *
todo_agy_session_start(const char *context)
{
	struct json_node	*root, *steps, *step, *message;
	char			*out;

	root = json_parse("{}", NULL);
	steps = json_add_array(root, "injectSteps");
	step = json_add_object(steps, NULL);
	message = json_add_object(step, "systemMessage");
	json_add_string(message, "systemMessage", context);
	out = json_to_string(root);
	json_destroy_node(root);
	return (out);
}

static void
todo_agy_hook_add(struct json_node *parent)
{
	struct json_node	*amux, *events, *hook;

	amux = json_add_object(parent, "amux");
	events = json_add_array(amux, "SessionStart");
	hook = json_add_object(events, NULL);
	json_add_string(hook, "type", "command");
	/* Read agy's payload, so agy does not fail writing to a hook that
	 * has already exited. */
	json_add_string(hook, "command",
	    "cat >/dev/null 2>&1; if [ -n \"${AMUX_AGY_SESSION_START-}\" ]; "
	    "then printf '%s\\n' \"$AMUX_AGY_SESSION_START\"; "
	    "else printf '{}\\n'; fi");
	json_set_number(hook, "timeout", 10);
}

/*
 * Add amux's SessionStart hook to ~/.gemini/config/hooks.json, keeping the
 * user's own. A file that cannot be read as JSON is left alone and reported.
 */
static void
todo_agy_hooks(struct client *c)
{
	const char		*home = find_home();
	struct json_node	*root, *object, *existing, *wanted;
	char			*dir, *path, *input, *output;
	char			*before, *after;
	int			 changed = 1;

	if (home == NULL)
		return;
	xasprintf(&dir, "%s/.gemini/config", home);
	xasprintf(&path, "%s/hooks.json", dir);
	input = todo_read_file(path);
	if (input == NULL) {
		if (access(path, F_OK) == 0)
			goto unreadable;
		todo_make_dir(dir);
		root = json_parse("{}", NULL);
	} else {
		root = json_parse_extended(input, NULL);
		free(input);
		if (root == NULL)
			goto unreadable;
	}
	if (json_get_object(root, &object) != 0)
		goto unreadable_root;
	existing = json_find(object, "amux");
	if (existing != NULL) {
		if (json_get_object(existing, &existing) != 0)
			goto unreadable_root;
		wanted = json_parse("{}", NULL);
		todo_agy_hook_add(wanted);
		before = json_to_string(existing);
		after = json_to_string(wanted);
		changed = (strcmp(before, after) != 0);
		free(before);
		free(after);
		json_destroy_node(wanted);
	}
	if (changed) {
		if (existing != NULL)
			json_remove(existing);
		todo_agy_hook_add(object);
		output = json_to_string_pretty(object);
		if (todo_write_if_changed(path, output) != 0)
			log_debug("could not write %s", path);
		free(output);
	}
	json_destroy_node(root);
	goto out;

unreadable_root:
	json_destroy_node(root);
unreadable:
	if (c != NULL) {
		status_message_set(c, -1, 1, 0, 0,
		    "agy hooks not readable: %s", path);
	}
out:
	free(path);
	free(dir);
}

/* The Pi extension text that reports the agent's state as OSC 7501 and asks
 * Pi's own model to name a TODO made with A. */
static char *
todo_pi_extension_text(void)
{
	char	*bin, *escaped, *extension;

	if ((bin = todo_helper_path("amux-todo")) == NULL)
		bin = xstrdup("amux-todo");
	escaped = todo_json_escape(bin);
	free(bin);
	xasprintf(&extension,
	    "import { spawn } from \"node:child_process\";\n"
	    "\n"
	    "function report(state) {\n"
	    "\tprocess.stdout.write(`\\x1b]7501;state=${state}:app=pi"
	    "\\x1b\\\\`);\n"
	    "}\n"
	    "\n"
	    "function recordConversation(event, ctx) {\n"
	    "\tif (process.env.AMUX_CARD_AGENT !== \"pi\") return;\n"
	    "\tconst id = ctx?.sessionManager?.getSessionId();\n"
	    "\tif (!id) return;\n"
	    "\tconst command = spawn(\"%s\", [\"conversation-title\",\n"
	    "\t\tprocess.env.AMUX_CARD_PROJECT, process.env.AMUX_CARD_KIND,\n"
	    "\t\tprocess.env.AMUX_CARD_NUMBER, \"pi\"]);\n"
	    "\tcommand.on(\"error\", () => {});\n"
	    "\tcommand.stdin.end(JSON.stringify({ session_id: id, "
	    "prompt: event.prompt }));\n"
	    "\tconst amux = process.env.AMUX_BIN;\n"
	    "\tconst pane = process.env.AMUX_PANE;\n"
	    "\tif (!amux || !pane) return;\n"
	    "\tconst set = spawn(amux, [\"set\", \"-w\", \"-t\", pane,\n"
	    "\t\t\"@conversation\", id]);\n"
	    "\tset.on(\"error\", () => {});\n"
	    "\tset.stdin.end();\n"
	    "}\n"
	    "\n"
	    "async function nameTodo(id, text, ctx) {\n"
	    "\ttry {\n"
	    "\t\tconst result = await ctx.modelRegistry.streamSimple(ctx.model, {\n"
	    "\t\t\tsystemPrompt: \"Write one short title, at most 30 "
	    "characters, that names the task a user asked a coding agent to "
	    "do. Write it in the language of the request. Reply with the "
	    "title only.\",\n"
	    "\t\t\tmessages: [{ role: \"user\", content: [{ type: "
	    "\"text\", text: typeof text === \"string\" ? text : "
	    "\"\" }], timestamp: Date.now() }],\n"
	    "\t\t}, { sessionId: ctx.sessionManager?.getSessionId(), "
	    "signal: AbortSignal.timeout(60000) }).result();\n"
	    "\t\tif (result?.stopReason !== \"stop\") return;\n"
	    "\t\tconst title = (result?.content ?? [])\n"
	    "\t\t\t.filter((part) => part?.type === \"text\")\n"
	    "\t\t\t.map((part) => part.text).join(\"\");\n"
	    "\t\tif (!title) return;\n"
	    "\t\tconst command = spawn(\"%s\", [\"name-todo\", id, "
	    "\"pi\"]);\n"
	    "\t\tcommand.on(\"error\", () => {});\n"
	    "\t\tcommand.stdin.end(JSON.stringify({ title }));\n"
	    "\t} catch {\n"
	    "\t\t// Keep the placeholder name when the model cannot answer.\n"
	    "\t}\n"
	    "}\n"
	    "\n"
	    "export default function (pi) {\n"
	    "\tlet running = false;\n"
	    "\tlet named = false;\n"
	    "\tpi.on(\"before_agent_start\", (event, ctx) => {\n"
	    "\t\tif (event?.messageType === \"user\")\n"
	    "\t\t\trecordConversation(event, ctx);\n"
	    "\t\tconst id = process.env.AMUX_NAME_TODO;\n"
	    "\t\tif (named || event?.messageType !== \"user\" || !id || "
	    "!ctx?.model) return;\n"
	    "\t\tnamed = true;\n"
	    "\t\tvoid nameTodo(id, event.prompt, ctx);\n"
	    "\t});\n"
	    "\tpi.on(\"agent_start\", async () => {\n"
	    "\t\trunning = true;\n"
	    "\t\treport(\"working\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_start\", async () => {\n"
	    "\t\treport(\"blocked\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_end\", async () => {\n"
	    "\t\treport(running ? \"working\" : \"done\");\n"
	    "\t});\n"
	    "\tpi.on(\"agent_settled\", async () => {\n"
	    "\t\trunning = false;\n"
	    "\t\treport(\"done\");\n"
	    "\t});\n"
	    "}\n", escaped, escaped);
	free(escaped);
	return (extension);
}

/* The Pi extension written on another machine: it only reports the state,
 * so it does not reach the amux-todo there. */
static char *
todo_pi_remote_extension_text(void)
{
	return (xstrdup(
	    "function report(state) {\n"
	    "\tprocess.stdout.write(`\\x1b]7501;state=${state}:app=pi"
	    "\\x1b\\\\`);\n"
	    "}\n"
	    "\n"
	    "export default function (pi) {\n"
	    "\tlet running = false;\n"
	    "\tpi.on(\"agent_start\", async () => {\n"
	    "\t\trunning = true;\n"
	    "\t\treport(\"working\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_start\", async () => {\n"
	    "\t\treport(\"blocked\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_end\", async () => {\n"
	    "\t\treport(running ? \"working\" : \"done\");\n"
	    "\t});\n"
	    "\tpi.on(\"agent_settled\", async () => {\n"
	    "\t\trunning = false;\n"
	    "\t\treport(\"done\");\n"
	    "\t});\n"
	    "}\n"));
}

/* Write the Pi extension next to amux, and return its path. */
static char *
todo_pi_extension(void)
{
	const char *home = find_home();
	char	*dir, *path, *extension;

	if (home == NULL)
		return (NULL);
	if ((extension = todo_pi_extension_text()) == NULL)
		return (NULL);
	xasprintf(&dir, "%s/.local/state/amux", home);
	todo_make_dir(dir);
	xasprintf(&path, "%s/pi-extension.ts", dir);
	free(dir);
	(void)todo_write_if_changed(path, extension);
	free(extension);
	return (path);
}

/* The dsh-tui plugin, given as a --patch overlay, that records each
 * conversation with amux-todo and hands it the title dsh-tui's own model made
 * for the first message. */
static char *
todo_dsh_tui_patch(void)
{
	const char *home = find_home();
	char	*dir, *plugin, *patch, *bin, *escaped, *contents;

	if (home == NULL)
		return (NULL);
	xasprintf(&dir, "%s/.local/state/amux", home);
	todo_make_dir(dir);
	xasprintf(&plugin, "%s/dsh-plugin.mjs", dir);
	xasprintf(&patch, "%s/dsh-patch.yml", dir);
	free(dir);
	if ((bin = todo_helper_path("amux-todo")) == NULL)
		bin = xstrdup("amux-todo");
	escaped = todo_json_escape(bin);
	free(bin);
	xasprintf(&contents,
	    "import { spawn } from \"node:child_process\";\n"
	    "\n"
	    "export const name = \"amux-card-conversation\";\n"
	    "\n"
	    "export function apply(ctx) {\n"
	    "\tlet first;\n"
	    "\tlet seen = false;\n"
	    "\tlet named = false;\n"
	    "\tconst same = (a, b) =>\n"
	    "\t\t(a?.id == null || b?.id == null) ? a === b : a.id === b.id;\n"
	    "\tconst text = (content) => {\n"
	    "\t\tif (typeof content === \"string\") return content;\n"
	    "\t\tif (!Array.isArray(content)) return \"\";\n"
	    "\t\treturn content.filter((part) => part?.type === \"text\")\n"
	    "\t\t\t.map((part) => part.text).join(\"\");\n"
	    "\t};\n"
	    "\tconst record = (session, content) => {\n"
	    "\t\tif (process.env.AMUX_CARD_AGENT !== \"dsh-tui\" ||\n"
	    "\t\t    session?.id == null) return;\n"
	    "\t\tconst id = String(session.id);\n"
	    "\t\tconst command = spawn(\"%s\", [\"conversation-title\",\n"
	    "\t\t\tprocess.env.AMUX_CARD_PROJECT, process.env.AMUX_CARD_KIND,\n"
	    "\t\t\tprocess.env.AMUX_CARD_NUMBER, \"dsh-tui\"]);\n"
	    "\t\tcommand.on(\"error\", () => {});\n"
	    "\t\tcommand.stdin.end(JSON.stringify({ session_id: id,\n"
	    "\t\t\tprompt: text(content) }));\n"
	    "\t\tconst amux = process.env.AMUX_BIN;\n"
	    "\t\tconst pane = process.env.AMUX_PANE;\n"
	    "\t\tif (!amux || !pane) return;\n"
	    "\t\tconst set = spawn(amux, [\"set\", \"-w\", \"-t\", pane,\n"
	    "\t\t\t\"@conversation\", id]);\n"
	    "\t\tset.on(\"error\", () => {});\n"
	    "\t\tset.stdin.end();\n"
	    "\t};\n"
	    "\tctx.on(\"session/event\", (session, event) => {\n"
	    "\t\tif (event?.type === \"user/message\" &&\n"
	    "\t\t    event.data?.source?.kind === \"user\")\n"
	    "\t\t\trecord(session, event.data.content);\n"
	    "\t\tif (named) return;\n"
	    "\t\tif (event?.type === \"user/message\") {\n"
	    "\t\t\tif (!seen && event.data?.source?.kind === \"user\") {\n"
	    "\t\t\t\tseen = true;\n"
	    "\t\t\t\tfirst = session;\n"
	    "\t\t\t}\n"
	    "\t\t\treturn;\n"
	    "\t\t}\n"
	    "\t\tif (event?.type !== \"session/title\" || !seen) return;\n"
	    "\t\tif (!same(session, first)) return;\n"
	    "\t\tif (event.data?.source?.kind !== \"provider\") return;\n"
	    "\t\tconst id = process.env.AMUX_NAME_TODO;\n"
	    "\t\tif (!id) return;\n"
	    "\t\tnamed = true;\n"
	    "\t\tconst command = spawn(\"%s\", [\"name-todo\", id, "
	    "\"dsh-tui\"]);\n"
	    "\t\tcommand.on(\"error\", () => {});\n"
	    "\t\tcommand.stdin.end(JSON.stringify({ title: "
	    "event.data.title }));\n"
	    "\t});\n"
	    "}\n", escaped, escaped);
	free(escaped);
	if (todo_write_if_changed(plugin, contents) != 0) {
		free(contents);
		free(plugin);
		free(patch);
		return (NULL);
	}
	free(contents);
	escaped = todo_json_escape(plugin);
	free(plugin);
	xasprintf(&contents,
	    "- insert:\n"
	    "    - id: amux-card-conversation\n"
	    "      name: \"%s\"\n", escaped);
	free(escaped);
	if (todo_write_if_changed(patch, contents) != 0) {
		free(contents);
		free(patch);
		return (NULL);
	}
	free(contents);
	return (patch);
}

/* The dsh-tui patch that opens DSH for a conversation DSH kept. */
static char *
todo_dsh_tui_backend_patch(void)
{
	const char	*home = find_home();
	char		*dir, *path;

	if (home == NULL)
		return (NULL);
	xasprintf(&dir, "%s/.local/state/amux", home);
	todo_make_dir(dir);
	xasprintf(&path, "%s/dsh-backend.yml", dir);
	free(dir);
	if (todo_write_if_changed(path,
	    "- id: dsh-tui\n"
	    "  config:\n"
	    "    backend: \"dsh\"\n") != 0) {
		free(path);
		return (NULL);
	}
	return (path);
}

/*
 * Whether DSH keeps the conversation with this id: it is a directory under
 * <dsh home>/sessions/<workspace>.
 */
static int
todo_dsh_tui_keeps(const char *id)
{
	struct environ_entry	*value;
	const char		*home;
	struct dirent		*de;
	DIR			*dirp;
	struct stat		 sb;
	char			*base, *dir, *path;
	int			 keeps = 0;

	if ((value = environ_find(global_environ, "DSH_HOME")) != NULL &&
	    value->value != NULL && *value->value != '\0')
		base = xstrdup(value->value);
	else if ((home = find_home()) != NULL)
		xasprintf(&base, "%s/.dsh", home);
	else
		return (0);

	xasprintf(&dir, "%s/sessions", base);
	if ((dirp = opendir(dir)) != NULL) {
		while (!keeps && (de = readdir(dirp)) != NULL) {
			if (strcmp(de->d_name, ".") == 0 ||
			    strcmp(de->d_name, "..") == 0)
				continue;
			xasprintf(&path, "%s/%s/%s", dir, de->d_name, id);
			keeps = stat(path, &sb) == 0 && S_ISDIR(sb.st_mode);
			free(path);
		}
		closedir(dirp);
	}
	free(dir);
	free(base);
	return (keeps);
}

/*
 * A HOME for one dsh-tui conversation on the given route. dsh-tui reads the
 * model its own ~/.dsh-tui/model.json names and takes it over the config, so
 * the conversation gets a HOME with everything from the real home linked in
 * but that one file, which the route patch replaces. Returns the HOME, or NULL
 * if it cannot be made.
 */
static char *
todo_dsh_tui_home(const char *provider, const char *model, char **routep)
{
	const char	*home;
	struct dirent	*de;
	DIR		*dir = NULL;
	struct stat	 sb;
	char		*key = NULL, *parent = NULL, *base = NULL;
	char		*overlay = NULL, *realdsh = NULL, *overdsh = NULL;
	char		*src = NULL, *dst = NULL;
	char		*route = NULL, *contents = NULL, *result = NULL;
	char		*escaped_provider, *escaped_model, *cp;

	*routep = NULL;
	if ((home = find_home()) == NULL)
		return (NULL);

	/* One HOME per route, shared by every conversation on it. */
	xasprintf(&key, "%s__%s", provider, model);
	for (cp = key; *cp != '\0'; cp++) {
		if ((*cp >= 'A' && *cp <= 'Z') ||
		    (*cp >= 'a' && *cp <= 'z') ||
		    (*cp >= '0' && *cp <= '9') ||
		    *cp == '.' || *cp == '_' || *cp == '-')
			continue;
		*cp = '_';
	}
	xasprintf(&parent, "%s/.local/state/amux/dsh-tui", home);
	todo_make_dir(parent);
	xasprintf(&base, "%s/%s", parent, key);
	if (mkdir(base, 0700) != 0 && errno != EEXIST)
		goto out;
	xasprintf(&overlay, "%s/home", base);
	if (mkdir(overlay, 0700) != 0 && errno != EEXIST)
		goto out;

	if ((dir = opendir(home)) == NULL)
		goto out;
	while ((de = readdir(dir)) != NULL) {
		if (strcmp(de->d_name, ".") == 0 ||
		    strcmp(de->d_name, "..") == 0 ||
		    strcmp(de->d_name, ".dsh-tui") == 0)
			continue;
		xasprintf(&src, "%s/%s", home, de->d_name);
		xasprintf(&dst, "%s/%s", overlay, de->d_name);
		if (lstat(dst, &sb) != 0 && symlink(src, dst) != 0 &&
		    errno != EEXIST)
			goto out;
		free(src);
		free(dst);
		src = dst = NULL;
	}
	closedir(dir);
	dir = NULL;

	xasprintf(&overdsh, "%s/.dsh-tui", overlay);
	if (mkdir(overdsh, 0700) != 0 && errno != EEXIST)
		goto out;
	xasprintf(&realdsh, "%s/.dsh-tui", home);
	if ((dir = opendir(realdsh)) != NULL) {
		while ((de = readdir(dir)) != NULL) {
			if (strcmp(de->d_name, ".") == 0 ||
			    strcmp(de->d_name, "..") == 0 ||
			    strcmp(de->d_name, "model.json") == 0)
				continue;
			xasprintf(&src, "%s/%s", realdsh, de->d_name);
			xasprintf(&dst, "%s/%s", overdsh, de->d_name);
			if (lstat(dst, &sb) != 0 && symlink(src, dst) != 0 &&
			    errno != EEXIST)
				goto out;
			free(src);
			free(dst);
			src = dst = NULL;
		}
		closedir(dir);
		dir = NULL;
	}
	/*
	 * A directory, not a file, so no /model in another conversation on
	 * this HOME can put a model there before dsh-tui reads it.
	 */
	xasprintf(&dst, "%s/model.json", overdsh);
	if (lstat(dst, &sb) == 0) {
		if (!S_ISDIR(sb.st_mode) && unlink(dst) != 0)
			goto out;
	} else if (errno != ENOENT)
		goto out;
	if (mkdir(dst, 0700) != 0 && errno != EEXIST)
		goto out;
	free(dst);
	dst = NULL;

	xasprintf(&route, "%s/route.yml", base);
	escaped_provider = todo_json_escape(provider);
	escaped_model = todo_json_escape(model);
	xasprintf(&contents,
	    "- id: dsh-tui\n"
	    "  config:\n"
	    "    provider: \"%s\"\n"
	    "    model: \"%s\"\n"
	    "    backend: \"dsh\"\n", escaped_provider, escaped_model);
	free(escaped_provider);
	free(escaped_model);
	if (todo_write_if_changed(route, contents) != 0)
		goto out;

	*routep = route;
	route = NULL;
	result = overlay;
	overlay = NULL;
out:
	if (dir != NULL)
		closedir(dir);
	free(key);
	free(parent);
	free(base);
	free(overlay);
	free(realdsh);
	free(overdsh);
	free(src);
	free(dst);
	free(route);
	free(contents);
	return (result);
}

/* Give the client's keys to a card's window, and show it. */
void
todo_enter(struct client *c, struct winlink *wl)
{
	struct session	*s = c->session;

	if (session_set_current(s, wl) == 0)
		server_redraw_session(s);
	s->curw->window->latest = c;
	recalculate_sizes();
	c->flags &= ~CLIENT_TODO_FULL;
	c->flags |= (CLIENT_TODO_WINDOW|CLIENT_REDRAWSTATUS);
	c->todo_window = wl->window->id;
}

/* Link a window into a session, or the winlink it already has there. */
struct winlink *
todo_link_window(struct session *s, struct winlink *srcwl)
{
	struct winlink	*wl;
	char		*cause = NULL;

	if ((wl = winlink_find_by_window(&s->windows,
	    srcwl->window)) != NULL)
		return (wl);
	if (server_link_window(srcwl->session, srcwl, s, -1, 0, 0,
	    &cause) != 0) {
		free(cause);
		return (NULL);
	}
	return (winlink_find_by_window(&s->windows, srcwl->window));
}

/* Enter a card's window from the board, linking it first if it is elsewhere. */
void
todo_enter_card(struct client *c, struct session *sp, struct winlink *wl)
{
	struct winlink	*link;

	if (c == NULL || c->session == NULL || wl == NULL)
		return;
	if (sp == c->session)
		link = wl;
	else if ((link = todo_link_window(c->session, wl)) == NULL)
		return;
	todo_enter(c, link);
}

/* Escape a string as the inside of a TOML basic string. */
static char *
todo_toml_escape(const char *s)
{
	struct evbuffer	*buffer;
	char		*out;
	u_char		 c;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	for (; *s != '\0'; s++) {
		c = (u_char)*s;
		switch (c) {
		case '"':
			evbuffer_add(buffer, "\\\"", 2);
			break;
		case '\\':
			evbuffer_add(buffer, "\\\\", 2);
			break;
		case '\b':
			evbuffer_add(buffer, "\\b", 2);
			break;
		case '\f':
			evbuffer_add(buffer, "\\f", 2);
			break;
		case '\n':
			evbuffer_add(buffer, "\\n", 2);
			break;
		case '\r':
			evbuffer_add(buffer, "\\r", 2);
			break;
		case '\t':
			evbuffer_add(buffer, "\\t", 2);
			break;
		default:
			if (c < 0x20 || c == 0x7f)
				evbuffer_add_printf(buffer, "\\u%04x", c);
			else
				evbuffer_add(buffer, s, 1);
			break;
		}
	}
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/*
 * Tell an agent which Issue, PR or TODO its conversation is for, and in which
 * folder to work. NULL when the project or the card is not known yet.
 */
static char *
todo_card_context(struct session *s, struct todo_card *card)
{
	struct todo_project	*p;
	struct github_card	 gc;
	const char		*repo, *title;
	char			*dir, *out;
	int64_t			 project_id;
	u_int			 column;
	int			 found = 0;

	if (!todo_project_id(s, &project_id))
		return (NULL);
	if ((p = todo_find_project(project_id)) == NULL || p->dir == NULL)
		return (NULL);
	if (p->ssh_host != NULL)
		dir = xstrdup(p->ssh_dir);
	else
		dir = todo_short_dir(p->dir);
	out = NULL;
	if (card->kind == TODO_CARD_TODO) {
		title = todo_todo_title(project_id, card->id);
		if (title != NULL) {
			xasprintf(&out, tr(MSG_AGENT_CONTEXT_TODO),
			    todo_display_title(title), dir);
		}
	} else if ((repo = github_repo(project_id)) != NULL) {
		if (card->kind == TODO_CARD_PR) {
			found = github_card_find(project_id, 1, card->id,
			    &gc);
		} else {
			found = todo_api_github_find(s, 0, card->id, &gc,
			    &column);
		}
		if (found && gc.title != NULL) {
			if (card->kind == TODO_CARD_PR) {
				xasprintf(&out, tr(MSG_AGENT_CONTEXT_PR), repo,
				    (long long)card->id, gc.title, repo,
				    (long long)card->id, dir,
				    (long long)card->id, repo);
			} else {
				xasprintf(&out, tr(MSG_AGENT_CONTEXT_ISSUE), repo,
				    (long long)card->id, gc.title, repo,
				    (long long)card->id, dir,
				    (long long)card->id, repo);
			}
		}
	}
	free(dir);
	return (out);
}

/*
 * The -c developer_instructions value for Codex: the card's text after the
 * one already in ~/.codex/config.toml, which -c would otherwise replace. Only
 * a one-line basic string there is kept.
 */
static void
todo_codex_option(char **option, const char *escaped)
{
	const char	*home = find_home();
	char		*path, *input = NULL, *line, *next, *cp, *end;
	char		*kept = NULL;

	if (home != NULL) {
		xasprintf(&path, "%s/.codex/config.toml", home);
		input = todo_read_file(path);
		free(path);
	}
	for (next = input; next != NULL && kept == NULL;) {
		line = strsep(&next, "\n");
		if (*line == '[')
			break;
		if (strncmp(line, "developer_instructions", 22) != 0)
			continue;
		cp = strchr(line, '"');
		end = strrchr(line, '"');
		if (cp != NULL && end != NULL && end > cp)
			kept = xstrndup(cp + 1, end - cp - 1);
	}
	free(input);
	if (kept != NULL && *kept != '\0') {
		xasprintf(option, "developer_instructions=\"%s\\n\\n%s\"",
		    kept, escaped);
	} else
		xasprintf(option, "developer_instructions=\"%s\"", escaped);
	free(kept);
}

enum todo_shell_form {
	TODO_SHELL_DIRECT,
	TODO_SHELL_POSIX,
	TODO_SHELL_FISH,
};

static const struct {
	const char		*name;
	enum todo_shell_form	 form;
} todo_shell_forms[] = {
	{ "ash", TODO_SHELL_POSIX },
	{ "bash", TODO_SHELL_POSIX },
	{ "dash", TODO_SHELL_POSIX },
	{ "fish", TODO_SHELL_FISH },
	{ "ksh", TODO_SHELL_POSIX },
	{ "ksh93", TODO_SHELL_POSIX },
	{ "mksh", TODO_SHELL_POSIX },
	{ "sh", TODO_SHELL_POSIX },
	{ "yash", TODO_SHELL_POSIX },
	{ "zsh", TODO_SHELL_POSIX },
};

/*
 * Start an agent under the login shell, so startup files edited after the
 * server started are read. The arguments stay separate so that spaces,
 * quotes and newlines in a prompt reach the agent unchanged.
 */
static void
todo_login_shell_argv(const char *shell, u_int *argc, char ***argv)
{
	const char		*base;
	enum todo_shell_form	 form = TODO_SHELL_DIRECT;
	char			**wrapped;
	u_int			 i, n = 0, prefix;

	base = strrchr(shell, '/');
	base = base != NULL ? base + 1 : shell;
	for (i = 0; i < nitems(todo_shell_forms); i++) {
		if (strcmp(base, todo_shell_forms[i].name) == 0) {
			form = todo_shell_forms[i].form;
			break;
		}
	}
	if (form == TODO_SHELL_DIRECT)
		return;
	prefix = form == TODO_SHELL_FISH ? 3 : 4;
	wrapped = xcalloc(prefix + *argc + 1, sizeof *wrapped);
	wrapped[n++] = xstrdup(shell);
	wrapped[n++] = xstrdup("-lic");
	if (form == TODO_SHELL_FISH)
		wrapped[n++] = xstrdup("exec $argv");
	else {
		wrapped[n++] = xstrdup("exec \"$@\"");
		wrapped[n++] = xstrdup(base);
	}
	for (i = 0; i < *argc; i++)
		wrapped[n++] = (*argv)[i];
	free(*argv);
	*argv = wrapped;
	*argc = n;
}

/*
 * Quote one string so the remote login shell (a POSIX shell or fish) and the
 * sh that runs the script read it back unchanged. Runs of ordinary characters
 * stay inside single quotes; ' and \ go outside as \' and \\, which fish
 * reads the same way.
 */
static char *
todo_ssh_quote(const char *s)
{
	struct evbuffer	*buffer;
	char		*out;
	size_t		 i, start, len = strlen(s);

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	if (len == 0)
		evbuffer_add(buffer, "''", 2);
	for (i = 0; i < len; ) {
		if (s[i] == '\'') {
			evbuffer_add(buffer, "\\'", 2);
			i++;
		} else if (s[i] == '\\') {
			evbuffer_add(buffer, "\\\\", 2);
			i++;
		} else {
			for (start = i; i < len && s[i] != '\'' &&
			    s[i] != '\\'; i++)
				;
			evbuffer_add(buffer, "'", 1);
			evbuffer_add(buffer, s + start, i - start);
			evbuffer_add(buffer, "'", 1);
		}
	}
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/* The remote login shell wrapper, mirroring todo_login_shell_argv. */
static void
todo_ssh_shell_case(struct evbuffer *script)
{
	struct evbuffer	*posix;
	const char	*fish = NULL;
	u_int		 i, nposix = 0;

	posix = evbuffer_new();
	if (posix == NULL)
		fatalx("out of memory");
	for (i = 0; i < nitems(todo_shell_forms); i++) {
		if (todo_shell_forms[i].form == TODO_SHELL_FISH) {
			fish = todo_shell_forms[i].name;
			continue;
		}
		if (todo_shell_forms[i].form != TODO_SHELL_POSIX)
			continue;
		evbuffer_add_printf(posix, "%s%s", nposix == 0 ? "" : "|",
		    todo_shell_forms[i].name);
		nposix++;
	}
	evbuffer_add_printf(script, "case ${SHELL##*/} in ");
	if (fish != NULL)
		evbuffer_add_printf(script, "%s) exec \"$SHELL\" -lic "
		    "'exec $argv' \"$@\";; ", fish);
	evbuffer_add_printf(script, "%.*s) exec \"$SHELL\" -lic "
	    "'exec \"$@\"' \"${SHELL##*/}\" \"$@\";; *) exec \"$@\";; "
	    "esac", (int)EVBUFFER_LENGTH(posix), EVBUFFER_DATA(posix));
	evbuffer_free(posix);
}

/*
 * The script ssh runs on the other machine: go to the folder, carry the
 * environment the window would have had, and run the agent there under its
 * login shell, or a plain shell. Nothing runs on this machine.
 */
static char *
todo_ssh_command(const char *dir, struct environ *env, char **argv, u_int argc,
    int shell)
{
	struct evbuffer		*script, *buffer;
	struct environ_entry	*entry;
	const char		*cd_dir;
	char			*quoted, *out;
	u_int			 i;

	script = evbuffer_new();
	buffer = evbuffer_new();
	if (script == NULL || buffer == NULL)
		fatalx("out of memory");

	/* ssh starts in the remote home, so "~/x" is relative to it. */
	if (dir != NULL && strncmp(dir, "~/", 2) == 0)
		cd_dir = dir + 2;
	else if (dir != NULL && strcmp(dir, "~") != 0)
		cd_dir = dir;
	else
		cd_dir = NULL;
	if (cd_dir != NULL && *cd_dir != '\0') {
		/*
		 * A relative folder must be read as one under the home there,
		 * not as an option of cd nor through that machine's CDPATH.
		 */
		quoted = todo_ssh_quote(cd_dir);
		evbuffer_add_printf(script, "cd %s%s || exit 1\n",
		    *cd_dir == '/' ? "" : "./", quoted);
		free(quoted);
	}

	/* sc.environ does not cross ssh, so it is set again there. */
	for (entry = environ_first(env); entry != NULL;
	    entry = environ_next(entry)) {
		if (strcmp(entry->name, "AMUX_BIN") == 0)
			continue;
		quoted = todo_ssh_quote(entry->value == NULL ? "" :
		    entry->value);
		evbuffer_add_printf(script, "export %s=%s\n", entry->name,
		    quoted);
		free(quoted);
	}

	if (shell)
		evbuffer_add_printf(script, "exec \"${SHELL:-/bin/sh}\" -l\n");
	else {
		/* A hook has no controlling terminal, so it reports to the
		 * pty this script runs on. */
		evbuffer_add_printf(script,
		    "AMUX_TTY=$(tty) && export AMUX_TTY\n");
		evbuffer_add_printf(script, "set --");
		for (i = 0; i < argc; i++) {
			quoted = todo_ssh_quote(argv[i]);
			evbuffer_add_printf(script, " %s", quoted);
			free(quoted);
		}
		evbuffer_add_printf(script, "\n");
		todo_ssh_shell_case(script);
		evbuffer_add_printf(script, "\n");
	}

	out = xmemdup(EVBUFFER_DATA(script), EVBUFFER_LENGTH(script));
	quoted = todo_ssh_quote(out);
	free(out);
	evbuffer_add_printf(buffer, "sh -c %s", quoted);
	free(quoted);
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	evbuffer_free(script);
	return (out);
}

static void
todo_argv_add(char ***argv, u_int *argc, char *arg)
{
	*argv = xreallocarray(*argv, *argc + 2, sizeof **argv);
	(*argv)[(*argc)++] = arg;
	(*argv)[*argc] = NULL;
}

/* Add the model and effort the agent takes, in the way the registry says. */
static void
todo_agent_options(char ***argv, u_int *argc, enum todo_agent agent,
    const char *model, const char *effort)
{
	const struct todo_agent_info	*info = &todo_agents[agent];
	char				*value;

	if (model != NULL && info->model_option != NULL) {
		todo_argv_add(argv, argc, xstrdup(info->model_option));
		todo_argv_add(argv, argc, xstrdup(model));
	}
	if (effort != NULL && info->effort_option != NULL) {
		xasprintf(&value, "%s%s%s", info->effort_prefix, effort,
		    info->effort_suffix);
		todo_argv_add(argv, argc, xstrdup(info->effort_option));
		todo_argv_add(argv, argc, value);
	}
}

/*
 * The developer_instructions in the config on the machine ssh reaches, as the
 * inside of a one-line TOML basic string. That value can be any of the four
 * kinds of TOML string, so sh cannot read it line by line. POSIX awk only.
 */
static const char todo_codex_awk[] =
	"{\n"
	"\tline[NR] = $0\n"
	"\tif (length(line[NR]) > 0 && substr(line[NR], length(line[NR]), 1) == \"\\r\")\n"
	"\t\tline[NR] = substr(line[NR], 1, length(line[NR]) - 1)\n"
	"}\n"
	"function skipline(p,    c) {\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \"\\n\")\n"
	"\t\t\treturn p\n"
	"\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipbasic(p,    c) {\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \"\\\\\")\n"
	"\t\t\tp += 2\n"
	"\t\telse if (c == \"\\\"\")\n"
	"\t\t\treturn p + 1\n"
	"\t\telse if (c == \"\\n\")\n"
	"\t\t\treturn p\n"
	"\t\telse\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipbasicml(p,    c, k) {\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \"\\\\\")\n"
	"\t\t\tp += 2\n"
	"\t\telse if (c == \"\\\"\") {\n"
	"\t\t\tk = 1\n"
	"\t\t\twhile (substr(text, p + k, 1) == \"\\\"\")\n"
	"\t\t\t\tk++\n"
	"\t\t\tif (k >= 3)\n"
	"\t\t\t\treturn p + k\n"
	"\t\t\tp += k\n"
	"\t\t} else\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipliteral(p,    c) {\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == sq)\n"
	"\t\t\treturn p + 1\n"
	"\t\telse if (c == \"\\n\")\n"
	"\t\t\treturn p\n"
	"\t\telse\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipliteralml(p,    c, k) {\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == sq) {\n"
	"\t\t\tk = 1\n"
	"\t\t\twhile (substr(text, p + k, 1) == sq)\n"
	"\t\t\t\tk++\n"
	"\t\t\tif (k >= 3)\n"
	"\t\t\t\treturn p + k\n"
	"\t\t\tp += k\n"
	"\t\t} else\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skiparray(p,    c, d) {\n"
	"\td = 1\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \"\\\"\" || c == sq)\n"
	"\t\t\tp = skipvalue(p)\n"
	"\t\telse if (c == \"[\") {\n"
	"\t\t\td++\n"
	"\t\t\tp++\n"
	"\t\t} else if (c == \"]\") {\n"
	"\t\t\td--\n"
	"\t\t\tp++\n"
	"\t\t\tif (d == 0)\n"
	"\t\t\t\treturn p\n"
	"\t\t} else if (c == \"{\")\n"
	"\t\t\tp = skipinline(p + 1)\n"
	"\t\telse if (c == \"#\")\n"
	"\t\t\tp = skipline(p)\n"
	"\t\telse\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipinline(p,    c, d) {\n"
	"\td = 1\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \"\\\"\" || c == sq)\n"
	"\t\t\tp = skipvalue(p)\n"
	"\t\telse if (c == \"{\") {\n"
	"\t\t\td++\n"
	"\t\t\tp++\n"
	"\t\t} else if (c == \"}\") {\n"
	"\t\t\td--\n"
	"\t\t\tp++\n"
	"\t\t\tif (d == 0)\n"
	"\t\t\t\treturn p\n"
	"\t\t} else if (c == \"[\")\n"
	"\t\t\tp = skiparray(p + 1)\n"
	"\t\telse if (c == \"#\")\n"
	"\t\t\tp = skipline(p)\n"
	"\t\telse\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function skipvalue(p,    c) {\n"
	"\tc = substr(text, p, 1)\n"
	"\tif (c == dq) {\n"
	"\t\tif (substr(text, p, 3) == dq dq dq)\n"
	"\t\t\treturn skipbasicml(p + 3)\n"
	"\t\treturn skipbasic(p + 1)\n"
	"\t}\n"
	"\tif (c == sq) {\n"
	"\t\tif (substr(text, p, 3) == sq sq sq)\n"
	"\t\t\treturn skipliteralml(p + 3)\n"
	"\t\treturn skipliteral(p + 1)\n"
	"\t}\n"
	"\tif (c == \"[\")\n"
	"\t\treturn skiparray(p + 1)\n"
	"\tif (c == \"{\")\n"
	"\t\treturn skipinline(p + 1)\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \" \" || c == \"\\t\" || c == \"\\n\" || c == \",\" ||\n"
	"\t\t    c == \"]\" || c == \"}\" || c == \"#\")\n"
	"\t\t\tbreak\n"
	"\t\tp++\n"
	"\t}\n"
	"\treturn p\n"
	"}\n"
	"function parsekey(p,    c, matched, start, esc) {\n"
	"\tmatched = 1\n"
	"\twhile (substr(text, p, 1) == \" \" || substr(text, p, 1) == \"\\t\")\n"
	"\t\tp++\n"
	"\twhile (1) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tesc = 0\n"
	"\t\tif (c == dq) {\n"
	"\t\t\tstart = p + 1\n"
	"\t\t\tp++\n"
	"\t\t\twhile (p <= n) {\n"
	"\t\t\t\tc = substr(text, p, 1)\n"
	"\t\t\t\tif (c == \"\\\\\") {\n"
	"\t\t\t\t\tesc = 1\n"
	"\t\t\t\t\tp += 2\n"
	"\t\t\t\t} else if (c == dq)\n"
	"\t\t\t\t\tbreak\n"
	"\t\t\t\telse if (c == \"\\n\")\n"
	"\t\t\t\t\treturn 0\n"
	"\t\t\t\telse\n"
	"\t\t\t\t\tp++\n"
	"\t\t\t}\n"
	"\t\t\tif (p > n)\n"
	"\t\t\t\treturn 0\n"
	"\t\t\tif (esc || p - start != length(bare) ||\n"
	"\t\t\t    substr(text, start, p - start) != bare)\n"
	"\t\t\t\tmatched = 0\n"
	"\t\t\tp++\n"
	"\t\t} else if (c == sq) {\n"
	"\t\t\tstart = p + 1\n"
	"\t\t\tp++\n"
	"\t\t\twhile (p <= n && substr(text, p, 1) != sq) {\n"
	"\t\t\t\tif (substr(text, p, 1) == \"\\n\")\n"
	"\t\t\t\t\treturn 0\n"
	"\t\t\t\tp++\n"
	"\t\t\t}\n"
	"\t\t\tif (p > n)\n"
	"\t\t\t\treturn 0\n"
	"\t\t\tif (p - start != length(bare) ||\n"
	"\t\t\t    substr(text, start, p - start) != bare)\n"
	"\t\t\t\tmatched = 0\n"
	"\t\t\tp++\n"
	"\t\t} else {\n"
	"\t\t\tstart = p\n"
	"\t\t\twhile (p <= n && index(barechar, substr(text, p, 1)) > 0)\n"
	"\t\t\t\tp++\n"
	"\t\t\tif (p == start)\n"
	"\t\t\t\treturn 0\n"
	"\t\t\tif (p - start != length(bare) ||\n"
	"\t\t\t    substr(text, start, p - start) != bare)\n"
	"\t\t\t\tmatched = 0\n"
	"\t\t}\n"
	"\t\twhile (substr(text, p, 1) == \" \" || substr(text, p, 1) == \"\\t\")\n"
	"\t\t\tp++\n"
	"\t\tif (substr(text, p, 1) != \".\")\n"
	"\t\t\tbreak\n"
	"\t\tmatched = 0\n"
	"\t\tp++\n"
	"\t\twhile (substr(text, p, 1) == \" \" || substr(text, p, 1) == \"\\t\")\n"
	"\t\t\tp++\n"
	"\t}\n"
	"\tkeymatch = matched\n"
	"\treturn p\n"
	"}\n"
	"END {\n"
	"\tsq = \"\\047\"\n"
	"\tdq = \"\\\"\"\n"
	"\tbare = \"developer_instructions\"\n"
	"\tbarechar = \"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-\"\n"
	"\ttext = \"\"\n"
	"\tfor (i = 1; i <= NR; i++)\n"
	"\t\ttext = (i == 1) ? line[i] : text \"\\n\" line[i]\n"
	"\tn = length(text)\n"
	"\tvpos = 0\n"
	"\tp = 1\n"
	"\twhile (p <= n) {\n"
	"\t\tc = substr(text, p, 1)\n"
	"\t\tif (c == \" \" || c == \"\\t\" || c == \"\\n\") {\n"
	"\t\t\tp++\n"
	"\t\t\tcontinue\n"
	"\t\t}\n"
	"\t\tif (c == \"#\") {\n"
	"\t\t\tp = skipline(p) + 1\n"
	"\t\t\tcontinue\n"
	"\t\t}\n"
	"\t\tif (c == \"[\")\n"
	"\t\t\texit\n"
	"\t\tstart = p\n"
	"\t\tp = parsekey(p)\n"
	"\t\tif (p == 0) {\n"
	"\t\t\tp = skipline(start) + 1\n"
	"\t\t\tcontinue\n"
	"\t\t}\n"
	"\t\twhile (substr(text, p, 1) == \" \" || substr(text, p, 1) == \"\\t\")\n"
	"\t\t\tp++\n"
	"\t\tif (substr(text, p, 1) != \"=\") {\n"
	"\t\t\tp = skipline(p) + 1\n"
	"\t\t\tcontinue\n"
	"\t\t}\n"
	"\t\tp++\n"
	"\t\twhile (substr(text, p, 1) == \" \" || substr(text, p, 1) == \"\\t\")\n"
	"\t\t\tp++\n"
	"\t\tif (keymatch) {\n"
	"\t\t\tvpos = p\n"
	"\t\t\tbreak\n"
	"\t\t}\n"
	"\t\tp = skipvalue(p)\n"
	"\t}\n"
	"\tif (vpos == 0)\n"
	"\t\texit\n"
	"\tv = substr(text, vpos)\n"
	"\tn = length(v)\n"
	"\tif (n == 0)\n"
	"\t\texit\n"
	"\tif (substr(v, 1, 3) == \"\\\"\\\"\\\"\") {\n"
	"\t\tout = \"\"\n"
	"\t\ti = 4\n"
	"\t\tif (substr(v, i, 1) == \"\\n\")\n"
	"\t\t\ti++\n"
	"\t\twhile (i <= n) {\n"
	"\t\t\tch = substr(v, i, 1)\n"
	"\t\t\tif (ch == \"\\\\\") {\n"
	"\t\t\t\tk = i + 1\n"
	"\t\t\t\twhile (k <= n && (substr(v, k, 1) == \" \" || substr(v, k, 1) == \"\\t\"))\n"
	"\t\t\t\t\tk++\n"
	"\t\t\t\tif (k <= n && substr(v, k, 1) == \"\\n\") {\n"
	"\t\t\t\t\ti = k + 1\n"
	"\t\t\t\t\twhile (i <= n && (substr(v, i, 1) == \" \" || substr(v, i, 1) == \"\\t\" || substr(v, i, 1) == \"\\n\"))\n"
	"\t\t\t\t\t\ti++\n"
	"\t\t\t\t} else {\n"
	"\t\t\t\t\tout = out ch substr(v, i + 1, 1)\n"
	"\t\t\t\t\ti += 2\n"
	"\t\t\t\t}\n"
	"\t\t\t} else if (ch == \"\\\"\") {\n"
	"\t\t\t\tk = 0\n"
	"\t\t\t\twhile (substr(v, i + k, 1) == \"\\\"\")\n"
	"\t\t\t\t\tk++\n"
	"\t\t\t\tq = (k >= 3) ? k - 3 : k\n"
	"\t\t\t\tfor (j = 1; j <= q; j++)\n"
	"\t\t\t\t\tout = out \"\\\\\\\"\"\n"
	"\t\t\t\tif (k >= 3) {\n"
	"\t\t\t\t\ti += k\n"
	"\t\t\t\t\tbreak\n"
	"\t\t\t\t}\n"
	"\t\t\t\ti += k\n"
	"\t\t\t} else if (ch == \"\\n\") {\n"
	"\t\t\t\tout = out \"\\\\n\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else {\n"
	"\t\t\t\tout = out ch\n"
	"\t\t\t\ti++\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tprint out\n"
	"\t\texit\n"
	"\t}\n"
	"\tif (substr(v, 1, 3) == sq sq sq) {\n"
	"\t\tout = \"\"\n"
	"\t\ti = 4\n"
	"\t\tif (substr(v, i, 1) == \"\\n\")\n"
	"\t\t\ti++\n"
	"\t\twhile (i <= n) {\n"
	"\t\t\tch = substr(v, i, 1)\n"
	"\t\t\tif (ch == sq) {\n"
	"\t\t\t\tk = 0\n"
	"\t\t\t\twhile (substr(v, i + k, 1) == sq)\n"
	"\t\t\t\t\tk++\n"
	"\t\t\t\tq = (k >= 3) ? k - 3 : k\n"
	"\t\t\t\tfor (j = 1; j <= q; j++)\n"
	"\t\t\t\t\tout = out sq\n"
	"\t\t\t\tif (k >= 3) {\n"
	"\t\t\t\t\ti += k\n"
	"\t\t\t\t\tbreak\n"
	"\t\t\t\t}\n"
	"\t\t\t\ti += k\n"
	"\t\t\t} else if (ch == \"\\\\\") {\n"
	"\t\t\t\tout = out \"\\\\\\\\\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else if (ch == \"\\\"\") {\n"
	"\t\t\t\tout = out \"\\\\\\\"\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else if (ch == \"\\n\") {\n"
	"\t\t\t\tout = out \"\\\\n\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else {\n"
	"\t\t\t\tout = out ch\n"
	"\t\t\t\ti++\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tprint out\n"
	"\t\texit\n"
	"\t}\n"
	"\tif (substr(v, 1, 1) == \"\\\"\") {\n"
	"\t\tout = \"\"\n"
	"\t\ti = 2\n"
	"\t\twhile (i <= n) {\n"
	"\t\t\tch = substr(v, i, 1)\n"
	"\t\t\tif (ch == \"\\\\\") {\n"
	"\t\t\t\tout = out ch substr(v, i + 1, 1)\n"
	"\t\t\t\ti += 2\n"
	"\t\t\t} else if (ch == \"\\\"\") {\n"
	"\t\t\t\tbreak\n"
	"\t\t\t} else {\n"
	"\t\t\t\tout = out ch\n"
	"\t\t\t\ti++\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tprint out\n"
	"\t\texit\n"
	"\t}\n"
	"\tif (substr(v, 1, 1) == sq) {\n"
	"\t\tout = \"\"\n"
	"\t\ti = 2\n"
	"\t\twhile (i <= n) {\n"
	"\t\t\tch = substr(v, i, 1)\n"
	"\t\t\tif (ch == sq) {\n"
	"\t\t\t\tbreak\n"
	"\t\t\t} else if (ch == \"\\\\\") {\n"
	"\t\t\t\tout = out \"\\\\\\\\\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else if (ch == \"\\\"\") {\n"
	"\t\t\t\tout = out \"\\\\\\\"\"\n"
	"\t\t\t\ti++\n"
	"\t\t\t} else {\n"
	"\t\t\t\tout = out ch\n"
	"\t\t\t\ti++\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tprint out\n"
	"\t\texit\n"
	"\t}\n"
	"\texit\n"
	"}\n";

/*
 * A new window for a card: an agent, or a shell when told to. Claude Code
 * starts a new conversation with a session id of its own, or resumes the one
 * given. flags is TODO_SPAWN_DETACHED and TODO_SPAWN_DSH_ROUTE.
 */
struct winlink *
todo_spawn_card_common(struct session *s, struct client *c,
    struct cmdq_item *item, struct todo_card *card, int shell,
    enum todo_agent agent, const char *prompt, const char *model,
    const char *effort, const char *resume, int flags)
{
	struct spawn_context		 sc = { 0 };
	struct todo_project		*p;
	struct environ			*env;
	struct winlink			*wl;
	int64_t				 project_id = 0;
	char				*amux, *settings, *extension;
	char				*cause = NULL, **argv = NULL;
	char				*context = NULL, *escaped, *option;
	char				*conversation = NULL, *command;
	char				*provider = NULL, *route_model = NULL;
	char				*route = NULL, *dsh_home = NULL, *reason = NULL;
	char				*dsh_backend = NULL;
	const char			*login_shell, *title;
	u_int				 argc = 0;
	int				 remote;

	todo_project_id(s, &project_id);
	p = todo_find_project(project_id);
	remote = (p != NULL && p->ssh_host != NULL);
	env = environ_create();
	amux = todo_amux_path();
	environ_set(env, "AMUX_BIN", 0, "%s", amux);
	if (!shell && card->kind == TODO_CARD_TODO) {
		environ_set(env, "AMUX_TODO_ID", 0, "%lld",
		    (long long)card->id);
		title = todo_todo_title(project_id, card->id);
		if (title != NULL && strcmp(title, TODO_WAITING_TITLE) == 0) {
			environ_set(env, "AMUX_NAME_TODO", 0, "%lld",
			    (long long)card->id);
		}
	}
	if (!shell) {
		environ_set(env, "AMUX_CARD_PROJECT", 0, "%lld",
		    (long long)project_id);
		environ_set(env, "AMUX_CARD_KIND", 0, "%s",
		    todo_card_kind_names[card->kind]);
		environ_set(env, "AMUX_CARD_NUMBER", 0, "%lld",
		    (long long)card->id);
		/* An agent started inside another one's window inherits these. */
		environ_set(env, "AMUX_CARD_AGENT", 0, "%s",
		    todo_agent_names[agent]);
		context = todo_card_context(s, card);
		switch (agent) {
		case TODO_AGENT_CLAUDE:
			settings = remote ? todo_claude_remote_settings() :
			    todo_claude_settings(amux, project_id, card);
			if (resume != NULL)
				conversation = xstrdup(resume);
			else
				conversation = todo_uuid();
			todo_argv_add(&argv, &argc, xstrdup(
			    todo_settings.claude_command != NULL ?
			    todo_settings.claude_command : "claude"));
			todo_argv_add(&argv, &argc, xstrdup(resume != NULL ?
			    "--resume" : "--session-id"));
			todo_argv_add(&argv, &argc, xstrdup(conversation));
			todo_argv_add(&argv, &argc, xstrdup("--settings"));
			todo_argv_add(&argv, &argc, settings);
			if (context != NULL) {
				todo_argv_add(&argv, &argc,
				    xstrdup("--append-system-prompt"));
				todo_argv_add(&argv, &argc, xstrdup(context));
			}
			break;
		case TODO_AGENT_CODEX:
			if (!remote)
				todo_codex_hooks(c);
			if (remote && context != NULL) {
				/* The config there replaces developer_instructions,
				 * so sh reads the value there and adds the card. */
				escaped = todo_toml_escape(context);
				todo_argv_add(&argv, &argc, xstrdup("sh"));
				todo_argv_add(&argv, &argc, xstrdup("-c"));
				xasprintf(&option,
				    "f=$HOME/.codex/config.toml; kept=; "
				    "if [ -r \"$f\" ]; then "
				    "kept=$(awk '%s' \"$f\"); fi; "
				    "if [ -n \"$kept\" ]; then "
				    "opt=\"developer_instructions=\\\"$kept\\n\\n$1\\\"\"; "
				    "else "
				    "opt=\"developer_instructions=\\\"$1\\\"\"; "
				    "fi; shift; exec codex -c \"$opt\" \"$@\"",
				    todo_codex_awk);
				todo_argv_add(&argv, &argc, option);
				todo_argv_add(&argv, &argc, xstrdup("sh"));
				todo_argv_add(&argv, &argc, escaped);
				if (resume != NULL) {
					todo_argv_add(&argv, &argc,
					    xstrdup("resume"));
					todo_argv_add(&argv, &argc,
					    xstrdup(resume));
				}
			} else {
				todo_argv_add(&argv, &argc, xstrdup("codex"));
				if (resume != NULL) {
					todo_argv_add(&argv, &argc,
					    xstrdup("resume"));
					todo_argv_add(&argv, &argc,
					    xstrdup(resume));
				}
				if (context != NULL) {
					escaped = todo_toml_escape(context);
					todo_codex_option(&option, escaped);
					free(escaped);
					todo_argv_add(&argv, &argc,
					    xstrdup("-c"));
					todo_argv_add(&argv, &argc, option);
				}
			}
			break;
		case TODO_AGENT_PI:
			/* The extension is written on that machine, so a small
			 * sh writes it there before pi reads it. */
			if (remote && (extension =
			    todo_pi_remote_extension_text()) != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("sh"));
				todo_argv_add(&argv, &argc, xstrdup("-c"));
				todo_argv_add(&argv, &argc, xstrdup(
				    "d=$HOME/.local/state/amux; mkdir -p \"$d\""
				    " && printf %s \"$1\""
				    " >\"$d/ssh-pi-extension.ts\""
				    " || exit 1; shift; exec pi -e "
				    "\"$d/ssh-pi-extension.ts\" \"$@\""));
				todo_argv_add(&argv, &argc, xstrdup("sh"));
				todo_argv_add(&argv, &argc, extension);
			} else
				todo_argv_add(&argv, &argc, xstrdup("pi"));
			if (resume != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("--session"));
				todo_argv_add(&argv, &argc, xstrdup(resume));
			}
			if (!remote &&
			    (extension = todo_pi_extension()) != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("-e"));
				todo_argv_add(&argv, &argc, extension);
			}
			if (context != NULL) {
				todo_argv_add(&argv, &argc,
				    xstrdup("--append-system-prompt"));
				todo_argv_add(&argv, &argc, xstrdup(context));
			}
			break;
		case TODO_AGENT_DSH_TUI:
			todo_argv_add(&argv, &argc, xstrdup("dsh-tui"));
			if (!remote && (flags & TODO_SPAWN_DSH_ROUTE) != 0 &&
			    model != NULL) {
				if ((reason = todo_dsh_tui_route(model,
				    &provider, &route_model)) != NULL) {
					free(reason);
					reason = NULL;
					goto spawn_failed;
				}
				dsh_home = todo_dsh_tui_home(provider,
				    route_model, &route);
				free(provider);
				provider = NULL;
				free(route_model);
				route_model = NULL;
				if (dsh_home == NULL)
					goto spawn_failed;
			}
			if (!remote && resume != NULL &&
			    todo_dsh_tui_keeps(resume)) {
				dsh_backend = todo_dsh_tui_backend_patch();
				if (dsh_backend == NULL)
					goto spawn_failed;
			}
			if (dsh_home != NULL || dsh_backend != NULL) {
				/*
				 * The conversation is DSH's, so open DSH, not
				 * the backend /kernel or a profile kept.
				 */
				todo_argv_add(&argv, &argc,
				    xstrdup("--backend"));
				todo_argv_add(&argv, &argc, xstrdup("dsh"));
			}
			if (route != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("--patch"));
				todo_argv_add(&argv, &argc, route);
				route = NULL;
			}
			if (dsh_backend != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("--patch"));
				todo_argv_add(&argv, &argc, dsh_backend);
				dsh_backend = NULL;
			}
			if (!remote &&
			    (extension = todo_dsh_tui_patch()) != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("--patch"));
				todo_argv_add(&argv, &argc, extension);
			}
			if (resume != NULL) {
				todo_argv_add(&argv, &argc, xstrdup("--resume"));
				todo_argv_add(&argv, &argc, xstrdup(resume));
			}
			if (context != NULL) {
				environ_set(env, "DSH_TUI_PERSONA", 0,
				    "You are a coding agent.\n\n%s", context);
			}
			if (dsh_home != NULL) {
				environ_set(env, "HOME", 0, "%s", dsh_home);
				free(dsh_home);
				dsh_home = NULL;
			}
			break;
		case TODO_AGENT_AGY:
			if (!remote)
				todo_agy_hooks(c);
			if (context != NULL && !remote) {
				escaped = todo_agy_session_start(context);
				environ_set(env, "AMUX_AGY_SESSION_START", 0,
				    "%s", escaped);
				free(escaped);
			}
			todo_argv_add(&argv, &argc, xstrdup("agy"));
			if (prompt != NULL) {
				/* One argument, so a prompt starting with - is
				 * not read as an option. */
				xasprintf(&option, "--prompt-interactive=%s",
				    prompt);
				todo_argv_add(&argv, &argc, option);
			}
			break;
		case TODO_AGENT_COUNT:
			break;
		}
		if (resume != NULL && conversation == NULL &&
		    agent != TODO_AGENT_AGY)
			conversation = xstrdup(resume);
		todo_agent_options(&argv, &argc, agent, model, effort);
		/*
		 * The other agents take their first message after --, so a
		 * prompt like "- do it" is not an option.
		 */
		if (agent != TODO_AGENT_AGY && prompt != NULL && argc != 0) {
			todo_argv_add(&argv, &argc, xstrdup("--"));
			todo_argv_add(&argv, &argc, xstrdup(prompt));
		}
	}
	if (remote) {
		command = todo_ssh_command(p->ssh_dir, env, argv, argc, shell);
		cmd_free_argv(argc, argv);
		argv = xcalloc(5, sizeof *argv);
		argv[0] = xstrdup("ssh");
		argv[1] = xstrdup("-t");
		argv[2] = xstrdup("--");
		argv[3] = xstrdup(p->ssh_host);
		argv[4] = command;
		argc = 5;
	} else if (!shell && argc != 0) {
		login_shell = options_get_string(s->options, "default-shell");
		if (!checkshell(login_shell))
			login_shell = _PATH_BSHELL;
		todo_login_shell_argv(login_shell, &argc, &argv);
	}
	free(amux);
	sc.item = item;
	sc.s = s;
	sc.tc = c;
	sc.argc = argc;
	sc.argv = argv;
	sc.environ = env;
	sc.idx = -1;
	sc.cwd = s->cwd;
	/* A conversation starts in the project's start folder, if it has one. */
	if (!shell && (p = todo_find_project(project_id)) != NULL &&
	    p->agent_dir != NULL)
		sc.cwd = p->agent_dir;
	if ((flags & TODO_SPAWN_DETACHED) != 0)
		sc.flags = SPAWN_DETACHED;
	wl = spawn_window(&sc, &cause);
	cmd_free_argv(sc.argc, sc.argv);
	environ_free(env);
	free(context);
	if (wl == NULL) {
		if (item != NULL)
			cmdq_error(item, "create window failed: %s", cause);
		else
			log_debug("create schedule window failed: %s", cause);
		free(cause);
		free(conversation);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_kind", 0, "%s",
	    todo_card_kind_names[card->kind]);
	options_set_string(wl->window->options, "@card_id", 0, "%lld",
	    (long long)card->id);
	options_set_string(wl->window->options, "@card_pane", 0, "%u",
	    wl->window->active->id);
	options_set_string(wl->window->options, "@card_project", 0, "%lld",
	    (long long)project_id);
	if (remote)
		options_set_string(wl->window->options, "@card_ssh", 0, "%s",
		    p->ssh_host);
	if (shell)
		options_set_string(wl->window->options, "@card_shell", 0, "1");
	else {
		if (conversation != NULL) {
			options_set_string(wl->window->options, "@conversation",
			    0, "%s", conversation);
			free(conversation);
		}
		options_set_string(wl->window->options, "@card_agent", 0, "%s",
		    todo_agent_names[agent]);
		/* An agent: a header with the AI mark, agent and title. */
		options_set_number(wl->window->options, "pane-border-status",
		    PANE_STATUS_TOP);
		options_set_string(wl->window->options, "pane-border-format",
		    0, "#{amux_agent_header}");
		/* The pane needs its top row, as if set-option had been run. */
		options_push_changes("pane-border-status");
	}
	/* The new conversation may be the card's newest AI state. */
	if (todo_project_id(s, &project_id)) {
		if ((p = todo_find_project(project_id)) != NULL)
			todo_sort_todos(s, p);
		github_cards_resort(project_id);
	}
	todo_home_sort(project_id);
	server_redraw_session_group(s);
	return (wl);

spawn_failed:
	free(provider);
	free(route_model);
	free(route);
	free(dsh_home);
	free(dsh_backend);
	free(reason);
	cmd_free_argv(argc, argv);
	environ_free(env);
	free(context);
	free(conversation);
	free(amux);
	return (NULL);
}

struct winlink *
todo_spawn_card(struct session *sp, struct client *c, struct cmdq_item *item,
    struct todo_card *card, int shell)
{
	return (todo_spawn_card_common(sp, c, item, card, shell,
	    todo_settings.agent, NULL, todo_settings.model,
	    todo_settings.effort, NULL, sp != c->session));
}

struct winlink *
todo_spawn_card_agent(struct session *sp, struct client *c,
    struct cmdq_item *item, struct todo_card *card, enum todo_agent agent)
{
	return (todo_spawn_card_common(sp, c, item, card, 0, agent,
	    NULL, todo_settings.model, todo_settings.effort, NULL,
	    sp != c->session));
}

/* Open a card's conversation again after the amux server restarted. */
void
todo_reopen_card(int64_t project_id, enum todo_card_kind kind, int64_t number,
    const char *prompt, const char *resume, const char *state)
{
	struct session		*s;
	struct todo_card	 card;
	struct winlink		*wl;
	struct options		*oo;

	if ((s = todo_project_session(project_id)) == NULL)
		return;
	card.kind = kind;
	card.id = number;
	wl = todo_spawn_card_common(s, NULL, NULL, &card, 0, TODO_AGENT_CLAUDE,
	    prompt, NULL, NULL, resume, 1);
	if (wl == NULL || state == NULL)
		return;
	/*
	 * Show the state the conversation had, so the home keeps showing it.
	 * Not window_ai_state_changed: an old state is no new event for the
	 * schedules to answer.
	 */
	oo = wl->window->options;
	options_set_string(oo, "@ai_state", 0, "%s", state);
	todo_ai_state_reflect(s, wl->window);
}

/* Start a schedule's conversation on a card without switching to it. */
int
todo_schedule_run(int64_t project_id, int kind, int64_t id,
    const char *prompt, int agent, const char *model, const char *effort,
    int hook, u_int *window_id)
{
	struct session	*s;
	struct todo_card	 card;
	struct winlink	*wl;

	if ((s = todo_project_session(project_id)) == NULL || prompt == NULL)
		return (0);
	card.kind = (enum todo_card_kind)kind;
	card.id = id;
	wl = todo_spawn_card_common(s, NULL, NULL, &card, 0,
	    (enum todo_agent)agent, prompt, model, effort, NULL, 1);
	if (wl == NULL)
		return (0);
	options_set_string(wl->window->options, "@schedule_run", 0, "%d",
	    hook);
	if (window_id != NULL)
		*window_id = wl->window->id;
	return (1);
}

/* Find an executable in the server's PATH, or NULL. */
char *
todo_path_search(const char *name)
{
	const char	*path, *look;
	char		*copy, *dir, *next;
	char		*program;

	path = getenv("PATH");
	if (path == NULL)
		return (NULL);
	copy = xstrdup(path);
	for (dir = copy; (next = strsep(&dir, ":")) != NULL; ) {
		look = next;
		if (*look == '\0')
			look = ".";
		xasprintf(&program, "%s/%s", look, name);
		if (access(program, X_OK) == 0) {
			free(copy);
			return (program);
		}
		free(program);
	}
	free(copy);
	return (NULL);
}

static char *
todo_helper_path(const char *name)
{
	char	*program;

	if ((program = todo_sibling_path(name)) != NULL)
		return (program);
	return (todo_path_search(name));
}

/*
 * Not a job, so that job_kill_all leaves it running for the other amux
 * servers in this HOME; it ends by itself when the last one disconnects.
 */
pid_t
todo_spawn_helper(const char *name)
{
	char	*program;
	pid_t	 pid;

	if ((program = todo_helper_path(name)) == NULL)
		return (-1);
	switch (pid = fork()) {
	case -1:
		log_debug("could not start %s", name);
		break;
	case 0:
		closefrom(STDERR_FILENO + 1);
		execl(program, program, "serve", (char *)NULL);
		_exit(127);
	}
	free(program);
	return (pid);
}
