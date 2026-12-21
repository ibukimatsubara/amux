/*
 * Copyright (c) 2026 MIBUKI
 * SPDX-License-Identifier: MIT
 */

/*
 * Schedules from ~/.config/amux/schedules.json.
 */

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <event.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tmux.h"
#include "todo.h"

enum schedule_trigger_type {
	SCHEDULE_EVERY,
	SCHEDULE_DAILY,
	SCHEDULE_WEEKLY,
	SCHEDULE_MONTHLY,
	SCHEDULE_GITHUB,
	SCHEDULE_HOOK
};

enum schedule_github_event {
	SCHEDULE_GH_PR_REVIEW_WAITING,
	SCHEDULE_GH_PR_FIX_WAITING,
	SCHEDULE_GH_PR_CI_FAILED,
	SCHEDULE_GH_ISSUE_OPENED,
	SCHEDULE_GH_ISSUE_COMMENTED
};

enum schedule_mark {
	SCHEDULE_MARK_NONE,
	SCHEDULE_MARK_IMPLEMENTING,
	SCHEDULE_MARK_REVIEWING,
	SCHEDULE_MARK_FIXING
};

enum schedule_card_kind {
	SCHEDULE_CARD_TODO,
	SCHEDULE_CARD_ISSUE,
	SCHEDULE_CARD_PR
};

enum schedule_check_result {
	CHECK_PENDING,
	CHECK_RUN,
	CHECK_SKIP,
	CHECK_EXIT_ERROR,
	CHECK_SIGNAL,
	CHECK_TIMEOUT,
	CHECK_START_ERROR,
	CHECK_NO_CWD
};

struct schedule_check {
	struct schedule		*owner;
	int64_t			 project_id;
	char			*project;
	struct job		*job;
	struct event		 timer;
	enum schedule_check_result result;
	int			 detail;
	LIST_ENTRY(schedule_check) entry;
};

struct schedule {
	char			*precheck;
	int			 precheck_timeout;
	LIST_HEAD(, schedule_check) checks;
	u_int			 index;	/* in the file's array */
	char			*name;
	int			 save_projects;
	int			 save_agent;
	char			**projects;
	u_int			 nprojects;
	enum schedule_trigger_type trigger;
	int			 interval;
	int			 hour;
	int			 minute;
	int			 weekday;
	int			 monthday;
	enum schedule_github_event github_event;
	int			 hook_waiting;
	int			 when_assignee_me;
	int			 when_author_trusted;
	char			**labels;
	u_int			 nlabels;
	enum schedule_mark	 mark;
	char			*prompt;
	enum todo_agent		 agent;
	char			*model;	/* NULL is the agent's default */
	char			*effort;	/* NULL lets the agent choose */
	struct event		 timer;
	int			 timer_added;
};

struct schedule_card {
	int64_t		 project_id;
	enum schedule_card_kind kind;
	int64_t		 number;
	char		*auto_state;
	char		*run_state;
	enum todo_message failure;	/* MSG_COUNT when the run did not fail */

	TAILQ_ENTRY(schedule_card) entry;
};
static TAILQ_HEAD(, schedule_card) schedule_cards =
    TAILQ_HEAD_INITIALIZER(schedule_cards);

struct schedule_run {
	u_int		 window_id;
	int64_t		 project_id;
	enum schedule_card_kind kind;
	int64_t		 number;
	enum schedule_mark mark;
	char		*state;
	int		 ai_seen;

	TAILQ_ENTRY(schedule_run) entry;
};
static TAILQ_HEAD(, schedule_run) schedule_runs =
    TAILQ_HEAD_INITIALIZER(schedule_runs);

struct schedule_pending {
	int64_t		 project_id;
	int64_t		 after;
	char		*title;
	char		*prompt;
	enum todo_agent	 agent;
	char		*model;
	char		*effort;
	enum schedule_mark mark;

	TAILQ_ENTRY(schedule_pending) entry;
};
static TAILQ_HEAD(, schedule_pending) schedule_pending =
    TAILQ_HEAD_INITIALIZER(schedule_pending);

struct schedule_reserved {
	int64_t		 project_id;
	int64_t		 next;

	TAILQ_ENTRY(schedule_reserved) entry;
};
static TAILQ_HEAD(, schedule_reserved) schedule_reserved =
    TAILQ_HEAD_INITIALIZER(schedule_reserved);

struct schedule_fix_count {
	int64_t		 project_id;
	int64_t		 number;
	u_int		 count;

	TAILQ_ENTRY(schedule_fix_count) entry;
};
static TAILQ_HEAD(, schedule_fix_count) schedule_fix_counts =
    TAILQ_HEAD_INITIALIZER(schedule_fix_counts);

static struct schedule	*schedules;
static u_int		 schedule_count;
static int		 schedule_max_fix_runs = 3;
static int		 schedule_started;
static struct events_sink *schedule_unlinked_sink;
static struct event	 schedule_save_timer;

static void	schedule_load(void);
static void	schedule_reload(void);
static void	schedule_timer_callback(int, short, void *);
static void	schedule_set_timer(struct schedule *);
static void	schedule_pi_models_start(void);
static void	schedule_pi_models_callback(struct job *);
static void	schedule_pi_models_free(void);
static void	schedule_agy_models_start(void);
static void	schedule_agy_models_callback(struct job *);
static void	schedule_agy_models_free(void);
static void	schedule_codex_models_load(void);
static int	schedule_next_time(struct schedule *, time_t, time_t *);
static void	schedule_time_run(struct schedule *);
static void	schedule_window_unlinked(const char *, struct event_payload *,
		    void *);
static void	schedule_record_failure(struct schedule_run *);
static struct schedule_card *schedule_find_card(int64_t,
		    enum schedule_card_kind, int64_t, int);
static int	schedule_when_matches(struct schedule *, int, char **, u_int,
		    char **, u_int, const char *, int);
static int	schedule_has_project(struct schedule *, int64_t);
static int	schedule_run_card(int64_t, enum schedule_card_kind, int64_t,
		    const char *, const char *, enum todo_agent, const char *,
		    const char *, enum schedule_mark, const char *, int,
		    const char *);
static int	schedule_is_time(struct schedule *);
static void	schedule_refresh(int64_t);
static const char *schedule_mark_name(enum schedule_mark);
static enum schedule_mark schedule_mark_parse(const char *);
static int	schedule_window_card(struct window *, enum schedule_card_kind *,
		    int64_t *);

static const char *schedule_mark_names[] = {
	NULL,
	"implementing",
	"reviewing",
	"fixing"
};

/* The agents a schedule can use; the rest can only be a card's default. */
const enum todo_agent schedule_agents[SCHEDULE_AGENT_COUNT] = {
	TODO_AGENT_CLAUDE,
	TODO_AGENT_CODEX,
	TODO_AGENT_PI,
	TODO_AGENT_DSH_TUI,
	TODO_AGENT_AGY
};

static struct todo_model	*schedule_pi_model_list;
static u_int			 schedule_pi_model_count;
static struct todo_model	*schedule_codex_model_list;
static u_int			 schedule_codex_model_count;
static char			***schedule_codex_model_levels;
static u_int			*schedule_codex_model_nlevels;
static const char		**schedule_codex_effort_union;
static struct todo_model	*schedule_agy_model_list;
static u_int			 schedule_agy_model_count;

static int	schedule_effort_seen(const char **, u_int, const char *);

static const char schedule_default_json_ja[] =
"{\n"
"  \"max_fix_runs\": 3,\n"
"  \"schedules\": [\n"
"    {\n"
"      \"name\": \"PR を自動でレビュー\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_review_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"reviewing\",\n"
"      \"prompt\": \"PR をレビューして PR に投稿し、本文の最後の行に「判定: 修正待ち」「判定: 判断待ち」「判定: マージ待ち」のどれかを書く\"\n"
"    },\n"
"    {\n"
"      \"name\": \"指摘を自動で修正\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_fix_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"fixing\",\n"
"      \"prompt\": \"レビューの指摘を修正して PR に投稿する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Issue を自動で実装\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"issue_opened\"},\n"
"      \"when\": {\"assignee_me\": true, \"author_trusted\": true},\n"
"      \"marks\": \"implementing\",\n"
"      \"prompt\": \"Issue を実装して PR を作る\"\n"
"    },\n"
"    {\n"
"      \"name\": \"セキュリティレビュー\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"セキュリティの観点でリポジトリを点検する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"脆弱性情報の巡回\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"daily\": \"08:00\"},\n"
"      \"prompt\": \"依存の脆弱性情報を巡回して報告する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Docs の点検\",\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"Docs の古い記述や抜けを点検する\"\n"
"    }\n"
"  ]\n"
"}\n";

static const char schedule_default_json_en[] =
"{\n"
"  \"max_fix_runs\": 3,\n"
"  \"schedules\": [\n"
"    {\n"
"      \"name\": \"Review PRs automatically\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_review_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"reviewing\",\n"
"      \"prompt\": \"Review the PR, post the review to the PR, and write one of \\\"Verdict: fixes needed\\\", \\\"Verdict: decision needed\\\" or \\\"Verdict: ready to merge\\\" on the last line of the body\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Fix review comments automatically\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_fix_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"fixing\",\n"
"      \"prompt\": \"Fix the review comments and post them to the PR\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Implement Issues automatically\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"issue_opened\"},\n"
"      \"when\": {\"assignee_me\": true, \"author_trusted\": true},\n"
"      \"marks\": \"implementing\",\n"
"      \"prompt\": \"Implement the Issue and create a PR\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Security review\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"Check the repository for security issues\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Check vulnerability reports\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"daily\": \"08:00\"},\n"
"      \"prompt\": \"Check for vulnerability reports about the dependencies and report them\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Review the docs\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"Check the docs for outdated descriptions and omissions\"\n"
"    }\n"
"  ]\n"
"}\n";


static char *
schedule_path(void)
{
	const char	*home = find_home();
	char		*path;

	if (home == NULL)
		return (NULL);
	xasprintf(&path, "%s/.config/amux/schedules.json", home);
	return (path);
}

