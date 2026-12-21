/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * TODO list for the side status line, from the amux-todo server.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <event.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tmux.h"
#include "todo.h"

static const char *todo_status_names[] = {
	"todo",
	"doing",
	"done"
};

const char *todo_card_kind_names[] = {
	"todo",
	"issue",
	"pr"
};

static int	todo_date_parse(const char *, int *, int *, int *);
static void	todo_today(int *, int *, int *);
static int	todo_days_in_month(int, int);
static int	todo_days_from_civil(int, int, int);

const char *todo_action_names[TODO_ACTION_COUNT] = {
	"down",
	"up",
	"left",
	"right",
	"next",
	"add",
	"quick",
	"project",
	"cycle",
	"open",
	"full",
	"back",
	"menu",
	"project_previous",
	"project_next",
	"quit",
	"settings",
	"refresh",
	"browse"
};

const char *todo_action_defaults[TODO_ACTION_COUNT][TODO_KEYS_MAX] = {
	{ "j" },
	{ "k" },
	{ "h" },
	{ "l" },
	{ "Tab" },
	{ "a" },
	{ "A" },
	{ "P" },
	{ "Space" },
	{ "Enter" },
	{ "f" },
	{ "C-]", "C-q", "M-q" },
	{ "m" },
	{ "[" },
	{ "]" },
	{ "q" },
	{ "," },
	{ "r" },
	{ "o" }
};

const char *todo_agent_names[TODO_AGENT_COUNT] = {
	"claude",
	"codex",
	"pi",
	"dsh-tui",
	"agy"
};

const char *todo_agent_display_names[TODO_AGENT_COUNT] = {
	"Claude Code",
	"Codex",
	"Pi",
	"dsh-tui",
	"Antigravity CLI"
};

struct todo_projects	 todo_projects = RB_INITIALIZER(&todo_projects);

/* Cards gathered from every project, by home column and newest AI state. */
struct todo_home_order {
	struct todo_home_item	 item;
	u_int			 column;
	u_int			 seq;
	int			 group;
	int			 deferred;
	int64_t			 when;
};

static struct todo_home_item	*todo_home_items;

static u_int			 todo_home_first[TODO_COLUMNS + 1];

struct todo_settings	 todo_settings = {
	.width_percent = TODO_WIDTH_DEFAULT,
	.title_lines = 1,
	.agent = TODO_AGENT_CLAUDE
};

struct bufferevent	*todo_event;

static struct event		 todo_retry;

static struct event		 todo_reshow_timer;

/* Set while the board unlinks a window itself, not because it closed. */
static int			 todo_unlinking;

static struct event		 todo_done_timer;

/* When todo_done_timer is armed for, 0 while it is not. */
static time_t			 todo_done_at;

/*
 * todo_open_windows_requested stays set across a reconnect, so the same
 * server does not open the same conversations twice. todo_disconnect clears
 * it while todo_open_windows_ready is 0, so a list that never came back is
 * asked for again.
 */
static int			 todo_open_windows_requested;
static int			 todo_open_windows_ready;
static struct event		 todo_open_windows_timer;

/* A conversation of an open_windows list not yet opened. */
struct todo_open_window {
	int64_t			 project_id;
	enum todo_card_kind	 kind;
	int64_t			 number;
	char			*resume;
	char			*model;
	char			*state;

	TAILQ_ENTRY(todo_open_window) entry;
};

TAILQ_HEAD(todo_open_windows, todo_open_window);

static struct todo_open_windows todo_open_windows =
    TAILQ_HEAD_INITIALIZER(todo_open_windows);
static struct event		 todo_open_windows_step;

static struct event		 todo_close_finished_timer;

struct event		 todo_spin_timer;

static int			 todo_fd = -1;

static pid_t			 todo_helper_pid = -1;

const struct todo_state_info todo_states[] = {
	{ "todo",		MSG_STATE_TODO,		TODO_ROLE_IDLE },
	{ "implementing",	MSG_STATE_IMPLEMENTING,	TODO_ROLE_ACTIVE },
	{ "done",		MSG_STATE_DONE,		TODO_ROLE_OK },
	{ "review_waiting",	MSG_STATE_REVIEW_WAITING,	TODO_ROLE_IDLE },
	{ "reviewing",		MSG_STATE_REVIEWING,	TODO_ROLE_ACTIVE },
	{ "fix_waiting",		MSG_STATE_FIX_WAITING,	TODO_ROLE_ATTENTION },
	{ "fixing",		MSG_STATE_FIXING,		TODO_ROLE_ACTIVE },
	{ "decision",		MSG_STATE_DECISION,	TODO_ROLE_ERROR },
	{ "merge_waiting",	MSG_STATE_MERGE_WAITING,	TODO_ROLE_OK },
	{ "action_needed",	MSG_STATE_ACTION_NEEDED,	TODO_ROLE_ATTENTION }
};

const struct todo_action_info todo_actions[] = {
	{ "merge",	MSG_ACTION_MERGE,	MSG_ACTION_MERGE_FAILED },
	{ "close",	MSG_ACTION_CLOSE,	MSG_ACTION_CLOSE_FAILED },
	{ "approve",	MSG_ACTION_APPROVE,	MSG_ACTION_APPROVE_FAILED }
};

/* The states the card state menu offers in each column, by number key. */
const char *todo_column_states[TODO_COLUMNS][6] = {
	{ NULL },
	{ "todo", "implementing", "done", NULL },
	{ "review_waiting", "reviewing", "fix_waiting", "fixing", "decision",
	  NULL },
	{ "merge_waiting", "action_needed", "fixing", NULL }
};

char			**todo_pending_projects;

u_int			  todo_pending_project_count;

struct todo_add_data {
	int64_t			 project_id;
};

struct todo_order {
	struct todo	*todo;
	int		 group;
	int		 deferred;
	int64_t		 when;
};

/* A card put under あとで判断, as amux-todo keeps it. */
struct todo_deferred {
	enum todo_card_kind	 kind;
	int64_t			 project_id;	/* 0 for a TODO, which moves */
	int64_t			 number;

	TAILQ_ENTRY(todo_deferred) entry;
};

TAILQ_HEAD(todo_deferreds, todo_deferred);

static struct todo_deferreds	 todo_deferreds =
    TAILQ_HEAD_INITIALIZER(todo_deferreds);

static int	todo_project_cmp(struct todo_project *, struct todo_project *);
static int	todo_conversation_index_cmp(struct todo_conversation *,
		    struct todo_conversation *);
static void	todo_schedule_retry(void);
static void	todo_disconnect(void);
static void	todo_clear(void);
static void	todo_sel_save(struct client *);
static void
todo_sel_follow(struct client *c);
static struct todo_card_state *todo_find_card_state(struct todo_project *,
		    int, int64_t);
static const char *
todo_window_ai_state(struct winlink *);
static int64_t	todo_window_ai_at(struct winlink *);
static int64_t	todo_card_ai_at(struct session *, struct todo_card *,
		    const struct github_card *);
static u_int	todo_items_count(struct todo_items *);
static int
todo_order_cmp(const void *pa, const void *pb);
static int
todo_done_cmp(const void *pa, const void *pb);
static void	todo_done_callback(int, short, void *);
static void
todo_keep_selection(int64_t, struct todo_items *, struct todo_items *);
static int
todo_selection_here(struct client *, int64_t);
static void
todo_clear_selection(int64_t, int64_t);
static int
todo_status_parse(const char *name, enum todo_status *status);
static void	todo_update(int64_t, struct json_node *);
static void	todo_card_states_update(int64_t, struct json_node *);
static void	todo_free_conversations(struct todo_project *);
static void	todo_conversations_update(int64_t, struct json_node *);
static void	todo_prune_card_states(int64_t);
static void	todo_deferred_update(struct json_node *);
static void	todo_deferred_clear(void);
static void	todo_deferred_resort(void);
static struct todo_deferred *todo_deferred_find(struct todo_card *,
		    int64_t);
static void	todo_send_deferred(struct todo_card *, int64_t, int);
static void	todo_handle_line(const char *);
static void	todo_send_open_windows(void);
static void	todo_request_open_windows(void);
static void	todo_open_windows_update(struct json_node *);
static void	todo_open_windows_next(void);
static void	todo_open_windows_step_callback(int, short, void *);
static void	todo_close_finished_soon(void);
static void	todo_close_finished_callback(int, short, void *);
static void	todo_open_windows_soon(const char *, struct event_payload *,
		    void *);
static void	todo_open_windows_callback(int, short, void *);
static void	todo_read_callback(struct bufferevent *, void *);
static void	todo_error_callback(struct bufferevent *, short, void *);
static void	todo_retry_callback(int, short, void *);
static void	todo_send_add(int64_t, const char *, const char *, int);
static void	todo_send_status(int64_t, enum todo_status);
static void	todo_send_card_state(int64_t, int, int64_t, const char *);
static void	todo_move(struct client *, int, int);
static void	todo_cycle(struct client *);
static void	todo_close_project(int64_t);
static void	todo_session_changed(const char *, struct event_payload *,
		    void *);
static void	todo_reshow_callback(int, short, void *);
static void	todo_reshow_soon(const char *, struct event_payload *,
		    void *);
static void	todo_open(struct client *, struct cmdq_item *, int);
static void	todo_back(struct client *);
static enum prompt_result todo_add_callback(struct client *, void *,
		    const char *, enum prompt_key_result);
static void	todo_add_free(void *);
static void	todo_prompt_add(struct client *);
static void	todo_quick(struct client *);
static void	todo_quick_open(int64_t);
static void	todo_window_closed(const char *, struct event_payload *,
		    void *);
static int	todo_selected_github(struct client *, struct github_card *,
		    int64_t *);
static void
todo_switch_project(struct client *c, int delta);
static enum cmd_retval cmd_todo_exec(struct cmd *, struct cmdq_item *);
static int	todo_home_order_cmp(const void *, const void *);

RB_GENERATE(todo_projects, todo_project, entry, todo_project_cmp);
RB_GENERATE(todo_conversation_index, todo_conversation, index_entry,
    todo_conversation_index_cmp);

const struct cmd_entry cmd_todo_entry = {
	.name = "todo",
	.description = "Control the TODO side status.",
	.alias = NULL,

	.args = { "", 1, -1, NULL },
	.usage = "action [state] | list | show id [--json]",

	.flags = 0,
	.exec = cmd_todo_exec
};

static int
todo_project_cmp(struct todo_project *p1, struct todo_project *p2)
{
	if (p1->project_id < p2->project_id)
		return (-1);
	if (p1->project_id > p2->project_id)
		return (1);
	return (0);
}

static int
todo_conversation_index_cmp(struct todo_conversation *tc1,
    struct todo_conversation *tc2)
{
	if (tc1->kind != tc2->kind)
		return (tc1->kind < tc2->kind ? -1 : 1);
	if (tc1->number != tc2->number)
		return (tc1->number < tc2->number ? -1 : 1);
	if (tc1->order != tc2->order)
		return (tc1->order < tc2->order ? -1 : 1);
	return (strcmp(tc1->session_id, tc2->session_id));
}

static void
todo_schedule_retry(void)
{
	struct timeval	tv = { .tv_sec = 1 };

	evtimer_add(&todo_retry, &tv);
}

/* An unlink the board makes itself is not a card window that closed. */
void
todo_set_unlinking(int unlinking)
{
	todo_unlinking = unlinking;
}

static void
todo_disconnect(void)
{
	/*
	 * A list that never came back is asked for again; one that came back is
	 * still being opened and must not be opened twice.
	 */
	if (!todo_open_windows_ready && TAILQ_EMPTY(&todo_open_windows))
		todo_open_windows_requested = 0;
	if (todo_event != NULL) {
		bufferevent_free(todo_event);
		todo_event = NULL;
	}
	if (todo_fd != -1) {
		close(todo_fd);
		todo_fd = -1;
	}
}

static void
todo_clear(void)
{
	struct todo_project	*p, *p1;
	struct todo		*t;
	struct todo_card_state	*cs;

	todo_usage_clear();
	todo_deferred_clear();
	RB_FOREACH_SAFE(p, todo_projects, &todo_projects, p1) {
		RB_REMOVE(todo_projects, &todo_projects, p);
		while (!TAILQ_EMPTY(&p->todos)) {
			t = TAILQ_FIRST(&p->todos);
			TAILQ_REMOVE(&p->todos, t, entry);
			free(t->uid);
			free(t->title);
			free(t->due);
			free(t);
		}
		while (!TAILQ_EMPTY(&p->card_states)) {
			cs = TAILQ_FIRST(&p->card_states);
			TAILQ_REMOVE(&p->card_states, cs, entry);
			free(cs->state);
			free(cs);
		}
		todo_free_conversations(p);
		free(p->home_cards);
		free(p->name);
		free(p->dir);
		free(p->agent_dir);
		free(p);
	}
}

