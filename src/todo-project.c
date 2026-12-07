/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * The project picker, and adding and ordering projects.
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

static struct todo_candidate	*todo_candidates;

static u_int			 todo_candidate_count;

enum todo_choice_type {
	TODO_CHOICE_PROJECT,
	TODO_CHOICE_HISTORY,
	TODO_CHOICE_CODE
};

struct todo_choice {
	enum todo_choice_type	 type;
	char			*name;
	char			*dir;
};

/* The folders behind the rows of an open picker, by row. */
struct todo_picker_data {
	struct client		 *c;
	char			**dirs;
	u_int			  n;
};

/* A client to move once the project it chose in the picker has a
 * session. */
struct todo_switches todo_switches =
    TAILQ_HEAD_INITIALIZER(todo_switches);

static int			 todo_picker_done;

static struct events_sink	*todo_picker_sink;

static int
todo_position_cmp(const void *a, const void *b);
static int
todo_is_start_session(struct session *s);
static enum cmd_retval
todo_open_home_callback(__unused struct cmdq_item *item, void *data);
static struct todo_choice *todo_choices(u_int *);
static void	todo_choose_project(struct client *, const char *);
static enum cmd_retval
todo_picker_choose(__unused struct cmdq_item *item, void *data);
static void	todo_picker_callback(struct menu *, u_int, key_code, void *);
static int	todo_has_projects(void);
static int	todo_open_first_onboarding(void);
static void	todo_picker_client_callback(const char *,
		    struct event_payload *, void *);
static void	todo_send_add_project(const char *);
static void	todo_queue_project(const char *);

static int
todo_position_cmp(const void *a, const void *b)
{
	const struct todo_project	*pa, *pb;

	pa = *(struct todo_project * const *)a;
	pb = *(struct todo_project * const *)b;

	if (pa->position != pb->position)
		return (pa->position < pb->position ? -1 : 1);
	if (pa->project_id != pb->project_id)
		return (pa->project_id < pb->project_id ? -1 : 1);
	return (0);
}

/* The projects on the project row, in its order. */
u_int
todo_ordered_projects(struct todo_project ***listp)
{
	struct todo_project	**list = NULL, *p;
	u_int			  n = 0;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || *p->name == '\0' || p->archived)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		list[n++] = p;
	}
	if (n != 0)
		qsort(list, n, sizeof *list, todo_position_cmp);
	*listp = list;
	return (n);
}

void
todo_project_update(struct json_node *project)
{
	struct todo_project	*p;
	struct session		*s;
	struct todo_switch	*ts, *ts1;
	struct json_node	*ssh;
	const char		*name, *dir, *host, *remote_dir, *agent_dir;
	char			*name_copy, *dir_copy;
	int64_t			 id, position;
	int			 archived;

	if (json_find_number(project, "id", &id, NULL) != 0 ||
	    json_find_string(project, "name", &name, NULL) != 0 ||
	    json_find_string(project, "dir", &dir, NULL) != 0)
		return;
	if (json_find_number(project, "position", &position, NULL) != 0)
		position = 0;
	if (json_find_boolean(project, "archived", &archived, NULL) != 0)
		archived = 0;
	name_copy = json_decode_string(name);
	dir_copy = json_decode_string(dir);

	p = todo_project_get(id);
	free(p->name);
	p->name = name_copy;
	free(p->dir);
	p->dir = dir_copy;
	free(p->ssh_host);
	p->ssh_host = NULL;
	free(p->ssh_dir);
	p->ssh_dir = NULL;
	if (json_find_object(project, "ssh", &ssh, NULL) == 0 &&
	    json_find_string(ssh, "host", &host, NULL) == 0 &&
	    json_find_string(ssh, "dir", &remote_dir, NULL) == 0) {
		p->ssh_host = json_decode_string(host);
		p->ssh_dir = json_decode_string(remote_dir);
	}
	p->position = position;
	p->archived = archived;
	free(p->agent_dir);
	p->agent_dir = NULL;
	if (json_find_string(project, "agent_dir", &agent_dir, NULL) == 0 &&
	    *agent_dir != '\0')
		p->agent_dir = json_decode_string(agent_dir);
	if (archived) {
		if (todo_project_session(id) != NULL)
			todo_close_session_soon(id);
		return;
	}

	s = todo_ensure_session(id, p->name, p->dir);
	if (s == NULL)
		return;
	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c->flags & CLIENT_DEAD)
			todo_switch_free(ts);
		else if (strcmp(ts->dir, p->dir) == 0) {
			server_client_set_session(ts->c, s);
			todo_switch_free(ts);
		}
	}
}