static char *
schedule_read(void)
{
	char	*path, *input;
	FILE	*f;
	long	 size;
	size_t	 n;

	if ((path = schedule_path()) == NULL)
		return (NULL);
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

static void
schedule_make_dir(void)
{
	const char	*home = find_home();
	char		*path;

	if (home == NULL)
		return;
	xasprintf(&path, "%s/.config", home);
	mkdir(path, 0700);
	free(path);
	xasprintf(&path, "%s/.config/amux", home);
	mkdir(path, 0700);
	free(path);
}

static void
schedule_write_defaults(void)
{
	const char	*json;
	char		*path;
	FILE		*f;

	if ((path = schedule_path()) == NULL)
		return;
	json = todo_settings.language == LANG_JA ?
	    schedule_default_json_ja : schedule_default_json_en;
	schedule_make_dir();
	if ((f = fopen(path, "wb")) != NULL) {
		fwrite(json, 1, strlen(json), f);
		fclose(f);
	}
	free(path);
}

static void
schedule_parse_strings(struct json_node *node, const char *key,
    char ***out, u_int *count)
{
	struct json_node	*array, *member;
	const char		*value;

	*out = NULL;
	*count = 0;
	if (json_find_array(node, key, &array, NULL) != 0)
		return;
	for (member = json_array_first(array); member != NULL;
	    member = json_array_next(member)) {
		if (json_get_string(member, &value) != 0)
			continue;
		*out = xreallocarray(*out, *count + 1, sizeof **out);
		(*out)[(*count)++] = json_decode_string(value);
	}
}

static int
schedule_parse_every(const char *value, int *interval)
{
	char	*end;
	long	 number, seconds;

	errno = 0;
	number = strtol(value, &end, 10);
	if (errno != 0 || end == value || number <= 0)
		return (-1);
	if (strcmp(end, "s") == 0)
		seconds = number;
	else if (strcmp(end, "m") == 0)
		seconds = number * 60;
	else if (strcmp(end, "h") == 0)
		seconds = number * 3600;
	else
		return (-1);
	if (seconds <= 0 || seconds > INT_MAX)
		return (-1);
	*interval = (int)seconds;
	return (0);
}

static int
schedule_parse_hhmm(const char *value, int *hour, int *minute)
{
	int	h, m;
	char	extra;

	if (sscanf(value, "%d:%d%c", &h, &m, &extra) != 2)
		return (-1);
	if (h < 0 || h > 23 || m < 0 || m > 59)
		return (-1);
	*hour = h;
	*minute = m;
	return (0);
}

static int
schedule_parse_trigger(struct json_node *trigger, struct schedule *sc)
{
	const char	*value;
	char		day[8], extra;
	int		h, m;

	if (json_find_string(trigger, "every", &value, NULL) == 0) {
		if (schedule_parse_every(value, &sc->interval) != 0)
			return (-1);
		sc->trigger = SCHEDULE_EVERY;
		return (0);
	}
	if (json_find_string(trigger, "daily", &value, NULL) == 0) {
		if (schedule_parse_hhmm(value, &sc->hour, &sc->minute) != 0)
			return (-1);
		sc->trigger = SCHEDULE_DAILY;
		return (0);
	}
	if (json_find_string(trigger, "weekly", &value, NULL) == 0) {
		if (sscanf(value, "%7s %d:%d%c", day, &h, &m, &extra) != 3)
			return (-1);
		if (h < 0 || h > 23 || m < 0 || m > 59)
			return (-1);
		if (strcmp(day, "sun") == 0)
			sc->weekday = 0;
		else if (strcmp(day, "mon") == 0)
			sc->weekday = 1;
		else if (strcmp(day, "tue") == 0)
			sc->weekday = 2;
		else if (strcmp(day, "wed") == 0)
			sc->weekday = 3;
		else if (strcmp(day, "thu") == 0)
			sc->weekday = 4;
		else if (strcmp(day, "fri") == 0)
			sc->weekday = 5;
		else if (strcmp(day, "sat") == 0)
			sc->weekday = 6;
		else
			return (-1);
		sc->hour = h;
		sc->minute = m;
		sc->trigger = SCHEDULE_WEEKLY;
		return (0);
	}
	if (json_find_string(trigger, "monthly", &value, NULL) == 0) {
		if (sscanf(value, "%d %d:%d%c", &sc->monthday, &h, &m,
		    &extra) != 3)
			return (-1);
		if (sc->monthday < 1 || sc->monthday > 31 ||
		    h < 0 || h > 23 || m < 0 || m > 59)
			return (-1);
		sc->hour = h;
		sc->minute = m;
		sc->trigger = SCHEDULE_MONTHLY;
		return (0);
	}
	if (json_find_string(trigger, "github", &value, NULL) == 0) {
		if (strcmp(value, "pr_review_waiting") == 0)
			sc->github_event = SCHEDULE_GH_PR_REVIEW_WAITING;
		else if (strcmp(value, "pr_fix_waiting") == 0)
			sc->github_event = SCHEDULE_GH_PR_FIX_WAITING;
		else if (strcmp(value, "pr_ci_failed") == 0)
			sc->github_event = SCHEDULE_GH_PR_CI_FAILED;
		else if (strcmp(value, "issue_opened") == 0)
			sc->github_event = SCHEDULE_GH_ISSUE_OPENED;
		else if (strcmp(value, "issue_commented") == 0)
			sc->github_event = SCHEDULE_GH_ISSUE_COMMENTED;
		else
			return (-1);
		sc->trigger = SCHEDULE_GITHUB;
		return (0);
	}
	if (json_find_string(trigger, "hook", &value, NULL) == 0) {
		if (strcmp(value, "replied") == 0)
			sc->hook_waiting = 0;
		else if (strcmp(value, "waiting") == 0)
			sc->hook_waiting = 1;
		else
			return (-1);
		sc->trigger = SCHEDULE_HOOK;
		return (0);
	}
	return (-1);
}

static enum schedule_mark
schedule_mark_parse(const char *value)
{
	if (value != NULL) {
		if (strcmp(value, "implementing") == 0)
			return (SCHEDULE_MARK_IMPLEMENTING);
		if (strcmp(value, "reviewing") == 0)
			return (SCHEDULE_MARK_REVIEWING);
		if (strcmp(value, "fixing") == 0)
			return (SCHEDULE_MARK_FIXING);
	}
	return (SCHEDULE_MARK_NONE);
}

static const char *
schedule_mark_name(enum schedule_mark mark)
{
	if (mark == SCHEDULE_MARK_NONE)
		return (NULL);
	return (schedule_mark_names[mark]);
}

static void
schedule_check_free(struct schedule_check *check, const char *reason)
{
	LIST_REMOVE(check, entry);
	if (check->job != NULL) {
		evtimer_del(&check->timer);
		job_kill_group(check->job);
		job_free(check->job);
		server_add_message("schedule precheck cancelled (%s, %s): %s",
		    check->owner->name, check->project, reason);
	}
	free(check->project);
	free(check);
}

static void
schedule_free(struct schedule *sc)
{
	u_int	i;

	if (sc->timer_added)
		evtimer_del(&sc->timer);
	while (!LIST_EMPTY(&sc->checks))
		schedule_check_free(LIST_FIRST(&sc->checks), "reloaded");
	free(sc->precheck);
	for (i = 0; i < sc->nprojects; i++)
		free(sc->projects[i]);
	free(sc->projects);
	for (i = 0; i < sc->nlabels; i++)
		free(sc->labels[i]);
	free(sc->labels);
	free(sc->name);
	free(sc->prompt);
	free(sc->model);
	free(sc->effort);
}

static int
schedule_add_parsed(struct schedule *sc)
{
	schedules = xreallocarray(schedules, schedule_count + 1,
	    sizeof *schedules);
	schedules[schedule_count++] = *sc;
	return (0);
}

static void
schedule_parse_when(struct json_node *when, struct schedule *sc)
{
	int	value;

	if (json_find_boolean(when, "assignee_me", &value, NULL) == 0)
		sc->when_assignee_me = value;
	if (json_find_boolean(when, "author_trusted", &value, NULL) == 0)
		sc->when_author_trusted = value;
	schedule_parse_strings(when, "labels", &sc->labels, &sc->nlabels);
}

static int
schedule_parse_agent(const char *value, enum todo_agent *agent)
{
	u_int	i;

	for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
		if (strcmp(value, todo_agent_names[schedule_agents[i]]) == 0) {
			*agent = schedule_agents[i];
			return (0);
		}
	}
	return (-1);
}

static const char *
schedule_parse_precheck(struct json_node *node, struct schedule *sc)
{
	const char	*value;
	char		*timeout;
	int		 valid;

	if (json_find(node, "precheck") == NULL) {
		if (json_find(node, "precheck_timeout") != NULL)
			return ("a precheck_timeout without a precheck");
		return (NULL);
	}
	if (!schedule_is_time(sc))
		return ("a precheck without a time trigger");
	if (json_find_string(node, "precheck", &value, NULL) != 0)
		return ("an invalid precheck");
	sc->precheck = json_decode_string(value);
	if (sc->precheck[strspn(sc->precheck, " \t\r\n\v\f")] == '\0')
		return ("an empty precheck");
	sc->precheck_timeout = 30;
	if (json_find(node, "precheck_timeout") == NULL)
		return (NULL);
	if (json_find_string(node, "precheck_timeout", &value, NULL) != 0)
		return ("an invalid precheck_timeout");
	timeout = json_decode_string(value);
	valid = schedule_parse_every(timeout, &sc->precheck_timeout);
	free(timeout);
	if (valid != 0)
		return ("an invalid precheck_timeout");
	return (NULL);
}

/*
 * Parse one schedule as loading does. Returns 0 and fills out, or -1 with
 * reason set when loading would discard it. The caller owns out.
 */
static int
schedule_parse_schedule(struct json_node *node, u_int index,
    struct schedule *out, const char **reason)
{
	struct schedule	 sc;
	struct json_node	*trigger, *when;
	const char	*value;

	memset(&sc, 0, sizeof sc);
	sc.index = index;
	sc.agent = TODO_AGENT_CLAUDE;
	if (json_find_string(node, "name", &value, NULL) != 0) {
		*reason = "no name";
		goto fail;
	}
	sc.name = json_decode_string(value);
	schedule_parse_strings(node, "projects", &sc.projects, &sc.nprojects);
	if (json_find_object(node, "trigger", &trigger, NULL) != 0 ||
	    schedule_parse_trigger(trigger, &sc) != 0) {
		*reason = "an invalid trigger";
		goto fail;
	}
	*reason = schedule_parse_precheck(node, &sc);
	if (*reason != NULL)
		goto fail;
	if (sc.trigger == SCHEDULE_GITHUB || sc.trigger == SCHEDULE_HOOK)
		sc.when_author_trusted = 1;
	if (json_find_object(node, "when", &when, NULL) == 0)
		schedule_parse_when(when, &sc);
	if (json_find_string(node, "marks", &value, NULL) == 0)
		sc.mark = schedule_mark_parse(value);
	if (json_find_string(node, "agent", &value, NULL) == 0) {
		if (schedule_parse_agent(value, &sc.agent) != 0) {
			*reason = "an unsupported agent";
			goto fail;
		}
	}
	if (json_find_string(node, "model", &value, NULL) == 0) {
		if (*value != '\0')
			sc.model = json_decode_string(value);
	}
	if (json_find_string(node, "effort", &value, NULL) == 0) {
		if (*value != '\0')
			sc.effort = json_decode_string(value);
	}
	if (json_find_string(node, "prompt", &value, NULL) != 0) {
		*reason = "no prompt";
		goto fail;
	}
	sc.prompt = json_decode_string(value);
	*out = sc;
	return (0);

fail:
	schedule_free(&sc);
	return (-1);
}

/* Check an edited schedule the way loading does; -1 with the reason. */
static int
schedule_check_json(struct json_node *node, const char *what, char **error)
{
	struct schedule	 sc;
	const char	*reason = NULL;

	if (schedule_parse_schedule(node, 0, &sc, &reason) == 0) {
		schedule_free(&sc);
		return (0);
	}
	xasprintf(error, "the %s schedule has %s; not saved", what,
	    reason == NULL ? "an invalid form" : reason);
	return (-1);
}

/* The parsed schedules.json, written with the defaults if missing. */
static struct json_node *
schedule_parse_file(void)
{
	struct json_node	*root;
	char			*input;

	input = schedule_read();
	if (input == NULL) {
		schedule_write_defaults();
		input = schedule_read();
	}
	if (input == NULL)
		return (NULL);
	root = json_parse_extended(input, NULL);
	free(input);
	return (root);
}

static void
schedule_load(void)
{
	struct schedule		 sc;
	struct json_node	*root, *array, *node;
	const char		*value, *reason;
	char			*name;
	int64_t			 max_fix_runs;
	u_int			 index = 0;

	schedule_max_fix_runs = 3;
	if ((root = schedule_parse_file()) == NULL)
		return;
	if (json_find_number(root, "max_fix_runs", &max_fix_runs, NULL) == 0 &&
	    max_fix_runs >= 0 && max_fix_runs <= INT_MAX)
		schedule_max_fix_runs = (int)max_fix_runs;
	if (json_find_array(root, "schedules", &array, NULL) == 0) {
		for (node = json_array_first(array); node != NULL;
		    node = json_array_next(node)) {
			if (schedule_parse_schedule(node, index, &sc,
			    &reason) == 0)
				schedule_add_parsed(&sc);
			else {
				if (json_find_string(node, "name", &value,
				    NULL) == 0)
					name = json_decode_string(value);
				else
					xasprintf(&name, "#%u", index);
				server_add_message("schedule %s ignored: %s",
				    name, reason);
				free(name);
			}
			index++;
		}
	}
	json_destroy_node(root);
}

