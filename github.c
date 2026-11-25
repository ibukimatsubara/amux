/*
 * GitHub cards for the side status line, from the amux-github server.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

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

/* Cards for a project, in the order amux-github sends them. */
struct github_card_item {
	int64_t			 number;
	int			 is_pr;
	int64_t			*issues;
	u_int			 nissues;
	char			*title;
	int			 column;
	char			**labels;
	u_int			 nlabels;
	char			**assignees;
	u_int			 nassignees;
	char			**reviewers;
	u_int			 nreviewers;
	char			*author;
	int			 author_trusted;
	char			*ci;
	char			*conflict;
	char			*state;
	char			*action;
	char			*pending;
	char			*failed;
	char			*head;
	int64_t			 comments;

	TAILQ_ENTRY(github_card_item) entry;
};
TAILQ_HEAD(github_card_items, github_card_item);

struct github_project {
	int64_t			 project_id;
	char			*login;
	char			*banner;
	int			 loaded;
	struct github_card_items cards;

	RB_ENTRY(github_project) entry;
};
static int	github_project_cmp(struct github_project *,
		    struct github_project *);
RB_HEAD(github_projects, github_project);
RB_GENERATE_STATIC(github_projects, github_project, entry, github_project_cmp);

static struct github_projects	 github_projects =
				    RB_INITIALIZER(&github_projects);
static struct bufferevent	*github_event;
static struct event		 github_retry;
static int			 github_fd = -1;
static pid_t			 github_pid = -1;
static int			 github_have_projects;
static struct events_sink	*github_created_sink;
static struct events_sink	*github_closed_sink;

static void	github_connect(void);
static void	github_retry_callback(int, short, void *);
static void	github_read_callback(struct bufferevent *, void *);
static void	github_error_callback(struct bufferevent *, short, void *);
static void	github_schedule_retry(void);
static void	github_disconnect(void);
static void	github_handle_line(const char *);
static void	github_update(int64_t, const char *, const char *,
		    struct json_node *, int);
static void	github_parse_strings(struct json_node *, const char *,
		    char ***, u_int *);
static struct github_card_item *github_find_card_item(
		    struct github_card_items *, int, int64_t);
static struct github_project *github_find_project(int64_t);
static struct github_project *github_session_project(struct session *);
static char	*github_json_escape(const char *);
static void printflike(1, 2) github_send(const char *, ...);
static char	*github_socket_path(void);
static int	github_probe(const char *);
static char	*github_program(void);
static pid_t	github_spawn(const char *);
static void	github_session_event(const char *, struct event_payload *,
		    void *);

static int
github_project_cmp(struct github_project *p1, struct github_project *p2)
{
	if (p1->project_id < p2->project_id)
		return (-1);
	if (p1->project_id > p2->project_id)
		return (1);
	return (0);
}

static struct github_project *
github_find_project(int64_t project_id)
{
	struct github_project	find;

	find.project_id = project_id;
	return (RB_FIND(github_projects, &github_projects, &find));
}

static struct github_project *
github_session_project(struct session *s)
{
	int64_t	project_id;

	if (!todo_project_id(s, &project_id))
		return (NULL);
	return (github_find_project(project_id));
}

const char *
github_banner(struct session *s)
{
	struct github_project	*p = github_session_project(s);

	if (p == NULL)
		return (NULL);
	return (p->banner);
}

u_int
github_card_count(struct session *s, u_int column)
{
	struct github_project	*p = github_session_project(s);
	struct github_card_item	*c;
	u_int			 count = 0;

	if (p == NULL || column == 0 || column >= 4)
		return (0);
	TAILQ_FOREACH(c, &p->cards, entry) {
		if (c->column == (int)column)
			count++;
	}
	return (count);
}

static void
github_card_fill(struct github_card *out, struct github_card_item *c)
{
	out->number = c->number;
	out->is_pr = c->is_pr;
	out->issues = c->issues;
	out->nissues = c->nissues;
	out->title = c->title;
	out->labels = c->labels;
	out->nlabels = c->nlabels;
	out->assignees = c->assignees;
	out->nassignees = c->nassignees;
	out->reviewers = c->reviewers;
	out->nreviewers = c->nreviewers;
	out->author = c->author;
	out->author_trusted = c->author_trusted;
	out->ci = c->ci;
	out->conflict = c->conflict;
	out->state = c->state;
	out->action = c->action;
	out->pending = c->pending;
	out->failed = c->failed;
	out->head = c->head;
	out->comments = c->comments;
}

