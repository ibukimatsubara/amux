/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Shared declarations of the todo*.c files.
 */

#ifndef TODO_H
#define TODO_H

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

/*
 * These are shared by the todo*.c files; todo.h assumes tmux.h has
 * already been included.
 */

/* TODO item status. */
enum todo_status {
	TODO_STATUS_TODO,
	TODO_STATUS_DOING,
	TODO_STATUS_DONE
};

/* The card a window belongs to: a TODO id, or an Issue or PR number. */
enum todo_card_kind {
	TODO_CARD_TODO,
	TODO_CARD_ISSUE,
	TODO_CARD_PR
};

extern const char *todo_card_kind_names[3];

/* The languages a fixed word can be shown in. */
enum todo_language {
	LANG_EN,
	LANG_JA,
	LANG_COUNT
};

/* Every fixed word on the screen, in the order of the translation table. */
enum todo_message {
	MSG_COL_TODO,
	MSG_COL_IMPLEMENT,
	MSG_COL_REVIEW,
	MSG_COL_APPROVED,
	MSG_HOME_TAB,
	MSG_STATE_TODO,
	MSG_STATE_IMPLEMENTING,
	MSG_STATE_DONE,
	MSG_STATE_REVIEW_WAITING,
	MSG_STATE_REVIEWING,
	MSG_STATE_FIX_WAITING,
	MSG_STATE_FIXING,
	MSG_STATE_DECISION,
	MSG_STATE_MERGE_WAITING,
	MSG_STATE_ACTION_NEEDED,
	MSG_STATUS_DONE,
	MSG_AI_WORKING,
	MSG_AI_WAITING,
	MSG_AI_REPLIED,
	MSG_ACTION_MERGE,
	MSG_ACTION_MERGE_FAILED,
	MSG_ACTION_CLOSE,
	MSG_ACTION_CLOSE_FAILED,
	MSG_ACTION_APPROVE,
	MSG_ACTION_APPROVE_FAILED,
	MSG_CONFLICT_OK,
	MSG_CONFLICT_BAD,
	MSG_CONFLICT_UNKNOWN,
	MSG_DEFERRED,
	MSG_DIALOG_MOVE_DEFERRED,
	MSG_DIALOG_BACK_LIST,
	MSG_KEYS_SHELL,
	MSG_KEYS_DIALOG,
	MSG_KEYS_SETTINGS_LEFT,
	MSG_KEYS_SETTINGS_PROJECTS,
	MSG_KEYS_SETTINGS_ROWS,
	MSG_KEYS_BOARD,
	MSG_AGO_NOW,
	MSG_AGO_MIN,
	MSG_AGO_HOUR,
	MSG_AGO_YESTERDAY,
	MSG_AGO_DAY,
	MSG_AGENT_SHELL,
	MSG_DIALOG_NEW_CONV,
	MSG_DIALOG_OPEN_SHELL,
	MSG_DIALOG_CONVERSATIONS,
	MSG_DIALOG_ALL_CONV,
	MSG_DIALOG_ACTIONS,
	MSG_DIALOG_MERGE,
	MSG_DIALOG_CLOSE,
	MSG_DIALOG_MOVE_PROJECT,
	MSG_DIALOG_NEW_CHAT,
	MSG_CAT_DISPLAY,
	MSG_CAT_PROJECTS,
	MSG_CAT_SCHEDULES,
	MSG_CAT_SNIPPETS,
	MSG_CAT_KEYS,
	MSG_SET_THEME,
	MSG_SET_WIDTH,
	MSG_SET_AGENT,
	MSG_SET_AGENT_MODEL,
	MSG_SET_LANGUAGE,
	MSG_SET_DONE_HOURS,
	MSG_SET_NEVER,
	MSG_SET_HOURS,
	MSG_SET_DONE_LIMIT,
	MSG_SET_ALL,
	MSG_SET_COUNT,
	MSG_SET_TITLE_LINES,
	MSG_SET_LINES,
	MSG_SET_CARD_ICONS,
	MSG_SET_CARD_ICONS_NERD,
	MSG_SET_CARD_ICONS_NONE,
	MSG_SET_SCHEDULE_AGENT,
	MSG_SET_SCHEDULE_MODEL,
	MSG_SET_SCHEDULE_PROMPT,
	MSG_SET_SCHEDULE_AGENT_SET,
	MSG_SET_REMOVE_PROMPT,
	MSG_SET_SNIPPET_PROMPT,
	MSG_SET_AGENT_DIR_PROMPT,
	MSG_SET_AGENT_DIR_ROW,
	MSG_SET_AGENT_DIR_BAD,
	MSG_SET_SNIPPETS_EMPTY,
	MSG_SET_SNIPPETS_KEYS,
	MSG_SET_SNIPPETS_USE,
	MSG_SET_SNIPPET_AGENT_DEFAULT,
	MSG_SET_AGENT_DIALOG,
	MSG_SET_MODEL_DIALOG,
	MSG_SET_MODEL_DEFAULT,
	MSG_LANG_NAME,
	MSG_KEY_BOARD,
	MSG_KEY_OPEN,
	MSG_KEY_FULL,
	MSG_KEY_BROWSE,
	MSG_KEY_MENU,
	MSG_KEY_ADD,
	MSG_KEY_QUICK,
	MSG_KEY_SETTINGS,
	MSG_KEY_REFRESH,
	MSG_KEY_PROJECT,
	MSG_KEY_PREV_PROJECT,
	MSG_KEY_NEXT_PROJECT,
	MSG_KEY_CYCLE,
	MSG_KEY_DOWN,
	MSG_KEY_UP,
	MSG_KEY_LEFT,
	MSG_KEY_RIGHT,
	MSG_KEY_NEXT,
	MSG_KEY_QUIT,
	MSG_KEY_ACTIONS,
	MSG_KEY_BACK,
	MSG_KEY_SETTINGS_SCREEN,
	MSG_KEY_EDIT_SCHEDULE,
	MSG_KEY_ADD_SCHEDULE,
	MSG_KEY_ADD_SNIPPET,
	MSG_KEY_EDIT_SNIPPET,
	MSG_KEY_DELETE_SNIPPET,
	MSG_KEY_CONVERSATIONS,
	MSG_PICKER_REGISTERED,
	MSG_PICKER_RECOMMENDED,
	MSG_VIEW_NO_CARD,
	MSG_VIEW_STATE,
	MSG_VIEW_STATE_ACTION,
	MSG_VIEW_STATE_ACTION_ONLY,
	MSG_VIEW_ACTION_FAILED,
	MSG_ACTION_FAILED,
	MSG_VIEW_LINKED_ISSUES,
	MSG_ONBOARD_AGENTS,
	MSG_ONBOARD_INSTALLED,
	MSG_ONBOARD_MISSING,
	MSG_ONBOARD_FOUND,
	MSG_ONBOARD_AGENTS_KEYS,
	MSG_ONBOARD_IMPORT,
	MSG_ONBOARD_IMPORT_DESC,
	MSG_ONBOARD_NONE,
	MSG_ONBOARD_SELECT,
	MSG_ONBOARD_RESULT,
	MSG_ONBOARD_COUNTS,
	MSG_ONBOARD_CREATED,
	MSG_ONBOARD_EXISTING,
	MSG_ONBOARD_FAILED,
	MSG_ONBOARD_MORE,
	MSG_ONBOARD_CONTINUE,
	MSG_ONBOARD_BACK,
	MSG_ONBOARD_NO_FOLDER,
	MSG_ONBOARD_FOLDER_PROMPT,
	MSG_ONBOARD_PICK,
	MSG_WAITING_TITLE,
	MSG_AGENT_CONTEXT_TODO,
	MSG_AGENT_CONTEXT_PR,
	MSG_AGENT_CONTEXT_ISSUE,
	MSG_SCHEDULE_PROMPT_TODO,
	MSG_SCHEDULE_PROMPT_ISSUE,
	MSG_SCHEDULE_PROMPT_PR,
	MSG_SCHEDULE_EVERY_HOURS,
	MSG_SCHEDULE_FAILED_REVIEW,
	MSG_SCHEDULE_FAILED_FIX,
	MSG_SCHEDULE_FAILED_IMPLEMENT,
	MSG_SCHEDULE_EVERY_MINUTES,
	MSG_SCHEDULE_EVERY_SECONDS,
	MSG_SCHEDULE_DAILY,
	MSG_SCHEDULE_WEEKLY,
	MSG_SCHEDULE_MONTHLY,
	MSG_SCHEDULE_HOOK,
	MSG_DIALOG_SET_DUE,
	MSG_DUE_PROMPT,
	MSG_DUE_INVALID,
	MSG_SET_DATE,
	MSG_DATE_MD,
	MSG_DATE_RELATIVE,
	MSG_DATE_ISO,
	MSG_DUE_TODAY,
	MSG_DUE_IN,
	MSG_DUE_LATE,
	MSG_PRECHECK_FAILED,
	MSG_PRECHECK_PENDING,
	MSG_PRECHECK_CHECKING,
	MSG_PRECHECK_RUN,
	MSG_PRECHECK_SKIP,
	MSG_PRECHECK_EXIT,
	MSG_PRECHECK_SIGNAL,
	MSG_PRECHECK_TIMEOUT,
	MSG_PRECHECK_START,
	MSG_PRECHECK_CWD,
	MSG_SETTINGS_BROKEN,
	MSG_COUNT
};