static int
schedule_next_time(struct schedule *sc, time_t now, time_t *when)
{
	struct tm	 tm, base;
	time_t		 candidate;
	int		 i, year, month, extra;

	if (sc->trigger == SCHEDULE_EVERY) {
		*when = now + sc->interval;
		return (0);
	}
	localtime_r(&now, &base);
	if (sc->trigger == SCHEDULE_DAILY) {
		memcpy(&tm, &base, sizeof tm);
		tm.tm_hour = sc->hour;
		tm.tm_min = sc->minute;
		tm.tm_sec = 0;
		tm.tm_isdst = -1;
		candidate = mktime(&tm);
		if (candidate <= now) {
			tm.tm_mday++;
			tm.tm_hour = sc->hour;
			tm.tm_min = sc->minute;
			tm.tm_sec = 0;
			tm.tm_isdst = -1;
			candidate = mktime(&tm);
		}
		*when = candidate;
		return (0);
	}
	if (sc->trigger == SCHEDULE_WEEKLY) {
		memcpy(&tm, &base, sizeof tm);
		tm.tm_mday += (sc->weekday - base.tm_wday + 7) % 7;
		tm.tm_hour = sc->hour;
		tm.tm_min = sc->minute;
		tm.tm_sec = 0;
		tm.tm_isdst = -1;
		candidate = mktime(&tm);
		if (candidate <= now) {
			tm.tm_mday += 7;
			tm.tm_hour = sc->hour;
			tm.tm_min = sc->minute;
			tm.tm_sec = 0;
			tm.tm_isdst = -1;
			candidate = mktime(&tm);
		}
		*when = candidate;
		return (0);
	}
	if (sc->trigger == SCHEDULE_MONTHLY) {
		year = base.tm_year;
		month = base.tm_mon;
		for (i = 0; i < 24; i++) {
			extra = (month + i) / 12;
			memset(&tm, 0, sizeof tm);
			tm.tm_year = year + extra;
			tm.tm_mon = (month + i) % 12;
			tm.tm_mday = sc->monthday;
			tm.tm_hour = sc->hour;
			tm.tm_min = sc->minute;
			tm.tm_sec = 0;
			tm.tm_isdst = -1;
			candidate = mktime(&tm);
			if (tm.tm_mon != (month + i) % 12 ||
			    tm.tm_mday != sc->monthday)
				continue;
			if (candidate > now) {
				*when = candidate;
				return (0);
			}
		}
		return (-1);
	}
	return (-1);
}

static int
schedule_is_time(struct schedule *sc)
{
	return (sc->trigger == SCHEDULE_EVERY ||
	    sc->trigger == SCHEDULE_DAILY ||
	    sc->trigger == SCHEDULE_WEEKLY ||
	    sc->trigger == SCHEDULE_MONTHLY);
}

static void
schedule_set_timer(struct schedule *sc)
{
	struct timeval	tv;
	time_t		now, when;

	if (!schedule_is_time(sc))
		return;
	now = time(NULL);
	if (schedule_next_time(sc, now, &when) != 0)
		return;
	tv.tv_sec = when - now;
	tv.tv_usec = 0;
	if (tv.tv_sec < 1)
		tv.tv_sec = 1;
	evtimer_add(&sc->timer, &tv);
	sc->timer_added = 1;
}

static void
schedule_timer_callback(__unused int fd, __unused short events, void *data)
{
	struct schedule	*sc = data;

	sc->timer_added = 0;
	schedule_time_run(sc);
	schedule_set_timer(sc);
}

static struct schedule_reserved *
schedule_find_reserved(int64_t project_id, int create)
{
	struct schedule_reserved	*r;

	TAILQ_FOREACH(r, &schedule_reserved, entry) {
		if (r->project_id == project_id)
			return (r);
	}
	if (!create)
		return (NULL);
	r = xcalloc(1, sizeof *r);
	r->project_id = project_id;
	TAILQ_INSERT_TAIL(&schedule_reserved, r, entry);
	return (r);
}

static void
schedule_time_enqueue(struct schedule *sc, int64_t project_id)
{
	struct schedule_pending	*p;
	struct schedule_reserved *r;
	int64_t			 last;

	p = xcalloc(1, sizeof *p);
	p->project_id = project_id;
	p->title = xstrdup(sc->name);
	p->prompt = xstrdup(sc->prompt);
	p->agent = sc->agent;
	if (sc->model != NULL)
		p->model = xstrdup(sc->model);
	if (sc->effort != NULL)
		p->effort = xstrdup(sc->effort);
	p->mark = sc->mark;
	r = schedule_find_reserved(project_id, 1);
	last = todo_todo_last_id(project_id);
	if (last >= r->next)
		r->next = last + 1;
	p->after = r->next++;
	TAILQ_INSERT_TAIL(&schedule_pending, p, entry);
	todo_add(project_id, sc->name);
}

static struct schedule_check *
schedule_check_find(struct schedule *sc, int64_t project_id)
{
	struct schedule_check	*check;

	LIST_FOREACH(check, &sc->checks, entry) {
		if (check->project_id == project_id)
			return (check);
	}
	return (NULL);
}

u_int
schedule_precheck_failures(void)
{
	struct schedule_check	*check;
	u_int			 i, failures = 0;

	for (i = 0; i < schedule_count; i++) {
		LIST_FOREACH(check, &schedules[i].checks, entry) {
			if (check->result >= CHECK_EXIT_ERROR &&
			    schedule_has_project(&schedules[i], check->project_id))
				failures++;
		}
	}
	return (failures);
}

char *
schedule_precheck_status(u_int i, u_int j)
{
	static const enum todo_message messages[] = {
		[CHECK_PENDING] = MSG_PRECHECK_PENDING,
		[CHECK_RUN] = MSG_PRECHECK_RUN,
		[CHECK_SKIP] = MSG_PRECHECK_SKIP,
		[CHECK_EXIT_ERROR] = MSG_PRECHECK_EXIT,
		[CHECK_SIGNAL] = MSG_PRECHECK_SIGNAL,
		[CHECK_TIMEOUT] = MSG_PRECHECK_TIMEOUT,
		[CHECK_START_ERROR] = MSG_PRECHECK_START,
		[CHECK_NO_CWD] = MSG_PRECHECK_CWD
	};
	struct schedule		*sc;
	struct schedule_check	*check = NULL;
	const char		*project, *status;
	char			*out, *reason = NULL;
	int			 checking;
	int64_t			 project_id;

	if (i >= schedule_count)
		return (NULL);
	sc = &schedules[i];
	if (sc->precheck == NULL || j >= sc->nprojects)
		return (NULL);
	project = sc->projects[j];
	if (todo_project_id_by_name(project, &project_id))
		check = schedule_check_find(sc, project_id);
	checking = check != NULL && check->job != NULL;
	if (check == NULL)
		status = tr(MSG_PRECHECK_PENDING);
	else if (checking && check->result < CHECK_EXIT_ERROR) {
		status = tr(MSG_PRECHECK_CHECKING);
		checking = 0;
	} else {
		status = tr(messages[check->result]);
		if (check->result == CHECK_TIMEOUT)
			xasprintf(&reason, "%s (%ds)", status, check->detail);
		else if (check->result == CHECK_EXIT_ERROR ||
		    check->result == CHECK_SIGNAL)
			xasprintf(&reason, "%s %d", status, check->detail);
	}
	xasprintf(&out, "    %s  %s%s%s", project,
	    reason != NULL ? reason : status, checking ? "  " : "",
	    checking ? tr(MSG_PRECHECK_CHECKING) : "");
	free(reason);
	return (out);
}

static void
schedule_check_record(struct schedule_check *check,
    enum schedule_check_result result, int detail)
{
	const char	*name = check->owner->name;
	char		 reason[64];

	if (result >= CHECK_EXIT_ERROR &&
	    (check->result != result || check->detail != detail)) {
		switch (result) {
		case CHECK_EXIT_ERROR:
			xsnprintf(reason, sizeof reason, "exit code %d", detail);
			break;
		case CHECK_SIGNAL:
			xsnprintf(reason, sizeof reason, "signal %d", detail);
			break;
		case CHECK_TIMEOUT:
			xsnprintf(reason, sizeof reason, "timed out after %ds",
			    detail);
			break;
		case CHECK_START_ERROR:
			strlcpy(reason, "failed to start", sizeof reason);
			break;
		default:
			strlcpy(reason, "project directory unavailable",
			    sizeof reason);
			break;
		}
		server_add_message("schedule precheck failed (%s, %s): %s",
		    name, check->project, reason);
	} else if (result < CHECK_EXIT_ERROR && check->result >= CHECK_EXIT_ERROR)
		server_add_message("schedule precheck recovered (%s, %s)",
		    name, check->project);
	check->result = result;
	check->detail = detail;
	todo_redraw_clients();
	if (result == CHECK_RUN &&
	    schedule_has_project(check->owner, check->project_id))
		schedule_time_enqueue(check->owner, check->project_id);
}

static void
schedule_check_done(struct job *job)
{
	struct schedule_check	*check = job_get_data(job);
	int			 status = job_get_status(job), code;

	evtimer_del(&check->timer);
	check->job = NULL;
	if (WIFSIGNALED(status))
		schedule_check_record(check, CHECK_SIGNAL, WTERMSIG(status));
	else if (WIFEXITED(status)) {
		code = WEXITSTATUS(status);
		if (code == 0)
			schedule_check_record(check, CHECK_RUN, 0);
		else if (code == 3)
			schedule_check_record(check, CHECK_SKIP, 0);
		else
			schedule_check_record(check, CHECK_EXIT_ERROR, code);
	}
}

static void
schedule_check_timeout(__unused int fd, __unused short events, void *data)
{
	struct schedule_check	*check = data;
	struct job		*job = check->job;

	check->job = NULL;
	job_kill_group(job);
	job_free(job);
	schedule_check_record(check, CHECK_TIMEOUT,
	    check->owner->precheck_timeout);
}

static void
schedule_time_run(struct schedule *sc)
{
	struct schedule_check	*check;
	struct todo_project	*p;
	struct session		*s;
	struct timeval		 tv = { sc->precheck_timeout, 0 };
	int64_t			 project_id;
	u_int			 i;

	for (i = 0; i < sc->nprojects; i++) {
		if (!todo_project_id_by_name(sc->projects[i], &project_id))
			continue;
		if (sc->precheck == NULL) {
			schedule_time_enqueue(sc, project_id);
			continue;
		}
		check = schedule_check_find(sc, project_id);
		if (check == NULL) {
			check = xcalloc(1, sizeof *check);
			check->owner = sc;
			check->project_id = project_id;
			check->project = xstrdup(sc->projects[i]);
			evtimer_set(&check->timer, schedule_check_timeout, check);
			LIST_INSERT_HEAD(&sc->checks, check, entry);
		}
		if (check->job != NULL)
			continue;
		p = todo_find_project(project_id);
		s = todo_project_session(project_id);
		if (p == NULL || p->dir == NULL || s == NULL) {
			schedule_check_record(check, CHECK_NO_CWD, 0);
			continue;
		}
		check->job = job_run(sc->precheck, 0, NULL, NULL, s, p->dir,
		    NULL, schedule_check_done, NULL, check,
		    JOB_NOWAIT|JOB_PGROUP|JOB_REQUIRE_CWD|JOB_DEVNULL,
		    -1, -1);
		if (check->job == NULL) {
			schedule_check_record(check, CHECK_START_ERROR, 0);
			continue;
		}
		evtimer_add(&check->timer, &tv);
		todo_redraw_clients();
	}
}

static struct schedule_card *
schedule_find_card(int64_t project_id, enum schedule_card_kind kind,
    int64_t number, int create)
{
	struct schedule_card	*sc;

	TAILQ_FOREACH(sc, &schedule_cards, entry) {
		if (sc->project_id == project_id && sc->kind == kind &&
		    sc->number == number)
			return (sc);
	}
	if (!create)
		return (NULL);
	sc = xcalloc(1, sizeof *sc);
	sc->failure = MSG_COUNT;
	sc->project_id = project_id;
	sc->kind = kind;
	sc->number = number;
	TAILQ_INSERT_TAIL(&schedule_cards, sc, entry);
	return (sc);
}

static int
schedule_when_matches(struct schedule *sc, int author_trusted,
    char **assignees, u_int nassignees, char **labels, u_int nlabels,
    const char *login, int is_todo)
{
	const char	*identity;
	u_int		 i, j;
	int		 found;

	if (sc->when_author_trusted && !is_todo && !author_trusted)
		return (0);
	if (sc->when_assignee_me) {
		identity = login;
		if (identity == NULL || *identity == '\0')
			return (0);
		found = 0;
		for (i = 0; i < nassignees; i++) {
			if (strcmp(assignees[i], identity) == 0)
				found = 1;
		}
		if (!found)
			return (0);
	}
	for (i = 0; i < sc->nlabels; i++) {
		found = 0;
		for (j = 0; j < nlabels; j++) {
			if (strcmp(labels[j], sc->labels[i]) == 0)
				found = 1;
		}
		if (!found)
			return (0);
	}
	return (1);
}

