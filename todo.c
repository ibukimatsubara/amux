/*
 * TODO list for the side status line, from the amux-todo server.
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

#include "tmux.h"
#include "todo.h"

/* The name A gives the TODO it adds, until the first prompt names it. */
#define TODO_QUICK_TITLE "指示待ち"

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
	"dsh-tui"
};

const char *todo_agent_display_names[TODO_AGENT_COUNT] = {
	"Claude Code",
	"Codex",
	"Pi",
	"dsh-tui"
};

struct todo_projects	 todo_projects = RB_INITIALIZER(&todo_projects);

struct todo_settings	 todo_settings = {
	.width_percent = TODO_WIDTH_DEFAULT,
	.title_lines = 1,
	.agent = TODO_AGENT_CLAUDE
};

struct bufferevent	*todo_event;

static struct event		 todo_retry;

static struct event		 todo_reshow_timer;

static struct event		 todo_done_timer;

/* When todo_done_timer is armed for, 0 while it is not. */
static time_t			 todo_done_at;

struct event		 todo_spin_timer;

static int			 todo_fd = -1;

static pid_t			 todo_helper_pid = -1;

const struct todo_state_info todo_states[] = {
	{ "todo",		"未着手",		TODO_ROLE_IDLE },
	{ "implementing",	"○実装中",		TODO_ROLE_ACTIVE },
	{ "done",		"✓完了",		TODO_ROLE_OK },
	{ "review_waiting",	"レビュー待ち",		TODO_ROLE_IDLE },
	{ "reviewing",		"○レビュー中",		TODO_ROLE_ACTIVE },
	{ "fix_waiting",	"?修正待ち",		TODO_ROLE_ATTENTION },
	{ "fixing",		"○修正中",		TODO_ROLE_ACTIVE },
	{ "decision",		"!判断待ち",		TODO_ROLE_ERROR },
	{ "merge_waiting",	"✓マージ待ち",		TODO_ROLE_OK },
	{ "action_needed",	"?対応が必要",		TODO_ROLE_ATTENTION }
};

const struct todo_action_info todo_actions[] = {
	{ "merge",	"マージ中",	"!マージ失敗" },
	{ "close",	"クローズ中",	"!クローズ失敗" },
	{ "approve",	"Approve中",	"!Approve失敗" }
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
	int64_t		 when;
};

static int	todo_project_cmp(struct todo_project *, struct todo_project *);
static void	todo_schedule_retry(void);
static void	todo_disconnect(void);
static void	todo_clear(void);
static u_int	todo_column_count(struct session *, u_int);
static void	todo_sel_save(struct client *);
static void
todo_sel_follow(struct client *c);
static struct todo_card_state *todo_find_card_state(struct todo_project *,
		    int, int64_t);
static int64_t	todo_card_ai_at(struct session *, struct todo_card *,
		    const struct github_card *);
static u_int	todo_items_count(struct todo_items *);
static int
todo_order_cmp(const void *pa, const void *pb);
static int
todo_done_cmp(const void *pa, const void *pb);
static void	todo_done_callback(int, short, void *);
static struct todo *
todo_item_find(struct todo_items *items, int64_t id);
static void
todo_keep_selection(int64_t, struct todo_items *, struct todo_items *);
static int
todo_status_parse(const char *name, enum todo_status *status);
static void	todo_update(int64_t, struct json_node *);
static void	todo_card_states_update(int64_t, struct json_node *);
static void	todo_free_conversations(struct todo_project *);
static void	todo_conversations_update(int64_t, struct json_node *);
static void	todo_prune_card_states(int64_t);
static void	todo_handle_line(const char *);
static void	todo_read_callback(struct bufferevent *, void *);
static void	todo_error_callback(struct bufferevent *, short, void *);
static void	todo_retry_callback(int, short, void *);
static void	todo_send_add(int64_t, const char *, int);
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
static void	todo_open(struct client *, struct cmdq_item *);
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

RB_GENERATE(todo_projects, todo_project, entry, todo_project_cmp);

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