struct todo_project *
todo_project_get(int64_t project_id)
{
	struct todo_project	*p;

	if ((p = todo_find_project(project_id)) != NULL)
		return (p);
	p = xmalloc(sizeof *p);
	p->project_id = project_id;
	p->name = NULL;
	p->dir = NULL;
	p->agent_dir = NULL;
	TAILQ_INIT(&p->todos);
	TAILQ_INIT(&p->card_states);
	TAILQ_INIT(&p->conversations);
	RB_INIT(&p->conversation_index);
	p->home_cards = NULL;
	p->home_count = 0;
	p->has_todos = 0;
	p->position = 0;
	p->archived = 0;
	RB_INSERT(todo_projects, &todo_projects, p);
	return (p);
}

struct todo_project *
todo_find_project(int64_t project_id)
{
	struct todo_project	find;

	find.project_id = project_id;
	return (RB_FIND(todo_projects, &todo_projects, &find));
}

struct session *
todo_home_session(void)
{
	struct session	*s;

	RB_FOREACH(s, sessions, &sessions) {
		if (options_get_only(s->options, "@home") != NULL)
			return (s);
	}
	return (NULL);
}

int
todo_is_home(struct session *s)
{
	return (s != NULL && options_get_only(s->options, "@home") != NULL);
}

int
todo_is_board(struct session *s)
{
	int64_t	project_id;

	return (todo_is_home(s) || todo_project_id(s, &project_id));
}

/* The project of a board session; the home is project 0, no project. */
int
todo_board_project(struct session *s, int64_t *project_id)
{
	if (todo_is_home(s)) {
		*project_id = 0;
		return (1);
	}
	return (todo_project_id(s, project_id));
}

struct session *
todo_ensure_home(void)
{
	struct session		*s;
	struct winlink		*wl;
	struct options		*oo;
	struct environ		*env;
	struct spawn_context	 sc = { 0 };
	const char		*home = find_home();
	char			*cause = NULL, *sname;
	u_int			 n;

	if ((s = todo_home_session()) != NULL)
		return (s);
	if (home == NULL)
		return (NULL);
	sname = xstrdup("home");
	for (n = 2; session_find(sname) != NULL; n++) {
		free(sname);
		xasprintf(&sname, "home-%u", n);
	}
	oo = options_create(global_s_options);
	env = environ_create();
	s = session_create(NULL, sname, home, env, oo, NULL);
	free(sname);
	options_set_string(s->options, "@home", 0, "1");

	sc.s = s;
	sc.idx = -1;
	sc.flags = SPAWN_EMPTY;
	if ((wl = spawn_window(&sc, &cause)) == NULL) {
		session_destroy(s, 0, __func__);
		free(cause);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_view", 0, "1");
	events_fire_session("session-created", s);
	server_redraw_session_group(s);
	return (s);
}

u_int
todo_column_count(struct session *s, u_int column)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (s == NULL || column >= TODO_COLUMNS)
		return (0);
	if (todo_is_home(s))
		return (todo_home_column_count(column));
	if (column != 0)
		return (github_card_count(s, column));
	if (!todo_project_id(s, &project_id))
		return (0);
	p = todo_find_project(project_id);
	if (p == NULL)
		return (0);
	return (todo_items_count(&p->todos));
}


int
todo_project_id(struct session *s, int64_t *project_id)
{
	const char		*value, *errstr;
	long long		 number;

	if (s == NULL)
		return (0);
	if (options_get_only(s->options, "@project_id") == NULL)
		return (0);
	value = options_get_string(s->options, "@project_id");
	number = strtonum(value, 0, LLONG_MAX, &errstr);
	if (errstr != NULL)
		return (0);
	*project_id = number;
	return (1);
}

void
todo_clamp_selection(struct client *c)
{
	u_int	count, max;

	count = todo_column_count(c->session, c->todo_column);
	max = count == 0 ? 0 : count - 1;
	if (c->todo_row > max)
		c->todo_row = max;
}

/* Remember the card under the cursor, so a later move can keep it selected. */
static void
todo_sel_save(struct client *c)
{
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	struct todo_home_item	 item;
	int64_t			 project_id;

	c->todo_sel_set = 0;
	if (c->session == NULL)
		return;
	if (todo_is_home(c->session)) {
		if (!todo_home_card(c->todo_column, c->todo_row, &item))
			return;
		c->todo_sel_kind = item.card.kind;
		c->todo_sel_id = item.card.id;
		c->todo_sel_project = item.project_id;
	} else if (c->todo_column == 0) {
		if (!todo_project_id(c->session, &project_id) ||
		    (p = todo_find_project(project_id)) == NULL ||
		    (t = todo_item_at(&p->todos, c->todo_row)) == NULL)
			return;
		c->todo_sel_kind = TODO_CARD_TODO;
		c->todo_sel_id = t->id;
		c->todo_sel_project = project_id;
	} else {
		if (!todo_project_id(c->session, &project_id) ||
		    !github_card_at(c->session, c->todo_column, c->todo_row,
		    &gc))
			return;
		c->todo_sel_kind = gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
		c->todo_sel_id = gc.number;
		c->todo_sel_project = project_id;
	}
	c->todo_sel_set = 1;
}

/*
 * Move the cursor back to the card it had selected, if still on the board.
 * Before the first move, remember the card under the cursor so that a change
 * which moves it is followed too.
 */
static void
todo_sel_follow(struct client *c)
{
	struct todo_project	*p = NULL;
	struct todo		*t;
	struct github_card	 gc;
	struct todo_home_item	 item;
	int64_t			 project_id;
	u_int			 row, count;

	if (c->session == NULL)
		return;
	if (!c->todo_sel_set)
		todo_sel_save(c);
	if (!c->todo_sel_set)
		return;
	if (!todo_is_home(c->session)) {
		if (c->todo_column == 0) {
			if ((p = todo_find_project(c->todo_sel_project)) == NULL)
				return;
		} else if (!todo_project_id(c->session, &project_id))
			return;
	}
	count = todo_column_count(c->session, c->todo_column);
	for (row = 0; row < count; row++) {
		if (todo_is_home(c->session)) {
			if (!todo_home_card(c->todo_column, row, &item))
				break;
			if (item.project_id == c->todo_sel_project &&
			    (int)item.card.kind == c->todo_sel_kind &&
			    item.card.id == c->todo_sel_id) {
				c->todo_row = row;
				return;
			}
		} else if (c->todo_column == 0) {
			if ((t = todo_item_at(&p->todos, row)) == NULL)
				break;
			if (c->todo_sel_kind == TODO_CARD_TODO &&
			    t->id == c->todo_sel_id) {
				c->todo_row = row;
				return;
			}
		} else {
			if (!github_card_at(c->session, c->todo_column, row,
			    &gc))
				break;
			if (c->todo_sel_kind ==
			    (gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE) &&
			    gc.number == c->todo_sel_id) {
				c->todo_row = row;
				return;
			}
		}
	}
	/* The card is gone; the next change starts from the position. */
	c->todo_sel_set = 0;
}

/* Follow the selected card when the board moves it. */
void
todo_follow_selection(struct client *c)
{
	todo_sel_follow(c);
	todo_clamp_selection(c);
}

/*
 * Move the first visible card of a column so that, when follow is set, the
 * selected card is on screen, keeping the list within its bounds. Each column
 * scrolls on its own; the offsets belong to the client, like the selection.
 */
void
todo_clamp_offset(struct client *c, struct session *s, u_int column,
    u_int count, u_int visible, int follow)
{
	u_int	*offset = &c->todo_offset[column];
	u_int	 height, i, used;

	if (visible == 0 || count == 0) {
		*offset = 0;
		return;
	}
	if (*offset >= count)
		*offset = count - 1;
	if (follow) {
		if (c->todo_row >= count)
			c->todo_row = count - 1;
		if (c->todo_row < *offset)
			*offset = c->todo_row;
		while (*offset < c->todo_row) {
			used = 0;
			for (i = *offset; i <= c->todo_row; i++) {
				used += todo_card_height(c, s, column, i);
				if (i + 1 == count && used != 0)
					used--;
				if (used > visible)
					break;
			}
			if (used <= visible)
				break;
			(*offset)++;
		}
	}

	/* The list got shorter; bring it back up while it all fits. */
	if (*offset == 0)
		return;
	used = 0;
	for (i = *offset; i < count; i++) {
		used += todo_card_height(c, s, column, i);
		if (i + 1 == count && used != 0)
			used--;
		/* Too tall to move back; skip the rest of the tail. */
		if (used > visible)
			return;
	}
	while (*offset > 0) {
		height = todo_card_height(c, s, column, *offset - 1);
		if (used + height > visible)
			break;
		used += height;
		(*offset)--;
	}
}

/* Follow each client's selection and draw, on the home cache as it is. */
static void
todo_redraw_loop(int64_t project_id, int all)
{
	struct client	*c;
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		if (!all && !todo_is_home(c->session)) {
			if (!todo_project_id(c->session, &id) ||
			    id != project_id)
				continue;
		}
		todo_follow_selection(c);
		c->flags |= CLIENT_REDRAWSTATUS;
		todo_show(c);
	}
}

void
todo_redraw(int64_t project_id, int all)
{
	todo_home_sort(all ? -1 : project_id);
	todo_redraw_loop(project_id, all);
}

/* The GitHub cards of a project changed. */
void
todo_cards_changed(int64_t project_id, int loaded)
{
	if (loaded) {
		todo_prune_card_states(project_id);
		todo_close_project(project_id);
	}
	todo_redraw(project_id, 0);
}

const struct todo_state_info *
todo_state_find(const char *name)
{
	u_int	i;

	if (name == NULL)
		return (NULL);
	for (i = 0; i < nitems(todo_states); i++) {
		if (strcmp(todo_states[i].name, name) == 0)
			return (&todo_states[i]);
	}
	return (NULL);
}

const struct todo_action_info *
todo_action_find(const char *name)
{
	u_int	i;

	if (name == NULL)
		return (NULL);
	for (i = 0; i < nitems(todo_actions); i++) {
		if (strcmp(todo_actions[i].name, name) == 0)
			return (&todo_actions[i]);
	}
	return (NULL);
}

static struct todo_card_state *
todo_find_card_state(struct todo_project *p, int is_pr, int64_t number)
{
	struct todo_card_state	*cs;

	TAILQ_FOREACH(cs, &p->card_states, entry) {
		if (cs->is_pr == is_pr && cs->number == number)
			return (cs);
	}
	return (NULL);
}

const struct todo_state_info *
todo_card_state(struct session *s, int is_pr, int64_t number,
    const char *fallback)
{
	struct todo_project	*p;
	struct todo_card_state	*cs;
	const char		*state;
	int64_t			 project_id;

	if (s != NULL && todo_project_id(s, &project_id)) {
		if ((p = todo_find_project(project_id)) != NULL &&
		    (cs = todo_find_card_state(p, is_pr, number)) != NULL)
			return (todo_state_find(cs->state));
		state = schedule_card_state(project_id, is_pr, number);
		if (state != NULL)
			return (todo_state_find(state));
	}
	return (todo_state_find(fallback));
}

/* The newest agent window of a card, not counting its shells. */
struct winlink *
todo_card_ai_window(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	**wlp, *wl = NULL;
	u_int		 i, n;

	if (s == NULL)
		return (NULL);
	n = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < n; i++) {
		if (options_get_only(wlp[i]->window->options,
		    "@card_shell") == NULL) {
			wl = wlp[i];
			break;
		}
	}
	free(wlp);
	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state") == NULL)
		return (NULL);
	return (wl);
}

/* The AI state of a window, if it is one the board shows. */
static const char *
todo_window_ai_state(struct winlink *wl)
{
	const char	*state;

	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state") == NULL)
		return (NULL);
	state = options_get_string(wl->window->options, "@ai_state");
	if (strcmp(state, "working") == 0 ||
	    strcmp(state, "waiting") == 0 ||
	    strcmp(state, "replied") == 0)
		return (state);
	return (NULL);
}

/* When the window's AI state last changed, 0 if the time is not known. */
static int64_t
todo_window_ai_at(struct winlink *wl)
{
	const char	*value;

	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state_at") == NULL)
		return (0);
	value = options_get_string(wl->window->options, "@ai_state_at");
	return (strtoll(value, NULL, 10));
}

/* The AI state of a card's newest agent, not counting its shells. */
const char *
todo_card_ai_state(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	return (todo_window_ai_state(todo_card_ai_window(s, card, gc)));
}