const char *tr(enum todo_message);

const char *todo_display_title(const char *);

int	todo_date_valid(const char *);

char	*todo_date_display(const char *);

int	todo_date_days(const char *, int *);

int	todo_date_input(const char *, char **);

struct todo_card {
	enum todo_card_kind	 kind;
	int64_t			 id;
};

/* TODO side status actions. */
enum todo_action {
	TODO_ACTION_DOWN,
	TODO_ACTION_UP,
	TODO_ACTION_LEFT,
	TODO_ACTION_RIGHT,
	TODO_ACTION_NEXT,
	TODO_ACTION_ADD,
	TODO_ACTION_QUICK,
	TODO_ACTION_PROJECT,
	TODO_ACTION_CYCLE,
	TODO_ACTION_OPEN,
	TODO_ACTION_FULL,
	TODO_ACTION_BACK,
	TODO_ACTION_MENU,
	TODO_ACTION_PROJECT_PREVIOUS,
	TODO_ACTION_PROJECT_NEXT,
	TODO_ACTION_QUIT,
	TODO_ACTION_SETTINGS,
	TODO_ACTION_REFRESH,
	TODO_ACTION_BROWSE,
	TODO_ACTION_COUNT
};

extern const char *todo_action_names[TODO_ACTION_COUNT];

