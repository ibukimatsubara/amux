/*
 * TODO list for the side status line, from the amux-todo server.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <errno.h>
#include <event.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"

/* TODO item status. */
enum todo_status {
	TODO_STATUS_TODO,
	TODO_STATUS_DOING,
	TODO_STATUS_DONE
};

static const char *todo_status_names[] = {
	"todo",
	"doing",
	"done"
};

/* TODO side status actions. */
enum todo_action {
	TODO_ACTION_DOWN,
	TODO_ACTION_UP,
	TODO_ACTION_LEFT,
	TODO_ACTION_RIGHT,
	TODO_ACTION_NEXT,
	TODO_ACTION_ADD,
	TODO_ACTION_CYCLE,
	TODO_ACTION_MENU,
	TODO_ACTION_COUNT
};

static const char *todo_action_names[] = {
	"down",
	"up",
	"left",
	"right",
	"next",
	"add",
	"cycle",
	"menu"
};

static const char *todo_action_defaults[] = {
	"j",
	"k",
	"h",
	"l",
	"Tab",
	"a",
	"Space",
	"m"
};

#define TODO_COLUMNS		4
#define TODO_WIDTH_DEFAULT	67

/* TODO item. */
struct todo {
	int64_t			 id;
	char			*title;
	enum todo_status	 status;

	TAILQ_ENTRY(todo)	 entry;
};
TAILQ_HEAD(todo_items, todo);

/* TODOs for a project. */
struct todo_project {
	int64_t			 project_id;
	struct todo_items	 todos;

	RB_ENTRY(todo_project)	 entry;
};
static int	todo_project_cmp(struct todo_project *, struct todo_project *);
RB_HEAD(todo_projects, todo_project);
RB_GENERATE_STATIC(todo_projects, todo_project, entry, todo_project_cmp);

/* TODO settings from settings.json. */
struct todo_settings {
	key_code	keys[TODO_ACTION_COUNT];
	u_int		width_percent;
};

static struct todo_projects	 todo_projects = RB_INITIALIZER(&todo_projects);
static struct todo_settings	 todo_settings = {
	.width_percent = TODO_WIDTH_DEFAULT
};
static struct bufferevent	*todo_event;
static struct event		 todo_retry;
static int			 todo_fd = -1;

struct todo_add_data {
	int64_t			 project_id;
};

static void	todo_connect(void);
static void	todo_retry_callback(int, short, void *);
static void	todo_read_callback(struct bufferevent *, void *);
static void	todo_error_callback(struct bufferevent *, short, void *);
static void	todo_schedule_retry(void);
static void	todo_disconnect(void);
static void	todo_clear(void);
static void	todo_redraw(int64_t, int);
static void	todo_clamp_selection(struct client *);
static u_int	todo_column_count(struct session *, u_int);
static u_int	todo_max_count(struct session *);
static int	todo_selected_github(struct client *, struct github_card *,
		    int64_t *);
static void	todo_clamp_offset(struct client *, u_int, u_int);
static void	todo_handle_line(const char *);
static void	todo_update(int64_t, struct json_node *);
static struct todo_project *todo_find_project(int64_t);
static u_int	todo_content_width(struct client *);
static void	todo_column_widths(u_int, u_int *);
static u_int	todo_items_count(struct todo_items *);
static struct todo *todo_item_at(struct todo_items *, u_int);
static u_int	todo_add_text(struct evbuffer *, const char *, u_int);
static u_int	todo_add_literal(struct evbuffer *, const char *, u_int);
static u_int	todo_add_card(struct evbuffer *, struct todo *, u_int);
static u_int	todo_add_github_card(struct evbuffer *,
		    struct github_card *, u_int);
static void	todo_pad(struct evbuffer *, u_int, u_int);
static void	todo_add_heading(struct evbuffer *, const char *, u_int);
static char	*todo_json_escape(const char *);
static void printflike(1, 2) todo_send(const char *, ...);
static void	todo_send_add(int64_t, const char *);
static void	todo_send_status(int64_t, enum todo_status);
static void	todo_move(struct client *, int, int);
static void	todo_cycle(struct client *);
static void	todo_menu(struct client *);
static void	todo_action(struct client *, const char *);
static void	todo_prompt_add(struct client *);
static enum prompt_result todo_add_callback(struct client *, void *,
		    const char *, enum prompt_key_result);