/* When the card's AI state last changed, 0 if the time is not known. */
static int64_t
todo_card_ai_at(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	return (todo_window_ai_at(todo_card_ai_window(s, card, gc)));
}

static u_int
todo_items_count(struct todo_items *items)
{
	struct todo	*t;
	u_int		 count = 0;

	if (items != NULL) {
		TAILQ_FOREACH(t, items, entry) {
			if (!t->hidden)
				count++;
		}
	}
	return (count);
}

struct todo *
todo_item_at(struct todo_items *items, u_int row)
{
	struct todo	*t;
	u_int		 i = 0;

	if (items == NULL)
		return (NULL);
	TAILQ_FOREACH(t, items, entry) {
		if (i == row)
			return (t->hidden ? NULL : t);
		i++;
	}
	return (NULL);
}

static void
todo_home_cache_add(struct todo_project *p, u_int column,
    struct todo_card *card, int64_t when)
{
	struct todo_home_candidate *item;

	p->home_cards = xreallocarray(p->home_cards, p->home_count + 1,
	    sizeof *p->home_cards);
	item = &p->home_cards[p->home_count++];
	item->column = column;
	item->project_id = p->project_id;
	item->card = *card;
	item->group = 0;
	item->when = when;
}

static int
todo_home_order_cmp(const void *a0, const void *b0)
{
	const struct todo_home_order	*a = a0, *b = b0;

	if (a->column != b->column)
		return (a->column < b->column ? -1 : 1);
	if (a->deferred != b->deferred)
		return (a->deferred ? 1 : -1);
	if (a->group != b->group)
		return (a->group < b->group ? -1 : 1);
	if (a->when != b->when)
		return (a->when > b->when ? -1 : 1);
	if (a->seq != b->seq)
		return (a->seq < b->seq ? -1 : 1);
	if (a->item.card.id != b->item.card.id)
		return (a->item.card.id > b->item.card.id ? -1 : 1);
	return (0);
}

/* Gather the cards one project offers to the home. */
static void
todo_home_collect(struct todo_project *p, struct session *s)
{
	struct todo		*t;
	struct github_card	*cards, gc;
	struct todo_card	 card;
	struct winlink		*wl;
	const struct todo_state_info *info;
	const char		*ai;
	u_int			 c, row, ncards;

	p->home_count = 0;
	if (s == NULL)
		return;
	TAILQ_FOREACH(t, &p->todos, entry) {
		card.kind = TODO_CARD_TODO;
		card.id = t->id;
		wl = todo_card_ai_window(s, &card, NULL);
		ai = todo_window_ai_state(wl);
		if (ai == NULL || (strcmp(ai, "waiting") != 0 &&
		    strcmp(ai, "replied") != 0))
			continue;
		if (t->status == TODO_STATUS_DONE)
			continue;
		todo_home_cache_add(p, 0, &card, todo_window_ai_at(wl));
	}
	for (c = 1; c < TODO_COLUMNS; c++) {
		ncards = github_cards_column(s, c, &cards);
		for (row = 0; row < ncards; row++) {
			gc = cards[row];
			card.kind = gc.is_pr ? TODO_CARD_PR :
			    TODO_CARD_ISSUE;
			card.id = gc.number;
			wl = todo_card_ai_window(s, &card, &gc);
			ai = todo_window_ai_state(wl);
			if (ai == NULL || (strcmp(ai, "waiting") != 0 &&
			    strcmp(ai, "replied") != 0))
				continue;
			info = todo_card_state(s, gc.is_pr, gc.number,
			    gc.state);
			if (info != NULL &&
			    strcmp(info->name, "done") == 0)
				continue;
			todo_home_cache_add(p, c, &card,
			    todo_window_ai_at(wl));
		}
		free(cards);
	}
}

static void
todo_home_collect_project(int64_t project_id)
{
	struct todo_project	*p;

	if ((p = todo_find_project(project_id)) == NULL)
		return;
	if (project_id < 1 || p->archived || p->name == NULL ||
	    *p->name == '\0') {
		p->home_count = 0;
		return;
	}
	todo_home_collect(p, todo_project_session(project_id));
}

static void
todo_home_collect_all(void)
{
	struct todo_project	**projects, *p;
	u_int			 nprojects, i;

	RB_FOREACH(p, todo_projects, &todo_projects)
		p->home_count = 0;
	nprojects = todo_ordered_projects(&projects);
	for (i = 0; i < nprojects; i++)
		todo_home_collect(projects[i],
		    todo_project_session(projects[i]->project_id));
	free(projects);
}

/* Add the TODOs of no project to the list, in their board order. */
static void
todo_home_build_todos(struct todo_home_order *list, u_int *kp)
{
	struct todo_project	*p;
	struct todo		*t;
	struct todo_card	 card;
	struct session		*home = todo_home_session();
	u_int			 k = *kp;

	if ((p = todo_find_project(0)) == NULL)
		return;
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->hidden)
			continue;
		card.kind = TODO_CARD_TODO;
		card.id = t->id;
		list[k].item.project_id = 0;
		list[k].item.card = card;
		list[k].column = 0;
		list[k].seq = k;
		list[k].deferred = todo_card_deferred(&card, 0);
		if (t->status != TODO_STATUS_DONE &&
		    todo_card_ai_state(home, &card, NULL) != NULL) {
			list[k].group = 0;
			list[k].when = todo_card_ai_at(home, &card, NULL);
		} else {
			list[k].group = 1;
			list[k].when = 0;
		}
		k++;
	}
	*kp = k;
}

/* Join the project caches in tab order, then sort and split into columns. */
static void
todo_home_build(void)
{
	struct todo_home_order	*list;
	struct todo_home_candidate *candidate;
	struct todo_project	**projects, *p;
	struct todo_project	*zero;
	u_int			 n = 0, i, j, k = 0, c, nprojects;

	nprojects = todo_ordered_projects(&projects);
	for (i = 0; i < nprojects; i++)
		n += projects[i]->home_count;
	if ((zero = todo_find_project(0)) != NULL)
		n += todo_items_count(&zero->todos);
	list = xcalloc(n == 0 ? 1 : n, sizeof *list);
	todo_home_build_todos(list, &k);
	for (i = 0; i < nprojects; i++) {
		p = projects[i];
		for (j = 0; j < p->home_count; j++) {
			candidate = &p->home_cards[j];
			list[k].item.project_id = candidate->project_id;
			list[k].item.card = candidate->card;
			list[k].column = candidate->column;
			list[k].seq = k;
			list[k].group = candidate->group;
			list[k].deferred = todo_card_deferred(&candidate->card,
			    candidate->project_id);
			list[k].when = candidate->when;
			k++;
		}
	}
	free(projects);
	if (n != 0)
		qsort(list, n, sizeof *list, todo_home_order_cmp);

	free(todo_home_items);
	todo_home_items = xcalloc(n == 0 ? 1 : n, sizeof *todo_home_items);
	i = 0;
	for (c = 0; c < TODO_COLUMNS; c++) {
		todo_home_first[c] = i;
		while (i < n && list[i].column == c) {
			todo_home_items[i] = list[i].item;
			i++;
		}
	}
	todo_home_first[TODO_COLUMNS] = i;
	free(list);
}

/*
 * Gather the cards waiting or replied from one project, or every project for
 * a negative id, newest AI state first. Only a changed project is gathered
 * again: drawing and moving the cursor use the list.
 */
void
todo_home_sort(int64_t project_id)
{
	struct todo_project *p;

	if ((p = todo_find_project(0)) != NULL)
		todo_sort_todos(todo_home_session(), p);

	if (project_id < 0)
		todo_home_collect_all();
	else if (project_id > 0)
		todo_home_collect_project(project_id);

	todo_home_build();
}

u_int
todo_home_column_count(u_int column)
{
	if (column >= TODO_COLUMNS)
		return (0);
	return (todo_home_first[column + 1] - todo_home_first[column]);
}

int
todo_home_card(u_int column, u_int row, struct todo_home_item *out)
{
	if (row >= todo_home_column_count(column))
		return (0);
	if (out != NULL)
		*out = todo_home_items[todo_home_first[column] + row];
	return (1);
}


static int
todo_order_cmp(const void *pa, const void *pb)
{
	const struct todo_order	*a = pa, *b = pb;

	/* A hidden TODO goes last: todo_items_count and todo_item_at need it. */
	if (a->todo->hidden != b->todo->hidden)
		return (a->todo->hidden ? 1 : -1);
	if (a->deferred != b->deferred)
		return (a->deferred ? 1 : -1);
	if (a->group != b->group)
		return (a->group < b->group ? -1 : 1);
	if (a->when != b->when)
		return (a->when > b->when ? -1 : 1);
	if (a->todo->id != b->todo->id)
		return (a->todo->id > b->todo->id ? -1 : 1);
	return (0);
}

/* Rank done TODOs by when they were done, the newest first. */
static int
todo_done_cmp(const void *pa, const void *pb)
{
	const struct todo	*a = *(struct todo * const *)pa;
	const struct todo	*b = *(struct todo * const *)pb;

	if (a->updated_at != b->updated_at)
		return (a->updated_at > b->updated_at ? -1 : 1);
	if (a->id != b->id)
		return (a->id > b->id ? -1 : 1);
	return (0);
}

/* Whether a client on the board of a project has one of its TODOs selected. */
static int
todo_selection_here(struct client *c, int64_t project_id)
{
	int64_t	id;

	if (c->session == NULL)
		return (0);
	if (!todo_board_project(c->session, &id) || id != project_id)
		return (0);
	return (c->todo_sel_set && c->todo_sel_kind == TODO_CARD_TODO &&
	    c->todo_sel_project == project_id);
}

/* A TODO done behind the board leaves the cursor where the client left it. */
static void
todo_clear_selection(int64_t project_id, int64_t id)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (!todo_selection_here(c, project_id))
			continue;
		if (!c->todo_touched || c->todo_sel_id == id)
			c->todo_sel_set = 0;
	}
}

/*
 * Keep the cursor on the TODO a client chose when it stays on the board with
 * the same status. A client that has not pressed a key keeps the cursor at its
 * row, and a GitHub card is left to its own selection.
 */
static void
todo_keep_selection(int64_t project_id, struct todo_items *old,
    struct todo_items *new)
{
	struct client	*c;
	struct todo	*before, *after;

	TAILQ_FOREACH(c, &clients, entry) {
		if (!todo_selection_here(c, project_id))
			continue;
		if (c->todo_touched) {
			before = todo_item_find(old, c->todo_sel_id);
			after = todo_item_find(new, c->todo_sel_id);
			if (before != NULL && after != NULL &&
			    before->status == after->status)
				continue;
		}
		c->todo_sel_set = 0;
	}
}

/*
 * Put the TODOs in the order the board shows them. Done TODOs past
 * todo_done_limit or todo_done_hours old are hidden and go last; a visible
 * done TODO that ages out arms todo_done_timer for the earliest of them.
 */
void
todo_sort_todos(struct session *s, struct todo_project *p)
{
	struct todo_order	*order;
	struct todo		**done;
	struct todo		*t;
	struct todo_card	 card;
	struct timeval		 tv;
	time_t			 now = time(NULL), expire, earliest = 0;
	u_int			 n = 0, nd = 0, i;
	int			 is_done, has_ai, arm = 0;

	TAILQ_FOREACH(t, &p->todos, entry) {
		t->hidden = 0;
		n++;
		if (t->status == TODO_STATUS_DONE)
			nd++;
	}
	if (n == 0)
		return;

	if (nd > 0) {
		done = xcalloc(nd, sizeof *done);
		i = 0;
		TAILQ_FOREACH(t, &p->todos, entry) {
			if (t->status == TODO_STATUS_DONE)
				done[i++] = t;
		}
		qsort(done, nd, sizeof *done, todo_done_cmp);
		for (i = 0; i < nd; i++) {
			t = done[i];
			if (todo_settings.done_limit > 0 &&
			    i >= todo_settings.done_limit)
				t->hidden = 1;
			if (todo_settings.done_hours == 0)
				continue;
			expire = t->updated_at +
			    (time_t)todo_settings.done_hours * 3600;
			if (expire <= now)
				t->hidden = 1;
			else if (!t->hidden && (!arm || expire < earliest)) {
				earliest = expire;
				arm = 1;
			}
		}
		free(done);
	}

	order = xcalloc(n, sizeof *order);
	i = 0;
	TAILQ_FOREACH(t, &p->todos, entry) {
		card.kind = TODO_CARD_TODO;
		card.id = t->id;
		has_ai = (todo_card_ai_state(s, &card, NULL) != NULL);
		is_done = (t->status == TODO_STATUS_DONE);
		order[i].todo = t;
		order[i].deferred = todo_card_deferred(&card, p->project_id);
		if (t->hidden)
			order[i].group = 4;
		else if (has_ai && !is_done) {
			order[i].group = 0;
			order[i].when = todo_card_ai_at(s, &card, NULL);
		} else if (is_done)
			order[i].group = 3;
		else if (t->status == TODO_STATUS_DOING)
			order[i].group = 1;
		else
			order[i].group = 2;
		i++;
	}
	qsort(order, n, sizeof *order, todo_order_cmp);
	while (!TAILQ_EMPTY(&p->todos)) {
		t = TAILQ_FIRST(&p->todos);
		TAILQ_REMOVE(&p->todos, t, entry);
	}
	for (i = 0; i < n; i++)
		TAILQ_INSERT_TAIL(&p->todos, order[i].todo, entry);
	free(order);

	if (arm && (!evtimer_pending(&todo_done_timer, NULL) ||
	    earliest < todo_done_at)) {
		todo_done_at = earliest;
		tv.tv_sec = earliest - now;
		tv.tv_usec = 0;
		evtimer_add(&todo_done_timer, &tv);
	}
}

