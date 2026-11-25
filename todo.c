/*
 * TODO list for the side status line, from the amux-todo server.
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

/* The card a window belongs to: a TODO id, or an Issue or PR number. */
enum todo_card_kind {
	TODO_CARD_TODO,
	TODO_CARD_ISSUE,
	TODO_CARD_PR
};

static const char *todo_card_kind_names[] = {
	"todo",
	"issue",
	"pr"
};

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
	TODO_ACTION_PROJECT,
	TODO_ACTION_CYCLE,
	TODO_ACTION_OPEN,
	TODO_ACTION_BACK,
	TODO_ACTION_MENU,
	TODO_ACTION_PROJECT_PREVIOUS,
	TODO_ACTION_PROJECT_NEXT,
	TODO_ACTION_QUIT,
	TODO_ACTION_SETTINGS,
	TODO_ACTION_COUNT
};

static const char *todo_action_names[] = {
	"down",
	"up",
	"left",
	"right",
	"next",
	"add",
	"project",
	"cycle",
	"open",
	"back",
	"menu",
	"project_previous",
	"project_next",
	"quit",
	"settings"
};

#define TODO_KEYS_MAX 3

static const char *todo_action_defaults[TODO_ACTION_COUNT][TODO_KEYS_MAX] = {
	{ "j" },
	{ "k" },
	{ "h" },
	{ "l" },
	{ "Tab" },
	{ "a" },
	{ "P" },
	{ "Space" },
	{ "Enter" },
	{ "C-]", "C-q", "M-q" },
	{ "m" },
	{ "[" },
	{ "]" },
	{ "q" },
	{ "," }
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

/* A card state set by hand, kept in amux-todo. */
struct todo_card_state {
	int			 is_pr;
	int64_t			 number;
	char			*state;

	TAILQ_ENTRY(todo_card_state) entry;
};
TAILQ_HEAD(todo_card_states, todo_card_state);

/* A Claude Code conversation of a card, kept in amux-todo. */
struct todo_conversation {
	enum todo_card_kind	 kind;
	int64_t			 number;
	char			*session_id;
	char			*title;		/* NULL until the first prompt */
	time_t			 created_at;

	TAILQ_ENTRY(todo_conversation) entry;
};
TAILQ_HEAD(todo_conversations, todo_conversation);

/* TODOs for a project. */
struct todo_project {
	int64_t			 project_id;
	char			*name;
	char			*dir;
	struct todo_items	 todos;
	struct todo_card_states	 card_states;
	struct todo_conversations conversations;
	int			 has_todos;
	int64_t			 position;
	int			 archived;

	RB_ENTRY(todo_project)	 entry;
};
static int	todo_project_cmp(struct todo_project *, struct todo_project *);
RB_HEAD(todo_projects, todo_project);
RB_GENERATE_STATIC(todo_projects, todo_project, entry, todo_project_cmp);

/* The agents a card can open; "agent" in settings.json picks Enter's. */
enum todo_agent {
	TODO_AGENT_CLAUDE,
	TODO_AGENT_CODEX,
	TODO_AGENT_PI,
	TODO_AGENT_DSH_TUI,
	TODO_AGENT_COUNT
};

static const char *todo_agent_names[TODO_AGENT_COUNT] = {
	"claude",
	"codex",
	"pi",
	"dsh-tui"
};

static const char *todo_agent_display_names[TODO_AGENT_COUNT] = {
	"Claude Code",
	"Codex",
	"Pi",
	"dsh-tui"
};

/* TODO settings from settings.json. */
struct todo_settings {
	key_code	keys[TODO_ACTION_COUNT][TODO_KEYS_MAX];
	u_int		width_percent;
	enum todo_agent	agent;
	char		*theme;	/* NULL is the terminal theme */
};

static struct todo_projects	 todo_projects = RB_INITIALIZER(&todo_projects);
static struct todo_settings	 todo_settings = {
	.width_percent = TODO_WIDTH_DEFAULT,
	.agent = TODO_AGENT_CLAUDE
};
static struct bufferevent	*todo_event;
static struct event		 todo_retry;
static struct event		 todo_reshow_timer;
static struct event		 todo_spin_timer;
static int			 todo_fd = -1;
static pid_t			 todo_helper_pid = -1;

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
	TODO_ROLE_COUNT
};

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
	"idle"
};

/* Built-in themes: text, text_dim, separator, selection_bg, accent, active,
 * attention, error, ok, idle. terminal uses only the terminal's own colours. */
static const struct {
	const char	*name;
	const char	*colours[TODO_ROLE_COUNT];
} todo_themes[] = {
	{ "github-dark", { "#e6edf3", "#7d8590", "#30363d", "#1f2a3a",
	    "#2f81f7", "#58a6ff", "#d29922", "#f85149", "#3fb950",
	    "#7d8590" } },
	{ "tokyo-night", { "#c0caf5", "#565f89", "#292e42", "#283457",
	    "#7aa2f7", "#7dcfff", "#e0af68", "#f7768e", "#9ece6a",
	    "#565f89" } },
	{ "catppuccin-mocha", { "#cdd6f4", "#6c7086", "#313244", "#45475a",
	    "#cba6f7", "#89b4fa", "#f9e2af", "#f38ba8", "#a6e3a1",
	    "#6c7086" } },
	{ "nord", { "#eceff4", "#7b88a1", "#434c5e", "#3b4252",
	    "#88c0d0", "#81a1c1", "#ebcb8b", "#bf616a", "#a3be8c",
	    "#7b88a1" } },
	{ "gruvbox-dark", { "#ebdbb2", "#928374", "#3c3836", "#504945",
	    "#fe8019", "#83a598", "#fabd2f", "#fb4934", "#b8bb26",
	    "#928374" } },
	{ "dracula", { "#f8f8f2", "#6272a4", "#44475a", "#44475a",
	    "#bd93f9", "#8be9fd", "#f1fa8c", "#ff5555", "#50fa7b",
	    "#6272a4" } },
	{ "charcoal", { "#c4c4c4", "#6b6b6b", "#2a2a2a", "#2e2e2e",
	    "#e0e0e0", "#6cb6ff", "#e5c07b", "#ff6b6b", "#7ee787",
	    "#6b6b6b" } },
	{ "solarized-dark", { "#93a1a1", "#586e75", "#0a4352", "#073642",
	    "#268bd2", "#2aa198", "#b58900", "#dc322f", "#859900",
	    "#586e75" } },
	{ "rose-pine", { "#e0def4", "#6e6a86", "#26233a", "#2a2738",
	    "#ebbcba", "#c4a7e7", "#f6c177", "#eb6f92", "#9ccfd8",
	    "#6e6a86" } },
	{ "kanagawa", { "#dcd7ba", "#727169", "#2a2a37", "#2d4f67",
	    "#7e9cd8", "#7fb4ca", "#e6c384", "#ff5d62", "#98bb6c",
	    "#727169" } },
	{ "terminal", { "default", "colour8", "colour8", "colour8",
	    "colour6", "colour4", "colour3", "colour1", "colour2",
	    "colour8" } }
};
#define TODO_THEME_DEFAULT "github-dark"

static char *todo_role_colour[TODO_ROLE_COUNT];
/* Set while drawing on the selection background. */
static int todo_on_selection;

/* The state marks and words, in the order of the card state menu. */
static const struct todo_state_info {
	const char		*name;
	const char		*text;
	enum todo_colour_role	 role;
} todo_states[] = {
	{ "todo",		"未着手",		TODO_ROLE_IDLE },
	{ "implementing",	"○実装中",		TODO_ROLE_ACTIVE },
	{ "done",		"✓完了",		TODO_ROLE_OK },
	{ "review_waiting",	"レビュー待ち",		TODO_ROLE_IDLE },
	{ "reviewing",		"○レビュー中",		TODO_ROLE_ACTIVE },
	{ "fix_waiting",	"?修正待ち",		TODO_ROLE_ATTENTION },
	{ "fixing",		"○修正中",		TODO_ROLE_ACTIVE },
	{ "decision",		"!判断待ち",		TODO_ROLE_ERROR },
	{ "merge_waiting",	"✓マージ待ち",		TODO_ROLE_OK },
	{ "action_needed",	"?対応が必要",		TODO_ROLE_ATTENTION }
};

static const struct todo_action_info {
	const char	*name;
	const char	*pending;
	const char	*failed;
} todo_actions[] = {
	{ "merge",	"マージ中",	"!マージ失敗" },
	{ "close",	"クローズ中",	"!クローズ失敗" },
	{ "approve",	"Approve中",	"!Approve失敗" }
};

/* The states the card state menu offers in each column, by number key. */
static const char *todo_column_states[TODO_COLUMNS][6] = {
	{ NULL },
	{ "todo", "implementing", "done", NULL },
	{ "review_waiting", "reviewing", "fix_waiting", "fixing", "decision",
	  NULL },
	{ "merge_waiting", "action_needed", "fixing", NULL }
};

/* The conversations the action dialog lists before a row for all of them. */
#define TODO_DIALOG_CONVERSATIONS 5

/* What a row of the action dialog does. */
enum todo_dialog_type {
	TODO_DIALOG_NONE,
	TODO_DIALOG_NEW,
	TODO_DIALOG_SHELL,
	TODO_DIALOG_CONVERSATION,
	TODO_DIALOG_ALL,
	TODO_DIALOG_ACTION,
	TODO_DIALOG_STATE
};

struct todo_dialog_row {
	enum todo_dialog_type	 type;
	char			*session_id;	/* a conversation amux-todo keeps */
	u_int			 window;	/* or an open window without one */
	const char		*name;		/* the action or state */
};

/* The card the action dialog was opened on and what its rows do. */
struct todo_dialog_data {
	struct client		*c;
	struct todo_card	 card;
	int64_t			 project_id;	/* the project it was opened on */
	struct todo_dialog_row	*rows;
	u_int			 n;
	u_int			 chosen;
};

/* A conversation the dialog lists: kept by amux-todo, open, or both. */
struct todo_dialog_entry {
	struct todo_conversation *conv;
	struct winlink		*wl;
	time_t			 at;
	u_int			 order;
};

/* The settings screen's categories, in the order of its left column. */
enum todo_settings_category {
	TODO_SETTINGS_DISPLAY,
	TODO_SETTINGS_PROJECTS,
	TODO_SETTINGS_SCHEDULES,
	TODO_SETTINGS_KEYS,
	TODO_SETTINGS_COUNT
};

static const char *todo_settings_categories[TODO_SETTINGS_COUNT] = {
	"表示",
	"プロジェクト",
	"スケジュール",
	"ショートカットキー"
};

#define TODO_SETTINGS_LEFT 20

enum todo_settings_kind {
	TODO_SETTINGS_HEADING,
	TODO_SETTINGS_THEME,
	TODO_SETTINGS_WIDTH,
	TODO_SETTINGS_AGENT,
	TODO_SETTINGS_PROJECT,
	TODO_SETTINGS_SCHEDULE,
	TODO_SETTINGS_KEY
};

struct todo_settings_row {
	enum todo_settings_kind	 kind;
	char			*label;
	char			*value;	/* what Enter changes */
	u_int			 index;	/* project or schedule */
};

/*
 * The shortcut key list: a scene heading (no action and no key), or an
 * operation with the keys of its action or a fixed key.
 */
static const struct todo_key_row {
	const char		*text;
	enum todo_action	 action;
	const char		*key;
} todo_key_rows[] = {
	{ "看板", TODO_ACTION_COUNT, NULL },
	{ "開く", TODO_ACTION_OPEN, NULL },
	{ "操作画面を開く", TODO_ACTION_MENU, NULL },
	{ "TODO を足す", TODO_ACTION_ADD, NULL },
	{ "設定を開く", TODO_ACTION_SETTINGS, NULL },
	{ "プロジェクトを開く", TODO_ACTION_PROJECT, NULL },
	{ "前のプロジェクト", TODO_ACTION_PROJECT_PREVIOUS, NULL },
	{ "次のプロジェクト", TODO_ACTION_PROJECT_NEXT, NULL },
	{ "状態を進める", TODO_ACTION_CYCLE, NULL },
	{ "下へ", TODO_ACTION_DOWN, NULL },
	{ "上へ", TODO_ACTION_UP, NULL },
	{ "左の列へ", TODO_ACTION_LEFT, NULL },
	{ "右の列へ", TODO_ACTION_RIGHT, NULL },
	{ "次の列へ", TODO_ACTION_NEXT, NULL },
	{ "抜ける", TODO_ACTION_QUIT, NULL },
	{ "操作画面", TODO_ACTION_COUNT, NULL },
	{ "下へ", TODO_ACTION_DOWN, NULL },
	{ "上へ", TODO_ACTION_UP, NULL },
	{ "開く", TODO_ACTION_OPEN, NULL },
	{ "看板へ戻る", TODO_ACTION_COUNT, "Escape" },
	{ "設定画面", TODO_ACTION_COUNT, NULL },
	{ "下へ", TODO_ACTION_DOWN, NULL },
	{ "上へ", TODO_ACTION_UP, NULL },
	{ "左の列へ", TODO_ACTION_LEFT, NULL },
	{ "右の列へ", TODO_ACTION_RIGHT, NULL },
	{ "開く", TODO_ACTION_OPEN, NULL },
	{ "看板へ戻る", TODO_ACTION_COUNT, "Escape" },
	{ "スケジュールを編集", TODO_ACTION_COUNT, "e" },
	{ "スケジュールを追加", TODO_ACTION_COUNT, "a" },
	{ "会話", TODO_ACTION_COUNT, NULL },
	{ "看板へ戻る", TODO_ACTION_BACK, NULL }
};

static const u_int todo_width_presets[] = { 50, 60, 67, 75, 85 };

/* What the settings screen changed and is still to write to settings.json. */
#define TODO_SAVE_THEME 0x1
#define TODO_SAVE_WIDTH 0x2
#define TODO_SAVE_AGENT 0x4
static int			 todo_save_flags;
static struct event		 todo_save_timer;

/* The theme names the theme row cycles, held onto between Enters. */
static char			**todo_theme_list;
static u_int			 todo_theme_count;

static const char *todo_spinner_frames[] = {
	"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"
};
static u_int			 todo_spinner_frame;
static u_int			 todo_render_spinners;

static char			**todo_pending_projects;
static u_int			  todo_pending_project_count;

/* A project folder the amux-todo server suggests for the picker. */
struct todo_candidate {
	char			*dir;
	char			*name;
	int			 history;
};
static struct todo_candidate	*todo_candidates;
static u_int			 todo_candidate_count;

enum todo_choice_type {
	TODO_CHOICE_PROJECT,
	TODO_CHOICE_HISTORY,
	TODO_CHOICE_CODE
};
struct todo_choice {
	enum todo_choice_type	 type;
	char			*name;
	char			*dir;
};

/* The folders behind the rows of an open picker, by row. */
struct todo_picker_data {
	struct client		 *c;
	char			**dirs;
	u_int			  n;
};

/* A client to move once the project it chose in the picker has a session. */
struct todo_switch {
	struct client		*c;
	char			*dir;

	TAILQ_ENTRY(todo_switch) entry;
};
static TAILQ_HEAD(, todo_switch) todo_switches =
    TAILQ_HEAD_INITIALIZER(todo_switches);

static int			 todo_picker_done;
static struct events_sink	*todo_picker_sink;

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
static void	todo_follow_selection(struct client *);
static void	todo_sel_save(struct client *);
static void	todo_forget_selection(int64_t);
static u_int	todo_column_count(struct session *, u_int);
static u_int	todo_max_count(struct session *);
static int	todo_selected_github(struct client *, struct github_card *,
		    int64_t *);
static void	todo_clamp_offset(struct client *, struct session *, u_int,
		    u_int);
static void	todo_handle_line(const char *);
static void	todo_update(int64_t, struct json_node *);
static void	todo_card_states_update(int64_t, struct json_node *);
static void	todo_conversations_update(int64_t, struct json_node *);
static void	todo_free_conversations(struct todo_project *);
static struct todo_project *todo_find_project(int64_t);
static struct todo_project *todo_project_get(int64_t);
static struct todo_card_state *todo_find_card_state(struct todo_project *,
		    int, int64_t);
static const struct todo_state_info *todo_card_state(struct session *, int,
		    int64_t, const char *);
static void	todo_prune_card_states(int64_t);
static u_int	todo_content_width(struct client *);
static void	todo_column_widths(u_int, u_int *);
static u_int	todo_items_count(struct todo_items *);
static struct todo *todo_item_at(struct todo_items *, u_int);
static void	todo_sort_todos(struct session *, struct todo_project *);
static struct winlink *todo_card_ai_window(struct session *,
		    struct todo_card *, const struct github_card *);
static const char *todo_card_ai_state(struct session *, struct todo_card *,
		    const struct github_card *);
static int64_t	todo_card_ai_at(struct session *, struct todo_card *,
		    const struct github_card *);
static void	todo_add_escaped(struct evbuffer *, const char *);
static u_int	todo_add_text(struct evbuffer *, const char *, u_int);
static u_int	todo_add_formatted(struct evbuffer *, struct evbuffer *, u_int);
static void	todo_add_state(struct evbuffer *,
		    const struct todo_state_info *);
static void	todo_add_ai_state(struct evbuffer *, const char *);
static void	todo_add_spinner(struct evbuffer *);
static void	todo_add_people(struct evbuffer *, char **, u_int);
static u_int	todo_card_line_count(struct session *, u_int, u_int);
static u_int	todo_card_block_height(struct session *, u_int);
static void	todo_add_todo_line(struct evbuffer *, struct todo *,
		    struct session *, u_int);
static void	todo_add_github_line(struct evbuffer *, struct github_card *,
		    struct session *, u_int, u_int, u_int);
static u_int	todo_number_width(int64_t);
static void	todo_add_column_line(struct evbuffer *, struct session *,
		    struct todo_items *, u_int, u_int, u_int, u_int);
static int	todo_client_spinners(struct client *);
static void	todo_spinner_update(void);
static void	todo_spin_callback(int, short, void *);
static void	todo_pad(struct evbuffer *, u_int, u_int);
static void	todo_add_heading(struct evbuffer *, const char *, u_int);
static char	*todo_json_escape(const char *);
static void printflike(1, 2) todo_send(const char *, ...);
static void printflike(2, 3) todo_api_add_text(struct evbuffer *, const char *,
		    ...);
static void	todo_send_add(int64_t, const char *);
static void	todo_send_status(int64_t, enum todo_status);
static void	todo_send_card_state(int64_t, int, int64_t, const char *);
static void	todo_send_add_project(const char *);
static void	todo_queue_project(const char *);
static void	todo_flush_projects(void);
static char	*todo_helper_path(const char *);
static void	todo_project_update(struct json_node *);
static void	todo_close_session_soon(int64_t);
static void	todo_open_first_project(struct client *);
static struct session *todo_ensure_session(int64_t, const char *,
		    const char *);
static struct todo_project *todo_find_project_dir(const char *);
static void	todo_candidates_update(struct json_node *);
static struct todo_choice *todo_choices(u_int *);
static void	todo_switch_free(struct todo_switch *);
static void	todo_choose_project(struct client *, const char *);
static void	todo_open_picker(struct client *);
static void	todo_picker_callback(struct menu *, u_int, key_code, void *);
static int	todo_has_projects(void);
static int	todo_open_first_picker(void);
static void	todo_picker_client_callback(const char *,
		    struct event_payload *, void *);
static void	todo_first_picker(void);
static void	todo_move(struct client *, int, int);
static void	todo_cycle(struct client *);
static struct todo *todo_selected(struct client *);
static u_int	todo_card_windows(struct session *, struct todo_card *,
		    const struct github_card *, struct winlink ***);
static int	todo_window_card(struct window *, struct todo_card *);
static int	todo_selected_card(struct client *, struct todo_card *,
		    struct todo **, struct github_card *);
static int	todo_api_github_find(struct session *, int, int64_t,
		    struct github_card *, u_int *);
static struct winlink *todo_card_window(struct session *, struct todo_card *,
		    const struct github_card *);
static struct winlink *todo_view_window(struct session *, struct client *);
static void	todo_draw_view(struct session *, struct winlink *,
		    struct todo_card *, struct todo *, struct github_card *,
		    u_int);
static void	todo_show_card(struct client *);
static void	todo_show(struct client *);
static int	todo_card_exists(struct session *, struct todo_card *);
static int	todo_others_typing(struct session *, struct client *);
static void	todo_close_gone(struct session *);
static void	todo_close_project(int64_t);
static void	todo_session_changed(const char *, struct event_payload *,
		    void *);
static void	todo_reshow_callback(int, short, void *);
static void	todo_reshow_soon(const char *, struct event_payload *,
		    void *);
static char	*todo_amux_path(void);
static char	*todo_hook_command(const char *, const char *);
static char	*todo_claude_settings(const char *, int64_t,
		    const struct todo_card *);
static char	*todo_uuid(void);
static void	todo_enter(struct client *, struct winlink *);
static struct winlink *todo_spawn_card(struct client *, struct cmdq_item *,
		    struct todo_card *, int);
static struct winlink *todo_spawn_card_agent(struct client *,
		    struct cmdq_item *, struct todo_card *, enum todo_agent);
