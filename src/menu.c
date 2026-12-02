/* $OpenBSD: menu.c,v 1.74 2026/10/27 08:49:17 nicm Exp $ */

/*
 * Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

struct menu_data {
	struct window		*w;
	int			 flags;

	char			*style;
	char			*border_style;
	char			*selected_style;

	struct grid_cell	 style_gc;
	struct grid_cell	 border_style_gc;
	struct grid_cell	 selected_style_gc;
	enum box_lines		 border_lines;

	struct cmd_find_state	 fs;
	key_code		 key;
	struct mouse_event	 m;
	struct screen		 s;

	u_int			 px;
	u_int			 py;

	struct menu		*menu;
	int			 choice;

	menu_choice_cb		 cb;
	void			*data;

	/* With MENU_FILTER, the typed filter and the items it matches. */
	char			*filter;
	u_int			*shown;
	u_int			 nshown;
	u_int			 offset;
};

#define MENU_FILTER_ROWS 10

void
menu_get_size(struct menu *menu, enum box_lines lines, u_int *sx, u_int *sy)
{
	if (lines == BOX_LINES_NONE) {
		*sx = menu->item_width + 2;
		*sy = menu->count;
	} else {
		*sx = menu->width + 4;
		*sy = menu->count + 2;
	}
}

/*
 * A filter menu keeps the size it opened with while it filters. The rows
 * fit a window wy high below the border and the filter line.
 */
void
menu_get_filter_size(struct menu *menu, enum box_lines lines, u_int wy,
    u_int *sx, u_int *sy)
{
	u_int	rows = menu->count, extra;

	if (rows > MENU_FILTER_ROWS)
		rows = MENU_FILTER_ROWS;
	extra = (lines == BOX_LINES_NONE) ? 1 : 3;
	if (rows + extra > wy)
		rows = (wy > extra) ? wy - extra : 1;
	menu_get_size(menu, lines, sx, sy);
	*sy = *sy - menu->count + rows + 1;
}

/*
 * A menu taller than the window is shown a window of rows that scrolls with
 * the choice; the size is the part of it that fits.
 */
void
menu_get_scroll_size(struct menu *menu, enum box_lines lines, u_int wy,
    u_int *sx, u_int *sy)
{
	u_int	rows = menu->count, extra;

	extra = (lines == BOX_LINES_NONE) ? 0 : 2;
	if (rows + extra > wy)
		rows = (wy > extra) ? wy - extra : 1;
	menu_get_size(menu, lines, sx, sy);
	*sy = *sy - menu->count + rows;
}

static void
menu_data_size(struct menu_data *md, u_int *sx, u_int *sy)
{
	if (md->flags & MENU_FILTER)
		menu_get_filter_size(md->menu, md->border_lines, md->w->sy, sx,
		    sy);
	else
		menu_get_scroll_size(md->menu, md->border_lines, md->w->sy, sx,
		    sy);
}

static u_int
menu_filter_rows(struct menu_data *md)
{
	u_int	sx, sy;

	menu_data_size(md, &sx, &sy);
	if (md->border_lines != BOX_LINES_NONE)
		sy -= 2;
	return (sy - 1);
}

/* The item rows a menu without a filter line can show. */
static u_int
menu_rows(struct menu_data *md)
{
	u_int	sx, sy;

	menu_data_size(md, &sx, &sy);
	if (md->border_lines != BOX_LINES_NONE)
		sy -= 2;
	return (sy);
}

/* Scroll so the chosen row is one of the rows on screen. */
static void
menu_keep_choice_visible(struct menu_data *md)
{
	u_int	rows = menu_rows(md), max;

	max = (md->menu->count > rows) ? md->menu->count - rows : 0;
	if (md->offset > max)
		md->offset = max;

	if (md->choice == -1)
		return;
	if (md->choice < (int)md->offset)
		md->offset = md->choice;
	else if (md->choice >= (int)(md->offset + rows))
		md->offset = md->choice - rows + 1;
}