/* Re-sort every project, e.g. when a done TODO ages out or settings change. */
void
todo_sort_all(void)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects)
		todo_sort_todos(todo_project_session(p->project_id), p);
	todo_redraw(0, 1);
}

static void
todo_done_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	todo_done_at = 0;
	todo_sort_all();
}

/*
 * Where a GitHub card sits in its column: 0 with an AI state, 1 作業中,
 * 2 未着手, 3 完了. For 0, *ai_at is when the AI state last changed.
 */
int
todo_github_order(struct session *s, const struct github_card *card,
    int64_t *ai_at)
{
	struct todo_card		 tc;
	const struct todo_state_info	*info;
	int				 done, has_ai;

	tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	tc.id = card->number;
	info = todo_card_state(s, card->is_pr, card->number, card->state);
	done = (info != NULL && strcmp(info->name, "done") == 0);
	*ai_at = 0;
	has_ai = (todo_card_ai_state(s, &tc, card) != NULL);
	if (has_ai && !done) {
		*ai_at = todo_card_ai_at(s, &tc, card);
		return (0);
	}
	if (done)
		return (3);
	if (info != NULL &&
	    (strcmp(info->name, "implementing") == 0 ||
	    strcmp(info->name, "reviewing") == 0 ||
	    strcmp(info->name, "fixing") == 0))
		return (1);
	return (2);
}

static void
todo_ai_working(struct session *s, struct window *w)
{
	struct todo_project	*p;
	struct todo		*t;
	struct todo_card	 card;
	int64_t			 project_id;

	if (s == NULL || w == NULL || !todo_board_project(s, &project_id))
		return;
	if (!todo_window_card(w, &card) || card.kind != TODO_CARD_TODO)
		return;
	if ((p = todo_find_project(project_id)) == NULL)
		return;
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id == card.id)
			break;
	}
	if (t == NULL || t->status != TODO_STATUS_TODO)
		return;
	t->status = TODO_STATUS_DOING;
	todo_send_status(t->id, t->status);
}

/*
 * Put the board in the order a state gives it, without an event for the
 * schedules to answer: an interrupted turn, or a state restored at restart.
 */
void
todo_ai_state_reflect(struct session *s, struct window *w)
{
	struct todo_project	*p;
	struct session		*target = s;
	const char		*value;
	int64_t			 project_id;

	if (w != NULL &&
	    options_get_only(w->options, "@card_project") != NULL) {
		value = options_get_string(w->options, "@card_project");
		project_id = strtoll(value, NULL, 10);
		if (project_id == 0)
			target = todo_home_session();
		else
			target = todo_project_session(project_id);
		if (target == NULL)
			target = s;
	}
	if (target == NULL || !todo_board_project(target, &project_id))
		return;
	if ((p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(target, p);
	github_cards_resort(project_id);
	todo_redraw(project_id, 0);
	todo_open_windows_changed();
}

/* The AI state of a card changed: put the columns in order again. */
void
todo_ai_state_changed(struct session *s, struct window *w, const char *state)
{
	int64_t	project_id;

	if (s == NULL || !todo_board_project(s, &project_id))
		return;
	if (state != NULL && strcmp(state, "working") == 0)
		todo_ai_working(s, w);
	else
		todo_close_finished_soon();
	todo_ai_state_reflect(s, w);
}

static int
todo_status_parse(const char *name, enum todo_status *status)
{
	if (strcmp(name, "todo") == 0)
		*status = TODO_STATUS_TODO;
	else if (strcmp(name, "doing") == 0)
		*status = TODO_STATUS_DOING;
	else if (strcmp(name, "done") == 0)
		*status = TODO_STATUS_DONE;
	else
		return (-1);
	return (0);
}

struct session *
todo_project_session(int64_t project_id)
{
	struct session	*s;
	int64_t		 id;

	RB_FOREACH(s, sessions, &sessions) {
		if (todo_project_id(s, &id) && id == project_id)
			return (s);
	}
	return (NULL);
}

int
todo_project_id_by_name(const char *name, int64_t *project_id)
{
	struct todo_project	*p;

	if (name == NULL)
		return (0);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (!p->archived && p->name != NULL &&
		    strcmp(p->name, name) == 0) {
			*project_id = p->project_id;
			return (1);
		}
	}
	return (0);
}

int
todo_project_is_named(int64_t project_id, const char *name)
{
	struct todo_project	*p;

	if (name == NULL || (p = todo_find_project(project_id)) == NULL ||
	    p->archived)
		return (0);
	return (p->name != NULL && strcmp(p->name, name) == 0);
}

struct todo_project *
todo_find_project_dir(const char *dir)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->dir != NULL && !p->archived && strcmp(p->dir, dir) == 0)
			return (p);
	}
	return (NULL);
}

struct session *
todo_ensure_session(int64_t project_id, const char *name, const char *dir)
{
	struct session		*s;
	struct winlink		*wl;
	struct options		*oo;
	struct environ		*env;
	struct spawn_context	 sc = { 0 };
	char			*cause = NULL, *base, *sname;
	u_int			 n;

	if (project_id < 1 || *name == '\0' || *dir == '\0')
		return (NULL);
	if ((s = todo_project_session(project_id)) != NULL)
		return (s);
	if ((base = clean_name(name, 0)) == NULL)
		return (NULL);
	sname = xstrdup(base);
	for (n = 2; session_find(sname) != NULL; n++) {
		free(sname);
		xasprintf(&sname, "%s-%u", base, n);
	}
	free(base);

	oo = options_create(global_s_options);
	env = environ_create();
	s = session_create(NULL, sname, dir, env, oo, NULL);
	free(sname);
	options_set_string(s->options, "@project_id", 0, "%lld",
	    (long long)project_id);

	sc.s = s;
	sc.idx = -1;
	sc.flags = SPAWN_EMPTY;
	if ((wl = spawn_window(&sc, &cause)) == NULL) {
		session_destroy(s, 0, __func__);
		free(cause);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_view", 0, "1");
	events_fire_session("session-created", s);
	server_redraw_session_group(s);
	return (s);
}

struct todo *
todo_item_find(struct todo_items *items, int64_t id)
{
	struct todo	*t;

	TAILQ_FOREACH(t, items, entry) {
		if (t->id == id)
			return (t);
	}
	return (NULL);
}

/*
 * A TODO that moved into a project takes the window the home had for it.
 * Until the project has a session, it stays on the home.
 */
static void
todo_move_windows(int64_t project_id, struct todo_items *todos)
{
	struct session		*home = todo_home_session(), *s;
	struct winlink		*wl, *wl1;
	struct todo_card	 card;
	struct client		*c;
	const char		*value;
	int			 used;

	if (project_id < 1 || home == NULL)
		return;
	if ((s = todo_project_session(project_id)) == NULL)
		return;
	RB_FOREACH_SAFE(wl, winlinks, &home->windows, wl1) {
		if (!todo_window_card(wl->window, &card) ||
		    card.kind != TODO_CARD_TODO)
			continue;
		if (options_get_only(wl->window->options,
		    "@card_project") == NULL)
			continue;
		value = options_get_string(wl->window->options,
		    "@card_project");
		if (strtoll(value, NULL, 10) != 0)
			continue;
		if (todo_item_find(todos, card.id) == NULL)
			continue;
		if (todo_link_window(s, wl) == NULL)
			continue;
		options_set_string(wl->window->options, "@card_project", 0,
		    "%lld", (long long)project_id);
		used = (wl == home->curw);
		TAILQ_FOREACH(c, &clients, entry) {
			if ((c->flags & CLIENT_TODO_WINDOW) &&
			    c->todo_window == wl->window->id) {
				used = 1;
				break;
			}
		}
		if (used)
			continue;
		todo_set_unlinking(1);
		server_unlink_window(home, wl);
		todo_set_unlinking(0);
	}
}

static void
todo_update(int64_t project_id, struct json_node *todos)
{
	struct todo_project	*p;
	struct todo_items	 new_todos;
	struct todo		*todo, *todo1;
	struct json_node	*node;
	const char		*title, *status, *due, *uid;
	int64_t			 id, updated_at = 0;
	enum todo_status	 st;

	p = todo_project_get(project_id);
	TAILQ_INIT(&new_todos);
	for (node = json_array_first(todos); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_number(node, "id", &id, NULL) != 0)
			continue;
		if (json_find_string(node, "title", &title, NULL) != 0)
			continue;
		if (json_find_string(node, "status", &status, NULL) != 0)
			continue;
		if (todo_status_parse(status, &st) != 0)
			continue;
		if (json_find_number(node, "updated_at", &updated_at,
		    NULL) != 0)
			updated_at = 0;

		todo = xmalloc(sizeof *todo);
		todo->id = id;
		todo->uid = NULL;
		if (json_find_string(node, "uid", &uid, NULL) == 0 && *uid != '\0')
			todo->uid = json_decode_string(uid);
		todo->title = json_decode_string(title);
		todo->status = st;
		todo->due = NULL;
		if (json_find_string(node, "due", &due, NULL) == 0)
			todo->due = json_decode_string(due);
		todo->updated_at = updated_at;
		todo->hidden = 0;
		TAILQ_INSERT_TAIL(&new_todos, todo, entry);
	}
	todo_keep_selection(project_id, &p->todos, &new_todos);
	if (p->has_todos)
		todo_pending_todos_updated(project_id, &p->todos, &new_todos);
	TAILQ_FOREACH_SAFE(todo, &p->todos, entry, todo1) {
		TAILQ_REMOVE(&p->todos, todo, entry);
		free(todo->uid);
		free(todo->title);
		free(todo->due);
		free(todo);
	}
	TAILQ_CONCAT(&p->todos, &new_todos, entry);
	p->has_todos = 1;
	todo_move_windows(project_id, &p->todos);
	todo_sort_todos(project_id == 0 ? todo_home_session() :
	    todo_project_session(project_id), p);
	schedule_todos_changed(project_id);
	todo_close_project(project_id);
	/* Rebuild the cache before A follows the new TODO on the home. */
	todo_home_sort(project_id);
	todo_quick_open(project_id);
	todo_redraw_loop(project_id, 0);
}

static void
todo_card_states_update(int64_t project_id, struct json_node *states)
{
	struct todo_project	*p = todo_project_get(project_id);
	struct todo_card_state	*cs, *cs1;
	struct json_node	*node;
	const char		*kind, *state;
	int64_t			 number;

	TAILQ_FOREACH_SAFE(cs, &p->card_states, entry, cs1) {
		TAILQ_REMOVE(&p->card_states, cs, entry);
		free(cs->state);
		free(cs);
	}
	for (node = json_array_first(states); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0 ||
		    json_find_string(node, "state", &state, NULL) != 0)
			continue;
		cs = xmalloc(sizeof *cs);
		if (strcmp(kind, "pr") == 0)
			cs->is_pr = 1;
		else if (strcmp(kind, "issue") == 0)
			cs->is_pr = 0;
		else {
			free(cs);
			continue;
		}
		cs->number = number;
		cs->state = json_decode_string(state);
		TAILQ_INSERT_TAIL(&p->card_states, cs, entry);
	}
	github_cards_resort(project_id);
	todo_redraw(project_id, 0);
}

static void
todo_free_conversations(struct todo_project *p)
{
	struct todo_conversation	*tc;

	while ((tc = TAILQ_FIRST(&p->conversations)) != NULL) {
		TAILQ_REMOVE(&p->conversations, tc, entry);
		free(tc->model);
		free(tc->session_id);
		free(tc->title);
		free(tc->started_by);
		free(tc);
	}
	RB_INIT(&p->conversation_index);
}