static int
schedule_has_project(struct schedule *sc, int64_t project_id)
{
	u_int	i;

	for (i = 0; i < sc->nprojects; i++) {
		if (todo_project_is_named(project_id, sc->projects[i]))
			return (1);
	}
	return (0);
}

static void
schedule_refresh(int64_t project_id)
{
	github_cards_resort(project_id);
	todo_cards_changed(project_id, 0);
}

static void
schedule_clear_failure(struct schedule_card *sc)
{
	sc->failure = MSG_COUNT;
}

static void
schedule_clear_auto(struct schedule_card *sc, int with_run_state)
{
	free(sc->auto_state);
	sc->auto_state = NULL;
	if (!with_run_state)
		return;
	free(sc->run_state);
	sc->run_state = NULL;
}

static void
schedule_set_auto(struct schedule_card *sc, const char *state,
    const char *run_state)
{
	schedule_clear_auto(sc, 1);
	sc->auto_state = xstrdup(state);
	if (run_state != NULL)
		sc->run_state = xstrdup(run_state);
}

static struct schedule_fix_count *
schedule_find_fix_count(int64_t project_id, int64_t number, int create)
{
	struct schedule_fix_count	*fc;

	TAILQ_FOREACH(fc, &schedule_fix_counts, entry) {
		if (fc->project_id == project_id && fc->number == number)
			return (fc);
	}
	if (!create)
		return (NULL);
	fc = xcalloc(1, sizeof *fc);
	fc->project_id = project_id;
	fc->number = number;
	TAILQ_INSERT_TAIL(&schedule_fix_counts, fc, entry);
	return (fc);
}

static char *
schedule_card_prompt(enum schedule_card_kind kind, int64_t number,
    const char *title, const char *prompt)
{
	char	*out;

	if (title == NULL)
		title = "";
	if (kind == SCHEDULE_CARD_TODO)
		xasprintf(&out, tr(MSG_SCHEDULE_PROMPT_TODO), title, prompt);
	else if (kind == SCHEDULE_CARD_ISSUE) {
		xasprintf(&out, tr(MSG_SCHEDULE_PROMPT_ISSUE),
		    (long long)number, title, prompt);
	} else {
		xasprintf(&out, tr(MSG_SCHEDULE_PROMPT_PR),
		    (long long)number, title, prompt);
	}
	return (out);
}

static int
schedule_run_card(int64_t project_id, enum schedule_card_kind kind,
    int64_t number, const char *title, const char *prompt,
    enum todo_agent agent, const char *model, const char *effort,
    enum schedule_mark mark, const char *run_state, int hook,
    const char *name)
{
	struct schedule_card	*sc;
	struct schedule_fix_count *fc;
	struct schedule_run	*run;
	char			*text;
	u_int			 window_id;

	if (kind == SCHEDULE_CARD_TODO && title == NULL)
		title = todo_todo_title(project_id, number);
	if (kind == SCHEDULE_CARD_TODO)
		title = todo_display_title(title);
	text = schedule_card_prompt(kind, number, title, prompt);
	sc = schedule_find_card(project_id, kind, number, 1);
	if (mark == SCHEDULE_MARK_FIXING && kind == SCHEDULE_CARD_PR) {
		fc = schedule_find_fix_count(project_id, number, 1);
		if (fc->count >= (u_int)schedule_max_fix_runs) {
			free(text);
			schedule_set_auto(sc, "decision", run_state);
			schedule_refresh(project_id);
			return (0);
		}
	}
	schedule_clear_failure(sc);
	if (mark != SCHEDULE_MARK_NONE)
		schedule_set_auto(sc, schedule_mark_name(mark), run_state);
	if (!todo_schedule_run(project_id, (int)kind, number, text, agent,
	    model, effort, hook, name, &window_id)) {
		free(text);
		if (mark != SCHEDULE_MARK_NONE)
			schedule_clear_auto(sc, 1);
		return (0);
	}
	free(text);
	if (mark == SCHEDULE_MARK_NONE)
		return (1);
	run = xcalloc(1, sizeof *run);
	run->window_id = window_id;
	run->project_id = project_id;
	run->kind = kind;
	run->number = number;
	run->mark = mark;
	if (run_state != NULL)
		run->state = xstrdup(run_state);
	TAILQ_INSERT_TAIL(&schedule_runs, run, entry);
	if (mark == SCHEDULE_MARK_FIXING && kind == SCHEDULE_CARD_PR) {
		fc = schedule_find_fix_count(project_id, number, 1);
		fc->count++;
	}
	return (1);
}

static void
schedule_record_failure(struct schedule_run *run)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(run->project_id, run->kind, run->number, 1);
	schedule_clear_auto(sc, 0);
	schedule_clear_failure(sc);
	if (run->mark == SCHEDULE_MARK_REVIEWING)
		sc->failure = MSG_SCHEDULE_FAILED_REVIEW;
	else if (run->mark == SCHEDULE_MARK_FIXING)
		sc->failure = MSG_SCHEDULE_FAILED_FIX;
	else if (run->mark == SCHEDULE_MARK_IMPLEMENTING)
		sc->failure = MSG_SCHEDULE_FAILED_IMPLEMENT;
	else
		return;
	schedule_refresh(run->project_id);
}

static int
schedule_state_same(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return (a == b);
	return (strcmp(a, b) == 0);
}

static void
schedule_window_unlinked(__unused const char *name,
    struct event_payload *ep, __unused void *data)
{
	struct schedule_run	*run, *run1;
	struct schedule_card	*sc;
	struct github_card	 card;
	struct window		*w;
	struct winlink		*wl;
	int			 failed;

	if ((w = event_payload_get_window(ep, "window")) == NULL)
		return;
	/* Still linked elsewhere, as when the home stops showing it. */
	wl = TAILQ_FIRST(&w->winlinks);
	if (wl != NULL && TAILQ_NEXT(wl, wentry) != NULL)
		return;
	TAILQ_FOREACH_SAFE(run, &schedule_runs, entry, run1) {
		if (run->window_id != w->id)
			continue;
		failed = 0;
		if (!run->ai_seen &&
		    options_get_only(w->options, "@ai_state") == NULL)
			failed = 1;
		else if (run->kind != SCHEDULE_CARD_TODO &&
		    github_card_find(run->project_id,
		    run->kind == SCHEDULE_CARD_PR, run->number, &card)) {
			/* A run that ended without a verdict is a failure. */
			if (schedule_state_same(run->state, card.state)) {
				sc = schedule_find_card(run->project_id,
				    run->kind, run->number, 0);
				if (sc != NULL && sc->run_state != NULL)
					failed = 1;
			}
		}
		if (failed)
			schedule_record_failure(run);
		TAILQ_REMOVE(&schedule_runs, run, entry);
		free(run->state);
		free(run);
		return;
	}
}

static int
schedule_window_card(struct window *w, enum schedule_card_kind *kind,
    int64_t *number)
{
	const char	*value, *errstr;
	long long	 id;

	if (options_get_only(w->options, "@card_kind") == NULL ||
	    options_get_only(w->options, "@card_id") == NULL)
		return (0);
	value = options_get_string(w->options, "@card_kind");
	if (strcmp(value, "todo") == 0)
		*kind = SCHEDULE_CARD_TODO;
	else if (strcmp(value, "issue") == 0)
		*kind = SCHEDULE_CARD_ISSUE;
	else if (strcmp(value, "pr") == 0)
		*kind = SCHEDULE_CARD_PR;
	else
		return (0);
	value = options_get_string(w->options, "@card_id");
	id = strtonum(value, 0, LLONG_MAX, &errstr);
	if (errstr != NULL)
		return (0);
	*number = id;
	return (1);
}

static int
schedule_card_event(struct schedule *sc, const struct github_card *old,
    const struct github_card *card)
{
	const char	*old_state, *old_ci, *old_head;
	int64_t		 old_comments;

	old_state = old == NULL ? NULL : old->state;
	old_ci = old == NULL ? NULL : old->ci;
	old_head = old == NULL ? NULL : old->head;
	old_comments = old == NULL ? 0 : old->comments;
	switch (sc->github_event) {
	case SCHEDULE_GH_PR_REVIEW_WAITING:
		if (!card->is_pr || card->state == NULL ||
		    strcmp(card->state, "review_waiting") != 0)
			return (0);
		if (old_state == NULL ||
		    strcmp(old_state, "review_waiting") != 0)
			return (1);
		break;
	case SCHEDULE_GH_PR_FIX_WAITING:
		if (!card->is_pr || card->state == NULL ||
		    strcmp(card->state, "fix_waiting") != 0)
			return (0);
		if (old_state == NULL ||
		    strcmp(old_state, "fix_waiting") != 0)
			return (1);
		break;
	case SCHEDULE_GH_PR_CI_FAILED:
		if (!card->is_pr || card->ci == NULL ||
		    strcmp(card->ci, "failure") != 0)
			return (0);
		return (old_ci == NULL || strcmp(old_ci, "failure") != 0);
	case SCHEDULE_GH_ISSUE_OPENED:
		return (!card->is_pr && old == NULL);
	case SCHEDULE_GH_ISSUE_COMMENTED:
		return (!card->is_pr && old != NULL &&
		    card->comments > old_comments);
	default:
		return (0);
	}
	/* The same verdict on a new push waits for another review or fix. */
	if (old_head == NULL || card->head == NULL)
		return (old_head != card->head);
	return (strcmp(old_head, card->head) != 0);
}

static void
schedule_clear_changed(int64_t project_id, const struct github_card *card)
{
	struct schedule_card	*sc;
	enum schedule_card_kind kind;

	kind = card->is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE;
	sc = schedule_find_card(project_id, kind, card->number, 0);
	if (sc == NULL || sc->run_state == NULL)
		return;
	if (card->state != NULL && strcmp(sc->run_state, card->state) == 0)
		return;
	schedule_clear_auto(sc, 1);
	schedule_clear_failure(sc);
}

void
schedule_cards_changed(int64_t project_id, const char *login,
    const struct github_card *cards, u_int ncards, int loaded)
{
	struct github_card	 old;
	const struct github_card *oldp;
	struct schedule		*sc;
	const char		*identity;
	u_int			 i, j;

	if (!loaded || !schedule_started)
		return;
	if (!github_cards_loaded(project_id))
		return;
	for (i = 0; i < ncards; i++)
		schedule_clear_changed(project_id, &cards[i]);
	for (i = 0; i < ncards; i++) {
		identity = login;
		if (identity == NULL || *identity == '\0')
			identity = github_login(project_id);
		if ((identity == NULL || *identity == '\0') &&
		    !cards[i].is_pr)
			identity = cards[i].author;
		oldp = NULL;
		if (github_card_find(project_id, cards[i].is_pr,
		    cards[i].number, &old))
			oldp = &old;
		for (j = 0; j < schedule_count; j++) {
			sc = &schedules[j];
			if (sc->trigger != SCHEDULE_GITHUB)
				continue;
			if (!schedule_has_project(sc, project_id)) {
				continue;
			}
			if (!schedule_card_event(sc, oldp, &cards[i]))
				continue;
			if (!schedule_when_matches(sc, cards[i].author_trusted,
			    cards[i].assignees, cards[i].nassignees,
			    cards[i].labels, cards[i].nlabels, identity, 0))
				continue;
			schedule_run_card(project_id,
			    cards[i].is_pr ? SCHEDULE_CARD_PR :
			    SCHEDULE_CARD_ISSUE, cards[i].number,
			    cards[i].title, sc->prompt, sc->agent, sc->model,
			    sc->effort, sc->mark, cards[i].state, 0,
			    sc->name);
		}
	}
}

void
schedule_todos_changed(int64_t project_id)
{
	struct schedule_pending	*p, *p1;
	int64_t			*used = NULL, id, after;
	u_int			 nused = 0, i;
	int			 skip;

	TAILQ_FOREACH_SAFE(p, &schedule_pending, entry, p1) {
		if (p->project_id != project_id)
			continue;
		after = p->after;
		for (;;) {
			id = todo_todo_find(project_id, p->title, after);
			if (id == 0)
				break;
			skip = 0;
			for (i = 0; i < nused; i++) {
				if (used[i] == id)
					skip = 1;
			}
			if (!skip)
				break;
			after = id + 1;
		}
		if (id == 0)
			continue;
		used = xreallocarray(used, nused + 1, sizeof *used);
		used[nused++] = id;
		schedule_run_card(project_id, SCHEDULE_CARD_TODO, id,
		    p->title, p->prompt, p->agent, p->model, p->effort, p->mark,
		    NULL, 0, p->title);
		TAILQ_REMOVE(&schedule_pending, p, entry);
		free(p->title);
		free(p->prompt);
		free(p->model);
		free(p->effort);
		free(p);
	}
	free(used);
}