int
github_card_at(struct session *s, u_int column, u_int row,
    struct github_card *out)
{
	struct github_project	*p = github_session_project(s);
	struct github_card_item	*c;
	u_int			 i = 0;

	if (p == NULL || column == 0 || column >= 4)
		return (0);
	TAILQ_FOREACH(c, &p->cards, entry) {
		if (c->column != (int)column)
			continue;
		if (i++ != row)
			continue;
		github_card_fill(out, c);
		return (1);
	}
	return (0);
}

int
github_card_find(int64_t project_id, int is_pr, int64_t number,
    struct github_card *out)
{
	struct github_project	*p = github_find_project(project_id);
	struct github_card_item	*c;

	if (p == NULL || (c = github_find_card_item(&p->cards, is_pr,
	    number)) == NULL)
		return (0);
	github_card_fill(out, c);
	return (1);
}

const char *
github_login(int64_t project_id)
{
	struct github_project	*p = github_find_project(project_id);

	if (p == NULL)
		return (NULL);
	return (p->login);
}

int
github_cards_loaded(int64_t project_id)
{
	struct github_project	*p = github_find_project(project_id);

	if (p == NULL)
		return (0);
	return (p->loaded);
}

/*
 * Whether a card is on the board. An Issue linked to a PR lives on inside the
 * PR's card.
 */
static int
github_card_in(struct github_project *p, int is_pr, int64_t number)
{
	struct github_card_item	*c;
	u_int			 i;

	TAILQ_FOREACH(c, &p->cards, entry) {
		if (c->is_pr == is_pr && c->number == number)
			return (1);
		if (is_pr || !c->is_pr)
			continue;
		for (i = 0; i < c->nissues; i++) {
			if (c->issues[i] == number)
				return (1);
		}
	}
	return (0);
}

int
github_card_exists(struct session *s, int is_pr, int64_t number)
{
	struct github_project	*p = github_session_project(s);

	if (p == NULL)
		return (0);
	return (github_card_in(p, is_pr, number));
}

int
github_card_exists_project(int64_t project_id, int is_pr, int64_t number)
{
	struct github_project	*p = github_find_project(project_id);

	if (p == NULL)
		return (0);
	return (github_card_in(p, is_pr, number));
}

static void
github_free_card(struct github_card_item *c)
{
	u_int	i;

	free(c->issues);
	free(c->title);
	for (i = 0; i < c->nlabels; i++)
		free(c->labels[i]);
	free(c->labels);
	for (i = 0; i < c->nassignees; i++)
		free(c->assignees[i]);
	free(c->assignees);
	for (i = 0; i < c->nreviewers; i++)
		free(c->reviewers[i]);
	free(c->reviewers);
	free(c->author);
	free(c->ci);
	free(c->conflict);
	free(c->state);
	free(c->action);
	free(c->pending);
	free(c->failed);
	free(c->head);
	free(c);
}

static void
github_parse_strings(struct json_node *node, const char *key,
    char ***out, u_int *count)
{
	struct json_node	*array, *member;
	const char		*value;

	*out = NULL;
	*count = 0;
	if (json_find_array(node, key, &array, NULL) != 0)
		return;
	for (member = json_array_first(array); member != NULL;
	    member = json_array_next(member)) {
		if (json_get_string(member, &value) != 0)
			continue;
		*out = xreallocarray(*out, *count + 1, sizeof **out);
		(*out)[(*count)++] = json_decode_string(value);
	}
}

static struct github_card_item *
github_find_card_item(struct github_card_items *cards, int is_pr,
    int64_t number)
{
	struct github_card_item	*c;

	TAILQ_FOREACH(c, cards, entry) {
		if (c->is_pr == is_pr && c->number == number)
			return (c);
	}
	return (NULL);
}

struct github_order {
	struct github_card_item	*item;
	int			 column;
	int			 group;
	int64_t			 when;
};

static int
github_order_cmp(const void *pa, const void *pb)
{
	const struct github_order	*a = pa, *b = pb;

	if (a->column != b->column)
		return (a->column < b->column ? -1 : 1);
	if (a->group != b->group)
		return (a->group < b->group ? -1 : 1);
	if (a->when != b->when)
		return (a->when > b->when ? -1 : 1);
	if (a->item->number != b->item->number)
		return (a->item->number < b->item->number ? -1 : 1);
	return (0);
}

