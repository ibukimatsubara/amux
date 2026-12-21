/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * The settings.json file, the themes, and the settings screen.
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

static const char *todo_role_names[TODO_ROLE_COUNT] = {
	"text",
	"text_dim",
	"separator",
	"selection_bg",
	"accent",
	"active",
	"attention",
	"error",
	"ok",
	"idle",
	"by_agent",
	"by_card",
	"by_schedule"
};

/* Built-in themes: text, text_dim, separator, selection_bg, accent, active,
 * attention, error, ok, idle, by_agent, by_card, by_schedule. terminal uses
 * only the terminal's own colours. */
static const struct {
	const char	*name;
	const char	*colours[TODO_ROLE_COUNT];
} todo_themes[] = {
	{ "github-dark", { "#e6edf3", "#7d8590", "#30363d", "#1f2a3a",
	    "#2f81f7", "#58a6ff", "#d29922", "#f85149", "#3fb950",
	    "#7d8590", "#d2a8ff", "#f778ba", "#ffa657" } },
	{ "tokyo-night", { "#c0caf5", "#565f89", "#292e42", "#283457",
	    "#7aa2f7", "#7dcfff", "#e0af68", "#f7768e", "#9ece6a",
	    "#565f89", "#bb9af7", "#ff007c", "#ff9e64" } },
	{ "catppuccin-mocha", { "#cdd6f4", "#6c7086", "#313244", "#45475a",
	    "#cba6f7", "#89b4fa", "#f9e2af", "#f38ba8", "#a6e3a1",
	    "#6c7086", "#cba6f7", "#f5c2e7", "#fab387" } },
	{ "nord", { "#eceff4", "#7b88a1", "#434c5e", "#3b4252",
	    "#88c0d0", "#81a1c1", "#ebcb8b", "#bf616a", "#a3be8c",
	    "#7b88a1", "#b48ead", "#ebcb8b", "#d08770" } },
	{ "gruvbox-dark", { "#ebdbb2", "#928374", "#3c3836", "#504945",
	    "#fe8019", "#83a598", "#fabd2f", "#fb4934", "#b8bb26",
	    "#928374", "#d3869b", "#fabd2f", "#d65d0e" } },
	{ "dracula", { "#f8f8f2", "#6272a4", "#44475a", "#44475a",
	    "#bd93f9", "#8be9fd", "#f1fa8c", "#ff5555", "#50fa7b",
	    "#6272a4", "#bd93f9", "#ff79c6", "#ffb86c" } },
	{ "charcoal", { "#c4c4c4", "#6b6b6b", "#2a2a2a", "#2e2e2e",
	    "#e0e0e0", "#6cb6ff", "#e5c07b", "#ff6b6b", "#7ee787",
	    "#6b6b6b", "#c792ea", "#ff8fbc", "#ffa657" } },
	{ "solarized-dark", { "#93a1a1", "#586e75", "#0a4352", "#073642",
	    "#268bd2", "#2aa198", "#b58900", "#dc322f", "#859900",
	    "#586e75", "#6c71c4", "#d33682", "#cb4b16" } },
	{ "rose-pine", { "#e0def4", "#6e6a86", "#26233a", "#2a2738",
	    "#ebbcba", "#c4a7e7", "#f6c177", "#eb6f92", "#9ccfd8",
	    "#6e6a86", "#ebbcba", "#31748f", "#f6c177" } },
	{ "kanagawa", { "#dcd7ba", "#727169", "#2a2a37", "#2d4f67",
	    "#7e9cd8", "#7fb4ca", "#e6c384", "#ff5d62", "#98bb6c",
	    "#727169", "#957fb8", "#d27e99", "#ffa066" } },
	{ "terminal", { "default", "colour8", "colour8", "colour8",
	    "colour6", "colour4", "colour3", "colour1", "colour2",
	    "colour8", "colour5", "colour6", "colour11" } }
};

#define TODO_THEME_DEFAULT "github-dark"

static char *todo_role_colour[TODO_ROLE_COUNT];

static const enum todo_message todo_settings_categories[TODO_SETTINGS_COUNT] = {
	MSG_CAT_DISPLAY,
	MSG_CAT_PROJECTS,
	MSG_CAT_SCHEDULES,
	MSG_CAT_SNIPPETS,
	MSG_CAT_KEYS
};

#define TODO_SETTINGS_LEFT 20

enum todo_settings_kind {
	TODO_SETTINGS_HEADING,
	TODO_SETTINGS_THEME,
	TODO_SETTINGS_WIDTH,
	TODO_SETTINGS_AGENT,
	TODO_SETTINGS_AGENT_MODEL,
	TODO_SETTINGS_AGENT_EFFORT,
	TODO_SETTINGS_DONE_HOURS,
	TODO_SETTINGS_DONE_LIMIT,
	TODO_SETTINGS_TITLE_LINES,
	TODO_SETTINGS_DATE,
	TODO_SETTINGS_CARD_ICONS,
	TODO_SETTINGS_LANGUAGE,
	TODO_SETTINGS_PROJECT,
	TODO_SETTINGS_SCHEDULE,
	TODO_SETTINGS_SCHEDULE_PROJECT,
	TODO_SETTINGS_SCHEDULE_AGENT,
	TODO_SETTINGS_SCHEDULE_MODEL,
	TODO_SETTINGS_SCHEDULE_EFFORT,
	TODO_SETTINGS_SCHEDULE_PROMPT,
	TODO_SETTINGS_SEPARATOR,
	TODO_SETTINGS_SNIPPET,
	TODO_SETTINGS_SNIPPET_AGENT,
	TODO_SETTINGS_SNIPPET_MODEL,
	TODO_SETTINGS_SNIPPET_EFFORT,
	TODO_SETTINGS_KEY
};

struct todo_settings_row {
	enum todo_settings_kind	 kind;
	char			*label;
	char			*value;	/* what Enter changes */
	u_int			 index;	/* project, schedule or snippet */
};

enum todo_settings_target {
	TODO_TARGET_DEFAULT,
	TODO_TARGET_SCHEDULE,
	TODO_TARGET_SNIPPET
};

/* A choice from a schedule's or snippet's agent, model or effort list. */
struct todo_settings_choice {
	struct client	*c;
	enum todo_settings_target target;
	u_int		 index;
	u_int		 nsnippets;	/* the snippets when the list opened */
	int		 is_agent;
	int		 is_effort;
	char		*name;	/* the schedule's name when the list opened */
	char		*text;	/* the snippet's text when the list opened */
	char		*model;	/* the target's model when an effort list opened */
	enum todo_agent	 agent;	/* the agent when a model list opened */
	char		*value;	/* the chosen agent, model or effort, NULL for 既定 */
	char		**values;
	u_int		 n;
};

/*
 * The shortcut key list: a scene heading (no action and no key), or an
 * operation with the keys of its action or a fixed key.
 */
static const struct todo_key_row {
	enum todo_message	 text;
	enum todo_action	 action;
	const char		*key;
} todo_key_rows[] = {
	{ MSG_KEY_BOARD, TODO_ACTION_COUNT, NULL },
	{ MSG_KEY_OPEN, TODO_ACTION_OPEN, NULL },
	{ MSG_KEY_FULL, TODO_ACTION_FULL, NULL },
	{ MSG_KEY_BROWSE, TODO_ACTION_BROWSE, NULL },
	{ MSG_KEY_MENU, TODO_ACTION_MENU, NULL },
	{ MSG_KEY_ADD, TODO_ACTION_ADD, NULL },
	{ MSG_KEY_QUICK, TODO_ACTION_QUICK, NULL },
	{ MSG_KEY_SETTINGS, TODO_ACTION_SETTINGS, NULL },
	{ MSG_KEY_REFRESH, TODO_ACTION_REFRESH, NULL },
	{ MSG_KEY_PROJECT, TODO_ACTION_PROJECT, NULL },
	{ MSG_KEY_PREV_PROJECT, TODO_ACTION_PROJECT_PREVIOUS, NULL },
	{ MSG_KEY_NEXT_PROJECT, TODO_ACTION_PROJECT_NEXT, NULL },
	{ MSG_KEY_CYCLE, TODO_ACTION_CYCLE, NULL },
	{ MSG_KEY_DOWN, TODO_ACTION_DOWN, NULL },
	{ MSG_KEY_UP, TODO_ACTION_UP, NULL },
	{ MSG_KEY_LEFT, TODO_ACTION_LEFT, NULL },
	{ MSG_KEY_RIGHT, TODO_ACTION_RIGHT, NULL },
	{ MSG_KEY_NEXT, TODO_ACTION_NEXT, NULL },
	{ MSG_KEY_QUIT, TODO_ACTION_QUIT, NULL },
	{ MSG_KEY_ACTIONS, TODO_ACTION_COUNT, NULL },
	{ MSG_KEY_DOWN, TODO_ACTION_DOWN, NULL },
	{ MSG_KEY_UP, TODO_ACTION_UP, NULL },
	{ MSG_KEY_OPEN, TODO_ACTION_OPEN, NULL },
	{ MSG_KEY_BACK, TODO_ACTION_COUNT, "Escape" },
	{ MSG_KEY_SETTINGS_SCREEN, TODO_ACTION_COUNT, NULL },
	{ MSG_KEY_DOWN, TODO_ACTION_DOWN, NULL },
	{ MSG_KEY_UP, TODO_ACTION_UP, NULL },
	{ MSG_KEY_LEFT, TODO_ACTION_LEFT, NULL },
	{ MSG_KEY_RIGHT, TODO_ACTION_RIGHT, NULL },
	{ MSG_KEY_OPEN, TODO_ACTION_OPEN, NULL },
	{ MSG_KEY_BACK, TODO_ACTION_COUNT, "Escape" },
	{ MSG_KEY_EDIT_SCHEDULE, TODO_ACTION_COUNT, "e" },
	{ MSG_KEY_ADD_SCHEDULE, TODO_ACTION_COUNT, "a" },
	{ MSG_KEY_ADD_SNIPPET, TODO_ACTION_COUNT, "a" },
	{ MSG_KEY_EDIT_SNIPPET, TODO_ACTION_OPEN, NULL },
	{ MSG_KEY_DELETE_SNIPPET, TODO_ACTION_COUNT, "d" },
	{ MSG_KEY_CONVERSATIONS, TODO_ACTION_COUNT, NULL },
	{ MSG_KEY_BACK, TODO_ACTION_BACK, NULL }
};

static const u_int todo_width_presets[] = { 50, 60, 67, 75, 85 };

static const u_int todo_done_hours_presets[] = { 1, 6, 12, 24, 48, 0 };

static const u_int todo_done_limit_presets[] = { 5, 10, 20, 50, 0 };

static const char *todo_date_format_names[] = { "md", "relative", "iso" };

/* What the settings screen changed and is still to write to settings.json. */
#define TODO_SAVE_THEME 0x1

#define TODO_SAVE_WIDTH 0x2

#define TODO_SAVE_AGENT 0x4

#define TODO_SAVE_DONE_HOURS 0x8

#define TODO_SAVE_DONE_LIMIT 0x10

#define TODO_SAVE_SNIPPETS 0x20

#define TODO_SAVE_TITLE_LINES 0x40

#define TODO_SAVE_LANGUAGE 0x80

#define TODO_SAVE_MODEL 0x100

#define TODO_SAVE_EFFORT 0x200
#define TODO_SAVE_CARD_ICONS 0x400

#define TODO_SAVE_DATE_FORMAT 0x800

/* The snippet a prompt adds, or the place of the one it edits. */
struct todo_snippet_edit {
	u_int		 index;
	int		 add;
};

static int			 todo_save_flags;

struct event		 todo_save_timer;

/* Set while settings.json cannot be read; the settings in use are older. */
int				 todo_settings_broken;

/* How settings.json looked when it was last read, to see it change. */
struct todo_settings_stamp {
	int	exists;
	dev_t	dev;
	ino_t	ino;
	off_t	size;
	time_t	mtime;
	time_t	ctime;
};

static struct todo_settings_stamp todo_settings_seen;

/*
 * Set when settings.json was read in the second it was last changed, so a
 * write later in that second at the same size would leave the same stamp.
 */
static int			 todo_settings_racy;

static struct event		 todo_settings_watch;

/* The theme names the theme row cycles, held onto between Enters. */
static char			**todo_theme_list;

static u_int			 todo_theme_count;

/*
 * A schedule being edited in $EDITOR: the temporary file the editor opens,
 * its original contents (to tell an edit from an unchanged file), the place of
 * the schedule it replaces, whether it is a new schedule to add, and whether
 * it edits only the schedule's prompt.
 */
struct todo_schedule_edit {
	struct client	*c;
	char		*path;
	char		*text;
	u_int		 index;
	int		 add;
	int		 prompt;
};

/* The JSON of the skeleton added schedules start from. */
static const char *todo_schedule_templates[LANG_COUNT] = {
	[LANG_EN] =
"{\n"
"  \"name\": \"New schedule\",\n"
"  \"projects\": [],\n"
"  \"trigger\": {\"daily\": \"09:00\"},\n"
"  \"prompt\": \"\"\n"
"}\n",
	[LANG_JA] =
"{\n"
"  \"name\": \"新しいスケジュール\",\n"
"  \"projects\": [],\n"
"  \"trigger\": {\"daily\": \"09:00\"},\n"
"  \"prompt\": \"\"\n"
"}\n"
};

static void	todo_settings_defaults(void);
static void	todo_settings_parse(struct json_node *);
static void	todo_settings_add_snippet(char *, int, enum todo_agent, char *,
		    char *);
static char	*todo_settings_read(int *);
static int
todo_theme_builtin(const char *name);
static void	todo_theme_defaults(void);
static void	todo_theme_parse(struct json_node *);
static void	todo_theme_load(struct client *);
static void	todo_unbind_keys(void);
static void
todo_bind_key(enum todo_action action, key_code key);
static void	todo_bind_keys(void);
static void
todo_theme_names_free(void);
static void
todo_settings_add(struct todo_settings_row **rows, u_int *n,
    enum todo_settings_kind kind, char *label, char *value, u_int index);