static struct winlink *todo_spawn_card_common(struct session *,
		    struct client *, struct cmdq_item *, struct todo_card *, int,
		    enum todo_agent, const char *, const char *, int);
static void	todo_open(struct client *, struct cmdq_item *);
static void	todo_new(struct client *, struct cmdq_item *, int);
static void	todo_back(struct client *);
static void	todo_menu(struct client *);
static void	todo_dialog_open(struct client *, int);
static void	todo_add_settings(struct evbuffer *, struct client *, u_int);
static void	todo_settings_open(struct client *);
static int	todo_settings_key(struct client *, key_code);
static void	todo_set_card_state(struct client *, const char *);
static void	todo_action(struct client *, const char *);
static void	todo_prompt_add(struct client *);
static enum prompt_result todo_add_callback(struct client *, void *,
		    const char *, enum prompt_key_result);
static void	todo_add_free(void *);
static void	todo_settings_defaults(void);
static void	todo_save_callback(int, short, void *);
static void	todo_settings_parse(struct json_node *);
static char	*todo_settings_read(void);
static void	todo_make_dir(const char *);
static void	todo_codex_hooks(struct client *);
static char	*todo_pi_extension(void);
static const char *todo_colour(enum todo_colour_role);
static void	todo_add_fg(struct evbuffer *, enum todo_colour_role);
static void	todo_add_rule(struct evbuffer *, u_int, u_int, u_int);
static void	todo_add_separator(struct evbuffer *, int);
static void	todo_theme_defaults(void);
static void	todo_theme_parse(struct json_node *);
static void	todo_theme_load(struct client *);
static const char *todo_theme_current(void);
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
	struct todo_card_state	*cs;

	RB_FOREACH_SAFE(p, todo_projects, &todo_projects, p1) {
		RB_REMOVE(todo_projects, &todo_projects, p);
		while (!TAILQ_EMPTY(&p->todos)) {
			t = TAILQ_FIRST(&p->todos);
			TAILQ_REMOVE(&p->todos, t, entry);
			free(t->title);
			free(t);
		}
		while (!TAILQ_EMPTY(&p->card_states)) {
			cs = TAILQ_FIRST(&p->card_states);
			TAILQ_REMOVE(&p->card_states, cs, entry);
			free(cs->state);
			free(cs);
		}
		todo_free_conversations(p);
		free(p->name);
		free(p->dir);
		free(p);
	}
}

static struct todo_project *
todo_project_get(int64_t project_id)
{
	struct todo_project	*p;

	if ((p = todo_find_project(project_id)) != NULL)
		return (p);
	p = xmalloc(sizeof *p);
	p->project_id = project_id;
	p->name = NULL;
	p->dir = NULL;
	TAILQ_INIT(&p->todos);
	TAILQ_INIT(&p->card_states);
	TAILQ_INIT(&p->conversations);
	p->has_todos = 0;
	p->position = 0;
	p->archived = 0;
	RB_INSERT(todo_projects, &todo_projects, p);
	return (p);
}

static struct todo_project *
todo_find_project(int64_t project_id)
{
	struct todo_project	find;

	find.project_id = project_id;
	return (RB_FIND(todo_projects, &todo_projects, &find));
}

static int
todo_position_cmp(const void *a, const void *b)
{
	const struct todo_project	*pa, *pb;

	pa = *(struct todo_project * const *)a;
	pb = *(struct todo_project * const *)b;

	if (pa->position != pb->position)
		return (pa->position < pb->position ? -1 : 1);
	if (pa->project_id != pb->project_id)
		return (pa->project_id < pb->project_id ? -1 : 1);
	return (0);
}

/* The projects on the project row, in its order. */
static u_int
todo_ordered_projects(struct todo_project ***listp)
{
	struct todo_project	**list = NULL, *p;
	u_int			  n = 0;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || *p->name == '\0' || p->archived)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		list[n++] = p;
	}
	if (n != 0)
		qsort(list, n, sizeof *list, todo_position_cmp);
	*listp = list;
	return (n);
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

/* Remember the card under the cursor, so a later move can keep it selected. */
static void
todo_sel_save(struct client *c)
{
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	int64_t			 project_id;

	c->todo_sel_set = 0;
	if (c->session == NULL)
		return;
	if (c->todo_column == 0) {
		if (!todo_project_id(c->session, &project_id) ||
		    (p = todo_find_project(project_id)) == NULL ||
		    (t = todo_item_at(&p->todos, c->todo_row)) == NULL)
			return;
		c->todo_sel_kind = TODO_CARD_TODO;
		c->todo_sel_id = t->id;
	} else {
		if (!github_card_at(c->session, c->todo_column, c->todo_row,
		    &gc))
			return;
		c->todo_sel_kind = gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
		c->todo_sel_id = gc.number;
	}
	c->todo_sel_set = 1;
}

/*
 * Move the cursor back to the card it had selected, if still on the board.
 * Before the first move, remember the card under the cursor so that a change
 * which moves it is followed too.
 */
static void
todo_sel_follow(struct client *c)
{
	struct todo_project	*p = NULL;
	struct todo		*t;
	struct github_card	 gc;
	int64_t			 project_id;
	u_int			 row, count;

	if (c->session == NULL)
		return;
	if (!c->todo_sel_set)
		todo_sel_save(c);
	if (!c->todo_sel_set)
		return;
	if (c->todo_column == 0) {
		if (!todo_project_id(c->session, &project_id) ||
		    (p = todo_find_project(project_id)) == NULL)
			return;
	}
	count = todo_column_count(c->session, c->todo_column);
	for (row = 0; row < count; row++) {
		if (c->todo_column == 0) {
			if ((t = todo_item_at(&p->todos, row)) == NULL)
				break;
			if (c->todo_sel_kind == TODO_CARD_TODO &&
			    t->id == c->todo_sel_id) {
				c->todo_row = row;
				return;
			}
		} else {
			if (!github_card_at(c->session, c->todo_column, row,
			    &gc))
				break;
			if (c->todo_sel_kind ==
			    (gc.is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE) &&
			    gc.number == c->todo_sel_id) {
				c->todo_row = row;
				return;
			}
		}
	}
	/* The card is gone; the next change starts from the position. */
	c->todo_sel_set = 0;
}

/* Follow the selected card when the board moves it. */
static void
todo_follow_selection(struct client *c)
{
	todo_sel_follow(c);
	todo_clamp_selection(c);
}

/*
 * Move the first visible card so that the selected card is on screen, keeping
 * the list within its bounds. The offset belongs to the client, like the
 * selection.
 */
static void
todo_clamp_offset(struct client *c, struct session *s, u_int count,
    u_int visible)
{
	u_int	i, used;

	if (visible == 0 || count == 0) {
		c->todo_offset = 0;
		return;
	}
	if (c->todo_row >= count)
		c->todo_row = count - 1;
	if (c->todo_offset >= count)
		c->todo_offset = count - 1;
	if (c->todo_row < c->todo_offset)
		c->todo_offset = c->todo_row;
	while (c->todo_offset < c->todo_row) {
		used = 0;
		for (i = c->todo_offset; i <= c->todo_row; i++) {
			used += todo_card_block_height(s, i);
			if (i + 1 == count && used != 0)
				used--;
			if (used > visible)
				break;
		}
		if (used <= visible)
			break;
		c->todo_offset++;
	}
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
		todo_follow_selection(c);
		c->flags |= CLIENT_REDRAWSTATUS;
		todo_show(c);
	}
}

static int
todo_client_spinners(struct client *c)
{
	if (c->session == NULL || status_side_size(c) == 0)
		return (0);
	return (c->todo_spinners != 0);
}

static void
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

/* The GitHub cards of a project changed. */
void
todo_cards_changed(int64_t project_id, int loaded)
{
	if (loaded) {
		todo_prune_card_states(project_id);
		todo_close_project(project_id);
	}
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

static const struct todo_state_info *
todo_state_find(const char *name)
{
	u_int	i;

	if (name == NULL)
		return (NULL);
	for (i = 0; i < nitems(todo_states); i++) {
		if (strcmp(todo_states[i].name, name) == 0)
			return (&todo_states[i]);
	}
	return (NULL);
}

static const struct todo_action_info *
todo_action_find(const char *name)
{
	u_int	i;

	if (name == NULL)
		return (NULL);
	for (i = 0; i < nitems(todo_actions); i++) {
		if (strcmp(todo_actions[i].name, name) == 0)
			return (&todo_actions[i]);
	}
	return (NULL);
}

static struct todo_card_state *
todo_find_card_state(struct todo_project *p, int is_pr, int64_t number)
{
	struct todo_card_state	*cs;

	TAILQ_FOREACH(cs, &p->card_states, entry) {
		if (cs->is_pr == is_pr && cs->number == number)
			return (cs);
	}
	return (NULL);
}

static const struct todo_state_info *
todo_card_state(struct session *s, int is_pr, int64_t number,
    const char *fallback)
{
	struct todo_project	*p;
	struct todo_card_state	*cs;
	const char		*state;
	int64_t			 project_id;

	if (s != NULL && todo_project_id(s, &project_id)) {
		if ((p = todo_find_project(project_id)) != NULL &&
		    (cs = todo_find_card_state(p, is_pr, number)) != NULL)
			return (todo_state_find(cs->state));
		state = schedule_card_state(project_id, is_pr, number);
		if (state != NULL)
			return (todo_state_find(state));
	}
	return (todo_state_find(fallback));
}

/* The newest agent window of a card, not counting its shells. */
static struct winlink *
todo_card_ai_window(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	**wlp, *wl = NULL;
	u_int		 i, n;

	if (s == NULL)
		return (NULL);
	n = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < n; i++) {
		if (options_get_only(wlp[i]->window->options,
		    "@card_shell") == NULL) {
			wl = wlp[i];
			break;
		}
	}
	free(wlp);
	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state") == NULL)
		return (NULL);
	return (wl);
}

/* The AI state of a card's newest agent, not counting its shells. */
static const char *
todo_card_ai_state(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	*wl;
	const char	*state;

	wl = todo_card_ai_window(s, card, gc);
	if (wl == NULL)
		return (NULL);
	state = options_get_string(wl->window->options, "@ai_state");
	if (strcmp(state, "working") == 0 ||
	    strcmp(state, "waiting") == 0 ||
	    strcmp(state, "replied") == 0)
		return (state);
	return (NULL);
}

/* When the card's AI state last changed, 0 if the time is not known. */
static int64_t
todo_card_ai_at(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	*wl;
	const char	*value;

	wl = todo_card_ai_window(s, card, gc);
	if (wl == NULL ||
	    options_get_only(wl->window->options, "@ai_state_at") == NULL)
		return (0);
	value = options_get_string(wl->window->options, "@ai_state_at");
	return (strtoll(value, NULL, 10));
}

static void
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

static u_int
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

static void
todo_add_fg(struct evbuffer *line, enum todo_colour_role role)
{
	evbuffer_add_printf(line, "#[fg=%s]", todo_colour(role));
}