/* Put the cards of each column in the order the board shows them. */
void
github_cards_resort(int64_t project_id)
{
	struct github_project	*p = github_find_project(project_id);
	struct github_order	*order;
	struct github_card_item	*c;
	struct github_card	 gc = { 0 };
	struct session		*s;
	u_int			 n = 0, i;

	if (p == NULL)
		return;
	TAILQ_FOREACH(c, &p->cards, entry)
		n++;
	if (n == 0)
		return;
	s = todo_project_session(project_id);
	order = xcalloc(n, sizeof *order);
	i = 0;
	TAILQ_FOREACH(c, &p->cards, entry) {
		gc.number = c->number;
		gc.is_pr = c->is_pr;
		gc.issues = c->issues;
		gc.nissues = c->nissues;
		gc.state = c->state;
		order[i].item = c;
		order[i].column = c->column;
		order[i].group = todo_github_order(s, &gc, &order[i].when);
		i++;
	}
	qsort(order, n, sizeof *order, github_order_cmp);
	while (!TAILQ_EMPTY(&p->cards)) {
		c = TAILQ_FIRST(&p->cards);
		TAILQ_REMOVE(&p->cards, c, entry);
	}
	for (i = 0; i < n; i++)
		TAILQ_INSERT_TAIL(&p->cards, order[i].item, entry);
	free(order);
}

static void
github_update(int64_t project_id, const char *login, const char *banner,
    struct json_node *members, int loaded)
{
	struct github_project	*p;
	struct github_card_items cards;
	struct github_card_item	*c, *old;
	struct github_card	*public;
	struct json_node	*node, *issues, *issue;
	const char		*title, *column, *value;
	int64_t			 number, n;
	u_int			 i, public_count;
	int			 col, trusted;

	p = github_find_project(project_id);
	if (p == NULL) {
		p = xmalloc(sizeof *p);
		p->project_id = project_id;
		p->login = NULL;
		p->banner = NULL;
		p->loaded = 0;
		TAILQ_INIT(&p->cards);
		RB_INSERT(github_projects, &github_projects, p);
	}
	free(p->login);
	p->login = NULL;
	if (login != NULL)
		p->login = json_decode_string(login);

	TAILQ_INIT(&cards);
	for (node = json_array_first(members); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_number(node, "number", &number, NULL) != 0)
			continue;
		if (json_find_string(node, "title", &title, NULL) != 0)
			continue;
		if (json_find_string(node, "column", &column, NULL) != 0)
			continue;
		if (strcmp(column, "implementation") == 0)
			col = 1;
		else if (strcmp(column, "review") == 0)
			col = 2;
		else if (strcmp(column, "approved") == 0)
			col = 3;
		else
			continue;

		c = xcalloc(1, sizeof *c);
		c->number = number;
		c->title = json_decode_string(title);
		c->column = col;
		if (json_find_string(node, "kind", &value, NULL) == 0 &&
		    strcmp(value, "pr") == 0)
			c->is_pr = 1;
		old = github_find_card_item(&p->cards, c->is_pr, c->number);
		if (old != NULL) {
			/* The failure that follows a pending action has only the
			 * reason, so carry the action over to name it. */
			c->action = old->action;
			old->action = NULL;
		}
		if (json_find_array(node, "issues", &issues, NULL) == 0) {
			for (issue = json_array_first(issues); issue != NULL;
			    issue = json_array_next(issue)) {
				if (json_get_number(issue, &n) != 0)
					continue;
				c->issues = xreallocarray(c->issues,
				    c->nissues + 1, sizeof *c->issues);
				c->issues[c->nissues++] = n;
			}
		}
		github_parse_strings(node, "labels", &c->labels,
		    &c->nlabels);
		github_parse_strings(node, "assignees", &c->assignees,
		    &c->nassignees);
		github_parse_strings(node, "reviewers", &c->reviewers,
		    &c->nreviewers);
		if (json_find_string(node, "author", &value, NULL) == 0)
			c->author = json_decode_string(value);
		if (json_find_boolean(node, "author_trusted", &trusted,
		    NULL) == 0)
			c->author_trusted = trusted;
		if (json_find_string(node, "ci", &value, NULL) == 0)
			c->ci = json_decode_string(value);
		if (json_find_string(node, "conflict", &value, NULL) == 0)
			c->conflict = json_decode_string(value);
		if (json_find_string(node, "state", &value, NULL) == 0)
			c->state = json_decode_string(value);
		if (json_find_string(node, "pending", &value, NULL) == 0)
			c->pending = json_decode_string(value);
		if (c->pending != NULL) {
			free(c->action);
			c->action = xstrdup(c->pending);
		}
		if (json_find_string(node, "failed", &value, NULL) == 0)
			c->failed = json_decode_string(value);
		if (json_find_string(node, "head", &value, NULL) == 0)
			c->head = json_decode_string(value);
		if (json_find_number(node, "comments", &n, NULL) == 0)
			c->comments = n;
		TAILQ_INSERT_TAIL(&cards, c, entry);
	}

	public_count = 0;
	TAILQ_FOREACH(c, &cards, entry)
		public_count++;
	public = xcalloc(public_count == 0 ? 1 : public_count,
	    sizeof *public);
	i = 0;
	TAILQ_FOREACH(c, &cards, entry)
		github_card_fill(&public[i++], c);
	/* The previous cards are still in p->cards for schedule to compare. */
	schedule_cards_changed(project_id, p->login, public, public_count,
	    loaded);
	free(public);

	while (!TAILQ_EMPTY(&p->cards)) {
		c = TAILQ_FIRST(&p->cards);
		TAILQ_REMOVE(&p->cards, c, entry);
		github_free_card(c);
	}
	while (!TAILQ_EMPTY(&cards)) {
		c = TAILQ_FIRST(&cards);
		TAILQ_REMOVE(&cards, c, entry);
		TAILQ_INSERT_TAIL(&p->cards, c, entry);
	}
	if (loaded)
		p->loaded = 1;
	free(p->banner);
	p->banner = NULL;
	if (banner != NULL)
		p->banner = json_decode_string(banner);

	github_cards_resort(project_id);
	todo_cards_changed(project_id, loaded);
}