/* A filter match: the item's number and how well it matched. */
struct menu_filter_match {
	u_int	idx;
	u_int	score;
};

static int
menu_filter_compare(const void *a0, const void *b0)
{
	const struct menu_filter_match	*a = a0, *b = b0;

	if (a->score > b->score)
		return (-1);
	if (a->score < b->score)
		return (1);
	if (a->idx < b->idx)
		return (-1);
	if (a->idx > b->idx)
		return (1);
	return (0);
}

static void
menu_filter_apply(struct menu_data *md)
{
	struct menu			*menu = md->menu;
	struct menu_filter_match	*m = NULL;
	const char			*name;
	bitstr_t			*match;
	u_int				 i, score;

	free(md->shown);
	md->shown = NULL;
	md->nshown = 0;
	for (i = 0; i < menu->count; i++) {
		name = menu->items[i].name;
		if (name == NULL || *name == '-')
			continue;
		score = 0;
		if (*md->filter != '\0') {
			match = fuzzy_match(md->filter, name, menu->width,
			    &score);
			if (match == NULL)
				continue;
			free(match);
		}
		m = xreallocarray(m, md->nshown + 1, sizeof *m);
		m[md->nshown].idx = i;
		m[md->nshown++].score = score;
	}

	/* Best matches first; with no filter, all scores are 0. */
	if (md->nshown > 1)
		qsort(m, md->nshown, sizeof *m, menu_filter_compare);
	if (md->nshown != 0)
		md->shown = xreallocarray(NULL, md->nshown, sizeof *md->shown);
	for (i = 0; i < md->nshown; i++)
		md->shown[i] = m[i].idx;
	free(m);

	md->choice = (md->nshown == 0) ? -1 : 0;
	md->offset = 0;
}

static void
menu_filter_move(struct menu_data *md, int up)
{
	u_int	rows = menu_filter_rows(md), choice;

	if (md->nshown == 0)
		return;
	choice = md->choice;
	if (md->choice == -1)
		choice = 0;
	else if (up)
		choice = (choice == 0) ? md->nshown - 1 : choice - 1;
	else
		choice = (choice == md->nshown - 1) ? 0 : choice + 1;
	if (choice < md->offset)
		md->offset = choice;
	else if (choice >= md->offset + rows)
		md->offset = choice - rows + 1;
	md->choice = choice;
}

/* Returns 0 to keep the menu open, 1 to close it and 2 to choose. */
static int
menu_filter_key(struct menu_data *md, key_code key)
{
	struct utf8_data	 ud;
	size_t			 len;

	key &= ~KEYC_MASK_FLAGS;
	switch (key) {
	case KEYC_UP:
	case KEYC_DOWN:
		menu_filter_move(md, key == KEYC_UP);
		server_redraw_window_menu(md->w);
		return (0);
	case '\r':
		return (md->choice == -1 ? 0 : 2);
	case '\033': /* Escape */
	case '['|KEYC_CTRL:
	case 'c'|KEYC_CTRL:
	case 'g'|KEYC_CTRL:
		return (1);
	case KEYC_BSPACE:
		len = strlen(md->filter);
		if (len == 0)
			return (0);
		while (len > 1 && (md->filter[len - 1] & 0xc0) == 0x80)
			len--;
		md->filter[len - 1] = '\0';
		goto changed;
	}
	if (key >= 0x20 && key < 0x7f)
		utf8_set(&ud, key);
	else if (KEYC_IS_UNICODE(key)) {
		utf8_to_data(key, &ud);
		if (ud.size == 0)
			return (0);
	} else
		return (0);
	len = strlen(md->filter);
	md->filter = xrealloc(md->filter, len + ud.size + 1);
	memcpy(md->filter + len, ud.data, ud.size);
	md->filter[len + ud.size] = '\0';

changed:
	menu_filter_apply(md);
	server_redraw_window_menu(md->w);
	return (0);
}