static void
todo_settings_free(struct todo_settings_row *rows, u_int n);
static struct todo_project *todo_settings_project(struct client *c);
static char *
todo_action_keys(enum todo_action action);
static u_int
todo_settings_rows(u_int category, struct client *c,
    struct todo_settings_row **rowsp);
static int
todo_settings_selectable(const struct todo_settings_row *row);
static void
todo_settings_clamp(struct client *c, struct todo_settings_row *rows, u_int n);
static void
todo_save_soon(int flag);
static int
todo_name_cmp(const void *a, const void *b);
static const char *todo_theme_current(void);
static char **
todo_theme_names(u_int *countp);
static void
todo_settings_next_theme(struct client *c);
static void
todo_settings_next_width(void);
static void
todo_settings_next_agent(void);
static void
todo_settings_next_done_hours(void);
static void
todo_settings_next_done_limit(void);
static void
todo_settings_next_title_lines(void);
static void
todo_settings_next_date_format(void);
static void
todo_settings_next_card_icons(void);
static void
todo_settings_next_language(void);
static char *
todo_schedule_temp(const char *text);
static void
todo_schedule_edit_done(char *buf, __unused size_t len, void *data);
static enum cmd_retval
todo_schedule_edit_start(__unused struct cmdq_item *item, void *data);
static void
todo_schedule_edit(struct client *c, u_int index, int add, int prompt);
static void
todo_settings_move_project(struct client *c, int delta);
static void
todo_settings_agent_dir_prompt(struct client *, u_int);
static enum cmd_retval
todo_close_session_callback(__unused struct cmdq_item *item, void *data);
static enum prompt_result
todo_settings_remove_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key);
static void
todo_settings_remove(struct client *c);
static void
todo_settings_change(struct client *c, struct todo_settings_row *row);
static void
todo_settings_snippet_prompt(struct client *c, u_int index, int add);
static void
todo_settings_remove_snippet(u_int index);
static enum todo_agent
todo_settings_agent(enum todo_settings_target, u_int);
static const char *
todo_settings_model(enum todo_settings_target, u_int);
static const char *
todo_settings_effort(enum todo_settings_target, u_int);
static void
todo_settings_snippet_set_agent(u_int, enum todo_agent, int);
static void
todo_settings_snippet_set_model(u_int, const char *);
static void
todo_settings_snippet_set_effort(u_int, const char *);
static void
todo_settings_open_agent(struct client *, enum todo_settings_target, u_int);
static void
todo_settings_open_model(struct client *, enum todo_settings_target, u_int);
static void
todo_settings_open_effort(struct client *, enum todo_settings_target, u_int);
static char *
todo_settings_model_label(enum todo_settings_target, u_int);
static char *
todo_settings_effort_label(enum todo_settings_target, u_int);
static char *
todo_settings_string(const char *);
static void
todo_settings_save_string(struct json_node *, const char *, const char *);
static void
todo_settings_set_model(const char *);
static enum cmd_retval
todo_settings_choice_apply(__unused struct cmdq_item *, void *);
static void
todo_settings_choice_callback(struct menu *, u_int, key_code, void *);
static void
todo_settings_choice_free(struct todo_settings_choice *);
static char *
todo_settings_schedule_name(u_int);

/*
 * The language with no setting: the first of LC_ALL, LC_MESSAGES and LANG
 * that is not empty, Japanese when it starts with "ja", English otherwise.
 */
static enum todo_language
todo_settings_locale_language(void)
{
	static const char	*names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
	const char		*value;
	u_int			 i;

	for (i = 0; i < nitems(names); i++) {
		value = getenv(names[i]);
		if (value == NULL || *value == '\0')
			continue;
		return (strncmp(value, "ja", 2) == 0 ? LANG_JA : LANG_EN);
	}
	return (LANG_EN);
}

static void
todo_webhook_filter_free(char **filter)
{
	u_int	i;

	if (filter == NULL)
		return;
	for (i = 0; filter[i] != NULL; i++)
		free(filter[i]);
	free(filter);
}

static void
todo_webhooks_free(struct todo_webhook *hooks, u_int count)
{
	u_int	i;

	for (i = 0; i < count; i++) {
		free(hooks[i].url);
		todo_webhook_filter_free(hooks[i].projects);
		todo_webhook_filter_free(hooks[i].kinds);
		todo_webhook_filter_free(hooks[i].events);
	}
	free(hooks);
}

static int
todo_webhook_filter(struct json_node *node, char ***filter,
    const char *const *choices, u_int nchoices)
{
	struct json_node	*array, *item;
	const char		*value;
	char			*text;
	u_int			 i, n = 0;

	if (json_get_array(node, &array) != 0)
		return (-1);
	/* NULL means unrestricted; an empty list matches nothing. */
	*filter = xcalloc(1, sizeof **filter);
	for (item = json_array_first(array); item != NULL;
	    item = json_array_next(item)) {
		if (json_get_string(item, &value) != 0 || *value == '\0')
			return (-1);
		text = json_decode_string(value);
		if (choices != NULL) {
			for (i = 0; i < nchoices; i++) {
				if (strcmp(text, choices[i]) == 0)
					break;
			}
			if (i == nchoices) {
				free(text);
				return (-1);
			}
		}
		*filter = xreallocarray(*filter, n + 2, sizeof **filter);
		(*filter)[n++] = text;
		(*filter)[n] = NULL;
	}
	return (0);
}

static int
todo_webhook_parse(struct json_node *node, struct todo_webhook *hook)
{
	static const char *const events[] = {
		"waiting", "replied", "review_waiting", "fix_waiting",
		"merge_waiting"
	};
	struct json_node	*object, *field;
	const char		*key, *value, *host, *at;
	int			 result;

	if (json_get_string(node, &value) != 0) {
		if (json_get_object(node, &object) != 0 ||
		    json_find_string(object, "url", &value, NULL) != 0)
			return (-1);
		for (field = json_object_first(object); field != NULL;
		    field = json_object_next(field)) {
			key = json_get_key(field);
			if (strcmp(key, "url") == 0)
				continue;
			if (strcmp(key, "projects") == 0)
				result = todo_webhook_filter(field,
				    &hook->projects, NULL, 0);
			else if (strcmp(key, "kinds") == 0)
				result = todo_webhook_filter(field,
				    &hook->kinds, todo_card_kind_names,
				    nitems(todo_card_kind_names));
			else if (strcmp(key, "events") == 0)
				result = todo_webhook_filter(field,
				    &hook->events, events, nitems(events));
			else
				return (-1);
			if (result != 0)
				return (-1);
		}
	}
	hook->url = json_decode_string(value);
	if (strncmp(hook->url, "http://", 7) == 0)
		host = hook->url + 7;
	else if (strncmp(hook->url, "https://", 8) == 0)
		host = hook->url + 8;
	else
		return (-1);
	if (strpbrk(host, " \t\r\n\v\f") != NULL)
		return (-1);
	at = memchr(host, '@', strcspn(host, "/?#"));
	if (at != NULL)
		host = at + 1;
	if (*host == '\0' || strchr(":/?#", *host) != NULL)
		return (-1);
	return (0);
}

static int
todo_webhooks_parse(struct json_node *root, struct todo_webhook **hooks,
    u_int *count)
{
	struct json_node	*node, *array, *item;
	struct todo_webhook	*hook;

	if ((node = json_find(root, "webhooks")) == NULL)
		return (0);
	if (json_get_array(node, &array) != 0)
		return (-1);
	for (item = json_array_first(array); item != NULL;
	    item = json_array_next(item)) {
		*hooks = xreallocarray(*hooks, *count + 1, sizeof **hooks);
		hook = &(*hooks)[(*count)++];
		memset(hook, 0, sizeof *hook);
		if (todo_webhook_parse(item, hook) != 0)
			return (-1);
	}
	return (0);
}

static void
todo_settings_defaults(void)
{
	u_int	i, j;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		for (j = 0; j < TODO_KEYS_MAX; j++) {
			if (todo_action_defaults[i][j] == NULL)
				todo_settings.keys[i][j] = KEYC_NONE;
			else {
				todo_settings.keys[i][j] = key_string_lookup_string(
				    todo_action_defaults[i][j]);
			}
		}
	}
	todo_settings.width_percent = TODO_WIDTH_DEFAULT;
	todo_settings.title_lines = 1;
	todo_settings.date_format = TODO_DATE_MD;
	todo_settings.card_icons = TODO_CARD_ICONS_NERD;
	todo_settings.agent = TODO_AGENT_CLAUDE;
	free(todo_settings.model);
	todo_settings.model = NULL;
	free(todo_settings.effort);
	todo_settings.effort = NULL;
	todo_settings.language = todo_settings_locale_language();
	todo_settings.done_hours = 6;
	todo_settings.done_limit = 10;
	free(todo_settings.theme);
	todo_settings.theme = NULL;
	for (i = 0; i < todo_settings.nsnippets; i++) {
		free(todo_settings.snippets[i].text);
		free(todo_settings.snippets[i].model);
		free(todo_settings.snippets[i].effort);
	}
	free(todo_settings.snippets);
	todo_settings.snippets = NULL;
	todo_settings.nsnippets = 0;
	todo_webhooks_free(todo_settings.webhooks, todo_settings.nwebhooks);
	todo_settings.webhooks = NULL;
	todo_settings.nwebhooks = 0;
	for (i = 0; i < todo_settings.nstarted_by_colours; i++) {
		free(todo_settings.started_by_colours[i].name);
		free(todo_settings.started_by_colours[i].colour);
	}
	free(todo_settings.started_by_colours);
	todo_settings.started_by_colours = NULL;
	todo_settings.nstarted_by_colours = 0;
	free(todo_settings.claude_command);
	todo_settings.claude_command = NULL;
	for (i = 0; i < todo_settings.nclaude_models; i++) {
		free((void *)todo_settings.claude_models[i].id);
		free((void *)todo_settings.claude_models[i].name);
		free((void *)todo_settings.claude_models[i].description);
	}
	free(todo_settings.claude_models);
	todo_settings.claude_models = NULL;
	todo_settings.nclaude_models = 0;
}

static void
todo_settings_parse(struct json_node *root)
{
	struct json_node	*keys, *snippets, *colours, *member;
	struct json_node	*models, *node;
	struct todo_model	*entry;
	struct todo_started_colour *started;
	enum todo_agent		 agent;
	const char		*value, *id, *shown;
	key_code		 key;
	char			*copy, *cp, *text, *decoded, *name, *desc;
	char			*model, *effort, *colour;
	int64_t			 width, number, title_lines;
	int			 agent_set, parsed;
	u_int			 i, j;

	if (json_find_object(root, "keys", &keys, NULL) == 0) {
		for (i = 0; i < TODO_ACTION_COUNT; i++) {
			if (json_find_string(keys, todo_action_names[i],
			    &value, NULL) != 0)
				continue;
			for (j = 0; j < TODO_KEYS_MAX; j++)
				todo_settings.keys[i][j] = KEYC_NONE;
			copy = xstrdup(value);
			j = 0;
			for (cp = strsep(&copy, " \t"); cp != NULL;
			    cp = strsep(&copy, " \t")) {
				if (*cp == '\0')
					continue;
				if (j == TODO_KEYS_MAX)
					break;
				key = key_string_lookup_string(cp);
				if (key == KEYC_UNKNOWN || key == KEYC_NONE)
					continue;
				todo_settings.keys[i][j++] = key;
			}
			free(copy);
		}
	}
	if (json_find_number(root, "todo_width_percent", &width, NULL) == 0 &&
	    width >= 1 && width <= 100)
		todo_settings.width_percent = (u_int)width;
	if (json_find_number(root, "todo_done_hours", &number, NULL) == 0 &&
	    number >= 0 && number <= UINT_MAX)
		todo_settings.done_hours = (u_int)number;
	if (json_find_number(root, "todo_done_limit", &number, NULL) == 0 &&
	    number >= 0 && number <= UINT_MAX)
		todo_settings.done_limit = (u_int)number;
	if (json_find_number(root, "card_title_lines", &title_lines, NULL) == 0 &&
	    title_lines >= 1 && title_lines <= 3)
		todo_settings.title_lines = (u_int)title_lines;
	if (json_find_string(root, "date_format", &value, NULL) == 0) {
		for (i = 0; i < nitems(todo_date_format_names); i++) {
			if (strcmp(value, todo_date_format_names[i]) == 0) {
				todo_settings.date_format =
				    (enum todo_date_format)i;
				break;
			}
		}
	}
	if (json_find_string(root, "card_icons", &value, NULL) == 0) {
		if (strcmp(value, "nerd") == 0)
			todo_settings.card_icons = TODO_CARD_ICONS_NERD;
		else if (strcmp(value, "none") == 0)
			todo_settings.card_icons = TODO_CARD_ICONS_NONE;
	}
	if (json_find_string(root, "theme", &value, NULL) == 0) {
		free(todo_settings.theme);
		todo_settings.theme = json_decode_string(value);
	}
	if (json_find_string(root, "agent", &value, NULL) == 0) {
		for (i = 0; i < TODO_AGENT_COUNT; i++) {
			if (strcmp(value, todo_agent_names[i]) == 0) {
				todo_settings.agent = (enum todo_agent)i;
				break;
			}
		}
	}
	if (json_find_string(root, "agent_model", &value, NULL) == 0)
		todo_settings.model = todo_settings_string(value);
	if (json_find_string(root, "agent_effort", &value, NULL) == 0)
		todo_settings.effort = todo_settings_string(value);
	if (json_find_string(root, "language", &value, NULL) == 0) {
		if (strcmp(value, "ja") == 0)
			todo_settings.language = LANG_JA;
		else if (strcmp(value, "en") == 0)
			todo_settings.language = LANG_EN;
	}
	if (json_find_array(root, "snippets", &snippets, NULL) == 0) {
		for (member = json_array_first(snippets); member != NULL;
		    member = json_array_next(member)) {
			if (json_get_string(member, &value) == 0) {
				text = json_decode_string(value);
				if (*text == '\0') {
					free(text);
					continue;
				}
				todo_settings_add_snippet(text, 0,
				    TODO_AGENT_CLAUDE, NULL, NULL);
				continue;
			}
			if (json_find_string(member, "text", &value, NULL) != 0)
				continue;
			text = json_decode_string(value);
			if (*text == '\0') {
				free(text);
				continue;
			}
			agent_set = 0;
			agent = TODO_AGENT_CLAUDE;
			if (json_find_string(member, "agent", &value,
			    NULL) == 0) {
				for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
					if (strcmp(value, todo_agent_names[
					    schedule_agents[i]]) == 0) {
						agent = schedule_agents[i];
						agent_set = 1;
						break;
					}
				}
			}
			model = effort = NULL;
			if (agent_set) {
				if (json_find_string(member, "model", &value,
				    NULL) == 0 && *value != '\0')
					model = json_decode_string(value);
				if (json_find_string(member, "effort", &value,
				    NULL) == 0 && *value != '\0')
					effort = json_decode_string(value);
			}
			todo_settings_add_snippet(text, agent_set, agent,
			    model, effort);
		}
	}
	if (json_find_object(root, "started_by_colors", &colours, NULL) == 0) {
		for (member = json_object_first(colours); member != NULL;
		    member = json_object_next(member)) {
			if (json_get_string(member, &value) != 0)
				continue;
			colour = json_decode_string(value);
			parsed = colour_fromstring(colour);
			free(colour);
			if (parsed == -1)
				continue;
			/* A name like "light sky blue" would split a style. */
			colour = xstrdup(colour_tostring(parsed));
			name = json_decode_string(json_get_key(member));
			todo_settings.started_by_colours = xreallocarray(
			    todo_settings.started_by_colours,
			    todo_settings.nstarted_by_colours + 1,
			    sizeof *todo_settings.started_by_colours);
			started = &todo_settings.started_by_colours[
			    todo_settings.nstarted_by_colours++];
			started->name = name;
			started->colour = colour;
		}
	}
	if (json_find_string(root, "claude_command", &value, NULL) == 0) {
		free(todo_settings.claude_command);
		todo_settings.claude_command = json_decode_string(value);
		if (*todo_settings.claude_command == '\0') {
			free(todo_settings.claude_command);
			todo_settings.claude_command = NULL;
		}
	}
	if (json_find_array(root, "claude_models", &models, NULL) == 0) {
		for (node = json_array_first(models); node != NULL;
		    node = json_array_next(node)) {
			if (json_find_string(node, "id", &id, NULL) != 0)
				continue;
			decoded = json_decode_string(id);
			if (*decoded == '\0') {
				free(decoded);
				continue;
			}
			if (json_find_string(node, "name", &shown, NULL) == 0)
				name = json_decode_string(shown);
			else
				name = xstrdup(decoded);
			todo_settings.claude_models = xreallocarray(
			    todo_settings.claude_models,
			    todo_settings.nclaude_models + 1,
			    sizeof *todo_settings.claude_models);
			entry = &todo_settings.claude_models[
			    todo_settings.nclaude_models++];
			entry->id = decoded;
			entry->name = name;
			xasprintf(&desc, "Custom model (%s)", decoded);
			entry->description = desc;
		}
	}
}