static void
todo_conversations_update(int64_t project_id, struct json_node *array)
{
	struct todo_project		*p = todo_project_get(project_id);
	struct todo_conversation	*tc;
	struct json_node		*node;
	const char			*kind, *session_id, *title, *agent;
	const char			*started_by, *model;
	enum todo_agent			 a;
	int64_t				 number, created_at, order;
	u_int				 i;

	todo_free_conversations(p);
	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0 ||
		    json_find_string(node, "session_id", &session_id,
		    NULL) != 0 ||
		    json_find_number(node, "created_at", &created_at,
		    NULL) != 0)
			continue;
		for (i = 0; i < nitems(todo_card_kind_names); i++) {
			if (strcmp(kind, todo_card_kind_names[i]) == 0)
				break;
		}
		if (i == nitems(todo_card_kind_names))
			continue;
		tc = xcalloc(1, sizeof *tc);
		tc->kind = i;
		tc->number = number;
		tc->agent = TODO_AGENT_CLAUDE;
		if (json_find_string(node, "agent", &agent, NULL) == 0) {
			for (a = 0; a < TODO_AGENT_COUNT; a++) {
				if (strcmp(agent, todo_agent_names[a]) == 0) {
					tc->agent = a;
					break;
				}
			}
		}
		tc->session_id = json_decode_string(session_id);
		if (json_find_string(node, "model", &model, NULL) == 0 &&
		    *model != '\0')
			tc->model = json_decode_string(model);
		if (json_find_string(node, "title", &title, NULL) == 0)
			tc->title = json_decode_string(title);
		if (json_find_string(node, "started_by", &started_by, NULL) == 0)
			tc->started_by = json_decode_string(started_by);
		tc->created_at = created_at;
		tc->order = 0;
		if (json_find_number(node, "order", &order, NULL) == 0)
			tc->order = order;
		TAILQ_INSERT_TAIL(&p->conversations, tc, entry);
		RB_INSERT(todo_conversation_index, &p->conversation_index, tc);
	}
	/* A TODO's conversations can be in any project: redraw every board. */
	todo_redraw(0, 1);
}

/* Drop the states of cards that amux-github no longer has on the board. */
static void
todo_prune_card_states(int64_t project_id)
{
	struct todo_project	*p = todo_find_project(project_id);
	struct todo_card_state	*cs, *cs1;

	if (p == NULL)
		return;
	TAILQ_FOREACH_SAFE(cs, &p->card_states, entry, cs1) {
		if (github_card_exists_project(project_id, cs->is_pr,
		    cs->number))
			continue;
		todo_send_card_state(project_id, cs->is_pr, cs->number, NULL);
		TAILQ_REMOVE(&p->card_states, cs, entry);
		free(cs->state);
		free(cs);
	}
}

static void
todo_deferred_clear(void)
{
	struct todo_deferred	*d;

	while ((d = TAILQ_FIRST(&todo_deferreds)) != NULL) {
		TAILQ_REMOVE(&todo_deferreds, d, entry);
		free(d);
	}
}

static struct todo_deferred *
todo_deferred_find(struct todo_card *card, int64_t project_id)
{
	struct todo_deferred	*d;
	int64_t			 at;

	at = (card->kind == TODO_CARD_TODO) ? 0 : project_id;
	TAILQ_FOREACH(d, &todo_deferreds, entry) {
		if (d->kind == card->kind && d->project_id == at &&
		    d->number == card->id)
			return (d);
	}
	return (NULL);
}

int
todo_card_deferred(struct todo_card *card, int64_t project_id)
{
	return (todo_deferred_find(card, project_id) != NULL);
}

/* Put every column in order again after a card went under あとで判断. */
static void
todo_deferred_resort(void)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		github_cards_resort(p->project_id);
		todo_sort_todos(todo_project_session(p->project_id), p);
	}
}

static void
todo_deferred_update(struct json_node *cards)
{
	struct todo_deferred	*d;
	struct json_node	*node;
	const char		*kind;
	int64_t			 project_id, number;
	u_int			 i;

	todo_deferred_clear();
	for (node = json_array_first(cards); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "project_id", &project_id,
		    NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0)
			continue;
		for (i = 0; i < nitems(todo_card_kind_names); i++) {
			if (strcmp(kind, todo_card_kind_names[i]) == 0)
				break;
		}
		if (i == nitems(todo_card_kind_names))
			continue;
		d = xcalloc(1, sizeof *d);
		d->kind = i;
		d->project_id = (i == TODO_CARD_TODO) ? 0 : project_id;
		d->number = number;
		TAILQ_INSERT_TAIL(&todo_deferreds, d, entry);
	}
	todo_deferred_resort();
	todo_redraw(0, 1);
}

/*
 * Take the conversations of a list to open, in its order. They are opened
 * from the event loop one at a time, not here: opening all of them would
 * keep the loop from replying for longer than it may. A project with no
 * session has nothing to open in and is skipped when its turn comes.
 */
static void
todo_open_windows_update(struct json_node *array)
{
	struct json_node	*node;
	struct todo_open_window	*ow;
	const char	*agent, *kind, *session, *state, *model;
	int64_t		 project_id, number;
	u_int		 i;

	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_number(node, "project_id", &project_id, NULL) != 0 ||
		    json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0 ||
		    json_find_string(node, "agent", &agent, NULL) != 0 ||
		    json_find_string(node, "resume_id", &session, NULL) != 0)
			continue;
		for (i = 0; i < nitems(todo_card_kind_names); i++) {
			if (strcmp(kind, todo_card_kind_names[i]) == 0)
				break;
		}
		if (i == nitems(todo_card_kind_names) ||
		    strcmp(agent, todo_agent_names[TODO_AGENT_CLAUDE]) != 0 ||
		    *session == '\0')
			continue;
		ow = xcalloc(1, sizeof *ow);
		ow->project_id = project_id;
		ow->kind = i;
		ow->number = number;
		ow->resume = json_decode_string(session);
		model = NULL;
		if (json_find_string(node, "model", &model, NULL) == 0 &&
		    *model != '\0')
			ow->model = json_decode_string(model);
		state = NULL;
		if (json_find_string(node, "state", &state, NULL) == 0)
			ow->state = xstrdup(state);
		TAILQ_INSERT_TAIL(&todo_open_windows, ow, entry);
	}
	/*
	 * The list is opened again, so what is open is not known until this
	 * drains: a half-open list must not be sent.
	 */
	todo_open_windows_ready = 0;
	todo_open_windows_next();
}

/* Open the next held conversation from the event loop. */
static void
todo_open_windows_next(void)
{
	struct timeval	tv = { 0, 0 };

	if (evtimer_pending(&todo_open_windows_step, NULL))
		return;
	evtimer_add(&todo_open_windows_step, &tv);
}

static void
todo_open_windows_step_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct todo_open_window	*ow;
	const char		*prompt;

	if ((ow = TAILQ_FIRST(&todo_open_windows)) != NULL) {
		TAILQ_REMOVE(&todo_open_windows, ow, entry);
		prompt = (ow->state != NULL &&
		    strcmp(ow->state, "working") == 0) ?
		    TODO_OPEN_WINDOWS_RESUME : NULL;
		todo_reopen_card(ow->project_id, ow->kind, ow->number, prompt,
		    ow->resume, ow->model, ow->state);
		free(ow->resume);
		free(ow->model);
		free(ow->state);
		free(ow);
	}
	if (!TAILQ_EMPTY(&todo_open_windows)) {
		todo_open_windows_next();
		return;
	}
	/* Nothing left to open, so the list of what is open now is complete. */
	todo_open_windows_ready = 1;
	todo_open_windows_changed();
	todo_close_finished_soon();
}

static void
todo_handle_line(const char *line)
{
	struct json_node	*root, *array, *node, *project;
	struct client		*c, *c1;
	const char		*event;
	int64_t			 project_id;

	/* A conversation's title is null until its first prompt. */
	if ((root = json_parse_extended(line, NULL)) == NULL)
		return;

	if (json_find_string(root, "event", &event, NULL) == 0) {
		if (strcmp(event, "todos") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "todos", &array, NULL) == 0)
			todo_update(project_id, array);
		else if (strcmp(event, "projects") == 0 &&
		    json_find_array(root, "projects", &array, NULL) == 0) {
			for (node = json_array_first(array); node != NULL;
			    node = json_array_next(node))
				todo_project_update(node);
			/*
			 * At server start the client can attach before the
			 * project sessions exist.
			 */
			TAILQ_FOREACH_SAFE(c, &clients, entry, c1)
				todo_open_home(c);
			todo_redraw(0, 1);
			/*
			 * The project sessions exist now. Ask for what to
			 * open again once, so a reconnect does not open them a
			 * second time; todo_disconnect clears the request while
			 * nothing came back. A list already opened is sent again
			 * here for a reconnect that missed the send.
			 */
			if (!todo_open_windows_requested) {
				todo_open_windows_requested = 1;
				todo_request_open_windows();
			} else
				todo_open_windows_changed();
		} else if (strcmp(event, "open_windows") == 0 &&
		    json_find_array(root, "windows", &array, NULL) == 0)
			todo_open_windows_update(array);
		else if (strcmp(event, "candidates") == 0 &&
		    json_find_array(root, "candidates", &array, NULL) == 0) {
			todo_candidates_update(array);
			todo_first_picker();
		} else if (strcmp(event, "card_states") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "states", &array, NULL) == 0) {
			todo_card_states_update(project_id, array);
		} else if (strcmp(event, "deferred") == 0 &&
		    json_find_array(root, "cards", &array, NULL) == 0)
			todo_deferred_update(array);
		else if (strcmp(event, "conversations") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "conversations", &array,
		    NULL) == 0)
			todo_conversations_update(project_id, array);
		else if (strcmp(event, "usage") == 0)
			todo_usage_update(root);
	} else if (json_find_object(root, "project", &project, NULL) == 0) {
		todo_project_update(project);
		todo_redraw(0, 1);
	}
	json_destroy_node(root);
}

static void
todo_read_callback(__unused struct bufferevent *bufev, __unused void *data)
{
	char	*line;

	for (;;) {
		line = evbuffer_readln(todo_event->input, NULL, EVBUFFER_EOL_LF);
		if (line == NULL)
			break;
		todo_handle_line(line);
		free(line);
	}
}

static void
todo_error_callback(__unused struct bufferevent *bufev,
    __unused short what, __unused void *data)
{
	todo_disconnect();
	todo_clear();
	todo_redraw(0, 1);
	todo_schedule_retry();
}

void
todo_connect(void)
{
	struct sockaddr_un	sa;
	const char		*slash;
	char			*path;
	int			 fd;

	if (todo_event != NULL)
		return;
	if (socket_path == NULL ||
	    (slash = strrchr(socket_path, '/')) == NULL)
		goto fail;
	xasprintf(&path, "%.*s/todo.sock", (int)(slash - socket_path),
	    socket_path);

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (strlcpy(sa.sun_path, path, sizeof sa.sun_path) >=
	    sizeof sa.sun_path)
		goto fail_free;

	if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		goto fail_free;
	setblocking(fd, 0);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == -1 &&
	    errno != EINPROGRESS) {
		close(fd);
		goto fail_free;
	}

	todo_fd = fd;
	todo_event = bufferevent_new(fd, todo_read_callback, NULL,
	    todo_error_callback, NULL);
	if (todo_event == NULL) {
		close(fd);
		todo_fd = -1;
		goto fail_free;
	}
	bufferevent_enable(todo_event, EV_READ|EV_WRITE);
	todo_helper_pid = -1;
	todo_send("{\"op\":\"subscribe\"}\n");
	todo_flush_projects();

	free(path);
	return;

fail_free:
	free(path);
fail:
	todo_schedule_retry();
}

static void
todo_retry_callback(__unused int fd, __unused short events, __unused void *data)
{
	todo_connect();
	if (todo_event == NULL)
		todo_helper_pid = todo_spawn_helper("amux-todo");
}

static int
todo_days_in_month(int year, int month)
{
	static const int	days[] = { 31, 28, 31, 30, 31, 30,
				    31, 31, 30, 31, 30, 31 };
	int			leap;

	if (month < 1 || month > 12)
		return (0);
	if (month != 2)
		return (days[month - 1]);
	leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
	return (leap ? 29 : 28);
}