/* A horizontal line, in the accent colour from column from up to to. */
static void
todo_add_rule(struct evbuffer *line, u_int width, u_int from, u_int to)
{
	u_int	i;

	for (i = 0; i < width; i++) {
		if (i == from && from < to)
			todo_add_fg(line, TODO_ROLE_ACCENT);
		else if (i == 0 || i == to)
			todo_add_fg(line, TODO_ROLE_SEPARATOR);
		evbuffer_add(line, "─", strlen("─"));
	}
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_separator(struct evbuffer *line, int accent)
{
	todo_add_fg(line, accent ? TODO_ROLE_ACCENT : TODO_ROLE_SEPARATOR);
	evbuffer_add(line, "│", strlen("│"));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_state(struct evbuffer *line, const struct todo_state_info *info)
{
	todo_add_fg(line, info->role);
	evbuffer_add(line, info->text, strlen(info->text));
	todo_add_fg(line, TODO_ROLE_TEXT);
}

static void
todo_add_spinner(struct evbuffer *line)
{
	todo_add_fg(line, TODO_ROLE_ACTIVE);
	evbuffer_add(line, todo_spinner_frames[todo_spinner_frame %
	    nitems(todo_spinner_frames)],
	    strlen(todo_spinner_frames[todo_spinner_frame %
	    nitems(todo_spinner_frames)]));
	todo_add_fg(line, TODO_ROLE_TEXT);
	todo_render_spinners++;
}

/* The AI state: its mark and its word, both in the state's colour. */
static void
todo_add_ai_state(struct evbuffer *line, const char *state)
{
	if (strcmp(state, "working") == 0) {
		todo_add_spinner(line);
		todo_add_fg(line, TODO_ROLE_ACTIVE);
		evbuffer_add(line, "作業中", strlen("作業中"));
	} else if (strcmp(state, "waiting") == 0) {
		todo_add_fg(line, TODO_ROLE_ATTENTION);
		evbuffer_add(line, "?確認待ち", strlen("?確認待ち"));
	} else if (strcmp(state, "replied") == 0) {
		todo_add_fg(line, TODO_ROLE_OK);
		evbuffer_add(line, "✓返答済み", strlen("✓返答済み"));
	} else
		return;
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

static void
todo_add_conflict(struct evbuffer *line, struct github_card *card)
{
	if (card->conflict != NULL && strcmp(card->conflict, "none") == 0) {
		todo_add_fg(line, TODO_ROLE_OK);
		evbuffer_add(line, "✓競合", strlen("✓競合"));
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else if (card->conflict != NULL &&
	    strcmp(card->conflict, "conflict") == 0) {
		todo_add_fg(line, TODO_ROLE_ERROR);
		evbuffer_add(line, "!競合", strlen("!競合"));
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else {
		todo_add_fg(line, TODO_ROLE_IDLE);
		evbuffer_add(line, "競合", strlen("競合"));
		todo_add_fg(line, TODO_ROLE_TEXT);
	}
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
		todo_add_spinner(line);
		todo_add_fg(line, TODO_ROLE_ACTIVE);
		evbuffer_add(line, "CI", 2);
		todo_add_fg(line, TODO_ROLE_TEXT);
	} else {
		todo_add_fg(line, TODO_ROLE_IDLE);
		evbuffer_add(line, "CI", 2);
		todo_add_fg(line, TODO_ROLE_TEXT);
	}
}

static u_int
todo_card_line_count(struct session *s, u_int column, u_int row)
{
	struct todo_project	*p;
	struct todo		*t;
	struct github_card	 gc;
	struct todo_card	 card;
	int64_t			 project_id;

	if (column != 0) {
		if (!github_card_at(s, column, row, &gc))
			return (0);
		return (4);
	}
	if (!todo_project_id(s, &project_id) ||
	    (p = todo_find_project(project_id)) == NULL ||
	    (t = todo_item_at(&p->todos, row)) == NULL)
		return (0);
	card.kind = TODO_CARD_TODO;
	card.id = t->id;
	if (schedule_todo_failure(project_id, t->id) != NULL)
		return (3);
	if (schedule_todo_state(project_id, t->id) != NULL ||
	    todo_card_ai_state(s, &card, NULL) != NULL)
		return (2);
	return (1);
}

static u_int
todo_card_block_height(struct session *s, u_int row)
{
	u_int	column, lines, height = 0;

	for (column = 0; column < TODO_COLUMNS; column++) {
		lines = todo_card_line_count(s, column, row);
		if (lines > height)
			height = lines;
	}
	if (height == 0)
		return (0);
	return (height + 1);
}

static void
todo_add_todo_line(struct evbuffer *line, struct todo *todo,
    struct session *s, u_int row)
{
	struct todo_card	card;
	const struct todo_state_info *info;
	const char	*ai, *auto_state, *failure, *mark;
	enum todo_colour_role	 role;
	int64_t		 project_id;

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
		todo_add_escaped(line, todo->title);
		return;
	}

	card.kind = TODO_CARD_TODO;
	card.id = todo->id;
	if (row == 1) {
		auto_state = NULL;
		if (s != NULL && todo_project_id(s, &project_id))
			auto_state = schedule_todo_state(project_id, todo->id);
		ai = todo_card_ai_state(s, &card, NULL);
		evbuffer_add(line, "  ", 2);
		if (auto_state != NULL &&
		    (info = todo_state_find(auto_state)) != NULL)
			todo_add_state(line, info);
		if (ai != NULL) {
			if (auto_state != NULL)
				evbuffer_add(line, " ", 1);
			todo_add_ai_state(line, ai);
		}
		return;
	}
	if (row == 2 && s != NULL && todo_project_id(s, &project_id)) {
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
	const struct todo_state_info	*info;
	const struct todo_action_info	*action;
	struct todo_card		 tc;
	const char		*ai, *failure;
	int64_t			 project_id;
	u_int			 i, shown, hidden;
	size_t			 used;

	if (row == 0) {
		evbuffer_add(line, "##", 2);
		evbuffer_add_printf(line, "%lld", (long long)card->number);
		used = EVBUFFER_LENGTH(line);
		for (i = 0; i < card->nissues; i++)
			used += 2 + todo_number_width(card->issues[i]);
		shown = card->nissues;
		for (;;) {
			hidden = card->nissues - shown;
			if (hidden == 0) {
				if (used <= width)
					break;
			} else if (used + 2 + todo_number_width(hidden) <=
			    width)
				break;
			if (shown == 0)
				break;
			shown--;
			used -= 2 + todo_number_width(card->issues[shown]);
		}
		for (i = 0; i < shown; i++) {
			evbuffer_add(line, " ##", 3);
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
		return;
	}
	if (row == 1) {
		todo_add_escaped(line, card->title);
		return;
	}
	if (row == 2) {
		info = todo_card_state(s, card->is_pr, card->number,
		    card->state);
		if (info != NULL)
			todo_add_state(line, info);
		tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
		tc.id = card->number;
		ai = todo_card_ai_state(s, &tc, card);
		if (ai != NULL) {
			if (EVBUFFER_LENGTH(line) != 0)
				evbuffer_add(line, " ", 1);
			todo_add_ai_state(line, ai);
		}
		if (card->pending != NULL &&
		    (action = todo_action_find(card->pending)) != NULL) {
			if (EVBUFFER_LENGTH(line) != 0)
				evbuffer_add(line, " ", 1);
			todo_add_spinner(line);
			todo_add_fg(line, TODO_ROLE_ACTIVE);
			evbuffer_add(line, action->pending,
			    strlen(action->pending));
			todo_add_fg(line, TODO_ROLE_TEXT);
		} else if (card->failed != NULL) {
			if (EVBUFFER_LENGTH(line) != 0)
				evbuffer_add(line, " ", 1);
			action = todo_action_find(card->action);
			todo_add_fg(line, TODO_ROLE_ERROR);
			if (action != NULL)
				evbuffer_add(line, action->failed,
				    strlen(action->failed));
			else
				evbuffer_add(line, "!操作失敗",
				    strlen("!操作失敗"));
			todo_add_fg(line, TODO_ROLE_TEXT);
		}
		if (s != NULL && todo_project_id(s, &project_id)) {
			failure = schedule_card_failure(project_id,
			    card->is_pr, card->number);
			if (failure != NULL) {
				if (EVBUFFER_LENGTH(line) != 0)
					evbuffer_add(line, " ", 1);
				todo_add_fg(line, TODO_ROLE_ERROR);
				evbuffer_add(line, failure, strlen(failure));
				todo_add_fg(line, TODO_ROLE_TEXT);
			}
		}
		return;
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

static void
todo_add_column_line(struct evbuffer *buffer, struct session *s,
    struct todo_items *items, u_int card, u_int column, u_int row, u_int width)
{
	struct evbuffer	*line;
	struct todo	*todo;
	struct github_card gc;

	if (row >= todo_card_line_count(s, column, card)) {
		todo_pad(buffer, 0, width);
		return;
	}
	line = evbuffer_new();
	if (line == NULL)
		fatalx("out of memory");
	if (column == 0) {
		if ((todo = todo_item_at(items, card)) != NULL)
			todo_add_todo_line(line, todo, s, row);
	} else if (github_card_at(s, column, card, &gc))
		todo_add_github_line(line, &gc, s, column, row, width);
	todo_add_formatted(buffer, line, width);
	evbuffer_free(line);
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

struct todo_order {
	struct todo	*todo;
	int		 group;
	int64_t		 when;
};

static int
todo_order_cmp(const void *pa, const void *pb)
{
	const struct todo_order	*a = pa, *b = pb;

	if (a->group != b->group)
		return (a->group < b->group ? -1 : 1);
	if (a->when != b->when)
		return (a->when > b->when ? -1 : 1);
	if (a->todo->id != b->todo->id)
		return (a->todo->id < b->todo->id ? -1 : 1);
	return (0);
}

/* A change by hand keeps the cursor at its row, on the card now there. */
static void
todo_forget_selection(int64_t project_id)
{
	struct client	*c;
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL)
			continue;
		if (!todo_project_id(c->session, &id) || id != project_id)
			continue;
		c->todo_sel_set = 0;
	}
}

/* Put the TODOs in the order the board shows them. */
static void
todo_sort_todos(struct session *s, struct todo_project *p)
{
	struct todo_order	*order;
	struct todo		*t;
	struct todo_card	 card;
	u_int			 n = 0, i;
	int			 done, has_ai;

	TAILQ_FOREACH(t, &p->todos, entry)
		n++;
	if (n == 0)
		return;
	order = xcalloc(n, sizeof *order);
	i = 0;
	TAILQ_FOREACH(t, &p->todos, entry) {
		card.kind = TODO_CARD_TODO;
		card.id = t->id;
		has_ai = (todo_card_ai_state(s, &card, NULL) != NULL);
		done = (t->status == TODO_STATUS_DONE);
		order[i].todo = t;
		if (has_ai && !done) {
			order[i].group = 0;
			order[i].when = todo_card_ai_at(s, &card, NULL);
		} else if (done)
			order[i].group = 3;
		else if (t->status == TODO_STATUS_DOING)
			order[i].group = 1;
		else
			order[i].group = 2;
		i++;
	}
	qsort(order, n, sizeof *order, todo_order_cmp);
	while (!TAILQ_EMPTY(&p->todos)) {
		t = TAILQ_FIRST(&p->todos);
		TAILQ_REMOVE(&p->todos, t, entry);
	}
	for (i = 0; i < n; i++)
		TAILQ_INSERT_TAIL(&p->todos, order[i].todo, entry);
	free(order);
}

/*
 * Where a GitHub card sits in its column: 0 with an AI state, 1 作業中,
 * 2 未着手, 3 完了. For 0, *ai_at is when the AI state last changed.
 */
int
todo_github_order(struct session *s, const struct github_card *card,
    int64_t *ai_at)
{
	struct todo_card		 tc;
	const struct todo_state_info	*info;
	int				 done, has_ai;

	tc.kind = card->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	tc.id = card->number;
	info = todo_card_state(s, card->is_pr, card->number, card->state);
	done = (info != NULL && strcmp(info->name, "done") == 0);
	*ai_at = 0;
	has_ai = (todo_card_ai_state(s, &tc, card) != NULL);
	if (has_ai && !done) {
		*ai_at = todo_card_ai_at(s, &tc, card);
		return (0);
	}
	if (done)
		return (3);
	if (info != NULL &&
	    (strcmp(info->name, "implementing") == 0 ||
	    strcmp(info->name, "reviewing") == 0 ||
	    strcmp(info->name, "fixing") == 0))
		return (1);
	return (2);
}

/* The AI state of a card changed: put the columns in order again. */
void
todo_ai_state_changed(struct session *s)
{
	struct todo_project	*p;
	int64_t			 project_id;

	if (s == NULL || !todo_project_id(s, &project_id))
		return;
	if ((p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(s, p);
	github_cards_resort(project_id);
	todo_redraw(project_id, 0);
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
	const char		*headings[TODO_COLUMNS] = {
		"TODO", "実装", "レビュー", "承認済み"
	};
	struct todo_items	*items = NULL;
	u_int			 count, rows = 0, visible = 0, offset = 0;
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
		rule = (rows >= 4);
		/* On the board, the selected column is outlined in the accent. */
		frame = (c != NULL && !todo_typing(c));
		for (i = 0; i < column; i++)
			from += columns[i] + 1;

		/* The line under the project row, and the board's text colour. */
		todo_add_fg(buffer, TODO_ROLE_TEXT);
		if (rule) {
			todo_add_rule(buffer, width, from,
			    frame ? from + columns[column] + 2 : from);
			line++;
		}

		banner = github_banner(s);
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
			todo_add_heading(buffer, headings[i], columns[i]);
			todo_on_selection = 0;
			todo_add_fg(buffer, TODO_ROLE_TEXT);
			if (selected)
				evbuffer_add(buffer, "#[bg=default]",
				    strlen("#[bg=default]"));
		}
		line++;

		if (todo_project_id(s, &project_id)) {
			p = todo_find_project(project_id);
			if (p != NULL)
				items = &p->todos;
		}
		count = todo_max_count(s);
		if (c != NULL) {
			if (rows >= 4)
				visible = rows - 3;
			else if (rows > 1)
				visible = rows - 1;
			if (banner != NULL && visible > 0)
				visible--;
			todo_clamp_offset(c, s, count, visible);
			offset = c->todo_offset;
		}

		used = 0;
		for (i = offset; i < count; i++) {
			height = todo_card_block_height(s, i);
			if (height == 0)
				continue;
			if (i + 1 == count)
				height--;
			if (c != NULL && i != offset && used + height > visible)
				break;
			for (k = 0; k < height; k++) {
				evbuffer_add(buffer, "#[nl]",
				    strlen("#[nl]"));
				for (j = 0; j < TODO_COLUMNS; j++) {
					todo_add_separator(buffer, frame &&
					    (j == column || j == column + 1));
					selected = (c != NULL && j == column &&
					    i == row &&
					    k < todo_card_line_count(s, j, i));
					if (selected)
						evbuffer_add_printf(buffer,
						    "#[bg=%s]",
						    todo_colour(
						    TODO_ROLE_SELECTION_BG));
					todo_on_selection = selected;
					todo_add_column_line(buffer, s,
					    items, i, j, k, columns[j]);
					todo_on_selection = 0;
					if (selected)
						evbuffer_add(buffer,
						    "#[bg=default]",
						    strlen("#[bg=default]"));
				}
				line++;
			}
			used += height;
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
			todo_add_rule(buffer, width, 0, 0);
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
	char			*out;
	int64_t			 project_id;
	int			 current = 0, first = 1;
	u_int			 n, i;

	if (s == NULL && c != NULL)
		s = c->session;
	if (s != NULL)
		current = todo_project_id(s, &project_id);

	buffer = evbuffer_new();
	if (buffer == NULL)
		fatalx("out of memory");
	n = todo_ordered_projects(&list);
	for (i = 0; i < n; i++) {
		p = list[i];
		if (!first)
			evbuffer_add(buffer, " ", 1);
		first = 0;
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
	if (!first)
		evbuffer_add(buffer, "\xc2\xa0", 2);
	out = xmemdup(EVBUFFER_DATA(buffer), EVBUFFER_LENGTH(buffer));
	evbuffer_free(buffer);
	return (out);
}

/* The app header line, in the theme's dim text. */
char *
todo_header(void)
{
	char	*out;

	xasprintf(&out, "#[fg=%s]amux v0.1.0#[default]",
	    todo_colour(TODO_ROLE_TEXT_DIM));
	return (out);
}

/* The bottom status line: the mode the keys are in, and its keys. */
char *
todo_mode_status(struct client *c)
{
	const char	*mode = "board", *keys;
	int64_t		 project_id;
	char		*out;

	if (c == NULL || !todo_project_id(c->session, &project_id))
		return (xstrdup(""));
	if (todo_typing(c)) {
		mode = "shell";
		keys = "Ctrl+] 看板へ戻る";
	} else if ((c->flags & CLIENT_TODO_DIALOG) &&
	    c->session->curw->window->menu != NULL)
		keys = "j/k 選ぶ  Enter 実行  Esc 閉じる";
	else if (c->todo_mode == TODO_MODE_SETTINGS) {
		mode = "settings";
		if (!c->todo_settings_right)
			keys = "j/k 分類  l 中へ  Esc 看板へ";
		else if (c->todo_settings_category == TODO_SETTINGS_PROJECTS)
			keys = "j/k 選ぶ  J/K 並べ替え  d 一覧から除く  "
			    "h 分類へ  Esc 看板へ";
		else
			keys = "j/k 選ぶ  Enter 変える  h 分類へ  Esc 看板へ";
	} else
		keys = "Enter 会話  m 操作  a 追加  , 設定  [ ] プロジェクト  "
		    "q 閉じる";
	xasprintf(&out, "#[fg=%s,bg=%s] %s #[default] #[fg=%s]%s#[default]",
	    todo_colour(TODO_ROLE_TEXT), todo_colour(TODO_ROLE_ACCENT), mode,
	    todo_colour(TODO_ROLE_TEXT_DIM), keys);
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
	int64_t	project_id;

	if (todo_typing(c))
		return (1);
	return (todo_project_id(c->session, &project_id) &&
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
	int			 is_pr;

	if (wp == NULL || s == NULL ||
	    options_get_only(wp->window->options, "@card_kind") == NULL ||
	    options_get_only(wp->window->options, "@card_id") == NULL)
		return (NULL);
	kind = options_get_string(wp->window->options, "@card_kind");
	id = strtoll(options_get_string(wp->window->options, "@card_id"),
	    NULL, 10);
	if (todo_project_id(s, &project_id)) {
		if (strcmp(kind, "todo") == 0) {
			if ((p = todo_find_project(project_id)) != NULL) {
				TAILQ_FOREACH(t, &p->todos, entry) {
					if (t->id == id) {
						title = t->title;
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

struct session *
todo_project_session(int64_t project_id)
{
	struct session	*s;
	int64_t		 id;

	RB_FOREACH(s, sessions, &sessions) {
		if (todo_project_id(s, &id) && id == project_id)
			return (s);
	}
	return (NULL);
}

int
todo_project_id_by_name(const char *name, int64_t *project_id)
{
	struct todo_project	*p;

	if (name == NULL)
		return (0);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (!p->archived && p->name != NULL &&
		    strcmp(p->name, name) == 0) {
			*project_id = p->project_id;
			return (1);
		}
	}
	return (0);
}

int
todo_project_is_named(int64_t project_id, const char *name)
{
	struct todo_project	*p;

	if (name == NULL || (p = todo_find_project(project_id)) == NULL ||
	    p->archived)
		return (0);
	return (p->name != NULL && strcmp(p->name, name) == 0);
}

static struct todo_project *
todo_find_project_dir(const char *dir)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->dir != NULL && !p->archived && strcmp(p->dir, dir) == 0)
			return (p);
	}
	return (NULL);
}

static struct session *
todo_ensure_session(int64_t project_id, const char *name, const char *dir)
{
	struct session		*s;
	struct winlink		*wl;
	struct options		*oo;
	struct environ		*env;
	struct spawn_context	 sc = { 0 };
	char			*cause = NULL, *base, *sname;
	u_int			 n;

	if (project_id < 1 || *name == '\0' || *dir == '\0')
		return (NULL);
	if ((s = todo_project_session(project_id)) != NULL)
		return (s);
	if ((base = clean_name(name, 0)) == NULL)
		return (NULL);
	sname = xstrdup(base);
	for (n = 2; session_find(sname) != NULL; n++) {
		free(sname);
		xasprintf(&sname, "%s-%u", base, n);
	}
	free(base);

	oo = options_create(global_s_options);
	env = environ_create();
	s = session_create(NULL, sname, dir, env, oo, NULL);
	free(sname);
	options_set_string(s->options, "@project_id", 0, "%lld",
	    (long long)project_id);

	sc.s = s;
	sc.idx = -1;
	sc.flags = SPAWN_EMPTY;
	if ((wl = spawn_window(&sc, &cause)) == NULL) {
		session_destroy(s, 0, __func__);
		free(cause);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_view", 0, "1");
	events_fire_session("session-created", s);
	server_redraw_session_group(s);
	return (s);
}

static void
todo_project_update(struct json_node *project)
{
	struct todo_project	*p;
	struct session		*s;
	struct todo_switch	*ts, *ts1;
	const char		*name, *dir;
	char			*name_copy, *dir_copy;
	int64_t			 id, position;
	int			 archived;

	if (json_find_number(project, "id", &id, NULL) != 0 ||
	    json_find_string(project, "name", &name, NULL) != 0 ||
	    json_find_string(project, "dir", &dir, NULL) != 0)
		return;
	if (json_find_number(project, "position", &position, NULL) != 0)
		position = 0;
	if (json_find_boolean(project, "archived", &archived, NULL) != 0)
		archived = 0;
	name_copy = json_decode_string(name);
	dir_copy = json_decode_string(dir);

	p = todo_project_get(id);
	free(p->name);
	p->name = name_copy;
	free(p->dir);
	p->dir = dir_copy;
	p->position = position;
	p->archived = archived;
	if (archived) {
		if (todo_project_session(id) != NULL)
			todo_close_session_soon(id);
		return;
	}

	s = todo_ensure_session(id, p->name, p->dir);
	if (s == NULL)
		return;
	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c->flags & CLIENT_DEAD)
			todo_switch_free(ts);
		else if (strcmp(ts->dir, p->dir) == 0) {
			server_client_set_session(ts->c, s);
			todo_switch_free(ts);
		}
	}
}

static struct session *
todo_first_project_session(void)
{
	struct todo_project	**list;
	struct session		*s = NULL;
	u_int			  n, i;

	n = todo_ordered_projects(&list);
	for (i = 0; i < n && s == NULL; i++)
		s = todo_project_session(list[i]->project_id);
	free(list);
	return (s);
}

static int
todo_is_start_session(struct session *s)
{
	return (s != NULL &&
	    options_get_only(s->options, "@amux_start") != NULL);
}

/*
 * Move a client on the session plain amux made to the first project of the
 * project row, and close that session once nobody is left on it.
 */
static void
todo_open_first_project(struct client *c)
{
	struct session	*first, *old = c->session;

	if ((c->flags & CLIENT_DEAD) || !todo_is_start_session(old) ||
	    (first = todo_first_project_session()) == NULL)
		return;
	server_client_set_session(c, first);
	if (old->attached == 0) {
		server_destroy_session(old);
		session_destroy(old, 1, __func__);
	}
}

static enum cmd_retval
todo_open_first_project_callback(__unused struct cmdq_item *item, void *data)
{
	struct client	*c = data;

	todo_open_first_project(c);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

/*
 * Move on a later queue turn: closing the old session here would free what
 * server_client_set_session still uses after firing this event.
 */
static void
todo_start_callback(__unused const char *name, struct event_payload *ep,
    __unused void *data)
{
	struct client	*c;

	if ((c = event_payload_get_client(ep, "client")) == NULL ||
	    !todo_is_start_session(c->session) ||
	    todo_first_project_session() == NULL)
		return;
	c->references++;
	cmdq_append(NULL, cmdq_get_callback(todo_open_first_project_callback,
	    c));
}

static void
todo_candidates_update(struct json_node *array)
{
	struct json_node	*node;
	struct todo_candidate	*tc;
	const char		*dir, *name;
	int			 history;
	u_int			 i;

	for (i = 0; i < todo_candidate_count; i++) {
		free(todo_candidates[i].dir);
		free(todo_candidates[i].name);
	}
	free(todo_candidates);
	todo_candidates = NULL;
	todo_candidate_count = 0;

	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "dir", &dir, NULL) != 0 ||
		    json_find_string(node, "name", &name, NULL) != 0 ||
		    json_find_boolean(node, "history", &history, NULL) != 0)
			continue;
		todo_candidates = xreallocarray(todo_candidates,
		    todo_candidate_count + 1, sizeof *todo_candidates);
		tc = &todo_candidates[todo_candidate_count++];
		tc->dir = json_decode_string(dir);
		tc->name = json_decode_string(name);
		tc->history = history;
	}
}

/*
 * The picker rows: registered projects, then the candidates that are not
 * registered, in the order the amux-todo server sent them (history first).
 */
static struct todo_choice *
todo_choices(u_int *count)
{
	struct todo_choice	*list = NULL, *tch;
	struct todo_project	*p, **projects;
	struct todo_candidate	*tc;
	u_int			 n = 0, i, nprojects;

	nprojects = todo_ordered_projects(&projects);
	for (i = 0; i < nprojects; i++) {
		p = projects[i];
		if (p->dir == NULL)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		tch = &list[n++];
		tch->type = TODO_CHOICE_PROJECT;
		tch->name = xstrdup(p->name);
		tch->dir = xstrdup(p->dir);
	}
	free(projects);
	for (i = 0; i < todo_candidate_count; i++) {
		tc = &todo_candidates[i];
		if (todo_find_project_dir(tc->dir) != NULL)
			continue;
		list = xreallocarray(list, n + 1, sizeof *list);
		tch = &list[n++];
		if (tc->history)
			tch->type = TODO_CHOICE_HISTORY;
		else
			tch->type = TODO_CHOICE_CODE;
		tch->name = xstrdup(tc->name);
		tch->dir = xstrdup(tc->dir);
	}
	*count = n;
	return (list);
}

static void
todo_switch_free(struct todo_switch *ts)
{
	TAILQ_REMOVE(&todo_switches, ts, entry);
	server_client_unref(ts->c);
	free(ts->dir);
	free(ts);
}

/*
 * Move the client to the project in dir, registering it first if needed. A
 * new project's session only exists once the server replies; a later choice
 * by the same client replaces the move it is waiting for.
 */
static void
todo_choose_project(struct client *c, const char *dir)
{
	struct todo_project	*p;
	struct todo_switch	*ts, *ts1;
	struct session		*s;
	char			*path;

	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c == c || (ts->c->flags & CLIENT_DEAD))
			todo_switch_free(ts);
	}

	if ((p = todo_find_project_dir(dir)) != NULL) {
		s = todo_ensure_session(p->project_id, p->name, p->dir);
		if (s != NULL)
			server_client_set_session(c, s);
		return;
	}
	if ((path = todo_project_path(c, dir)) == NULL) {
		status_message_set(c, -1, 1, 0, 0, "no such directory: %s", dir);
		return;
	}
	ts = xmalloc(sizeof *ts);
	ts->c = c;
	c->references++;
	ts->dir = path;
	TAILQ_INSERT_TAIL(&todo_switches, ts, entry);
	todo_add_project(path);
}

static char *
todo_short_dir(const char *dir)
{
	static char	 resolved_home[PATH_MAX];
	static int	 resolved;
	const char	*home = find_home(), *bases[2];
	size_t		 len;
	char		*out;
	u_int		 i;

	/* Folders are kept resolved; HOME may be a link, resolved once. */
	if (!resolved && home != NULL) {
		if (realpath(home, resolved_home) == NULL)
			*resolved_home = '\0';
		resolved = 1;
	}
	bases[0] = home;
	bases[1] = resolved_home;
	for (i = 0; i < nitems(bases); i++) {
		if (bases[i] == NULL || *bases[i] == '\0')
			continue;
		len = strlen(bases[i]);
		if (strncmp(dir, bases[i], len) == 0 &&
		    (dir[len] == '/' || dir[len] == '\0')) {
			xasprintf(&out, "~%s", dir + len);
			return (out);
		}
	}
	return (xstrdup(dir));
}

/*
 * Switch on a later queue turn: switching can destroy the old session and its
 * window (destroy-unattached), which the menu key handling still uses.
 */
static enum cmd_retval
todo_picker_choose(__unused struct cmdq_item *item, void *data)
{
	struct todo_picker_data	*pd = data;

	if (~pd->c->flags & CLIENT_DEAD)
		todo_choose_project(pd->c, pd->dirs[0]);
	server_client_unref(pd->c);
	free(pd->dirs[0]);
	free(pd->dirs);
	free(pd);
	return (CMD_RETURN_NORMAL);
}

static void
todo_picker_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data)
{
	struct todo_picker_data	*pd = data;
	struct todo_picker_data	*chosen;
	u_int			 i;

	if (idx != UINT_MAX && (~pd->c->flags & CLIENT_DEAD)) {
		chosen = xmalloc(sizeof *chosen);
		chosen->c = pd->c;
		chosen->dirs = xmalloc(sizeof *chosen->dirs);
		chosen->dirs[0] = xstrdup(pd->dirs[idx]);
		chosen->n = 1;
		cmdq_append(pd->c, cmdq_get_callback(todo_picker_choose,
		    chosen));
	} else
		server_client_unref(pd->c);
	for (i = 0; i < pd->n; i++)
		free(pd->dirs[i]);
	free(pd->dirs);
	free(pd);
}

/*
 * Open the picker from the projects and candidates already here, so it never
 * waits for the disk or the amux-todo server.
 */
static void
todo_open_picker(struct client *c)
{
	struct todo_picker_data	 *pd;
	struct todo_choice	 *list;
	const char		 *label;
	char			**rows, **dirs;
	u_int			  n, i, w, nw = 0, dw = 0;

	list = todo_choices(&n);
	rows = xcalloc(n == 0 ? 1 : n, sizeof *rows);
	dirs = xcalloc(n == 0 ? 1 : n, sizeof *dirs);
	for (i = 0; i < n; i++) {
		dirs[i] = todo_short_dir(list[i].dir);
		if ((w = utf8_cstrwidth(list[i].name)) > nw)
			nw = w;
		if ((w = utf8_cstrwidth(dirs[i])) > dw)
			dw = w;
	}
	for (i = 0; i < n; i++) {
		switch (list[i].type) {
		case TODO_CHOICE_PROJECT:
			label = "登録済み";
			break;
		case TODO_CHOICE_HISTORY:
			label = "おすすめ";
			break;
		default:
			label = "~/Code";
			break;
		}
		xasprintf(&rows[i], "%s%*s%s%*s%s", list[i].name,
		    (int)(nw + 2 - utf8_cstrwidth(list[i].name)), "", dirs[i],
		    (int)(dw + 2 - utf8_cstrwidth(dirs[i])), "", label);
		free(dirs[i]);
		dirs[i] = list[i].dir;
		free(list[i].name);
	}
	free(list);

	pd = xmalloc(sizeof *pd);
	pd->c = c;
	c->references++;
	pd->dirs = dirs;
	pd->n = n;
	amux_dialog_open(c, "プロジェクトを開く", rows, n, MENU_FILTER, 0,
	    todo_picker_callback, pd);
	for (i = 0; i < n; i++)
		free(rows[i]);
	free(rows);
}

static int
todo_has_projects(void)
{
	struct todo_project	*p;

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->dir != NULL && !p->archived)
			return (1);
	}
	return (0);
}

/*
 * Open the picker for a client on a session amux made without a project, if
 * there is one. Sessions nobody is attached to are skipped so a detached amux
 * sharing the amux-todo server does not take the picker.
 */
static int
todo_open_first_picker(void)
{
	struct client	*c;
	int64_t		 id;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session == NULL || (c->flags & CLIENT_DEAD) ||
		    todo_project_id(c->session, &id))
			continue;
		/* A picker the user has opened keeps what they typed. */
		if (c->session->curw->window->menu == NULL)
			todo_open_picker(c);
		return (1);
	}
	return (0);
}

static void
todo_picker_client_callback(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	if (todo_has_projects() || todo_open_first_picker()) {
		events_remove_sink(todo_picker_sink);
		todo_picker_sink = NULL;
	}
}

/*
 * With no project registered when the first candidates arrive, open the
 * picker once. They can arrive before the first client is attached; a project
 * added before then means the picker is not needed.
 */
static void
todo_first_picker(void)
{
	if (todo_picker_done)
		return;
	todo_picker_done = 1;
	if (!todo_has_projects() && !todo_open_first_picker()) {
		todo_picker_sink = events_add_sink("client-session-changed",
		    todo_picker_client_callback, NULL);
	}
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

	p = todo_project_get(project_id);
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
		todo->title = json_decode_string(title);
		todo->status = st;
		TAILQ_INSERT_TAIL(&p->todos, todo, entry);
	}
	p->has_todos = 1;
	todo_sort_todos(todo_project_session(project_id), p);
	schedule_todos_changed(project_id);
	todo_close_project(project_id);
	todo_forget_selection(project_id);
	todo_redraw(project_id, 0);
}

static void
todo_card_states_update(int64_t project_id, struct json_node *states)
{
	struct todo_project	*p = todo_project_get(project_id);
	struct todo_card_state	*cs, *cs1;
	struct json_node	*node;
	const char		*kind, *state;
	int64_t			 number;

	TAILQ_FOREACH_SAFE(cs, &p->card_states, entry, cs1) {
		TAILQ_REMOVE(&p->card_states, cs, entry);
		free(cs->state);
		free(cs);
	}
	for (node = json_array_first(states); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0 ||
		    json_find_string(node, "state", &state, NULL) != 0)
			continue;
		cs = xmalloc(sizeof *cs);
		if (strcmp(kind, "pr") == 0)
			cs->is_pr = 1;
		else if (strcmp(kind, "issue") == 0)
			cs->is_pr = 0;
		else {
			free(cs);
			continue;
		}
		cs->number = number;
		cs->state = json_decode_string(state);
		TAILQ_INSERT_TAIL(&p->card_states, cs, entry);
	}
	github_cards_resort(project_id);
	todo_redraw(project_id, 0);
}