void
schedule_ai_state_changed(struct session *s, struct window *w,
    const char *state)
{
	struct schedule_run	*run;
	struct github_card	 card;
	const struct github_card *cardp;
	struct schedule		*sc;
	enum schedule_card_kind kind;
	int64_t			 project_id, number;
	const char		*login;
	u_int			 i;
	int			 hook_waiting, missing;

	if (s == NULL || w == NULL)
		return;
	TAILQ_FOREACH(run, &schedule_runs, entry) {
		if (run->window_id == w->id && state != NULL)
			run->ai_seen = 1;
	}
	if (options_get_only(w->options, "@schedule_run") != NULL &&
	    strcmp(options_get_string(w->options, "@schedule_run"), "1") == 0)
		return;
	if (state == NULL || !schedule_started)
		return;
	if (strcmp(state, "replied") == 0)
		hook_waiting = 0;
	else if (strcmp(state, "waiting") == 0)
		hook_waiting = 1;
	else
		return;
	if (!todo_project_id(s, &project_id))
		return;
	if (!schedule_window_card(w, &kind, &number))
		return;
	login = github_login(project_id);
	cardp = NULL;
	if (kind != SCHEDULE_CARD_TODO &&
	    github_card_find(project_id, kind == SCHEDULE_CARD_PR, number,
	    &card))
		cardp = &card;
	for (i = 0; i < schedule_count; i++) {
		sc = &schedules[i];
		if (sc->trigger != SCHEDULE_HOOK ||
		    sc->hook_waiting != hook_waiting)
			continue;
		if (!schedule_has_project(sc, project_id))
			continue;
		missing = (sc->when_author_trusted || sc->when_assignee_me ||
		    sc->nlabels != 0);
		if (cardp == NULL) {
			if (kind != SCHEDULE_CARD_TODO && missing)
				continue;
			if (!schedule_when_matches(sc, 0, NULL, 0, NULL, 0,
			    login, kind == SCHEDULE_CARD_TODO))
				continue;
		} else if (!schedule_when_matches(sc,
		    cardp->author_trusted, cardp->assignees,
		    cardp->nassignees, cardp->labels, cardp->nlabels,
		    login, 0))
			continue;
		schedule_run_card(project_id, kind, number,
		    cardp == NULL ? NULL : cardp->title, sc->prompt,
		    sc->agent, sc->model, sc->effort, sc->mark,
		    cardp == NULL ? NULL : cardp->state, 1, sc->name);
	}
}

static const char *
schedule_state(int64_t project_id, enum schedule_card_kind kind,
    int64_t number, int failure)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(project_id, kind, number, 0);
	if (sc == NULL)
		return (NULL);
	if (failure)
		return (sc->failure == MSG_COUNT ? NULL : tr(sc->failure));
	return (sc->auto_state);
}

const char *
schedule_card_state(int64_t project_id, int is_pr, int64_t number)
{
	return (schedule_state(project_id,
	    is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE, number, 0));
}

const char *
schedule_card_failure(int64_t project_id, int is_pr, int64_t number)
{
	return (schedule_state(project_id,
	    is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE, number, 1));
}

const char *
schedule_todo_state(int64_t project_id, int64_t number)
{
	return (schedule_state(project_id, SCHEDULE_CARD_TODO, number, 0));
}

const char *
schedule_todo_failure(int64_t project_id, int64_t number)
{
	return (schedule_state(project_id, SCHEDULE_CARD_TODO, number, 1));
}

static int
schedule_same_config(const struct schedule *a, const struct schedule *b)
{
	return (strcmp(a->name, b->name) == 0 &&
	    ((a->precheck == NULL && b->precheck == NULL) ||
	    (a->precheck != NULL && b->precheck != NULL &&
	    strcmp(a->precheck, b->precheck) == 0)) &&
	    a->precheck_timeout == b->precheck_timeout &&
	    a->trigger == b->trigger && a->interval == b->interval &&
	    a->hour == b->hour && a->minute == b->minute &&
	    a->weekday == b->weekday && a->monthday == b->monthday &&
	    strcmp(a->prompt, b->prompt) == 0 && a->agent == b->agent &&
	    ((a->model == NULL && b->model == NULL) ||
	    (a->model != NULL && b->model != NULL &&
	    strcmp(a->model, b->model) == 0)) &&
	    ((a->effort == NULL && b->effort == NULL) ||
	    (a->effort != NULL && b->effort != NULL &&
	    strcmp(a->effort, b->effort) == 0)) && a->mark == b->mark);
}

/* Read schedules.json again, as after saving a schedule. */
static void
schedule_reload(void)
{
	struct schedule		*old = schedules, *sc;
	struct schedule_check	*check, *next;
	u_int			 count = schedule_count, i, j;
	int			*matched = NULL;

	if (!schedule_started)
		return;
	schedules = NULL;
	schedule_count = 0;
	schedule_load();
	if (schedule_count != 0)
		matched = xcalloc(schedule_count, sizeof *matched);
	for (i = 0; i < count; i++) {
		for (j = 0; j < schedule_count; j++) {
			sc = &schedules[j];
			if (matched[j] || !schedule_same_config(&old[i], sc))
				continue;
			matched[j] = 1;
			for (check = LIST_FIRST(&old[i].checks); check != NULL;
			    check = next) {
				next = LIST_NEXT(check, entry);
				if (!schedule_has_project(sc, check->project_id))
					continue;
				LIST_REMOVE(check, entry);
				check->owner = sc;
				LIST_INSERT_HEAD(&sc->checks, check, entry);
			}
			break;
		}
		schedule_free(&old[i]);
	}
	free(matched);
	free(old);
	todo_redraw_clients();
	for (i = 0; i < schedule_count; i++) {
		if (!schedule_is_time(&schedules[i]))
			continue;
		evtimer_set(&schedules[i].timer, schedule_timer_callback,
		    &schedules[i]);
		schedule_set_timer(&schedules[i]);
	}
}

/*
 * At startup and reload-settings, also read the agents' model lists again.
 * Saving a schedule does not: pi and agy take seconds to list theirs.
 */
void
schedule_reload_settings(void)
{
	if (!schedule_started)
		return;
	schedule_reload();
	schedule_codex_models_load();
	schedule_pi_models_start();
	schedule_agy_models_start();
}

static const char *schedule_weekday_names[] = {
	"sun", "mon", "tue", "wed", "thu", "fri", "sat"
};

static const char *schedule_github_names[] = {
	"pr_review_waiting",
	"pr_fix_waiting",
	"pr_ci_failed",
	"issue_opened",
	"issue_commented"
};

/* The i-th schedule for the settings screen, with its trigger as short text. */
int
schedule_get(u_int i, const char **name, char **trigger)
{
	struct schedule	*sc;

	if (i >= schedule_count)
		return (-1);
	sc = &schedules[i];
	*name = sc->name;
	switch (sc->trigger) {
	case SCHEDULE_EVERY:
		if (sc->interval % 3600 == 0)
			xasprintf(trigger, tr(MSG_SCHEDULE_EVERY_HOURS),
			    sc->interval / 3600);
		else if (sc->interval % 60 == 0)
			xasprintf(trigger, tr(MSG_SCHEDULE_EVERY_MINUTES),
			    sc->interval / 60);
		else
			xasprintf(trigger, tr(MSG_SCHEDULE_EVERY_SECONDS),
			    sc->interval);
		break;
	case SCHEDULE_DAILY:
		xasprintf(trigger, tr(MSG_SCHEDULE_DAILY), sc->hour,
		    sc->minute);
		break;
	case SCHEDULE_WEEKLY:
		xasprintf(trigger, tr(MSG_SCHEDULE_WEEKLY),
		    schedule_weekday_names[sc->weekday], sc->hour, sc->minute);
		break;
	case SCHEDULE_MONTHLY:
		xasprintf(trigger, tr(MSG_SCHEDULE_MONTHLY), sc->monthday,
		    sc->hour, sc->minute);
		break;
	case SCHEDULE_GITHUB:
		xasprintf(trigger, "GitHub %s",
		    schedule_github_names[sc->github_event]);
		break;
	case SCHEDULE_HOOK:
		xasprintf(trigger, tr(MSG_SCHEDULE_HOOK),
		    sc->hook_waiting ? "waiting" : "replied");
		break;
	}
	return (0);
}

/* The i-th schedule's projects joined with ", "; NULL when it has none. */
char *
schedule_project_names(u_int i)
{
	struct schedule	*sc;
	char		*out = NULL, *next;
	u_int		 j;

	if (i >= schedule_count)
		return (NULL);
	sc = &schedules[i];
	for (j = 0; j < sc->nprojects; j++) {
		xasprintf(&next, "%s%s%s", out == NULL ? "" : out,
		    out == NULL ? "" : ", ", sc->projects[j]);
		free(out);
		out = next;
	}
	return (out);
}

/* Write what the screen changed (projects, agent, model, effort), keeping
 * the rest. */
static void
schedule_save_callback(__unused int fd, __unused short events,
    __unused void *data)
{
	struct json_node	*root, *array, *node, *old, *projects;
	const char		*value;
	char			*path, *input, *output, *cause = NULL;
	char			*name, *message;
	u_int			 index, i, j;
	int			 mismatch = 0, changed = 0;

	if ((path = schedule_path()) == NULL)
		return;
	input = todo_read_file(path);
	if (input == NULL) {
		if (access(path, F_OK) == 0)
			todo_settings_message("schedules.json is not readable");
		free(path);
		return;
	}
	root = json_parse_extended(input, &cause);
	free(input);
	if (root == NULL) {
		xasprintf(&message, "schedules.json is not valid JSON: %s",
		    cause == NULL ? "" : cause);
		todo_settings_message(message);
		free(message);
		free(cause);
		free(path);
		return;
	}
	free(cause);
	if (json_find_array(root, "schedules", &array, NULL) != 0) {
		json_destroy_node(root);
		free(path);
		return;
	}

	/*
	 * Save onto the schedule of the same name at the same place. If the
	 * file moved a schedule or left it out, write nothing and read the
	 * file again, so the wrong schedule is never turned on or off.
	 */
	for (i = 0; i < schedule_count && !mismatch; i++) {
		if (!schedules[i].save_projects && !schedules[i].save_agent)
			continue;
		node = json_array_first(array);
		for (index = 0; node != NULL && index < schedules[i].index;
		    index++)
			node = json_array_next(node);
		if (node == NULL ||
		    json_find_string(node, "name", &value, NULL) != 0)
			mismatch = 1;
		else {
			name = json_decode_string(value);
			if (strcmp(name, schedules[i].name) != 0)
				mismatch = 1;
			free(name);
		}
		if (!mismatch) {
			if (schedules[i].save_projects) {
				if ((old = json_find(node, "projects")) != NULL)
					json_remove(old);
				projects = json_add_array(node, "projects");
				for (j = 0; j < schedules[i].nprojects; j++) {
					json_add_string(projects, NULL,
					    schedules[i].projects[j]);
				}
			}
			if (schedules[i].save_agent) {
				json_set_string(node, "agent",
				    todo_agent_names[schedules[i].agent]);
				if (schedules[i].model == NULL) {
					if ((old = json_find(node, "model")) != NULL)
						json_remove(old);
				} else {
					json_set_string(node, "model",
					    schedules[i].model);
				}
				if (schedules[i].effort == NULL) {
					if ((old = json_find(node, "effort")) != NULL)
						json_remove(old);
				} else {
					json_set_string(node, "effort",
					    schedules[i].effort);
				}
			}
			changed = 1;
		}
	}
	if (mismatch) {
		json_destroy_node(root);
		free(path);
		todo_settings_message("schedules.json changed; not saved");
		schedule_reload();
		return;
	}
	if (changed) {
		output = json_to_string_pretty(root);
		if (todo_write_file(path, output) != 0) {
			todo_settings_message(
			    "schedules.json could not be written");
		}
		free(output);
	}
	for (i = 0; i < schedule_count; i++) {
		schedules[i].save_projects = 0;
		schedules[i].save_agent = 0;
	}
	json_destroy_node(root);
	free(path);
}