#define TODO_KEYS_MAX 3

extern const char *todo_action_defaults[TODO_ACTION_COUNT][TODO_KEYS_MAX];

#define TODO_COLUMNS		4

#define TODO_WIDTH_DEFAULT	67

/* Title of a TODO made with A until its first prompt names it. */
#define TODO_WAITING_TITLE	"指示待ち"

/* Asked of a conversation that was working when the amux server stopped. */
#define TODO_OPEN_WINDOWS_RESUME \
	"amux の再起動で中断されました。続きから作業を進めてください。"

/* How a due date is shown on the cards. */
enum todo_date_format {
	TODO_DATE_MD,
	TODO_DATE_RELATIVE,
	TODO_DATE_ISO
};

/* TODO item. */
struct todo {
	char			*uid;
	int64_t			 id;
	char			*title;
	enum todo_status	 status;
	char			*due;		/* YYYY-MM-DD, or NULL */
	time_t			 updated_at;	/* when the status was last set */
	int			 hidden;		/* a done TODO off the board */

	TAILQ_ENTRY(todo)	 entry;
};

TAILQ_HEAD(todo_items, todo);

/* A card state set by hand, kept in amux-todo. */
struct todo_card_state {
	int			 is_pr;
	int64_t			 number;
	char			*state;

	TAILQ_ENTRY(todo_card_state) entry;
};

TAILQ_HEAD(todo_card_states, todo_card_state);