static void
todo_free_conversations(struct todo_project *p)
{
	struct todo_conversation	*tc;

	while ((tc = TAILQ_FIRST(&p->conversations)) != NULL) {
		TAILQ_REMOVE(&p->conversations, tc, entry);
		free(tc->session_id);
		free(tc->title);
		free(tc);
	}
}

static void
todo_conversations_update(int64_t project_id, struct json_node *array)
{
	struct todo_project		*p = todo_project_get(project_id);
	struct todo_conversation	*tc;
	struct json_node		*node;
	const char			*kind, *session_id, *title;
	int64_t				 number, created_at;
	u_int				 i;

	todo_free_conversations(p);
	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "kind", &kind, NULL) != 0 ||
		    json_find_number(node, "number", &number, NULL) != 0 ||
		    json_find_string(node, "session_id", &session_id,
		    NULL) != 0 ||
		    json_find_number(node, "created_at", &created_at,
		    NULL) != 0)
			continue;
		for (i = 0; i < nitems(todo_card_kind_names); i++) {
			if (strcmp(kind, todo_card_kind_names[i]) == 0)
				break;
		}
		if (i == nitems(todo_card_kind_names))
			continue;
		tc = xcalloc(1, sizeof *tc);
		tc->kind = i;
		tc->number = number;
		tc->session_id = json_decode_string(session_id);
		if (json_find_string(node, "title", &title, NULL) == 0)
			tc->title = json_decode_string(title);
		tc->created_at = created_at;
		TAILQ_INSERT_TAIL(&p->conversations, tc, entry);
	}
}

/* Drop the states of cards that amux-github no longer has on the board. */
static void
todo_prune_card_states(int64_t project_id)
{
	struct todo_project	*p = todo_find_project(project_id);
	struct todo_card_state	*cs, *cs1;

	if (p == NULL)
		return;
	TAILQ_FOREACH_SAFE(cs, &p->card_states, entry, cs1) {
		if (github_card_exists_project(project_id, cs->is_pr,
		    cs->number))
			continue;
		todo_send_card_state(project_id, cs->is_pr, cs->number, NULL);
		TAILQ_REMOVE(&p->card_states, cs, entry);
		free(cs->state);
		free(cs);
	}
}

static void
todo_handle_line(const char *line)
{
	struct json_node	*root, *array, *node, *project;
	struct client		*c, *c1;
	const char		*event;
	int64_t			 project_id;

	/* A conversation's title is null until its first prompt. */
	if ((root = json_parse_extended(line, NULL)) == NULL)
		return;

	if (json_find_string(root, "event", &event, NULL) == 0) {
		if (strcmp(event, "todos") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "todos", &array, NULL) == 0)
			todo_update(project_id, array);
		else if (strcmp(event, "projects") == 0 &&
		    json_find_array(root, "projects", &array, NULL) == 0) {
			for (node = json_array_first(array); node != NULL;
			    node = json_array_next(node))
				todo_project_update(node);
			/*
			 * At server start the client can attach before the
			 * project sessions exist.
			 */
			TAILQ_FOREACH_SAFE(c, &clients, entry, c1)
				todo_open_first_project(c);
			todo_redraw(0, 1);
		} else if (strcmp(event, "candidates") == 0 &&
		    json_find_array(root, "candidates", &array, NULL) == 0) {
			todo_candidates_update(array);
			todo_first_picker();
		} else if (strcmp(event, "card_states") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "states", &array, NULL) == 0) {
			todo_card_states_update(project_id, array);
		} else if (strcmp(event, "conversations") == 0 &&
		    json_find_number(root, "project_id", &project_id,
		    NULL) == 0 &&
		    json_find_array(root, "conversations", &array,
		    NULL) == 0)
			todo_conversations_update(project_id, array);
	} else if (json_find_object(root, "project", &project, NULL) == 0) {
		todo_project_update(project);
		todo_redraw(0, 1);
	}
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

	if (todo_event != NULL)
		return;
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
	todo_helper_pid = -1;
	todo_send("{\"op\":\"subscribe\"}\n");
	todo_flush_projects();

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
	if (todo_event == NULL)
		todo_helper_pid = todo_spawn_helper("amux-todo");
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
	todo_settings.agent = TODO_AGENT_CLAUDE;
	free(todo_settings.theme);
	todo_settings.theme = NULL;
}

static void
todo_settings_parse(struct json_node *root)
{
	struct json_node	*keys;
	const char		*value;
	key_code		 key;
	char			*copy, *cp;
	int64_t			 width;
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

/* The colour a theme role is set to, as a tmux style colour string. */
static const char *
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
	char	*input;
	long	 size;
	size_t	 n;

	f = fopen(path, "rb");
	if (f == NULL)
		return (NULL);
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
	    fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return (NULL);
	}
	input = xmalloc((size_t)size + 1);
	n = fread(input, 1, (size_t)size, f);
	fclose(f);
	input[n] = '\0';
	return (input);
}

int
todo_write_file(const char *path, const char *data)
{
	FILE	*f;
	size_t	 len = strlen(data);
	char	*tmp, real[PATH_MAX];
	int	 error;

	/* A symlinked file, from dotfiles say, is written through the link. */
	if (realpath(path, real) != NULL)
		path = real;
	/* Write beside it and rename, so a failed write keeps the old file. */
	xasprintf(&tmp, "%s.amux", path);
	if ((f = fopen(tmp, "wb")) == NULL) {
		free(tmp);
		return (-1);
	}
	error = (fwrite(data, 1, len, f) != len);
	if (fclose(f) != 0)
		error = 1;
	if (!error && rename(tmp, path) != 0)
		error = 1;
	if (error)
		unlink(tmp);
	free(tmp);
	return (error ? -1 : 0);
}

/* Make a directory and its parents, ignoring ones already there. */
static void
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
 * A problem with the theme is shown to c, when there is one.
 */
void
todo_reload_settings(struct client *c)
{
	struct json_node	*root;
	char			*input;

	todo_theme_names_free();
	todo_unbind_keys();
	todo_settings_defaults();
	todo_theme_defaults();
	if ((input = todo_settings_read()) != NULL) {
		root = json_parse(input, NULL);
		if (root != NULL) {
			todo_settings_parse(root);
			json_destroy_node(root);
		}
		free(input);
	}
	todo_theme_load(c);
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

void
todo_add(int64_t project_id, const char *title)
{
	todo_send_add(project_id, title);
}

int64_t
todo_todo_last_id(int64_t project_id)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 last = 0;

	if ((p = todo_find_project(project_id)) == NULL)
		return (0);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id > last)
			last = t->id;
	}
	return (last);
}

int64_t
todo_todo_find(int64_t project_id, const char *title, int64_t min_id)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 found = 0;

	if ((p = todo_find_project(project_id)) == NULL)
		return (0);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id < min_id || strcmp(t->title, title) != 0)
			continue;
		if (found == 0 || t->id < found)
			found = t->id;
	}
	return (found);
}

const char *
todo_todo_title(int64_t project_id, int64_t id)
{
	struct todo_project	*p;
	struct todo		*t;

	if ((p = todo_find_project(project_id)) == NULL)
		return (NULL);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id == id)
			return (t->title);
	}
	return (NULL);
}

static void
todo_send_add_project(const char *dir)
{
	char	*escaped;

	escaped = todo_json_escape(dir);
	todo_send("{\"op\":\"add_project\",\"dir\":\"%s\"}\n", escaped);
	free(escaped);
}

/* Resolve a project folder the same way as "project add". */
char *
todo_project_path(struct client *c, const char *dir)
{
	struct stat	 sb;
	char		 resolved[PATH_MAX];
	char		*path;

	if (dir == NULL || *dir == '\0')
		return (NULL);
	if (*dir == '/')
		path = xstrdup(dir);
	else if (strcmp(dir, "~") == 0 || strncmp(dir, "~/", 2) == 0)
		xasprintf(&path, "%s%s", find_home(), dir + 1);
	else
		xasprintf(&path, "%s/%s", server_client_get_cwd(c, NULL), dir);
	if (realpath(path, resolved) == NULL ||
	    stat(resolved, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
		free(path);
		return (NULL);
	}
	free(path);
	return (xstrdup(resolved));
}

static void
todo_queue_project(const char *dir)
{
	todo_pending_projects = xreallocarray(todo_pending_projects,
	    todo_pending_project_count + 1, sizeof *todo_pending_projects);
	todo_pending_projects[todo_pending_project_count++] = xstrdup(dir);
}

static void
todo_flush_projects(void)
{
	u_int	i;

	for (i = 0; i < todo_pending_project_count; i++) {
		todo_send_add_project(todo_pending_projects[i]);
		free(todo_pending_projects[i]);
	}
	free(todo_pending_projects);
	todo_pending_projects = NULL;
	todo_pending_project_count = 0;
}

void
todo_add_project(const char *dir)
{
	if (todo_event == NULL) {
		todo_connect();
		if (todo_event == NULL) {
			todo_queue_project(dir);
			return;
		}
	}
	todo_send_add_project(dir);
}

static void
todo_send_status(int64_t id, enum todo_status status)
{
	todo_send("{\"op\":\"set_status\",\"id\":%lld,\"status\":\"%s\"}\n",
	    (long long)id, todo_status_names[status]);
}

static void
todo_send_card_state(int64_t project_id, int is_pr, int64_t number,
    const char *state)
{
	char	*escaped;

	if (state == NULL) {
		todo_send("{\"op\":\"set_card_state\",\"project_id\":%lld,"
		    "\"kind\":\"%s\",\"number\":%lld,\"state\":null}\n",
		    (long long)project_id, is_pr ? "pr" : "issue",
		    (long long)number);
		return;
	}
	escaped = todo_json_escape(state);
	todo_send("{\"op\":\"set_card_state\",\"project_id\":%lld,"
	    "\"kind\":\"%s\",\"number\":%lld,\"state\":\"%s\"}\n",
	    (long long)project_id, is_pr ? "pr" : "issue",
	    (long long)number, escaped);
	free(escaped);
}

static void
todo_move(struct client *c, int dcolumn, int drow)
{
	u_int	count, max;
	u_int	column;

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
	if (column != c->todo_column) {
		c->todo_column = column;
		c->todo_row = 0;
	}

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
	todo_sel_save(c);
	c->flags |= CLIENT_REDRAWSTATUS;
	todo_show(c);
}

static void
todo_cycle(struct client *c)
{
	struct todo		*t;
	struct todo_project	*p;
	enum todo_status	 status;
	int64_t			 project_id;
	int			 have_project;

	t = todo_selected(c);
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
	have_project = todo_project_id(c->session, &project_id);
	if (have_project && (p = todo_find_project(project_id)) != NULL)
		todo_sort_todos(c->session, p);
	todo_clamp_selection(c);
	todo_sel_save(c);
	if (have_project)
		todo_redraw(project_id, 0);
	else
		todo_show(c);
}

static struct todo *
todo_selected(struct client *c)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 project_id;
	u_int			 row = 0;

	if (c == NULL || c->session == NULL || c->todo_column != 0)
		return (NULL);
	todo_clamp_selection(c);
	if (!todo_project_id(c->session, &project_id))
		return (NULL);
	p = todo_find_project(project_id);
	if (p == NULL)
		return (NULL);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (row == c->todo_row)
			return (t);
		row++;
	}
	return (NULL);
}

static int
todo_window_card(struct window *w, struct todo_card *card)
{
	const char	*value, *errstr;
	u_int		 i;

	if (options_get_only(w->options, "@card_kind") == NULL ||
	    options_get_only(w->options, "@card_id") == NULL)
		return (0);
	value = options_get_string(w->options, "@card_kind");
	for (i = 0; i < nitems(todo_card_kind_names); i++) {
		if (strcmp(value, todo_card_kind_names[i]) == 0)
			break;
	}
	if (i == nitems(todo_card_kind_names))
		return (0);
	card->kind = i;
	value = options_get_string(w->options, "@card_id");
	card->id = strtonum(value, 0, LLONG_MAX, &errstr);
	return (errstr == NULL);
}

/*
 * The windows of a card, newest first. A PR counts the windows of its linked
 * Issues as its own, because the Issue's card turned into the PR's card. A PR
 * without its own windows still uses the lowest-numbered Issue's first.
 */
static u_int
todo_card_windows(struct session *s, struct todo_card *card,
    const struct github_card *gc, struct winlink ***wlp)
{
	struct winlink		*wl, **list = NULL, *swap;
	struct todo_card	 card1;
	int64_t			 lowest = 0;
	u_int			 n = 0, i, j, m;
	int			 own = 0;

	RB_FOREACH(wl, winlinks, &s->windows) {
		if (!todo_window_card(wl->window, &card1))
			continue;
		if (card1.kind == card->kind && card1.id == card->id)
			own = 1;
		else {
			/* A PR also counts its linked Issues' windows. */
			if (card->kind != TODO_CARD_PR || gc == NULL ||
			    card1.kind != TODO_CARD_ISSUE)
				continue;
			for (i = 0; i < gc->nissues; i++) {
				if (gc->issues[i] == card1.id)
					break;
			}
			if (i == gc->nissues)
				continue;
			if (lowest == 0 || card1.id < lowest)
				lowest = card1.id;
		}
		list = xreallocarray(list, n + 1, sizeof *list);
		list[n++] = wl;
	}
	/* Window ids are handed out in creation order and never reused. */
	for (i = 1; i < n; i++) {
		swap = list[i];
		for (j = i; j > 0 && list[j - 1]->window->id < swap->window->id;
		    j--)
			list[j] = list[j - 1];
		list[j] = swap;
	}
	if (card->kind == TODO_CARD_PR && !own && lowest != 0) {
		/* The lowest-numbered Issue's windows come first. */
		m = 0;
		for (i = 0; i < n; i++) {
			if (!todo_window_card(list[i]->window, &card1) ||
			    card1.kind != TODO_CARD_ISSUE ||
			    card1.id != lowest)
				continue;
			swap = list[i];
			for (j = i; j > m; j--)
				list[j] = list[j - 1];
			list[m++] = swap;
		}
	}
	*wlp = list;
	return (n);
}

static int
todo_selected_card(struct client *c, struct todo_card *card, struct todo **tp,
    struct github_card *gc)
{
	struct todo	*t;

	*tp = NULL;
	if (c->todo_column == 0) {
		if ((t = todo_selected(c)) == NULL)
			return (0);
		*tp = t;
		card->kind = TODO_CARD_TODO;
		card->id = t->id;
		return (1);
	}
	todo_clamp_selection(c);
	if (!github_card_at(c->session, c->todo_column, c->todo_row, gc))
		return (0);
	card->kind = gc->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	card->id = gc->number;
	return (1);
}

/* The newest window of a card, the one the right side and Enter use. */
static struct winlink *
todo_card_window(struct session *s, struct todo_card *card,
    const struct github_card *gc)
{
	struct winlink	**wlp, *wl = NULL;
	u_int		 n;

	n = todo_card_windows(s, card, gc, &wlp);
	if (n != 0)
		wl = wlp[0];
	free(wlp);
	return (wl);
}