/* Draw the filter line and the matching items in the rows below it. */
static void
menu_filter_draw(struct menu_data *md, struct screen_write_ctx *ctx)
{
	struct menu	 tmp, *menu = md->menu;
	u_int		 rows = menu_filter_rows(md), i, j;
	char		*input;
	const char	*cp;
	int		 choice = -1;

	input = xmalloc(2 * strlen(md->filter) + 3);
	memcpy(input, "> ", 2);
	for (cp = md->filter, j = 2; *cp != '\0'; cp++) {
		if (*cp == '#')
			input[j++] = '#';
		input[j++] = *cp;
	}
	input[j] = '\0';

	memcpy(&tmp, menu, sizeof tmp);
	tmp.items = xcalloc(rows + 1, sizeof *tmp.items);
	tmp.count = rows + 1;
	tmp.items[0].name = input;
	for (i = 0; i < rows; i++) {
		if (md->offset + i < md->nshown)
			tmp.items[i + 1] = menu->items[md->shown[md->offset + i]];
		else
			tmp.items[i + 1].name = "";
	}
	if (md->choice != -1)
		choice = md->choice - md->offset + 1;

	screen_write_menu(ctx, &tmp, choice, md->border_lines, &md->style_gc,
	    &md->border_style_gc, &md->selected_style_gc);
	free(tmp.items);
	free(input);
}

/* Draw the rows that fit, scrolled so the choice is among them. */
static void
menu_scroll_draw(struct menu_data *md, struct screen_write_ctx *ctx)
{
	struct menu	 tmp, *menu = md->menu;
	u_int		 rows = menu_rows(md), i;
	int		 choice = -1;

	if (menu->count <= rows) {
		screen_write_menu(ctx, menu, md->choice, md->border_lines,
		    &md->style_gc, &md->border_style_gc, &md->selected_style_gc);
		return;
	}
	memcpy(&tmp, menu, sizeof tmp);
	tmp.items = xcalloc(rows, sizeof *tmp.items);
	tmp.count = rows;
	for (i = 0; i < rows; i++)
		tmp.items[i] = menu->items[md->offset + i];
	if (md->choice != -1)
		choice = md->choice - md->offset;
	screen_write_menu(ctx, &tmp, choice, md->border_lines, &md->style_gc,
	    &md->border_style_gc, &md->selected_style_gc);
	free(tmp.items);
}

void
menu_add_items(struct menu *menu, const struct menu_item *items,
    struct cmdq_item *qitem, struct client *c, struct cmd_find_state *fs)
{
	const struct menu_item	*loop;

	for (loop = items; loop->name != NULL; loop++)
		menu_add_item(menu, loop, qitem, c, fs);
}

void
menu_add_item(struct menu *menu, const struct menu_item *item,
    struct cmdq_item *qitem, struct client *c, struct cmd_find_state *fs)
{
	struct menu_item	*new_item;
	const char		*key = NULL, *cmd, *suffix = "";
	char			*s, *trimmed, *name;
	u_int			 width, max_width;
	int			 line;
	size_t			 keylen, slen;

	line = (item == NULL || item->name == NULL || *item->name == '\0');
	if (line && menu->count == 0)
		return;
	if (line && menu->items[menu->count - 1].name == NULL)
		return;

	menu->items = xreallocarray(menu->items, menu->count + 1,
	    sizeof *menu->items);
	new_item = &menu->items[menu->count++];
	memset(new_item, 0, sizeof *new_item);

	if (line)
		return;

	if (fs != NULL)
		s = format_single_from_state(qitem, item->name, c, fs);
	else
		s = format_single(qitem, item->name, c, NULL, NULL, NULL);
	if (*s == '\0') { /* no item if empty after format expanded */
		free(s);
		menu->count--;
		return;
	}
	max_width = c->tty.sx - 4;

	slen = strlen(s);
	if (*s != '-' && item->key != KEYC_UNKNOWN && item->key != KEYC_NONE) {
		key = key_string_lookup_key(item->key, 0);
		keylen = strlen(key) + 3; /* 3 = space and two brackets */

		/*
		 * Add the key if it is shorter than a quarter of the available
		 * space or there is space for the entire item text and the
		 * key.
		 */
		if (keylen <= max_width / 4)
			max_width -= keylen;
		else if (keylen >= max_width || slen >= max_width - keylen)
			key = NULL;
	}

