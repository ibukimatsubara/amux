/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Drawing the TODO side status: the board, its tabs, the card lines,
 * the agent header and the status line.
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

/* Set while drawing on the selection background. */
int todo_on_selection;

static const char *todo_spinner_frames[] = {
	"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"
};

static u_int			 todo_spinner_frame;

static u_int			 todo_render_spinners;

static int	todo_client_spinners(struct client *);
static void	todo_spinner_update(void);
static u_int	todo_content_width(struct client *);
static void	todo_column_widths(u_int, u_int *);
static u_int	todo_add_text(struct evbuffer *, const char *, u_int);
static void	todo_add_rule(struct evbuffer *, const u_int *, u_int, u_int,
		    u_int, const char *);
static void	todo_add_state(struct evbuffer *,
		    const struct todo_state_info *);
static void	todo_add_spinner(struct evbuffer *, int);
static void	todo_add_ai_state(struct evbuffer *, const char *, int);
static void	todo_add_people(struct evbuffer *, char **, u_int);
static void	todo_add_started_by_colour(struct evbuffer *, const char *);
static u_int	todo_started_by_width(const char *);
static u_int	todo_started_by_line_count(const char *, u_int);
static u_int	todo_started_by_rows(u_int, u_int, const char *, u_int,
		    int *);
static void	todo_add_started_by_line(struct evbuffer *, const char *, u_int,
		    u_int);
static void	todo_add_todo_state(struct evbuffer *, struct session *,
		    struct todo *, int);
static void	todo_add_github_state(struct evbuffer *, struct github_card *,
		    struct session *, int);
static void
todo_add_conflict(struct evbuffer *line, struct github_card *card);
static void
todo_add_ci(struct evbuffer *line, struct github_card *card);
static u_int	todo_card_line_count(struct client *, struct session *, u_int,
		    u_int);
static int	todo_card_at(struct session *, u_int, u_int,
		    struct todo_card *, int64_t *);
static int	todo_card_heading(struct client *, struct session *, u_int, u_int);
static void	todo_add_deferred_heading(struct evbuffer *, u_int);
static u_int	todo_title_line_count(const char *, u_int, u_int, u_int);
static void	todo_add_title_line(struct evbuffer *, const char *, u_int,
		    u_int, u_int);
static void	todo_add_todo_line(struct evbuffer *, struct todo *,
		    struct session *, u_int, u_int);
static u_int	todo_number_width(int64_t);
static void	todo_add_github_line(struct evbuffer *, struct github_card *,
		    struct session *, u_int, u_int, u_int);
static u_int	todo_card_due_width(const char *, u_int, u_int);
static void	todo_add_card_due(struct evbuffer *, const char *, u_int,
		    u_int);
static void	todo_add_escaped_trimmed(struct evbuffer *, const char *, u_int);
static u_int
todo_add_literal(struct evbuffer *buffer, const char *text, u_int width);
static void	todo_add_column_line(struct evbuffer *, struct client *,
		    struct session *, struct todo_items *, u_int, u_int, u_int,
		    u_int);
static void	todo_pad(struct evbuffer *, u_int, u_int);
static void	todo_add_heading(struct evbuffer *, const char *, u_int);
static u_int
todo_view_text(struct evbuffer *buffer, u_int row, const char *text,
    u_int width, u_int rows);

static int
todo_client_spinners(struct client *c)
{
	if (c->session == NULL || status_side_size(c) == 0)
		return (0);
	return (c->todo_spinners != 0);
}

void
todo_spin_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct client	*c;
	struct timeval	 tv = { .tv_usec = 150000 };
	int		 any = 0;

	evtimer_del(&todo_spin_timer);
	TAILQ_FOREACH(c, &clients, entry) {
		if (!todo_client_spinners(c))
			continue;
		any = 1;
		c->flags |= CLIENT_REDRAWSTATUS;
	}
	if (!any)
		return;
	todo_spinner_frame++;
	evtimer_add(&todo_spin_timer, &tv);
}