/* The agents a card can open; "agent" in settings.json picks Enter's. */
enum todo_agent {
	TODO_AGENT_CLAUDE,
	TODO_AGENT_CODEX,
	TODO_AGENT_PI,
	TODO_AGENT_DSH_TUI,
	TODO_AGENT_AGY,
	TODO_AGENT_COUNT
};

extern const char *todo_agent_names[TODO_AGENT_COUNT];

extern const char *todo_agent_display_names[TODO_AGENT_COUNT];

/* A conversation of a card, kept in amux-todo. */
struct todo_conversation {
	enum todo_card_kind	 kind;
	int64_t			 number;
	enum todo_agent		 agent;
	char			*model;		/* NULL when none was set */
	char			*session_id;
	char			*title;		/* NULL until the first prompt */
	char			*started_by;	/* NULL when no one was named */
	time_t			 created_at;
	int64_t			 order;		/* recorded in this order */

	TAILQ_ENTRY(todo_conversation) entry;
	RB_ENTRY(todo_conversation) index_entry;
};

TAILQ_HEAD(todo_conversations, todo_conversation);

RB_HEAD(todo_conversation_index, todo_conversation);
RB_PROTOTYPE(todo_conversation_index, todo_conversation, index_entry,
    todo_conversation_index_cmp);

/* A card a project offers to the home, and the column it goes in. */
struct todo_home_candidate {
	u_int			 column;
	int64_t			 project_id;
	struct todo_card	 card;
	int			 group;
	int64_t			 when;
};

/* A project folder the amux-todo server suggests. */
struct todo_candidate {
	char			*dir;
	char			*name;
	int			 history;
};

/* TODOs for a project. */
struct todo_project {
	int64_t			 project_id;
	char			*name;
	char			*dir;
	char			*agent_dir;	/* where conversations start */
	struct todo_items	 todos;
	struct todo_card_states	 card_states;
	struct todo_conversations conversations;
	struct todo_conversation_index conversation_index;
	struct todo_home_candidate *home_cards;
	u_int			 home_count;
	int			 has_todos;
	int64_t			 position;
	int			 archived;

	RB_ENTRY(todo_project)	 entry;
};

RB_HEAD(todo_projects, todo_project);

RB_PROTOTYPE(todo_projects, todo_project, entry, todo_project_cmp);

/* One model an agent can be started with. */
struct todo_model {
	const char	*id;		/* what the agent is started with */
	const char	*name;		/* what the screen shows */
	const char	*description;	/* what the screen shows; may be NULL */
};

/*
 * What differs between the agents: how a model and an effort are passed, the
 * effort levels, and the models. One entry per agent, so the launcher, the
 * settings screen and the API all read the same table.
 */
struct todo_agent_info {
	const char	*model_option;	/* NULL when it takes no model */
	const char	*effort_option;	/* NULL when it takes no effort */
	const char	*effort_prefix;	/* before the effort value */
	const char	*effort_suffix;	/* after the effort value */
	const struct todo_model *named;	/* the models it names itself */
	u_int		 nnamed;
	u_int		(*listed)(const struct todo_model **);
	u_int		(*efforts)(const char *, const char ***);
};

extern const struct todo_agent_info todo_agents[TODO_AGENT_COUNT];

/*
 * The models the agent offers, in a new array of its own; the strings stay
 * with the agent. Free with todo_agent_models_free. Count 0 and NULL when it
 * offers none.
 */
u_int	todo_agent_models(enum todo_agent, struct todo_model **);

void	todo_agent_models_free(struct todo_model *);

const char *todo_agent_model_name(enum todo_agent, const char *);

/*
 * The agent and model a conversation starts with. The caller frees the
 * returned reason, which is NULL when they can start. *modelp is NULL when
 * the agent starts on its own model, otherwise the given model string, not a
 * copy; for dsh-tui it is passed on to start dsh-tui on a home of its own
 * with that route.
 */
char	*todo_agent_resolve(const char *, const char *, enum todo_agent *,
	    const char **);

char	*todo_dsh_tui_route(const char *, char **, char **);