	if (slen > max_width) {
		max_width--;
		suffix = ">";
	}
	trimmed = format_trim_right(s, max_width);
	if (key != NULL) {
		xasprintf(&name, "%s%s#[default] #[align=right](%s)",
		    trimmed, suffix, key);
	} else
		xasprintf(&name, "%s%s", trimmed, suffix);
	free(trimmed);

	new_item->name = name;
	free(s);

	cmd = item->command;
	if (cmd != NULL) {
		if (fs != NULL)
			s = format_single_from_state(qitem, cmd, c, fs);
		else
			s = format_single(qitem, cmd, c, NULL, NULL, NULL);
	} else
		s = NULL;
	new_item->command = s;
	new_item->key = item->key;

	width = format_width(new_item->name);
	if (*new_item->name == '-')
		width--;
	if (width > menu->item_width)
		menu->item_width = width;
	if (width > menu->width)
		menu->width = width;
}

struct menu *
menu_create(const char *title)
{
	struct menu	*menu;

	menu = xcalloc(1, sizeof *menu);
	menu->title = xstrdup(title);
	menu->width = format_width(title);

	return (menu);
}

void
menu_free(struct menu *menu)
{
	u_int	i;

	if (menu == NULL)
		return;

	for (i = 0; i < menu->count; i++) {
		free((void *)menu->items[i].name);
		free((void *)menu->items[i].command);
	}
	free(menu->items);

	free(menu->link);
	free((void *)menu->title);
	free(menu);
}

static void
menu_reapply_styles(struct menu_data *md)
{
	struct options		*o = md->w->options;
	struct session		*s = NULL;
	struct winlink		*wl = NULL;
	struct window_pane	*wp = NULL;
	struct format_tree	*ft;
	struct style		 sytmp;

	/* The pane (or session) the menu was opened for may be gone. */
	if (cmd_find_valid_state(&md->fs)) {
		s = md->fs.s;
		wl = md->fs.wl;
		wp = md->fs.wp;
		o = md->fs.w->options;
	}
	ft = format_create_defaults(NULL, NULL, s, wl, wp);

	/* Reapply menu style from options. */
	memcpy(&md->style_gc, &grid_default_cell, sizeof md->style_gc);
	style_apply(&md->style_gc, o, "menu-style", ft);
	if (md->style != NULL) {
		style_set(&sytmp, &grid_default_cell);
		if (style_parse(&sytmp, &md->style_gc, md->style) == 0) {
			md->style_gc.fg = sytmp.gc.fg;
			md->style_gc.bg = sytmp.gc.bg;
		}
	}

	/* Reapply selected style from options. */
	memcpy(&md->selected_style_gc, &grid_default_cell,
	    sizeof md->selected_style_gc);
	style_apply(&md->selected_style_gc, o, "menu-selected-style", ft);
	if (md->selected_style != NULL) {
		style_set(&sytmp, &grid_default_cell);
		if (style_parse(&sytmp, &md->selected_style_gc,
		    md->selected_style) == 0) {
			md->selected_style_gc.fg = sytmp.gc.fg;
			md->selected_style_gc.bg = sytmp.gc.bg;
		}
	}

	/* Reapply border style from options. */
	memcpy(&md->border_style_gc, &grid_default_cell,
	    sizeof md->border_style_gc);
	style_apply(&md->border_style_gc, o, "menu-border-style", ft);
	if (md->border_style != NULL) {
		style_set(&sytmp, &grid_default_cell);
		if (style_parse(&sytmp, &md->border_style_gc,
		    md->border_style) == 0) {
			md->border_style_gc.fg = sytmp.gc.fg;
			md->border_style_gc.bg = sytmp.gc.bg;
		}
	}

	format_free(ft);
}