/* Split HOST:DIR at its first ':'; both parts must be non-empty. */
int
todo_project_ssh_split(const char *spec, char **hostp, char **dirp)
{
	const char	*colon;

	if (spec == NULL || (colon = strchr(spec, ':')) == NULL ||
	    colon == spec || colon[1] == '\0')
		return (0);
	*hostp = xstrndup(spec, colon - spec);
	*dirp = xstrdup(colon + 1);
	return (1);
}

/* Point a project at another machine, or at this one again when host and
 * dir are NULL; amux-todo is told behind the caller. */
void
todo_project_ssh_set(struct todo_project *p, const char *host, const char *dir)
{
	char	*escaped_host, *escaped_dir;

	free(p->ssh_host);
	free(p->ssh_dir);
	if (host == NULL || dir == NULL) {
		p->ssh_host = NULL;
		p->ssh_dir = NULL;
		todo_send("{\"op\":\"set_project_ssh\",\"project_id\":%lld,"
		    "\"ssh\":null}\n", (long long)p->project_id);
		return;
	}
	p->ssh_host = xstrdup(host);
	p->ssh_dir = xstrdup(dir);
	escaped_host = todo_json_escape(p->ssh_host);
	escaped_dir = todo_json_escape(p->ssh_dir);
	todo_send("{\"op\":\"set_project_ssh\",\"project_id\":%lld,"
	    "\"ssh\":{\"host\":\"%s\",\"dir\":\"%s\"}}\n",
	    (long long)p->project_id, escaped_host, escaped_dir);
	free(escaped_host);
	free(escaped_dir);
}

struct session *
todo_first_project_session(void)
{
	struct todo_project	**list;
	struct session		*s = NULL;
	u_int			  n, i;

	n = todo_ordered_projects(&list);
	for (i = 0; i < n && s == NULL; i++)
		s = todo_project_session(list[i]->project_id);
	free(list);
	return (s);
}

static int
todo_is_start_session(struct session *s)
{
	return (s != NULL &&
	    options_get_only(s->options, "@amux_start") != NULL);
}

/*
 * Move a client on the session plain amux made to the home, and close that
 * session once nobody is left on it.
 */
void
todo_open_home(struct client *c)
{
	struct session	*home, *old;

	if (todo_onboarding(c))
		return;
	old = c->session;
	if ((c->flags & CLIENT_DEAD) || !todo_is_start_session(old) ||
	    (home = todo_ensure_home()) == NULL)
		return;
	server_client_set_session(c, home);
	if (old->attached == 0) {
		server_destroy_session(old);
		session_destroy(old, 1, __func__);
	}
}

