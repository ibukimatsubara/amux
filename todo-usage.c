/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Subscription usage for the bottom status line, from amux-todo, and the
 * Codex and Claude logos shown on terminals that have Unicode placeholders.
 */

#include <sys/types.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tmux.h"
#include "todo.h"

#define TODO_USAGE_COUNT 2
#define TODO_USAGE_CODEX 0
#define TODO_USAGE_CLAUDE 1

#define TODO_USAGE_CODEX_LOGO 200
#define TODO_USAGE_CLAUDE_LOGO 201

#define TODO_USAGE_CHUNK 4096

/*
 * Codex and Claude logos from @lobehub/icons-static-svg 1.102.0 (MIT). Each
 * logo is a trademark of its owner.
 */
static const char todo_usage_codex_png[] =
    "iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAG4klEQVR42u2af2yV5RXHP+ftLbCy"
    "IBRxbTINSlj8NWeWzRmtiwwlZTMSiKsdLSojGUIQQXGbPxh3M+Isrsr4sSDUVmhFW5Hh5jQ4gwRJ"
    "TJZs2aYMmSxzMxAzA24KdN77Pt/90d723kvb+773Vy+u55/D6eGc5z7f53nOOe95HhihERqh/2ey"
    "Yg30q6d1tnlUOcdE3zAZR+bU26FPNQC7OtTgPG40UYsxTr0DJvFjwG8x2mbX20ufGgB2bNdNOJrM"
    "43wJzCAAfxfjwcoqnpo2zeJnJACdnary4nQKrklb6TD8tZNxbrjlFjtxRgGwY5uq/TL2SkwNuOKD"
    "cuANIOoZUxxcYHAhQni8L8cRM3bXzbXXSwaAbdtUHfHYC0ztc9w/mb6BlDxwjnrgPYl1kVFsqauz"
    "Y8MGgCTb/jRvSFxhNsT2Tqxw/vXHzVgVibCxrs78ogPQ0aGlTqxN/JpBt3Xh9a+MLmdWXZ2dCvP7"
    "vVwBiDt+LMAJZOCrZ3X8NLkI+uu7Y+zetEkVRQPgyXY1OmO8T/+PcsAwyjWjKmgp5g74nktekcRK"
    "DacM9U+2q7FgMeAXW3VOmbHSg5sFk0q0xD/60Wim3BUgHoTaAU9s1QOecRhY4otJyStQYrx6bDe3"
    "B5lTJNCqt2qyRfilL76USMZmPYP15MK0RK0S0MNS4LGcj8C6dn2xTOyTOCuH8nZYeJnHJbc32oGs"
    "d8DGDk1wcV7w4awU7wyAfAnqnc+1QPYAxHyeBSYPUKunlKulqgeqso4Ba9s034nr+5Dm9GL8tL+X"
    "mh6qs84CMVgTNvo60eHE/lLJBk6Zg/yA/+HRVs0RTPSVAel+fsKM2hW39nyirmnTHuBagtsXhBuc"
    "yGoH+Ma8FCTTkU2XjT8mJg9gYlEo+wLJDg5nBYATVzrrr7V7JzmUfFlzpz6TsF8x3w46Y30I+4LI"
    "zjgYGoDoFlUKqvqQJAVRHGlI9/z7s6dOcG+Ko3J+5Iz/BLIvkN4Xd3d2qiwUAF6Eap8052mDDKJf"
    "Gd2szyf83Ntgx50jGsI+/3ox/e2PeSQUAE6UD3rGbOgzZ2U0Jfs6J8Z6J94Nal8QPdy1qkU1YWNA"
    "D5JKQzaD7OA70VZdmfCzcKHFfLgzW395kg1jbWAAuk/1r1g23Hc8nuzvJ9+1XQ72ZusvT/zLK7fo"
    "6kAA/HSxHXfi/RwG+9r9LWpIKdj83lgwnCAYjWGOwKvO9UbSXh5GluPrKX3DCH/PxV8+ZN/xzcCV"
    "oGI8J2OuGKJvP7h8yvdZleLvE+ZKge0LJZ8XvB8g2d0bOGjGF7L4EP/+o0tsTcLVsk2qLo/zjkTF"
    "cDcIPMe5TUvtvcxfg2bSz/WQxFMM8Pk9BB1uvrN/8gBeN2t8qAhiX2i9MyYBAQAAxh2j/cNxzJO4"
    "LvlGxqXf0KTKKX245c26wo/TEMK+oHoPPgrVElv2mMb7cX6POD/TIZOxc/09NifZfkmT/mBweYBD"
    "+ifgeIj+7FcwxoYNAuvuMQvVEXp8uX24aLWWecauTEcsZixLtl28Wgvlc7nLYIdjxob77ZUw3enb"
    "ohpTMYpfmzE9cAgQR7Nqi0tU+j44HwblcX73xA/tH307J6rxzvFwRjuff4WdPEBb1Lp9x3MB/Pdz"
    "x4tZAeBiTO6dJEPwCQuiqkzYnDRW+3EmBLCbdFtU47O6lY5zQQD/fdzFUgN64Lb4ggfUhnFrpiMG"
    "/NXEIzIuBFaEyNMvydjsueAxQEaNwXJBZcAQcKDlQbskq4sR5wfOs1MxtmSRn2dizPQLmP/NWJL1"
    "zZCL8zfZmXMZYqdfFD2/tcn2ZA2A7/r7aok8m/xYwSVVHyWoPxor447c7gZ9/uI0PMV7LrLgzXKP"
    "2md+Zkdyvh6vv0NHJKrPmG1v7HE+N3ZttI/zcj3ux9gwSP7PVB8UW/+Wc9RfNJHrgkw+8A6YN09j"
    "T47mHTyqcnn/VzAOh4CVOzZbZ9h6IvALkVnzdbMZz5TaUxATb+1stUuztQ/8QmRXqz0rxyaXqeIq"
    "sj7uwj2KyvmN0A2NapdoKJGA90HFJ5zX1RXubWBOAADMrNfziNmDPWIsmuxx32+228NF3QEJqv22"
    "Fjh4yMTn1PtYIZGHiyFj/Hl3l12WawzJ+p3gy13WwhimOJ9FcuxPTklKS1EFkP8Zh5l5CaL5isYz"
    "ZuncmM81Zlws41IPxkgcMI/DiEMSPwCmD/jGJ4wMx2RctecFe7ukAAhC076lZieW55D39wGLX3vR"
    "3sxbGi123r66VjWeaAa+Gvj7Hw5i3Pf6y7Yz73XEcBUwV31DM8xjNuImjLMHWfEuxOb9r4Zvm5U8"
    "AMlUU6MJsdFU41PpRfh35L98sG+fHWWERmiERqjA9D8lRvgBQYmd5wAAAABJRU5ErkJggg==";