static void
github_handle_line(const char *line)
{
	struct json_node	*root, *cards;
	const char		*event, *project, *banner, *login;
	int64_t			 project_id;
	const char		*errstr;
	int			 loaded = 1;

	if ((root = json_parse_extended(line, NULL)) == NULL)
		return;
	if (json_find_string(root, "event", &event, NULL) == 0 &&
	    strcmp(event, "cards") == 0 &&
	    json_find_string(root, "project", &project, NULL) == 0 &&
	    json_find_array(root, "cards", &cards, NULL) == 0) {
		project_id = strtonum(project, 0, LLONG_MAX, &errstr);
		if (errstr == NULL) {
			banner = NULL;
			login = NULL;
			json_find_string(root, "banner", &banner, NULL);
			json_find_string(root, "login", &login, NULL);
			json_find_boolean(root, "loaded", &loaded, NULL);
			github_update(project_id, login, banner, cards, loaded);
		}
	}
	json_destroy_node(root);
}

static void
github_read_callback(__unused struct bufferevent *bufev, __unused void *data)
{
	char	*line;

	for (;;) {
		line = evbuffer_readln(github_event->input, NULL, EVBUFFER_EOL_LF);
		if (line == NULL)
			break;
		github_handle_line(line);
		free(line);
	}
}

static void
github_error_callback(__unused struct bufferevent *bufev,
    __unused short what, __unused void *data)
{
	github_disconnect();
	github_schedule_retry();
}

static void
github_schedule_retry(void)
{
	struct timeval	tv = { .tv_sec = 1 };

	evtimer_add(&github_retry, &tv);
}

static void
github_disconnect(void)
{
	if (github_event != NULL) {
		bufferevent_free(github_event);
		github_event = NULL;
	}
	if (github_fd != -1) {
		close(github_fd);
		github_fd = -1;
	}
}

static char *
github_socket_path(void)
{
	char		*value = getenv("AMUX_GITHUB_SOCKET");
	const char	*home;
	char		*path;

	if (value != NULL && *value != '\0')
		return (xstrdup(value));
	home = find_home();
	if (home == NULL)
		return (NULL);
	xasprintf(&path, "%s/.local/state/amux/github.sock", home);
	return (path);
}

static char *
github_json_escape(const char *s)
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

static void
github_send(const char *fmt, ...)
{
	va_list	ap;
	char	*line;

	if (github_event == NULL)
		return;
	va_start(ap, fmt);
	xvasprintf(&line, fmt, ap);
	va_end(ap);
	bufferevent_write(github_event, line, strlen(line));
	free(line);
}