int
schedule_lists_project(u_int i, int64_t project_id)
{
	if (i >= schedule_count)
		return (0);
	return (schedule_has_project(&schedules[i], project_id));
}

/* Add or remove the project called name at once; the file follows. */
void
schedule_toggle_project(u_int i, const char *name)
{
	struct schedule_check *check;
	struct schedule	*sc;
	struct timeval	 tv = { 0 };
	u_int		 j;
	int		 found = 0;

	if (i >= schedule_count)
		return;
	sc = &schedules[i];
	j = 0;
	while (j < sc->nprojects) {
		if (strcmp(sc->projects[j], name) == 0) {
			free(sc->projects[j]);
			memmove(&sc->projects[j], &sc->projects[j + 1],
			    (sc->nprojects - j - 1) * sizeof *sc->projects);
			sc->nprojects--;
			found = 1;
		} else
			j++;
	}
	if (!found) {
		sc->projects = xreallocarray(sc->projects, sc->nprojects + 1,
		    sizeof *sc->projects);
		sc->projects[sc->nprojects++] = xstrdup(name);
	} else if (sc->precheck != NULL) {
		LIST_FOREACH(check, &sc->checks, entry) {
			if (strcmp(check->project, name) == 0) {
				schedule_check_free(check, "disabled");
				break;
			}
		}
		todo_redraw_clients();
	}
	sc->save_projects = 1;
	if (!evtimer_pending(&schedule_save_timer, NULL))
		evtimer_add(&schedule_save_timer, &tv);
}

/* The i-th schedule's agent and model, for the settings screen. */
enum todo_agent
schedule_agent(u_int i)
{
	if (i >= schedule_count)
		return (TODO_AGENT_CLAUDE);
	return (schedules[i].agent);
}

const char *
schedule_model(u_int i)
{
	if (i >= schedule_count)
		return (NULL);
	return (schedules[i].model);
}

const char *
schedule_effort(u_int i)
{
	if (i >= schedule_count)
		return (NULL);
	return (schedules[i].effort);
}

/* Change the i-th schedule's agent at once; the file follows. */
void
schedule_set_agent(u_int i, enum todo_agent agent)
{
	struct schedule	*sc;
	struct timeval	 tv = { 0 };
	u_int		 j;

	if (i >= schedule_count)
		return;
	for (j = 0; j < SCHEDULE_AGENT_COUNT; j++) {
		if (schedule_agents[j] == agent)
			break;
	}
	if (j == SCHEDULE_AGENT_COUNT)
		return;
	sc = &schedules[i];
	if (sc->agent == agent)
		return;
	sc->agent = agent;
	free(sc->model);
	sc->model = NULL;
	free(sc->effort);
	sc->effort = NULL;
	sc->save_agent = 1;
	if (!evtimer_pending(&schedule_save_timer, NULL))
		evtimer_add(&schedule_save_timer, &tv);
}

/* Change the i-th schedule's model at once; NULL is the agent's default.
 * An effort the new model does not take is dropped, as the effort row would
 * not offer it. */
void
schedule_set_model(u_int i, const char *model)
{
	struct schedule	*sc;
	struct timeval	 tv = { 0 };
	const char	**levels;
	u_int		 j, n;

	if (i >= schedule_count)
		return;
	sc = &schedules[i];
	free(sc->model);
	if (model != NULL && *model != '\0')
		sc->model = xstrdup(model);
	else
		sc->model = NULL;
	if (sc->effort != NULL) {
		n = todo_agent_efforts(sc->agent, sc->model, &levels);
		for (j = 0; j < n; j++) {
			if (strcmp(levels[j], sc->effort) == 0)
				break;
		}
		if (j == n) {
			free(sc->effort);
			sc->effort = NULL;
		}
	}
	sc->save_agent = 1;
	if (!evtimer_pending(&schedule_save_timer, NULL))
		evtimer_add(&schedule_save_timer, &tv);
}

/* Change the i-th schedule's effort at once; NULL lets the agent choose. */
void
schedule_set_effort(u_int i, const char *effort)
{
	struct schedule	*sc;
	struct timeval	 tv = { 0 };

	if (i >= schedule_count)
		return;
	sc = &schedules[i];
	free(sc->effort);
	if (effort != NULL && *effort != '\0')
		sc->effort = xstrdup(effort);
	else
		sc->effort = NULL;
	sc->save_agent = 1;
	if (!evtimer_pending(&schedule_save_timer, NULL))
		evtimer_add(&schedule_save_timer, &tv);
}

/* The models pi listed at startup; NULL until then. */
u_int
schedule_pi_models(const struct todo_model **listp)
{
	*listp = schedule_pi_model_list;
	return (schedule_pi_model_count);
}

/* The models Codex listed when the schedules were loaded; NULL until then. */
u_int
schedule_codex_models(const struct todo_model **listp)
{
	*listp = schedule_codex_model_list;
	return (schedule_codex_model_count);
}

/* The models agy listed when the schedules were loaded; NULL until then. */
u_int
schedule_agy_models(const struct todo_model **listp)
{
	*listp = schedule_agy_model_list;
	return (schedule_agy_model_count);
}

/* The effort levels Codex lists for a model; NULL until the cache is read. */
u_int
schedule_codex_efforts(const char *model, const char ***listp)
{
	u_int	i, j, n = 0;

	if (model != NULL) {
		for (i = 0; i < schedule_codex_model_count; i++) {
			if (strcmp(schedule_codex_model_list[i].id, model) == 0) {
				*listp = (const char **)
				    schedule_codex_model_levels[i];
				return (schedule_codex_model_nlevels[i]);
			}
		}
		*listp = NULL;
		return (0);
	}
	free((void *)schedule_codex_effort_union);
	schedule_codex_effort_union = NULL;
	for (i = 0; i < schedule_codex_model_count; i++) {
		for (j = 0; j < schedule_codex_model_nlevels[i]; j++) {
			if (schedule_effort_seen(schedule_codex_effort_union,
			    n, schedule_codex_model_levels[i][j]))
				continue;
			schedule_codex_effort_union = xreallocarray(
			    (char **)schedule_codex_effort_union, n + 1,
			    sizeof *schedule_codex_effort_union);
			schedule_codex_effort_union[n++] =
			    schedule_codex_model_levels[i][j];
		}
	}
	*listp = schedule_codex_effort_union;
	return (n);
}

/* The i-th schedule's JSON, for editing; NULL when there is no such one. */
char *
schedule_get_json(u_int i)
{
	struct json_node	*root, *array, *node;
	char			*output;
	u_int			 index;

	if (i >= schedule_count)
		return (NULL);
	if ((root = schedule_parse_file()) == NULL)
		return (NULL);
	if (json_find_array(root, "schedules", &array, NULL) != 0) {
		json_destroy_node(root);
		return (NULL);
	}
	node = json_array_first(array);
	for (index = 0; node != NULL && index < schedules[i].index;
	    index++)
		node = json_array_next(node);
	if (node == NULL)
		output = NULL;
	else
		output = json_to_string_pretty(node);
	json_destroy_node(root);
	return (output);
}

/* Parse schedules.json for the settings screen; NULL after a message. */
static struct json_node *
schedule_edit_root(char **error)
{
	struct json_node	*root;
	char			*input, *cause = NULL;

	input = schedule_read();
	if (input == NULL) {
		*error = xstrdup("schedules.json is not readable");
		return (NULL);
	}
	root = json_parse_extended(input, &cause);
	free(input);
	if (root == NULL) {
		xasprintf(error, "schedules.json is not valid JSON: %s",
		    cause == NULL ? "" : cause);
		free(cause);
	}
	return (root);
}

/* Write an edited schedules.json; -1 after a message. */
static int
schedule_edit_save(struct json_node *root, char **error)
{
	char	*path, *output;

	if ((path = schedule_path()) == NULL) {
		*error = xstrdup("no home directory");
		return (-1);
	}
	output = json_to_string_pretty(root);
	schedule_make_dir();
	if (todo_write_file(path, output) != 0)
		xasprintf(error, "schedules.json could not be written: %s",
		    path);
	free(output);
	free(path);
	return (*error == NULL ? 0 : -1);
}

/*
 * Replace the i-th schedule with JSON edited in $EDITOR, checking the
 * schedule of the same name is still in the same place, as the screen's own
 * saving does. Returns -1 with the reason in error.
 */
int
schedule_set_json(u_int i, const char *json, char **error)
{
	struct json_node	*root, *array, *node, *new;
	const char		*value;
	char			*name, *cause = NULL;
	u_int			 index;

	*error = NULL;
	if (i >= schedule_count) {
		*error = xstrdup("no such schedule");
		return (-1);
	}
	new = json_parse_extended(json, &cause);
	if (new == NULL) {
		xasprintf(error, "the edited schedule is not valid JSON: %s",
		    cause == NULL ? "" : cause);
		free(cause);
		return (-1);
	}
	if (schedule_check_json(new, "edited", error) != 0) {
		json_destroy_node(new);
		return (-1);
	}
	if ((root = schedule_edit_root(error)) == NULL) {
		json_destroy_node(new);
		return (-1);
	}
	if (json_find_array(root, "schedules", &array, NULL) != 0) {
		*error = xstrdup("schedules.json has no schedules");
		goto fail;
	}
	node = json_array_first(array);
	for (index = 0; node != NULL && index < schedules[i].index;
	    index++)
		node = json_array_next(node);
	if (node == NULL ||
	    json_find_string(node, "name", &value, NULL) != 0) {
		*error = xstrdup("schedules.json changed; not saved");
		schedule_reload();
		goto fail;
	}
	name = json_decode_string(value);
	if (strcmp(name, schedules[i].name) != 0) {
		free(name);
		*error = xstrdup("schedules.json changed; not saved");
		schedule_reload();
		goto fail;
	}
	free(name);
	json_array_set(array, schedules[i].index, new);
	new = NULL;
	if (schedule_edit_save(root, error) != 0)
		goto fail;
	json_destroy_node(root);
	schedule_reload();
	return (0);

fail:
	json_destroy_node(root);
	json_destroy_node(new);
	return (-1);
}

/* The i-th schedule's prompt, for showing and editing; NULL when none. */
char *
schedule_get_prompt(u_int i)
{
	if (i >= schedule_count || schedules[i].prompt == NULL)
		return (NULL);
	return (xstrdup(schedules[i].prompt));
}

/*
 * Replace the i-th schedule's prompt with plain text, keeping the rest of the
 * schedule and checking it as schedule_set_json does. Returns -1 with the
 * reason in error.
 */
int
schedule_set_prompt(u_int i, const char *prompt, char **error)
{
	struct json_node	*root;
	char			*json, *output, *cause = NULL;
	int				 ok;

	*error = NULL;
	if ((json = schedule_get_json(i)) == NULL) {
		*error = xstrdup("the schedule is not readable");
		return (-1);
	}
	root = json_parse_extended(json, &cause);
	free(json);
	if (root == NULL) {
		xasprintf(error, "the schedule is not valid JSON: %s",
		    cause == NULL ? "" : cause);
		free(cause);
		return (-1);
	}
	json_set_string(root, "prompt", prompt);
	output = json_to_string_pretty(root);
	json_destroy_node(root);
	ok = schedule_set_json(i, output, error);
	free(output);
	return (ok);
}

/* Add JSON edited in $EDITOR to the end of schedules.json. */
int
schedule_add_json(const char *json, char **error)
{
	struct json_node	*root, *array, *new;
	char			*cause = NULL;

	*error = NULL;
	new = json_parse_extended(json, &cause);
	if (new == NULL) {
		xasprintf(error, "the new schedule is not valid JSON: %s",
		    cause == NULL ? "" : cause);
		free(cause);
		return (-1);
	}
	if (schedule_check_json(new, "new", error) != 0) {
		json_destroy_node(new);
		return (-1);
	}
	if ((root = schedule_edit_root(error)) == NULL) {
		json_destroy_node(new);
		return (-1);
	}
	if (json_find_array(root, "schedules", &array, NULL) != 0) {
		*error = xstrdup("schedules.json has no schedules");
		goto fail;
	}
	json_array_add(array, new);
	new = NULL;
	if (schedule_edit_save(root, error) != 0)
		goto fail;
	json_destroy_node(root);
	schedule_reload();
	return (0);

fail:
	json_destroy_node(root);
	json_destroy_node(new);
	return (-1);
}