/* The model settings.json gives the agent, or NULL for another or none. */
const char *todo_agent_default_model(enum todo_agent);

/* The effort levels for the model; NULL when the agent takes no effort. */
u_int	todo_agent_efforts(enum todo_agent, const char *, const char ***);

/* The agents a schedule can use, shared by loading, settings and the API. */
#define SCHEDULE_AGENT_COUNT 5

extern const enum todo_agent schedule_agents[SCHEDULE_AGENT_COUNT];

void		todo_redraw_clients(void);
u_int		schedule_precheck_failures(void);
char	       *schedule_precheck_status(u_int, u_int);
enum todo_agent	schedule_agent(u_int);

const char	*schedule_model(u_int);

const char	*schedule_effort(u_int);

void		schedule_set_agent(u_int, enum todo_agent);

void		schedule_set_model(u_int, const char *);

void		schedule_set_effort(u_int, const char *);

u_int		schedule_pi_models(const struct todo_model **);

u_int		schedule_codex_models(const struct todo_model **);

u_int		schedule_agy_models(const struct todo_model **);

u_int		schedule_codex_efforts(const char *, const char ***);

/* What Enter can send to a card's conversation, and the agent it starts. */
struct todo_snippet {
	char		*text;
	int		 agent_set;
	enum todo_agent	 agent;
	char		*model;
	char		*effort;
};

/* Whether a card's number starts with the kind's Nerd Font icon. */
enum todo_card_icons {
	TODO_CARD_ICONS_NERD,
	TODO_CARD_ICONS_NONE
};

/* A colour settings.json gives to one name that starts a conversation. */
struct todo_started_colour {
	char		*name;
	char		*colour;
};

struct todo_webhook {
	char		*url;
	char		**projects;
	char		**kinds;
	char		**events;
};

/* TODO settings from settings.json. */
struct todo_settings {
	key_code	keys[TODO_ACTION_COUNT][TODO_KEYS_MAX];
	u_int		width_percent;
	u_int		title_lines;
	enum todo_date_format date_format;
	enum todo_card_icons card_icons;
	enum todo_agent	agent;
	char		*model;	/* the agent's model, NULL for its own */
	char		*effort;	/* the agent's effort, NULL for its own */
	char		*theme;	/* NULL is the terminal theme */
	enum todo_language language;
	u_int		done_hours;	/* 0: never hide by time */
	u_int		done_limit;	/* 0: show every done TODO */
	struct todo_snippet *snippets;	/* what Enter can send to a card */
	u_int		nsnippets;
	struct todo_webhook *webhooks;	/* where a state change is POSTed */
	u_int		nwebhooks;
	struct todo_started_colour *started_by_colours;	/* by name */
	u_int		nstarted_by_colours;
	struct todo_model *claude_models;	/* what claude_command adds */
	u_int		nclaude_models;
	char		*claude_command;	/* NULL is claude */
};

extern struct todo_projects	 todo_projects;

extern struct todo_settings	 todo_settings;

extern struct bufferevent	*todo_event;

extern struct event		 todo_spin_timer;

/*
 * Colour roles a theme can set. A built-in theme sets them all; a theme file
 * names only the roles it wants to change, and the rest keep the built-in
 * theme of the same name, or the default github-dark.
 */
enum todo_colour_role {
	TODO_ROLE_TEXT,
	TODO_ROLE_TEXT_DIM,
	TODO_ROLE_SEPARATOR,
	TODO_ROLE_SELECTION_BG,
	TODO_ROLE_ACCENT,
	TODO_ROLE_ACTIVE,
	TODO_ROLE_ATTENTION,
	TODO_ROLE_ERROR,
	TODO_ROLE_OK,
	TODO_ROLE_IDLE,
	TODO_ROLE_BY_AGENT,
	TODO_ROLE_BY_CARD,
	TODO_ROLE_BY_SCHEDULE,
	TODO_ROLE_COUNT
};

/* Set while drawing on the selection background. */
extern int todo_on_selection;

/* The state marks and words, in the order of the card state menu. */
struct todo_state_info {
	const char		*name;
	enum todo_message	 text;
	enum todo_colour_role	 role;
};