/* The window showing the selected card's details, made on first use. */
static struct winlink *
todo_view_window(struct session *s, struct client *c)
{
	struct winlink		*wl;
	struct spawn_context	 sc = { 0 };
	char			*cause = NULL;

	RB_FOREACH(wl, winlinks, &s->windows) {
		if (options_get_only(wl->window->options, "@card_view") != NULL)
			return (wl);
	}
	sc.s = s;
	sc.tc = c;
	sc.idx = -1;
	sc.flags = SPAWN_EMPTY|SPAWN_DETACHED;
	if ((wl = spawn_window(&sc, &cause)) == NULL) {
		free(cause);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_view", 0, "1");
	return (wl);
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
static void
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
		todo_view_text(buffer, 0, "カードがありません", width, 1);
	else if (card->kind == TODO_CARD_TODO) {
		switch (t->status) {
		case TODO_STATUS_DOING:
			state = "作業中";
			break;
		case TODO_STATUS_DONE:
			state = "完了";
			break;
		default:
			state = "未着手";
			break;
		}
		others = 2;
		row += todo_view_text(buffer, row, "TODO", width, 1);
		row += todo_view_text(buffer, row, t->title, width,
		    wp->sy > others ? wp->sy - others : 1);
		xasprintf(&line, "状態: %s", state);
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
			state = "実装";
		else if (column == 2)
			state = "レビュー";
		else
			state = "承認済み";
		if (gc->pending != NULL &&
		    (act = todo_action_find(gc->pending)) != NULL)
			xasprintf(&action, " %s", act->pending);
		else if (gc->failed != NULL) {
			act = todo_action_find(gc->action);
			if (act != NULL)
				xasprintf(&action, " %s", act->failed);
			else
				action = xstrdup(" !操作失敗");
		} else
			action = xstrdup("");
		info = todo_card_state(s, gc->is_pr, gc->number, gc->state);
		if (info == NULL)
			xasprintf(&line, "状態: %s%s", state, action);
		else {
			xasprintf(&line, "状態: %s %s%s", state,
			    info->text, action);
		}
		free(action);
		row += todo_view_text(buffer, row, line, width, 1);
		free(line);

		if (others == 3) {
			issues = xstrdup("紐づく Issue: ");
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

/*
 * Show the selected card on the right: its window, or its details. Only looks
 * at what amux already holds; the keys stay on the board.
 */
static void
todo_show_card(struct client *c)
{
	struct session		*s = c->session;
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc;
	int64_t			 project_id;
	int			 found;

	if (s == NULL || !todo_project_id(s, &project_id) ||
	    todo_others_typing(s, c))
		return;
	found = todo_selected_card(c, &card, &t, &gc);
	wl = found ? todo_card_window(s, &card, &gc) : NULL;
	if (wl == NULL) {
		if ((wl = todo_view_window(s, c)) == NULL)
			return;
		todo_draw_view(s, wl, found ? &card : NULL, t, &gc,
		    c->todo_column);
	}
	if (session_set_current(s, wl) == 0) {
		wl->window->latest = c;
		recalculate_sizes();
		server_redraw_session(s);
	}
}

/* Show the selected card unless the client's keys are in a window. */
static void
todo_show(struct client *c)
{
	if (!todo_typing(c))
		todo_show_card(c);
}

static int
todo_card_exists(struct session *s, struct todo_card *card)
{
	struct todo_project	*p;
	struct todo		*t;
	int64_t			 project_id;

	if (card->kind != TODO_CARD_TODO)
		return (github_card_exists(s, card->kind == TODO_CARD_PR,
		    card->id));
	/* Until amux-todo sends the list, keep every TODO's window. */
	if (!todo_project_id(s, &project_id) ||
	    (p = todo_find_project(project_id)) == NULL || !p->has_todos)
		return (1);
	TAILQ_FOREACH(t, &p->todos, entry) {
		if (t->id == card->id)
			return (1);
	}
	return (0);
}

/*
 * Close the windows of cards that left the board. A window a client entered
 * stays until that client's keys come back to the board.
 */
static void
todo_close_gone(struct session *s)
{
	struct winlink		 *wl;
	struct client		 *c;
	struct todo_card	  card;
	struct window		**gone = NULL;
	u_int			  n = 0, i;
	int64_t			  project_id;

	if (s == NULL || !todo_project_id(s, &project_id))
		return;
	RB_FOREACH(wl, winlinks, &s->windows) {
		if (!todo_window_card(wl->window, &card) ||
		    todo_card_exists(s, &card))
			continue;
		TAILQ_FOREACH(c, &clients, entry) {
			if (c->session == s && (c->flags & CLIENT_TODO_WINDOW) &&
			    c->todo_window == wl->window->id)
				break;
		}
		if (c != NULL)
			continue;
		gone = xreallocarray(gone, n + 1, sizeof *gone);
		gone[n++] = wl->window;
	}
	/* Keep a window so the session survives the last card window. */
	if (n != 0)
		todo_view_window(s, NULL);
	for (i = 0; i < n; i++)
		server_kill_window(gone[i], 0);
	free(gone);
}

static void
todo_close_project(int64_t project_id)
{
	struct session	*s, *s1;
	int64_t		 id;

	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (todo_project_id(s, &id) && id == project_id)
			todo_close_gone(s);
	}
}

/* Whether the window is the board's preview: a card's window or details. */
static int
todo_preview_window(struct window *w)
{
	struct todo_card	card;

	return (options_get_only(w->options, "@card_view") != NULL ||
	    todo_window_card(w, &card));
}

/*
 * Whether the keys are in a window: the card window the client entered, or a
 * window opened by hand in a project, which is not the board's.
 */
int
todo_typing(struct client *c)
{
	struct session	*s = c->session;
	struct window	*w;
	int64_t		 project_id;

	if (s == NULL || s->curw == NULL)
		return (0);
	w = s->curw->window;
	if ((c->flags & CLIENT_TODO_WINDOW) && w->id == c->todo_window)
		return (1);
	return (todo_project_id(s, &project_id) && !todo_preview_window(w));
}

/*
 * Whether a client of the session other than this one is in the card window it
 * entered. A window opened by hand counts for every client at once, so it is
 * left to each client's own todo_typing.
 */
static int
todo_others_typing(struct session *s, struct client *except)
{
	struct client	*c;

	if (s->curw == NULL)
		return (0);
	TAILQ_FOREACH(c, &clients, entry) {
		if (c != except && c->session == s &&
		    (c->flags & CLIENT_TODO_WINDOW) &&
		    s->curw->window->id == c->todo_window)
			return (1);
	}
	return (0);
}

/* Whether the client is on the board, which only shows the window. */
int
todo_view_only(struct client *c)
{
	int64_t	project_id;

	return (todo_project_id(c->session, &project_id) && !todo_typing(c));
}

static void
todo_session_changed(__unused const char *name, struct event_payload *ep,
    __unused void *data)
{
	struct client	*c;

	if ((c = event_payload_get_client(ep, "client")) == NULL)
		return;
	c->todo_sel_set = 0;
	/* Settings are not per project: taking one off keeps them open. */
	if (c->todo_mode != TODO_MODE_SETTINGS)
		c->todo_mode = TODO_MODE_BOARD;
	todo_show(c);
}

static void
todo_reshow_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct client		*c;
	struct session		*s, *s1;
	struct todo_project	*p;
	int64_t			 project_id;

	/* A window that left takes its AI state with it. */
	RB_FOREACH_SAFE(s, sessions, &sessions, s1) {
		if (!todo_project_id(s, &project_id))
			continue;
		if ((p = todo_find_project(project_id)) != NULL)
			todo_sort_todos(s, p);
		github_cards_resort(project_id);
	}

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			todo_show(c);
	}
}

/*
 * A closed window makes tmux pick another one, which may not be the selected
 * card's. Fires before the winlink is removed, so show the card afterwards. A
 * resized window gets the details drawn again to fit.
 */
static void
todo_reshow_soon(__unused const char *name,
    __unused struct event_payload *ep, __unused void *data)
{
	struct timeval	tv = { 0 };

	evtimer_add(&todo_reshow_timer, &tv);
}

/* The absolute path of the running amux, or NULL. */
char *
todo_self_path(void)
{
	char	path[PATH_MAX];
#ifdef __APPLE__
	if (proc_pidpath(getpid(), path, sizeof path) > 0)
		return (xstrdup(path));
#elif defined(__linux__)
	ssize_t	n;

	n = readlink("/proc/self/exe", path, sizeof path - 1);
	if (n > 0) {
		path[n] = '\0';
		return (xstrdup(path));
	}
#endif
	return (NULL);
}

/* A program installed next to amux, or NULL. */
char *
todo_sibling_path(const char *name)
{
	char	*self, *slash, *path;

	if ((self = todo_self_path()) == NULL)
		return (NULL);
	if ((slash = strrchr(self, '/')) != NULL)
		*slash = '\0';
	xasprintf(&path, "%s/%s", self, name);
	free(self);
	if (access(path, X_OK) == 0)
		return (path);
	free(path);
	return (NULL);
}

static char *
todo_amux_path(void)
{
	char	*path;

	if ((path = todo_self_path()) != NULL)
		return (path);
	return (xstrdup(getprogname()));
}

static char *
todo_hook_command(const char *amux, const char *state)
{
	char	*command;

	xasprintf(&command, "'%s' set -w -t \"$AMUX_PANE\" @ai_state %s",
	    amux, state);
	return (command);
}

/*
 * Claude Code's hooks: the AI state for the card, the first prompt names
 * the conversation in amux-todo, and SessionStart replaces the window's
 * conversation when /clear or /resume starts another one. The hook is told
 * which card it belongs to.
 */
static char *
todo_claude_settings(const char *amux, int64_t project_id,
    const struct todo_card *card)
{
	char	*command, *working, *title, *waiting, *stop, *settings;
	char	*session_set, *session_record;
	char	*path;

	command = todo_hook_command(amux, "working");
	working = todo_json_escape(command);
	free(command);
	if ((path = todo_helper_path("amux-todo")) == NULL)
		path = xstrdup("amux-todo");
	xasprintf(&command, "'%s' conversation-title %lld %s %lld || true", path,
	    (long long)project_id, todo_card_kind_names[card->kind],
	    (long long)card->id);
	free(path);
	title = todo_json_escape(command);
	free(command);
	if ((path = todo_helper_path("amux-todo")) == NULL)
		path = xstrdup("amux-todo");
	xasprintf(&command, "'%s' conversation-session %lld %s %lld || true", path,
	    (long long)project_id, todo_card_kind_names[card->kind],
	    (long long)card->id);
	free(path);
	session_record = todo_json_escape(command);
	free(command);
	xasprintf(&command,
	    "if [ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ]; then "
	    "input=$(cat); "
	    "src=$(printf '%%s\\n' \"$input\" | sed -n "
	    "'s/.*\"source\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "case \"$src\" in startup|clear|resume) "
	    "new=$(printf '%%s\\n' \"$input\" | sed -n "
	    "'s/.*\"session_id\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p'); "
	    "[ -z \"$new\" ] || \"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" "
	    "@conversation \"$new\" >/dev/null 2>&1;; esac; fi; :");
	session_set = todo_json_escape(command);
	free(command);
	command = todo_hook_command(amux, "waiting");
	waiting = todo_json_escape(command);
	free(command);
	xasprintf(&command, "if grep -q '\"background_tasks\":\\[{'; "
	    "then s=working; else s=replied; fi; "
	    "'%s' set -w -t \"$AMUX_PANE\" @ai_state \"$s\"", amux);
	stop = todo_json_escape(command);
	free(command);

	xasprintf(&settings,
	    "{\"hooks\":{"
	    "\"UserPromptSubmit\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"},{\"type\":\"command\","
	    "\"command\":\"%s\",\"async\":true}]}],"
	    "\"SessionStart\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"},{\"type\":\"command\","
	    "\"command\":\"%s\",\"async\":true}]}],"
	    "\"Notification\":[{\"matcher\":\"permission_prompt\","
	    "\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}],"
	    "\"Stop\":[{\"hooks\":[{\"type\":\"command\","
	    "\"command\":\"%s\"}]}]}}", working, title, session_set,
	    session_record, waiting, stop);
	free(working);
	free(title);
	free(session_set);
	free(session_record);
	free(waiting);
	free(stop);
	return (settings);
}

/* A random (version 4) UUID, the session id Claude Code is started with. */
static char *
todo_uuid(void)
{
	u_char	 b[16];
	char	*out;

	arc4random_buf(b, sizeof b);
	b[6] = (b[6] & 0x0f) | 0x40;
	b[8] = (b[8] & 0x3f) | 0x80;
	xasprintf(&out, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
	    "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5],
	    b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	return (out);
}

/* A Codex hook that only does anything inside an amux card pane. */
static char *
todo_codex_hook_command(const char *state)
{
	char	*command;

	xasprintf(&command,
	    "[ -n \"${AMUX_PANE-}\" ] && [ -n \"${AMUX_BIN-}\" ] && "
	    "\"$AMUX_BIN\" set -w -t \"$AMUX_PANE\" @ai_state %s "
	    ">/dev/null 2>&1; cat >/dev/null 2>&1; :", state);
	return (command);
}

/* Whether a Codex event already holds one of amux's hooks. */
static int
todo_codex_hook_found(struct json_node *event)
{
	struct json_node	*group, *hooks, *hook;
	const char		*command;

	for (group = json_array_first(event); group != NULL;
	    group = json_array_next(group)) {
		if (json_find_array(group, "hooks", &hooks, NULL) != 0)
			continue;
		for (hook = json_array_first(hooks); hook != NULL;
		    hook = json_array_next(hook)) {
			if (json_find_string(hook, "command", &command,
			    NULL) == 0 && strstr(command, "AMUX_PANE") != NULL)
				return (1);
		}
	}
	return (0);
}

static void
todo_codex_hook_add(struct json_node *event, const char *state)
{
	struct json_node	*group, *hooks, *hook;
	char			*command;

	command = todo_codex_hook_command(state);
	group = json_add_object(event, NULL);
	hooks = json_add_array(group, "hooks");
	hook = json_add_object(hooks, NULL);
	json_add_string(hook, "type", "command");
	json_add_string(hook, "command", command);
	free(command);
}

/*
 * Add amux's hooks to ~/.codex/hooks.json, keeping the user's own. A file
 * that cannot be read as JSON is left alone and reported.
 */
static void
todo_codex_hooks(struct client *c)
{
	static const struct {
		const char	*event;
		const char	*state;
	} events[] = {
		{ "UserPromptSubmit", "working" },
		{ "PermissionRequest", "waiting" },
		{ "Stop", "replied" }
	};
	const char		*home = find_home();
	struct json_node	*root, *hooks, *event;
	char			*dir, *path, *input, *output;
	u_int			 i;
	int			 changed = 0;

	if (home == NULL)
		return;
	xasprintf(&dir, "%s/.codex", home);
	xasprintf(&path, "%s/hooks.json", dir);
	input = todo_read_file(path);
	if (input == NULL) {
		if (access(path, F_OK) == 0)
			goto unreadable;
		todo_make_dir(dir);
		root = json_parse("{\"hooks\":{}}", NULL);
	} else {
		root = json_parse(input, NULL);
		free(input);
		if (root == NULL)
			goto unreadable;
	}
	if (json_find_object(root, "hooks", &hooks, NULL) != 0) {
		if (json_find(root, "hooks") != NULL)
			goto unreadable_root;
		hooks = json_add_object(root, "hooks");
	}
	for (i = 0; i < nitems(events); i++) {
		event = json_find(hooks, events[i].event);
		if (event == NULL)
			event = json_add_array(hooks, events[i].event);
		else if (json_get_array(event, &event) != 0)
			goto unreadable_root;
		if (todo_codex_hook_found(event))
			continue;
		todo_codex_hook_add(event, events[i].state);
		changed = 1;
	}
	if (changed) {
		output = json_to_string(root);
		if (todo_write_file(path, output) != 0)
			log_debug("could not write %s", path);
		free(output);
	}
	json_destroy_node(root);
	goto out;

unreadable_root:
	json_destroy_node(root);
unreadable:
	if (c != NULL) {
		status_message_set(c, -1, 1, 0, 0,
		    "codex hooks not readable: %s", path);
	}
out:
	free(path);
	free(dir);
}

/* The Pi extension that reports the agent's state as OSC 7501. */
static char *
todo_pi_extension(void)
{
	static const char extension[] =
	    "import type { ExtensionAPI } from "
	    "\"@earendil-works/pi-coding-agent\";\n"
	    "\n"
	    "function report(state: string): void {\n"
	    "\tprocess.stdout.write(`\\x1b]7501;state=${state}:app=pi"
	    "\\x1b\\\\`);\n"
	    "}\n"
	    "\n"
	    "export default function (pi: ExtensionAPI) {\n"
	    "\tlet running = false;\n"
	    "\tpi.on(\"agent_start\", async () => {\n"
	    "\t\trunning = true;\n"
	    "\t\treport(\"working\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_start\", async () => {\n"
	    "\t\treport(\"blocked\");\n"
	    "\t});\n"
	    "\tpi.on(\"ui_prompt_end\", async () => {\n"
	    "\t\treport(running ? \"working\" : \"done\");\n"
	    "\t});\n"
	    "\tpi.on(\"agent_settled\", async () => {\n"
	    "\t\trunning = false;\n"
	    "\t\treport(\"done\");\n"
	    "\t});\n"
	    "}\n";
	const char *home = find_home();
	char	*dir, *path, *old;

	if (home == NULL)
		return (NULL);
	xasprintf(&dir, "%s/.local/state/amux", home);
	todo_make_dir(dir);
	xasprintf(&path, "%s/pi-extension.ts", dir);
	free(dir);
	old = todo_read_file(path);
	if (old == NULL || strcmp(old, extension) != 0) {
		if (todo_write_file(path, extension) != 0)
			log_debug("could not write %s", path);
	}
	free(old);
	return (path);
}

/* Give the client's keys to a card's window, and show it. */
static void
todo_enter(struct client *c, struct winlink *wl)
{
	struct session	*s = c->session;

	if (session_set_current(s, wl) == 0)
		server_redraw_session(s);
	s->curw->window->latest = c;
	recalculate_sizes();
	c->flags |= (CLIENT_TODO_WINDOW|CLIENT_REDRAWSTATUS);
	c->todo_window = wl->window->id;
}

/* Escape a string as the inside of a TOML basic string. */
static char *
todo_toml_escape(const char *s)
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
			if (c < 0x20 || c == 0x7f)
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

/*
 * Tell an agent which Issue, PR or TODO its conversation is for, and in which
 * folder to work. NULL when the project or the card is not known yet.
 */
static char *
todo_card_context(struct session *s, struct todo_card *card)
{
	struct todo_project	*p;
	struct github_card	 gc;
	const char		*repo, *title;
	char			*dir, *out;
	int64_t			 project_id;
	u_int			 column;
	int			 found = 0;

	if (!todo_project_id(s, &project_id))
		return (NULL);
	if ((p = todo_find_project(project_id)) == NULL || p->dir == NULL)
		return (NULL);
	dir = todo_short_dir(p->dir);
	out = NULL;
	if (card->kind == TODO_CARD_TODO) {
		title = todo_todo_title(project_id, card->id);
		if (title != NULL) {
			xasprintf(&out, "対象: TODO「%s」\n"
			    "プロジェクトのフォルダ: %s", title, dir);
		}
	} else if ((repo = github_repo(project_id)) != NULL) {
		if (card->kind == TODO_CARD_PR) {
			found = github_card_find(project_id, 1, card->id,
			    &gc);
		} else {
			found = todo_api_github_find(s, 0, card->id, &gc,
			    &column);
		}
		if (found && gc.title != NULL) {
			if (card->kind == TODO_CARD_PR) {
				xasprintf(&out, "対象: %s の PR #%lld\n"
				    "タイトル: %s\n"
				    "URL: https://github.com/%s/pull/%lld\n"
				    "プロジェクトのフォルダ: %s\n"
				    "PRのブランチで作業を行う", repo,
				    (long long)card->id, gc.title, repo,
				    (long long)card->id, dir);
			} else {
				xasprintf(&out, "対象: %s の Issue #%lld\n"
				    "タイトル: %s\n"
				    "URL: https://github.com/%s/issues/%lld\n"
				    "プロジェクトのフォルダ: %s\n"
				    "worktreeを切って実装を行う", repo,
				    (long long)card->id, gc.title, repo,
				    (long long)card->id, dir);
			}
		}
	}
	free(dir);
	return (out);
}

/*
 * The -c developer_instructions value for Codex: the card's text after the
 * one already in ~/.codex/config.toml, which -c would otherwise replace. Only
 * a one-line basic string there is kept.
 */
static void
todo_codex_option(char **option, const char *escaped)
{
	const char	*home = find_home();
	char		*path, *input = NULL, *line, *next, *cp, *end;
	char		*kept = NULL;

	if (home != NULL) {
		xasprintf(&path, "%s/.codex/config.toml", home);
		input = todo_read_file(path);
		free(path);
	}
	for (next = input; next != NULL && kept == NULL;) {
		line = strsep(&next, "\n");
		if (*line == '[')
			break;
		if (strncmp(line, "developer_instructions", 22) != 0)
			continue;
		cp = strchr(line, '"');
		end = strrchr(line, '"');
		if (cp != NULL && end != NULL && end > cp)
			kept = xstrndup(cp + 1, end - cp - 1);
	}
	free(input);
	if (kept != NULL && *kept != '\0') {
		xasprintf(option, "developer_instructions=\"%s\\n\\n%s\"",
		    kept, escaped);
	} else
		xasprintf(option, "developer_instructions=\"%s\"", escaped);
	free(kept);
}

/*
 * A new window for a card: an agent, or a shell when told to. Claude Code
 * starts a new conversation with a session id of its own, or resumes the one
 * given.
 */
static struct winlink *
todo_spawn_card_common(struct session *s, struct client *c,
    struct cmdq_item *item, struct todo_card *card, int shell,
    enum todo_agent agent, const char *prompt, const char *resume,
    int detached)
{
	struct spawn_context		 sc = { 0 };
	struct todo_project		*p;
	struct environ			*env;
	struct winlink			*wl;
	int64_t				 project_id = 0;
	char				*amux, *settings, *extension;
	char				*cause = NULL, **argv = NULL;
	char				*context = NULL, *escaped, *option;
	char				*conversation = NULL;
	u_int				 argc = 0;

	todo_project_id(s, &project_id);
	env = environ_create();
	amux = todo_amux_path();
	environ_set(env, "AMUX_BIN", 0, "%s", amux);
	if (!shell) {
		context = todo_card_context(s, card);
		switch (agent) {
		case TODO_AGENT_CLAUDE:
			settings = todo_claude_settings(amux, project_id, card);
			if (resume != NULL)
				conversation = xstrdup(resume);
			else
				conversation = todo_uuid();
			argv = xcalloc(10, sizeof *argv);
			argv[argc++] = xstrdup("claude");
			argv[argc++] = xstrdup(resume != NULL ? "--resume" :
			    "--session-id");
			argv[argc++] = xstrdup(conversation);
			argv[argc++] = xstrdup("--settings");
			argv[argc++] = settings;
			if (context != NULL) {
				argv[argc++] = xstrdup("--append-system-prompt");
				argv[argc++] = xstrdup(context);
			}
			if (prompt != NULL) {
				/* A prompt like "- do it" is not an option. */
				if (*prompt == '-')
					argv[argc++] = xstrdup("--");
				argv[argc++] = xstrdup(prompt);
			}
			break;
		/* Only schedules and the API give a prompt, to Claude Code. */
		case TODO_AGENT_CODEX:
			todo_codex_hooks(c);
			argv = xcalloc(4, sizeof *argv);
			argv[argc++] = xstrdup("codex");
			if (context != NULL) {
				escaped = todo_toml_escape(context);
				todo_codex_option(&option, escaped);
				free(escaped);
				argv[argc++] = xstrdup("-c");
				argv[argc++] = option;
			}
			break;
		case TODO_AGENT_PI:
			argv = xcalloc(6, sizeof *argv);
			argv[0] = xstrdup("pi");
			if ((extension = todo_pi_extension()) != NULL) {
				argv[1] = xstrdup("-e");
				argv[2] = extension;
				argc = 3;
			} else
				argc = 1;
			if (context != NULL) {
				argv[argc++] = xstrdup("--append-system-prompt");
				argv[argc++] = xstrdup(context);
			}
			break;
		case TODO_AGENT_DSH_TUI:
			argv = xcalloc(2, sizeof *argv);
			argv[0] = xstrdup("dsh-tui");
			argc = 1;
			if (context != NULL) {
				environ_set(env, "DSH_TUI_PERSONA", 0,
				    "You are a coding agent.\n\n%s", context);
			}
			break;
		case TODO_AGENT_COUNT:
			break;
		}
	}
	free(amux);
	sc.item = item;
	sc.s = s;
	sc.tc = c;
	sc.argc = argc;
	sc.argv = argv;
	sc.environ = env;
	sc.idx = -1;
	sc.cwd = s->cwd;
	if (detached)
		sc.flags = SPAWN_DETACHED;
	wl = spawn_window(&sc, &cause);
	cmd_free_argv(sc.argc, sc.argv);
	environ_free(env);
	free(context);
	if (wl == NULL) {
		if (item != NULL)
			cmdq_error(item, "create window failed: %s", cause);
		else
			log_debug("create schedule window failed: %s", cause);
		free(cause);
		free(conversation);
		return (NULL);
	}
	options_set_string(wl->window->options, "@card_kind", 0, "%s",
	    todo_card_kind_names[card->kind]);
	options_set_string(wl->window->options, "@card_id", 0, "%lld",
	    (long long)card->id);
	options_set_string(wl->window->options, "@card_pane", 0, "%u",
	    wl->window->active->id);
	if (shell)
		options_set_string(wl->window->options, "@card_shell", 0, "1");
	else {
		if (agent == TODO_AGENT_CLAUDE) {
			options_set_string(wl->window->options, "@conversation",
			    0, "%s", conversation);
			free(conversation);
		}
		options_set_string(wl->window->options, "@card_agent", 0, "%s",
		    todo_agent_names[agent]);
		/* An agent: a header with the AI mark, agent and title. */
		options_set_number(wl->window->options, "pane-border-status",
		    PANE_STATUS_TOP);
		options_set_string(wl->window->options, "pane-border-format",
		    0, "#{amux_agent_header}");
		/* The pane needs its top row, as if set-option had been run. */
		options_push_changes("pane-border-status");
	}
	/* The new conversation may be the card's newest AI state. */
	if (todo_project_id(s, &project_id)) {
		if ((p = todo_find_project(project_id)) != NULL)
			todo_sort_todos(s, p);
		github_cards_resort(project_id);
	}
	server_redraw_session_group(s);
	return (wl);
}

static struct winlink *
todo_spawn_card(struct client *c, struct cmdq_item *item,
    struct todo_card *card, int shell)
{
	return (todo_spawn_card_common(c->session, c, item, card, shell,
	    todo_settings.agent, NULL, NULL, 0));
}

static struct winlink *
todo_spawn_card_agent(struct client *c, struct cmdq_item *item,
    struct todo_card *card, enum todo_agent agent)
{
	return (todo_spawn_card_common(c->session, c, item, card, 0, agent,
	    NULL, NULL, 0));
}

/* Start a schedule's conversation on a card without switching to it. */
int
todo_schedule_run(int64_t project_id, int kind, int64_t id,
    const char *prompt, int hook, u_int *window_id)
{
	struct session	*s;
	struct todo_card	 card;
	struct winlink	*wl;

	if ((s = todo_project_session(project_id)) == NULL || prompt == NULL)
		return (0);
	card.kind = (enum todo_card_kind)kind;
	card.id = id;
	wl = todo_spawn_card_common(s, NULL, NULL, &card, 0, TODO_AGENT_CLAUDE,
	    prompt, NULL, 1);
	if (wl == NULL)
		return (0);
	options_set_string(wl->window->options, "@schedule_run", 0, "%d",
	    hook);
	if (window_id != NULL)
		*window_id = wl->window->id;
	return (1);
}

static void
todo_open(struct client *c, struct cmdq_item *item)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc;

	if (!todo_selected_card(c, &card, &t, &gc))
		return;

	wl = todo_card_window(c->session, &card, &gc);
	if (wl == NULL)
		wl = todo_spawn_card(c, item, &card, 0);
	if (wl != NULL)
		todo_enter(c, wl);
}

/* Start another conversation for the selected card and enter it. */
static void
todo_new(struct client *c, struct cmdq_item *item, int shell)
{
	struct winlink		*wl;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };

	if (!todo_selected_card(c, &card, &t, &gc))
		return;
	if (shell)
		wl = todo_spawn_card(c, item, &card, 1);
	else
		wl = todo_spawn_card_agent(c, item, &card, todo_settings.agent);
	if (wl != NULL)
		todo_enter(c, wl);
}