static enum cmd_retval
todo_open_home_callback(__unused struct cmdq_item *item, void *data)
{
	struct client	*c = data;

	todo_open_home(c);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

/*
 * Move on a later queue turn: closing the old session here would free what
 * server_client_set_session still uses after firing this event.
 */
void
todo_start_callback(__unused const char *name, struct event_payload *ep,
    __unused void *data)
{
	struct client	*c;

	if ((c = event_payload_get_client(ep, "client")) == NULL ||
	    !todo_is_start_session(c->session))
		return;
	c->references++;
	cmdq_append(NULL, cmdq_get_callback(todo_open_home_callback, c));
}

void
todo_candidates_update(struct json_node *array)
{
	struct json_node	*node;
	struct todo_candidate	*tc;
	const char		*dir, *name;
	int			 history;
	u_int			 i;

	for (i = 0; i < todo_candidate_count; i++) {
		free(todo_candidates[i].dir);
		free(todo_candidates[i].name);
	}
	free(todo_candidates);
	todo_candidates = NULL;
	todo_candidate_count = 0;

	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "dir", &dir, NULL) != 0 ||
		    json_find_string(node, "name", &name, NULL) != 0 ||
		    json_find_boolean(node, "history", &history, NULL) != 0)
			continue;
		todo_candidates = xreallocarray(todo_candidates,
		    todo_candidate_count + 1, sizeof *todo_candidates);
		tc = &todo_candidates[todo_candidate_count++];
		tc->dir = json_decode_string(dir);
		tc->name = json_decode_string(name);
		tc->history = history;
	}
}

/*
 * The history candidates that are not registered yet, in the order the
 * amux-todo server sent them. Caller frees the fields and the list.
 */
u_int
todo_history_candidates(struct todo_candidate **listp)
{
	struct todo_candidate	*list = NULL;
	u_int			 n = 0, i;

	for (i = 0; i < todo_candidate_count; i++) {
		if (!todo_candidates[i].history ||
		    todo_find_project_dir(todo_candidates[i].dir) != NULL)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		list[n].dir = xstrdup(todo_candidates[i].dir);
		list[n].name = xstrdup(todo_candidates[i].name);
		list[n].history = 1;
		n++;
	}
	*listp = list;
	return (n);
}

/*
 * The picker rows: registered projects, then the candidates that are not
 * registered, in the order the amux-todo server sent them (history first).
 */
static struct todo_choice *
todo_choices(u_int *count)
{
	struct todo_choice	*list = NULL, *tch;
	struct todo_project	*p, **projects;
	struct todo_candidate	*tc;
	u_int			 n = 0, i, nprojects;

	nprojects = todo_ordered_projects(&projects);
	for (i = 0; i < nprojects; i++) {
		p = projects[i];
		if (p->dir == NULL)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		tch = &list[n++];
		tch->type = TODO_CHOICE_PROJECT;
		tch->name = xstrdup(p->name);
		tch->dir = xstrdup(p->dir);
	}
	free(projects);
	for (i = 0; i < todo_candidate_count; i++) {
		tc = &todo_candidates[i];
		if (todo_find_project_dir(tc->dir) != NULL)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		tch = &list[n++];
		if (tc->history)
			tch->type = TODO_CHOICE_HISTORY;
		else
			tch->type = TODO_CHOICE_CODE;
		tch->name = xstrdup(tc->name);
		tch->dir = xstrdup(tc->dir);
	}
	*count = n;
	return (list);
}

void
todo_switch_free(struct todo_switch *ts)
{
	TAILQ_REMOVE(&todo_switches, ts, entry);
	server_client_unref(ts->c);
	free(ts->dir);
	free(ts);
}

/*
 * Move the client to the project in dir, registering it first if needed. A
 * new project's session only exists once the server replies; a later choice
 * by the same client replaces the move it is waiting for.
 */
static void
todo_choose_project(struct client *c, const char *dir)
{
	struct todo_project	*p;
	struct todo_switch	*ts, *ts1;
	struct session		*s;
	char			*path;

	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c == c || (ts->c->flags & CLIENT_DEAD))
			todo_switch_free(ts);
	}

	if ((p = todo_find_project_dir(dir)) != NULL) {
		s = todo_ensure_session(p->project_id, p->name, p->dir);
		if (s != NULL)
			server_client_set_session(c, s);
		return;
	}
	if ((path = todo_project_path(c, dir)) == NULL) {
		status_message_set(c, -1, 1, 0, 0, "no such directory: %s", dir);
		return;
	}
	ts = xmalloc(sizeof *ts);
	ts->c = c;
	c->references++;
	ts->dir = path;
	TAILQ_INSERT_TAIL(&todo_switches, ts, entry);
	todo_add_project(path);
}