extern const struct todo_state_info todo_states[];

struct todo_action_info {
	const char		*name;
	enum todo_message	 pending;
	enum todo_message	 failed;
};

extern const struct todo_action_info todo_actions[];

/* The states the card state menu offers in each column, by number key. */
extern const char *todo_column_states[TODO_COLUMNS][6];

/* The settings screen's categories, in the order of its left column. */
enum todo_settings_category {
	TODO_SETTINGS_DISPLAY,
	TODO_SETTINGS_PROJECTS,
	TODO_SETTINGS_SCHEDULES,
	TODO_SETTINGS_SNIPPETS,
	TODO_SETTINGS_KEYS,
	TODO_SETTINGS_COUNT
};

extern struct event		 todo_save_timer;

extern int			 todo_settings_broken;

extern char			**todo_pending_projects;

extern u_int			  todo_pending_project_count;

/* A client to move once the project it chose in the picker has a session. */
struct todo_switch {
	struct client		*c;
	char			*dir;

	TAILQ_ENTRY(todo_switch) entry;
};

TAILQ_HEAD(todo_switches, todo_switch);

extern struct todo_switches todo_switches;

/* Functions the todo*.c files share. */
struct todo_project *todo_project_get(int64_t);

struct todo_project *todo_find_project(int64_t);

u_int
todo_ordered_projects(struct todo_project ***listp);

u_int	todo_column_count(struct session *, u_int);

void	todo_clamp_selection(struct client *);

void	todo_follow_selection(struct client *);

void	todo_clamp_offset(struct client *, struct session *, u_int,
		    u_int, u_int, int);

void	todo_redraw(int64_t, int);

void	todo_set_unlinking(int);

void	todo_spin_callback(int, short, void *);

const struct todo_state_info *
todo_state_find(const char *name);

const struct todo_action_info *
todo_action_find(const char *name);

const struct todo_state_info *todo_card_state(struct session *, int,
		    int64_t, const char *);

/* A card gathered on the home, and the project it belongs to. */
struct todo_home_item {
	int64_t			 project_id;
	struct todo_card	 card;
};

void	todo_home_sort(int64_t);

u_int	todo_home_column_count(u_int);

int	todo_home_card(u_int, u_int, struct todo_home_item *);

struct session *todo_ensure_home(void);

int	todo_board_project(struct session *, int64_t *);

int	todo_is_board(struct session *);

struct winlink *todo_card_ai_window(struct session *,
		    struct todo_card *, const struct github_card *);

const char *todo_card_ai_state(struct session *, struct todo_card *,
		    const struct github_card *);

const char *todo_card_started_by(struct session *, struct todo_card *,
		    const struct github_card *);

void	todo_add_escaped(struct evbuffer *, const char *);

u_int	todo_add_formatted(struct evbuffer *, struct evbuffer *, u_int);

void	todo_add_fg(struct evbuffer *, enum todo_colour_role);

void	todo_add_separator(struct evbuffer *, int);

u_int	todo_card_height(struct client *, struct session *, u_int,
		    u_int);

struct todo *todo_item_at(struct todo_items *, u_int);

struct todo *todo_item_find(struct todo_items *, int64_t);

void	todo_sort_todos(struct session *, struct todo_project *);

void	todo_sort_all(void);

struct todo_project *todo_find_project_dir(const char *);

u_int	todo_history_candidates(struct todo_candidate **);

struct session *todo_ensure_session(int64_t, const char *,
		    const char *);

void	todo_project_update(struct json_node *);

void	todo_usage_update(struct json_node *);

void	todo_usage_clear(void);

char	*todo_usage_status(struct client *, char **);

void	todo_usage_terminal(struct client *);

struct session *
todo_first_project_session(void);

void	todo_open_home(struct client *);

void
todo_start_callback(__unused const char *name, struct event_payload *ep,
    __unused void *data);

void	todo_candidates_update(struct json_node *);

void	todo_switch_free(struct todo_switch *);

char *
todo_short_dir(const char *dir);

void	todo_open_picker(struct client *);

void	todo_first_picker(void);

void	todo_connect(void);

