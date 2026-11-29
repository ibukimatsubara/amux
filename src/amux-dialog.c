/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * A dialog in the middle of the client's terminal: a menu, with MENU_FILTER
 * one that filters its items as the user types.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "todo.h"

/* Item names and titles are drawn as formats, so keep # from starting one. */
static char *
amux_dialog_escape(const char *text)
{
	const char	*cp;
	char		*out;
	u_int		 j = 0;

	out = xmalloc(2 * strlen(text) + 1);
	for (cp = text; *cp != '\0'; cp++) {
		if (*cp == '#')
			out[j++] = '#';
		out[j++] = *cp;
	}
	out[j] = '\0';
	return (out);
}

/*
 * The dialog's styles are laid over tmux's menu styles, where default is the
 * menu's colour, not the terminal's: a role left at default is terminal here.
 */
static const char *
amux_dialog_colour(enum todo_colour_role role)
{
	const char	*colour = todo_colour(role);

	return (strcmp(colour, "default") == 0 ? "terminal" : colour);
}

/*
 * Open the dialog on the item choice. An item starting with - can not be
 * chosen and an empty one is a line. The callback gets the index of the
 * chosen item in items, or UINT_MAX if the dialog is closed without a choice.
 */
void
amux_dialog_open(struct client *c, const char *title, char **items, u_int n,
    int flags, int choice, menu_choice_cb cb, void *data)
{
	struct window		*w = c->session->curw->window;
	struct menu		*menu;
	struct menu_item	*item;
	enum box_lines		 lines;
	char			*name, *style, *selected_style, *border_style;
	u_int			 i, limit, width;

	lines = options_get_number(w->options, "menu-border-lines");

	/*
	 * Items keep their whole text so the filter matches all of it, but the
	 * dialog is narrowed so the border (4 columns, or 2 without) and a
	 * column on each side fit in the terminal; drawing cuts the rows to it.
	 * menu_add_item would cut the text itself, so items are added here.
	 */
	limit = (lines == BOX_LINES_NONE) ? 4 : 6;
	limit = (c->tty.sx > limit) ? c->tty.sx - limit : 1;

	name = amux_dialog_escape(title);
	menu = menu_create(name);
	free(name);
	menu->items = xcalloc(n == 0 ? 1 : n, sizeof *menu->items);
	for (i = 0; i < n; i++) {
		item = &menu->items[menu->count++];
		item->key = KEYC_NONE;
		if (*items[i] == '\0')
			continue;
		item->name = amux_dialog_escape(items[i]);
		width = format_width(item->name);
		if (*item->name == '-')
			width--;
		if (width > menu->width)
			menu->width = width;
	}
	if (menu->width > limit)
		menu->width = limit;
	menu->item_width = menu->width;

	xasprintf(&style, "fg=%s,bg=terminal",
	    amux_dialog_colour(TODO_ROLE_TEXT));
	xasprintf(&selected_style, "fg=%s,bg=%s",
	    amux_dialog_colour(TODO_ROLE_TEXT),
	    amux_dialog_colour(TODO_ROLE_SELECTION_BG));
	xasprintf(&border_style, "fg=%s,bg=terminal",
	    amux_dialog_colour(TODO_ROLE_ACCENT));
	menu_display(menu, flags | MENU_CENTRE, choice, NULL, 0, 0, c, lines,
	    style, selected_style, border_style, NULL, cb, data);
	free(style);
	free(selected_style);
	free(border_style);
}
