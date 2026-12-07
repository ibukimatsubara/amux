/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Subscription usage for the bottom status line, from amux-todo, and the
 * Codex, Claude, Antigravity and OpenCode logos shown on terminals that have
 * Unicode placeholders.
 */

#include <sys/types.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tmux.h"
#include "todo.h"

#define TODO_USAGE_COUNT 4
#define TODO_USAGE_CODEX 0
#define TODO_USAGE_CLAUDE 1
#define TODO_USAGE_AGY 2
#define TODO_USAGE_OPENCODE 3

#define TODO_USAGE_CODEX_LOGO 200
#define TODO_USAGE_CLAUDE_LOGO 201
#define TODO_USAGE_AGY_LOGO 202
#define TODO_USAGE_OPENCODE_LOGO 203

#define TODO_USAGE_CHUNK 4096

/* The longest mode name ("settings") with its two padding columns. */
#define TODO_USAGE_MODE_WIDTH 10

enum todo_usage_form {
	TODO_USAGE_FULL,
	TODO_USAGE_SHORT,
	TODO_USAGE_COMPACT
};

/*
 * Codex, Claude, Antigravity and OpenCode logos from @lobehub/icons-static-svg
 * 1.102.0 (MIT). The OpenCode logo is drawn in grey. Each logo is a trademark
 * of its owner.
 */
static const char todo_usage_codex_png[] =
    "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";
static const char todo_usage_claude_png[] =
    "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"
    "bFhgWqoAAAAASUVORK5CYII=";
static const char todo_usage_agy_png[] =
    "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"
    "3fip/p/rPwH4FnoHNBqBdwAAAABJRU5ErkJggg==";
static const char todo_usage_opencode_png[] =
    "iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAQAAAAAYLlVAAAAjElEQVRo3u3YwQ2AIAyF4SLMwDo6"
    "BUcTJ9FN9KpOwTrsYHAAmygJidH879g09KMHDogQ8nKMVpw7meqPsmMfr1Wnqry09QGH16pN/UFl"
    "AQAAAAD3vDWHYX/WuQRZP7MBAAAAAAAAAAAAAAAAAAAAAEDB/4DZlj9uAAAAAADUlzAniaUH3cem"
    "ty9LiJoT0KwNv16AXOUAAAAASUVORK5CYII=";

static const char *todo_usage_names[TODO_USAGE_COUNT] = {
	"codex",
	"claude",
	"agy",
	"opencode"
};

static const char *todo_usage_marks[TODO_USAGE_COUNT] = {
	"cx",
	"cc",
	"ag",
	"oc"
};

static const int todo_usage_logo_ids[TODO_USAGE_COUNT] = {
	TODO_USAGE_CODEX_LOGO,
	TODO_USAGE_CLAUDE_LOGO,
	TODO_USAGE_AGY_LOGO,
	TODO_USAGE_OPENCODE_LOGO
};

static const char *todo_usage_pngs[TODO_USAGE_COUNT] = {
	todo_usage_codex_png,
	todo_usage_claude_png,
	todo_usage_agy_png,
	todo_usage_opencode_png
};

/* Row 0, columns 0 and 1 of a Kitty Unicode placeholder. */
static const char todo_usage_placeholder[] =
	"\xf4\x8e\xbb\xae\xcc\x85\xcc\x85"
	"\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d";

struct todo_usage_window {
	int64_t	minutes;
	int64_t	used;
	time_t	resets_at;
};

struct todo_usage_service {
	int			 present;
	int			 failed;
	struct todo_usage_window *windows;
	u_int			 nwindows;
};

static struct todo_usage_service todo_usage[TODO_USAGE_COUNT];

static void	todo_usage_redraw(void);
static void	todo_usage_add_window(struct todo_usage_service *,
		    struct json_node *);
static int	todo_usage_logo(struct client *);
static void	todo_usage_add_mark(struct evbuffer *, u_int, int);
static int	todo_usage_window_live(const struct todo_usage_window *,
		    time_t);
static int	todo_usage_service_shown(const struct todo_usage_service *,
		    time_t);
static enum todo_colour_role todo_usage_role(
		    const struct todo_usage_window *);
static void	todo_usage_add_value(struct evbuffer *,
		    const struct todo_usage_window *, time_t, int);
static char	*todo_usage_build(struct client *, enum todo_usage_form,
		    time_t);
static void	todo_usage_send_image(struct client *, u_int);

void
todo_usage_clear(void)
{
	u_int	i;

	for (i = 0; i < TODO_USAGE_COUNT; i++) {
		free(todo_usage[i].windows);
		memset(&todo_usage[i], 0, sizeof todo_usage[i]);
	}
}

static void
todo_usage_redraw(void)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		c->flags |= CLIENT_REDRAWSTATUS;
	}
}