const char *todo_colour(enum todo_colour_role);

const char *todo_started_by_custom(const char *);

void	todo_make_dir(const char *);
int	todo_write_private_file(const char *, const char *);
void	todo_pending_restore(void);
void	todo_pending_flush(void);
void	todo_pending_todos_updated(int64_t, struct todo_items *, struct todo_items *);

char	*todo_json_escape(const char *);

void printflike(1, 2) todo_send(const char *, ...);

void	todo_flush_projects(void);

struct todo *todo_selected(struct client *);

int	todo_window_card(struct window *, struct todo_card *);

u_int	todo_card_windows(struct session *, struct todo_card *,
		    const struct github_card *, struct winlink ***);

int	todo_selected_card(struct client *, struct todo_card *,
		    struct todo **, struct github_card *, struct session **,
		    int64_t *);

struct todo *todo_find_todo(int64_t, int64_t);
const char *todo_todo_uid(int64_t, int64_t);

void	todo_move_project(struct client *, struct todo_card *, int64_t);

struct winlink *todo_card_window(struct session *, struct todo_card *,
		    const struct github_card *, int);

void	todo_draw_view(struct session *, struct winlink *,
		    struct todo_card *, struct todo *, struct github_card *,
		    u_int);

void	todo_show_card(struct client *);

void	todo_show(struct client *);

void	todo_close_finished(struct session *);

int
todo_preview_window(struct window *w);

int	todo_others_typing(struct session *, struct client *);

void	todo_enter(struct client *, struct winlink *);

struct winlink *todo_link_window(struct session *, struct winlink *);

void	todo_enter_card(struct client *, struct session *, struct winlink *);

/*
 * Flags for todo_spawn_card_common: TODO_SPAWN_DETACHED starts the window
 * without switching to it, TODO_SPAWN_DSH_ROUTE lets session start give
 * dsh-tui the route its model names, and TODO_SPAWN_SCHEDULE marks a
 * schedule's window, where no one is there to answer Codex's hook review;
 * without TODO_SPAWN_DSH_ROUTE a dsh-tui model stays unused.
 */
#define TODO_SPAWN_DETACHED 0x1
#define TODO_SPAWN_DSH_ROUTE 0x2
#define TODO_SPAWN_SCHEDULE 0x4

struct winlink *todo_spawn_card_common(struct session *,
		    struct client *, struct cmdq_item *, struct todo_card *, int,
		    enum todo_agent, const char *, const char *, const char *,
		    const char *, int, const char *);

struct winlink *todo_spawn_card(struct session *, struct client *,
		    struct cmdq_item *, struct todo_card *, int);

void	todo_reopen_card(int64_t, enum todo_card_kind, int64_t, const char *,
		    const char *, const char *, const char *);

struct winlink *todo_spawn_card_agent(struct session *, struct client *,
		    struct cmdq_item *, struct todo_card *, enum todo_agent);

void	todo_new(struct client *, struct cmdq_item *, int);

int	todo_card_enter_conversation(struct client *);
void	todo_snippet_dialog(struct client *);

struct window_pane *todo_api_card_pane(struct window *);

void	todo_webhook_ai_state(struct session *, struct window *,
	    const char *, const char *);

void	todo_webhook_card_state(int64_t, int64_t, const char *, const char *,
	    const char *);

void	todo_pane_paste(struct window_pane *, const char *);

int
todo_is_action_key(enum todo_action action, key_code key);

void	todo_menu(struct client *);

void	todo_add_settings(struct evbuffer *, struct client *, u_int);

void	todo_settings_open(struct client *);

char	*todo_snippet_label(const char *);

void	todo_save_callback(int, short, void *);

void	todo_close_session_soon(int64_t);

int	todo_settings_key(struct client *, key_code);

void	todo_set_card_state(struct client *, const char *);

int	todo_card_deferred(struct todo_card *, int64_t);

void	todo_set_deferred(struct client *, int);

void	todo_action(struct client *, const char *);

int	todo_api_github_find(struct session *, int, int64_t,
		    struct github_card *, u_int *);

#endif /* TODO_H */