/* A string from settings.json, NULL when empty. */
static char *
todo_settings_string(const char *value)
{
	char	*decoded = json_decode_string(value);

	if (*decoded == '\0') {
		free(decoded);
		return (NULL);
	}
	return (decoded);
}

/* Add a snippet to the end of the list; takes its fields. */
static void
todo_settings_add_snippet(char *text, int agent_set, enum todo_agent agent,
    char *model, char *effort)
{
	struct todo_snippet	*sn;

	todo_settings.snippets = xreallocarray(todo_settings.snippets,
	    todo_settings.nsnippets + 1, sizeof *todo_settings.snippets);
	sn = &todo_settings.snippets[todo_settings.nsnippets++];
	sn->text = text;
	sn->agent_set = agent_set;
	sn->agent = agent;
	sn->model = model;
	sn->effort = effort;
}

/* A snippet for a one-line row: each newline shown as ⏎. */
char *
todo_snippet_label(const char *text)
{
	char	*label, *out;

	out = label = xmalloc(strlen(text) * 3 + 1);
	for (; *text != '\0'; text++) {
		if (*text == '\n') {
			memcpy(out, "⏎", 3);
			out += 3;
		} else
			*out++ = *text;
	}
	*out = '\0';
	return (label);
}

static char *
todo_settings_read(int *missing)
{
	const char	*home = find_home();
	FILE		*f;
	char		*path, *input;
	long		 size;
	size_t		 n;

	*missing = 1;
	if (home == NULL)
		return (NULL);
	xasprintf(&path, "%s/.config/amux/settings.json", home);
	f = fopen(path, "rb");
	free(path);
	if (f == NULL) {
		*missing = (errno == ENOENT);
		return (NULL);
	}
	*missing = 0;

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

/* Note how settings.json looks now; a missing file has a zero stamp. */
static void
todo_settings_get_stamp(struct todo_settings_stamp *stamp)
{
	const char	*home = find_home();
	struct stat	 sb;
	char		*path;

	memset(stamp, 0, sizeof *stamp);
	if (home == NULL)
		return;
	xasprintf(&path, "%s/.config/amux/settings.json", home);
	if (stat(path, &sb) == 0) {
		stamp->exists = 1;
		stamp->dev = sb.st_dev;
		stamp->ino = sb.st_ino;
		stamp->size = sb.st_size;
		stamp->mtime = sb.st_mtime;
		stamp->ctime = sb.st_ctime;
	}
	free(path);
}

/* The colour a theme role is set to, as a tmux style colour string. */
const char *
todo_colour(enum todo_colour_role role)
{
	const char	*colour;

	if (role >= TODO_ROLE_COUNT || todo_role_colour[role] == NULL)
		return ("default");
	colour = todo_role_colour[role];
	/* Text the same colour as the selection would vanish into it. */
	if (todo_on_selection && role != TODO_ROLE_SELECTION_BG &&
	    todo_role_colour[TODO_ROLE_SELECTION_BG] != NULL &&
	    strcmp(colour, todo_role_colour[TODO_ROLE_SELECTION_BG]) == 0)
		colour = todo_colour(TODO_ROLE_TEXT);
	return (colour);
}

/* The colour settings.json gives a name, or NULL when it gives none. */
const char *
todo_started_by_custom(const char *name)
{
	u_int	i;

	for (i = 0; i < todo_settings.nstarted_by_colours; i++) {
		if (strcmp(todo_settings.started_by_colours[i].name, name) == 0)
			return (todo_settings.started_by_colours[i].colour);
	}
	return (NULL);
}

/* Set every role from a built-in theme; 0 if there is none by that name. */
static int
todo_theme_builtin(const char *name)
{
	u_int	i, j;

	for (i = 0; i < nitems(todo_themes); i++) {
		if (strcmp(todo_themes[i].name, name) != 0)
			continue;
		for (j = 0; j < TODO_ROLE_COUNT; j++) {
			free(todo_role_colour[j]);
			todo_role_colour[j] = xstrdup(todo_themes[i].colours[j]);
		}
		return (1);
	}
	return (0);
}

/* Put every role back to the default built-in theme. */
static void
todo_theme_defaults(void)
{
	todo_theme_builtin(TODO_THEME_DEFAULT);
}

/* Override only the roles the theme file names. */
static void
todo_theme_parse(struct json_node *root)
{
	struct json_node	*colours;
	const char		*value;
	u_int			 i;

	if (json_find_object(root, "colors", &colours, NULL) != 0)
		return;
	for (i = 0; i < TODO_ROLE_COUNT; i++) {
		if (json_find_string(colours, todo_role_names[i], &value,
		    NULL) != 0)
			continue;
		free(todo_role_colour[i]);
		todo_role_colour[i] = xstrdup(value);
	}
}

char *
todo_read_file(const char *path)
{
	FILE	*f;
	char	*input = NULL;
	long	 size;
	int	 error;

	f = fopen(path, "rb");
	if (f == NULL)
		return (NULL);
	errno = 0;
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
	    fseek(f, 0, SEEK_SET) != 0)
		goto fail;
	input = xmalloc((size_t)size + 1);
	errno = 0;
	if (fread(input, 1, size, f) != (size_t)size || ferror(f))
		goto fail;
	fclose(f);
	input[size] = '\0';
	return (input);

fail:
	error = errno ? errno : EIO;
	fclose(f);
	free(input);
	errno = error;
	return (NULL);
}

static int
todo_write_file_common(const char *path, const char *data, int private_file)
{
	FILE	*f;
	size_t	 len = strlen(data);
	char	*tmp;
	int	 fd, error = 0;

	if (private_file) {
		xasprintf(&tmp, "%s.XXXXXX", path);
		if ((fd = mkstemp(tmp)) == -1)
			goto fail;
		if ((f = fdopen(fd, "wb")) == NULL) {
			error = errno;
			close(fd);
			goto remove;
		}
	} else {
		xasprintf(&tmp, "%s.amux", path);
		if ((f = fopen(tmp, "wb")) == NULL)
			goto fail;
	}
	errno = 0;
	if (fwrite(data, 1, len, f) != len)
		error = errno ? errno : EIO;
	if (fclose(f) != 0 && !error)
		error = errno ? errno : EIO;
	if (!error && rename(tmp, path) != 0)
		error = errno;
	if (!error) {
		free(tmp);
		return (0);
	}

remove:
	unlink(tmp);
fail:
	if (!error)
		error = errno;
	free(tmp);
	errno = error;
	return (-1);
}

int
todo_write_file(const char *path, const char *data)
{
	char	 real[PATH_MAX];

	/* A symlinked file, from dotfiles say, is written through the link. */
	if (realpath(path, real) != NULL)
		path = real;
	return (todo_write_file_common(path, data, 0));
}

int
todo_write_private_file(const char *path, const char *data)
{
	return (todo_write_file_common(path, data, 1));
}

/* Make a directory and its parents, ignoring ones already there. */
void
todo_make_dir(const char *path)
{
	char	*copy, *cp;

	copy = xstrdup(path);
	for (cp = copy + 1; *cp != '\0'; cp++) {
		if (*cp != '/')
			continue;
		*cp = '\0';
		mkdir(copy, 0700);
		*cp = '/';
	}
	mkdir(copy, 0700);
	free(copy);
}

/*
 * Load the theme settings.json names: a built-in theme, then a theme file of
 * the same name, whose roles override it. A theme that is neither, or a file
 * that cannot be read, keeps the default and is reported once.
 */
static void
todo_theme_load(struct client *c)
{
	const char		*home = find_home();
	const char		*name = todo_settings.theme;
	struct json_node	*theme;
	char			*path, *input;
	int			 builtin;

	if (home == NULL || name == NULL || *name == '\0')
		return;
	builtin = todo_theme_builtin(name);
	xasprintf(&path, "%s/.config/amux/themes/%s.json", home, name);
	input = todo_read_file(path);
	free(path);
	if (input == NULL) {
		if (!builtin) {
			status_message_set(c, -1, 1, 0, 0,
			    "theme not found: %s", name);
		}
		return;
	}
	theme = json_parse(input, NULL);
	free(input);
	if (theme == NULL) {
		status_message_set(c, -1, 1, 0, 0,
		    "theme not readable: %s", name);
		return;
	}
	todo_theme_parse(theme);
	json_destroy_node(theme);
}

static void
todo_unbind_keys(void)
{
	key_code	key;
	u_int		i, j;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		for (j = 0; j < TODO_KEYS_MAX; j++) {
			key = todo_settings.keys[i][j];
			if (key == KEYC_NONE || key == KEYC_UNKNOWN)
				continue;
			key_bindings_remove("root", key);
		}
	}
}

static void
todo_bind_key(enum todo_action action, key_code key)
{
	struct cmd_parse_result	*pr;
	char			*line;

	xasprintf(&line, "todo %s", todo_action_names[action]);
	pr = cmd_parse_from_string(line, NULL);
	free(line);
	if (pr->status != CMD_PARSE_SUCCESS) {
		free(pr->error);
		return;
	}
	if (action == TODO_ACTION_BACK)
		key_bindings_add("root", key, NULL, 0, pr->cmdlist);
	else
		key_bindings_add_todo("root", key, 0, pr->cmdlist);
}

static void
todo_bind_keys(void)
{
	key_code	key;
	u_int		i, j;

	for (i = 0; i < TODO_ACTION_COUNT; i++) {
		for (j = 0; j < TODO_KEYS_MAX; j++) {
			key = todo_settings.keys[i][j];
			if (key == KEYC_NONE || key == KEYC_UNKNOWN)
				continue;
			todo_bind_key(i, key);
		}
	}
}

/* Drop the theme names kept for the theme row; the next Enter reads them. */
static void
todo_theme_names_free(void)
{
	u_int	i;

	for (i = 0; i < todo_theme_count; i++)
		free(todo_theme_list[i]);
	free(todo_theme_list);
	todo_theme_list = NULL;
	todo_theme_count = 0;
}

/*
 * Reload settings.json, removing the previous TODO keys and binding new ones.
 * A file that cannot be read as a JSON object changes nothing and sets
 * todo_settings_broken for the header. A problem with the theme is shown to c,
 * when there is one.
 */