void
menu_update(struct menu_data *md)
{
	struct screen		*s = &md->s;
	struct menu		*menu = md->menu;
	struct screen_write_ctx	 ctx;

	menu_reapply_styles(md);

	screen_write_start(&ctx, s);
	screen_write_clearscreen(&ctx, 8);

	if (md->border_lines != BOX_LINES_NONE) {
		screen_write_box(&ctx, menu_width(md), menu_height(md),
		    md->border_lines, &md->border_style_gc, menu->title);
	}

	if (md->flags & MENU_FILTER)
		menu_filter_draw(md, &ctx);
	else
		menu_scroll_draw(md, &ctx);
	screen_write_stop(&ctx);
}

static void
menu_free_data(struct menu_data *md)
{
	if (md != NULL) {
		if (md->cb != NULL)
			md->cb(md->menu, UINT_MAX, KEYC_NONE, md->data);

		screen_free(&md->s);
		menu_free(md->menu);
		free(md->style);
		free(md->selected_style);
		free(md->border_style);
		free(md->filter);
		free(md->shown);
		free(md);
	}
}

void
menu_close(struct window *w)
{
	if (w->menu != NULL) {
		menu_free_data(w->menu);
		w->menu = NULL;

		redraw_invalidate_scene(w);
		window_update_focus(w);
		server_redraw_window(w);
	}
}

void
menu_destroy(struct window *w)
{
	menu_free_data(w->menu);
	w->menu = NULL;
}

/* Whether the menu is drawn centred on the client's terminal. */
int
menu_is_centre(struct menu_data *md)
{
	return (md->flags & MENU_CENTRE);
}

/*
 * Get the client position of the top left of a centred menu. Returns 1 for a
 * centred menu, 0 for one positioned in the window.
 */
int
menu_client_position(struct menu_data *md, struct client *c, u_int *px,
    u_int *py)
{
	u_int	sx, sy, rows;

	if (~md->flags & MENU_CENTRE)
		return (0);

	sx = menu_width(md);
	sy = menu_height(md);

	*px = (c->tty.sx > sx) ? (c->tty.sx - sx) / 2 : 0;
	rows = (c->tty.sy > status_line_size(c)) ?
	    c->tty.sy - status_line_size(c) : 0;
	*py = status_top_size(c);
	if (rows > sy)
		*py += (rows - sy) / 2;
	return (1);
}

/*
 * Get the cursor position for a menu. Returns 1 if it is in client
 * coordinates (a centred menu), 0 if it is in window coordinates.
 */
int
menu_get_cursor(struct menu_data *md, struct client *c, u_int *cx, u_int *cy)
{
	u_int	border = (md->border_lines != BOX_LINES_NONE);
	u_int	px = md->px, py = md->py;
	int	centre;

	centre = menu_client_position(md, c, &px, &py);

	*cx = px + 1 + border;
	if (md->choice == -1 || (md->flags & MENU_FILTER))
		*cy = py;
	else
		*cy = py + border + ((u_int)md->choice - md->offset);
	return (centre);
}

struct screen *
menu_screen(struct menu_data *md)
{
	return (&md->s);
}

u_int
menu_width(struct menu_data *md)
{
	u_int	sx, sy;

	menu_data_size(md, &sx, &sy);
	return (sx);
}

u_int
menu_height(struct menu_data *md)
{
	u_int	sx, sy;

	menu_data_size(md, &sx, &sy);
	return (sy);
}

u_int
menu_x(struct menu_data *md)
{
	return (md->px);
}

u_int
menu_y(struct menu_data *md)
{
	return (md->py);
}

