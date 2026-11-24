/*
 * TODO list for the side status line, from the amux-todo server.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <errno.h>
#include <event.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"

struct todo_project {
	char			*name;
	char			*text;

	RB_ENTRY(todo_project)	 entry;
};
static int	todo_project_cmp(struct todo_project *, struct todo_project *);
RB_HEAD(todo_projects, todo_project);
RB_GENERATE_STATIC(todo_projects, todo_project, entry, todo_project_cmp);

static struct todo_projects	 todo_projects = RB_INITIALIZER(&todo_projects);
static struct bufferevent	*todo_event;
static struct event		 todo_retry;
static int			 todo_fd = -1;

static void	todo_connect(void);
static void	todo_retry_callback(int, short, void *);
static void	todo_read_callback(struct bufferevent *, void *);
static void	todo_error_callback(struct bufferevent *, short, void *);
static void	todo_schedule_retry(void);
static void	todo_disconnect(void);
static void	todo_clear(void);
static void	todo_redraw(const char *);
static void	todo_handle_line(const char *);
static void	todo_update(const char *, char *);

static int
todo_project_cmp(struct todo_project *p1, struct todo_project *p2)
{
	return (strcmp(p1->name, p2->name));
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

	RB_FOREACH_SAFE(p, todo_projects, &todo_projects, p1) {
		RB_REMOVE(todo_projects, &todo_projects, p);
		free(p->name);
		free(p->text);
		free(p);
	}
}

static void
todo_redraw(const char *name)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		if (name != NULL && strcmp(c->session->name, name) != 0)
			continue;
		c->flags |= CLIENT_REDRAWSTATUS;
	}
}

static void
todo_update(const char *name, char *text)
{
	struct todo_project	*p, find;

	find.name = (char *)name;
	if ((p = RB_FIND(todo_projects, &todo_projects, &find)) == NULL) {
		p = xmalloc(sizeof *p);
		p->name = xstrdup(name);
		p->text = NULL;
		RB_INSERT(todo_projects, &todo_projects, p);
	}
	free(p->text);
	p->text = text;
	todo_redraw(name);
}

const char *
todo_get(const char *name)
{
	struct todo_project	 find, *p;

	find.name = (char *)name;
	if ((p = RB_FIND(todo_projects, &todo_projects, &find)) == NULL)
		return (NULL);
	return (p->text);
}

static void
todo_handle_line(const char *line)
{
	struct json_node	*root, *todos, *todo;
	struct evbuffer		*buffer;
	const char		*event, *project, *title, *status;
	char			*text;
	int			 first = 1;

	if ((root = json_parse(line, NULL)) == NULL)
		return;
	if (json_find_string(root, "event", &event, NULL) == 0 &&
	    strcmp(event, "todos") == 0 &&
	    json_find_string(root, "project", &project, NULL) == 0 &&
	    json_find_array(root, "todos", &todos, NULL) == 0) {
		buffer = evbuffer_new();
		if (buffer == NULL)
			fatalx("out of memory");
		for (todo = json_array_first(todos); todo != NULL;
		    todo = json_array_next(todo)) {
			if (json_find_string(todo, "title", &title, NULL) != 0)
				continue;
			if (json_find_string(todo, "status", &status, NULL) != 0)
				continue;
			if (!first)
				evbuffer_add(buffer, "\n", 1);
			first = 0;
			if (strcmp(status, "doing") == 0)
				evbuffer_add(buffer, "[>] ", 4);
			else if (strcmp(status, "done") == 0)
				evbuffer_add(buffer, "[x] ", 4);
			else
				evbuffer_add(buffer, "[ ] ", 4);
			for (; *title != '\0'; title++) {
				/* json_parse leaves string escapes in place. */
				if (*title == '\\' && title[1] != '\0')
					title++;
				if (*title == '#')
					evbuffer_add(buffer, "#", 1);
				evbuffer_add(buffer, title, 1);
			}
		}
		text = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
		evbuffer_free(buffer);
		todo_update(project, text);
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
	todo_redraw(NULL);
	todo_schedule_retry();
}

static void
todo_connect(void)
{
	struct sockaddr_un	sa;
	const char		*path, *home;
	char			*allocated = NULL;
	int			 fd;

	if ((path = getenv("AMUX_TODO_SOCKET")) == NULL) {
		if ((home = getenv("HOME")) == NULL) {
			todo_schedule_retry();
			return;
		}
		xasprintf(&allocated, "%s/.local/state/amux/todo.sock", home);
		path = allocated;
	}

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (strlcpy(sa.sun_path, path, sizeof sa.sun_path) >=
	    sizeof sa.sun_path)
		goto fail;

	if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		goto fail;
	setblocking(fd, 0);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == -1 &&
	    errno != EINPROGRESS) {
		close(fd);
		goto fail;
	}

	todo_fd = fd;
	todo_event = bufferevent_new(fd, todo_read_callback, NULL,
	    todo_error_callback, NULL);
	if (todo_event == NULL) {
		close(fd);
		todo_fd = -1;
		goto fail;
	}
	bufferevent_enable(todo_event, EV_READ|EV_WRITE);
	bufferevent_write(todo_event, "{\"op\":\"subscribe\"}\n",
	    strlen("{\"op\":\"subscribe\"}\n"));

	free(allocated);
	return;

fail:
	free(allocated);
	todo_schedule_retry();
}

static void
todo_retry_callback(__unused int fd, __unused short events, __unused void *data)
{
	todo_connect();
}

void
todo_start(void)
{
	evtimer_set(&todo_retry, todo_retry_callback, NULL);
	todo_connect();
}