static void	todo_add_free(void *);
static void	todo_settings_defaults(void);
static void	todo_settings_parse(struct json_node *);
static char	*todo_settings_read(void);
static void	todo_bind_keys(void);
static void	todo_unbind_keys(void);
static enum cmd_retval cmd_todo_exec(struct cmd *, struct cmdq_item *);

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

	RB_FOREACH_SAFE(p, todo_projects, &todo_projects, p1) {
		RB_REMOVE(todo_projects, &todo_projects, p);
		while (!TAILQ_EMPTY(&p->todos)) {
			t = TAILQ_FIRST(&p->todos);
			TAILQ_REMOVE(&p->todos, t, entry);
			free(t->title);
			free(t);
		}
		free(p);
	}
}

static struct todo_project *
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

static u_int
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

static void
todo_clamp_selection(struct client *c)
{
	u_int	count, max;

	count = todo_column_count(c->session, c->todo_column);
	max = count == 0 ? 0 : count - 1;
	if (c->todo_row > max)
		c->todo_row = max;
}

/*
 * Move the first visible row so that the selected row is on screen, keeping the
 * list within its bounds. The offset belongs to the client, like the selection.
 */
static void
todo_clamp_offset(struct client *c, u_int count, u_int visible)
{
	u_int	max;

	if (visible == 0 || count <= visible) {
		c->todo_offset = 0;
		return;
	}
	max = count - visible;
	if (c->todo_offset > max)
		c->todo_offset = max;
	if (c->todo_row < c->todo_offset)
		c->todo_offset = c->todo_row;
	else if (c->todo_row >= c->todo_offset + visible)
		c->todo_offset = c->todo_row - visible + 1;
	if (c->todo_offset > max)
		c->todo_offset = max;
}

static void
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
		todo_clamp_selection(c);
		c->flags |= CLIENT_REDRAWSTATUS;
	}
}

void
todo_redraw_project(int64_t project_id)
{
	todo_redraw(project_id, 0);
}

/* Get the width of the TODO side status. */
u_int
todo_width(struct client *c)
{
	u_int	sx;

	if (c == NULL || c->tty.sx == 0)
		sx = 80;
	else
		sx = c->tty.sx;
	return (sx * todo_settings.width_percent / 100);
}

static u_int
todo_content_width(struct client *c)
{
	u_int	width = todo_width(c);

	/* The side status line uses the edge column next to the window. */
	if (width >= 2)
		width--;
	return (width);
}

static void
todo_column_widths(u_int width, u_int *columns)
{
	u_int	i, base = width / TODO_COLUMNS;

	for (i = 0; i < TODO_COLUMNS; i++)
		columns[i] = base;
	columns[TODO_COLUMNS - 1] += width % TODO_COLUMNS;
}

static u_int
todo_add_text(struct evbuffer *buffer, const char *text, u_int width)
{
	char	*trimmed;
	u_int	 used;

	if (text == NULL || width == 0)
		return (0);
	trimmed = format_trim_left(text, width);
	used = format_width(trimmed);
	evbuffer_add(buffer, trimmed, strlen(trimmed));
	free(trimmed);
	return (used);
}

static u_int
todo_add_literal(struct evbuffer *buffer, const char *text, u_int width)
{
	struct evbuffer	*card;
	const char	*cp;
	char		*raw, *trimmed;
	u_int		 used;

	if (width == 0 || text == NULL)
		return (0);
	card = evbuffer_new();
	if (card == NULL)
		fatalx("out of memory");
	for (cp = text; *cp != '\0'; cp++) {
		/* format_draw reads # as the start of a style. */
		if (*cp == '#')
			evbuffer_add(card, "##", 2);
		else
			evbuffer_add(card, cp, 1);
	}
	raw = xmemdup(EVBUFFER_DATA(card), EVBUFFER_LENGTH(card));
	evbuffer_free(card);

	trimmed = format_trim_left(raw, width);
	free(raw);
	used = format_width(trimmed);
	evbuffer_add(buffer, trimmed, strlen(trimmed));
	free(trimmed);
	todo_pad(buffer, used, width);
	return (used);
}

static u_int
todo_add_card(struct evbuffer *buffer, struct todo *todo, u_int width)
{
	const char	*prefix;
	char		*text;
	u_int		 used;

	switch (todo->status) {
	case TODO_STATUS_DOING:
		prefix = "[>] ";
		break;
	case TODO_STATUS_DONE:
		prefix = "[x] ";
		break;
	default:
		prefix = "[ ] ";
		break;
	}
	xasprintf(&text, "%s%s", prefix, todo->title);
	used = todo_add_literal(buffer, text, width);
	free(text);
	return (used);
}