static int
todo_date_parse(const char *text, int *yearp, int *monthp, int *dayp)
{
	int	i, year, month, day;

	if (text == NULL || strlen(text) != 10 || text[4] != '-' ||
	    text[7] != '-')
		return (0);
	for (i = 0; i < 10; i++) {
		if (i == 4 || i == 7)
			continue;
		if (text[i] < '0' || text[i] > '9')
			return (0);
	}
	year = (text[0] - '0') * 1000 + (text[1] - '0') * 100 +
	    (text[2] - '0') * 10 + (text[3] - '0');
	month = (text[5] - '0') * 10 + (text[6] - '0');
	day = (text[8] - '0') * 10 + (text[9] - '0');
	if (month < 1 || month > 12 || day < 1 ||
	    day > todo_days_in_month(year, month))
		return (0);
	*yearp = year;
	*monthp = month;
	*dayp = day;
	return (1);
}

static void
todo_today(int *yearp, int *monthp, int *dayp)
{
	time_t	 now = time(NULL);
	struct tm *tm = localtime(&now);

	if (tm == NULL) {
		*yearp = 1970;
		*monthp = 1;
		*dayp = 1;
		return;
	}
	*yearp = tm->tm_year + 1900;
	*monthp = tm->tm_mon + 1;
	*dayp = tm->tm_mday;
}

static int
todo_days_from_civil(int year, int month, int day)
{
	int64_t	era, yoe, doy, doe;

	year -= month <= 2;
	era = (year >= 0 ? year : year - 399) / 400;
	yoe = year - era * 400;
	doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return ((int)(era * 146097 + doe - 719468));
}

int
todo_date_valid(const char *text)
{
	int	year, month, day;

	return (todo_date_parse(text, &year, &month, &day));
}

int
todo_date_days(const char *due, int *days)
{
	int	year, month, day, tyear, tmonth, tday;

	if (!todo_date_parse(due, &year, &month, &day))
		return (-1);
	todo_today(&tyear, &tmonth, &tday);
	*days = todo_days_from_civil(year, month, day) -
	    todo_days_from_civil(tyear, tmonth, tday);
	return (0);
}

char *
todo_date_display(const char *due)
{
	int	year, month, day, tyear, tmonth, tday, days;
	char	*out;

	if (due == NULL)
		return (NULL);
	if (!todo_date_parse(due, &year, &month, &day))
		return (NULL);
	switch (todo_settings.date_format) {
	case TODO_DATE_MD:
		todo_today(&tyear, &tmonth, &tday);
		if (year == tyear)
			xasprintf(&out, "%02d/%02d", month, day);
		else
			xasprintf(&out, "%04d/%02d/%02d", year, month, day);
		return (out);
	case TODO_DATE_RELATIVE:
		if (todo_date_days(due, &days) != 0)
			return (NULL);
		if (days == 0)
			return (xstrdup(tr(MSG_DUE_TODAY)));
		if (days > 0)
			xasprintf(&out, tr(MSG_DUE_IN), days);
		else
			xasprintf(&out, tr(MSG_DUE_LATE), -days);
		return (out);
	case TODO_DATE_ISO:
		return (xstrdup(due));
	}
	return (NULL);
}

/*
 * The due date a person typed: YYYY-MM-DD, M/D for this year, or empty to
 * clear it. NULL is a cleared date; -1 is input that is not a date.
 */
int
todo_date_input(const char *input, char **out)
{
	char	*copy, *start, *end, *slash, *ep;
	int	 year, month, day, tmonth, tday, tyear;
	long	 lmonth, lday;

	*out = NULL;
	copy = xstrdup(input == NULL ? "" : input);
	start = copy;
	while (isspace((u_char)*start))
		start++;
	end = start + strlen(start);
	while (end > start && isspace((u_char)end[-1]))
		*--end = '\0';
	if (*start == '\0') {
		free(copy);
		return (0);
	}
	if ((slash = strchr(start, '/')) != NULL) {
		errno = 0;
		lmonth = strtol(start, &ep, 10);
		if (ep != slash || errno != 0)
			goto bad;
		lday = strtol(slash + 1, &ep, 10);
		if (ep == slash + 1 || *ep != '\0' || errno != 0)
			goto bad;
		todo_today(&tyear, &tmonth, &tday);
		year = tyear;
		if (lmonth < 1 || lmonth > 12 || lday < 1 || lday > 31)
			goto bad;
		month = (int)lmonth;
		day = (int)lday;
		if (day > todo_days_in_month(year, month))
			goto bad;
		xasprintf(out, "%04d-%02d-%02d", year, month, day);
		free(copy);
		return (0);
	}
	if (!todo_date_parse(start, &year, &month, &day))
		goto bad;
	*out = xstrdup(start);
	free(copy);
	return (0);
bad:
	free(copy);
	return (-1);
}

char *
todo_json_escape(const char *s)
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
			if (c < 0x20)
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

void
todo_send(const char *fmt, ...)
{
	va_list	ap;
	char	*line;

	if (todo_event == NULL)
		return;
	va_start(ap, fmt);
	xvasprintf(&line, fmt, ap);
	va_end(ap);
	bufferevent_write(todo_event, line, strlen(line));
	free(line);
}

static void
todo_send_add(int64_t project_id, const char *title, const char *due,
    int waiting)
{
	char	*escaped, *escaped_due, *due_json;

	escaped = todo_json_escape(title);
	if (due != NULL) {
		escaped_due = todo_json_escape(due);
		xasprintf(&due_json, ",\"due\":\"%s\"", escaped_due);
		free(escaped_due);
	} else
		due_json = NULL;
	todo_send("{\"op\":\"add\",\"project_id\":%lld,\"title\":\"%s\"%s%s}\n",
	    (long long)project_id, escaped, due_json == NULL ? "" : due_json,
	    waiting ? ",\"waiting\":true" : "");
	free(due_json);
	free(escaped);
}

void
todo_add(int64_t project_id, const char *title)
{
	todo_add_due(project_id, title, NULL);
}

void
todo_add_due(int64_t project_id, const char *title, const char *due)
{
	todo_send_add(project_id, title, due, 0);
}

/* Set or clear a TODO's due date at once; amux-todo is told behind. */
void
todo_set_due(int64_t id, const char *due)
{
	struct todo_project	*p;
	struct todo		*t;
	char			*escaped;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		TAILQ_FOREACH(t, &p->todos, entry) {
			if (t->id != id)
				continue;
			free(t->due);
			t->due = (due == NULL) ? NULL : xstrdup(due);
			if (due == NULL) {
				todo_send("{\"op\":\"set_due\",\"id\":%lld,"
				    "\"due\":null}\n", (long long)id);
			} else {
				escaped = todo_json_escape(due);
				todo_send("{\"op\":\"set_due\",\"id\":%lld,"
				    "\"due\":\"%s\"}\n", (long long)id,
				    escaped);
				free(escaped);
			}
			todo_redraw(p->project_id, 0);
			return;
		}
	}
}

/* Mark a TODO done at once; amux-todo is told behind. */
void
todo_set_done(int64_t id)
{
	struct todo_project	*p;
	struct todo		*t;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		TAILQ_FOREACH(t, &p->todos, entry) {
			if (t->id != id)
				continue;
			if (t->status == TODO_STATUS_DONE)
				return;
			t->status = TODO_STATUS_DONE;
			t->updated_at = time(NULL);
			todo_send_status(id, TODO_STATUS_DONE);
			todo_clear_selection(p->project_id, id);
			todo_sort_todos(p->project_id == 0 ? todo_home_session() :
			    todo_project_session(p->project_id), p);
			todo_redraw(p->project_id, 0);
			return;
		}
	}
}

int64_t
todo_todo_last_id(int64_t project_id)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 last = 0;

	if ((p = todo_find_project(project_id)) == NULL)
		return (0);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id > last)
			last = t->id;
	}
	return (last);
}

int64_t
todo_todo_find(int64_t project_id, const char *title, int64_t min_id)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 found = 0;

	if ((p = todo_find_project(project_id)) == NULL)
		return (0);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id < min_id || strcmp(t->title, title) != 0)
			continue;
		if (found == 0 || t->id < found)
			found = t->id;
	}
	return (found);
}

const char *
todo_todo_title(int64_t project_id, int64_t id)
{
	struct todo_project	*p;
	struct todo		*t;

	if ((p = todo_find_project(project_id)) == NULL)
		return (NULL);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id == id)
			return (t->title);
	}
	return (NULL);
}

struct todo *
todo_find_todo(int64_t project_id, int64_t id)
{
	struct todo_project	*p;

	if ((p = todo_find_project(project_id)) == NULL)
		return (NULL);
	return (todo_item_find(&p->todos, id));
}

const char *
todo_todo_uid(int64_t project_id, int64_t id)
{
	struct todo *todo = todo_find_todo(project_id, id);

	return (todo == NULL ? NULL : todo->uid);
}

static void
todo_send_status(int64_t id, enum todo_status status)
{
	todo_send("{\"op\":\"set_status\",\"id\":%lld,\"status\":\"%s\"}\n",
	    (long long)id, todo_status_names[status]);
}

static void
todo_send_card_state(int64_t project_id, int is_pr, int64_t number,
    const char *state)
{
	char	*escaped;

	if (state == NULL) {
		todo_send("{\"op\":\"set_card_state\",\"project_id\":%lld,"
		    "\"kind\":\"%s\",\"number\":%lld,\"state\":null}\n",
		    (long long)project_id, is_pr ? "pr" : "issue",
		    (long long)number);
		return;
	}
	escaped = todo_json_escape(state);
	todo_send("{\"op\":\"set_card_state\",\"project_id\":%lld,"
	    "\"kind\":\"%s\",\"number\":%lld,\"state\":\"%s\"}\n",
	    (long long)project_id, is_pr ? "pr" : "issue",
	    (long long)number, escaped);
	free(escaped);
}

static void
todo_send_deferred(struct todo_card *card, int64_t project_id, int deferred)
{
	todo_send("{\"op\":\"set_deferred\",\"kind\":\"%s\","
	    "\"project_id\":%lld,\"number\":%lld,\"deferred\":%s}\n",
	    todo_card_kind_names[card->kind],
	    (long long)(card->kind == TODO_CARD_TODO ? 0 : project_id),
	    (long long)card->id, deferred ? "true" : "false");
}

/*
 * The conversations open now: the agent windows of the project sessions,
 * with the id to resume them by. Sent as one line, so the todo server
 * replaces this socket's list in one go.
 */
static void
todo_send_open_windows(void)
{
	struct evbuffer	*buffer;
	struct session	*s;
	struct winlink	*wl;
	struct todo_card card;
	struct options	*oo;
	const char	*agent, *state;
	char		*escaped, *resume, *out;
	int64_t		 project_id;
	int		 any = 0;

	if (todo_event == NULL || socket_path == NULL)
		return;
	/*
	 * The sessions are gone by now, so the list would be empty and would
	 * take the saved one away. What was open has to survive an exit, or
	 * the next server has nothing to open again.
	 */
	if (server_is_exiting())
		return;
	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	escaped = todo_json_escape(socket_path);
	evbuffer_add_printf(buffer,
	    "{\"op\":\"set_open_windows\",\"socket\":\"%s\","
	    "\"windows\":[", escaped);
	free(escaped);
	RB_FOREACH(s, sessions, &sessions) {
		if (!todo_project_id(s, &project_id))
			continue;
		RB_FOREACH(wl, winlinks, &s->windows) {
			oo = wl->window->options;
			if (options_get_only(oo, "@card_shell") !=
			    NULL ||
			    options_get_only(oo, "@card_agent") == NULL ||
			    options_get_only(oo, "@conversation") == NULL)
				continue;
			agent = options_get_string(oo, "@card_agent");
			if (strcmp(agent,
			    todo_agent_names[TODO_AGENT_CLAUDE]) != 0)
				continue;
			if (!todo_window_card(wl->window, &card))
				continue;
			resume = todo_json_escape(options_get_string(oo,
			    "@conversation"));
			evbuffer_add_printf(buffer,
			    "%s{\"project_id\":%lld,\"kind\":\"%s\","
			    "\"number\":%lld,\"agent\":\"%s\","
			    "\"resume_id\":\"%s\"", any ? "," : "",
			    (long long)project_id,
			    todo_card_kind_names[card.kind],
			    (long long)card.id, agent, resume);
			free(resume);
			if (options_get_only(oo, "@card_model") != NULL) {
				escaped = todo_json_escape(options_get_string(oo,
				    "@card_model"));
				evbuffer_add_printf(buffer,
				    ",\"model\":\"%s\"", escaped);
				free(escaped);
			}
			if (options_get_only(oo, "@ai_state") != NULL) {
				state = options_get_string(oo, "@ai_state");
				escaped = todo_json_escape(state);
				evbuffer_add_printf(buffer,
				    ",\"state\":\"%s\"", escaped);
				free(escaped);
			}
			evbuffer_add(buffer, "}", 1);
			any = 1;
		}
	}
	evbuffer_add(buffer, "]}\n", 3);
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	todo_send("%s", out);
	free(out);
	evbuffer_free(buffer);
}