char *
todo_short_dir(const char *dir)
{
	static char	 resolved_home[PATH_MAX];
	static int	 resolved;
	const char	*home = find_home(), *bases[2];
	size_t		 len;
	char		*out;
	u_int		 i;

	/* Folders are kept resolved; HOME may be a link, resolved once. */
	if (!resolved && home != NULL) {
		if (realpath(home, resolved_home) == NULL)
			*resolved_home = '\0';
		resolved = 1;
	}
	bases[0] = home;
	bases[1] = resolved_home;
	for (i = 0; i < nitems(bases); i++) {
		if (bases[i] == NULL || *bases[i] == '\0')
			continue;
		len = strlen(bases[i]);
		if (strncmp(dir, bases[i], len) == 0 &&
		    (dir[len] == '/' || dir[len] == '\0')) {
			xasprintf(&out, "~%s", dir + len);
			return (out);
		}
	}
	return (xstrdup(dir));
}

/*
 * Switch on a later queue turn: switching can destroy the old session and its
 * window (destroy-unattached), which the menu key handling still uses.
 */
static enum cmd_retval
todo_picker_choose(__unused struct cmdq_item *item, void *data)
{
	struct todo_picker_data	*pd = data;

	if (~pd->c->flags & CLIENT_DEAD)
		todo_choose_project(pd->c, pd->dirs[0]);
	server_client_unref(pd->c);
	free(pd->dirs[0]);
	free(pd->dirs);
	free(pd);
	return (CMD_RETURN_NORMAL);
}

static void
todo_picker_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data)
{
	struct todo_picker_data	*pd = data;
	struct todo_picker_data	*chosen;
	u_int			 i;

	if (idx != UINT_MAX && (~pd->c->flags & CLIENT_DEAD)) {
		chosen = xmalloc(sizeof *chosen);
		chosen->c = pd->c;
		chosen->dirs = xmalloc(sizeof *chosen->dirs);
		chosen->dirs[0] = xstrdup(pd->dirs[idx]);
		chosen->n = 1;
		cmdq_append(pd->c, cmdq_get_callback(todo_picker_choose,
		    chosen));
	} else
		server_client_unref(pd->c);
	for (i = 0; i < pd->n; i++)
		free(pd->dirs[i]);
	free(pd->dirs);
	free(pd);
}

/*
 * Open the picker from the projects and candidates already here, so it never
 * waits for the disk or the amux-todo server.
 */
void
todo_open_picker(struct client *c)
{
	struct todo_picker_data	 *pd;
	struct todo_choice	 *list;
	const char		 *label;
	char			**rows, **dirs;
	u_int			  n, i, w, nw = 0, dw = 0;

	list = todo_choices(&n);
	rows = xcalloc(n == 0 ? 1 : n, sizeof *rows);
	dirs = xcalloc(n == 0 ? 1 : n, sizeof *dirs);
	for (i = 0; i < n; i++) {
		dirs[i] = todo_short_dir(list[i].dir);
		if ((w = utf8_cstrwidth(list[i].name)) > nw)
			nw = w;
		if ((w = utf8_cstrwidth(dirs[i])) > dw)
			dw = w;
	}
	for (i = 0; i < n; i++) {
		switch (list[i].type) {
		case TODO_CHOICE_PROJECT:
			label = tr(MSG_PICKER_REGISTERED);
			break;
		case TODO_CHOICE_HISTORY:
			label = tr(MSG_PICKER_RECOMMENDED);
			break;
		default:
			label = "~/Code";
			break;
		}
		xasprintf(&rows[i], "%s%*s%s%*s%s", list[i].name,
		    (int)(nw + 2 - utf8_cstrwidth(list[i].name)), "", dirs[i],
		    (int)(dw + 2 - utf8_cstrwidth(dirs[i])), "", label);
		free(dirs[i]);
		dirs[i] = list[i].dir;
		free(list[i].name);
	}
	free(list);

	pd = xmalloc(sizeof *pd);
	pd->c = c;
	c->references++;
	pd->dirs = dirs;
	pd->n = n;
	amux_dialog_open(c, tr(MSG_KEY_PROJECT), rows, n, MENU_FILTER, 0,
	    todo_picker_callback, pd);
	for (i = 0; i < n; i++)
		free(rows[i]);
	free(rows);
}