static const char todo_usage_claude_png[] =
    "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"
    "bFhgWqoAAAAASUVORK5CYII=";

static const char *todo_usage_names[TODO_USAGE_COUNT] = {
	"codex",
	"claude"
};

static const char *todo_usage_marks[TODO_USAGE_COUNT] = {
	"cx",
	"cc"
};

static const int todo_usage_logo_ids[TODO_USAGE_COUNT] = {
	TODO_USAGE_CODEX_LOGO,
	TODO_USAGE_CLAUDE_LOGO
};

static const char *todo_usage_pngs[TODO_USAGE_COUNT] = {
	todo_usage_codex_png,
	todo_usage_claude_png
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
static void	todo_usage_add_value(struct evbuffer *,
		    const struct todo_usage_window *, time_t, int);
static char	*todo_usage_build(struct client *, int, time_t);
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
	enum todo_colour_role	role = TODO_ROLE_TEXT_DIM;
	char			period[32], reset[32];

	if (window->used >= 95)
		role = TODO_ROLE_ERROR;
	else if (window->used >= 80)
		role = TODO_ROLE_ATTENTION;
	todo_usage_period(period, sizeof period, window->minutes);
	todo_add_fg(buffer, role);
	evbuffer_add_printf(buffer, "%s:%lld%%", period,
	    (long long)window->used);
	if (!resets || window->resets_at == 0)
		return;
	todo_usage_reset(reset, sizeof reset, window->resets_at, now);
	todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
	evbuffer_add_printf(buffer, " %s", reset);
}

static char *
todo_usage_build(struct client *c, int resets, time_t now)
{
	struct evbuffer				*buffer;
	const struct todo_usage_service		*service;
	const struct todo_usage_window		*window;
	char					*out;
	u_int					 i, j;
	int					 first = 1, logo;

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
			evbuffer_add(buffer, " \xc2\xb7 ", 4);
		}
		first = 0;
		todo_usage_add_mark(buffer, i, logo);
		for (j = 0; j < service->nwindows; j++) {
			window = &service->windows[j];
			if (!todo_usage_window_live(window, now))
				continue;
			todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
			evbuffer_add(buffer, " ", 1);
			todo_usage_add_value(buffer, window, now, resets);
		}
	}
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

char *
todo_usage_status(struct client *c, char **left)
{
	char	*long_text, *short_text, *trimmed;
	time_t	 now;
	u_int	 left_width, width, limit;

	if (c == NULL)
		return (xstrdup(""));
	now = time(NULL);
	left_width = format_width(*left);
	long_text = todo_usage_build(c, 1, now);
	if (*long_text == '\0')
		return (long_text);
	width = format_width(long_text);
	if (left_width + 1 + width <= c->tty.sx)
		return (long_text);
	free(long_text);
	short_text = todo_usage_build(c, 0, now);
	width = format_width(short_text);
	if (left_width + 1 + width <= c->tty.sx)
		return (short_text);
	limit = 0;
	if (width + 1 < c->tty.sx)
		limit = c->tty.sx - width - 1;
	trimmed = format_trim_left(*left, limit);
	free(*left);
	*left = trimmed;
	return (short_text);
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
	}
	c->flags |= CLIENT_REDRAWSTATUS;
}
