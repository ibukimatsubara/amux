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
	struct menu_item	 item = { NULL, KEYC_NONE, NULL };
	enum box_lines		 lines;
	const char		*cp;
	char			*name, *trimmed;
	u_int			 i, j, sx, sy, px, py, wx, wy, limit;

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
	 * Shorten items so the border (4 columns, or 2 without) and a column
	 * on each side of the dialog fit in the window.
	 */
	limit = (lines == BOX_LINES_NONE) ? 4 : 6;
	limit = (wx > limit) ? wx - limit : 1;

	menu = menu_create(title);
	for (i = 0; i < n; i++) {
		/* Menu items are formats, so keep # from starting one. */
		name = xmalloc(2 * strlen(items[i]) + 1);
		for (cp = items[i], j = 0; *cp != '\0'; cp++) {
			if (*cp == '#')
				name[j++] = '#';
			name[j++] = *cp;
		}
		name[j] = '\0';
		trimmed = format_trim_left(name, limit);
		item.name = trimmed;
		menu_add_item(menu, &item, NULL, c, NULL);
		free(trimmed);
		free(name);
	}

	menu_get_filter_size(menu, lines, &sx, &sy);
	px = (sx < wx) ? (wx - sx) / 2 : 0;
	py = (sy < wy) ? (wy - sy) / 2 : 0;
	menu_display(menu, MENU_FILTER, 0, NULL, px, py, c, lines, NULL, NULL,
	    NULL, NULL, cb, data);
}