/* Leave the window the keys are in for the board. */
static void
todo_back(struct client *c)
{
	c->flags &= ~CLIENT_TODO_WINDOW;
	c->flags |= CLIENT_REDRAWSTATUS;
	todo_close_gone(c->session);
	todo_show_card(c);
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

/* How long ago, in the words of the action dialog. */
static char *
todo_ago(time_t at)
{
	time_t	 d = time(NULL) - at;
	char	*out;

	if (d < 60)
		return (xstrdup("たった今"));
	if (d < 3600)
		xasprintf(&out, "%lld分前", (long long)(d / 60));
	else if (d < 86400)
		xasprintf(&out, "%lld時間前", (long long)(d / 3600));
	else if (d < 2 * 86400)
		out = xstrdup("昨日");
	else
		xasprintf(&out, "%lld日前", (long long)(d / 86400));
	return (out);
}

/* The text cut to width cells. */
static char *
todo_cut(const char *text, u_int width)
{
	struct utf8_data	*ud;
	u_int			 i, used = 0;
	char			*out;

	ud = utf8_fromcstr(text);
	for (i = 0; ud[i].size != 0; i++) {
		if (used + ud[i].width > width)
			break;
		used += ud[i].width;
	}
	ud[i].size = 0;
	out = utf8_tocstr(ud);
	free(ud);
	return (out);
}

/* Newest first; at the same second, open windows by age, then as listed. */
static int
todo_dialog_entry_cmp(const void *a0, const void *b0)
{
	const struct todo_dialog_entry	*a = a0, *b = b0;

	if (a->at != b->at)
		return (a->at > b->at ? -1 : 1);
	if ((a->wl == NULL) != (b->wl == NULL))
		return (a->wl != NULL ? -1 : 1);
	if (a->wl != NULL && a->wl->window->id != b->wl->window->id)
		return (a->wl->window->id > b->wl->window->id ? -1 : 1);
	return (a->order < b->order ? -1 : (a->order > b->order));
}

static void
todo_dialog_add_entry(struct todo_dialog_entry **list, u_int *n,
    struct todo_conversation *conv, struct winlink *wl, time_t at)
{
	struct todo_dialog_entry	*e;

	*list = xreallocarray(*list, *n + 1, sizeof **list);
	e = &(*list)[*n];
	e->conv = conv;
	e->wl = wl;
	e->at = at;
	e->order = (*n)++;
}

/*
 * A card's conversations, newest first: those amux-todo keeps, a PR's after
 * them its linked Issues', with their windows if open, then open windows
 * without one, such as shells.
 */
static u_int
todo_dialog_entries(struct session *s, struct todo_card *card,
    const struct github_card *gc, struct todo_dialog_entry **listp)
{
	struct todo_dialog_entry	*list = NULL;
	struct todo_project		*p = NULL;
	struct todo_conversation	*tc;
	struct winlink			**wlp;
	struct options			*oo;
	const char			*id;
	int64_t				 project_id;
	u_int				 n = 0, count, i, j;

	if (todo_project_id(s, &project_id))
		p = todo_find_project(project_id);
	if (p != NULL) {
		TAILQ_FOREACH(tc, &p->conversations, entry) {
			if (tc->kind == card->kind && tc->number == card->id)
				todo_dialog_add_entry(&list, &n, tc, NULL,
				    tc->created_at);
		}
		for (i = 0; card->kind == TODO_CARD_PR && gc != NULL &&
		    i < gc->nissues; i++) {
			TAILQ_FOREACH(tc, &p->conversations, entry) {
				if (tc->kind == TODO_CARD_ISSUE &&
				    tc->number == gc->issues[i])
					todo_dialog_add_entry(&list, &n, tc,
					    NULL, tc->created_at);
			}
		}
	}
	count = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < count; i++) {
		oo = wlp[i]->window->options;
		id = NULL;
		if (options_get_only(oo, "@conversation") != NULL)
			id = options_get_string(oo, "@conversation");
		for (j = 0; id != NULL && j < n; j++) {
			if (list[j].wl == NULL &&
			    strcmp(list[j].conv->session_id, id) == 0)
				break;
		}
		if (id != NULL && j < n)
			list[j].wl = wlp[i];
		else {
			todo_dialog_add_entry(&list, &n, NULL, wlp[i],
			    wlp[i]->window->creation_time.tv_sec);
		}
	}
	free(wlp);
	if (n != 0)
		qsort(list, n, sizeof *list, todo_dialog_entry_cmp);
	*listp = list;
	return (n);
}

/* A conversation's row: how long ago, its title and an open one's state. */
static char *
todo_dialog_entry_text(struct todo_dialog_entry *e, u_int width)
{
	struct options	*oo = (e->wl != NULL) ? e->wl->window->options : NULL;
	const char	*title = "Claude Code", *state = "", *value, *agent;
	char		*ago, *cut, *out;
	u_int		 used, i;

	if (e->conv != NULL && e->conv->title != NULL &&
	    *e->conv->title != '\0')
		title = e->conv->title;
	else if (oo != NULL) {
		if (options_get_only(oo, "@card_shell") != NULL)
			title = "シェル";
		else if (options_get_only(oo, "@card_agent") != NULL) {
			agent = options_get_string(oo, "@card_agent");
			for (i = 0; i < TODO_AGENT_COUNT; i++) {
				if (strcmp(agent, todo_agent_names[i]) == 0) {
					title = todo_agent_display_names[i];
					break;
				}
			}
		}
	}
	if (oo != NULL && options_get_only(oo, "@ai_state") != NULL) {
		value = options_get_string(oo, "@ai_state");
		if (strcmp(value, "working") == 0)
			state = "作業中";
		else if (strcmp(value, "waiting") == 0)
			state = "?確認待ち";
		else if (strcmp(value, "replied") == 0)
			state = "✓返答済み";
	}
	ago = todo_ago(e->at);
	/* Cut the title, not the state after it, to fit the dialog. */
	used = utf8_cstrwidth(ago) + 2;
	if (*state != '\0')
		used += 2 + utf8_cstrwidth(state);
	cut = todo_cut(title, width > used ? width - used : 0);
	xasprintf(&out, "%s  %s%s%s", ago, cut, *state != '\0' ? "  " : "",
	    state);
	free(cut);
	free(ago);
	return (out);
}

static void
todo_dialog_add_row(char ***items, struct todo_dialog_row **rows, u_int *n,
    char *text, enum todo_dialog_type type)
{
	struct todo_dialog_row	*row;

	*items = xreallocarray(*items, *n + 1, sizeof **items);
	*rows = xreallocarray(*rows, *n + 1, sizeof **rows);
	(*items)[*n] = text;
	row = &(*rows)[(*n)++];
	memset(row, 0, sizeof *row);
	row->type = type;
}

static int
todo_is_action_key(enum todo_action action, key_code key)
{
	u_int	i;

	for (i = 0; i < TODO_KEYS_MAX; i++) {
		if (todo_settings.keys[action][i] == key)
			return (1);
	}
	return (0);
}

/* Whether the client's keys are on the settings screen. */
int
todo_ops(struct client *c)
{
	return (c->todo_mode == TODO_MODE_SETTINGS && !todo_typing(c));
}

/* Handle a key on the settings screen; other keys go on as on the board. */
int
todo_ops_key(struct client *c, __unused struct cmdq_item *item, key_code key)
{
	if (!todo_ops(c))
		return (0);
	return (todo_settings_key(c, key));
}

/* Open the project picker after the dialog has closed. */
static enum cmd_retval
todo_dialog_project(__unused struct cmdq_item *item, void *data)
{
	struct client	*c = data;

	if ((~c->flags & CLIENT_DEAD) && c->session != NULL)
		todo_open_picker(c);
	server_client_unref(c);
	return (CMD_RETURN_NORMAL);
}

/*
 * The board's project key while the action dialog is open: close the dialog
 * and open the project picker, as the board does. The picker is opened on a
 * later queue turn, after the menu is gone, so it is not closed with it.
 */
int
todo_dialog_key(struct client *c, key_code key)
{
	if (!todo_is_action_key(TODO_ACTION_PROJECT, key))
		return (0);
	c->references++;
	cmdq_append(c, cmdq_get_callback(todo_dialog_project, c));
	return (1);
}

static void
todo_dialog_free(struct todo_dialog_data *dd)
{
	u_int	i;

	for (i = 0; i < dd->n; i++)
		free(dd->rows[i].session_id);
	free(dd->rows);
	free(dd);
}

/* Enter the conversation of a row: its open window, or resume it. */
static void
todo_dialog_conversation(struct client *c, struct cmdq_item *item,
    struct todo_card *card, struct todo_dialog_row *row)
{
	struct session	*s = c->session;
	struct winlink	*wl;
	struct options	*oo;

	if (row->session_id == NULL) {
		wl = winlink_find_by_window_id(&s->windows, row->window);
		if (wl != NULL)
			todo_enter(c, wl);
		return;
	}
	RB_FOREACH(wl, winlinks, &s->windows) {
		oo = wl->window->options;
		if (options_get_only(oo, "@conversation") != NULL &&
		    strcmp(options_get_string(oo, "@conversation"),
		    row->session_id) == 0) {
			todo_enter(c, wl);
			return;
		}
	}
	wl = todo_spawn_card_common(s, c, item, card, 0, TODO_AGENT_CLAUDE,
	    NULL, row->session_id, 0);
	if (wl != NULL)
		todo_enter(c, wl);
}

/*
 * Run the chosen row on a later queue turn, as the menu key handling still
 * uses the window a conversation may replace. Only on the card the dialog
 * was opened on: if it has left the board, nothing happens.
 */
static enum cmd_retval
todo_dialog_run(struct cmdq_item *item, void *data)
{
	struct todo_dialog_data	*dd = data;
	struct todo_dialog_row	*row = &dd->rows[dd->chosen];
	struct client		*c = dd->c;
	struct todo_card	 card;
	struct todo		*t;
	struct github_card	 gc = { 0 };
	int64_t			 project_id;

	if ((~c->flags & CLIENT_DEAD) && c->session != NULL &&
	    todo_project_id(c->session, &project_id) &&
	    project_id == dd->project_id &&
	    todo_selected_card(c, &card, &t, &gc) &&
	    card.kind == dd->card.kind && card.id == dd->card.id) {
		switch (row->type) {
		case TODO_DIALOG_NONE:
			break;
		case TODO_DIALOG_NEW:
			todo_new(c, item, 0);
			break;
		case TODO_DIALOG_SHELL:
			todo_new(c, item, 1);
			break;
		case TODO_DIALOG_CONVERSATION:
			todo_dialog_conversation(c, item, &card, row);
			break;
		case TODO_DIALOG_ALL:
			todo_dialog_open(c, 1);
			break;
		case TODO_DIALOG_ACTION:
			todo_action(c, row->name);
			break;
		case TODO_DIALOG_STATE:
			todo_set_card_state(c, row->name);
			break;
		}
		c->flags |= CLIENT_REDRAWSTATUS;
		if (row->type != TODO_DIALOG_ALL)
			todo_show(c);
	}
	server_client_unref(c);
	todo_dialog_free(dd);
	return (CMD_RETURN_NORMAL);
}

/* Called once however the dialog closes: a choice, Escape, or its window. */
static void
todo_dialog_callback(__unused struct menu *menu, u_int idx,
    __unused key_code key, void *data)
{
	struct todo_dialog_data	*dd = data;
	struct client		*c = dd->c;

	c->flags &= ~CLIENT_TODO_DIALOG;
	c->flags |= CLIENT_REDRAWSTATUS;
	if (idx != UINT_MAX && (~c->flags & CLIENT_DEAD)) {
		dd->chosen = idx;
		cmdq_append(c, cmdq_get_callback(todo_dialog_run, dd));
		return;
	}
	server_client_unref(c);
	todo_dialog_free(dd);
}

/*
 * Open the action dialog on the selected card: its column and state, a new
 * conversation or shell, the other agents, its conversations (the newest few,
 * or all), then for an Issue or PR its GitHub actions and its column's states.
 */
static void
todo_dialog_open(struct client *c, int all)
{
	static const char		*headings[TODO_COLUMNS] = {
		"TODO", "実装", "レビュー", "承認済み"
	};
	struct todo_dialog_data		*dd;
	struct todo_dialog_row		*rows = NULL;
	struct todo_dialog_entry	*list;
	struct todo_card		 card;
	struct todo			*t;
	struct github_card		 gc = { 0 };
	const struct todo_state_info	*info;
	const char			*state = NULL, **states;
	char				**items = NULL, *title, *text;
	int64_t				 project_id;
	u_int				 n = 0, count, shown, i, width, wx;

	if (!todo_project_id(c->session, &project_id))
		return;
	if (!todo_selected_card(c, &card, &t, &gc))
		return;
	if (card.kind == TODO_CARD_TODO) {
		title = xstrdup(t->title);
		if (t->status == TODO_STATUS_DOING)
			state = "作業中";
		else if (t->status == TODO_STATUS_DONE)
			state = "完了";
		else
			state = "未着手";
	} else {
		xasprintf(&title, "#%lld %s", (long long)gc.number, gc.title);
		info = todo_card_state(c->session, gc.is_pr, gc.number,
		    gc.state);
		if (info != NULL)
			state = info->text;
	}
	if (state != NULL)
		xasprintf(&text, "-%s · %s", headings[c->todo_column], state);
	else
		xasprintf(&text, "-%s", headings[c->todo_column]);
	todo_dialog_add_row(&items, &rows, &n, text, TODO_DIALOG_NONE);
	todo_dialog_add_row(&items, &rows, &n, xstrdup("新しい会話を始める"),
	    TODO_DIALOG_NEW);
	todo_dialog_add_row(&items, &rows, &n, xstrdup("シェルを開く"),
	    TODO_DIALOG_SHELL);

	/* The dialog is as wide as the window less its border. */
	wx = c->session->curw->window->sx;
	width = (wx > 6) ? wx - 6 : 1;
	count = todo_dialog_entries(c->session, &card, &gc, &list);
	if (count != 0) {
		todo_dialog_add_row(&items, &rows, &n, xstrdup("-会話"),
		    TODO_DIALOG_NONE);
	}
	shown = count;
	if (!all && shown > TODO_DIALOG_CONVERSATIONS)
		shown = TODO_DIALOG_CONVERSATIONS;
	for (i = 0; i < shown; i++) {
		todo_dialog_add_row(&items, &rows, &n,
		    todo_dialog_entry_text(&list[i], width),
		    TODO_DIALOG_CONVERSATION);
		if (list[i].conv != NULL) {
			rows[n - 1].session_id =
			    xstrdup(list[i].conv->session_id);
		} else
			rows[n - 1].window = list[i].wl->window->id;
	}
	if (shown < count) {
		xasprintf(&text, "すべての会話（%u件）…", count);
		todo_dialog_add_row(&items, &rows, &n, text, TODO_DIALOG_ALL);
	}
	free(list);

	if (card.kind != TODO_CARD_TODO) {
		todo_dialog_add_row(&items, &rows, &n, xstrdup("-操作"),
		    TODO_DIALOG_NONE);
		if (card.kind == TODO_CARD_PR) {
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup("Approve"), TODO_DIALOG_ACTION);
			rows[n - 1].name = "approve";
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup("マージ"), TODO_DIALOG_ACTION);
			rows[n - 1].name = "merge";
		}
		todo_dialog_add_row(&items, &rows, &n, xstrdup("クローズ"),
		    TODO_DIALOG_ACTION);
		rows[n - 1].name = "close";
		states = todo_column_states[c->todo_column];
		for (i = 0; states[i] != NULL; i++) {
			if ((info = todo_state_find(states[i])) == NULL)
				continue;
			todo_dialog_add_row(&items, &rows, &n,
			    xstrdup(info->text), TODO_DIALOG_STATE);
			rows[n - 1].name = info->name;
		}
	}

	dd = xcalloc(1, sizeof *dd);
	dd->c = c;
	c->references++;
	dd->card = card;
	dd->project_id = project_id;
	dd->rows = rows;
	dd->n = n;
	amux_dialog_open(c, title, items, n, MENU_NOMOUSE|MENU_TODO_DIALOG, 1,
	    todo_dialog_callback, dd);
	/* After opening: a dialog it replaced clears the flag as it closes. */
	c->flags |= (CLIENT_TODO_DIALOG|CLIENT_REDRAWSTATUS);
	for (i = 0; i < n; i++)
		free(items[i]);
	free(items);
	free(title);
}