static u_int
todo_add_github_card(struct evbuffer *buffer, struct github_card *card,
    u_int width)
{
	struct evbuffer	*text;
	char		*raw;
	u_int		 used;

	text = evbuffer_new();
	if (text == NULL)
		fatalx("out of memory");
	evbuffer_add_printf(text, "#%lld %s", (long long)card->number,
	    card->title);
	if (card->needs_fix)
		evbuffer_add(text, " 修正待ち", strlen(" 修正待ち"));
	if (card->pending != NULL)
		evbuffer_add(text, " 操作中", strlen(" 操作中"));
	else if (card->failed != NULL)
		evbuffer_add_printf(text, " 失敗: %s", card->failed);
	raw = xmemdup(EVBUFFER_DATA(text), EVBUFFER_LENGTH(text));
	evbuffer_free(text);

	used = todo_add_literal(buffer, raw, width);
	free(raw);
	return (used);
}

static u_int
todo_items_count(struct todo_items *items)
{
	struct todo	*t;
	u_int		 count = 0;

	if (items != NULL) {
		TAILQ_FOREACH(t, items, entry)
			count++;
	}
	return (count);
}

static struct todo *
todo_item_at(struct todo_items *items, u_int row)
{
	struct todo	*t;
	u_int		 i = 0;

	if (items == NULL)
		return (NULL);
	TAILQ_FOREACH(t, items, entry) {
		if (i == row)
			return (t);
		i++;
	}
	return (NULL);
}

static void
todo_pad(struct evbuffer *buffer, u_int used, u_int width)
{
	while (used < width) {
		evbuffer_add(buffer, " ", 1);
		used++;
	}
}

static void
todo_add_heading(struct evbuffer *buffer, const char *heading, u_int width)
{
	u_int	used;

	used = todo_add_text(buffer, heading, width);
	todo_pad(buffer, used, width);
}

/*
 * Build the side status format for client c. The selection is per client so
 * that separate clients can look at different sessions and cards.
 */
char *
todo_get(struct client *c, struct session *s)
{
	struct evbuffer		*buffer;
	struct todo_project	*p = NULL;
	struct todo		*t;
	struct github_card	 card;
	const char		*banner;
	int64_t			 project_id;
	u_int			 columns[TODO_COLUMNS];
	u_int			 width, column = 0, row = 0, i;
	char			*out;
	const char		*headings[TODO_COLUMNS] = {
		"TODO", "実装", "レビュー", "承認済み"
	};
	struct todo_items	*items = NULL;
	u_int			 count, visible = 0, limit, offset = 0, end;
	u_int			 j;
	int			 selected;

	if (s == NULL)
		return (NULL);
	if (c != NULL)
		todo_clamp_selection(c);

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	width = todo_content_width(c);
	if (width != 0) {
		todo_column_widths(width, columns);
		if (c != NULL) {
			column = c->todo_column;
			row = c->todo_row;
		}

		banner = github_banner(s);
		if (banner != NULL) {
			todo_add_literal(buffer, banner, width);
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
		}

		for (i = 0; i < TODO_COLUMNS; i++) {
			selected = (c != NULL && i == column);
			if (selected) {
				evbuffer_add(buffer, "#[reverse]",
				    strlen("#[reverse]"));
			}
			todo_add_heading(buffer, headings[i], columns[i]);
			if (selected) {
				evbuffer_add(buffer, "#[default]",
				    strlen("#[default]"));
			}
		}

		if (todo_project_id(s, &project_id)) {
			p = todo_find_project(project_id);
			if (p != NULL)
				items = &p->todos;
		}
		count = todo_max_count(s);
		if (c != NULL) {
			if (banner != NULL) {
				if (status_side_rows(c) > 2)
					visible = status_side_rows(c) - 2;
			} else if (status_side_rows(c) > 1)
				visible = status_side_rows(c) - 1;
			todo_clamp_offset(c, count, visible);
			offset = c->todo_offset;
			limit = visible;
		} else
			limit = count;
		end = offset + limit;
		if (end > count)
			end = count;

		for (i = offset; i < end; i++) {
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
			for (j = 0; j < TODO_COLUMNS; j++) {
				selected = (c != NULL && j == column &&
				    i == row);
				if (selected) {
					evbuffer_add(buffer, "#[reverse]",
					    strlen("#[reverse]"));
				}
				if (j == 0)
					t = todo_item_at(items, i);
				else
					t = NULL;
				if (t != NULL)
					todo_add_card(buffer, t, columns[j]);
				else if (j != 0 &&
				    github_card_at(s, j, i, &card))
					todo_add_github_card(buffer, &card,
					    columns[j]);
				else
					todo_pad(buffer, 0, columns[j]);
				if (selected) {
					evbuffer_add(buffer, "#[default]",
					    strlen("#[default]"));
				}
			}
		}
	}

	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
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

static char *
todo_title_decode(const char *title)
{
	const char	*cp;
	char		*out, *p;

	p = out = xmalloc(strlen(title) + 1);
	for (cp = title; *cp != '\0'; cp++) {
		/* json_parse leaves string escapes in place. */
		if (*cp == '\\' && cp[1] != '\0')
			cp++;
		*p++ = *cp;
	}
	*p = '\0';
	return (out);
}

static void
todo_update(int64_t project_id, struct json_node *todos)
{
	struct todo_project	*p;
	struct todo		*todo, *todo1;
	struct json_node	*node;
	const char		*title, *status;
	int64_t			 id;
	enum todo_status	 st;

	p = todo_find_project(project_id);
	if (p == NULL) {
		p = xmalloc(sizeof *p);
		p->project_id = project_id;
		TAILQ_INIT(&p->todos);
		RB_INSERT(todo_projects, &todo_projects, p);
	}
	TAILQ_FOREACH_SAFE(todo, &p->todos, entry, todo1) {
		TAILQ_REMOVE(&p->todos, todo, entry);
		free(todo->title);
		free(todo);
	}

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

		todo = xmalloc(sizeof *todo);
		todo->id = id;
		todo->title = todo_title_decode(title);
		todo->status = st;
		TAILQ_INSERT_TAIL(&p->todos, todo, entry);
	}
	todo_redraw(project_id, 0);
}