static void
todo_request_open_windows(void)
{
	char	*escaped;

	if (todo_event == NULL || socket_path == NULL)
		return;
	escaped = todo_json_escape(socket_path);
	todo_send("{\"op\":\"list_open_windows\",\"socket\":\"%s\"}\n",
	    escaped);
	free(escaped);
}

/*
 * The open conversations changed. Send the whole list a second after the
 * first change, not once at each: a server that stops meanwhile drops the
 * pending send with it, so a closing window does not take the saved list
 * with it.
 */
void
todo_open_windows_changed(void)
{
	struct timeval	tv = { 1, 0 };

	if (!todo_open_windows_ready)
		return;
	if (evtimer_pending(&todo_open_windows_timer, NULL))
		return;
	evtimer_add(&todo_open_windows_timer, &tv);
}

static void
todo_open_windows_soon(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	todo_open_windows_changed();
}

static void
todo_open_windows_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	todo_send_open_windows();
}

static void
todo_move(struct client *c, int dcolumn, int drow)
{
	u_int	count, max;
	u_int	column;

	if (c == NULL || c->session == NULL)
		return;

	column = c->todo_column;
	if (dcolumn == -1) {
		if (column > 0)
			column--;
	} else if (dcolumn == 1) {
		if (column < TODO_COLUMNS - 1)
			column++;
	} else if (dcolumn == TODO_COLUMNS)
		column = (column + 1) % TODO_COLUMNS;
	/* A column keeps its scroll; start from its first card on screen. */
	if (column != c->todo_column) {
		c->todo_column = column;
		c->todo_row = c->todo_offset[column];
	}

	count = todo_column_count(c->session, column);
	max = count == 0 ? 0 : count - 1;
	if (drow < 0) {
		if (c->todo_row > 0)
			c->todo_row--;
	} else if (drow > 0) {
		if (c->todo_row < max)
			c->todo_row++;
	}
	if (c->todo_row > max)
		c->todo_row = max;
	todo_sel_save(c);
	c->flags |= CLIENT_REDRAWSTATUS;
	todo_show(c);
}

static void
todo_cycle(struct client *c)
{
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	struct todo_project	*p;
	struct session		*sp;
	enum todo_status	 from, status;
	int64_t			 project_id;
	int			 follow;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id) ||
	    card.kind != TODO_CARD_TODO || t == NULL)
		return;

	from = t->status;
	switch (from) {
	case TODO_STATUS_TODO:
		status = TODO_STATUS_DOING;
		break;
	case TODO_STATUS_DOING:
		status = TODO_STATUS_DONE;
		break;
	default:
		status = TODO_STATUS_TODO;
		break;
	}
	t->status = status;
	t->updated_at = time(NULL);
	todo_send_status(t->id, status);
	follow = (from == TODO_STATUS_TODO && status == TODO_STATUS_DOING);
	/* Save while the cursor is on the card, to follow it after the sort. */
	if (follow)
		todo_sel_save(c);
	if ((p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(sp, p);
	todo_home_sort(project_id);
	todo_clamp_selection(c);
	if (follow)
		todo_sel_follow(c);
	todo_sel_save(c);
	todo_redraw_loop(project_id, 0);
}

struct todo *
todo_selected(struct client *c)
{
	struct todo_project	*p;
	struct todo_home_item	 item;
	int64_t			 project_id;

	if (c == NULL || c->session == NULL || c->todo_column != 0)
		return (NULL);
	todo_clamp_selection(c);
	if (todo_is_home(c->session)) {
		if (!todo_home_card(0, c->todo_row, &item) ||
		    item.project_id != 0 || item.card.kind != TODO_CARD_TODO)
			return (NULL);
		return (todo_find_todo(0, item.card.id));
	}
	if (!todo_project_id(c->session, &project_id))
		return (NULL);
	p = todo_find_project(project_id);
	if (p == NULL)
		return (NULL);
	return (todo_item_at(&p->todos, c->todo_row));
}

static void
todo_close_project(int64_t project_id)
{
	struct session	*s, *s1;
	int64_t		 id;

	if (project_id == 0) {
		if ((s = todo_home_session()) != NULL)
			todo_close_finished(s);
		return;
	}
	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (todo_project_id(s, &id) && id == project_id)
			todo_close_finished(s);
	}
}

/*
 * Close finished cards from the event loop: @ai_state can change while a
 * pane's output is parsed, and the pane cannot be destroyed then.
 */
static void
todo_close_finished_soon(void)
{
	struct timeval	tv = { 0, 0 };

	if (evtimer_pending(&todo_close_finished_timer, NULL))
		return;
	evtimer_add(&todo_close_finished_timer, &tv);
}

static void
todo_close_finished_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct session	*s, *s1;

	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (todo_is_board(s))
			todo_close_finished(s);
	}
}

/*
 * Whether the keys are in a window: the card window the client entered, or a
 * window opened by hand in a project, which is not the board's.
 */
int
todo_typing(struct client *c)
{
	struct session	*s = c->session;
	struct window	*w;

	if (s == NULL || s->curw == NULL)
		return (0);
	w = s->curw->window;
	if ((c->flags & CLIENT_TODO_WINDOW) && w->id == c->todo_window)
		return (1);
	return (todo_is_board(s) && !todo_preview_window(w));
}

/* Whether the board is hidden so the card's window fills the whole width. */
int
todo_full(struct client *c)
{
	struct session	*s;

	if (c == NULL)
		return (0);
	s = c->session;
	if ((c->flags & (CLIENT_TODO_FULL|CLIENT_TODO_WINDOW)) !=
	    (CLIENT_TODO_FULL|CLIENT_TODO_WINDOW))
		return (0);
	if (s == NULL || s->curw == NULL)
		return (0);
	return (s->curw->window->id == c->todo_window);
}

/*
 * Whether a client of the session other than this one is in the card window it
 * entered. A window opened by hand counts for every client at once, so it is
 * left to each client's own todo_typing.
 */
int
todo_others_typing(struct session *s, struct client *except)
{
	struct client	*c;

	if (s->curw == NULL)
		return (0);
	TAILQ_FOREACH(c, &clients, entry) {
		if (c != except && c->session == s &&
		    (c->flags & CLIENT_TODO_WINDOW) &&
		    s->curw->window->id == c->todo_window)
			return (1);
	}
	return (0);
}

/* Whether the client is on the board, which only shows the window. */
int
todo_view_only(struct client *c)
{
	return (todo_is_board(c->session) && !todo_typing(c));
}

/*
 * Whether the active pane is in a mode that reads every key itself, such as
 * choose-tree. Copy mode has its own key table, so the keys it does not bind
 * still reach the board.
 */
int
todo_mode_keys(struct client *c)
{
	struct window_mode_entry	*wme;

	if (c->session == NULL || c->session->curw == NULL)
		return (0);
	wme = TAILQ_FIRST(&c->session->curw->window->active->modes);
	return (wme != NULL && wme->mode->key_table == NULL);
}

static void
todo_session_changed(__unused const char *name, struct event_payload *ep,
    __unused void *data)
{
	struct client	*c;

	if ((c = event_payload_get_client(ep, "client")) == NULL)
		return;
	c->todo_sel_set = 0;
	c->todo_touched = 0;
	c->todo_quick_set = 0;
	/* Another board: its columns start at the top. */
	memset(c->todo_offset, 0, sizeof c->todo_offset);
	/* Settings are not per project: taking one off keeps them open. */
	if (c->todo_mode != TODO_MODE_SETTINGS)
		c->todo_mode = TODO_MODE_BOARD;
	todo_show(c);
}

/* Let go of the home's windows of a project whose session has gone. */
static void
todo_unlink_closed(struct session *home)
{
	struct winlink		*wl, *wl1;
	struct client		*c;
	const char		*value;
	int64_t			 project_id;
	int			 used;

	if (home == NULL)
		return;
	RB_FOREACH_SAFE(wl, winlinks, &home->windows, wl1) {
		if (options_get_only(wl->window->options,
		    "@card_project") == NULL)
			continue;
		value = options_get_string(wl->window->options,
		    "@card_project");
		project_id = strtoll(value, NULL, 10);
		if (project_id < 1 ||
		    todo_project_session(project_id) != NULL)
			continue;
		used = 0;
		TAILQ_FOREACH(c, &clients, entry) {
			if ((c->flags & CLIENT_TODO_WINDOW) &&
			    c->todo_window == wl->window->id) {
				used = 1;
				break;
			}
		}
		if (used)
			continue;
		todo_set_unlinking(1);
		server_unlink_window(home, wl);
		todo_set_unlinking(0);
	}
}

static void
todo_reshow_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct session		*s, *s1;
	struct todo_project	*p;
	int64_t			 project_id;

	/* A window that left takes its AI state with it. */
	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (!todo_project_id(s, &project_id))
			continue;
		if ((p = todo_find_project(project_id)) != NULL)
			todo_sort_todos(s, p);
		github_cards_resort(project_id);
	}
	todo_home_sort(-1);
	todo_unlink_closed(todo_home_session());

	todo_redraw_loop(0, 1);
}

/*
 * A closed window makes tmux pick another one, which may not be the selected
 * card's. Fires before the winlink is removed, so show the card afterwards. A
 * resized window gets the details drawn again to fit. A closed pane may have
 * been a conversation's, so the right side picks again.
 */
static void
todo_reshow_soon(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	struct timeval	tv = { 0 };

	if (todo_unlinking)
		return;
	evtimer_add(&todo_reshow_timer, &tv);
}

static void
todo_open(struct client *c, struct cmdq_item *item, int full)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	struct session		*sp;
	int64_t			 project_id;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return;

	wl = todo_card_window(sp, &card, &gc, 1);
	if (wl == NULL)
		wl = todo_spawn_card(sp, c, item, &card, 0);
	if (wl != NULL) {
		todo_enter_card(c, sp, wl);
		if (full) {
			c->flags |= CLIENT_TODO_FULL|CLIENT_REDRAWSTATUS;
			recalculate_sizes();
		}
	}
}

/* Start another conversation for the selected card and enter it. */
void
todo_new(struct client *c, struct cmdq_item *item, int shell)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	struct session		*sp;
	int64_t			 project_id;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return;
	if (shell)
		wl = todo_spawn_card(sp, c, item, &card, 1);
	else
		wl = todo_spawn_card_agent(sp, c, item, &card,
		    todo_settings.agent);
	if (wl != NULL)
		todo_enter_card(c, sp, wl);
}

/* Leave the window the keys are in for the board. */
static void
todo_back(struct client *c)
{
	struct window	*w;
	const char	*value;
	int64_t		 project_id = 0;

	if ((c->flags & CLIENT_TODO_WINDOW) &&
	    (w = window_find_by_id(c->todo_window)) != NULL &&
	    options_get_only(w->options, "@card_project") != NULL) {
		value = options_get_string(w->options, "@card_project");
		project_id = strtoll(value, NULL, 10);
	}
	c->flags &= ~(CLIENT_TODO_WINDOW|CLIENT_TODO_FULL);
	c->flags |= CLIENT_REDRAWSTATUS;
	recalculate_sizes();
	todo_close_finished(c->session);
	if (project_id >= 1)
		todo_close_finished(todo_project_session(project_id));
	todo_show_card(c);
}

static enum prompt_result
todo_add_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_add_data	*add = data;

	if (s != NULL && *s != '\0' && (~c->flags & CLIENT_DEAD))
		todo_send_add(add->project_id, s, NULL, 0);
	return (PROMPT_CLOSE);
}

static void
todo_add_free(void *data)
{
	free(data);
}

static void
todo_prompt_add(struct client *c)
{
	struct todo_add_data	*add;
	int64_t			 project_id;

	if (c == NULL || c->session == NULL)
		return;
	if (!todo_board_project(c->session, &project_id))
		return;

	add = xmalloc(sizeof *add);
	add->project_id = project_id;
	status_prompt_set(c, NULL, "Title: ", NULL, todo_add_callback,
	    todo_add_free, add, 0, PROMPT_TYPE_COMMAND);
}

/* A on the board: a TODO to name from the first prompt, opened at once. */
static void
todo_quick(struct client *c)
{
	int64_t	project_id;

	if (c == NULL || c->session == NULL ||
	    c->todo_mode != TODO_MODE_BOARD || todo_typing(c))
		return;
	if (todo_event == NULL || !todo_board_project(c->session, &project_id))
		return;
	c->todo_quick_set = 1;
	c->todo_quick_project = project_id;
	c->todo_quick_after = todo_todo_last_id(project_id);
	todo_send_add(project_id, TODO_WAITING_TITLE, NULL, 1);
}