static void
todo_usage_add_window(struct todo_usage_service *service,
    struct json_node *node)
{
	struct todo_usage_window	*window;
	int64_t				 minutes, resets_at, used;

	if (json_find_number(node, "minutes", &minutes, NULL) != 0 ||
	    json_find_number(node, "used", &used, NULL) != 0)
		return;
	if (json_find_number(node, "resets_at", &resets_at, NULL) != 0)
		resets_at = 0;
	service->windows = xreallocarray(service->windows,
	    service->nwindows + 1, sizeof *service->windows);
	window = &service->windows[service->nwindows++];
	window->minutes = minutes;
	window->used = used;
	window->resets_at = resets_at;
}

void
todo_usage_update(struct json_node *root)
{
	struct json_node		*services, *node, *wins, *window;
	struct todo_usage_service	*service;
	const char			*name;
	int				 failed;
	u_int				 i;

	todo_usage_clear();
	if (json_find_array(root, "services", &services, NULL) == 0) {
		for (node = json_array_first(services); node != NULL;
		    node = json_array_next(node)) {
			if (json_find_string(node, "name", &name, NULL) != 0)
				continue;
			for (i = 0; i < TODO_USAGE_COUNT; i++) {
				if (strcmp(name, todo_usage_names[i]) == 0)
					break;
			}
			if (i == TODO_USAGE_COUNT)
				continue;
			service = &todo_usage[i];
			service->present = 1;
			failed = 0;
			(void)json_find_boolean(node, "failed", &failed,
			    NULL);
			service->failed = failed;
			if (json_find_array(node, "windows", &wins,
			    NULL) != 0)
				continue;
			for (window = json_array_first(wins);
			    window != NULL; window = json_array_next(window))
				todo_usage_add_window(service, window);
		}
	}
	todo_usage_redraw();
}

static int
todo_usage_logo(struct client *c)
{
	return (c->term_type != NULL &&
	    (strncmp(c->term_type, "kitty(", 6) == 0 ||
	    strncmp(c->term_type, "ghostty ", 8) == 0));
}

static int
todo_usage_window_live(const struct todo_usage_window *window, time_t now)
{
	return (window->resets_at == 0 || window->resets_at > now);
}

static int
todo_usage_service_shown(const struct todo_usage_service *service, time_t now)
{
	u_int	i;

	if (!service->present)
		return (0);
	if (service->failed)
		return (1);
	for (i = 0; i < service->nwindows; i++) {
		if (todo_usage_window_live(&service->windows[i], now))
			return (1);
	}
	return (0);
}

static enum todo_colour_role
todo_usage_role(const struct todo_usage_window *window)
{
	if (window->used >= 95)
		return (TODO_ROLE_ERROR);
	if (window->used >= 80)
		return (TODO_ROLE_ATTENTION);
	return (TODO_ROLE_TEXT_DIM);
}

static void
todo_usage_add_mark(struct evbuffer *buffer, u_int index, int logo)
{
	if (todo_usage[index].failed) {
		todo_add_fg(buffer, TODO_ROLE_ERROR);
		evbuffer_add_printf(buffer, "%s", todo_usage_marks[index]);
	} else if (logo) {
		evbuffer_add_printf(buffer, "#[fg=colour%d]",
		    todo_usage_logo_ids[index]);
		evbuffer_add(buffer, todo_usage_placeholder,
		    strlen(todo_usage_placeholder));
	} else {
		todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
		evbuffer_add_printf(buffer, "%s", todo_usage_marks[index]);
	}
}

static void
todo_usage_period(char *out, size_t size, int64_t minutes)
{
	if (minutes % 1440 == 0)
		xsnprintf(out, size, "%lldd", (long long)(minutes / 1440));
	else if (minutes % 60 == 0)
		xsnprintf(out, size, "%lldh", (long long)(minutes / 60));
	else
		xsnprintf(out, size, "%lldm", (long long)minutes);
}

static void
todo_usage_reset(char *out, size_t size, time_t resets_at, time_t now)
{
	int64_t	left = (int64_t)resets_at - (int64_t)now;

	if (left < 60)
		xsnprintf(out, size, "<1m");
	else if (left >= 86400)
		xsnprintf(out, size, "%lldd", (long long)(left / 86400));
	else if (left >= 3600)
		xsnprintf(out, size, "%lldh", (long long)(left / 3600));
	else
		xsnprintf(out, size, "%lldm", (long long)(left / 60));
}