void
todo_reload_settings(struct client *c)
{
	static int		 loaded;
	struct json_node	*root = NULL, *object;
	struct todo_webhook	*hooks = NULL;
	u_int			 nhooks = 0;
	char			*input;
	int			 missing, broken;
	time_t			 now;

	now = time(NULL);
	todo_settings_get_stamp(&todo_settings_seen);
	todo_settings_racy = todo_settings_seen.exists &&
	    todo_settings_seen.mtime >= now &&
	    todo_settings_seen.mtime <= now + 1;
	if ((input = todo_settings_read(&missing)) != NULL) {
		/* Extended, for the strings of the snippets array. */
		root = json_parse_extended(input, NULL);
		free(input);
	}
	/*
	 * Invalid settings keep what is in use, or the defaults when nothing
	 * has been loaded yet.
	 */
	broken = !missing &&
	    (root == NULL || json_get_object(root, &object) != 0 ||
	    todo_webhooks_parse(root, &hooks, &nhooks) != 0);
	if (broken && root != NULL) {
		todo_webhooks_free(hooks, nhooks);
		json_destroy_node(root);
		root = NULL;
	}
	todo_settings_broken = broken;
	if (broken && loaded)
		return;
	loaded = 1;

	todo_theme_names_free();
	todo_unbind_keys();
	todo_settings_defaults();
	todo_theme_defaults();
	if (root != NULL) {
		todo_settings.webhooks = hooks;
		todo_settings.nwebhooks = nhooks;
		todo_settings_parse(root);
		json_destroy_node(root);
	}
	todo_theme_load(c);
	todo_bind_keys();
	todo_sort_all();
	github_language_changed();
}

static void
todo_settings_add(struct todo_settings_row **rows, u_int *n,
    enum todo_settings_kind kind, char *label, char *value, u_int index)
{
	struct todo_settings_row	*row;

	*rows = xreallocarray(*rows, *n + 1, sizeof **rows);
	row = &(*rows)[(*n)++];
	row->kind = kind;
	row->label = label;
	row->value = value;
	row->index = index;
}

static void
todo_settings_free(struct todo_settings_row *rows, u_int n)
{
	u_int	i;

	for (i = 0; i < n; i++) {
		free(rows[i].label);
		free(rows[i].value);
	}
	free(rows);
}

static char *
todo_action_keys(enum todo_action action)
{
	char	*keys = NULL, *next;
	u_int	 i;

	for (i = 0; i < TODO_KEYS_MAX; i++) {
		if (todo_settings.keys[action][i] == KEYC_NONE)
			continue;
		xasprintf(&next, "%s%s%s", keys == NULL ? "" : keys,
		    keys == NULL ? "" : " ",
		    key_string_lookup_key(todo_settings.keys[action][i], 0));
		free(keys);
		keys = next;
	}
	return (keys == NULL ? xstrdup("") : keys);
}

static struct todo_project *
todo_settings_project(struct client *c)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (!todo_project_id(c->session, &project_id))
		return (NULL);
	p = todo_find_project(project_id);
	if (p != NULL && !p->archived && p->name != NULL)
		return (p);
	return (NULL);
}

/* The rows of a settings category, shared by drawing and the keys. */
static u_int
todo_settings_rows(u_int category, struct client *c,
    struct todo_settings_row **rowsp)
{
	struct todo_settings_row	*rows = NULL;
	const struct todo_key_row	*kr;
	struct todo_project		**list, *p;
	struct todo_snippet		*sn;
	const char			*name;
	char				*label, *value, *menu, *dir, *trigger,
					 *projects, *agent_dir;
	char				*prompt, *text;
	u_int				 n = 0, i, j, count;

	switch (category) {
	case TODO_SETTINGS_DISPLAY:
		todo_settings_add(&rows, &n, TODO_SETTINGS_THEME,
		    xstrdup(tr(MSG_SET_THEME)),
		    xstrdup(todo_theme_current()), 0);
		xasprintf(&value, "%u%%", todo_settings.width_percent);
		todo_settings_add(&rows, &n, TODO_SETTINGS_WIDTH,
		    xstrdup(tr(MSG_SET_WIDTH)), value, 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_AGENT,
		    xstrdup(tr(MSG_SET_AGENT)),
		    xstrdup(todo_agent_display_names[todo_settings.agent]), 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_AGENT_MODEL,
		    xstrdup(tr(MSG_SET_AGENT_MODEL)),
		    todo_settings_model_label(TODO_TARGET_DEFAULT, 0), 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_AGENT_EFFORT,
		    xstrdup("  effort"),
		    todo_settings_effort_label(TODO_TARGET_DEFAULT, 0), 0);
		if (todo_settings.done_hours == 0)
			value = xstrdup(tr(MSG_SET_NEVER));
		else
			xasprintf(&value, tr(MSG_SET_HOURS),
			    todo_settings.done_hours);
		todo_settings_add(&rows, &n, TODO_SETTINGS_DONE_HOURS,
		    xstrdup(tr(MSG_SET_DONE_HOURS)), value, 0);
		if (todo_settings.done_limit == 0)
			value = xstrdup(tr(MSG_SET_ALL));
		else
			xasprintf(&value, tr(MSG_SET_COUNT),
			    todo_settings.done_limit);
		todo_settings_add(&rows, &n, TODO_SETTINGS_DONE_LIMIT,
		    xstrdup(tr(MSG_SET_DONE_LIMIT)), value, 0);
		xasprintf(&value, tr(MSG_SET_LINES), todo_settings.title_lines);
		todo_settings_add(&rows, &n, TODO_SETTINGS_TITLE_LINES,
		    xstrdup(tr(MSG_SET_TITLE_LINES)), value, 0);
		switch (todo_settings.date_format) {
		case TODO_DATE_MD:
			value = xstrdup(tr(MSG_DATE_MD));
			break;
		case TODO_DATE_RELATIVE:
			value = xstrdup(tr(MSG_DATE_RELATIVE));
			break;
		default:
			value = xstrdup(tr(MSG_DATE_ISO));
			break;
		}
		todo_settings_add(&rows, &n, TODO_SETTINGS_DATE,
		    xstrdup(tr(MSG_SET_DATE)), value, 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_CARD_ICONS,
		    xstrdup(tr(MSG_SET_CARD_ICONS)),
		    xstrdup(tr(todo_settings.card_icons == TODO_CARD_ICONS_NERD ?
		    MSG_SET_CARD_ICONS_NERD : MSG_SET_CARD_ICONS_NONE)), 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_LANGUAGE,
		    xstrdup(tr(MSG_SET_LANGUAGE)), xstrdup(tr(MSG_LANG_NAME)), 0);
		break;
	case TODO_SETTINGS_PROJECTS:
		count = todo_ordered_projects(&list);
		for (i = 0; i < count; i++) {
			dir = todo_short_dir(list[i]->dir == NULL ? "" :
			    list[i]->dir);
			if (list[i]->agent_dir != NULL) {
				agent_dir = todo_short_dir(list[i]->agent_dir);
				xasprintf(&value, tr(MSG_SET_AGENT_DIR_ROW),
				    agent_dir);
				free(agent_dir);
				xasprintf(&label, "%u  %s  %s  (%s)", i + 1,
				    list[i]->name, dir, value);
				free(value);
			} else {
				xasprintf(&label, "%u  %s  %s", i + 1,
				    list[i]->name, dir);
			}
			free(dir);
			todo_settings_add(&rows, &n, TODO_SETTINGS_PROJECT,
			    label, NULL, i);
		}
		free(list);
		break;
	case TODO_SETTINGS_SCHEDULES:
		p = todo_settings_project(c);
		for (i = 0; schedule_get(i, &name, &trigger) == 0; i++) {
			if (i > 0) {
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_SEPARATOR, NULL, NULL, i);
			}
			projects = schedule_project_names(i);
			if (projects == NULL)
				xasprintf(&label, "%s  %s", name, trigger);
			else
				xasprintf(&label, "%s  %s  %s", name, trigger,
				    projects);
			free(projects);
			free(trigger);
			todo_settings_add(&rows, &n, TODO_SETTINGS_SCHEDULE,
			    label, NULL, i);
			for (j = 0; (label = schedule_precheck_status(i, j)) !=
			    NULL; j++) {
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_HEADING, label, NULL, i);
			}
			if (p != NULL) {
				xasprintf(&label, "    %s  %s",
				    schedule_lists_project(i, p->project_id) ?
				    "ON" : "OFF", p->name);
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_SCHEDULE_PROJECT, label, NULL,
				    i);
			}
			xasprintf(&label, tr(MSG_SET_SCHEDULE_AGENT),
			    todo_agent_display_names[schedule_agent(i)]);
			todo_settings_add(&rows, &n,
			    TODO_SETTINGS_SCHEDULE_AGENT, label, NULL, i);
			value = todo_settings_model_label(TODO_TARGET_SCHEDULE, i);
			xasprintf(&label, tr(MSG_SET_SCHEDULE_MODEL), value);
			free(value);
			todo_settings_add(&rows, &n,
			    TODO_SETTINGS_SCHEDULE_MODEL, label, NULL, i);
			value = todo_settings_effort_label(TODO_TARGET_SCHEDULE, i);
			xasprintf(&label, "    effort  %s", value);
			free(value);
			todo_settings_add(&rows, &n,
			    TODO_SETTINGS_SCHEDULE_EFFORT, label, NULL, i);
			prompt = schedule_get_prompt(i);
			text = todo_snippet_label(prompt == NULL ? "" : prompt);
			xasprintf(&label, tr(MSG_SET_SCHEDULE_PROMPT), text);
			free(text);
			free(prompt);
			todo_settings_add(&rows, &n,
			    TODO_SETTINGS_SCHEDULE_PROMPT, label, NULL, i);
		}
		break;
	case TODO_SETTINGS_SNIPPETS:
		for (i = 0; i < todo_settings.nsnippets; i++) {
			sn = &todo_settings.snippets[i];
			if (i > 0) {
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_SEPARATOR, NULL, NULL, i);
			}
			todo_settings_add(&rows, &n, TODO_SETTINGS_SNIPPET,
			    todo_snippet_label(sn->text), NULL, i);
			if (sn->agent_set) {
				xasprintf(&label, tr(MSG_SET_SCHEDULE_AGENT),
				    todo_agent_display_names[sn->agent]);
			} else {
				xasprintf(&value,
				    tr(MSG_SET_SNIPPET_AGENT_DEFAULT),
				    todo_agent_display_names[todo_settings.agent]);
				xasprintf(&label, tr(MSG_SET_SCHEDULE_AGENT),
				    value);
				free(value);
			}
			todo_settings_add(&rows, &n,
			    TODO_SETTINGS_SNIPPET_AGENT, label, NULL, i);
			if (sn->agent_set) {
				value = todo_settings_model_label(
				    TODO_TARGET_SNIPPET, i);
				xasprintf(&label, tr(MSG_SET_SCHEDULE_MODEL),
				    value);
				free(value);
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_SNIPPET_MODEL, label, NULL, i);
				value = todo_settings_effort_label(
				    TODO_TARGET_SNIPPET, i);
				xasprintf(&label, "    effort  %s", value);
				free(value);
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_SNIPPET_EFFORT, label, NULL,
				    i);
			}
		}
		/* How to add, change and use one, under the list. */
		if (todo_settings.nsnippets == 0) {
			todo_settings_add(&rows, &n, TODO_SETTINGS_HEADING,
			    xstrdup(tr(MSG_SET_SNIPPETS_EMPTY)), NULL, i);
		} else {
			todo_settings_add(&rows, &n, TODO_SETTINGS_HEADING,
			    xstrdup(""), NULL, i);
		}
		value = todo_action_keys(TODO_ACTION_OPEN);
		menu = todo_action_keys(TODO_ACTION_MENU);
		xasprintf(&label, tr(MSG_SET_SNIPPETS_KEYS), value);
		todo_settings_add(&rows, &n, TODO_SETTINGS_HEADING, label,
		    NULL, i);
		xasprintf(&label, tr(MSG_SET_SNIPPETS_USE), value, menu);
		todo_settings_add(&rows, &n, TODO_SETTINGS_HEADING, label,
		    NULL, i);
		free(menu);
		free(value);
		break;
	case TODO_SETTINGS_KEYS:
		for (i = 0; i < nitems(todo_key_rows); i++) {
			kr = &todo_key_rows[i];
			if (kr->action == TODO_ACTION_COUNT &&
			    kr->key == NULL) {
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_HEADING,
				    xstrdup(tr(kr->text)), NULL, i);
				continue;
			}
			if (kr->key != NULL)
				value = xstrdup(kr->key);
			else
				value = todo_action_keys(kr->action);
			xasprintf(&label, "  %s%*s%s", tr(kr->text),
			    (int)(20 - utf8_cstrwidth(tr(kr->text))), "", value);
			free(value);
			todo_settings_add(&rows, &n, TODO_SETTINGS_KEY, label,
			    NULL, i);
		}
		break;
	}
	*rowsp = rows;
	return (n);
}

/* Rows the selection skips: headings and the line between schedules. */
static int
todo_settings_selectable(const struct todo_settings_row *row)
{
	return (row->kind != TODO_SETTINGS_HEADING &&
	    row->kind != TODO_SETTINGS_SEPARATOR);
}

/* Whether the keys can go into the rows: a guide alone has nothing to pick. */
static int
todo_settings_any_selectable(const struct todo_settings_row *rows, u_int n)
{
	u_int	i;

	for (i = 0; i < n; i++) {
		if (todo_settings_selectable(&rows[i]))
			return (1);
	}
	return (0);
}

/* Keep the selected row in the list and off the rows the selection skips. */
static void
todo_settings_clamp(struct client *c, struct todo_settings_row *rows, u_int n)
{
	u_int	row = c->todo_settings_row;

	if (n == 0) {
		c->todo_settings_row = 0;
		return;
	}
	if (row >= n)
		row = n - 1;
	while (row < n && !todo_settings_selectable(&rows[row]))
		row++;
	while (row >= n || !todo_settings_selectable(&rows[row])) {
		if (row == 0)
			break;
		row--;
	}
	c->todo_settings_row = row;
}

/* Whether a line of a guide may end after this character. */
static int
todo_settings_wrap_after(const struct utf8_data *ud)
{
	if (ud->size == 1)
		return (ud->data[0] == ' ');
	return (ud->size == 3 && (memcmp(ud->data, "、", 3) == 0 ||
	    memcmp(ud->data, "。", 3) == 0));
}

/*
 * The lines text takes at width cells, adding the want-th to line when it is
 * not NULL. A line ends after a space, 、 or 。 when it has one, so words and
 * the punctuation stay whole; the next line starts after its spaces.
 */
