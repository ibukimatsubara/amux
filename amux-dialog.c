/*
 * A dialog in the middle of the client's window: a menu that filters its
 * items as the user types.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"

/*
 * Open the dialog. The callback gets the index of the chosen item in items,
 * or UINT_MAX if the dialog is closed without a choice.
 */
void
amux_dialog_open(struct client *c, const char *title, char **items, u_int n,
    menu_choice_cb cb, void *data)
{
	struct window		*w = c->session->curw->window;
	struct menu		*menu;
	struct menu_item	*item;
	enum box_lines		 lines;
	const char		*cp;
	char			*name;
	u_int			 i, j, sx, sy, px, py, wx, wy, limit, width;

	/* A window that has just been made may not have its final size yet. */
	if (w->flags & WINDOW_RESIZE) {
		wx = w->new_sx;
		wy = w->new_sy;
	} else {
		wx = w->sx;
		wy = w->sy;
	}
	lines = options_get_number(w->options, "menu-border-lines");

	/*
	 * Items keep their whole text so the filter matches all of it, but the
	 * dialog is narrowed so the border (4 columns, or 2 without) and a
	 * column on each side fit in the window; drawing cuts the rows to it.
	 * menu_add_item would cut the text itself, so items are added here.
	 */
	limit = (lines == BOX_LINES_NONE) ? 4 : 6;
	limit = (wx > limit) ? wx - limit : 1;

	menu = menu_create(title);
	menu->items = xcalloc(n == 0 ? 1 : n, sizeof *menu->items);
	for (i = 0; i < n; i++) {
		/* Item names are drawn as formats, so keep # from starting one. */
		name = xmalloc(2 * strlen(items[i]) + 1);
		for (cp = items[i], j = 0; *cp != '\0'; cp++) {
			if (*cp == '#')
				name[j++] = '#';
			name[j++] = *cp;
		}
		name[j] = '\0';
		item = &menu->items[menu->count++];
		item->name = name;
		item->key = KEYC_NONE;
		if ((width = format_width(name)) > menu->width)
			menu->width = width;
	}
	if (menu->width > limit)
		menu->width = limit;
	menu->item_width = menu->width;

	menu_get_filter_size(menu, lines, wy, &sx, &sy);
	px = (sx < wx) ? (wx - sx) / 2 : 0;
	py = (sy < wy) ? (wy - sy) / 2 : 0;
	menu_display(menu, MENU_FILTER, 0, NULL, px, py, c, lines, NULL, NULL,
	    NULL, NULL, cb, data);
}