static void
todo_handle_line(const char *line)
{
	struct json_node	*root, *todos;
	const char		*event;
	int64_t			 project_id;

	if ((root = json_parse(line, NULL)) == NULL)
		return;

	if (json_find_string(root, "event", &event, NULL) == 0 &&
	    strcmp(event, "todos") == 0 &&
	    json_find_number(root, "project_id", &project_id, NULL) == 0 &&
	    json_find_array(root, "todos", &todos, NULL) == 0)
		todo_update(project_id, todos);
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

static void
todo_connect(void)
{
	struct sockaddr_un	sa;
	const char		*slash;
	char			*path;
	int			 fd;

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
	todo_send("{\"op\":\"subscribe\"}\n");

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
}

static void
todo_settings_defaults(void)
{
	u_int	i;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		todo_settings.keys[i] =
		    key_string_lookup_string(todo_action_defaults[i]);
	}
	todo_settings.width_percent = TODO_WIDTH_DEFAULT;
}

static void
todo_settings_parse(struct json_node *root)
{
	struct json_node	*keys;
	const char		*value;
	key_code		 key;
	int64_t			 width;
	u_int			 i;

	if (json_find_object(root, "keys", &keys, NULL) == 0) {
		for (i = 0; i < TODO_ACTION_COUNT; i++) {
			if (json_find_string(keys, todo_action_names[i],
			    &value, NULL) != 0)
				continue;
			key = key_string_lookup_string(value);
			if (key == KEYC_UNKNOWN || key == KEYC_NONE)
				continue;
			todo_settings.keys[i] = key;
		}
	}
	if (json_find_number(root, "todo_width_percent", &width, NULL) == 0 &&
	    width >= 1 && width <= 100)
		todo_settings.width_percent = (u_int)width;
}

static char *
todo_settings_read(void)
{
	const char	*home = find_home();
	FILE		*f;
	char		*path, *input;
	long		 size;
	size_t		 n;

	if (home == NULL)
		return (NULL);
	xasprintf(&path, "%s/.config/amux/settings.json", home);
	f = fopen(path, "rb");
	free(path);
	if (f == NULL)
		return (NULL);

	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return (NULL);
	}
	size = ftell(f);
	if (size < 0) {
		fclose(f);
		return (NULL);
	}
	if (fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return (NULL);
	}
	input = xmalloc((size_t)size + 1);
	n = fread(input, 1, (size_t)size, f);
	fclose(f);
	input[n] = '\0';
	return (input);
}

static void
todo_unbind_keys(void)
{
	key_code	key;
	u_int		i;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		key = todo_settings.keys[i];
		if (key == KEYC_NONE || key == KEYC_UNKNOWN)
			continue;
		key_bindings_remove("root", key);
	}
}