static u_int
todo_settings_wrap(const char *text, u_int width, struct evbuffer *line,
    u_int want)
{
	struct utf8_data	*ud;
	u_int			 i = 0, j, end, brk, used, n = 0, k;

	if (text == NULL || width == 0)
		return (1);
	ud = utf8_fromcstr(text);
	for (;;) {
		while (ud[i].size == 1 && ud[i].data[0] == ' ')
			i++;
		if (ud[i].size == 0)
			break;
		used = 0;
		brk = i;
		for (j = i; ud[j].size != 0; j++) {
			if (used + ud[j].width > width)
				break;
			used += ud[j].width;
			if (todo_settings_wrap_after(&ud[j]))
				brk = j + 1;
		}
		end = (ud[j].size != 0 && brk > i) ? brk : j;
		if (end == i)
			end = i + 1;
		if (line != NULL && n == want) {
			for (k = i; k < end; k++) {
				if (ud[k].size == 1 && ud[k].data[0] == '#')
					evbuffer_add(line, "##", 2);
				else
					evbuffer_add(line, ud[k].data,
					    ud[k].size);
			}
		}
		n++;
		i = end;
	}
	free(ud);
	return (n == 0 ? 1 : n);
}

/*
 * Draw the settings screen: the categories on the left, a line, then the
 * selected category's rows. The selection background is on the side the
 * keys are on; the category keeps the accent while the keys are on its rows.
 * A heading wraps to the right side, so a guide is read to its end.
 */
void
todo_add_settings(struct evbuffer *buffer, struct client *c, u_int width)
{
	struct todo_settings_row	*rows, *r;
	struct evbuffer			*line;
	u_int				 n, i, j, k, lines, left, right, text;
	u_int				 first = 0, nlines = 0, sel = 0, last, count;
	u_int				*at = NULL, *part = NULL;
	int				 selected;

	n = todo_settings_rows(c->todo_settings_category, c, &rows);
	todo_settings_clamp(c, rows, n);
	if ((lines = status_side_rows(c)) == 0)
		lines = 1;
	left = TODO_SETTINGS_LEFT;
	if (left + 1 > width)
		left = width - 1;
	right = width - left - 1;
	text = (right > 1) ? right - 1 : 0;

	/* The screen lines of each row: a heading may take more than one. */
	for (i = 0; i < n; i++) {
		count = 1;
		if (rows[i].kind == TODO_SETTINGS_HEADING)
			count = todo_settings_wrap(rows[i].label, text, NULL,
			    0);
		if (i == c->todo_settings_row)
			sel = nlines;
		at = xreallocarray(at, nlines + count, sizeof *at);
		part = xreallocarray(part, nlines + count, sizeof *part);
		for (k = 0; k < count; k++) {
			at[nlines] = i;
			part[nlines++] = k;
		}
	}

	/*
	 * Keep the selected row in view. On the last row that can be picked,
	 * also show the rows after it, such as the guide under the snippets.
	 */
	for (last = n; last > 0; last--) {
		if (todo_settings_selectable(&rows[last - 1]))
			break;
	}
	if (c->todo_settings_row + 1 >= last) {
		if (nlines > lines)
			first = nlines - lines;
		if (first > sel)
			first = sel;
	} else if (sel >= lines)
		first = sel - lines + 1;

	todo_add_fg(buffer, TODO_ROLE_TEXT);
	for (i = 0; i < lines; i++) {
		if (i != 0)
			evbuffer_add(buffer, "#[nl]", strlen("#[nl]"));
		line = evbuffer_new();
		if (line == NULL)
			fatalx("out of memory");
		if (i < TODO_SETTINGS_COUNT) {
			selected = (i == c->todo_settings_category);
			if (selected && !c->todo_settings_right)
				evbuffer_add_printf(buffer, "#[bg=%s]",
				    todo_colour(TODO_ROLE_SELECTION_BG));
			todo_on_selection = selected &&
			    !c->todo_settings_right;
			todo_add_fg(line, selected ? TODO_ROLE_ACCENT :
			    TODO_ROLE_TEXT);
			evbuffer_add_printf(line, " %s",
			    tr(todo_settings_categories[i]));
		}
		todo_add_formatted(buffer, line, left);
		evbuffer_drain(line, EVBUFFER_LENGTH(line));
		todo_on_selection = 0;
		evbuffer_add(buffer, "#[bg=default]", strlen("#[bg=default]"));
		todo_add_separator(buffer, 0);

		if (first + i < nlines) {
			r = &rows[at[first + i]];
			selected = (c->todo_settings_right &&
			    at[first + i] == c->todo_settings_row &&
			    todo_settings_selectable(r));
			if (selected)
				evbuffer_add_printf(buffer, "#[bg=%s]",
				    todo_colour(TODO_ROLE_SELECTION_BG));
			todo_on_selection = selected;
			todo_add_fg(line, r->kind == TODO_SETTINGS_HEADING ?
			    TODO_ROLE_TEXT_DIM : TODO_ROLE_TEXT);
			if (r->kind == TODO_SETTINGS_SEPARATOR) {
				todo_add_fg(line, TODO_ROLE_SEPARATOR);
				for (j = 0; j < right; j++)
					evbuffer_add(line, "─", strlen("─"));
				todo_add_fg(line, TODO_ROLE_TEXT);
			} else {
				evbuffer_add(line, " ", 1);
				if (r->kind == TODO_SETTINGS_HEADING) {
					todo_settings_wrap(r->label, text,
					    line, part[first + i]);
				} else
					todo_add_escaped(line, r->label);
				if (r->value != NULL) {
					evbuffer_add(line, "  ‹ ",
					    strlen("  ‹ "));
					todo_add_escaped(line, r->value);
					evbuffer_add(line, " ›", strlen(" ›"));
				}
			}
		}
		todo_add_formatted(buffer, line, right);
		evbuffer_free(line);
		todo_on_selection = 0;
		evbuffer_add(buffer, "#[bg=default]", strlen("#[bg=default]"));
		todo_add_fg(buffer, TODO_ROLE_TEXT);
	}
	free(at);
	free(part);
	todo_settings_free(rows, n);
}

void
todo_settings_open(struct client *c)
{
	c->todo_mode = TODO_MODE_SETTINGS;
	c->todo_settings_category = TODO_SETTINGS_DISPLAY;
	c->todo_settings_row = 0;
	c->todo_settings_right = 0;
	c->flags |= CLIENT_REDRAWSTATUS;
}

void
todo_redraw_clients(void)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			server_redraw_client(c);
	}
}

/* Read settings.json again when it has changed since it was last read. */
static void
todo_settings_watch_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct todo_settings_stamp	 now, *seen = &todo_settings_seen;
	struct timeval			 tv = { 1, 0 };

	/* A change still to be saved would be lost; look after the save. */
	if (evtimer_pending(&todo_save_timer, NULL)) {
		evtimer_add(&todo_settings_watch, &tv);
		return;
	}
	todo_settings_get_stamp(&now);
	if (todo_settings_racy ||
	    now.exists != seen->exists || now.dev != seen->dev ||
	    now.ino != seen->ino || now.size != seen->size ||
	    now.mtime != seen->mtime || now.ctime != seen->ctime) {
		todo_reload_settings(NULL);
		recalculate_sizes();
		todo_redraw_clients();
	}
	evtimer_add(&todo_settings_watch, &tv);
}

/* Look at settings.json once a second from now on. */
void
todo_settings_watch_start(void)
{
	struct timeval	tv = { 1, 0 };

	evtimer_set(&todo_settings_watch, todo_settings_watch_callback, NULL);
	evtimer_add(&todo_settings_watch, &tv);
}

/*
 * Tell the clients on the settings screen why a value could not be saved.
 * A save runs after the key, so it has no client of its own.
 */
void
todo_settings_message(const char *message)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL && c->todo_mode == TODO_MODE_SETTINGS)
			status_message_set(c, -1, 1, 0, 0, "%s", message);
	}
}

static void
todo_save_soon(int flag)
{
	struct timeval	tv = { 0 };

	todo_save_flags |= flag;
	if (!evtimer_pending(&todo_save_timer, NULL))
		evtimer_add(&todo_save_timer, &tv);
}

/* Set a string in settings.json, or take it out for NULL. */
static void
todo_settings_save_string(struct json_node *root, const char *key,
    const char *value)
{
	struct json_node	*old;

	if (value != NULL)
		json_set_string(root, key, value);
	else if ((old = json_find(root, key)) != NULL)
		json_remove(old);
}

/* Write what the settings screen changed, keeping the rest of the file. */
void
todo_save_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	const char		*home = find_home();
	struct json_node	*root, *node;
	char			*dir, *path, *input, *output, *cause = NULL, *message;
	u_int			 i;

	if (home == NULL)
		return;
	xasprintf(&dir, "%s/.config/amux", home);
	xasprintf(&path, "%s/settings.json", dir);
	input = todo_read_file(path);
	if (input == NULL) {
		if (access(path, F_OK) == 0) {
			todo_settings_message("settings.json is not readable");
			goto out;
		}
		root = json_parse("{}", NULL);
	} else {
		root = json_parse_extended(input, &cause);
		free(input);
		if (root == NULL) {
			xasprintf(&message,
			    "settings.json is not valid JSON: %s",
			    cause == NULL ? "" : cause);
			todo_settings_message(message);
			free(message);
			free(cause);
			goto out;
		}
	}
	if (todo_save_flags & TODO_SAVE_THEME) {
		json_set_string(root, "theme", todo_theme_current());
	}
	if (todo_save_flags & TODO_SAVE_WIDTH) {
		json_set_number(root, "todo_width_percent",
		    todo_settings.width_percent);
	}
	if (todo_save_flags & TODO_SAVE_AGENT) {
		json_set_string(root, "agent",
		    todo_agent_names[todo_settings.agent]);
		/* The model and effort were the old agent's. */
		todo_settings_save_string(root, "agent_model",
		    todo_settings.model);
		todo_settings_save_string(root, "agent_effort",
		    todo_settings.effort);
	} else {
		/* Only what was chosen, so a file another hand has changed
		 * keeps the rest. */
		if (todo_save_flags & TODO_SAVE_MODEL)
			todo_settings_save_string(root, "agent_model",
			    todo_settings.model);
		if (todo_save_flags & TODO_SAVE_EFFORT)
			todo_settings_save_string(root, "agent_effort",
			    todo_settings.effort);
	}
	if (todo_save_flags & TODO_SAVE_DONE_HOURS) {
		json_set_number(root, "todo_done_hours",
		    todo_settings.done_hours);
	}
	if (todo_save_flags & TODO_SAVE_DONE_LIMIT) {
		json_set_number(root, "todo_done_limit",
		    todo_settings.done_limit);
	}
	if (todo_save_flags & TODO_SAVE_TITLE_LINES) {
		json_set_number(root, "card_title_lines",
		    todo_settings.title_lines);
	}
	if (todo_save_flags & TODO_SAVE_DATE_FORMAT) {
		json_set_string(root, "date_format",
		    todo_date_format_names[todo_settings.date_format]);
	}
	if (todo_save_flags & TODO_SAVE_CARD_ICONS) {
		json_set_string(root, "card_icons",
		    todo_settings.card_icons == TODO_CARD_ICONS_NERD ?
		    "nerd" : "none");
	}
	if (todo_save_flags & TODO_SAVE_LANGUAGE) {
		json_set_string(root, "language",
		    todo_settings.language == LANG_JA ? "ja" : "en");
	}
	if (todo_save_flags & TODO_SAVE_SNIPPETS) {
		struct json_node	*object;

		if ((node = json_find(root, "snippets")) != NULL)
			json_remove(node);
		node = json_add_array(root, "snippets");
		for (i = 0; i < todo_settings.nsnippets; i++) {
			if (!todo_settings.snippets[i].agent_set) {
				json_add_string(node, NULL,
				    todo_settings.snippets[i].text);
				continue;
			}
			object = json_add_object(node, NULL);
			json_add_string(object, "text",
			    todo_settings.snippets[i].text);
			json_add_string(object, "agent", todo_agent_names[
			    todo_settings.snippets[i].agent]);
			if (todo_settings.snippets[i].model != NULL) {
				json_add_string(object, "model",
				    todo_settings.snippets[i].model);
			}
			if (todo_settings.snippets[i].effort != NULL) {
				json_add_string(object, "effort",
				    todo_settings.snippets[i].effort);
			}
		}
	}
	output = json_to_string_pretty(root);
	todo_make_dir(dir);
	if (todo_write_file(path, output) != 0)
		todo_settings_message("settings.json could not be written");
	free(output);
	json_destroy_node(root);
out:
	todo_save_flags = 0;
	free(path);
	free(dir);
}

static int
todo_name_cmp(const void *a, const void *b)
{
	return (strcmp(*(char * const *)a, *(char * const *)b));
}

/* The theme in use: the one settings.json names, or the default. */
static const char *
todo_theme_current(void)
{
	if (todo_settings.theme == NULL || *todo_settings.theme == '\0')
		return (TODO_THEME_DEFAULT);
	return (todo_settings.theme);
}

/*
 * The theme names the theme row cycles through: the built-in themes in their
 * order, then the other theme files by name. Kept between Enters so a key
 * does not read the folder.
 */
static char **
todo_theme_names(u_int *countp)
{
	const char	*home = find_home();
	struct dirent	*de;
	DIR		*d;
	char		*path, **names, *name;
	size_t		 len;
	u_int		 n, first, i;

	if (todo_theme_list == NULL) {
		names = xreallocarray(NULL, nitems(todo_themes),
		    sizeof *names);
		for (n = 0; n < nitems(todo_themes); n++)
			names[n] = xstrdup(todo_themes[n].name);
		first = n;
		if (home != NULL) {
			xasprintf(&path, "%s/.config/amux/themes", home);
			if ((d = opendir(path)) != NULL) {
				while ((de = readdir(d)) != NULL) {
					len = strlen(de->d_name);
					if (len <= 5 || strcmp(de->d_name +
					    len - 5, ".json") != 0)
						continue;
					name = xstrndup(de->d_name, len - 5);
					for (i = 0; i < first; i++) {
						if (strcmp(names[i], name) == 0)
							break;
					}
					if (i < first) {
						free(name);
						continue;
					}
					names = xreallocarray(names, n + 1,
					    sizeof *names);
					names[n++] = name;
				}
				closedir(d);
			}
			free(path);
		}
		qsort(names + first, n - first, sizeof *names, todo_name_cmp);
		todo_theme_list = names;
		todo_theme_count = n;
	}
	*countp = todo_theme_count;
	return (todo_theme_list);
}