static int
todo_has_projects(void)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->dir != NULL && !p->archived)
			return (1);
	}
	return (0);
}

/*
 * Open the first-run screens on the active pane of a client on a session
 * without a project, if there is one. Sessions nobody is attached to are
 * skipped so a detached amux sharing the amux-todo server does not take them.
 */
static int
todo_open_first_onboarding(void)
{
	struct client	*c;
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL || (c->flags & CLIENT_DEAD) ||
		    todo_project_id(c->session, &id))
			continue;
		/* The home opens first; the picker goes on it. */
		if (todo_is_start_session(c->session))
			continue;
		/* A picker the user has opened keeps what they typed. */
		if (c->session->curw->window->menu == NULL)
			window_pane_set_mode(c->session->curw->window->active,
			    NULL, &todo_onboarding_mode, NULL, NULL, NULL);
		return (1);
	}
	return (0);
}

static void
todo_picker_client_callback(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	if (todo_has_projects() || todo_open_first_onboarding()) {
		events_remove_sink(todo_picker_sink);
		todo_picker_sink = NULL;
	}
}

/*
 * With no project registered when the first candidates arrive, open the
 * first-run screens once. They can arrive before the first client is
 * attached; a project added before then means they are not needed.
 */
void
todo_first_picker(void)
{
	if (todo_picker_done)
		return;
	todo_picker_done = 1;
	if (!todo_has_projects() && !todo_open_first_onboarding()) {
		todo_picker_sink = events_add_sink("client-session-changed",
		    todo_picker_client_callback, NULL);
	}
}

static void
todo_send_add_project(const char *dir)
{
	char	*escaped;

	escaped = todo_json_escape(dir);
	todo_send("{\"op\":\"add_project\",\"dir\":\"%s\"}\n", escaped);
	free(escaped);
}

/* Resolve a project folder the same way as "project add". */
char *
todo_project_path(struct client *c, const char *dir)
{
	struct stat	 sb;
	char		 resolved[PATH_MAX];
	char		*path;

	if (dir == NULL || *dir == '\0')
		return (NULL);
	if (*dir == '/')
		path = xstrdup(dir);
	else if (strcmp(dir, "~") == 0 || strncmp(dir, "~/", 2) == 0)
		xasprintf(&path, "%s%s", find_home(), dir + 1);
	else
		xasprintf(&path, "%s/%s", server_client_get_cwd(c, NULL), dir);
	if (realpath(path, resolved) == NULL ||
	    stat(resolved, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
		free(path);
		return (NULL);
	}
	free(path);
	return (xstrdup(resolved));
}

static void
todo_queue_project(const char *dir)
{
	todo_pending_projects = xreallocarray(todo_pending_projects,
	    todo_pending_project_count + 1, sizeof *todo_pending_projects);
	todo_pending_projects[todo_pending_project_count++] = xstrdup(dir);
}

void
todo_flush_projects(void)
{
	u_int	i;

	for (i = 0; i < todo_pending_project_count; i++) {
		todo_send_add_project(todo_pending_projects[i]);
		free(todo_pending_projects[i]);
	}
	free(todo_pending_projects);
	todo_pending_projects = NULL;
	todo_pending_project_count = 0;
}

void
todo_add_project(const char *dir)
{
	if (todo_event == NULL) {
		todo_connect();
		if (todo_event == NULL) {
			todo_queue_project(dir);
			return;
		}
	}
	todo_send_add_project(dir);
}