int
menu_key(struct client *c, struct menu_data *md, struct key_event *event)
{
	struct menu			*menu = md->menu;
	struct mouse_event		*m = &event->m;
	u_int				 i;
	int				 n = menu->count, old = md->choice;
	int				 move;
	const char			*name = NULL;
	const struct menu_item		*item;
	struct key_event		 saved_event;
	struct cmdq_state		*state;
	enum cmd_parse_status		 status;
	char				*error;
	key_code			 key;
	u_int				 border, top, rows, idx, px, py;
	menu_choice_cb			 cb;

	if (KEYC_IS_MOUSE(event->key)) {
		/*
		 * A mouse move with no button held reports as a release, so
		 * treat it as highlight-only: it must never select or close the
		 * menu, otherwise a menu opened without a button already down
		 * (such as a submenu opened from another menu) would vanish as
		 * soon as the mouse moved over it.
		 */
		move = MOUSE_DRAG(m->b) && MOUSE_RELEASE(m->b);
		if (md->flags & MENU_NOMOUSE) {
			if (MOUSE_BUTTONS(m->b) != MOUSE_BUTTON_1)
				return (1);
			return (0);
		}
		border = (md->border_lines != BOX_LINES_NONE);
		px = md->px;
		py = md->py;
		if (md->flags & MENU_CENTRE)
			menu_client_position(md, c, &px, &py);
		top = py + border;
		if (md->flags & MENU_FILTER) {
			top++;
			rows = menu_filter_rows(md);
			n = md->nshown - md->offset;
			if (n > (int)rows)
				n = rows;
		} else {
			rows = menu_rows(md);
			if (n > (int)rows)
				n = rows;
		}
		if (m->x < px || m->x >= px + menu_width(md) ||
		    m->y < top || m->y >= top + n) {
			if (~md->flags & MENU_STAYOPEN) {
				if (!move && MOUSE_RELEASE(m->b))
					return (1);
			} else {
				if (!MOUSE_RELEASE(m->b) &&
				    !MOUSE_WHEEL(m->b) &&
				    !MOUSE_DRAG(m->b))
					return (1);
			}
			if (md->choice != -1) {
				md->choice = -1;
				server_redraw_window_menu(md->w);
			}
			return (0);
		}
		if (~md->flags & MENU_STAYOPEN) {
			if (!move && MOUSE_RELEASE(m->b))
				goto chosen;
		} else {
			if (!MOUSE_WHEEL(m->b) && !MOUSE_DRAG(m->b))
				goto chosen;
		}
		md->choice = md->offset + m->y - top;
		if (md->choice != old)
			server_redraw_window_menu(md->w);
		return (0);
	}
	if (md->flags & MENU_FILTER) {
		switch (menu_filter_key(md, event->key)) {
		case 0:
			return (0);
		case 1:
			return (1);
		}
		goto chosen;
	}
	/* The amux action dialog opens the project picker on the board's key. */
	if ((md->flags & MENU_TODO_DIALOG) &&
	    todo_dialog_key(c, event->key & ~KEYC_MASK_FLAGS))
		return (1);
	for (i = 0; i < (u_int)n; i++) {
		name = menu->items[i].name;
		if (name == NULL || *name == '-')
			continue;
		key = (event->key & ~KEYC_MASK_FLAGS);
		if (key == (menu->items[i].key & ~KEYC_MASK_FLAGS)) {
			md->choice = i;
			goto chosen;
		}
	}
	switch (event->key & ~KEYC_MASK_FLAGS) {
	case KEYC_BTAB:
	case KEYC_UP:
	case 'k':
		if (old == -1)
			old = 0;
		do {
			if (md->choice == -1 || md->choice == 0)
				md->choice = n - 1;
			else
				md->choice--;
			name = menu->items[md->choice].name;
		} while ((name == NULL || *name == '-') && md->choice != old);
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		return (0);
	case KEYC_BSPACE:
		if (~md->flags & MENU_TAB)
			break;
		return (1);
	case '\011': /* Tab */
		if (~md->flags & MENU_TAB)
			break;
		if (md->choice == n - 1)
			return (1);
		/* FALLTHROUGH */
	case KEYC_DOWN:
	case 'j':
		if (old == -1)
			old = 0;
		do {
			if (md->choice == -1 || md->choice == n - 1)
				md->choice = 0;
			else
				md->choice++;
			name = menu->items[md->choice].name;
		} while ((name == NULL || *name == '-') && md->choice != old);
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		return (0);
	case KEYC_PPAGE:
	case 'b'|KEYC_CTRL:
		if (md->choice < 6)
			md->choice = 0;
		else {
			i = 5;
			while (i > 0) {
				md->choice--;
				name = menu->items[md->choice].name;
				if (md->choice != 0 &&
				    (name != NULL && *name != '-'))
					i--;
				else if (md->choice == 0)
					break;
			}
		}
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		break;
	case KEYC_NPAGE:
		if (md->choice > n - 6) {
			md->choice = n - 1;
			name = menu->items[md->choice].name;
		} else {
			i = 5;
			while (i > 0) {
				md->choice++;
				name = menu->items[md->choice].name;
				if (md->choice != n - 1 &&
				    (name != NULL && *name != '-'))
					i--;
				else if (md->choice == n - 1)
					break;
			}
		}
		while ((name == NULL || *name == '-') && md->choice != 0) {
			md->choice--;
			name = menu->items[md->choice].name;
		}
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		break;
	case 'g':
	case KEYC_HOME:
		md->choice = 0;
		name = menu->items[md->choice].name;
		while ((name == NULL || *name == '-') && md->choice != n - 1) {
			md->choice++;
			name = menu->items[md->choice].name;
		}
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		break;
	case 'G':
	case KEYC_END:
		md->choice = n - 1;
		name = menu->items[md->choice].name;
		while ((name == NULL || *name == '-') && md->choice != 0) {
			md->choice--;
			name = menu->items[md->choice].name;
		}
		menu_keep_choice_visible(md);
		server_redraw_window_menu(md->w);
		break;
	case 'f'|KEYC_CTRL:
		break;
	case '\r':
		goto chosen;
	case '\033': /* Escape */
	case '['|KEYC_CTRL:
	case 'c'|KEYC_CTRL:
	case 'g'|KEYC_CTRL:
	case 'q':
		return (1);
	}
	return (0);

chosen:
	if (md->choice == -1)
		return (1);
	idx = md->choice;
	if (md->flags & MENU_FILTER)
		idx = md->shown[md->choice];
	if (idx >= menu->count)
		return (1);
	item = &menu->items[idx];
	if (item->name == NULL || *item->name == '-') {
		if (md->flags & MENU_STAYOPEN)
			return (0);
		return (1);
	}
	if (md->cb != NULL) {
		cb = md->cb;
		md->cb = NULL;
		cb(md->menu, idx, item->key, md->data);
		return (1);
	}

	if (md->key != KEYC_NONE) {
		memset(&saved_event, 0, sizeof saved_event);
		saved_event.key = md->key;
		memcpy(&saved_event.m, &md->m, sizeof saved_event.m);
		event = &saved_event;
	} else
		event = NULL;
	state = cmdq_new_state(&md->fs, event, 0);
	cmdq_add_format(state, "menu_link", "%s",
	    menu->link != NULL ? menu->link : "");

	status = cmd_parse_and_append(item->command, NULL, c, state, &error);
	if (status == CMD_PARSE_ERROR) {
		cmdq_append(c, cmdq_get_error(error));
		free(error);
	}
	cmdq_free_state(state);

	return (1);
}