static void
todo_schedule_retry(void)
{
	struct timeval	tv = { .tv_sec = 1 };

	evtimer_add(&todo_retry, &tv);
}

static void
todo_disconnect(void)
{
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
	RB_FOREACH_SAFE(p, todo_projects, &todo_projects, p1) {
		RB_REMOVE(todo_projects, &todo_projects, p);
		while (!TAILQ_EMPTY(&p->todos)) {
			t = TAILQ_FIRST(&p->todos);
			TAILQ_REMOVE(&p->todos, t, entry);
			free(t->title);
			free(t);
		}
		while (!TAILQ_EMPTY(&p->card_states)) {
			cs = TAILQ_FIRST(&p->card_states);
			TAILQ_REMOVE(&p->card_states, cs, entry);
			free(cs->state);
			free(cs);
		}
		todo_free_conversations(p);
		free(p->name);
		free(p->dir);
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
	TAILQ_INIT(&p->todos);
	TAILQ_INIT(&p->card_states);
	TAILQ_INIT(&p->conversations);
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

static u_int
todo_column_count(struct session *s, u_int column)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (s == NULL || column >= TODO_COLUMNS)
		return (0);
	if (column != 0)
		return (github_card_count(s, column));
	if (!todo_project_id(s, &project_id))
		return (0);
	p = todo_find_project(project_id);
	if (p == NULL)
		return (0);
	return (todo_items_count(&p->todos));
}

u_int
todo_max_count(struct session *s)
{
	u_int	i, count, max = 0;

	for (i = 0; i < TODO_COLUMNS; i++) {
		count = todo_column_count(s, i);
		if (count > max)
			max = count;
	}
	return (max);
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
	int64_t			 project_id;

	c->todo_sel_set = 0;
	if (c->session == NULL)
		return;
	if (c->todo_column == 0) {
		if (!todo_project_id(c->session, &project_id) ||
		    (p = todo_find_project(project_id)) == NULL ||
		    (t = todo_item_at(&p->todos, c->todo_row)) == NULL)
			return;
		c->todo_sel_kind = TODO_CARD_TODO;
		c->todo_sel_id = t->id;
	} else {
		if (!github_card_at(c->session, c->todo_column, c->todo_row,
		    &gc))
			return;
		c->todo_sel_kind = gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
		c->todo_sel_id = gc.number;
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
	int64_t			 project_id;
	u_int			 row, count;

	if (c->session == NULL)
		return;
	if (!c->todo_sel_set)
		todo_sel_save(c);
	if (!c->todo_sel_set)
		return;
	if (c->todo_column == 0) {
		if (!todo_project_id(c->session, &project_id) ||
		    (p = todo_find_project(project_id)) == NULL)
			return;
	}
	count = todo_column_count(c->session, c->todo_column);
	for (row = 0; row < count; row++) {
		if (c->todo_column == 0) {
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
 * Move the first visible card so that the selected card is on screen, keeping
 * the list within its bounds. The offset belongs to the client, like the
 * selection.
 */
void
todo_clamp_offset(struct client *c, struct session *s, u_int count,
    u_int visible)
{
	u_int	height, i, used;

	if (visible == 0 || count == 0) {
		c->todo_offset = 0;
		return;
	}
	if (c->todo_row >= count)
		c->todo_row = count - 1;
	if (c->todo_offset >= count)
		c->todo_offset = count - 1;
	if (c->todo_row < c->todo_offset)
		c->todo_offset = c->todo_row;
	while (c->todo_offset < c->todo_row) {
		used = 0;
		for (i = c->todo_offset; i <= c->todo_row; i++) {
			used += todo_card_block_height(c, s, i);
			if (i + 1 == count && used != 0)
				used--;
			if (used > visible)
				break;
		}
		if (used <= visible)
			break;
		c->todo_offset++;
	}

	/* The list got shorter; bring it back up while it all fits. */
	if (c->todo_offset == 0)
		return;
	used = 0;
	for (i = c->todo_offset; i < count; i++) {
		used += todo_card_block_height(c, s, i);
		if (i + 1 == count && used != 0)
			used--;
		/* Too tall to move back; skip the rest of the tail. */
		if (used > visible)
			return;
	}
	while (c->todo_offset > 0) {
		height = todo_card_block_height(c, s, c->todo_offset - 1);
		if (used + height > visible)
			break;
		used += height;
		c->todo_offset--;
	}
}

void
todo_redraw(int64_t project_id, int all)
{
	struct client	*c;
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		if (!all) {
			if (!todo_project_id(c->session, &id) ||
			    id != project_id)
				continue;
		}
		todo_follow_selection(c);
		c->flags |= CLIENT_REDRAWSTATUS;
		todo_show(c);
	}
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

/* The AI state of a card's newest agent, not counting its shells. */
const char *
todo_card_ai_state(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	*wl;
	const char	*state;

	wl = todo_card_ai_window(s, card, gc);
	if (wl == NULL)
		return (NULL);
	state = options_get_string(wl->window->options, "@ai_state");
	if (strcmp(state, "working") == 0 ||
	    strcmp(state, "waiting") == 0 ||
	    strcmp(state, "replied") == 0)
		return (state);
	return (NULL);
}

/* When the card's AI state last changed, 0 if the time is not known. */
static int64_t
todo_card_ai_at(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	*wl;
	const char	*value;

	wl = todo_card_ai_window(s, card, gc);
	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state_at") == NULL)
		return (0);
	value = options_get_string(wl->window->options, "@ai_state_at");
	return (strtoll(value, NULL, 10));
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

static int
todo_order_cmp(const void *pa, const void *pb)
{
	const struct todo_order	*a = pa, *b = pb;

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
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		if (!todo_project_id(c->session, &id) || id != project_id)
			continue;
		if (!c->todo_sel_set ||
		    c->todo_sel_kind != TODO_CARD_TODO)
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

	if (s == NULL || w == NULL || !todo_project_id(s, &project_id))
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

/* The AI state of a card changed: put the columns in order again. */
void
todo_ai_state_changed(struct session *s, struct window *w, const char *state)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (s == NULL || !todo_project_id(s, &project_id))
		return;
	if (state != NULL && strcmp(state, "working") == 0)
		todo_ai_working(s, w);
	if ((p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(s, p);
	github_cards_resort(project_id);
	todo_redraw(project_id, 0);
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

static struct todo *
todo_item_find(struct todo_items *items, int64_t id)
{
	struct todo	*t;

	TAILQ_FOREACH(t, items, entry) {
		if (t->id == id)
			return (t);
	}
	return (NULL);
}

static void
todo_update(int64_t project_id, struct json_node *todos)
{
	struct todo_project	*p;
	struct todo_items	 new_todos;
	struct todo		*todo, *todo1;
	struct json_node	*node;
	const char		*title, *status;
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
		todo->title = json_decode_string(title);
		todo->status = st;
		todo->updated_at = updated_at;
		todo->hidden = 0;
		TAILQ_INSERT_TAIL(&new_todos, todo, entry);
	}
	todo_keep_selection(project_id, &p->todos, &new_todos);
	TAILQ_FOREACH_SAFE(todo, &p->todos, entry, todo1) {
		TAILQ_REMOVE(&p->todos, todo, entry);
		free(todo->title);
		free(todo);
	}
	TAILQ_CONCAT(&p->todos, &new_todos, entry);
	p->has_todos = 1;
	todo_sort_todos(todo_project_session(project_id), p);
	schedule_todos_changed(project_id);
	todo_close_project(project_id);
	todo_quick_open(project_id);
	todo_redraw(project_id, 0);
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
		free(tc->session_id);
		free(tc->title);
		free(tc);
	}
}

static void
todo_conversations_update(int64_t project_id, struct json_node *array)
{
	struct todo_project		*p = todo_project_get(project_id);
	struct todo_conversation	*tc;
	struct json_node		*node;
	const char			*kind, *session_id, *title;
	int64_t				 number, created_at;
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
		tc->session_id = json_decode_string(session_id);
		if (json_find_string(node, "title", &title, NULL) == 0)
			tc->title = json_decode_string(title);
		tc->created_at = created_at;
		TAILQ_INSERT_TAIL(&p->conversations, tc, entry);
	}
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
				todo_open_first_project(c);
			todo_redraw(0, 1);
		} else if (strcmp(event, "candidates") == 0 &&
		    json_find_array(root, "candidates", &array, NULL) == 0) {
			todo_candidates_update(array);
			todo_first_picker();
		} else if (strcmp(event, "card_states") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "states", &array, NULL) == 0) {
			todo_card_states_update(project_id, array);
		} else if (strcmp(event, "conversations") == 0 &&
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
todo_send_add(int64_t project_id, const char *title, int waiting)
{
	char	*escaped;

	escaped = todo_json_escape(title);
	todo_send("{\"op\":\"add\",\"project_id\":%lld,\"title\":\"%s\"%s}\n",
	    (long long)project_id, escaped, waiting ? ",\"waiting\":true" : "");
	free(escaped);
}

void
todo_add(int64_t project_id, const char *title)
{
	todo_send_add(project_id, title, 0);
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
	if (column != c->todo_column) {
		c->todo_column = column;
		c->todo_row = 0;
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
	struct todo		*t;
	struct todo_project	*p;
	enum todo_status	 from, status;
	int64_t			 project_id;
	int			 have_project, follow;

	t = todo_selected(c);
	if (t == NULL)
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
	have_project = todo_project_id(c->session, &project_id);
	if (have_project && (p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(c->session, p);
	todo_clamp_selection(c);
	if (follow)
		todo_sel_follow(c);
	todo_sel_save(c);
	if (have_project)
		todo_redraw(project_id, 0);
	else
		todo_show(c);
}

struct todo *
todo_selected(struct client *c)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (c == NULL || c->session == NULL || c->todo_column != 0)
		return (NULL);
	todo_clamp_selection(c);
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

	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (todo_project_id(s, &id) && id == project_id)
			todo_close_gone(s);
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
	int64_t		 project_id;

	if (s == NULL || s->curw == NULL)
		return (0);
	w = s->curw->window;
	if ((c->flags & CLIENT_TODO_WINDOW) && w->id == c->todo_window)
		return (1);
	return (todo_project_id(s, &project_id) && !todo_preview_window(w));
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
	int64_t	project_id;

	return (todo_project_id(c->session, &project_id) && !todo_typing(c));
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
	/* Settings are not per project: taking one off keeps them open. */
	if (c->todo_mode != TODO_MODE_SETTINGS)
		c->todo_mode = TODO_MODE_BOARD;
	todo_show(c);
}

static void
todo_reshow_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct client		*c;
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

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			todo_show(c);
	}
}

/*
 * A closed window makes tmux pick another one, which may not be the selected
 * card's. Fires before the winlink is removed, so show the card afterwards. A
 * resized window gets the details drawn again to fit.
 */
static void
todo_reshow_soon(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	struct timeval	tv = { 0 };

	evtimer_add(&todo_reshow_timer, &tv);
}

static void
todo_open(struct client *c, struct cmdq_item *item)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc;

	if (!todo_selected_card(c, &card, &t, &gc))
		return;

	wl = todo_card_window(c->session, &card, &gc);
	if (wl == NULL)
		wl = todo_spawn_card(c, item, &card, 0);
	if (wl != NULL)
		todo_enter(c, wl);
}

/* Start another conversation for the selected card and enter it. */
void
todo_new(struct client *c, struct cmdq_item *item, int shell)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };

	if (!todo_selected_card(c, &card, &t, &gc))
		return;
	if (shell)
		wl = todo_spawn_card(c, item, &card, 1);
	else
		wl = todo_spawn_card_agent(c, item, &card, todo_settings.agent);
	if (wl != NULL)
		todo_enter(c, wl);
}

/* Leave the window the keys are in for the board. */
static void
todo_back(struct client *c)
{
	c->flags &= ~CLIENT_TODO_WINDOW;
	c->flags |= CLIENT_REDRAWSTATUS;
	todo_close_gone(c->session);
	todo_show_card(c);
}

static enum prompt_result
todo_add_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_add_data	*add = data;

	if (s != NULL && *s != '\0' && (~c->flags & CLIENT_DEAD))
		todo_send_add(add->project_id, s, 0);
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
	if (!todo_project_id(c->session, &project_id))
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
	if (todo_event == NULL || !todo_project_id(c->session, &project_id))
		return;
	c->todo_quick_set = 1;
	c->todo_quick_project = project_id;
	c->todo_quick_after = todo_todo_last_id(project_id);
	todo_send_add(project_id, TODO_QUICK_TITLE, 1);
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
		id = todo_todo_find(project_id, TODO_QUICK_TITLE,
		    c->todo_quick_after + 1);
		if (id == 0)
			continue;
		c->todo_quick_set = 0;
		card.kind = TODO_CARD_TODO;
		card.id = id;
		c->todo_column = 0;
		c->todo_sel_kind = TODO_CARD_TODO;
		c->todo_sel_id = id;
		c->todo_sel_set = 1;
		todo_sel_follow(c);
		wl = todo_spawn_card_agent(c, NULL, &card,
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
	if (c == NULL || c->session == NULL || c->todo_column == 0)
		return (0);
	if (!todo_project_id(c->session, project_id))
		return (0);
	return (github_card_at(c->session, c->todo_column, c->todo_row,
	    card));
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
	todo_clamp_selection(c);
	todo_sel_save(c);
	todo_redraw(project_id, 0);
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
	struct session		*s, *first = NULL, *prev = NULL;
	struct session		*to = NULL;
	int64_t			 project_id;
	int			 found = 0;
	u_int			 n, i;

	if (!todo_project_id(c->session, &project_id))
		return;
	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c == c || (ts->c->flags & CLIENT_DEAD))
			todo_switch_free(ts);
	}
	n = todo_ordered_projects(&list);
	for (i = 0; i < n; i++) {
		if ((s = todo_project_session(list[i]->project_id)) == NULL)
			continue;
		if (found && delta > 0) {
			to = s;
			break;
		}
		if (list[i]->project_id == project_id) {
			if (delta < 0 && prev != NULL) {
				to = prev;
				break;
			}
			found = 1;
		}
		if (first == NULL)
			first = s;
		prev = s;
	}
	free(list);
	if (to == NULL && found)
		to = (delta > 0) ? first : prev;
	if (to != NULL && to != c->session)
		server_client_set_session(c, to);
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
	if (strcmp(action, "list") == 0 || strcmp(action, "show") == 0)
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
		if (todo_settings.nsnippets != 0)
			todo_snippet_dialog(c);
		else
			todo_open(c, item);
	}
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
	if (todo_helper_pid != -1)
		kill(todo_helper_pid, SIGTERM);
}

void
todo_start(void)
{
	evtimer_set(&todo_retry, todo_retry_callback, NULL);
	evtimer_set(&todo_save_timer, todo_save_callback, NULL);
	evtimer_set(&todo_done_timer, todo_done_callback, NULL);
	todo_reload_settings(NULL);
	todo_retry_callback(-1, 0, NULL);
	events_add_sink("client-session-changed", todo_session_changed, NULL);
	events_add_sink("client-session-changed", todo_start_callback, NULL);
	evtimer_set(&todo_reshow_timer, todo_reshow_callback, NULL);
	evtimer_set(&todo_spin_timer, todo_spin_callback, NULL);
	events_add_sink("window-unlinked", todo_reshow_soon, NULL);
	events_add_sink("window-closed", todo_window_closed, NULL);
	events_add_sink("window-resized", todo_reshow_soon, NULL);
}