static void
todo_menu(struct client *c)
{
	todo_dialog_open(c, 0);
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

/* The rows of a settings category, shared by drawing and the keys. */
static u_int
todo_settings_rows(u_int category, struct todo_settings_row **rowsp)
{
	struct todo_settings_row	*rows = NULL;
	const struct todo_key_row	*kr;
	struct todo_project		**list;
	const char			*name;
	char				*label, *value, *dir, *trigger;
	int				 enabled;
	u_int				 n = 0, i, count;

	switch (category) {
	case TODO_SETTINGS_DISPLAY:
		todo_settings_add(&rows, &n, TODO_SETTINGS_THEME,
		    xstrdup("テーマ"), xstrdup(todo_theme_current()), 0);
		xasprintf(&value, "%u%%", todo_settings.width_percent);
		todo_settings_add(&rows, &n, TODO_SETTINGS_WIDTH,
		    xstrdup("TODO 欄の幅"), value, 0);
		todo_settings_add(&rows, &n, TODO_SETTINGS_AGENT,
		    xstrdup("既定のエージェント"),
		    xstrdup(todo_agent_display_names[todo_settings.agent]), 0);
		break;
	case TODO_SETTINGS_PROJECTS:
		count = todo_ordered_projects(&list);
		for (i = 0; i < count; i++) {
			dir = todo_short_dir(list[i]->dir == NULL ? "" :
			    list[i]->dir);
			xasprintf(&label, "%u  %s  %s", i + 1, list[i]->name,
			    dir);
			free(dir);
			todo_settings_add(&rows, &n, TODO_SETTINGS_PROJECT,
			    label, NULL, i);
		}
		free(list);
		break;
	case TODO_SETTINGS_SCHEDULES:
		for (i = 0; schedule_get(i, &name, &trigger, &enabled) == 0;
		    i++) {
			xasprintf(&label, "%s  %s  %s",
			    enabled ? "ON" : "OFF", name, trigger);
			free(trigger);
			todo_settings_add(&rows, &n, TODO_SETTINGS_SCHEDULE,
			    label, NULL, i);
		}
		break;
	case TODO_SETTINGS_KEYS:
		for (i = 0; i < nitems(todo_key_rows); i++) {
			kr = &todo_key_rows[i];
			if (kr->action == TODO_ACTION_COUNT &&
			    kr->key == NULL) {
				todo_settings_add(&rows, &n,
				    TODO_SETTINGS_HEADING, xstrdup(kr->text),
				    NULL, i);
				continue;
			}
			if (kr->key != NULL)
				value = xstrdup(kr->key);
			else
				value = todo_action_keys(kr->action);
			xasprintf(&label, "  %s%*s%s", kr->text,
			    (int)(20 - utf8_cstrwidth(kr->text)), "", value);
			free(value);
			todo_settings_add(&rows, &n, TODO_SETTINGS_KEY, label,
			    NULL, i);
		}
		break;
	}
	*rowsp = rows;
	return (n);
}

/* Keep the selected row in the list and off the headings. */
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
	while (row < n && rows[row].kind == TODO_SETTINGS_HEADING)
		row++;
	while (row >= n || rows[row].kind == TODO_SETTINGS_HEADING) {
		if (row == 0)
			break;
		row--;
	}
	c->todo_settings_row = row;
}

/*
 * Draw the settings screen: the categories on the left, a line, then the
 * selected category's rows. The selection background is on the side the
 * keys are on; the category keeps the accent while the keys are on its rows.
 */
static void
todo_add_settings(struct evbuffer *buffer, struct client *c, u_int width)
{
	struct todo_settings_row	*rows, *r;
	struct evbuffer			*line;
	u_int				 n, i, lines, left, right;
	u_int				 first = 0;
	int				 selected;

	n = todo_settings_rows(c->todo_settings_category, &rows);
	todo_settings_clamp(c, rows, n);
	if ((lines = status_side_rows(c)) == 0)
		lines = 1;
	left = TODO_SETTINGS_LEFT;
	if (left + 1 > width)
		left = width - 1;
	right = width - left - 1;
	if (c->todo_settings_row >= lines)
		first = c->todo_settings_row - lines + 1;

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
			    todo_settings_categories[i]);
		}
		todo_add_formatted(buffer, line, left);
		evbuffer_drain(line, EVBUFFER_LENGTH(line));
		todo_on_selection = 0;
		evbuffer_add(buffer, "#[bg=default]", strlen("#[bg=default]"));
		todo_add_separator(buffer, 0);

		if (first + i < n) {
			r = &rows[first + i];
			selected = (c->todo_settings_right &&
			    first + i == c->todo_settings_row);
			if (selected)
				evbuffer_add_printf(buffer, "#[bg=%s]",
				    todo_colour(TODO_ROLE_SELECTION_BG));
			todo_on_selection = selected;
			todo_add_fg(line, r->kind == TODO_SETTINGS_HEADING ?
			    TODO_ROLE_TEXT_DIM : TODO_ROLE_TEXT);
			evbuffer_add(line, " ", 1);
			todo_add_escaped(line, r->label);
			if (r->value != NULL) {
				evbuffer_add(line, "  ‹ ", strlen("  ‹ "));
				todo_add_escaped(line, r->value);
				evbuffer_add(line, " ›", strlen(" ›"));
			}
		}
		todo_add_formatted(buffer, line, right);
		evbuffer_free(line);
		todo_on_selection = 0;
		evbuffer_add(buffer, "#[bg=default]", strlen("#[bg=default]"));
		todo_add_fg(buffer, TODO_ROLE_TEXT);
	}
	todo_settings_free(rows, n);
}

static void
todo_settings_open(struct client *c)
{
	c->todo_mode = TODO_MODE_SETTINGS;
	c->todo_settings_category = TODO_SETTINGS_DISPLAY;
	c->todo_settings_row = 0;
	c->todo_settings_right = 0;
	c->flags |= CLIENT_REDRAWSTATUS;
}

static void
todo_redraw_clients(void)
{
	struct client	*c;

	TAILQ_FOREACH(c, &clients, entry) {
		if (c->session != NULL)
			server_redraw_client(c);
	}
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

/* Write what the settings screen changed, keeping the rest of the file. */
static void
todo_save_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	const char		*home = find_home();
	struct json_node	*root;
	char			*dir, *path, *input, *output, *cause = NULL, *message;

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

/* Use the next default agent; saved to settings.json at once. */
static void
todo_settings_next_agent(void)
{
	todo_settings.agent = (todo_settings.agent + 1) % TODO_AGENT_COUNT;
	todo_save_soon(TODO_SAVE_AGENT);
	todo_redraw_clients();
}

/*
 * A schedule being edited in $EDITOR: the temporary file the editor opens,
 * its original contents (to tell an edit from an unchanged file), the place of
 * the schedule it replaces, and whether it is a new schedule to add.
 */
struct todo_schedule_edit {
	struct client	*c;
	char		*path;
	char		*text;
	u_int		 index;
	int		 add;
};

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

/* The JSON of the skeleton added schedules start from. */
static const char todo_schedule_template[] =
"{\n"
"  \"name\": \"新しいスケジュール\",\n"
"  \"enabled\": false,\n"
"  \"projects\": [],\n"
"  \"trigger\": {\"daily\": \"09:00\"},\n"
"  \"prompt\": \"\"\n"
"}\n";

/*
 * Save or add the edited schedule. The temporary file stays while a save
 * fails, so the edit is not lost and its path can be shown.
 */
static void
todo_schedule_edit_done(char *buf, __unused size_t len, void *data)
{
	struct todo_schedule_edit	*ed = data;
	struct client			*c = ed->c;
	char				*json, *error = NULL, *message;
	int				 ok, changed;

	/* The keys come back to the settings screen. */
	if (c != NULL) {
		if (~c->flags & CLIENT_DEAD)
			c->flags &= ~CLIENT_TODO_WINDOW;
		c->flags |= CLIENT_REDRAWSTATUS;
		server_client_unref(c);
		ed->c = NULL;
	}

	json = todo_read_file(ed->path);
	if (buf == NULL) {
		changed = (json != NULL &&
		    strcmp(json, ed->text) != 0);
		if (changed) {
			xasprintf(&message, "the editor failed; the schedule "
			    "was not saved; the edited schedule is in %s",
			    ed->path);
			todo_settings_message(message);
			free(message);
		} else {
			unlink(ed->path);
			todo_settings_message(
			    "the editor failed; the schedule was not saved");
		}
		goto out;
	}
	if (json == NULL) {
		xasprintf(&message,
		    "the edited schedule is not readable; it is in %s",
		    ed->path);
		todo_settings_message(message);
		free(message);
		goto out;
	}
	if (strcmp(json, ed->text) == 0) {
		unlink(ed->path);
		goto out;
	}
	if (ed->add)
		ok = schedule_add_json(json, &error);
	else
		ok = schedule_set_json(ed->index, json, &error);
	if (ok != 0) {
		xasprintf(&message, "%s; the edited schedule is in %s",
		    error == NULL ? "the schedule was not saved" : error,
		    ed->path);
		todo_settings_message(message);
		free(message);
	} else
		unlink(ed->path);
	free(error);

out:
	free(buf);
	free(json);
	free(ed->path);
	free(ed->text);
	free(ed);
	todo_redraw_clients();
}

/* Open $EDITOR on one schedule, or a new one, after the key has returned. */
static enum cmd_retval
todo_schedule_edit_start(__unused struct cmdq_item *item, void *data)
{
	struct todo_schedule_edit	*ed = data;
	struct client			*c = ed->c;
	const char			*editor;
	char				*command, *editor_arg, *path_arg;

	if ((c->flags & CLIENT_DEAD) || c->session == NULL) {
		free(ed);
		server_client_unref(c);
		return (CMD_RETURN_NORMAL);
	}
	if (ed->add)
		ed->text = xstrdup(todo_schedule_template);
	else if ((ed->text = schedule_get_json(ed->index)) == NULL) {
		todo_settings_message("the schedule is not readable");
		goto fail;
	}
	if ((ed->path = todo_schedule_temp(ed->text)) == NULL) {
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
	if (spawn_editor(c, ed->text, strlen(ed->text), command,
	    todo_schedule_edit_done, ed) == NULL) {
		free(command);
		unlink(ed->path);
		todo_settings_message("the editor could not be opened");
		goto fail;
	}
	free(command);
	/* The editor is on the window: its keys go there until it closes. */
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
 * Edit one schedule, or add a new one, in $EDITOR on a later queue turn, so
 * the key returns before schedules.json is read or a file is written.
 */
static void
todo_schedule_edit(struct client *c, u_int index, int add)
{
	struct todo_schedule_edit	*ed;

	ed = xcalloc(1, sizeof *ed);
	ed->c = c;
	ed->index = index;
	ed->add = add;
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
static void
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
		xasprintf(&prompt, "%s を一覧から外す？ 会話も閉じます (y/n) ",
		    list[c->todo_settings_row]->name);
		status_prompt_set(c, NULL, prompt, NULL,
		    todo_settings_remove_callback, free, project_id,
		    PROMPT_SINGLE, PROMPT_TYPE_COMMAND);
		free(prompt);
	}
	free(list);
}

static void
todo_settings_change(struct client *c, struct todo_settings_row *row)
{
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
	case TODO_SETTINGS_SCHEDULE:
		schedule_toggle(row->index);
		break;
	case TODO_SETTINGS_HEADING:
	case TODO_SETTINGS_PROJECT:
	case TODO_SETTINGS_KEY:
		break;
	}
}

/*
 * Handle a key on the settings screen. On the left, j and k pick a category
 * and l or Enter go into its rows; on the rows, h comes back and Enter or l
 * change the row in place.
 */
static int
todo_settings_key(struct client *c, key_code key)
{
	struct todo_settings_row	*rows;
	u_int				 n, row;
	int				 handled = 1;

	n = todo_settings_rows(c->todo_settings_category, &rows);
	todo_settings_clamp(c, rows, n);
	row = c->todo_settings_row;
	if (key == '\033') {
		c->todo_mode = TODO_MODE_BOARD;
		todo_show_card(c);
	} else if (c->todo_settings_category == TODO_SETTINGS_SCHEDULES &&
	    key == 'a')
		todo_schedule_edit(c, 0, 1);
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
			c->todo_settings_right = (n != 0);
		else
			handled = 0;
	} else if (n == 0)
		c->todo_settings_right = 0;
	else if (todo_is_action_key(TODO_ACTION_DOWN, key)) {
		while (++row < n && rows[row].kind == TODO_SETTINGS_HEADING)
			;
		if (row < n)
			c->todo_settings_row = row;
	} else if (todo_is_action_key(TODO_ACTION_UP, key)) {
		while (row-- > 0 && rows[row].kind == TODO_SETTINGS_HEADING)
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
	else if (c->todo_settings_category == TODO_SETTINGS_SCHEDULES &&
	    key == 'e')
		todo_schedule_edit(c, rows[row].index, 0);
	else
		handled = 0;
	todo_settings_free(rows, n);
	if (handled)
		c->flags |= CLIENT_REDRAWSTATUS;
	return (handled);
}

static void
todo_set_card_state(struct client *c, const char *state)
{
	struct github_card	 card;
	struct todo_project	*p;
	struct todo_card_state	*cs;
	int64_t			 project_id;

	if (!todo_selected_github(c, &card, &project_id))
		return;
	p = todo_project_get(project_id);
	cs = todo_find_card_state(p, card.is_pr, card.number);
	if (state == NULL) {
		if (cs != NULL) {
			TAILQ_REMOVE(&p->card_states, cs, entry);
			free(cs->state);
			free(cs);
		}
	} else {
		if (cs == NULL) {
			cs = xmalloc(sizeof *cs);
			cs->is_pr = card.is_pr;
			cs->number = card.number;
			TAILQ_INSERT_TAIL(&p->card_states, cs, entry);
		} else
			free(cs->state);
		cs->state = xstrdup(state);
	}
	todo_send_card_state(project_id, card.is_pr, card.number, state);
	github_cards_resort(project_id);
	todo_clamp_selection(c);
	todo_sel_save(c);
	todo_redraw(project_id, 0);
}

/*
 * Move the client to the next or previous project of the project row,
 * wrapping at either end.
 */
static void
todo_switch_project(struct client *c, int delta)
{
	struct todo_project	**list;
	struct todo_switch	*ts, *ts1;
	struct session		*s, *first = NULL, *prev = NULL;
	struct session		*to = NULL;
	int64_t			 project_id;
	int			 found = 0;
	u_int			 n, i;

	if (!todo_project_id(c->session, &project_id))
		return;
	TAILQ_FOREACH_SAFE(ts, &todo_switches, entry, ts1) {
		if (ts->c == c || (ts->c->flags & CLIENT_DEAD))
			todo_switch_free(ts);
	}
	n = todo_ordered_projects(&list);
	for (i = 0; i < n; i++) {
		if ((s = todo_project_session(list[i]->project_id)) == NULL)
			continue;
		if (found && delta > 0) {
			to = s;
			break;
		}
		if (list[i]->project_id == project_id) {
			if (delta < 0 && prev != NULL) {
				to = prev;
				break;
			}
			found = 1;
		}
		if (first == NULL)
			first = s;
		prev = s;
	}
	free(list);
	if (to == NULL && found)
		to = (delta > 0) ? first : prev;
	if (to != NULL && to != c->session)
		server_client_set_session(c, to);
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
	const char	*action, *state;

	action = args_string(args, 0);
	if (strcmp(action, "list") == 0 || strcmp(action, "show") == 0)
		return (api_exec(item, "todo", args));
	if (c == NULL || c->session == NULL)
		return (CMD_RETURN_NORMAL);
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
	else if (strcmp(action, "project") == 0)
		todo_open_picker(c);
	else if (strcmp(action, "cycle") == 0)
		todo_cycle(c);
	else if (strcmp(action, "open") == 0)
		todo_open(c, item);
	else if (strcmp(action, "back") == 0)
		todo_back(c);
	else if (strcmp(action, "menu") == 0)
		todo_menu(c);
	else if (strcmp(action, "project_previous") == 0)
		todo_switch_project(c, -1);
	else if (strcmp(action, "project_next") == 0)
		todo_switch_project(c, 1);
	else if (strcmp(action, "quit") == 0)
		server_client_detach(c, MSG_DETACH);
	else if (strcmp(action, "settings") == 0)
		todo_settings_open(c);
	else if (strcmp(action, "new") == 0)
		todo_new(c, item, 0);
	else if (strcmp(action, "shell") == 0)
		todo_new(c, item, 1);
	else if (strcmp(action, "merge") == 0)
		todo_action(c, "merge");
	else if (strcmp(action, "close") == 0)
		todo_action(c, "close");
	else if (strcmp(action, "approve") == 0)
		todo_action(c, "approve");
	else if (strcmp(action, "state") == 0) {
		state = args_string(args, 1);
		if (state == NULL || *state == '\0')
			todo_set_card_state(c, NULL);
		else
			todo_set_card_state(c, state);
	}
	else
		return (CMD_RETURN_ERROR);
	return (CMD_RETURN_NORMAL);
}

const struct cmd_entry cmd_todo_entry = {
	.name = "todo",
	.description = "Control the TODO side status.",
	.alias = NULL,

	.args = { "", 1, -1, NULL },
	.usage = "action [state] | list | show id [--json]",

	.flags = 0,
	.exec = cmd_todo_exec
};

static char *
todo_helper_path(const char *name)
{
	const char	*path, *look;
	char		*copy, *dir, *next;
	char		*program;

	if ((program = todo_sibling_path(name)) != NULL)
		return (program);

	path = getenv("PATH");
	if (path == NULL)
		return (NULL);
	copy = xstrdup(path);
	for (dir = copy; (next = strsep(&dir, ":")) != NULL; ) {
		look = next;
		if (*look == '\0')
			look = ".";
		xasprintf(&program, "%s/%s", look, name);
		if (access(program, X_OK) == 0) {
			free(copy);
			return (program);
		}
		free(program);
	}
	free(copy);
	return (NULL);
}

/*
 * Not a job, so that job_kill_all leaves it running for the other amux
 * servers in this HOME; it ends by itself when the last one disconnects.
 */
pid_t
todo_spawn_helper(const char *name)
{
	char	*program;
	pid_t	 pid;

	if ((program = todo_helper_path(name)) == NULL)
		return (-1);
	switch (pid = fork()) {
	case -1:
		log_debug("could not start %s", name);
		break;
	case 0:
		closefrom(STDERR_FILENO + 1);
		execl(program, program, "serve", (char *)NULL);
		_exit(127);
	}
	free(program);
	return (pid);
}

/*
 * A helper this server started but never reached was never subscribed, so it
 * would not see a last disconnect and end by itself.
 */
void
todo_stop(void)
{
	if (todo_helper_pid != -1)
		kill(todo_helper_pid, SIGTERM);
}

void
todo_start(void)
{
	evtimer_set(&todo_retry, todo_retry_callback, NULL);
	evtimer_set(&todo_save_timer, todo_save_callback, NULL);
	todo_reload_settings(NULL);
	todo_retry_callback(-1, 0, NULL);
	events_add_sink("client-session-changed", todo_session_changed, NULL);
	events_add_sink("client-session-changed", todo_start_callback, NULL);
	evtimer_set(&todo_reshow_timer, todo_reshow_callback, NULL);
	evtimer_set(&todo_spin_timer, todo_spin_callback, NULL);
	events_add_sink("window-unlinked", todo_reshow_soon, NULL);
	events_add_sink("window-resized", todo_reshow_soon, NULL);
}

static const char *todo_api_columns[TODO_COLUMNS] = {
	"todo",
	"implementation",
	"review",
	"approved"
};

static struct todo_project *
todo_api_find_project(const char *value)
{
	struct todo_project	*p;
	char			 id[32];

	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL)
			continue;
		xsnprintf(id, sizeof id, "%lld", (long long)p->project_id);
		if (strcmp(p->name, value) == 0 || strcmp(id, value) == 0)
			return (p);
	}
	return (NULL);
}

/* A project's name from its name or id. */
int
todo_api_project_name(const char *value, const char **name)
{
	struct todo_project	*p;

	if ((p = todo_api_find_project(value)) == NULL)
		return (0);
	*name = p->name;
	return (1);
}

/* The project --project names; NULL after an error. */
static struct todo_project *
todo_api_project(struct cmdq_item *item, struct api_call *call)
{
	const char		*value = api_get(call, "--project");
	struct todo_project	*p;

	if ((p = todo_api_find_project(value)) == NULL) {
		api_error(item, call, "project_not_found", "no project: %s",
		    value);
	}
	return (p);
}

static void
todo_api_add_project(struct evbuffer *evb, struct todo_project *p, int full)
{
	evbuffer_add_printf(evb, "{\"id\":\"%lld\",\"name\":",
	    (long long)p->project_id);
	api_string(evb, p->name);
	if (full) {
		evbuffer_add(evb, ",\"workspace\":", 13);
		api_string(evb, p->dir);
	}
	evbuffer_add(evb, "}", 1);
}

static void
todo_api_add_ai(struct evbuffer *evb, struct window *w)
{
	const char	*state = NULL;

	if (w != NULL && options_get_only(w->options, "@ai_state") != NULL) {
		state = options_get_string(w->options, "@ai_state");
		if (strcmp(state, "waiting") == 0)
			state = "needs_confirmation";
		else if (strcmp(state, "replied") == 0)
			state = "done";
		else if (strcmp(state, "working") != 0)
			state = NULL;
	}
	if (state == NULL) {
		evbuffer_add(evb, "null", 4);
		return;
	}
	evbuffer_add_printf(evb, "{\"state\":\"%s\",\"session_id\":\"@%u\"}",
	    state, w->id);
}

static int
todo_api_is_session(struct window *w, struct todo_card *card)
{
	return (todo_window_card(w, card) &&
	    options_get_only(w->options, "@card_shell") == NULL);
}