/* Open the TODO the add made for a waiting client. */
static void
todo_quick_open(int64_t project_id)
{
	struct client		*c;
	struct todo_card	 card;
	struct winlink		*wl;
	int64_t			 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (!c->todo_quick_set || c->todo_quick_project != project_id ||
		    (c->flags & CLIENT_DEAD) || c->session == NULL)
			continue;
		id = todo_todo_find(project_id, TODO_WAITING_TITLE,
		    c->todo_quick_after + 1);
		if (id == 0)
			continue;
		c->todo_quick_set = 0;
		card.kind = TODO_CARD_TODO;
		card.id = id;
		c->todo_column = 0;
		c->todo_sel_kind = TODO_CARD_TODO;
		c->todo_sel_id = id;
		c->todo_sel_project = project_id;
		c->todo_sel_set = 1;
		todo_sel_follow(c);
		wl = todo_spawn_card_agent(c->session, c, NULL, &card,
		    todo_settings.agent);
		if (wl != NULL)
			todo_enter(c, wl);
	}
}

static void
todo_window_closed(__unused const char *name, struct event_payload *ep,
    __unused void *data)
{
	struct window		*w;
	struct todo_card	 card;

	if ((w = event_payload_get_window(ep, "window")) == NULL ||
	    !todo_window_card(w, &card) || card.kind != TODO_CARD_TODO ||
	    options_get_only(w->options, "@card_agent") == NULL ||
	    options_get_only(w->options, "@ai_state") != NULL)
		return;
	todo_send("{\"op\":\"discard_waiting\",\"id\":%lld}\n",
	    (long long)card.id);
}

static int
todo_selected_github(struct client *c, struct github_card *card,
    int64_t *project_id)
{
	struct todo_card	 tc;
	struct todo		*t;
	struct session		*sp;

	if (c == NULL || c->session == NULL)
		return (0);
	if (!todo_selected_card(c, &tc, &t, card, &sp, project_id))
		return (0);
	return (tc.kind != TODO_CARD_TODO);
}

void
todo_set_card_state(struct client *c, const char *state)
{
	struct github_card	 card;
	struct todo_project	*p;
	struct todo_card_state	*cs;
	int64_t			 project_id;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	p = todo_project_get(project_id);
	cs = todo_find_card_state(p, card.is_pr, card.number);
	if (state == NULL) {
		if (cs != NULL) {
			TAILQ_REMOVE(&p->card_states, cs, entry);
			free(cs->state);
			free(cs);
		}
	} else {
		if (cs == NULL) {
			cs = xmalloc(sizeof *cs);
			cs->is_pr = card.is_pr;
			cs->number = card.number;
			TAILQ_INSERT_TAIL(&p->card_states, cs, entry);
		} else
			free(cs->state);
		cs->state = xstrdup(state);
	}
	todo_send_card_state(project_id, card.is_pr, card.number, state);
	github_cards_resort(project_id);
	todo_home_sort(project_id);
	todo_clamp_selection(c);
	todo_sel_save(c);
	todo_redraw_loop(project_id, 0);
}

/* Put the selected card under あとで判断, or back among the other cards. */
void
todo_set_deferred(struct client *c, int deferred)
{
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	struct todo_deferred	*d;
	struct session		*sp;
	int64_t			 project_id;

	if (!todo_selected_card(c, &card, &t, &gc, &sp, &project_id))
		return;
	d = todo_deferred_find(&card, project_id);
	if (deferred && d == NULL) {
		d = xcalloc(1, sizeof *d);
		d->kind = card.kind;
		d->project_id = (card.kind == TODO_CARD_TODO) ? 0 : project_id;
		d->number = card.id;
		TAILQ_INSERT_TAIL(&todo_deferreds, d, entry);
	} else if (!deferred && d != NULL) {
		TAILQ_REMOVE(&todo_deferreds, d, entry);
		free(d);
	}
	todo_send_deferred(&card, project_id, deferred);
	todo_deferred_resort();
	todo_home_sort(-1);
	todo_clamp_selection(c);
	todo_sel_save(c);
	todo_redraw_loop(0, 1);
}

/*
 * Move the client to the next or previous project of the project row,
 * wrapping at either end.
 */
static void
todo_switch_project(struct client *c, int delta)
{
	struct todo_project	**list;
	struct todo_switch	*ts, *ts1;
	struct session		**ring, *to = NULL;
	u_int			 n, i, count = 0, current = 0, at;
	int			 found = 0;

	if (c == NULL || c->session == NULL || !todo_is_board(c->session))
		return;
	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c == c || (ts->c->flags & CLIENT_DEAD))
			todo_switch_free(ts);
	}
	n = todo_ordered_projects(&list);
	ring = xcalloc(n + 1, sizeof *ring);
	ring[0] = todo_home_session();
	for (i = 0; i < n; i++) {
		if ((ring[count + 1] = todo_project_session(
		    list[i]->project_id)) != NULL)
			count++;
	}
	free(list);
	for (i = 0; i <= count; i++) {
		if (ring[i] == c->session) {
			current = i;
			found = 1;
			break;
		}
	}
	if (found) {
		at = current;
		for (i = 0; i <= count; i++) {
			if (delta > 0)
				at = (at + 1) % (count + 1);
			else
				at = (at == 0) ? count : at - 1;
			if (at == 0) {
				to = todo_ensure_home();
				if (to != NULL)
					break;
			} else if (ring[at] != NULL) {
				to = ring[at];
				break;
			}
		}
	}
	free(ring);
	if (to != NULL && to != c->session)
		server_client_set_session(c, to);
}

/* Move a TODO of no project into a project; its windows follow the lists. */
void
todo_move_project(struct client *c, struct todo_card *card, int64_t project_id)
{
	struct todo_project	*from, *to;
	struct session		*home = todo_home_session(), *s;
	struct todo		*t;

	if (card->kind != TODO_CARD_TODO || project_id < 1)
		return;
	if ((from = todo_find_project(0)) == NULL ||
	    (to = todo_find_project(project_id)) == NULL ||
	    (t = todo_item_find(&from->todos, card->id)) == NULL)
		return;
	TAILQ_REMOVE(&from->todos, t, entry);
	TAILQ_INSERT_TAIL(&to->todos, t, entry);
	s = todo_project_session(project_id);
	todo_sort_todos(s, to);
	todo_sort_todos(home, from);
	todo_send("{\"op\":\"set_project\",\"id\":%lld,\"project_id\":"
	    "%lld}\n", (long long)card->id, (long long)project_id);

	if (c != NULL && c->todo_sel_set && c->todo_sel_project == 0 &&
	    c->todo_sel_kind == TODO_CARD_TODO && c->todo_sel_id == card->id)
		c->todo_sel_set = 0;
	todo_redraw(0, 1);
}

void
todo_action(struct client *c, const char *action)
{
	struct github_card	 card;
	int64_t			 project_id;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	github_action(project_id, card.number, action);
}

/* Open the GitHub page of the selected Issue or PR card in the browser. */
static void
todo_browse(struct client *c)
{
	struct github_card	 card;
	const char		*repo;
	char			*url, *argv[2];
	int64_t			 project_id;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	if ((repo = github_repo(project_id)) == NULL)
		return;
	xasprintf(&url, "https://github.com/%s/%s/%lld", repo,
	    card.is_pr ? "pull" : "issues", (long long)card.number);
#ifdef __APPLE__
	argv[0] = (char *)"open";
#else
	argv[0] = (char *)"xdg-open";
#endif
	argv[1] = url;
	job_run(NULL, 2, argv, NULL, c->session, NULL, NULL, NULL, NULL, NULL,
	    JOB_NOWAIT, -1, -1);
	free(url);
}

static enum cmd_retval
cmd_todo_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args	*args = cmd_get_args(self);
	struct client	*c = cmdq_get_client(item);
	const char	*action, *state;

	action = args_string(args, 0);
	if (strcmp(action, "list") == 0 || strcmp(action, "show") == 0 ||
	    strcmp(action, "due") == 0 || strcmp(action, "done") == 0 ||
	    (strcmp(action, "add") == 0 && args_count(args) > 1))
		return (api_exec(item, "todo", args));
	if (c == NULL || c->session == NULL)
		return (CMD_RETURN_NORMAL);
	c->todo_touched = 1;
	if (strcmp(action, "down") == 0)
		todo_move(c, 0, 1);
	else if (strcmp(action, "up") == 0)
		todo_move(c, 0, -1);
	else if (strcmp(action, "left") == 0)
		todo_move(c, -1, 0);
	else if (strcmp(action, "right") == 0)
		todo_move(c, 1, 0);
	else if (strcmp(action, "next") == 0)
		todo_move(c, TODO_COLUMNS, 0);
	else if (strcmp(action, "add") == 0)
		todo_prompt_add(c);
	else if (strcmp(action, "quick") == 0)
		todo_quick(c);
	else if (strcmp(action, "project") == 0)
		todo_open_picker(c);
	else if (strcmp(action, "cycle") == 0)
		todo_cycle(c);
	else if (strcmp(action, "open") == 0) {
		if (!todo_card_enter_conversation(c)) {
			if (todo_settings.nsnippets != 0)
				todo_snippet_dialog(c);
			else
				todo_open(c, item, 0);
		}
	}
	else if (strcmp(action, "full") == 0)
		todo_open(c, item, 1);
	else if (strcmp(action, "back") == 0)
		todo_back(c);
	else if (strcmp(action, "menu") == 0)
		todo_menu(c);
	else if (strcmp(action, "project_previous") == 0)
		todo_switch_project(c, -1);
	else if (strcmp(action, "project_next") == 0)
		todo_switch_project(c, 1);
	else if (strcmp(action, "quit") == 0)
		server_client_detach(c, MSG_DETACH);
	else if (strcmp(action, "settings") == 0)
		todo_settings_open(c);
	else if (strcmp(action, "refresh") == 0)
		github_refresh(c->session);
	else if (strcmp(action, "browse") == 0)
		todo_browse(c);
	else if (strcmp(action, "new") == 0)
		todo_new(c, item, 0);
	else if (strcmp(action, "shell") == 0)
		todo_new(c, item, 1);
	else if (strcmp(action, "merge") == 0)
		todo_action(c, "merge");
	else if (strcmp(action, "close") == 0)
		todo_action(c, "close");
	else if (strcmp(action, "approve") == 0)
		todo_action(c, "approve");
	else if (strcmp(action, "state") == 0) {
		state = args_string(args, 1);
		if (state == NULL || *state == '\0')
			todo_set_card_state(c, NULL);
		else
			todo_set_card_state(c, state);
	}
	else
		return (CMD_RETURN_ERROR);
	return (CMD_RETURN_NORMAL);
}

/*
 * A helper this server started but never reached was never subscribed, so it
 * would not see a last disconnect and end by itself.
 */
void
todo_stop(void)
{
	todo_pending_flush();
	if (todo_helper_pid != -1)
		kill(todo_helper_pid, SIGTERM);
}

void
todo_start(void)
{
	evtimer_set(&todo_retry, todo_retry_callback, NULL);
	evtimer_set(&todo_save_timer, todo_save_callback, NULL);
	evtimer_set(&todo_done_timer, todo_done_callback, NULL);
	evtimer_set(&todo_open_windows_timer, todo_open_windows_callback, NULL);
	evtimer_set(&todo_open_windows_step, todo_open_windows_step_callback,
	    NULL);
	evtimer_set(&todo_close_finished_timer, todo_close_finished_callback,
	    NULL);
	todo_reload_settings(NULL);
	todo_pending_restore();
	todo_settings_watch_start();
	todo_retry_callback(-1, 0, NULL);
	events_add_sink("client-session-changed", todo_session_changed, NULL);
	events_add_sink("client-session-changed", todo_start_callback, NULL);
	evtimer_set(&todo_reshow_timer, todo_reshow_callback, NULL);
	evtimer_set(&todo_spin_timer, todo_spin_callback, NULL);
	events_add_sink("window-unlinked", todo_reshow_soon, NULL);
	events_add_sink("window-linked", todo_open_windows_soon, NULL);
	events_add_sink("window-unlinked", todo_open_windows_soon, NULL);
	events_add_sink("window-closed", todo_window_closed, NULL);
	events_add_sink("window-resized", todo_reshow_soon, NULL);
	events_add_sink("window-layout-changed", todo_reshow_soon, NULL);
}