/* Use the next theme: the built-in ones, then the theme files by name. */
static void
todo_settings_next_theme(struct client *c)
{
	const char	*current;
	char		**names;
	u_int		 n, i;

	names = todo_theme_names(&n);
	current = todo_theme_current();
	for (i = 0; i < n; i++) {
		if (strcmp(names[i], current) == 0)
			break;
	}
	free(todo_settings.theme);
	todo_settings.theme = xstrdup(names[i < n ? (i + 1) % n : 0]);

	todo_theme_defaults();
	todo_theme_load(c);
	todo_save_soon(TODO_SAVE_THEME);
	todo_redraw_clients();
}

/* Use the next wider preset width, back to the narrowest after the widest. */
static void
todo_settings_next_width(void)
{
	u_int	i;

	for (i = 0; i < nitems(todo_width_presets); i++) {
		if (todo_width_presets[i] > todo_settings.width_percent)
			break;
	}
	if (i == nitems(todo_width_presets))
		i = 0;
	todo_settings.width_percent = todo_width_presets[i];
	todo_save_soon(TODO_SAVE_WIDTH);
	recalculate_sizes();
	todo_redraw_clients();
}

/*
 * Change the default agent's model; NULL is the agent's own. Choosing the same
 * model again changes nothing, so an effort no list knows the model takes
 * stays. Otherwise an effort the new model does not take is dropped, as for a
 * schedule.
 */
static void
todo_settings_set_model(const char *model)
{
	const char	**levels;
	u_int		  n, i, flags;

	if ((todo_settings.model == NULL && model == NULL) ||
	    (todo_settings.model != NULL && model != NULL &&
	    strcmp(todo_settings.model, model) == 0))
		return;
	free(todo_settings.model);
	todo_settings.model = model == NULL ? NULL : xstrdup(model);
	flags = TODO_SAVE_MODEL;
	if (todo_settings.effort != NULL) {
		n = todo_agent_efforts(todo_settings.agent, todo_settings.model,
		    &levels);
		for (i = 0; i < n; i++) {
			if (strcmp(levels[i], todo_settings.effort) == 0)
				break;
		}
		if (i == n) {
			free(todo_settings.effort);
			todo_settings.effort = NULL;
			flags |= TODO_SAVE_EFFORT;
		}
	}
	todo_save_soon(flags);
}

/* Use the next default agent; saved to settings.json at once. */
static void
todo_settings_next_agent(void)
{
	todo_settings.agent = (todo_settings.agent + 1) % TODO_AGENT_COUNT;
	/* The model and effort were the old agent's. */
	free(todo_settings.model);
	todo_settings.model = NULL;
	free(todo_settings.effort);
	todo_settings.effort = NULL;
	todo_save_soon(TODO_SAVE_AGENT | TODO_SAVE_MODEL | TODO_SAVE_EFFORT);
	todo_redraw_clients();
}

/*
 * The next preset after value; 0 counts as the largest, so it comes last and
 * the first preset follows it.
 */
static u_int
todo_settings_next_preset(const u_int *presets, u_int n, u_int value)
{
	u_int	i;

	for (i = 0; i < n; i++) {
		if (presets[i] > value || (presets[i] == 0 && value != 0))
			break;
	}
	if (i == n)
		i = 0;
	return (presets[i]);
}

/* The board and the timer follow at once. */
static void
todo_settings_next_done_hours(void)
{
	todo_settings.done_hours = todo_settings_next_preset(
	    todo_done_hours_presets, nitems(todo_done_hours_presets),
	    todo_settings.done_hours);
	todo_save_soon(TODO_SAVE_DONE_HOURS);
	todo_sort_all();
	todo_redraw_clients();
}

static void
todo_settings_next_done_limit(void)
{
	todo_settings.done_limit = todo_settings_next_preset(
	    todo_done_limit_presets, nitems(todo_done_limit_presets),
	    todo_settings.done_limit);
	todo_save_soon(TODO_SAVE_DONE_LIMIT);
	todo_sort_all();
	todo_redraw_clients();
}

/* Use the next title line count, back to 1 after 3. */
static void
todo_settings_next_title_lines(void)
{
	todo_settings.title_lines = todo_settings.title_lines % 3 + 1;
	todo_save_soon(TODO_SAVE_TITLE_LINES);
	todo_redraw_clients();
}

/* md, relative and iso, back to md after iso. */
static void
todo_settings_next_date_format(void)
{
	todo_settings.date_format =
	    (todo_settings.date_format + 1) % nitems(todo_date_format_names);
	todo_save_soon(TODO_SAVE_DATE_FORMAT);
	todo_redraw_clients();
}

static void
todo_settings_next_card_icons(void)
{
	if (todo_settings.card_icons == TODO_CARD_ICONS_NERD)
		todo_settings.card_icons = TODO_CARD_ICONS_NONE;
	else
		todo_settings.card_icons = TODO_CARD_ICONS_NERD;
	todo_save_soon(TODO_SAVE_CARD_ICONS);
	todo_redraw_clients();
}

/* Use the other language at once, on the board and in the helper too. */
static void
todo_settings_next_language(void)
{
	todo_settings.language = (todo_settings.language + 1) % LANG_COUNT;
	todo_save_soon(TODO_SAVE_LANGUAGE);
	github_language_changed();
	todo_redraw_clients();
}

/*
 * Editors end the file with a newline; the prompt keeps none of the line
 * endings an editor added, including \r\n.
 */
static void
todo_strip_newlines(char *text)
{
	size_t	len = strlen(text);

	while (len > 0 && text[len - 1] == '\n') {
		text[--len] = '\0';
		if (len > 0 && text[len - 1] == '\r')
			text[--len] = '\0';
	}
}

/* Write text to a temporary file; NULL on failure. */
static char *
todo_schedule_temp(const char *text)
{
	char	*path;
	FILE	*f;
	int	 fd;

	xasprintf(&path, "%samux-schedule.XXXXXXXX", _PATH_TMP);
	if ((fd = mkstemp(path)) == -1) {
		free(path);
		return (NULL);
	}
	if ((f = fdopen(fd, "w")) == NULL) {
		close(fd);
		unlink(path);
		free(path);
		return (NULL);
	}
	fwrite(text, 1, strlen(text), f);
	fclose(f);
	return (path);
}

/*
 * Save or add the edited schedule, or save an edited prompt. The temporary
 * file stays while a save fails, so the edit is not lost and its path can be
 * shown.
 */
static void
todo_schedule_edit_done(char *buf, __unused size_t len, void *data)
{
	struct todo_schedule_edit	*ed = data;
	struct client			*c = ed->c;
	const char			*what = ed->prompt ? "prompt" : "schedule";
	char				*text, *error = NULL, *message;
	int				 ok, changed;

	/* The keys come back to the settings screen. */
	if (c != NULL) {
		if (~c->flags & CLIENT_DEAD)
			c->flags &= ~CLIENT_TODO_WINDOW;
		c->flags |= CLIENT_REDRAWSTATUS;
		server_client_unref(c);
		ed->c = NULL;
	}

	text = todo_read_file(ed->path);
	if (text != NULL && ed->prompt)
		todo_strip_newlines(text);
	if (buf == NULL) {
		changed = (text != NULL && strcmp(text, ed->text) != 0);
		if (changed) {
			xasprintf(&message, "the editor failed; the %s was not "
			    "saved; the edited %s is in %s", what, what, ed->path);
			todo_settings_message(message);
			free(message);
		} else {
			unlink(ed->path);
			xasprintf(&message,
			    "the editor failed; the %s was not saved", what);
			todo_settings_message(message);
			free(message);
		}
		goto out;
	}
	if (text == NULL) {
		xasprintf(&message, "the edited %s is not readable; it is in %s",
		    what, ed->path);
		todo_settings_message(message);
		free(message);
		goto out;
	}
	if (strcmp(text, ed->text) == 0) {
		unlink(ed->path);
		goto out;
	}
	if (ed->prompt && *text == '\0') {
		unlink(ed->path);
		todo_settings_message("the prompt is empty; not saved");
		goto out;
	}
	if (ed->prompt)
		ok = schedule_set_prompt(ed->index, text, &error);
	else if (ed->add)
		ok = schedule_add_json(text, &error);
	else
		ok = schedule_set_json(ed->index, text, &error);
	if (ok != 0) {
		if (error == NULL) {
			xasprintf(&message, "the %s was not saved; the edited %s "
			    "is in %s", what, what, ed->path);
		} else {
			xasprintf(&message, "%s; the edited %s is in %s", error,
			    what, ed->path);
		}
		todo_settings_message(message);
		free(message);
	} else
		unlink(ed->path);
	free(error);

out:
	free(buf);
	free(text);
	free(ed->path);
	free(ed->text);
	free(ed);
	todo_redraw_clients();
}

/*
 * Open $EDITOR on one schedule, a new one, or a schedule's prompt, after the
 * key has returned.
 */
static enum cmd_retval
todo_schedule_edit_start(__unused struct cmdq_item *item, void *data)
{
	struct todo_schedule_edit	*ed = data;
	struct client			*c = ed->c;
	const char			*editor;
	char				*command, *editor_arg, *initial, *path_arg;

	if ((c->flags & CLIENT_DEAD) || c->session == NULL) {
		free(ed);
		server_client_unref(c);
		return (CMD_RETURN_NORMAL);
	}
	if (ed->add)
		ed->text = xstrdup(todo_schedule_templates[todo_settings.language]);
	else if (ed->prompt)
		ed->text = schedule_get_prompt(ed->index);
	else
		ed->text = schedule_get_json(ed->index);
	if (ed->text == NULL) {
		todo_settings_message("the schedule is not readable");
		goto fail;
	}
	if (ed->prompt) {
		todo_strip_newlines(ed->text);
		xasprintf(&initial, "%s\n", ed->text);
	} else
		initial = xstrdup(ed->text);
	if ((ed->path = todo_schedule_temp(initial)) == NULL) {
		free(initial);
		todo_settings_message("a temporary file could not be made");
		goto fail;
	}
	if ((editor = getenv("EDITOR")) == NULL || *editor == '\0')
		editor = "vi";
	/*
	 * Edit our temporary file, not the one spawn_editor makes: the extra
	 * path spawn_editor appends is only the shell's $2.
	 */
	path_arg = args_escape(ed->path);
	editor_arg = args_escape(editor);
	xasprintf(&command, "sh -c 'eval \"$1 \\\"$0\\\"\"' %s %s",
	    path_arg, editor_arg);
	free(path_arg);
	free(editor_arg);
	if (spawn_editor(c, initial, strlen(initial), command,
	    todo_schedule_edit_done, ed) == NULL) {
		free(command);
		free(initial);
		unlink(ed->path);
		todo_settings_message("the editor could not be opened");
		goto fail;
	}
	free(command);
	free(initial);
	/* The editor is on the window: its keys go there until it closes. */
	c->flags &= ~CLIENT_TODO_FULL;
	c->flags |= CLIENT_TODO_WINDOW;
	c->todo_window = c->session->curw->window->id;
	return (CMD_RETURN_NORMAL);

fail:
	free(ed->path);
	free(ed->text);
	free(ed);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

/*
 * Edit one schedule, a new one, or a schedule's prompt, in $EDITOR on a later
 * queue turn, so the key returns before schedules.json is read or a file is
 * written.
 */
static void
todo_schedule_edit(struct client *c, u_int index, int add, int prompt)
{
	struct todo_schedule_edit	*ed;

	ed = xcalloc(1, sizeof *ed);
	ed->c = c;
	ed->index = index;
	ed->add = add;
	ed->prompt = prompt;
	c->references++;
	cmdq_append(c, cmdq_get_callback(todo_schedule_edit_start, ed));
}

/* Move the selected project along the project row; amux-todo follows. */
static void
todo_settings_move_project(struct client *c, int delta)
{
	struct todo_project	**list, *p;
	struct evbuffer		 *buffer;
	u_int			  n, i, to;

	n = todo_ordered_projects(&list);
	i = c->todo_settings_row;
	if (i >= n || (delta < 0 && i == 0) || (delta > 0 && i + 1 >= n)) {
		free(list);
		return;
	}
	to = i + delta;
	p = list[i];
	list[i] = list[to];
	list[to] = p;

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	for (i = 0; i < n; i++) {
		list[i]->position = i;
		evbuffer_add_printf(buffer, "%s%lld", i == 0 ? "" : ",",
		    (long long)list[i]->project_id);
	}
	free(list);
	todo_send("{\"op\":\"set_project_order\",\"project_ids\":[%.*s]}\n",
	    (int)EVBUFFER_LENGTH(buffer), EVBUFFER_DATA(buffer));
	evbuffer_free(buffer);
	c->todo_settings_row = to;
	todo_redraw(0, 1);
}

static enum cmd_retval
todo_close_session_callback(__unused struct cmdq_item *item, void *data)
{
	int64_t			*project_id = data;
	struct todo_project	*p;
	struct session		*s, *to;
	struct client		*c;

	p = todo_find_project(*project_id);
	if (p != NULL && p->archived &&
	    (s = todo_project_session(*project_id)) != NULL) {
		if ((to = todo_first_project_session()) != NULL) {
			TAILQ_FOREACH(c, &clients, entry) {
				if (c->session == s)
					server_client_set_session(c, to);
			}
		}
		server_destroy_session(s);
		session_destroy(s, 1, __func__);
	}
	free(project_id);
	return (CMD_RETURN_NORMAL);
}

/*
 * Close a project's session once it is taken off the row, moving its clients
 * to the first project. Later on the queue, as a key or event handler may
 * still use the session.
 */
void
todo_close_session_soon(int64_t project_id)
{
	int64_t	*data;

	data = xmalloc(sizeof *data);
	*data = project_id;
	cmdq_append(NULL, cmdq_get_callback(todo_close_session_callback, data));
}

static enum prompt_result
todo_settings_remove_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	int64_t			*project_id = data;
	struct todo_project	*p;

	if ((c->flags & CLIENT_DEAD) || s == NULL || s[0] != 'y' ||
	    (p = todo_find_project(*project_id)) == NULL)
		return (PROMPT_CLOSE);
	p->archived = 1;
	todo_send("{\"op\":\"archive_project\",\"project_id\":%lld}\n",
	    (long long)*project_id);
	todo_close_session_soon(*project_id);
	todo_redraw(0, 1);
	return (PROMPT_CLOSE);
}