void
schedule_start(void)
{
	if (schedule_started)
		return;
	schedule_started = 1;
	evtimer_set(&schedule_save_timer, schedule_save_callback, NULL);
	schedule_unlinked_sink = events_add_sink("window-unlinked",
	    schedule_window_unlinked, NULL);
	schedule_reload_settings();
}

/*
 * At startup and reload-settings, ask pi and agy for their models in the
 * background: both take long enough that the server's event loop must not
 * wait for them. Without them the list stays empty and the settings screen
 * offers only the default and the value held.
 */
static void
schedule_pi_models_start(void)
{
	char	*argv[3];

	argv[0] = xstrdup("pi");
	argv[1] = xstrdup("--list-models");
	argv[2] = NULL;
	if (job_run(NULL, 2, argv, NULL, NULL, NULL, NULL,
	    schedule_pi_models_callback, NULL, NULL, JOB_NOWAIT, -1,
	    -1) == NULL)
		log_debug("could not start pi --list-models");
	free(argv[0]);
	free(argv[1]);
}

/* The first line is a heading; each row is a provider and a model. */
static void
schedule_pi_models_callback(struct job *job)
{
	struct evbuffer	*evb = job_get_event(job)->input;
	char		*output, *line, *next, *provider, *model, *end, *name;
	size_t		 len;
	int		 first = 1, status = job_get_status(job);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return;
	schedule_pi_models_free();
	len = EVBUFFER_LENGTH(evb);
	output = xmalloc(len + 1);
	if (len != 0)
		memcpy(output, EVBUFFER_DATA(evb), len);
	output[len] = '\0';
	for (next = output; next != NULL; ) {
		line = strsep(&next, "\n");
		if (first) {
			first = 0;
			continue;
		}
		provider = line + strspn(line, " \t");
		end = provider + strcspn(provider, " \t");
		if (*end != '\0')
			*end++ = '\0';
		model = end + strspn(end, " \t");
		end = model + strcspn(model, " \t");
		*end = '\0';
		if (*provider == '\0' || *model == '\0')
			continue;
		xasprintf(&name, "%s/%s", provider, model);
		schedule_pi_model_list = xreallocarray(
		    schedule_pi_model_list, schedule_pi_model_count + 1,
		    sizeof *schedule_pi_model_list);
		schedule_pi_model_list[schedule_pi_model_count].id = name;
		schedule_pi_model_list[schedule_pi_model_count].name = name;
		schedule_pi_model_list[schedule_pi_model_count].description =
		    NULL;
		schedule_pi_model_count++;
	}
	free(output);
}

static void
schedule_pi_models_free(void)
{
	u_int	i;

	for (i = 0; i < schedule_pi_model_count; i++)
		free((void *)schedule_pi_model_list[i].id);
	free(schedule_pi_model_list);
	schedule_pi_model_list = NULL;
	schedule_pi_model_count = 0;
}

static void
schedule_agy_models_start(void)
{
	char	*argv[3];

	argv[0] = xstrdup("agy");
	argv[1] = xstrdup("models");
	argv[2] = NULL;
	if (job_run(NULL, 2, argv, NULL, NULL, NULL, NULL,
	    schedule_agy_models_callback, NULL, NULL, JOB_NOWAIT, -1,
	    -1) == NULL)
		log_debug("could not start agy models");
	free(argv[0]);
	free(argv[1]);
}

/* One model a line: its id, a tab, and the name agy shows. */
static void
schedule_agy_models_callback(struct job *job)
{
	struct evbuffer	*evb = job_get_event(job)->input;
	char		*output, *line, *next, *id, *name;
	size_t		 len;
	int		 status = job_get_status(job);

	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return;
	schedule_agy_models_free();
	len = EVBUFFER_LENGTH(evb);
	output = xmalloc(len + 1);
	if (len != 0)
		memcpy(output, EVBUFFER_DATA(evb), len);
	output[len] = '\0';
	for (next = output; next != NULL; ) {
		line = strsep(&next, "\n");
		id = line;
		name = strchr(line, '\t');
		if (name == NULL)
			continue;
		*name++ = '\0';
		if (*id == '\0' || *name == '\0')
			continue;
		schedule_agy_model_list = xreallocarray(
		    schedule_agy_model_list, schedule_agy_model_count + 1,
		    sizeof *schedule_agy_model_list);
		schedule_agy_model_list[schedule_agy_model_count].id =
		    xstrdup(id);
		schedule_agy_model_list[schedule_agy_model_count].name =
		    xstrdup(name);
		schedule_agy_model_list[schedule_agy_model_count].description =
		    NULL;
		schedule_agy_model_count++;
	}
	free(output);
}

static void
schedule_agy_models_free(void)
{
	u_int	i;

	for (i = 0; i < schedule_agy_model_count; i++) {
		free((void *)schedule_agy_model_list[i].id);
		free((void *)schedule_agy_model_list[i].name);
	}
	free(schedule_agy_model_list);
	schedule_agy_model_list = NULL;
	schedule_agy_model_count = 0;
}

static int
schedule_effort_seen(const char **list, u_int n, const char *effort)
{
	u_int	i;

	for (i = 0; i < n; i++) {
		if (strcmp(list[i], effort) == 0)
			return (1);
	}
	return (0);
}

/*
 * Read the models Codex lists in ~/.codex/models_cache.json: the slug its
 * display name and description show, and the efforts it takes. Codex writes
 * string arrays and nulls, so this is the extended parse.
 */
static void
schedule_codex_models_load(void)
{
	const char		*home = find_home();
	struct json_node	*root, *array, *member, *levels, *level;
	const char		*slug, *visibility, *effort;
	const char		*display, *description;
	char			*path, *input, *name, *desc, *decoded;
	u_int			 i, j;

	for (i = 0; i < schedule_codex_model_count; i++) {
		free((void *)schedule_codex_model_list[i].id);
		free((void *)schedule_codex_model_list[i].name);
		free((void *)schedule_codex_model_list[i].description);
		for (j = 0; j < schedule_codex_model_nlevels[i]; j++)
			free(schedule_codex_model_levels[i][j]);
		free(schedule_codex_model_levels[i]);
	}
	free(schedule_codex_model_list);
	free(schedule_codex_model_levels);
	free(schedule_codex_model_nlevels);
	schedule_codex_model_list = NULL;
	schedule_codex_model_levels = NULL;
	schedule_codex_model_nlevels = NULL;
	schedule_codex_model_count = 0;
	if (home == NULL)
		return;
	xasprintf(&path, "%s/.codex/models_cache.json", home);
	input = todo_read_file(path);
	free(path);
	if (input == NULL)
		return;
	root = json_parse_extended(input, NULL);
	free(input);
	if (root == NULL)
		return;
	if (json_find_array(root, "models", &array, NULL) == 0) {
		for (member = json_array_first(array); member != NULL;
		    member = json_array_next(member)) {
			if (json_find_string(member, "slug", &slug,
			    NULL) != 0)
				continue;
			if (json_find_string(member, "visibility", &visibility,
			    NULL) != 0)
				continue;
			if (strcmp(visibility, "list") != 0)
				continue;
			if (json_find_string(member, "display_name", &display,
			    NULL) == 0)
				name = json_decode_string(display);
			else
				name = json_decode_string(slug);
			if (json_find_string(member, "description", &description,
			    NULL) == 0)
				desc = json_decode_string(description);
			else
				desc = NULL;
			schedule_codex_model_list = xreallocarray(
			    schedule_codex_model_list,
			    schedule_codex_model_count + 1,
			    sizeof *schedule_codex_model_list);
			schedule_codex_model_levels = xreallocarray(
			    schedule_codex_model_levels,
			    schedule_codex_model_count + 1,
			    sizeof *schedule_codex_model_levels);
			schedule_codex_model_nlevels = xreallocarray(
			    schedule_codex_model_nlevels,
			    schedule_codex_model_count + 1,
			    sizeof *schedule_codex_model_nlevels);
			schedule_codex_model_list[schedule_codex_model_count].id =
			    json_decode_string(slug);
			schedule_codex_model_list[schedule_codex_model_count].name =
			    name;
			schedule_codex_model_list[schedule_codex_model_count]
			    .description = desc;
			schedule_codex_model_levels[schedule_codex_model_count] =
			    NULL;
			schedule_codex_model_nlevels[schedule_codex_model_count] =
			    0;
			if (json_find_array(member,
			    "supported_reasoning_levels", &levels, NULL) == 0) {
				for (level = json_array_first(levels);
				    level != NULL;
				    level = json_array_next(level)) {
					if (json_find_string(level, "effort",
					    &effort, NULL) != 0)
						continue;
					decoded = json_decode_string(effort);
					schedule_codex_model_levels[
					    schedule_codex_model_count] =
					    xreallocarray(schedule_codex_model_levels[
					    schedule_codex_model_count],
					    schedule_codex_model_nlevels[
					    schedule_codex_model_count] + 1,
					    sizeof **schedule_codex_model_levels);
					schedule_codex_model_levels[
					    schedule_codex_model_count][
					    schedule_codex_model_nlevels[
					    schedule_codex_model_count]++] = decoded;
				}
			}
			schedule_codex_model_count++;
		}
	}
	json_destroy_node(root);
}

static const char *schedule_api_triggers[] = {
	"every",
	"daily",
	"weekly",
	"monthly",
	"github",
	"hook"
};

/* The schedule called name in the parsed file, or NULL. */
static struct json_node *
schedule_api_find(struct json_node *root, const char *name)
{
	struct json_node	*array, *node;
	const char		*value;
	char			*decoded;
	int			 found;

	if (json_find_array(root, "schedules", &array, NULL) != 0)
		return (NULL);
	for (node = json_array_first(array); node != NULL;
	    node = json_array_next(node)) {
		if (json_find_string(node, "name", &value, NULL) != 0)
			continue;
		decoded = json_decode_string(value);
		found = (strcmp(decoded, name) == 0);
		free(decoded);
		if (found)
			return (node);
	}
	return (NULL);
}

/* The file and the schedule NAME; NULL after an error. */
static struct json_node *
schedule_api_load(struct cmdq_item *item, struct api_call *call,
    struct json_node **node)
{
	struct json_node	*root;
	const char		*name = api_get(call, "NAME");

	if ((root = schedule_parse_file()) == NULL) {
		api_error(item, call, "unexpected",
		    "schedules.json could not be read");
		return (NULL);
	}
	if (name != NULL && (*node = schedule_api_find(root, name)) == NULL) {
		api_error(item, call, "schedule_not_found", "no schedule: %s",
		    name);
		json_destroy_node(root);
		return (NULL);
	}
	return (root);
}

static void
schedule_api_set_string(struct json_node *node, const char *key,
    const char *value)
{
	struct json_node	*old;

	if ((old = json_find(node, key)) != NULL)
		json_remove(old);
	json_add_string(node, key, value);
}

static int
schedule_api_has_project(struct json_node *node, const char *project)
{
	struct json_node	*projects, *member;
	const char		*value;
	char			*decoded;
	int			 found = 0;

	if (json_find_array(node, "projects", &projects, NULL) != 0)
		return (0);
	for (member = json_array_first(projects); member != NULL;
	    member = json_array_next(member)) {
		if (json_get_string(member, &value) != 0)
			continue;
		decoded = json_decode_string(value);
		if (strcmp(decoded, project) == 0)
			found = 1;
		free(decoded);
	}
	return (found);
}

/* The schedule node's projects joined with ", "; NULL when it has none. */
static char *
schedule_api_projects(struct json_node *node)
{
	struct json_node	*projects, *member;
	const char		*value;
	char			*decoded, *out = NULL, *next;

	if (json_find_array(node, "projects", &projects, NULL) != 0)
		return (NULL);
	for (member = json_array_first(projects); member != NULL;
	    member = json_array_next(member)) {
		if (json_get_string(member, &value) != 0)
			continue;
		decoded = json_decode_string(value);
		xasprintf(&next, "%s%s%s", out == NULL ? "" : out,
		    out == NULL ? "" : ", ", decoded);
		free(decoded);
		free(out);
		out = next;
	}
	return (out);
}