void
menu_resize(struct menu_data *md, struct window *w)
{
	u_int	nx, ny, sx, sy;

	if (md == NULL)
		return;

	menu_data_size(md, &sx, &sy);
	if (~md->flags & MENU_CENTRE) {
		nx = md->px;
		ny = md->py;
		if (nx + sx > w->sx) {
			if (w->sx <= sx)
				nx = 0;
			else
				nx = w->sx - sx;
		}
		if (ny + sy > w->sy) {
			if (w->sy <= sy)
				ny = 0;
			else
				ny = w->sy - sy;
		}
		md->px = nx;
		md->py = ny;
	}

	if (screen_size_x(&md->s) != sx || screen_size_y(&md->s) != sy)
		screen_resize(&md->s, sx, sy, 0);

	/* Keep the selected row on screen when the window gets shorter. */
	if (md->flags & MENU_FILTER) {
		if (md->choice != -1 &&
		    (u_int)md->choice >= md->offset + menu_filter_rows(md))
			md->offset = md->choice - menu_filter_rows(md) + 1;
	} else
		menu_keep_choice_visible(md);
}

int
menu_display(struct menu *menu, int flags, int starting_choice,
    struct cmdq_item *item, u_int px, u_int py, struct client *c,
    enum box_lines lines, const char *style, const char *selected_style,
    const char *border_style, struct cmd_find_state *fs, menu_choice_cb cb,
    void *data)
{
	struct menu_data	*md;
	struct key_event	*event = NULL;
	int			 choice;
	const char		*name;
	u_int			 sx, sy;
	struct window		*w;
	struct options		*o;

	if (item != NULL)
		event = cmdq_get_event(item);
	if (fs == NULL || (event != NULL && event->m.valid))
		w = c->session->curw->window;
	else
		w = fs->w;
	if (fs != NULL)
		o = fs->w->options;
	else
		o = w->options;

	if (lines == BOX_LINES_DEFAULT)
		lines = options_get_number(o, "menu-border-lines");
	if (flags & MENU_FILTER)
		menu_get_filter_size(menu, lines, w->sy, &sx, &sy);
	else
		menu_get_scroll_size(menu, lines, w->sy, &sx, &sy);
	if (~flags & MENU_CENTRE) {
		if (sx >= w->sx)
			px = 0;
		else if (px + sx > w->sx)
			px = w->sx - sx;
		if (sy >= w->sy)
			py = 0;
		else if (py + sy > w->sy)
			py = w->sy - sy;
	}
	w->menu_last_px = px;
	w->menu_last_py = py;

	md = xcalloc(1, sizeof *md);
	md->w = w;
	md->flags = flags;
	md->border_lines = lines;
	md->key = KEYC_NONE;

	if (event != NULL) {
		md->key = event->key;
		memcpy(&md->m, &event->m, sizeof md->m);
	}

	if (style != NULL)
		md->style = xstrdup(style);
	if (selected_style != NULL)
		md->selected_style = xstrdup(selected_style);
	if (border_style != NULL)
		md->border_style = xstrdup(border_style);

	if (fs != NULL)
		cmd_find_copy_state(&md->fs, fs);
	else if (cmd_find_from_window(&md->fs, w, 0) != 0)
		cmd_find_clear_state(&md->fs, 0);
	screen_init(&md->s, sx, sy, 0);
	if (~md->flags & MENU_NOMOUSE)
		md->s.mode |= (MODE_MOUSE_ALL|MODE_MOUSE_BUTTON);
	md->s.mode &= ~MODE_CURSOR;

	md->px = px;
	md->py = py;

	md->menu = menu;
	md->choice = -1;

	md->cb = cb;
	md->data = data;

	if (md->flags & MENU_FILTER) {
		md->filter = xstrdup("");
		menu_filter_apply(md);
	}

	if (md->flags & MENU_NOMOUSE) {
		if (starting_choice >= (int)menu->count) {
			starting_choice = menu->count - 1;
			choice = starting_choice + 1;
			for (;;) {
				name = menu->items[choice - 1].name;
				if (name != NULL && *name != '-') {
					md->choice = choice - 1;
					break;
				}
				if (--choice == 0)
					choice = menu->count;
				if (choice == starting_choice + 1)
					break;
			}
		} else if (starting_choice >= 0) {
			choice = starting_choice;
			for (;;) {
				name = menu->items[choice].name;
				if (name != NULL && *name != '-') {
					md->choice = choice;
					break;
				}
				if (++choice == (int)menu->count)
					choice = 0;
				if (choice == starting_choice)
					break;
			}
		}
	}

	if (~md->flags & MENU_FILTER)
		menu_keep_choice_visible(md);

	menu_close(md->w);
	md->w->menu = md;

	redraw_invalidate_scene(md->w);
	window_update_focus(md->w);
	server_redraw_window(md->w);
	return (0);
}