static enum prompt_result
todo_settings_agent_dir_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	int64_t			*project_id = data;
	struct todo_project	*p;
	char			*path = NULL, *joined, *escaped;

	if ((c->flags & CLIENT_DEAD) || s == NULL ||
	    (p = todo_find_project(*project_id)) == NULL || p->dir == NULL)
		return (PROMPT_CLOSE);
	if (*s != '\0') {
		/* A relative folder, like .., is taken from the project's. */
		if (*s == '/' || *s == '~')
			path = todo_project_path(c, s);
		else {
			xasprintf(&joined, "%s/%s", p->dir, s);
			path = todo_project_path(c, joined);
			free(joined);
		}
		if (path == NULL) {
			status_message_set(c, -1, 1, 0, 0,
			    tr(MSG_SET_AGENT_DIR_BAD), s);
			return (PROMPT_CLOSE);
		}
		/* The project's own folder is the same as no setting. */
		if (strcmp(path, p->dir) == 0) {
			free(path);
			path = NULL;
		}
	}
	/* Used at once; amux-todo saves it and sends it back. */
	free(p->agent_dir);
	p->agent_dir = path;
	escaped = todo_json_escape(path == NULL ? "" : path);
	todo_send("{\"op\":\"set_project_agent_dir\",\"project_id\":%lld,"
	    "\"agent_dir\":\"%s\"}\n", (long long)*project_id, escaped);
	free(escaped);
	todo_redraw_clients();
	return (PROMPT_CLOSE);
}

/* Ask for the folder the conversations of the project at index start in. */
static void
todo_settings_agent_dir_prompt(struct client *c, u_int index)
{
	struct todo_project	**list;
	int64_t			 *project_id;
	char			 *input = NULL;
	u_int			  n;

	n = todo_ordered_projects(&list);
	if (index < n) {
		project_id = xmalloc(sizeof *project_id);
		*project_id = list[index]->project_id;
		if (list[index]->agent_dir != NULL)
			input = todo_short_dir(list[index]->agent_dir);
		status_prompt_set(c, NULL, tr(MSG_SET_AGENT_DIR_PROMPT), input,
		    todo_settings_agent_dir_callback, free, project_id,
		    PROMPT_NOFORMAT, PROMPT_TYPE_COMMAND);
		free(input);
	}
	free(list);
}

static void
todo_settings_remove(struct client *c)
{
	struct todo_project	**list;
	int64_t			 *project_id;
	char			 *prompt;
	u_int			  n;

	n = todo_ordered_projects(&list);
	if (c->todo_settings_row < n) {
		project_id = xmalloc(sizeof *project_id);
		*project_id = list[c->todo_settings_row]->project_id;
		xasprintf(&prompt, tr(MSG_SET_REMOVE_PROMPT),
		    list[c->todo_settings_row]->name);
		status_prompt_set(c, NULL, prompt, NULL,
		    todo_settings_remove_callback, free, project_id,
		    PROMPT_SINGLE, PROMPT_TYPE_COMMAND);
		free(prompt);
	}
	free(list);
}

static enum prompt_result
todo_settings_snippet_callback(struct client *c, void *data, const char *s,
    __unused enum prompt_key_result key)
{
	struct todo_snippet_edit	*ed = data;

	if ((c->flags & CLIENT_DEAD) || s == NULL || *s == '\0')
		return (PROMPT_CLOSE);
	if (ed->add)
		todo_settings_add_snippet(xstrdup(s), 0, TODO_AGENT_CLAUDE,
		    NULL, NULL);
	else if (ed->index < todo_settings.nsnippets) {
		free(todo_settings.snippets[ed->index].text);
		todo_settings.snippets[ed->index].text = xstrdup(s);
	} else
		return (PROMPT_CLOSE);
	todo_save_soon(TODO_SAVE_SNIPPETS);
	todo_redraw_clients();
	return (PROMPT_CLOSE);
}

/* Ask for a new snippet, or a new text for the one at index. */
static void
todo_settings_snippet_prompt(struct client *c, u_int index, int add)
{
	struct todo_snippet_edit	*ed;
	const char			*input = NULL;

	if (!add) {
		if (index >= todo_settings.nsnippets)
			return;
		input = todo_settings.snippets[index].text;
	}
	ed = xmalloc(sizeof *ed);
	ed->index = index;
	ed->add = add;
	/* The snippet is text, not a format to expand. */
	status_prompt_set(c, NULL, tr(MSG_SET_SNIPPET_PROMPT), input,
	    todo_settings_snippet_callback, free, ed, PROMPT_NOFORMAT,
	    PROMPT_TYPE_COMMAND);
}

static void
todo_settings_remove_snippet(u_int index)
{
	if (index >= todo_settings.nsnippets)
		return;
	free(todo_settings.snippets[index].text);
	free(todo_settings.snippets[index].model);
	free(todo_settings.snippets[index].effort);
	memmove(&todo_settings.snippets[index],
	    &todo_settings.snippets[index + 1],
	    (todo_settings.nsnippets - index - 1) *
	    sizeof *todo_settings.snippets);
	todo_settings.nsnippets--;
	todo_save_soon(TODO_SAVE_SNIPPETS);
	todo_redraw_clients();
}

/* The agent, model or effort of a schedule or a snippet. */
static enum todo_agent
todo_settings_agent(enum todo_settings_target target, u_int index)
{
	if (target == TODO_TARGET_DEFAULT)
		return (todo_settings.agent);
	if (target == TODO_TARGET_SNIPPET) {
		if (index >= todo_settings.nsnippets)
			return (TODO_AGENT_CLAUDE);
		return (todo_settings.snippets[index].agent);
	}
	return (schedule_agent(index));
}

static const char *
todo_settings_model(enum todo_settings_target target, u_int index)
{
	if (target == TODO_TARGET_DEFAULT)
		return (todo_settings.model);
	if (target == TODO_TARGET_SNIPPET) {
		if (index >= todo_settings.nsnippets)
			return (NULL);
		return (todo_settings.snippets[index].model);
	}
	return (schedule_model(index));
}

static const char *
todo_settings_effort(enum todo_settings_target target, u_int index)
{
	if (target == TODO_TARGET_DEFAULT)
		return (todo_settings.effort);
	if (target == TODO_TARGET_SNIPPET) {
		if (index >= todo_settings.nsnippets)
			return (NULL);
		return (todo_settings.snippets[index].effort);
	}
	return (schedule_effort(index));
}

/* Change a snippet's agent; the same agent keeps its model and effort. */
static void
todo_settings_snippet_set_agent(u_int index, enum todo_agent agent, int set)
{
	struct todo_snippet	*sn;

	if (index >= todo_settings.nsnippets)
		return;
	sn = &todo_settings.snippets[index];
	if (sn->agent_set == set && (!set || sn->agent == agent))
		return;
	sn->agent_set = set;
	if (set)
		sn->agent = agent;
	free(sn->model);
	sn->model = NULL;
	free(sn->effort);
	sn->effort = NULL;
}

/* Change a snippet's model, dropping an effort the model does not take. */
static void
todo_settings_snippet_set_model(u_int index, const char *model)
{
	struct todo_snippet	*sn;
	const char		**levels;
	u_int			 i, n;

	if (index >= todo_settings.nsnippets)
		return;
	sn = &todo_settings.snippets[index];
	free(sn->model);
	if (model != NULL && *model != '\0')
		sn->model = xstrdup(model);
	else
		sn->model = NULL;
	if (sn->effort != NULL) {
		n = todo_agent_efforts(sn->agent, sn->model, &levels);
		for (i = 0; i < n; i++) {
			if (strcmp(levels[i], sn->effort) == 0)
				break;
		}
		if (i == n) {
			free(sn->effort);
			sn->effort = NULL;
		}
	}
}

static void
todo_settings_snippet_set_effort(u_int index, const char *effort)
{
	struct todo_snippet	*sn;

	if (index >= todo_settings.nsnippets)
		return;
	sn = &todo_settings.snippets[index];
	free(sn->effort);
	if (effort != NULL && *effort != '\0')
		sn->effort = xstrdup(effort);
	else
		sn->effort = NULL;
}

/* What a モデル row shows: the model's name, its id, or the dsh-tui
 * note. */
static char *
todo_settings_model_label(enum todo_settings_target target, u_int index)
{
	enum todo_agent	 agent = todo_settings_agent(target, index);
	const char	*model = todo_settings_model(target, index);
	const char	*name;

	if (todo_agents[agent].model_option == NULL)
		return (xstrdup(tr(MSG_SET_SCHEDULE_AGENT_SET)));
	if (model == NULL)
		return (xstrdup(tr(MSG_SET_MODEL_DEFAULT)));
	name = todo_agent_model_name(agent, model);
	return (xstrdup(name != NULL ? name : model));
}

/* What an effort row shows, the same way. */
static char *
todo_settings_effort_label(enum todo_settings_target target, u_int index)
{
	enum todo_agent	 agent = todo_settings_agent(target, index);
	const char	*effort = todo_settings_effort(target, index);

	if (todo_agents[agent].effort_option == NULL)
		return (xstrdup(tr(MSG_SET_SCHEDULE_AGENT_SET)));
	if (effort == NULL)
		return (xstrdup(tr(MSG_SET_MODEL_DEFAULT)));
	return (xstrdup(effort));
}

/* The i-th schedule's name, or NULL; the caller frees. */
static char *
todo_settings_schedule_name(u_int index)
{
	const char	*name;
	char		*trigger;

	if (schedule_get(index, &name, &trigger) != 0)
		return (NULL);
	free(trigger);
	return (xstrdup(name));
}

static void
todo_settings_choice_free(struct todo_settings_choice *ch)
{
	u_int	i;

	for (i = 0; i < ch->n; i++)
		free(ch->values[i]);
	free(ch->values);
	free(ch->value);
	free(ch->name);
	free(ch->text);
	free(ch->model);
	free(ch);
}

/* Whether two models are the same, NULL included. */
static int
todo_settings_same_model(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return (a == b);
	return (strcmp(a, b) == 0);
}

/* Choose the agent or model on a later turn, after the menu has closed. */
static enum cmd_retval
todo_settings_choice_apply(__unused struct cmdq_item *item, void *data)
{
	struct todo_settings_choice	*ch = data;
	struct todo_snippet		*sn;
	const char			*name;
	char				*trigger;
	int				 ok = 0;
	u_int				 i;

	if (ch->target == TODO_TARGET_DEFAULT) {
		/* The list was for the agent, and an effort list also for the
		 * model, the default still has. */
		if (todo_settings.agent == ch->agent &&
		    (!ch->is_effort ||
		    todo_settings_same_model(todo_settings.model, ch->model)) &&
		    (~ch->c->flags & CLIENT_DEAD)) {
			if (ch->is_effort) {
				free(todo_settings.effort);
				todo_settings.effort = ch->value == NULL ?
				    NULL : xstrdup(ch->value);
				todo_save_soon(TODO_SAVE_EFFORT);
			} else
				todo_settings_set_model(ch->value);
			ch->c->flags |= CLIENT_REDRAWSTATUS;
			todo_redraw_clients();
		}
	} else if (ch->target == TODO_TARGET_SCHEDULE) {
		if (schedule_get(ch->index, &name, &trigger) == 0) {
			free(trigger);
			if (ch->name != NULL && strcmp(name, ch->name) == 0 &&
			    (ch->is_agent ||
			    schedule_agent(ch->index) == ch->agent) &&
			    (!ch->is_effort || todo_settings_same_model(ch->model,
			    todo_settings_model(ch->target, ch->index))))
				ok = 1;
		}
	} else if (ch->index < todo_settings.nsnippets &&
	    ch->nsnippets == todo_settings.nsnippets) {
		sn = &todo_settings.snippets[ch->index];
		if (ch->text != NULL && strcmp(sn->text, ch->text) == 0) {
			if ((ch->is_agent || (sn->agent_set &&
			    sn->agent == ch->agent)) &&
			    (!ch->is_effort || todo_settings_same_model(ch->model,
			    todo_settings_model(ch->target, ch->index))))
				ok = 1;
		}
	}
	if (ok && (~ch->c->flags & CLIENT_DEAD)) {
		if (ch->target == TODO_TARGET_SCHEDULE) {
			if (ch->is_agent) {
				for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
					if (ch->value != NULL && strcmp(ch->value,
					    todo_agent_names[
					    schedule_agents[i]]) == 0) {
						schedule_set_agent(ch->index,
						    schedule_agents[i]);
						break;
					}
				}
			} else if (ch->is_effort)
				schedule_set_effort(ch->index, ch->value);
			else
				schedule_set_model(ch->index, ch->value);
		} else {
			if (ch->is_agent) {
				if (ch->value == NULL)
					todo_settings_snippet_set_agent(
					    ch->index, TODO_AGENT_CLAUDE, 0);
				else {
					for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
						if (strcmp(ch->value,
						    todo_agent_names[schedule_agents[
						    i]]) == 0) {
							todo_settings_snippet_set_agent(
							    ch->index,
							    schedule_agents[i], 1);
							break;
						}
					}
				}
			} else if (ch->is_effort)
				todo_settings_snippet_set_effort(ch->index,
				    ch->value);
			else
				todo_settings_snippet_set_model(ch->index,
				    ch->value);
			todo_save_soon(TODO_SAVE_SNIPPETS);
		}
		ch->c->flags |= CLIENT_REDRAWSTATUS;
		todo_redraw_clients();
	}
	server_client_unref(ch->c);
	todo_settings_choice_free(ch);
	return (CMD_RETURN_NORMAL);
}