/* One schedule per line, so a person can still edit the file by hand. */
static char *
schedule_api_format(struct json_node *root)
{
	struct json_node	*list, *member;
	struct evbuffer		*evb;
	int64_t			 max_fix_runs;
	char			*line, *out;
	const char		*sep = "";

	if ((evb = evbuffer_new()) == NULL)
		fatalx("out of memory");
	evbuffer_add_printf(evb, "{\n");
	if (json_find_number(root, "max_fix_runs", &max_fix_runs, NULL) == 0)
		evbuffer_add_printf(evb, "  \"max_fix_runs\": %lld,\n",
		    (long long)max_fix_runs);
	evbuffer_add_printf(evb, "  \"schedules\": [");
	if (json_find_array(root, "schedules", &list, NULL) == 0) {
		member = json_array_first(list);
		for (; member != NULL; member = json_array_next(member)) {
			line = json_to_string(member);
			evbuffer_add_printf(evb, "%s\n    %s", sep, line);
			free(line);
			sep = ",";
		}
	}
	evbuffer_add_printf(evb, "\n  ]\n}\n");
	out = xstrndup(EVBUFFER_DATA(evb), EVBUFFER_LENGTH(evb));
	evbuffer_free(evb);
	return (out);
}

/* Write the file through a temporary one and load the schedules again. */
static int
schedule_api_save(struct cmdq_item *item, struct api_call *call,
    struct json_node *root)
{
	char	*path, *tmp, *output;
	FILE	*f;
	int	 error = 0;

	if ((path = schedule_path()) == NULL) {
		api_error(item, call, "unexpected", "no home directory");
		return (-1);
	}
	schedule_make_dir();
	xasprintf(&tmp, "%s.tmp", path);
	output = schedule_api_format(root);
	if ((f = fopen(tmp, "wb")) == NULL)
		error = errno;
	else {
		if (fwrite(output, 1, strlen(output), f) != strlen(output))
			error = errno;
		if (fclose(f) != 0 && error == 0)
			error = errno;
		if (error == 0 && rename(tmp, path) != 0)
			error = errno;
	}
	if (error != 0)
		api_error(item, call, "unexpected", "%s: %s", path,
		    strerror(error));
	free(output);
	free(tmp);
	free(path);
	if (error != 0)
		return (-1);
	schedule_reload();
	return (0);
}

/*
 * Apply the trigger, --project, --name, --agent, --model, --effort and prompt
 * of a create or edit to a schedule. Returns -1 after an error.
 */
static int
schedule_api_apply(struct cmdq_item *item, struct api_call *call,
    struct json_node *root, struct json_node *node)
{
	struct json_node	*trigger, *projects, *old;
	struct schedule		 sc;
	const char		*value, *flag = NULL, *project, *name;
	const char		*agent, *model, *effort;
	char			 option[16];
	u_int			 i;
	int			 same_agent;

	for (i = 0; i < nitems(schedule_api_triggers); i++) {
		xsnprintf(option, sizeof option, "--%s",
		    schedule_api_triggers[i]);
		if (api_get(call, option) == NULL)
			continue;
		if (flag != NULL) {
			api_error(item, call, "invalid_argument",
			    "give one trigger, not %s and %s", flag, option);
			return (-1);
		}
		flag = api_get(call, option);
		if ((old = json_find(node, "trigger")) != NULL)
			json_remove(old);
		trigger = json_add_object(node, "trigger");
		json_add_string(trigger, schedule_api_triggers[i], flag);
		memset(&sc, 0, sizeof sc);
		if (schedule_parse_trigger(trigger, &sc) != 0) {
			api_error(item, call, "invalid_argument",
			    "bad %s: %s", option, flag);
			return (-1);
		}
		value = schedule_parse_precheck(node, &sc);
		schedule_free(&sc);
		if (value != NULL) {
			api_error(item, call, "invalid_argument", "%s", value);
			return (-1);
		}
		flag = schedule_api_triggers[i];
	}
	if ((value = api_get(call, "--project")) != NULL) {
		if (!todo_api_project_name(value, &project)) {
			api_error(item, call, "project_not_found",
			    "no project: %s", value);
			return (-1);
		}
		if ((old = json_find(node, "projects")) != NULL)
			json_remove(old);
		projects = json_add_array(node, "projects");
		json_add_string(projects, NULL, project);
	}
	agent = api_get(call, "--agent");
	model = api_get(call, "--model");
	effort = api_get(call, "--effort");
	if (agent != NULL) {
		for (i = 0; i < SCHEDULE_AGENT_COUNT; i++) {
			if (strcmp(agent,
			    todo_agent_names[schedule_agents[i]]) == 0)
				break;
		}
		if (i == SCHEDULE_AGENT_COUNT) {
			api_error(item, call, "invalid_argument",
			    "an agent a schedule can not use: %s", agent);
			return (-1);
		}
		same_agent = (json_find_string(node, "agent", &value,
		    NULL) == 0) ? strcmp(value, agent) == 0 :
		    strcmp("claude", agent) == 0;
		schedule_api_set_string(node, "agent", agent);
		if (!same_agent) {
			if (model == NULL &&
			    (old = json_find(node, "model")) != NULL)
				json_remove(old);
			if (effort == NULL &&
			    (old = json_find(node, "effort")) != NULL)
				json_remove(old);
		}
	}
	if (model != NULL) {
		if (*model == '\0') {
			if ((old = json_find(node, "model")) != NULL)
				json_remove(old);
		} else
			schedule_api_set_string(node, "model", model);
	}
	if (effort != NULL) {
		if (*effort == '\0') {
			if ((old = json_find(node, "effort")) != NULL)
				json_remove(old);
		} else
			schedule_api_set_string(node, "effort", effort);
	}
	if ((name = api_get(call, "--name")) != NULL ||
	    (name = api_get(call, "--rename")) != NULL) {
		if (*name == '\0') {
			api_error(item, call, "invalid_argument",
			    "the name is empty");
			return (-1);
		}
		old = schedule_api_find(root, name);
		if (old != NULL && old != node) {
			api_error(item, call, "invalid_argument",
			    "a schedule is already called %s", name);
			return (-1);
		}
		schedule_api_set_string(node, "name", name);
	}
	if (api_get(call, "--prompt-stdin") != NULL) {
		if (call->input == NULL || *call->input == '\0') {
			api_error(item, call, "missing_argument",
			    "no prompt on stdin");
			return (-1);
		}
		schedule_api_set_string(node, "prompt", call->input);
	}
	return (0);
}

static void
schedule_api_reply(struct api_call *call, struct json_node *node)
{
	char	*output = json_to_string(node);

	evbuffer_add(call->json, output, strlen(output));
	free(output);
}

void
schedule_api_list(struct cmdq_item *item, struct api_call *call)
{
	struct json_node	*root, *array, *node, *member;
	const char		*value, *project = NULL, *name;
	char			*decoded, *output, *projects_text;
	int			 comma = 0, found;

	value = api_get(call, "--project");
	if (value != NULL && !todo_api_project_name(value, &project)) {
		api_error(item, call, "project_not_found", "no project: %s",
		    value);
		return;
	}
	if ((root = schedule_api_load(item, call, NULL)) == NULL)
		return;
	evbuffer_add(call->json, "{\"items\":[", 10);
	if (json_find_array(root, "schedules", &array, NULL) != 0)
		array = NULL;
	for (node = array == NULL ? NULL : json_array_first(array);
	    node != NULL; node = json_array_next(node)) {
		if (json_find_string(node, "name", &name, NULL) != 0)
			continue;
		if (project != NULL) {
			found = 0;
			if (json_find_array(node, "projects", &member,
			    NULL) == 0)
				member = json_array_first(member);
			else
				member = NULL;
			for (; member != NULL && !found;
			    member = json_array_next(member)) {
				if (json_get_string(member, &value) != 0)
					continue;
				decoded = json_decode_string(value);
				found = (strcmp(decoded, project) == 0);
				free(decoded);
			}
			if (!found)
				continue;
		}
		if (comma++)
			evbuffer_add(call->json, ",", 1);
		output = json_to_string(node);
		evbuffer_add(call->json, output, strlen(output));
		free(output);
		projects_text = schedule_api_projects(node);
		decoded = json_decode_string(name);
		evbuffer_add_printf(call->text, "%s%s\t%s",
		    comma == 1 ? "" : "\n", projects_text == NULL ? "" :
		    projects_text, decoded);
		free(projects_text);
		free(decoded);
	}
	evbuffer_add(call->json, "],\"next_cursor\":null}", 21);
	json_destroy_node(root);
}

void
schedule_api_show(struct cmdq_item *item, struct api_call *call)
{
	struct json_node	*root, *node;

	if ((root = schedule_api_load(item, call, &node)) == NULL)
		return;
	schedule_api_reply(call, node);
	json_destroy_node(root);
}

void
schedule_api_create(struct cmdq_item *item, struct api_call *call)
{
	struct json_node	*root, *array, *node;
	u_int			 i;
	char			 option[16];

	for (i = 0; i < nitems(schedule_api_triggers); i++) {
		xsnprintf(option, sizeof option, "--%s",
		    schedule_api_triggers[i]);
		if (api_get(call, option) != NULL)
			break;
	}
	if (i == nitems(schedule_api_triggers)) {
		api_error(item, call, "missing_argument", "missing a trigger: "
		    "--every, --daily, --weekly, --monthly, --github or "
		    "--hook");
		return;
	}
	if ((root = schedule_api_load(item, call, NULL)) == NULL)
		return;
	if (json_find_array(root, "schedules", &array, NULL) != 0)
		array = json_add_array(root, "schedules");
	node = json_add_object(array, NULL);
	json_add_array(node, "projects");
	if (schedule_api_apply(item, call, root, node) == 0 &&
	    schedule_api_save(item, call, root) == 0)
		schedule_api_reply(call, node);
	json_destroy_node(root);
}

void
schedule_api_edit(struct cmdq_item *item, struct api_call *call)
{
	struct json_node	*root, *node;
	char			*error;

	if ((root = schedule_api_load(item, call, &node)) == NULL)
		return;
	if (schedule_api_apply(item, call, root, node) == 0) {
		if (schedule_check_json(node, "edited", &error) != 0) {
			api_error(item, call, "invalid_argument", "%s", error);
			free(error);
		} else if (schedule_api_save(item, call, root) == 0)
			schedule_api_reply(call, node);
	}
	json_destroy_node(root);
}

static void
schedule_api_turn(struct cmdq_item *item, struct api_call *call, int on)
{
	struct json_node	*root, *node, *projects, *member, *next;
	const char		*value, *project;
	char			*decoded;

	if ((root = schedule_api_load(item, call, &node)) == NULL)
		return;
	value = api_get(call, "--project");
	if (!todo_api_project_name(value, &project)) {
		api_error(item, call, "project_not_found", "no project: %s",
		    value);
		json_destroy_node(root);
		return;
	}
	if (on) {
		if (schedule_check_json(node, "selected", &decoded) != 0) {
			api_error(item, call, "invalid_argument", "%s", decoded);
			free(decoded);
			json_destroy_node(root);
			return;
		}
		if (json_find_array(node, "projects", &projects, NULL) != 0)
			projects = json_add_array(node, "projects");
		if (!schedule_api_has_project(node, project))
			json_add_string(projects, NULL, project);
	} else if (json_find_array(node, "projects", &projects, NULL) == 0) {
		for (member = json_array_first(projects); member != NULL;
		    member = next) {
			next = json_array_next(member);
			if (json_get_string(member, &value) != 0)
				continue;
			decoded = json_decode_string(value);
			if (strcmp(decoded, project) == 0)
				json_remove(member);
			free(decoded);
		}
	}
	if (schedule_api_save(item, call, root) == 0)
		schedule_api_reply(call, node);
	json_destroy_node(root);
}

void
schedule_api_enable(struct cmdq_item *item, struct api_call *call)
{
	schedule_api_turn(item, call, 1);
}

void
schedule_api_disable(struct cmdq_item *item, struct api_call *call)
{
	schedule_api_turn(item, call, 0);
}