static void
todo_usage_add_value(struct evbuffer *buffer,
    const struct todo_usage_window *window, time_t now, int resets)
{
	char	period[32], reset[32];

	todo_usage_period(period, sizeof period, window->minutes);
	todo_add_fg(buffer, todo_usage_role(window));
	evbuffer_add_printf(buffer, "%s:%lld%%", period,
	    (long long)window->used);
	if (!resets || window->resets_at == 0)
		return;
	todo_usage_reset(reset, sizeof reset, window->resets_at, now);
	todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
	evbuffer_add_printf(buffer, " %s", reset);
}

static char *
todo_usage_build(struct client *c, enum todo_usage_form form, time_t now)
{
	struct evbuffer				*buffer;
	const struct todo_usage_service		*service;
	const struct todo_usage_window		*window;
	char					 period[32];
	char					*out;
	u_int					 i, j;
	int					 first = 1, logo, n;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	logo = todo_usage_logo(c);
	for (i = 0; i < TODO_USAGE_COUNT; i++) {
		service = &todo_usage[i];
		if (!todo_usage_service_shown(service, now))
			continue;
		if (!first) {
			todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
			if (form == TODO_USAGE_COMPACT)
				evbuffer_add(buffer, "\xc2\xb7", 2);
			else
				evbuffer_add(buffer, " \xc2\xb7 ", 4);
		}
		first = 0;
		todo_usage_add_mark(buffer, i, logo);
		n = 0;
		for (j = 0; j < service->nwindows; j++) {
			window = &service->windows[j];
			if (!todo_usage_window_live(window, now))
				continue;
			if (form == TODO_USAGE_COMPACT) {
				todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
				evbuffer_add(buffer, n++ == 0 ? " " : "/", 1);
				todo_usage_period(period, sizeof period,
				    window->minutes);
				evbuffer_add_printf(buffer, "%s", period);
				todo_add_fg(buffer, todo_usage_role(window));
				evbuffer_add_printf(buffer, "%lld",
				    (long long)window->used);
				continue;
			}
			todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
			evbuffer_add(buffer, " ", 1);
			todo_usage_add_value(buffer, window, now,
			    form == TODO_USAGE_FULL);
		}
		if (form == TODO_USAGE_COMPACT && n > 0)
			evbuffer_add(buffer, "%", 1);
	}
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

char *
todo_usage_status(struct client *c, char **left)
{
	char	*text, *trimmed;
	time_t	 now;
	u_int	 left_width, width, limit, mode;

	if (c == NULL)
		return (xstrdup(""));
	now = time(NULL);
	left_width = format_width(*left);
	text = todo_usage_build(c, TODO_USAGE_FULL, now);
	if (*text == '\0')
		return (text);
	width = format_width(text);
	if (left_width + 1 + width <= c->tty.sx)
		return (text);
	free(text);
	text = todo_usage_build(c, TODO_USAGE_SHORT, now);
	width = format_width(text);
	if (left_width + 1 + width <= c->tty.sx)
		return (text);
	mode = left_width < TODO_USAGE_MODE_WIDTH ?
	    left_width : TODO_USAGE_MODE_WIDTH;
	if (width + mode + 1 > c->tty.sx) {
		free(text);
		text = todo_usage_build(c, TODO_USAGE_COMPACT, now);
		width = format_width(text);
		if (left_width + 1 + width <= c->tty.sx)
			return (text);
	}
	limit = 0;
	if (width + 1 < c->tty.sx)
		limit = c->tty.sx - width - 1;
	trimmed = format_trim_left(*left, limit);
	free(*left);
	*left = trimmed;
	return (text);
}

static void
todo_usage_send_image(struct client *c, u_int index)
{
	const char	*data = todo_usage_pngs[index];
	size_t		 len = strlen(data), off = 0, size;
	char		*chunk;
	int		 more;

	for (;;) {
		size = len - off;
		if (size > TODO_USAGE_CHUNK)
			size = TODO_USAGE_CHUNK;
		more = (off + size < len);
		if (off == 0) {
			xasprintf(&chunk, "\033_Ga=T,U=1,f=100,i=%d,c=2,r=1,"
			    "C=1,q=2,m=%d;%.*s\033\\",
			    todo_usage_logo_ids[index], more, (int)size,
			    data + off);
		} else {
			xasprintf(&chunk, "\033_Gq=2,m=%d;%.*s\033\\", more,
			    (int)size, data + off);
		}
		tty_puts(&c->tty, chunk);
		free(chunk);
		if (!more)
			break;
		off += size;
	}
}

void
todo_usage_terminal(struct client *c)
{
	if (c == NULL)
		return;
	if (todo_usage_logo(c)) {
		todo_usage_send_image(c, TODO_USAGE_CODEX);
		todo_usage_send_image(c, TODO_USAGE_CLAUDE);
		todo_usage_send_image(c, TODO_USAGE_AGY);
		todo_usage_send_image(c, TODO_USAGE_OPENCODE);
	}
	c->flags |= CLIENT_REDRAWSTATUS;
}