static void
todo_settings_choice_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data)
{
	struct todo_settings_choice	*ch = data;

	if (idx != UINT_MAX && idx < ch->n &&
	    (~ch->c->flags & CLIENT_DEAD)) {
		if (ch->values[idx] != NULL)
			ch->value = xstrdup(ch->values[idx]);
		cmdq_append(ch->c, cmdq_get_callback(
		    todo_settings_choice_apply, ch));
		return;
	}
	server_client_unref(ch->c);
	todo_settings_choice_free(ch);
}

static void
todo_settings_open_agent(struct client *c, enum todo_settings_target target,
    u_int index)
{
	struct todo_settings_choice	*ch;
	enum todo_agent			 agent;
	char				**items, **values;
	u_int				 n, i, off = 0;
	int				 snippet = (target == TODO_TARGET_SNIPPET);

	if (snippet && index >= todo_settings.nsnippets)
		return;
	n = SCHEDULE_AGENT_COUNT + (snippet ? 1 : 0);
	items = xcalloc(n, sizeof *items);
	values = xcalloc(n, sizeof *values);
	if (snippet) {
		xasprintf(&items[0], tr(MSG_SET_SNIPPET_AGENT_DEFAULT),
		    todo_agent_display_names[todo_settings.agent]);
		off = 1;
	}
	for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
		agent = schedule_agents[i];
		items[off + i] = xstrdup(todo_agent_display_names[agent]);
		values[off + i] = xstrdup(todo_agent_names[agent]);
	}
	ch = xcalloc(1, sizeof *ch);
	ch->c = c;
	c->references++;
	ch->target = target;
	ch->index = index;
	ch->is_agent = 1;
	if (snippet) {
		ch->nsnippets = todo_settings.nsnippets;
		ch->text = xstrdup(todo_settings.snippets[index].text);
	} else if (target == TODO_TARGET_SCHEDULE)
		ch->name = todo_settings_schedule_name(index);
	ch->values = values;
	ch->n = n;
	amux_dialog_open(c, tr(MSG_SET_AGENT_DIALOG), items, n, MENU_FILTER, 0,
	    todo_settings_choice_callback, ch);
	for (i = 0; i < n; i++)
		free(items[i]);
	free(items);
}

/* The model list of the default agent, a schedule, or a snippet. */
static void
todo_settings_open_model(struct client *c, enum todo_settings_target target,
    u_int index)
{
	struct todo_settings_choice	*ch;
	struct todo_model		*models;
	const char			*current;
	char				**items, **values;
	u_int				 count, n, i;
	enum todo_agent			 agent = todo_settings_agent(target, index);
	int				 snippet = (target == TODO_TARGET_SNIPPET);
	int				 found = 0;

	if (todo_agents[agent].model_option == NULL)
		return;
	if (snippet && (index >= todo_settings.nsnippets ||
	    !todo_settings.snippets[index].agent_set))
		return;
	current = todo_settings_model(target, index);
	count = todo_agent_models(agent, &models);
	n = count + 1;
	items = xcalloc(n, sizeof *items);
	values = xcalloc(n, sizeof *values);
	items[0] = xstrdup(tr(MSG_SET_MODEL_DEFAULT));
	for (i = 0; i < count; i++) {
		if (models[i].description != NULL) {
			xasprintf(&items[i + 1], "%s  %s", models[i].name,
			    models[i].description);
		} else
			items[i + 1] = xstrdup(models[i].name);
		values[i + 1] = xstrdup(models[i].id);
		if (current != NULL && strcmp(models[i].id, current) == 0)
			found = 1;
	}
	todo_agent_models_free(models);
	if (current != NULL && !found) {
		n++;
		items = xreallocarray(items, n, sizeof *items);
		values = xreallocarray(values, n, sizeof *values);
		items[n - 1] = xstrdup(current);
		values[n - 1] = xstrdup(current);
	}
	ch = xcalloc(1, sizeof *ch);
	ch->c = c;
	c->references++;
	ch->target = target;
	ch->index = index;
	if (snippet) {
		ch->nsnippets = todo_settings.nsnippets;
		ch->text = xstrdup(todo_settings.snippets[index].text);
	} else if (target == TODO_TARGET_SCHEDULE)
		ch->name = todo_settings_schedule_name(index);
	ch->agent = agent;
	ch->values = values;
	ch->n = n;
	amux_dialog_open(c, tr(MSG_SET_MODEL_DIALOG), items, n, MENU_FILTER, 0,
	    todo_settings_choice_callback, ch);
	for (i = 0; i < n; i++)
		free(items[i]);
	free(items);
}

/* The effort list of the default agent, a schedule, or a snippet. */
static void
todo_settings_open_effort(struct client *c, enum todo_settings_target target,
    u_int index)
{
	struct todo_settings_choice	*ch;
	const char			**levels;
	const char			*current, *model;
	char				**items, **values;
	u_int				 count, n, i;
	enum todo_agent			 agent = todo_settings_agent(target, index);
	int				 snippet = (target == TODO_TARGET_SNIPPET);
	int				 found = 0;

	if (todo_agents[agent].effort_option == NULL)
		return;
	if (snippet && (index >= todo_settings.nsnippets ||
	    !todo_settings.snippets[index].agent_set))
		return;
	model = todo_settings_model(target, index);
	current = todo_settings_effort(target, index);
	count = todo_agent_efforts(agent, model, &levels);
	n = count + 1;
	items = xcalloc(n, sizeof *items);
	values = xcalloc(n, sizeof *values);
	items[0] = xstrdup(tr(MSG_SET_MODEL_DEFAULT));
	for (i = 0; i < count; i++) {
		items[i + 1] = xstrdup(levels[i]);
		values[i + 1] = xstrdup(levels[i]);
		if (current != NULL && strcmp(levels[i], current) == 0)
			found = 1;
	}
	if (current != NULL && !found) {
		n++;
		items = xreallocarray(items, n, sizeof *items);
		values = xreallocarray(values, n, sizeof *values);
		items[n - 1] = xstrdup(current);
		values[n - 1] = xstrdup(current);
	}
	ch = xcalloc(1, sizeof *ch);
	ch->c = c;
	c->references++;
	ch->target = target;
	ch->index = index;
	ch->is_effort = 1;
	if (snippet) {
		ch->nsnippets = todo_settings.nsnippets;
		ch->text = xstrdup(todo_settings.snippets[index].text);
	} else if (target == TODO_TARGET_SCHEDULE)
		ch->name = todo_settings_schedule_name(index);
	ch->agent = agent;
	ch->model = model == NULL ? NULL : xstrdup(model);
	ch->values = values;
	ch->n = n;
	amux_dialog_open(c, "effort", items, n, MENU_FILTER, 0,
	    todo_settings_choice_callback, ch);
	for (i = 0; i < n; i++)
		free(items[i]);
	free(items);
}

static void
todo_settings_change(struct client *c, struct todo_settings_row *row)
{
	struct todo_project	*p;

	switch (row->kind) {
	case TODO_SETTINGS_THEME:
		todo_settings_next_theme(c);
		break;
	case TODO_SETTINGS_WIDTH:
		todo_settings_next_width();
		break;
	case TODO_SETTINGS_AGENT:
		todo_settings_next_agent();
		break;
	case TODO_SETTINGS_AGENT_MODEL:
		todo_settings_open_model(c, TODO_TARGET_DEFAULT, 0);
		break;
	case TODO_SETTINGS_AGENT_EFFORT:
		todo_settings_open_effort(c, TODO_TARGET_DEFAULT, 0);
		break;
	case TODO_SETTINGS_DONE_HOURS:
		todo_settings_next_done_hours();
		break;
	case TODO_SETTINGS_DONE_LIMIT:
		todo_settings_next_done_limit();
		break;
	case TODO_SETTINGS_TITLE_LINES:
		todo_settings_next_title_lines();
		break;
	case TODO_SETTINGS_DATE:
		todo_settings_next_date_format();
		break;
	case TODO_SETTINGS_CARD_ICONS:
		todo_settings_next_card_icons();
		break;
	case TODO_SETTINGS_LANGUAGE:
		todo_settings_next_language();
		break;
	case TODO_SETTINGS_SCHEDULE:
		break;
	case TODO_SETTINGS_SCHEDULE_PROJECT:
		p = todo_settings_project(c);
		if (p != NULL)
			schedule_toggle_project(row->index, p->name);
		break;
	case TODO_SETTINGS_SNIPPET:
		todo_settings_snippet_prompt(c, row->index, 0);
		break;
	case TODO_SETTINGS_SNIPPET_AGENT:
		todo_settings_open_agent(c, TODO_TARGET_SNIPPET,
		    row->index);
		break;
	case TODO_SETTINGS_SNIPPET_MODEL:
		todo_settings_open_model(c, TODO_TARGET_SNIPPET,
		    row->index);
		break;
	case TODO_SETTINGS_SNIPPET_EFFORT:
		todo_settings_open_effort(c, TODO_TARGET_SNIPPET,
		    row->index);
		break;
	case TODO_SETTINGS_SCHEDULE_AGENT:
		todo_settings_open_agent(c, TODO_TARGET_SCHEDULE,
		    row->index);
		break;
	case TODO_SETTINGS_SCHEDULE_MODEL:
		todo_settings_open_model(c, TODO_TARGET_SCHEDULE,
		    row->index);
		break;
	case TODO_SETTINGS_SCHEDULE_EFFORT:
		todo_settings_open_effort(c, TODO_TARGET_SCHEDULE,
		    row->index);
		break;
	case TODO_SETTINGS_SCHEDULE_PROMPT:
		todo_schedule_edit(c, row->index, 0, 1);
		break;
	case TODO_SETTINGS_PROJECT:
		todo_settings_agent_dir_prompt(c, row->index);
		break;
	case TODO_SETTINGS_HEADING:
	case TODO_SETTINGS_SEPARATOR:
	case TODO_SETTINGS_KEY:
		break;
	}
}

/*
 * Handle a key on the settings screen. On the left, j and k pick a category
 * and l or Enter go into its rows; on the rows, h comes back and Enter or l
 * change the row in place.
 */
int
todo_settings_key(struct client *c, key_code key)
{
	struct todo_settings_row	*rows;
	u_int				 n, row;
	int				 handled = 1;

	n = todo_settings_rows(c->todo_settings_category, c, &rows);
	todo_settings_clamp(c, rows, n);
	row = c->todo_settings_row;
	if (key == '\033') {
		c->todo_mode = TODO_MODE_BOARD;
		todo_show_card(c);
	} else if (c->todo_settings_category == TODO_SETTINGS_SCHEDULES &&
	    key == 'a')
		todo_schedule_edit(c, 0, 1, 0);
	else if (c->todo_settings_category == TODO_SETTINGS_SNIPPETS &&
	    key == 'a')
		todo_settings_snippet_prompt(c, 0, 1);
	else if (!c->todo_settings_right) {
		if (todo_is_action_key(TODO_ACTION_DOWN, key)) {
			c->todo_settings_category = (c->todo_settings_category +
			    1) % TODO_SETTINGS_COUNT;
			c->todo_settings_row = 0;
		} else if (todo_is_action_key(TODO_ACTION_UP, key)) {
			c->todo_settings_category = (c->todo_settings_category +
			    TODO_SETTINGS_COUNT - 1) % TODO_SETTINGS_COUNT;
			c->todo_settings_row = 0;
		} else if (todo_is_action_key(TODO_ACTION_RIGHT, key) ||
		    todo_is_action_key(TODO_ACTION_OPEN, key))
			c->todo_settings_right =
			    todo_settings_any_selectable(rows, n);
		else
			handled = 0;
	} else if (!todo_settings_any_selectable(rows, n))
		c->todo_settings_right = 0;
	else if (todo_is_action_key(TODO_ACTION_DOWN, key)) {
		while (++row < n && !todo_settings_selectable(&rows[row]))
			;
		if (row < n)
			c->todo_settings_row = row;
	} else if (todo_is_action_key(TODO_ACTION_UP, key)) {
		while (row-- > 0 && !todo_settings_selectable(&rows[row]))
			;
		if (row < n)
			c->todo_settings_row = row;
	} else if (todo_is_action_key(TODO_ACTION_LEFT, key))
		c->todo_settings_right = 0;
	else if (todo_is_action_key(TODO_ACTION_RIGHT, key) ||
	    todo_is_action_key(TODO_ACTION_OPEN, key))
		todo_settings_change(c, &rows[row]);
	else if (c->todo_settings_category == TODO_SETTINGS_PROJECTS &&
	    key == 'J')
		todo_settings_move_project(c, 1);
	else if (c->todo_settings_category == TODO_SETTINGS_PROJECTS &&
	    key == 'K')
		todo_settings_move_project(c, -1);
	else if (c->todo_settings_category == TODO_SETTINGS_PROJECTS &&
	    key == 'd')
		todo_settings_remove(c);
	else if (c->todo_settings_category == TODO_SETTINGS_SNIPPETS &&
	    key == 'd') {
		todo_settings_remove_snippet(rows[row].index);
		/* With the last one gone, the keys go back to the categories. */
		if (todo_settings.nsnippets == 0)
			c->todo_settings_right = 0;
	} else if (c->todo_settings_category == TODO_SETTINGS_SCHEDULES &&
	    key == 'e')
		todo_schedule_edit(c, rows[row].index, 0, 0);
	else
		handled = 0;
	todo_settings_free(rows, n);
	if (handled)
		c->flags |= CLIENT_REDRAWSTATUS;
	return (handled);
}