static void
todo_api_add_screen(struct evbuffer *evb, struct window_pane *wp)
{
	struct grid	*gd = wp->base.grid;
	struct evbuffer	*screen;
	char		*line;
	u_int		 i;

	screen = evbuffer_new();
	for (i = 0; i < gd->sy; i++) {
		line = grid_string_cells(gd, 0, gd->hsize + i,
		    screen_size_x(&wp->base), NULL, GRID_STRING_TRIM_SPACES,
		    &wp->base);
		evbuffer_add_printf(screen, "%s\n", line);
		free(line);
	}
	evbuffer_add(screen, "", 1);
	api_string(evb, EVBUFFER_DATA(screen));
	evbuffer_free(screen);
}

/*
 * Find a card by number. An Issue folded into a PR is found through the PR's
 * issues; the PR's title and column stand in because its own card is gone.
 */
static int
todo_api_github_find(struct session *s, int is_pr, int64_t number,
    struct github_card *out, u_int *column)
{
	struct github_card	 gc;
	u_int			 c, row, i;

	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (gc.is_pr != is_pr || gc.number != number)
				continue;
			*out = gc;
			*column = c;
			return (1);
		}
	}
	if (is_pr)
		return (0);
	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (!gc.is_pr)
				continue;
			for (i = 0; i < gc.nissues; i++) {
				if (gc.issues[i] != number)
					continue;
				*out = gc;
				out->is_pr = 0;
				out->number = number;
				*column = c;
				return (1);
			}
		}
	}
	return (0);
}

/* The pane the conversation was started in; NULL once it has closed. */
static struct window_pane *
todo_api_card_pane(struct window *w)
{
	const char	*value, *errstr;
	u_int		 id;

	if (options_get_only(w->options, "@card_pane") == NULL)
		return (NULL);
	value = options_get_string(w->options, "@card_pane");
	id = strtonum(value, 0, UINT_MAX, &errstr);
	if (errstr != NULL)
		return (NULL);
	return (window_pane_find_by_id(id));
}

static void
todo_api_add_session(struct evbuffer *evb, struct winlink *wl,
    struct window_pane *wp)
{
	struct window		*w = wl->window;
	struct todo_project	*p = NULL;
	struct todo_card	 card;
	struct github_card	 gc;
	const char		*title = NULL, *agent = NULL;
	int64_t			 project_id;
	u_int			 column;

	todo_window_card(w, &card);
	if (todo_project_id(wl->session, &project_id))
		p = todo_find_project(project_id);
	evbuffer_add_printf(evb, "{\"id\":\"@%u\",\"project\":", w->id);
	if (p != NULL)
		todo_api_add_project(evb, p, 0);
	else
		evbuffer_add(evb, "null", 4);
	evbuffer_add_printf(evb, ",\"about\":{\"kind\":\"%s\",",
	    todo_card_kind_names[card.kind]);
	if (card.kind == TODO_CARD_TODO) {
		evbuffer_add_printf(evb, "\"id\":\"%lld\"", (long long)card.id);
		if (p != NULL)
			title = todo_todo_title(p->project_id, card.id);
	} else {
		evbuffer_add_printf(evb, "\"number\":%lld",
		    (long long)card.id);
		if (p != NULL && github_card_find(p->project_id,
		    card.kind == TODO_CARD_PR, card.id, &gc))
			title = gc.title;
		else if (p != NULL && card.kind == TODO_CARD_ISSUE &&
		    todo_api_github_find(wl->session, 0, card.id, &gc, &column))
			title = gc.title;
	}
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, title);
	if (options_get_only(w->options, "@card_agent") != NULL)
		agent = options_get_string(w->options, "@card_agent");
	evbuffer_add(evb, "},\"agent\":", 10);
	api_string(evb, agent);
	evbuffer_add(evb, ",\"ai\":", 6);
	todo_api_add_ai(evb, w);
	evbuffer_add(evb, ",\"can_send\":true,\"can_stop\":true", 32);
	if (wp != NULL) {
		evbuffer_add(evb, ",\"screen\":", 10);
		todo_api_add_screen(evb, wp);
	}
	evbuffer_add(evb, "}", 1);
}

static void
todo_api_add_text(struct evbuffer *text, const char *fmt, ...)
{
	va_list	ap;

	if (EVBUFFER_LENGTH(text) != 0)
		evbuffer_add(text, "\n", 1);
	va_start(ap, fmt);
	evbuffer_add_vprintf(text, fmt, ap);
	va_end(ap);
}

/* The card's conversations, newest first. */
static void
todo_api_add_sessions(struct evbuffer *evb, struct session *s,
    struct todo_card *card, const struct github_card *gc)
{
	struct winlink		**wlp;
	struct todo_card	 card1;
	u_int			 i, n = 0;
	int			 comma = 0;

	evbuffer_add(evb, ",\"sessions\":[", 13);
	if (s != NULL)
		n = todo_card_windows(s, card, gc, &wlp);
	for (i = 0; i < n; i++) {
		if (!todo_api_is_session(wlp[i]->window, &card1))
			continue;
		if (comma)
			evbuffer_add(evb, ",", 1);
		todo_api_add_session(evb, wlp[i], NULL);
		comma = 1;
	}
	if (n != 0)
		free(wlp);
	evbuffer_add(evb, "]", 1);
}

static void
todo_api_add_todo(struct api_call *call, struct todo_project *p,
    struct todo *t, int show)
{
	static const char	*statuses[] = { "todo", "implementing", "done" };
	struct evbuffer		*evb = call->json;
	struct session		*s = todo_project_session(p->project_id);
	struct winlink		*wl = NULL;
	struct todo_card	 card;
	const char		*status;

	card.kind = TODO_CARD_TODO;
	card.id = t->id;
	if ((status = schedule_todo_state(p->project_id, t->id)) == NULL)
		status = statuses[t->status];
	if (s != NULL)
		wl = todo_card_ai_window(s, &card, NULL);
	evbuffer_add_printf(evb, "{\"id\":\"%lld\",\"project\":",
	    (long long)t->id);
	todo_api_add_project(evb, p, 0);
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, t->title);
	evbuffer_add_printf(evb, ",\"board\":{\"column\":\"todo\","
	    "\"status\":\"%s\"},\"ai\":", status);
	todo_api_add_ai(evb, wl == NULL ? NULL : wl->window);
	if (show)
		todo_api_add_sessions(evb, s, &card, NULL);
	evbuffer_add(evb, "}", 1);
	todo_api_add_text(call->text, "%lld\t%s\t%s\t%s", (long long)t->id,
	    p->name, status, t->title);
}

static void
todo_api_add_github(struct api_call *call, struct session *s,
    struct todo_project *p, struct github_card *gc, u_int column, int show)
{
	const struct todo_state_info	*info;
	struct evbuffer			*evb = call->json;
	struct winlink			*wl;
	struct todo_card		 card;
	const char			*status = NULL;

	card.kind = gc->is_pr ? TODO_CARD_PR : TODO_CARD_ISSUE;
	card.id = gc->number;
	info = todo_card_state(s, gc->is_pr, gc->number, gc->state);
	if (info != NULL)
		status = info->name;
	wl = todo_card_ai_window(s, &card, gc);
	evbuffer_add_printf(evb, "{\"number\":%lld,\"project\":",
	    (long long)gc->number);
	todo_api_add_project(evb, p, 0);
	evbuffer_add(evb, ",\"title\":", 9);
	api_string(evb, gc->title);
	evbuffer_add_printf(evb, ",\"board\":{\"column\":\"%s\",\"status\":",
	    todo_api_columns[column]);
	api_string(evb, status);
	evbuffer_add(evb, "},\"ai\":", 7);
	todo_api_add_ai(evb, wl == NULL ? NULL : wl->window);
	if (gc->is_pr) {
		evbuffer_add(evb, ",\"checks\":{\"conflict\":", 22);
		api_string(evb, gc->conflict);
		evbuffer_add(evb, ",\"ci\":", 6);
		api_string(evb, gc->ci);
		evbuffer_add(evb, "}", 1);
	}
	if (show)
		todo_api_add_sessions(evb, s, &card, gc);
	evbuffer_add(evb, "}", 1);
	todo_api_add_text(call->text, "#%lld\t%s\t%s\t%s",
	    (long long)gc->number, p->name, status == NULL ? "-" : status,
	    gc->title);
}

/* List the Issues, including those folded into a PR. */
static void
todo_api_list_issues(struct api_call *call, struct session *s,
    struct todo_project *p, int *comma)
{
	struct github_card	 gc, gc1;
	int64_t			*seen = NULL;
	u_int			 nseen = 0, c, row, i, j;

	for (c = 1; c < TODO_COLUMNS; c++) {
		for (row = 0; github_card_at(s, c, row, &gc); row++) {
			if (gc.is_pr) {
				for (i = 0; i < gc.nissues; i++) {
					for (j = 0; j < nseen; j++) {
						if (seen[j] == gc.issues[i])
							break;
					}
					if (j != nseen)
						continue;
					gc1 = gc;
					gc1.is_pr = 0;
					gc1.number = gc.issues[i];
					if ((*comma)++)
						evbuffer_add(call->json, ",", 1);
					todo_api_add_github(call, s, p, &gc1, c, 0);
					seen = xreallocarray(seen, nseen + 1,
					    sizeof *seen);
					seen[nseen++] = gc1.number;
				}
				continue;
			}
			for (j = 0; j < nseen; j++) {
				if (seen[j] == gc.number)
					break;
			}
			if (j != nseen)
				continue;
			if ((*comma)++)
				evbuffer_add(call->json, ",", 1);
			todo_api_add_github(call, s, p, &gc, c, 0);
			seen = xreallocarray(seen, nseen + 1, sizeof *seen);
			seen[nseen++] = gc.number;
		}
	}
	free(seen);
}

/* The cards of a kind in --project, or in every project. */
static void
todo_api_list(struct cmdq_item *item, struct api_call *call,
    enum todo_card_kind kind)
{
	struct todo_project	*p, *only = NULL;
	struct session		*s;
	struct todo		*t;
	struct github_card	 gc;
	u_int			 column, row;
	int			 comma = 0;

	if (api_get(call, "--project") != NULL &&
	    (only = todo_api_project(item, call)) == NULL)
		return;
	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL ||
		    (only != NULL && p != only))
			continue;
		s = todo_project_session(p->project_id);
		if (kind == TODO_CARD_TODO) {
			TAILQ_FOREACH(t, &p->todos, entry) {
				if (comma++)
					evbuffer_add(call->json, ",", 1);
				todo_api_add_todo(call, p, t, 0);
			}
			continue;
		}
		if (s == NULL)
			continue;
		if (kind == TODO_CARD_ISSUE) {
			todo_api_list_issues(call, s, p, &comma);
			continue;
		}
		for (column = 1; column < TODO_COLUMNS; column++) {
			for (row = 0; github_card_at(s, column, row, &gc);
			    row++) {
				if (gc.is_pr != (kind == TODO_CARD_PR))
					continue;
				if (comma++)
					evbuffer_add(call->json, ",", 1);
				todo_api_add_github(call, s, p, &gc, column, 0);
			}
		}
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

static void
todo_api_show(struct cmdq_item *item, struct api_call *call, int is_pr)
{
	struct todo_project	*p;
	struct session		*s;
	struct github_card	 gc;
	const char		*value = api_get(call, "NUMBER"), *errstr;
	const char		*kind = is_pr ? "pr" : "issue";
	int64_t			 number;
	u_int			 column;

	number = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr != NULL) {
		api_error(item, call, "invalid_argument", "bad number: %s",
		    value);
		return;
	}
	if ((p = todo_api_project(item, call)) == NULL)
		return;
	if ((s = todo_project_session(p->project_id)) != NULL &&
	    todo_api_github_find(s, is_pr, number, &gc, &column)) {
		todo_api_add_github(call, s, p, &gc, column, 1);
		return;
	}
	api_error(item, call, is_pr ? "pr_not_found" : "issue_not_found",
	    "no %s #%lld in %s", kind, (long long)number, p->name);
}

void
todo_api_project_list(__unused struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	int			 comma = 0;

	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (p->name == NULL || p->dir == NULL)
			continue;
		if (comma++)
			evbuffer_add(call->json, ",", 1);
		todo_api_add_project(call->json, p, 1);
		todo_api_add_text(call->text, "%lld\t%s\t%s",
		    (long long)p->project_id, p->name, p->dir);
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

/* The project may be registered later; say what is known now. */
void
todo_api_project_add(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	const char		*dir = api_get(call, "DIR"), *name;
	char			*path;

	if ((path = todo_project_path(cmdq_get_client(item), dir)) == NULL) {
		api_error(item, call, "invalid_argument",
		    "no such directory: %s", dir);
		return;
	}
	p = todo_find_project_dir(path);
	todo_add_project(path);
	if (call->as_json) {
		if (p != NULL) {
			evbuffer_add_printf(call->json, "{\"id\":\"%lld\"",
			    (long long)p->project_id);
			name = p->name;
		} else {
			evbuffer_add(call->json, "{\"id\":null", 10);
			name = (name = strrchr(path, '/')) == NULL ? path :
			    name + 1;
		}
		evbuffer_add(call->json, ",\"name\":", 8);
		api_string(call->json, name);
		evbuffer_add(call->json, ",\"workspace\":", 13);
		api_string(call->json, path);
		evbuffer_add_printf(call->json, ",\"created\":%s}",
		    p == NULL ? "true" : "false");
	}
	free(path);
}

void
todo_api_todo_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_TODO);
}

void
todo_api_todo_show(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	struct todo		*t;
	const char		*value = api_get(call, "ID"), *errstr;
	int64_t			 id;

	id = strtonum(value, 1, LLONG_MAX, &errstr);
	if (errstr == NULL) {
		RB_FOREACH(p, todo_projects, &todo_projects) {
			if (p->name == NULL || p->dir == NULL)
				continue;
			TAILQ_FOREACH(t, &p->todos, entry) {
				if (t->id == id) {
					todo_api_add_todo(call, p, t, 1);
					return;
				}
			}
		}
	}
	api_error(item, call, "todo_not_found", "no TODO: %s", value);
}

void
todo_api_issue_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_ISSUE);
}

void
todo_api_issue_show(struct cmdq_item *item, struct api_call *call)
{
	todo_api_show(item, call, 0);
}

void
todo_api_pr_list(struct cmdq_item *item, struct api_call *call)
{
	todo_api_list(item, call, TODO_CARD_PR);
}

void
todo_api_pr_show(struct cmdq_item *item, struct api_call *call)
{
	todo_api_show(item, call, 1);
}

void
todo_api_session_list(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p, *only = NULL;
	struct session		*s;
	struct winlink		*wl;
	struct todo_card	 card;
	int			 comma = 0;

	if (api_get(call, "--project") != NULL &&
	    (only = todo_api_project(item, call)) == NULL)
		return;
	evbuffer_add(call->json, "{\"items\":[", 10);
	RB_FOREACH(p, todo_projects, &todo_projects) {
		if (only != NULL && p != only)
			continue;
		if ((s = todo_project_session(p->project_id)) == NULL)
			continue;
		RB_FOREACH(wl, winlinks, &s->windows) {
			if (!todo_api_is_session(wl->window, &card))
				continue;
			if (comma++)
				evbuffer_add(call->json, ",", 1);
			todo_api_add_session(call->json, wl, NULL);
			todo_api_add_text(call->text, "@%u\t%s\t%s:%lld",
			    wl->window->id, p->name,
			    todo_card_kind_names[card.kind],
			    (long long)card.id);
		}
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
}

/* The conversation the ID names; NULL after an error. */
static struct winlink *
todo_api_session(struct cmdq_item *item, struct api_call *call)
{
	const char		*id = api_get(call, "ID");
	struct window		*w;
	struct todo_card	 card;

	w = window_find_by_id_str(id);
	if (w == NULL || !todo_api_is_session(w, &card) ||
	    TAILQ_EMPTY(&w->winlinks)) {
		api_error(item, call, "session_not_found",
		    "no conversation: %s", id);
		return (NULL);
	}
	return (TAILQ_FIRST(&w->winlinks));
}

/* The pane to send to, or NULL after an error when it has closed. */
static struct window_pane *
todo_api_session_pane(struct cmdq_item *item, struct api_call *call,
    struct winlink *wl)
{
	struct window_pane	*wp;

	if ((wp = todo_api_card_pane(wl->window)) == NULL) {
		api_error(item, call, "session_not_found",
		    "the pane of conversation %s is gone", api_get(call, "ID"));
	}
	return (wp);
}

void
todo_api_session_show(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;

	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) != NULL)
		todo_api_add_session(call->json, wl, wp);
}

/* Start Claude Code on a card in the background, like a schedule does. */
void
todo_api_session_start(struct cmdq_item *item, struct api_call *call)
{
	struct todo_project	*p;
	struct session		*s;
	struct winlink		*wl;
	struct todo_card	 card;
	struct options		*oo;
	const char		*about = api_get(call, "--about"), *errstr;
	const char		*error;
	char			*kind;
	u_int			 i;

	kind = xstrndup(about, strcspn(about, ":"));
	for (i = 0; i < nitems(todo_card_kind_names); i++) {
		if (strcmp(kind, todo_card_kind_names[i]) == 0)
			break;
	}
	free(kind);
	errstr = "missing";
	if (strchr(about, ':') != NULL)
		card.id = strtonum(strchr(about, ':') + 1, 1, LLONG_MAX,
		    &errstr);
	if (i == nitems(todo_card_kind_names) || errstr != NULL) {
		api_error(item, call, "invalid_argument",
		    "--about is issue:N, pr:N or todo:ID, not %s", about);
		return;
	}
	card.kind = i;
	if (call->input == NULL || *call->input == '\0') {
		api_error(item, call, "missing_argument",
		    "no message on stdin");
		return;
	}
	if ((p = todo_api_project(item, call)) == NULL)
		return;
	if ((s = todo_project_session(p->project_id)) == NULL) {
		api_error(item, call, "project_not_found",
		    "project %s has no session", p->name);
		return;
	}
	error = NULL;
	if (card.kind == TODO_CARD_TODO) {
		if (todo_todo_title(p->project_id, card.id) == NULL)
			error = "todo_not_found";
	} else if (!github_card_exists_project(p->project_id,
	    card.kind == TODO_CARD_PR, card.id))
		error = card.kind == TODO_CARD_PR ? "pr_not_found" :
		    "issue_not_found";
	if (error != NULL) {
		api_error(item, call, error, "no %s in %s", about, p->name);
		return;
	}
	wl = todo_spawn_card_common(s, NULL, NULL, &card, 0, TODO_AGENT_CLAUDE,
	    call->input, NULL, 1);
	if (wl == NULL) {
		api_error(item, call, "unexpected", "could not start %s", about);
		return;
	}
	/* Show it working now; Claude Code's hooks take over from here. */
	oo = wl->window->options;
	options_set_string(oo, "@ai_state", 0, "working");
	window_ai_state_changed(oo, s, wl->window, NULL, "working", 1);
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}

/* Type text into a conversation as a paste, then Enter. */
void
todo_api_session_send(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;
	const char		*data, *end, *line;
	char			*cp;
	size_t			 n;
	int			 bracket;

	if (call->input == NULL || *call->input == '\0') {
		api_error(item, call, "missing_argument",
		    "no message on stdin");
		return;
	}
	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) == NULL)
		return;
	if (wp->fd != -1 && (~wp->flags & PANE_INPUTOFF)) {
		bracket = (wp->screen->mode & MODE_BRACKETPASTE);
		if (bracket)
			bufferevent_write(wp->event, "\033[200~", 6);
		data = call->input;
		end = data + strlen(data);
		for (;;) {
			line = memchr(data, '\n', end - data);
			n = utf8_stravisx(&cp, data,
			    (line == NULL ? end : line) - data,
			    VIS_SAFE|VIS_NOSLASH);
			bufferevent_write(wp->event, cp, n);
			free(cp);
			if (line == NULL)
				break;
			bufferevent_write(wp->event, "\r", 1);
			data = line + 1;
		}
		if (bracket)
			bufferevent_write(wp->event, "\033[201~", 6);
		bufferevent_write(wp->event, "\r", 1);
	}
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}

/* Escape interrupts the turn; the conversation stays. */
void
todo_api_session_stop(struct cmdq_item *item, struct api_call *call)
{
	struct winlink		*wl;
	struct window_pane	*wp;
	struct options		*oo;
	struct options_entry	*o;
	char			*old;

	if ((wl = todo_api_session(item, call)) == NULL)
		return;
	if ((wp = todo_api_session_pane(item, call, wl)) == NULL)
		return;
	if (wp->fd != -1 && (~wp->flags & PANE_INPUTOFF))
		bufferevent_write(wp->event, "\033", 1);
	/* Claude Code runs no hook when interrupted, so clear the state here. */
	oo = wl->window->options;
	if ((o = options_get_only(oo, "@ai_state")) != NULL) {
		old = xstrdup(options_get_string(oo, "@ai_state"));
		options_remove_or_default(o, NULL, NULL);
		window_ai_state_changed(oo, wl->session, wl->window, old, NULL,
		    1);
		free(old);
	}
	todo_api_add_session(call->json, wl, NULL);
	todo_api_add_text(call->text, "@%u", wl->window->id);
}
