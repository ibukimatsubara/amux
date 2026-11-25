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
	int			 needs_fix;
	char			*pending;
	char			*failed;

	TAILQ_ENTRY(github_card_item) entry;
};
TAILQ_HEAD(github_card_items, github_card_item);

struct github_project {
	int64_t			 project_id;
	char			*banner;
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
static void	github_update(int64_t, const char *, struct json_node *);
static void	github_free_cards(struct github_project *);
static struct github_project *github_find_project(int64_t);
static struct github_project *github_session_project(struct session *);
static char	*github_json_escape(const char *);
static char	*github_decode(const char *);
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
		out->number = c->number;
		out->is_pr = c->is_pr;
		out->issues = c->issues;
		out->nissues = c->nissues;
		out->title = c->title;
		out->needs_fix = c->needs_fix;
		out->pending = c->pending;
		out->failed = c->failed;
		return (1);
	}
	return (0);
}

/*
 * Whether a card is on the board. An Issue linked to a PR lives on inside the
 * PR's card.
 */
int
github_card_exists(struct session *s, int is_pr, int64_t number)
{
	struct github_project	*p = github_session_project(s);
	struct github_card_item	*c;
	u_int			 i;

	if (p == NULL)
		return (0);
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

static char *
github_decode(const char *value)
{
	const char	*cp;
	char		*out, *p;

	p = out = xmalloc(strlen(value) + 1);
	for (cp = value; *cp != '\0'; cp++) {
		/* json_parse leaves string escapes in place. */
		if (*cp == '\\' && cp[1] != '\0')
			cp++;
		*p++ = *cp;
	}
	*p = '\0';
	return (out);
}

static void
github_free_cards(struct github_project *p)
{
	struct github_card_item	*c;

	while (!TAILQ_EMPTY(&p->cards)) {
		c = TAILQ_FIRST(&p->cards);
		TAILQ_REMOVE(&p->cards, c, entry);
		free(c->issues);
		free(c->title);
		free(c->pending);
		free(c->failed);
		free(c);
	}
	free(p->banner);
	p->banner = NULL;
}

static void
github_update(int64_t project_id, const char *banner, struct json_node *members)
{
	struct github_project	*p;
	struct github_card_item	*c;
	struct json_node	*node, *issues, *issue;
	const char		*title, *column, *value;
	int64_t			 number, n;
	int			 needs_fix, col;

	p = github_find_project(project_id);
	if (p == NULL) {
		p = xmalloc(sizeof *p);
		p->project_id = project_id;
		p->banner = NULL;
		TAILQ_INIT(&p->cards);
		RB_INSERT(github_projects, &github_projects, p);
	}
	github_free_cards(p);
	if (banner != NULL)
		p->banner = github_decode(banner);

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
		needs_fix = 0;
		json_find_boolean(node, "needs_fix", &needs_fix, NULL);

		c = xcalloc(1, sizeof *c);
		c->number = number;
		c->title = github_decode(title);
		c->column = col;
		c->needs_fix = needs_fix;
		if (json_find_string(node, "kind", &value, NULL) == 0 &&
		    strcmp(value, "pr") == 0)
			c->is_pr = 1;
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
		if (json_find_string(node, "pending", &value, NULL) == 0)
			c->pending = github_decode(value);
		if (json_find_string(node, "failed", &value, NULL) == 0)
			c->failed = github_decode(value);
		TAILQ_INSERT_TAIL(&p->cards, c, entry);
	}

	todo_cards_changed(project_id);
}

static void
github_handle_line(const char *line)
{
	struct json_node	*root, *cards;
	const char		*event, *project, *banner;
	int64_t			 project_id;
	const char		*errstr;

	if ((root = json_parse_extended(line, NULL)) == NULL)
		return;
	if (json_find_string(root, "event", &event, NULL) == 0 &&
	    strcmp(event, "cards") == 0 &&
	    json_find_string(root, "project", &project, NULL) == 0 &&
	    json_find_array(root, "cards", &cards, NULL) == 0) {
		project_id = strtonum(project, 0, LLONG_MAX, &errstr);
		if (errstr == NULL) {
			banner = NULL;
			json_find_string(root, "banner", &banner, NULL);
			github_update(project_id, banner, cards);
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