static void
todo_spinner_update(void)
{
	struct client	*c;
	struct timeval	 tv = { .tv_usec = 150000 };

	TAILQ_FOREACH(c, &clients, entry) {
		if (todo_client_spinners(c))
			break;
	}
	if (c == NULL) {
		evtimer_del(&todo_spin_timer);
		return;
	}
	if (!evtimer_pending(&todo_spin_timer, NULL))
		evtimer_add(&todo_spin_timer, &tv);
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

/*
 * Whether the board draws the lines over and under its columns. The side
 * status line joins them where it crosses.
 */
int
todo_board_rule(struct client *c)
{
	if (c == NULL || c->session == NULL)
		return (0);
	if (c->todo_mode == TODO_MODE_SETTINGS)
		return (0);
	if (todo_content_width(c) == 0)
		return (0);
	return (status_side_rows(c) >= 4);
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

void
todo_add_escaped(struct evbuffer *buffer, const char *text)
{
	const char	*cp;

	if (text == NULL)
		return;
	for (cp = text; *cp != '\0'; cp++) {
		/* format_draw reads # as the start of a style. */
		if (*cp == '#')
			evbuffer_add(buffer, "##", 2);
		else
			evbuffer_add(buffer, cp, 1);
	}
}

/* Add text escaped, cut to at most width cells. */
static void
todo_add_escaped_trimmed(struct evbuffer *line, const char *text, u_int width)
{
	struct evbuffer	*buffer;
	char		*raw, *trimmed;

	if (text == NULL || width == 0)
		return;
	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	todo_add_escaped(buffer, text);
	raw = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	trimmed = format_trim_left(raw, width);
	evbuffer_add(line, trimmed, strlen(trimmed));
	free(trimmed);
	free(raw);
	evbuffer_free(buffer);
}

u_int
todo_add_formatted(struct evbuffer *buffer, struct evbuffer *line, u_int width)
{
	char	*raw, *trimmed;
	u_int	 used;

	if (width == 0)
		return (0);
	raw = xmemdup(EVBUFFER_DATA(line), EVBUFFER_LENGTH(line));
	trimmed = format_trim_left(raw, width);
	free(raw);
	used = format_width(trimmed);
	evbuffer_add(buffer, trimmed, strlen(trimmed));
	free(trimmed);
	todo_pad(buffer, used, width);
	return (used);
}

void
todo_add_fg(struct evbuffer *line, enum todo_colour_role role)
{
	evbuffer_add_printf(line, "#[fg=%s]", todo_colour(role));
}

/*
 * What goes before a card's number: the icon for its kind with Nerd Font
 * icons, or # without.
 */
static void
todo_add_number_mark(struct evbuffer *line, int is_pr)
{
	if (todo_settings.card_icons != TODO_CARD_ICONS_NERD) {
		evbuffer_add(line, "##", 2);
		return;
	}
	todo_add_fg(line, is_pr ? TODO_ROLE_ACTIVE : TODO_ROLE_OK);
	evbuffer_add(line, is_pr ? "\xef\x90\x87" : "\xef\x90\x9b", 3);
	todo_add_fg(line, TODO_ROLE_TEXT);
}

/* The cells a line takes on the screen, without its styles. */
static u_int
todo_line_width(struct evbuffer *line)
{
	char	*raw;
	u_int	 used;

	raw = xmemdup(EVBUFFER_DATA(line), EVBUFFER_LENGTH(line));
	used = format_width(raw);
	free(raw);
	return (used);
}

/*
 * A horizontal line, in the accent colour from column from up to to, with the
 * junction character where the column lines cross it.
 */
static void
todo_add_rule(struct evbuffer *line, const u_int *columns, u_int width,
    u_int from, u_int to, const char *junction)
{
	u_int	i, column = 0, at = 0;

	for (i = 0; i < width; i++) {
		if (i == from && from < to)
			todo_add_fg(line, TODO_ROLE_ACCENT);
		else if (i == 0 || i == to)
			todo_add_fg(line, TODO_ROLE_SEPARATOR);
		if (column < TODO_COLUMNS && i == at) {
			evbuffer_add(line, junction, strlen(junction));
			at += columns[column++] + 1;
		} else
			evbuffer_add(line, "─", strlen("─"));
	}
	todo_add_fg(line, TODO_ROLE_TEXT);
}

void
todo_add_separator(struct evbuffer *line, int accent)
{
	todo_add_fg(line, accent ? TODO_ROLE_ACCENT : TODO_ROLE_SEPARATOR);
	evbuffer_add(line, "│", strlen("│"));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_state(struct evbuffer *line, const struct todo_state_info *info)
{
	const char	*text = tr(info->text);

	todo_add_fg(line, info->role);
	evbuffer_add(line, text, strlen(text));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_spinner(struct evbuffer *line, int drawn)
{
	todo_add_fg(line, TODO_ROLE_ACTIVE);
	evbuffer_add(line, todo_spinner_frames[todo_spinner_frame %
	    nitems(todo_spinner_frames)],
	    strlen(todo_spinner_frames[todo_spinner_frame %
	    nitems(todo_spinner_frames)]));
	todo_add_fg(line, TODO_ROLE_TEXT);
	if (drawn)
		todo_render_spinners++;
}

/* The AI state: its mark and its word, both in the state's colour. */
static void
todo_add_ai_state(struct evbuffer *line, const char *state, int drawn)
{
	const char	*text;

	if (strcmp(state, "working") == 0) {
		todo_add_spinner(line, drawn);
		todo_add_fg(line, TODO_ROLE_ACTIVE);
		text = tr(MSG_AI_WORKING);
	} else if (strcmp(state, "waiting") == 0) {
		todo_add_fg(line, TODO_ROLE_ATTENTION);
		text = tr(MSG_AI_WAITING);
	} else if (strcmp(state, "replied") == 0) {
		todo_add_fg(line, TODO_ROLE_OK);
		text = tr(MSG_AI_REPLIED);
	} else
		return;
	evbuffer_add(line, text, strlen(text));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_people(struct evbuffer *line, char **people, u_int count)
{
	if (count == 0)
		return;
	evbuffer_add(line, "@", 1);
	todo_add_escaped(line, people[0]);
	if (count > 1)
		evbuffer_add_printf(line, " +%u", count - 1);
}

static enum todo_colour_role
todo_started_by_role(const char *by)
{
	const char	*cp;

	if (strcmp(by, "CLI") == 0)
		return (TODO_ROLE_TEXT_DIM);
	if (strncmp(by, "schedule:", 9) == 0)
		return (TODO_ROLE_BY_SCHEDULE);
	if (*by == '#') {
		for (cp = by + 1; *cp >= '0' && *cp <= '9'; cp++)
			;
		if (cp != by + 1 && *cp == '\0')
			return (TODO_ROLE_BY_CARD);
	}
	return (TODO_ROLE_BY_AGENT);
}

static void
todo_add_started_by_colour(struct evbuffer *line, const char *by)
{
	const char	*colour;

	if ((colour = todo_started_by_custom(by)) != NULL)
		evbuffer_add_printf(line, "#[fg=%s]", colour);
	else
		todo_add_fg(line, todo_started_by_role(by));
}

/* The cells "by NAME" takes. */
static u_int
todo_started_by_width(const char *by)
{
	return (3 + utf8_cstrwidth(by));
}

/* The rows "by NAME" takes wrapped at width cells. */
static u_int
todo_started_by_line_count(const char *by, u_int width)
{
	struct utf8_data	*ud, *loop;
	char			*text;
	u_int			 used = 0, lines = 1;

	if (width == 0)
		return (1);
	xasprintf(&text, "by %s", by);
	ud = utf8_fromcstr(text);
	free(text);
	for (loop = ud; loop->size != 0; loop++) {
		if (used + loop->width > width) {
			lines++;
			used = 0;
		}
		used += loop->width;
	}
	free(ud);
	return (lines);
}

/*
 * The rows the name adds under the state row, and whether it starts there.
 * The name starts there when the state is empty or the name fits after it.
 */
static u_int
todo_started_by_rows(u_int state_width, u_int indent, const char *by,
    u_int width, int *state_row)
{
	u_int	lines, avail;

	*state_row = 0;
	if (by == NULL)
		return (0);
	avail = width > indent ? width - indent : 0;
	lines = todo_started_by_line_count(by, avail);
	if (state_width == 0 || indent + state_width + 1 +
	    todo_started_by_width(by) <= width) {
		*state_row = 1;
		return (state_width == 0 ? lines - 1 : 0);
	}
	return (lines);
}

/* Add the row-th line of "by NAME", wrapped at width cells. */
static void
todo_add_started_by_line(struct evbuffer *line, const char *by, u_int row,
    u_int width)
{
	struct utf8_data	*ud, *loop;
	char			*text;
	u_int			 used = 0, n = 0, at = 0;
	int			 name = 0;

	if (width == 0)
		return;
	xasprintf(&text, "by %s", by);
	ud = utf8_fromcstr(text);
	free(text);
	todo_add_fg(line, TODO_ROLE_TEXT);
	for (loop = ud; loop->size != 0; loop++) {
		if (used + loop->width > width) {
			if (n == row)
				break;
			n++;
			used = 0;
		}
		if (n == row) {
			if (at < 3)
				evbuffer_add(line, loop->data, loop->size);
			else {
				if (!name) {
					todo_add_started_by_colour(line, by);
					name = 1;
				}
				/* format_draw reads # as the start of a style. */
				if (loop->size == 1 && loop->data[0] == '#')
					evbuffer_add(line, "##", 2);
				else
					evbuffer_add(line, loop->data,
					    loop->size);
			}
		}
		at += loop->width;
		used += loop->width;
	}
	free(ud);
	todo_add_fg(line, TODO_ROLE_TEXT);
}

/* The width a due date takes at the right end, or 0 when it does not fit. */
static u_int
todo_card_due_width(const char *due, u_int width, u_int keep)
{
	char	*text;
	u_int	 due_width;

	if (due == NULL || (text = todo_date_display(due)) == NULL)
		return (0);
	due_width = utf8_cstrwidth(text);
	free(text);
	if (width < keep + due_width + 1)
		return (0);
	return (due_width);
}

/* A due date at the right end of the line, the rest kept to its left. */
static void
todo_add_card_due(struct evbuffer *line, const char *due, u_int width,
    u_int keep)
{
	char			*text, *raw, *trimmed;
	enum todo_colour_role	 role;
	u_int			 used, due_width, left_width;
	int			 days = 1;

	if ((due_width = todo_card_due_width(due, width, keep)) == 0)
		return;
	if ((text = todo_date_display(due)) == NULL)
		return;
	left_width = width - due_width - 1;
	raw = xmemdup(EVBUFFER_DATA(line), EVBUFFER_LENGTH(line));
	trimmed = format_trim_left(raw, left_width);
	free(raw);
	evbuffer_drain(line, EVBUFFER_LENGTH(line));
	evbuffer_add(line, trimmed, strlen(trimmed));
	used = format_width(trimmed);
	free(trimmed);
	todo_pad(line, used, left_width);
	evbuffer_add(line, " ", 1);
	if (todo_date_days(due, &days) == 0 && days < 0)
		role = TODO_ROLE_ERROR;
	else if (days == 0)
		role = TODO_ROLE_ATTENTION;
	else
		role = TODO_ROLE_TEXT_DIM;
	todo_add_fg(line, role);
	evbuffer_add(line, text, strlen(text));
	todo_add_fg(line, TODO_ROLE_TEXT);
	free(text);
}

static void
todo_add_conflict(struct evbuffer *line, struct github_card *card)
{
	const char	*text;

	if (card->conflict != NULL && strcmp(card->conflict, "none") == 0) {
		todo_add_fg(line, TODO_ROLE_OK);
		text = tr(MSG_CONFLICT_OK);
	} else if (card->conflict != NULL &&
	    strcmp(card->conflict, "conflict") == 0) {
		todo_add_fg(line, TODO_ROLE_ERROR);
		text = tr(MSG_CONFLICT_BAD);
	} else {
		todo_add_fg(line, TODO_ROLE_IDLE);
		text = tr(MSG_CONFLICT_UNKNOWN);
	}
	evbuffer_add(line, text, strlen(text));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_ci(struct evbuffer *line, struct github_card *card)
{
	if (card->ci != NULL && strcmp(card->ci, "success") == 0) {
		todo_add_fg(line, TODO_ROLE_OK);
		evbuffer_add(line, "✓CI", strlen("✓CI"));
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else if (card->ci != NULL && strcmp(card->ci, "failure") == 0) {
		todo_add_fg(line, TODO_ROLE_ERROR);
		evbuffer_add(line, "!CI", strlen("!CI"));
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else if (card->ci != NULL && strcmp(card->ci, "pending") == 0) {
		todo_add_spinner(line, 1);
		todo_add_fg(line, TODO_ROLE_ACTIVE);
		evbuffer_add(line, "CI", 2);
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else {
		todo_add_fg(line, TODO_ROLE_IDLE);
		evbuffer_add(line, "CI", 2);
		todo_add_fg(line, TODO_ROLE_TEXT);
	}
}

/*
 * The lines a title takes wrapped at first cells on the first line and rest
 * cells after it, at most rows lines. The last line is cut when the title
 * does not fit.
 */
static u_int
todo_title_line_count(const char *title, u_int first, u_int rest, u_int rows)
{
	struct utf8_data	*ud, *loop;
	u_int			 used = 0, n = 1, width = first;

	if (title == NULL || first == 0 || rows <= 1)
		return (1);
	ud = utf8_fromcstr(title);
	for (loop = ud; loop->size != 0; loop++) {
		if (used + loop->width > width) {
			if (n == rows)
				break;
			n++;
			used = 0;
			width = rest;
		}
		used += loop->width;
	}
	free(ud);
	return (n);
}

/* Add the row-th line of a title wrapped at first cells, then rest cells. */
static void
todo_add_title_line(struct evbuffer *line, const char *title, u_int first,
    u_int rest, u_int row)
{
	struct utf8_data	*ud, *loop;
	u_int			 used = 0, n = 0, width = first;

	if (title == NULL || first == 0)
		return;
	ud = utf8_fromcstr(title);
	for (loop = ud; loop->size != 0; loop++) {
		if (used + loop->width > width) {
			if (n == row)
				break;
			n++;
			used = 0;
			width = rest;
		}
		used += loop->width;
		if (n == row) {
			if (loop->size == 1 && loop->data[0] == '#')
				evbuffer_add(line, "##", 2);
			else
				evbuffer_add(line, loop->data, loop->size);
		}
	}
	free(ud);
}

/* The card at a row of a column, and the project it is shown in. */
static int
todo_card_at(struct session *s, u_int column, u_int row,
    struct todo_card *card, int64_t *project_id)
{
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	struct todo_home_item	 item;

	if (todo_is_home(s)) {
		if (!todo_home_card(column, row, &item))
			return (0);
		*card = item.card;
		*project_id = item.project_id;
		return (1);
	}
	if (column == 0) {
		if (!todo_board_project(s, project_id) ||
		    (p = todo_find_project(*project_id)) == NULL ||
		    (t = todo_item_at(&p->todos, row)) == NULL)
			return (0);
		card->kind = TODO_CARD_TODO;
		card->id = t->id;
		return (1);
	}
	if (!todo_project_id(s, project_id) ||
	    !github_card_at(s, column, row, &gc))
		return (0);
	card->kind = gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	card->id = gc.number;
	return (1);
}

/*
 * Whether the card at a row of a column has the heading over it: it is the
 * first one put under あとで判断, or the row the scrolled list starts at.
 */
static int
todo_card_heading(struct client *c, struct session *s, u_int column,
    u_int row)
{
	struct todo_card	 card, above;
	int64_t			 project_id, above_project_id;

	if (!todo_card_at(s, column, row, &card, &project_id) ||
	    !todo_card_deferred(&card, project_id))
		return (0);
	if (row == 0 || (c != NULL && row == c->todo_offset[column]))
		return (1);
	if (!todo_card_at(s, column, row - 1, &above, &above_project_id))
		return (0);
	return (!todo_card_deferred(&above, above_project_id));
}

/*
 * The heading over the deferred cards: the title with a rule on either side,
 * shorter in a narrow column.
 */
static void
todo_add_deferred_heading(struct evbuffer *line, u_int width)
{
	const char	*title = tr(MSG_DEFERRED);
	u_int		 title_width = utf8_cstrwidth(title), dashes, i;

	todo_add_fg(line, TODO_ROLE_TEXT_DIM);
	if (width < title_width + 2) {
		todo_add_text(line, title, width);
		todo_add_fg(line, TODO_ROLE_TEXT);
		return;
	}
	dashes = (width - title_width - 2) / 2;
	if (dashes > 4)
		dashes = 4;
	for (i = 0; i < dashes; i++)
		evbuffer_add(line, "─", strlen("─"));
	evbuffer_add(line, " ", 1);
	evbuffer_add(line, title, strlen(title));
	evbuffer_add(line, " ", 1);
	for (i = 0; i < dashes; i++)
		evbuffer_add(line, "─", strlen("─"));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

/* The session a home item's card is drawn from: its project's, or home. */
static struct session *
todo_home_item_session(struct session *home, struct todo_home_item *item)
{
	if (item->project_id == 0)
		return (home);
	return (todo_project_session(item->project_id));
}

/* What a TODO's state row holds before the name. */
static void
todo_add_todo_state(struct evbuffer *line, struct session *s,
    struct todo *todo, int drawn)
{
	struct todo_card		 card;
	const struct todo_state_info	*info;
	const char			*ai, *auto_state;
	int64_t				 project_id;

	card.kind = TODO_CARD_TODO;
	card.id = todo->id;
	auto_state = NULL;
	if (s != NULL && todo_project_id(s, &project_id))
		auto_state = schedule_todo_state(project_id, todo->id);
	ai = todo_card_ai_state(s, &card, NULL);
	if (auto_state != NULL && (info = todo_state_find(auto_state)) != NULL)
		todo_add_state(line, info);
	if (ai != NULL) {
		if (auto_state != NULL)
			evbuffer_add(line, " ", 1);
		todo_add_ai_state(line, ai, drawn);
	}
}

/* What an Issue or PR's state row holds before the name. */
static void
todo_add_github_state(struct evbuffer *line, struct github_card *card,
    struct session *s, int drawn)
{
	const struct todo_state_info	*info;
	const struct todo_action_info	*action;
	struct todo_card		 tc;
	const char			*ai, *failure, *label;
	int64_t				 project_id;

	info = todo_card_state(s, card->is_pr, card->number, card->state);
	if (info != NULL)
		todo_add_state(line, info);
	tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	tc.id = card->number;
	ai = todo_card_ai_state(s, &tc, card);
	if (ai != NULL) {
		if (EVBUFFER_LENGTH(line) != 0)
			evbuffer_add(line, " ", 1);
		todo_add_ai_state(line, ai, drawn);
	}
	if (card->pending != NULL &&
	    (action = todo_action_find(card->pending)) != NULL) {
		if (EVBUFFER_LENGTH(line) != 0)
			evbuffer_add(line, " ", 1);
		todo_add_spinner(line, drawn);
		todo_add_fg(line, TODO_ROLE_ACTIVE);
		label = tr(action->pending);
		evbuffer_add(line, label, strlen(label));
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else if (card->failed != NULL) {
		if (EVBUFFER_LENGTH(line) != 0)
			evbuffer_add(line, " ", 1);
		action = todo_action_find(card->action);
		todo_add_fg(line, TODO_ROLE_ERROR);
		if (action != NULL)
			label = tr(action->failed);
		else
			label = tr(MSG_ACTION_FAILED);
		evbuffer_add(line, label, strlen(label));
		todo_add_fg(line, TODO_ROLE_TEXT);
	}
	if (s != NULL && todo_project_id(s, &project_id)) {
		failure = schedule_card_failure(project_id, card->is_pr,
		    card->number);
		if (failure != NULL) {
			if (EVBUFFER_LENGTH(line) != 0)
				evbuffer_add(line, " ", 1);
			todo_add_fg(line, TODO_ROLE_ERROR);
			evbuffer_add(line, failure, strlen(failure));
			todo_add_fg(line, TODO_ROLE_TEXT);
		}
	}
}

/* The lines a TODO takes, as todo_add_todo_line draws them. */
static u_int
todo_todo_line_count(struct session *s, struct todo *todo, u_int width)
{
	struct evbuffer	*state;
	struct todo_card	 card;
	const char	*by;
	int64_t		 project_id;
	u_int		 title_width, first_width, due_width, lines;
	u_int		 state_width, extra;
	int		 state_row, has_project;

	title_width = width > 2 ? width - 2 : 0;
	first_width = title_width;
	if ((due_width = todo_card_due_width(todo->due, width, 3)) != 0)
		first_width = title_width - due_width - 1;
	lines = todo_title_line_count(todo_display_title(todo->title),
	    first_width, title_width, todo_settings.title_lines);
	card.kind = TODO_CARD_TODO;
	card.id = todo->id;
	has_project = (s != NULL && todo_project_id(s, &project_id));
	state = evbuffer_new();
	if (state == NULL)
		fatalx("out of memory");
	todo_add_todo_state(state, s, todo, 0);
	state_width = todo_line_width(state);
	evbuffer_free(state);
	by = todo_card_started_by(s, &card, NULL);
	extra = todo_started_by_rows(state_width, 2, by, width, &state_row);
	if (has_project && schedule_todo_failure(project_id, todo->id) != NULL)
		lines += 2 + extra;
	else if (state_width != 0 || by != NULL)
		lines += 1 + extra;
	return (lines);
}

/* The lines an Issue or PR takes, as todo_add_github_line draws them. */
static u_int
todo_github_line_count(struct github_card *card, struct session *s, u_int width)
{
	struct evbuffer	*state;
	struct todo_card	 tc;
	const char	*by;
	u_int		 lines, state_width, extra;
	int		 state_row;

	lines = todo_title_line_count(card->title, width, width,
	    todo_settings.title_lines);
	tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	tc.id = card->number;
	by = todo_card_started_by(s, &tc, card);
	if (by == NULL)
		return (lines + 3);
	state = evbuffer_new();
	if (state == NULL)
		fatalx("out of memory");
	todo_add_github_state(state, card, s, 0);
	state_width = todo_line_width(state);
	evbuffer_free(state);
	extra = todo_started_by_rows(state_width, 0, by, width, &state_row);
	return (lines + 3 + extra);
}

static u_int
todo_card_line_count(struct client *c, struct session *s, u_int column,
    u_int row)
{
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	struct todo_home_item	 item;
	struct session		*item_session;
	int64_t			 project_id;
	u_int			 columns[TODO_COLUMNS], width, lines, project_lines;

	width = todo_content_width(c);
	if (width < TODO_COLUMNS)
		return (0);
	todo_column_widths(width - TODO_COLUMNS, columns);
	width = columns[column];

	if (todo_is_home(s)) {
		if (!todo_home_card(column, row, &item))
			return (0);
		item_session = todo_home_item_session(s, &item);
		project_lines = (item.project_id != 0) ? 1 : 0;
		if (item.card.kind == TODO_CARD_TODO) {
			t = todo_find_todo(item.project_id, item.card.id);
			if (t == NULL)
				return (0);
			lines = todo_todo_line_count(item_session, t, width);
		} else {
			if (!github_card_find(item.project_id,
			    item.card.kind == TODO_CARD_PR, item.card.id,
			    &gc))
				return (0);
			lines = todo_github_line_count(&gc, item_session,
			    width);
		}
		return (lines + project_lines +
		    todo_card_heading(c, s, column, row));
	}
	if (column != 0) {
		if (!github_card_at(s, column, row, &gc))
			return (0);
		return (todo_github_line_count(&gc, s, width) +
		    todo_card_heading(c, s, column, row));
	}
	if (!todo_project_id(s, &project_id))
		return (0);
	if ((p = todo_find_project(project_id)) == NULL ||
	    (t = todo_item_at(&p->todos, row)) == NULL)
		return (0);
	return (todo_todo_line_count(s, t, width) +
	    todo_card_heading(c, s, column, row));
}

/* The rows a card takes in its column, with the blank row under it. */
u_int
todo_card_height(struct client *c, struct session *s, u_int column,
    u_int row)
{
	u_int	lines;

	lines = todo_card_line_count(c, s, column, row);
	if (lines == 0)
		return (0);
	return (lines + 1);
}

static void
todo_add_todo_line(struct evbuffer *line, struct todo *todo,
    struct session *s, u_int row, u_int width)
{
	struct evbuffer	*state;
	struct todo_card	card;
	const char	*failure, *mark, *by;
	const char	*title = todo_display_title(todo->title);
	enum todo_colour_role	 role;
	int64_t		 project_id;
	u_int		 title_width, first_width, due_width, lines;
	u_int		 state_width, name_row, extra;
	int		 state_row;

	title_width = width > 2 ? width - 2 : 0;
	first_width = title_width;
	if ((due_width = todo_card_due_width(todo->due, width, 3)) != 0)
		first_width = title_width - due_width - 1;
	lines = todo_title_line_count(title, first_width, title_width,
	    todo_settings.title_lines);
	if (row < lines) {
		if (row == 0) {
			mark = "-";
			role = TODO_ROLE_IDLE;
			switch (todo->status) {
			case TODO_STATUS_DOING:
				mark = "○";
				role = TODO_ROLE_ACTIVE;
				break;
			case TODO_STATUS_DONE:
				mark = "✓";
				role = TODO_ROLE_OK;
				break;
			default:
				break;
			}
			todo_add_fg(line, role);
			evbuffer_add_printf(line, "%s ", mark);
			todo_add_fg(line, TODO_ROLE_TEXT);
		} else
			evbuffer_add(line, "  ", 2);
		if (lines == 1)
			todo_add_escaped(line, title);
		else
			todo_add_title_line(line, title, first_width, title_width,
			    row);
		if (row == 0)
			todo_add_card_due(line, todo->due, width, 3);
		return;
	}

	card.kind = TODO_CARD_TODO;
	card.id = todo->id;
	by = todo_card_started_by(s, &card, NULL);
	extra = 0;
	state_row = 0;
	if (row == lines) {
		state = evbuffer_new();
		if (state == NULL)
			fatalx("out of memory");
		todo_add_todo_state(state, s, todo, 1);
		state_width = todo_line_width(state);
		extra = todo_started_by_rows(state_width, 2, by, width,
		    &state_row);
		evbuffer_add(line, "  ", 2);
		evbuffer_add(line, EVBUFFER_DATA(state),
		    EVBUFFER_LENGTH(state));
		if (state_row) {
			if (state_width != 0)
				evbuffer_add(line, " ", 1);
			todo_add_started_by_line(line, by, 0,
			    width > 2 ? width - 2 : 0);
		}
		evbuffer_free(state);
		return;
	}
	if (by != NULL) {
		state = evbuffer_new();
		if (state == NULL)
			fatalx("out of memory");
		todo_add_todo_state(state, s, todo, 0);
		state_width = todo_line_width(state);
		evbuffer_free(state);
		extra = todo_started_by_rows(state_width, 2, by, width,
		    &state_row);
		if (row <= lines + extra) {
			name_row = row - lines - 1;
			evbuffer_add(line, "  ", 2);
			todo_add_started_by_line(line, by,
			    state_row ? name_row + 1 : name_row,
			    width > 2 ? width - 2 : 0);
			return;
		}
	}
	if (row == lines + 1 + extra && s != NULL &&
	    todo_project_id(s, &project_id)) {
		failure = schedule_todo_failure(project_id, todo->id);
		if (failure != NULL) {
			evbuffer_add(line, "  ", 2);
			todo_add_fg(line, TODO_ROLE_ERROR);
			evbuffer_add(line, failure, strlen(failure));
			todo_add_fg(line, TODO_ROLE_TEXT);
		}
	}
}

static u_int
todo_number_width(int64_t number)
{
	char	buf[32];

	return (xsnprintf(buf, sizeof buf, "%lld", (long long)number));
}

static void
todo_add_github_line(struct evbuffer *line, struct github_card *card,
    struct session *s, u_int column, u_int row, u_int width)
{
	struct evbuffer	*state;
	struct todo_card	 tc;
	const char	*by;
	u_int		 i, shown, hidden, lines, avail, due_width;
	u_int		 keep, state_width, name_row, extra;
	size_t		 used;
	int		 state_row;

	lines = todo_title_line_count(card->title, width, width,
	    todo_settings.title_lines);
	if (row == 0) {
		keep = 1 + todo_number_width(card->number);
		due_width = todo_card_due_width(card->due, width, keep);
		avail = due_width != 0 ? width - due_width - 1 : width;
		todo_add_number_mark(line, card->is_pr);
		evbuffer_add_printf(line, "%lld", (long long)card->number);
		used = todo_line_width(line);
		for (i = 0; i < card->nissues; i++)
			used += 2 + todo_number_width(card->issues[i]);
		shown = card->nissues;
		for (;;) {
			hidden = card->nissues - shown;
			if (hidden == 0) {
				if (used <= avail)
					break;
			} else if (used + 2 + todo_number_width(hidden) <=
			    avail)
				break;
			if (shown == 0)
				break;
			shown--;
			used -= 2 + todo_number_width(card->issues[shown]);
		}
		for (i = 0; i < shown; i++) {
			evbuffer_add(line, " ", 1);
			todo_add_number_mark(line, 0);
			evbuffer_add_printf(line, "%lld",
			    (long long)card->issues[i]);
		}
		hidden = card->nissues - shown;
		if (hidden != 0)
			evbuffer_add_printf(line, " +%u", hidden);
		for (i = 0; i < card->nlabels; i++) {
			evbuffer_add(line, " ", 1);
			todo_add_escaped(line, card->labels[i]);
		}
		todo_add_card_due(line, card->due, width, keep);
		return;
	}
	if (row >= 1 && row <= lines) {
		if (lines == 1)
			todo_add_escaped(line, card->title);
		else
			todo_add_title_line(line, card->title, width, width,
			    row - 1);
		return;
	}
	tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	tc.id = card->number;
	by = todo_card_started_by(s, &tc, card);
	if (row == lines + 1) {
		state = evbuffer_new();
		if (state == NULL)
			fatalx("out of memory");
		todo_add_github_state(state, card, s, 1);
		state_width = todo_line_width(state);
		extra = todo_started_by_rows(state_width, 0, by, width,
		    &state_row);
		evbuffer_add(line, EVBUFFER_DATA(state),
		    EVBUFFER_LENGTH(state));
		if (state_row) {
			if (state_width != 0)
				evbuffer_add(line, " ", 1);
			todo_add_started_by_line(line, by, 0, width);
		}
		evbuffer_free(state);
		return;
	}
	if (by != NULL) {
		state = evbuffer_new();
		if (state == NULL)
			fatalx("out of memory");
		todo_add_github_state(state, card, s, 0);
		state_width = todo_line_width(state);
		evbuffer_free(state);
		extra = todo_started_by_rows(state_width, 0, by, width,
		    &state_row);
		if (row > lines + 1 && row <= lines + 1 + extra) {
			name_row = row - lines - 2;
			todo_add_started_by_line(line, by,
			    state_row ? name_row + 1 : name_row, width);
			return;
		}
	}

	if (column != 1) {
		todo_add_conflict(line, card);
		evbuffer_add(line, " ", 1);
		todo_add_ci(line, card);
	}
	if (column == 2) {
		if (EVBUFFER_LENGTH(line) != 0)
			evbuffer_add(line, " ", 1);
		todo_add_people(line, card->reviewers, card->nreviewers);
	} else {
		if (EVBUFFER_LENGTH(line) != 0 && card->nassignees != 0)
			evbuffer_add(line, " ", 1);
		todo_add_people(line, card->assignees, card->nassignees);
	}
}

static u_int
todo_add_literal(struct evbuffer *buffer, const char *text, u_int width)
{
	struct evbuffer	*line;
	u_int		 used;

	if (width == 0 || text == NULL)
		return (0);
	line = evbuffer_new();
	if (line == NULL)
		fatalx("out of memory");
	todo_add_escaped(line, text);
	used = todo_add_formatted(buffer, line, width);
	evbuffer_free(line);
	return (used);
}

/* The line naming the project a gathered card comes from. */
static void
todo_add_project_name(struct evbuffer *line, int64_t project_id, u_int width)
{
	struct todo_project	*p;

	if (project_id == 0)
		return;
	todo_add_fg(line, TODO_ROLE_TEXT_DIM);
	if ((p = todo_find_project(project_id)) != NULL && p->name != NULL)
		todo_add_escaped_trimmed(line, p->name, width);
	todo_add_fg(line, TODO_ROLE_TEXT);
}

/* A card gathered on the home, drawn as its project's board draws it. */
static void
todo_add_home_line(struct evbuffer *line, struct session *s, u_int column,
    u_int card, u_int row, u_int width)
{
	struct todo_home_item	 item;
	struct session		*item_session;
	struct todo		*t;
	struct github_card	 gc;

	if (!todo_home_card(column, card, &item))
		return;
	if (item.project_id != 0) {
		if (row == 0) {
			todo_add_project_name(line, item.project_id, width);
			return;
		}
		row--;
	}
	item_session = todo_home_item_session(s, &item);
	if (item.card.kind == TODO_CARD_TODO) {
		if ((t = todo_find_todo(item.project_id, item.card.id)) != NULL)
			todo_add_todo_line(line, t, item_session, row, width);
	} else if (github_card_find(item.project_id,
	    item.card.kind == TODO_CARD_PR, item.card.id, &gc))
		todo_add_github_line(line, &gc, item_session, column, row,
		    width);
}

static void
todo_add_column_line(struct evbuffer *buffer, struct client *c,
    struct session *s, struct todo_items *items, u_int card, u_int column,
    u_int row, u_int width)
{
	struct evbuffer	*line;
	struct todo	*todo;
	struct github_card gc;

	if (row >= todo_card_line_count(c, s, column, card)) {
		todo_pad(buffer, 0, width);
		return;
	}
	line = evbuffer_new();
	if (line == NULL)
		fatalx("out of memory");
	if (todo_card_heading(c, s, column, card)) {
		if (row == 0) {
			todo_add_deferred_heading(line, width);
			todo_add_formatted(buffer, line, width);
			evbuffer_free(line);
			return;
		}
		row--;
	}
	if (todo_is_home(s))
		todo_add_home_line(line, s, column, card, row, width);
	else if (column == 0) {
		if ((todo = todo_item_at(items, card)) != NULL)
			todo_add_todo_line(line, todo, s, row, width);
	} else if (github_card_at(s, column, card, &gc))
		todo_add_github_line(line, &gc, s, column, row, width);
	todo_add_formatted(buffer, line, width);
	evbuffer_free(line);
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
	const char		*banner;
	int64_t			 project_id;
	u_int			 columns[TODO_COLUMNS];
	u_int			 width, column = 0, row = 0, i;
	char			*out;
	const char		*board_headings[TODO_COLUMNS] = {
		tr(MSG_COL_TODO), tr(MSG_COL_IMPLEMENT), tr(MSG_COL_REVIEW),
		tr(MSG_COL_APPROVED)
	};
	const char		**headings = board_headings;
	struct todo_items	*items = NULL;
	u_int			 rows = 0, visible = 0, counts[TODO_COLUMNS];
	u_int			 offsets[TODO_COLUMNS], ends[TODO_COLUMNS];
	u_int			 cards[TODO_COLUMNS], lines[TODO_COLUMNS];
	u_int			 line = 0, j, k, height, used, from = 0;
	int			 selected, rule, frame;

	if (s == NULL) {
		if (c != NULL)
			c->todo_spinners = 0;
		return (NULL);
	}
	if (c != NULL)
		todo_follow_selection(c);
	todo_render_spinners = 0;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");

	width = todo_content_width(c);
	if (width != 0 && c != NULL && c->todo_mode == TODO_MODE_SETTINGS)
		todo_add_settings(buffer, c, width);
	else if (width != 0) {
		todo_column_widths(width - TODO_COLUMNS, columns);
		if (c != NULL) {
			column = c->todo_column;
			row = c->todo_row;
			rows = status_side_rows(c);
		}
		rule = todo_board_rule(c);
		/* On the board, the selected column is outlined in the accent. */
		frame = (c != NULL && !todo_typing(c));
		for (i = 0; i < column; i++)
			from += columns[i] + 1;

		/* The line under the project row, and the board's text colour. */
		todo_add_fg(buffer, TODO_ROLE_TEXT);
		banner = github_banner(s);
		if (rule) {
			todo_add_rule(buffer, columns, width, from,
			    frame ? from + columns[column] + 2 : from,
			    banner != NULL ? "─" : "┬");
			line++;
		}

		if (banner != NULL) {
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
			todo_add_literal(buffer, banner, width);
			line++;
		}

		evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
		for (i = 0; i < TODO_COLUMNS; i++) {
			todo_add_separator(buffer,
			    frame && (i == column || i == column + 1));
			selected = (c != NULL && i == column);
			if (selected)
				evbuffer_add_printf(buffer, "#[bg=%s]",
				    todo_colour(TODO_ROLE_SELECTION_BG));
			todo_on_selection = selected;
			todo_add_fg(buffer, frame && selected ?
			    TODO_ROLE_ACCENT : TODO_ROLE_TEXT_DIM);
			if (i == 1 && github_refreshing(s)) {
				used = todo_add_text(buffer, headings[i],
				    columns[i]);
				if (used + 2 <= columns[i]) {
					evbuffer_add(buffer, " ", 1);
					todo_add_spinner(buffer, 1);
					used += 2;
				}
				todo_pad(buffer, used, columns[i]);
			} else
				todo_add_heading(buffer, headings[i], columns[i]);
			todo_on_selection = 0;
			todo_add_fg(buffer, TODO_ROLE_TEXT);
			if (selected)
				evbuffer_add(buffer, "#[bg=default]",
				    strlen("#[bg=default]"));
		}
		line++;

		if (todo_is_home(s)) {
			p = todo_find_project(0);
			if (p != NULL)
				items = &p->todos;
		} else if (todo_project_id(s, &project_id)) {
			p = todo_find_project(project_id);
			if (p != NULL)
				items = &p->todos;
		}
		if (c != NULL) {
			if (rows >= 4)
				visible = rows - 3;
			else if (rows > 1)
				visible = rows - 1;
			if (banner != NULL && visible > 0)
				visible--;
		}

		/*
		 * Each column scrolls on its own: lay out the cards of every
		 * column from its own first card, as many as fit.
		 */
		height = 0;
		for (j = 0; j < TODO_COLUMNS; j++) {
			counts[j] = todo_column_count(s, j);
			offsets[j] = 0;
			if (c != NULL) {
				todo_clamp_offset(c, s, j, counts[j], visible,
				    j == column);
				offsets[j] = c->todo_offset[j];
			}
			used = 0;
			for (i = offsets[j]; i < counts[j]; i++) {
				k = todo_card_height(c, s, j, i);
				if (i + 1 == counts[j] && k != 0)
					k--;
				if (c != NULL && i != offsets[j] &&
				    used + k > visible)
					break;
				used += k;
			}
			ends[j] = i;
			cards[j] = offsets[j];
			lines[j] = 0;
			if (used > height)
				height = used;
		}

		for (k = 0; k < height; k++) {
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
			for (j = 0; j < TODO_COLUMNS; j++) {
				todo_add_separator(buffer, frame &&
				    (j == column || j == column + 1));
				while (cards[j] < ends[j] && lines[j] >=
				    todo_card_height(c, s, j, cards[j])) {
					cards[j]++;
					lines[j] = 0;
				}
				if (cards[j] >= ends[j]) {
					todo_pad(buffer, 0, columns[j]);
					continue;
				}
				i = cards[j];
				selected = (c != NULL && j == column &&
				    i == row &&
				    lines[j] < todo_card_line_count(c, s, j,
				    i) &&
				    !(lines[j] == 0 &&
				    todo_card_heading(c, s, j, i)));
				if (selected)
					evbuffer_add_printf(buffer, "#[bg=%s]",
					    todo_colour(TODO_ROLE_SELECTION_BG));
				todo_on_selection = selected;
				todo_add_column_line(buffer, c, s, items, i, j,
				    lines[j], columns[j]);
				todo_on_selection = 0;
				if (selected)
					evbuffer_add(buffer, "#[bg=default]",
					    strlen("#[bg=default]"));
				lines[j]++;
			}
			line++;
		}

		/* The line over the status line: pad down to the last row. */
		if (rule) {
			while (line < rows - 1) {
				evbuffer_add(buffer, "#[nl]",
				    strlen("#[nl]"));
				for (j = 0; j < TODO_COLUMNS; j++) {
					todo_add_separator(buffer, frame &&
					    (j == column || j == column + 1));
					todo_pad(buffer, 0, columns[j]);
				}
				line++;
			}
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
			todo_add_rule(buffer, columns, width, from,
			    frame ? from + columns[column] + 2 : from, "┴");
			line++;
		}
	}

	if (c != NULL) {
		if (status_side_size(c) == 0)
			c->todo_spinners = 0;
		else
			c->todo_spinners = todo_render_spinners;
		todo_spinner_update();
	}
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/* Build the project row: numbered tabs, the current one has a background. */
char *
todo_project_tabs(struct client *c, struct session *s)
{
	struct evbuffer		*buffer;
	struct todo_project	*p, **list;
	const char		*cp;
	const char		*home_tab = tr(MSG_HOME_TAB);
	char			*out;
	int64_t			 project_id;
	int			 current = 0, home;
	u_int			 n, i;

	if (s == NULL && c != NULL)
		s = c->session;
	if (s != NULL)
		current = todo_project_id(s, &project_id);
	home = todo_is_home(s);

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	if (home) {
		evbuffer_add_printf(buffer, "#[fg=%s]#[bg=%s]#[underscore]",
		    todo_colour(TODO_ROLE_TEXT),
		    todo_colour(TODO_ROLE_SELECTION_BG));
	} else
		todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
	evbuffer_add(buffer, home_tab, strlen(home_tab));
	if (home)
		evbuffer_add(buffer, "#[default]", strlen("#[default]"));
	n = todo_ordered_projects(&list);
	for (i = 0; i < n; i++) {
		p = list[i];
		evbuffer_add(buffer, " ", 1);
		if (current && p->project_id == project_id) {
			evbuffer_add_printf(buffer,
			    "#[fg=%s]#[bg=%s]#[underscore]",
			    todo_colour(TODO_ROLE_TEXT),
			    todo_colour(TODO_ROLE_SELECTION_BG));
		} else
			todo_add_fg(buffer, TODO_ROLE_TEXT_DIM);
		evbuffer_add_printf(buffer, " %u ", i + 1);
		for (cp = p->name; *cp != '\0'; cp++) {
			if (*cp == '#')
				evbuffer_add(buffer, "##", 2);
			else
				evbuffer_add(buffer, cp, 1);
		}
		evbuffer_add(buffer, " ", 1);
		if (current && p->project_id == project_id)
			evbuffer_add(buffer, "#[default]",
			    strlen("#[default]"));
	}
	free(list);
	/*
	 * capture-pane trims trailing spaces, so the tab row ends with a
	 * non-breaking space to keep its last separator on screen.
	 */
	evbuffer_add(buffer, "\xc2\xa0", 2);
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/*
 * The app header line, in the theme's dim text, with a warning while
 * settings.json cannot be read.
 */
char *
todo_header(void)
{
	char	*out, *warning = NULL;
	u_int	 failures = schedule_precheck_failures();

	if (failures != 0) {
		if (todo_settings.language == LANG_JA)
			xasprintf(&warning, "%s %u件", tr(MSG_PRECHECK_FAILED),
			    failures);
		else
			xasprintf(&warning, "%s (%u)", tr(MSG_PRECHECK_FAILED),
			    failures);
	}
	if (!todo_settings_broken && warning == NULL) {
		xasprintf(&out, "#[fg=%s]amux v" AMUX_VERSION "#[default]",
		    todo_colour(TODO_ROLE_TEXT_DIM));
		return (out);
	}
	xasprintf(&out, "#[fg=%s]amux v" AMUX_VERSION "#[default]  "
	    "#[fg=%s]%s%s%s#[default]", todo_colour(TODO_ROLE_TEXT_DIM),
	    todo_colour(TODO_ROLE_ERROR),
	    todo_settings_broken ? tr(MSG_SETTINGS_BROKEN) : "",
	    todo_settings_broken && warning != NULL ? "  " : "",
	    warning != NULL ? warning : "");
	free(warning);
	return (out);
}

/* The bottom status line: the mode the keys are in, and its keys. */
char *
todo_mode_status(struct client *c)
{
	const char	*mode, *keys = "";
	char		*left, *usage, *out;

	if (c == NULL)
		return (xstrdup(""));
	if (!todo_is_board(c->session))
		left = xstrdup("");
	else {
		mode = todo_is_home(c->session) ? "home" : "board";
		if (todo_typing(c)) {
			mode = "shell";
			keys = tr(MSG_KEYS_SHELL);
		} else if ((c->flags & CLIENT_TODO_DIALOG) &&
		    c->session->curw->window->menu != NULL)
			keys = tr(MSG_KEYS_DIALOG);
		else if (c->todo_mode == TODO_MODE_SETTINGS) {
			mode = "settings";
			if (!c->todo_settings_right)
				keys = tr(MSG_KEYS_SETTINGS_LEFT);
			else if (c->todo_settings_category ==
			    TODO_SETTINGS_PROJECTS)
				keys = tr(MSG_KEYS_SETTINGS_PROJECTS);
			else
				keys = tr(MSG_KEYS_SETTINGS_ROWS);
		} else
			keys = tr(MSG_KEYS_BOARD);
		xasprintf(&left, "#[fg=%s,bg=%s] %s #[default] "
		    "#[fg=%s]%s#[default]", todo_colour(TODO_ROLE_TEXT),
		    todo_colour(TODO_ROLE_ACCENT), mode,
		    todo_colour(TODO_ROLE_TEXT_DIM), keys);
	}
	usage = todo_usage_status(c, &left);
	if (*usage == '\0') {
		free(usage);
		return (left);
	}
	xasprintf(&out, "%s#[default]#[align=right]%s", left, usage);
	free(left);
	free(usage);
	return (out);
}

/* The accent colour, for the lines around the pane the keys are in. */
int
todo_accent(void)
{
	return (colour_fromstring(todo_colour(TODO_ROLE_ACCENT)));
}

/*
 * Whether the line between the board and the window is in the accent: in the
 * window, or as the right line of the last column on the board.
 */
int
todo_side_line_accent(struct client *c)
{
	if (todo_typing(c))
		return (1);
	return (todo_is_board(c->session) &&
	    c->todo_column == TODO_COLUMNS - 1);
}

/* The header over a card's agent pane: the AI mark, agent and title. */
char *
todo_agent_header(struct client *c, struct window_pane *wp, struct session *s)
{
	struct evbuffer		*buffer;
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	const char		*kind, *state, *title = NULL, *mark, *agent;
	int64_t			 id, project_id;
	enum todo_colour_role	 role;
	char			*out;
	int			 is_pr, have_project;

	if (wp == NULL ||
	    options_get_only(wp->window->options, "@card_kind") == NULL ||
	    options_get_only(wp->window->options, "@card_id") == NULL)
		return (NULL);
	kind = options_get_string(wp->window->options, "@card_kind");
	id = strtoll(options_get_string(wp->window->options, "@card_id"),
	    NULL, 10);
	have_project = 0;
	if (options_get_only(wp->window->options, "@card_project") != NULL) {
		project_id = strtoll(options_get_string(wp->window->options,
		    "@card_project"), NULL, 10);
		have_project = 1;
	} else if (s != NULL)
		have_project = todo_project_id(s, &project_id);
	if (have_project) {
		if (strcmp(kind, "todo") == 0) {
			if ((p = todo_find_project(project_id)) != NULL) {
				TAILQ_FOREACH(t, &p->todos, entry) {
					if (t->id == id) {
						title = todo_display_title(t->title);
						break;
					}
				}
			}
		} else {
			is_pr = (strcmp(kind, "pr") == 0);
			if (github_card_find(project_id, is_pr, id, &gc))
				title = gc.title;
		}
	}
	if (title == NULL)
		return (NULL);

	state = NULL;
	if (options_get_only(wp->window->options, "@ai_state") != NULL)
		state = options_get_string(wp->window->options, "@ai_state");
	agent = "claude";
	if (options_get_only(wp->window->options, "@card_agent") != NULL)
		agent = options_get_string(wp->window->options, "@card_agent");
	mark = "-";
	role = TODO_ROLE_IDLE;
	if (state != NULL && strcmp(state, "working") == 0) {
		mark = todo_spinner_frames[todo_spinner_frame %
		    nitems(todo_spinner_frames)];
		role = TODO_ROLE_ACTIVE;
	} else if (state != NULL && strcmp(state, "waiting") == 0) {
		mark = "?";
		role = TODO_ROLE_ATTENTION;
	} else if (state != NULL && strcmp(state, "replied") == 0) {
		mark = "✓";
		role = TODO_ROLE_OK;
	}

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	todo_add_fg(buffer, role);
	evbuffer_add_printf(buffer, "%s", mark);
	todo_add_fg(buffer, c != NULL && todo_typing(c) ?
	    TODO_ROLE_ACCENT : TODO_ROLE_TEXT);
	evbuffer_add_printf(buffer, " %s  ", agent);
	todo_add_escaped(buffer, title);
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/*
 * Write text from the given row, cut to width cells and at most rows lines, and
 * return the rows used. Positions each line itself so nothing scrolls.
 */
static u_int
todo_view_text(struct evbuffer *buffer, u_int row, const char *text,
    u_int width, u_int rows)
{
	struct utf8_data	*ud, *loop;
	u_int			 used = 0, n = 1;

	if (rows == 0)
		return (0);
	evbuffer_add_printf(buffer, "\033[%u;1H", row + 1);
	ud = utf8_fromcstr(text);
	for (loop = ud; loop->size != 0; loop++) {
		if (used + loop->width > width) {
			if (n == rows)
				break;
			evbuffer_add_printf(buffer, "\033[%u;1H", row + n + 1);
			n++;
			used = 0;
		}
		evbuffer_add(buffer, loop->data, loop->size);
		used += loop->width;
	}
	free(ud);
	return (n);
}

/*
 * Draw a card's details to fit the pane: the title gets the rows the other
 * lines leave, so the number, state and linked Issues stay on screen.
 */
void
todo_draw_view(struct session *s, struct winlink *wl, struct todo_card *card,
    struct todo *t, struct github_card *gc, u_int column)
{
	struct window_pane	*wp = wl->window->active;
	struct evbuffer		*buffer;
	const struct todo_state_info *info;
	const struct todo_action_info *act;
	const char		*state;
	char			*line, *action, *issues, *tmp;
	u_int			 i, row = 0, width = wp->sx, others;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	evbuffer_add_printf(buffer, "\033[H\033[2J");
	if (card == NULL)
		todo_view_text(buffer, 0, tr(MSG_VIEW_NO_CARD), width, 1);
	else if (card->kind == TODO_CARD_TODO) {
		switch (t->status) {
		case TODO_STATUS_DOING:
			state = tr(MSG_AI_WORKING);
			break;
		case TODO_STATUS_DONE:
			state = tr(MSG_STATUS_DONE);
			break;
		default:
			state = tr(MSG_STATE_TODO);
			break;
		}
		others = 2;
		row += todo_view_text(buffer, row, "TODO", width, 1);
		row += todo_view_text(buffer, row, todo_display_title(t->title),
		    width, wp->sy > others ? wp->sy - others : 1);
		xasprintf(&line, tr(MSG_VIEW_STATE), state);
		todo_view_text(buffer, row, line, width, 1);
		free(line);
	} else {
		xasprintf(&line, "%s #%lld", gc->is_pr ? "PR" : "Issue",
		    (long long)gc->number);
		row += todo_view_text(buffer, row, line, width, 1);
		free(line);
		others = (gc->is_pr && gc->nissues != 0) ? 3 : 2;
		row += todo_view_text(buffer, row, gc->title, width,
		    wp->sy > others ? wp->sy - others : 1);

		if (column == 1)
			state = tr(MSG_COL_IMPLEMENT);
		else if (column == 2)
			state = tr(MSG_COL_REVIEW);
		else
			state = tr(MSG_COL_APPROVED);
		if (gc->pending != NULL &&
		    (act = todo_action_find(gc->pending)) != NULL)
			xasprintf(&action, " %s", tr(act->pending));
		else if (gc->failed != NULL) {
			act = todo_action_find(gc->action);
			if (act != NULL)
				xasprintf(&action, " %s", tr(act->failed));
			else
				action = xstrdup(tr(MSG_VIEW_ACTION_FAILED));
		} else
			action = xstrdup("");
		info = todo_card_state(s, gc->is_pr, gc->number, gc->state);
		if (info == NULL)
			xasprintf(&line, tr(MSG_VIEW_STATE_ACTION), state,
			    action);
		else {
			xasprintf(&line, tr(MSG_VIEW_STATE_ACTION_ONLY), state,
			    tr(info->text), action);
		}
		free(action);
		row += todo_view_text(buffer, row, line, width, 1);
		free(line);

		if (others == 3) {
			issues = xstrdup(tr(MSG_VIEW_LINKED_ISSUES));
			for (i = 0; i < gc->nissues; i++) {
				xasprintf(&tmp, "%s%s#%lld", issues,
				    i == 0 ? "" : ", ",
				    (long long)gc->issues[i]);
				free(issues);
				issues = tmp;
			}
			todo_view_text(buffer, row, issues, width, 1);
			free(issues);
		}
	}
	input_parse_buffer(wp, EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
}