void
github_projects_changed(void)
{
	struct evbuffer		*buffer;
	struct session		*s;
	int64_t			 project_id;
	char			*dir;
	int			 first = 1, count = 0;
	char			*out;

	if (github_event == NULL)
		return;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	evbuffer_add(buffer, "{\"op\":\"set_projects\",\"projects\":[", 33);
	RB_FOREACH(s, sessions, &sessions) {
		if (!todo_project_id(s, &project_id))
			continue;
		dir = github_json_escape(s->cwd);
		evbuffer_add_printf(buffer, "%s{\"id\":\"%lld\",\"dir\":\"%s\"}",
		    first ? "" : ",", (long long)project_id, dir);
		free(dir);
		first = 0;
		count++;
	}
	evbuffer_add(buffer, "]}\n", 3);

	/*
	 * Another amux server may share amux-github; only the server that
	 * started it, or one that already sent projects, may clear the list.
	 */
	if (count == 0 && github_pid <= 0 && !github_have_projects) {
		evbuffer_free(buffer);
		return;
	}
	github_have_projects = count != 0;

	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	bufferevent_write(github_event, out, strlen(out));
	free(out);
}

void
github_ai_state_changed(struct session *s, const char *state)
{
	int64_t	project_id;

	todo_ai_state_changed(s);
	if (state == NULL || strcmp(state, "replied") != 0)
		return;
	if (!todo_project_id(s, &project_id))
		return;
	github_send("{\"op\":\"sync\",\"project\":\"%lld\"}\n",
	    (long long)project_id);
}

void
github_action(int64_t project_id, int64_t number, const char *action)
{
	github_send("{\"op\":\"action\",\"project\":\"%lld\",\"number\":%lld,"
	    "\"action\":\"%s\"}\n", (long long)project_id,
	    (long long)number, action);
}

static int
github_probe(const char *path)
{
	struct sockaddr_un	sa;
	int			fd;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (strlcpy(sa.sun_path, path, sizeof sa.sun_path) >=
	    sizeof sa.sun_path)
		return (0);
	if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		return (0);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == -1) {
		close(fd);
		return (0);
	}
	close(fd);
	return (1);
}

static char *
github_program(void)
{
	const char	*path, *look;
	char		*copy, *dir, *next;
	char		*program;

	if ((program = todo_sibling_path("amux-github")) != NULL)
		return (program);

	path = getenv("PATH");
	if (path == NULL)
		return (NULL);
	copy = xstrdup(path);
	for (dir = copy; (next = strsep(&dir, ":")) != NULL; ) {
		look = next;
		if (*look == '\0')
			look = ".";
		xasprintf(&program, "%s/amux-github", look);
		if (access(program, X_OK) == 0) {
			free(copy);
			return (program);
		}
		free(program);
	}
	free(copy);
	return (NULL);
}

static pid_t
github_spawn(const char *program)
{
	pid_t	pid;

	switch (pid = fork()) {
	case -1:
		return (-1);
	case 0:
		closefrom(STDERR_FILENO + 1);
		execl(program, program, "serve", (char *)NULL);
		_exit(127);
	default:
		return (pid);
	}
}

static void
github_connect(void)
{
	struct sockaddr_un	sa;
	char			*path;
	int			 fd;

	if ((path = github_socket_path()) == NULL)
		goto fail;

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

	github_fd = fd;
	github_event = bufferevent_new(fd, github_read_callback, NULL,
	    github_error_callback, NULL);
	if (github_event == NULL) {
		close(fd);
		github_fd = -1;
		goto fail_free;
	}
	bufferevent_enable(github_event, EV_READ|EV_WRITE);
	github_send("{\"op\":\"subscribe\"}\n");
	github_projects_changed();

	free(path);
	return;

fail_free:
	free(path);
fail:
	github_schedule_retry();
}

static void
github_retry_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	github_connect();
}

static void
github_session_event(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	github_projects_changed();
}

void
github_start(void)
{
	char	*path, *program;

	evtimer_set(&github_retry, github_retry_callback, NULL);
	github_created_sink = events_add_sink("session-created",
	    github_session_event, NULL);
	github_closed_sink = events_add_sink("session-closed",
	    github_session_event, NULL);

	path = github_socket_path();
	if (path != NULL && !github_probe(path)) {
		program = github_program();
		if (program != NULL) {
			github_pid = github_spawn(program);
			free(program);
		}
	}
	free(path);

	github_connect();
}

void
github_stop(void)
{
	if (github_pid > 0) {
		kill(github_pid, SIGTERM);
		github_pid = -1;
	}
	github_disconnect();
	events_remove_sink(github_created_sink);
	events_remove_sink(github_closed_sink);
	github_created_sink = github_closed_sink = NULL;
}