static void
todo_bind_keys(void)
{
	struct cmd_parse_result	*pr;
	key_code		 key;
	char			*line;
	u_int			 i;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		key = todo_settings.keys[i];
		if (key == KEYC_NONE || key == KEYC_UNKNOWN)
			continue;
		xasprintf(&line, "todo %s", todo_action_names[i]);
		pr = cmd_parse_from_string(line, NULL);
		free(line);
		if (pr->status != CMD_PARSE_SUCCESS) {
			free(pr->error);
			continue;
		}
		key_bindings_add("root", key, NULL, 0, pr->cmdlist);
	}
}

/* Reload settings.json, removing the previous TODO keys and binding new ones. */
void
todo_reload_settings(void)
{
	struct json_node	*root;
	char			*input;

	todo_unbind_keys();
	todo_settings_defaults();
	if ((input = todo_settings_read()) != NULL) {
		root = json_parse(input, NULL);
		if (root != NULL) {
			todo_settings_parse(root);
			json_destroy_node(root);
		}
		free(input);
	}
	todo_bind_keys();
}

static char *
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

static void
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
todo_send_add(int64_t project_id, const char *title)
{
	char	*escaped;

	escaped = todo_json_escape(title);
	todo_send("{\"op\":\"add\",\"project_id\":%lld,\"title\":\"%s\"}\n",
	    (long long)project_id, escaped);
	free(escaped);
}

static void
todo_send_status(int64_t id, enum todo_status status)
{
	todo_send("{\"op\":\"set_status\",\"id\":%lld,\"status\":\"%s\"}\n",
	    (long long)id, todo_status_names[status]);
}

static void
todo_move(struct client *c, int dcolumn, int drow)
{
	u_int	count, max;
	int	column;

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
	c->todo_column = column;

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
	c->flags |= CLIENT_REDRAWSTATUS;
}

static void
todo_cycle(struct client *c)
{
	struct todo_project	*p;
	struct todo		*t = NULL;
	int64_t			 project_id;
	u_int			 row = 0;
	enum todo_status	 status;

	if (c == NULL || c->session == NULL || c->todo_column != 0)
		return;
	todo_clamp_selection(c);
	if (!todo_project_id(c->session, &project_id))
		return;
	p = todo_find_project(project_id);
	if (p == NULL)
		return;
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (row == c->todo_row)
			break;
		row++;
	}
	if (t == NULL)
		return;

	switch (t->status) {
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
	todo_send_status(t->id, status);
	c->flags |= CLIENT_REDRAWSTATUS;
}

static enum prompt_result
todo_add_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_add_data	*add = data;

	if (s != NULL && *s != '\0' && (~c->flags & CLIENT_DEAD))
		todo_send_add(add->project_id, s);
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

static void
todo_menu(struct client *c)
{
	struct github_card	 card;
	int64_t			 project_id;
	char			*error = NULL;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	if (cmd_parse_and_append("display-menu "
	    "\"マージ (m)\" m \"todo merge\" "
	    "\"クローズ (c)\" c \"todo close\" "
	    "\"Approve (a)\" a \"todo approve\"",
	    NULL, c, NULL, &error) != CMD_PARSE_SUCCESS)
		free(error);
}

static void
todo_action(struct client *c, const char *action)
{
	struct github_card	 card;
	int64_t			 project_id;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	github_action(project_id, card.number, action);
}

static enum cmd_retval
cmd_todo_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args	*args = cmd_get_args(self);
	struct client	*c = cmdq_get_client(item);
	const char	*action;

	if (c == NULL || c->session == NULL)
		return (CMD_RETURN_NORMAL);
	action = args_string(args, 0);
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
	else if (strcmp(action, "cycle") == 0)
		todo_cycle(c);
	else if (strcmp(action, "menu") == 0)
		todo_menu(c);
	else if (strcmp(action, "merge") == 0)
		todo_action(c, "merge");
	else if (strcmp(action, "close") == 0)
		todo_action(c, "close");
	else if (strcmp(action, "approve") == 0)
		todo_action(c, "approve");
	else
		return (CMD_RETURN_ERROR);
	return (CMD_RETURN_NORMAL);
}

const struct cmd_entry cmd_todo_entry = {
	.name = "todo",
	.description = "Control the TODO side status.",
	.alias = NULL,

	.args = { "", 1, 1, NULL },
	.usage = "action",

	.flags = 0,
	.exec = cmd_todo_exec
};

void
todo_start(void)
{
	evtimer_set(&todo_retry, todo_retry_callback, NULL);
	todo_reload_settings();
	todo_connect();
}
