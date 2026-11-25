/*
 * Schedules from ~/.config/amux/schedules.json.
 */

#include <sys/types.h>
#include <sys/stat.h>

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
	SCHEDULE_GH_ISSUE_OPENED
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

struct schedule {
	char			*name;
	int			 enabled;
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
	struct event		 timer;
	int			 timer_added;
};

struct schedule_card_info {
	int		 is_pr;
	int64_t		 number;
	char		*state;
	char		*ci;
	char		*author;
	int		 author_trusted;
	char		**labels;
	u_int		 nlabels;
	char		**assignees;
	u_int		 nassignees;
};

struct schedule_project_cards {
	int64_t			 project_id;
	int			 have;
	char			*login;
	struct schedule_card_info *items;
	u_int			 nitems;

	TAILQ_ENTRY(schedule_project_cards) entry;
};
static TAILQ_HEAD(, schedule_project_cards) schedule_project_cards =
    TAILQ_HEAD_INITIALIZER(schedule_project_cards);

struct schedule_card {
	int64_t		 project_id;
	enum schedule_card_kind kind;
	int64_t		 number;
	char		*auto_state;
	char		*run_state;
	char		*failure;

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

static void	schedule_free_schedules(void);
static void	schedule_load(void);
static void	schedule_timer_callback(int, short, void *);
static void	schedule_set_timer(struct schedule *);
static int	schedule_next_time(struct schedule *, time_t, time_t *);
static void	schedule_time_run(struct schedule *);
static void	schedule_window_unlinked(const char *, struct event_payload *,
		    void *);
static void	schedule_record_failure(struct schedule_run *);
static struct schedule_card *schedule_find_card(int64_t,
		    enum schedule_card_kind, int64_t, int);
static struct schedule_project_cards *schedule_find_project_cards(int64_t,
		    int);
static int	schedule_when_matches(struct schedule *, int, const char *,
		    char **, u_int, char **, u_int, const char *);
static int	schedule_has_project(struct schedule *, int64_t);
static int	schedule_run_card(int64_t, enum schedule_card_kind, int64_t,
		    const char *, enum schedule_mark, const char *);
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

static const char schedule_default_json[] =
"{\n"
"  \"max_fix_runs\": 3,\n"
"  \"schedules\": [\n"
"    {\n"
"      \"name\": \"PR を自動でレビュー\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_review_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"reviewing\",\n"
"      \"prompt\": \"PR をレビューして PR に投稿し、本文の最後の行に「判定: 修正待ち」「判定: 判断待ち」「判定: マージ待ち」のどれかを書く\"\n"
"    },\n"
"    {\n"
"      \"name\": \"指摘を自動で修正\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"pr_fix_waiting\"},\n"
"      \"when\": {\"author_trusted\": true},\n"
"      \"marks\": \"fixing\",\n"
"      \"prompt\": \"レビューの指摘を修正して PR に投稿する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Issue を自動で実装\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"github\": \"issue_opened\"},\n"
"      \"when\": {\"assignee_me\": true, \"author_trusted\": true},\n"
"      \"marks\": \"implementing\",\n"
"      \"prompt\": \"Issue を実装して PR を作る\"\n"
"    },\n"
"    {\n"
"      \"name\": \"セキュリティレビュー\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"セキュリティの観点でリポジトリを点検する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"脆弱性情報の巡回\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"daily\": \"08:00\"},\n"
"      \"prompt\": \"依存の脆弱性情報を巡回して報告する\"\n"
"    },\n"
"    {\n"
"      \"name\": \"Docs の点検\",\n"
"      \"enabled\": false,\n"
"      \"projects\": [],\n"
"      \"trigger\": {\"weekly\": \"mon 09:00\"},\n"
"      \"prompt\": \"Docs の古い記述や抜けを点検する\"\n"
"    }\n"
"  ]\n"
"}\n";


static char *
schedule_decode(const char *value)
{
	const char	*cp;
	char		*out, *p;

	p = out = xmalloc(strlen(value) + 1);
	for (cp = value; *cp != '\0'; cp++) {
		/* json_parse leaves string escapes in place. */
		if (*cp == '\\' && cp[1] != '\0')
			cp++;
		*p++ = *cp;
	}
	*p = '\0';
	return (out);
}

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
	char	*path;
	FILE	*f;

	if ((path = schedule_path()) == NULL)
		return;
	schedule_make_dir();
	if ((f = fopen(path, "wb")) != NULL) {
		fwrite(schedule_default_json, 1,
		    strlen(schedule_default_json), f);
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
		(*out)[(*count)++] = schedule_decode(value);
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
schedule_free(struct schedule *sc)
{
	u_int	i;

	if (sc->timer_added)
		evtimer_del(&sc->timer);
	for (i = 0; i < sc->nprojects; i++)
		free(sc->projects[i]);
	free(sc->projects);
	for (i = 0; i < sc->nlabels; i++)
		free(sc->labels[i]);
	free(sc->labels);
	free(sc->name);
	free(sc->prompt);
}

static void
schedule_free_schedules(void)
{
	u_int	i;

	for (i = 0; i < schedule_count; i++)
		schedule_free(&schedules[i]);
	free(schedules);
	schedules = NULL;
	schedule_count = 0;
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

static void
schedule_parse_schedule(struct json_node *node)
{
	struct schedule	 sc;
	struct json_node	*trigger, *when;
	const char	*value;
	u_int		 i;

	memset(&sc, 0, sizeof sc);
	if (json_find_string(node, "name", &value, NULL) != 0)
		return;
	sc.name = schedule_decode(value);
	if (json_find_boolean(node, "enabled", &sc.enabled, NULL) != 0)
		sc.enabled = 0;
	schedule_parse_strings(node, "projects", &sc.projects, &sc.nprojects);
	if (json_find_object(node, "trigger", &trigger, NULL) != 0 ||
	    schedule_parse_trigger(trigger, &sc) != 0)
		goto fail;
	if (json_find_object(node, "when", &when, NULL) == 0)
		schedule_parse_when(when, &sc);
	if (json_find_string(node, "marks", &value, NULL) == 0)
		sc.mark = schedule_mark_parse(value);
	if (json_find_string(node, "prompt", &value, NULL) != 0)
		goto fail;
	sc.prompt = schedule_decode(value);
	schedule_add_parsed(&sc);
	return;

fail:
	for (i = 0; i < sc.nprojects; i++)
		free(sc.projects[i]);
	free(sc.projects);
	for (i = 0; i < sc.nlabels; i++)
		free(sc.labels[i]);
	free(sc.labels);
	free(sc.name);
}

static void
schedule_load(void)
{
	struct json_node	*root, *array, *node;
	char			*input;
	int64_t			 max_fix_runs;

	input = schedule_read();
	if (input == NULL) {
		schedule_write_defaults();
		input = schedule_read();
	}
	schedule_max_fix_runs = 3;
	if (input == NULL)
		return;
	root = json_parse_extended(input, NULL);
	free(input);
	if (root == NULL)
		return;
	if (json_find_number(root, "max_fix_runs", &max_fix_runs, NULL) == 0 &&
	    max_fix_runs >= 0 && max_fix_runs <= INT_MAX)
		schedule_max_fix_runs = (int)max_fix_runs;
	if (json_find_array(root, "schedules", &array, NULL) == 0) {
		for (node = json_array_first(array); node != NULL;
		    node = json_array_next(node))
			schedule_parse_schedule(node);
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

static void
schedule_set_timer(struct schedule *sc)
{
	struct timeval	tv;
	time_t		now, when;

	if (!sc->enabled)
		return;
	if (sc->trigger != SCHEDULE_EVERY &&
	    sc->trigger != SCHEDULE_DAILY &&
	    sc->trigger != SCHEDULE_WEEKLY &&
	    sc->trigger != SCHEDULE_MONTHLY)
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
	if (sc->enabled)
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
schedule_time_run(struct schedule *sc)
{
	struct schedule_pending	*p;
	struct schedule_reserved *r;
	int64_t			 project_id, last;
	u_int			 i;

	for (i = 0; i < sc->nprojects; i++) {
		if (!todo_project_id_by_name(sc->projects[i], &project_id))
			continue;
		p = xcalloc(1, sizeof *p);
		p->project_id = project_id;
		p->title = xstrdup(sc->name);
		p->prompt = xstrdup(sc->prompt);
		p->mark = sc->mark;
		r = schedule_find_reserved(project_id, 1);
		last = todo_todo_last_id(project_id);
		if (last >= r->next)
			r->next = last + 1;
		p->after = r->next++;
		TAILQ_INSERT_TAIL(&schedule_pending, p, entry);
		todo_add(project_id, sc->name);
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
	sc->project_id = project_id;
	sc->kind = kind;
	sc->number = number;
	TAILQ_INSERT_TAIL(&schedule_cards, sc, entry);
	return (sc);
}

static struct schedule_project_cards *
schedule_find_project_cards(int64_t project_id, int create)
{
	struct schedule_project_cards	*pc;

	TAILQ_FOREACH(pc, &schedule_project_cards, entry) {
		if (pc->project_id == project_id)
			return (pc);
	}
	if (!create)
		return (NULL);
	pc = xcalloc(1, sizeof *pc);
	pc->project_id = project_id;
	TAILQ_INSERT_TAIL(&schedule_project_cards, pc, entry);
	return (pc);
}

static void
schedule_free_card_info(struct schedule_card_info *info)
{
	u_int	i;

	free(info->state);
	free(info->ci);
	free(info->author);
	for (i = 0; i < info->nlabels; i++)
		free(info->labels[i]);
	free(info->labels);
	for (i = 0; i < info->nassignees; i++)
		free(info->assignees[i]);
	free(info->assignees);
}

static void
schedule_copy_strings(char ***out, u_int *count, char **in, u_int n)
{
	u_int	i;

	*out = NULL;
	*count = 0;
	for (i = 0; i < n; i++) {
		*out = xreallocarray(*out, *count + 1, sizeof **out);
		(*out)[(*count)++] = xstrdup(in[i]);
	}
}

static struct schedule_card_info *
schedule_find_card_info(struct schedule_project_cards *pc, int is_pr,
    int64_t number)
{
	u_int	i;

	for (i = 0; i < pc->nitems; i++) {
		if (pc->items[i].is_pr == is_pr &&
		    pc->items[i].number == number)
			return (&pc->items[i]);
	}
	return (NULL);
}

static int
schedule_when_matches(struct schedule *sc, int author_trusted,
    const char *author, char **assignees, u_int nassignees, char **labels,
    u_int nlabels, const char *login)
{
	const char	*identity;
	u_int		 i, j;
	int		 found;

	if (sc->when_author_trusted && !author_trusted)
		return (0);
	if (sc->when_assignee_me) {
		/*
		 * An older cards notification has no account login; the card's
		 * author is the only account it names.
		 */
		identity = (login != NULL && *login != '\0') ? login : author;
		if (identity == NULL)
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
	free(sc->failure);
	sc->failure = NULL;
}

static void
schedule_clear_auto(struct schedule_card *sc)
{
	free(sc->auto_state);
	sc->auto_state = NULL;
	free(sc->run_state);
	sc->run_state = NULL;
}

static void
schedule_clear_auto_only(struct schedule_card *sc)
{
	free(sc->auto_state);
	sc->auto_state = NULL;
}

static void
schedule_set_auto(struct schedule_card *sc, const char *state,
    const char *run_state)
{
	schedule_clear_auto(sc);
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

static int
schedule_run_card(int64_t project_id, enum schedule_card_kind kind,
    int64_t number, const char *prompt, enum schedule_mark mark,
    const char *run_state)
{
	struct schedule_card	*sc;
	struct schedule_fix_count *fc;
	struct schedule_run	*run;
	u_int			 window_id;

	sc = schedule_find_card(project_id, kind, number, 1);
	if (mark == SCHEDULE_MARK_FIXING && kind == SCHEDULE_CARD_PR) {
		fc = schedule_find_fix_count(project_id, number, 1);
		if (fc->count >= (u_int)schedule_max_fix_runs) {
			schedule_set_auto(sc, "decision", run_state);
			schedule_refresh(project_id);
			return (0);
		}
	}
	schedule_clear_failure(sc);
	if (mark != SCHEDULE_MARK_NONE)
		schedule_set_auto(sc, schedule_mark_name(mark), run_state);
	if (!todo_schedule_run(project_id, (int)kind, number, prompt,
	    &window_id)) {
		if (mark != SCHEDULE_MARK_NONE)
			schedule_clear_auto(sc);
		return (0);
	}
	if (mark == SCHEDULE_MARK_NONE)
		return (1);
	run = xcalloc(1, sizeof *run);
	run->window_id = window_id;
	run->project_id = project_id;
	run->kind = kind;
	run->number = number;
	run->mark = mark;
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
	const char		*text;

	sc = schedule_find_card(run->project_id, run->kind, run->number, 1);
	schedule_clear_auto_only(sc);
	schedule_clear_failure(sc);
	if (run->mark == SCHEDULE_MARK_REVIEWING)
		text = "!レビュー失敗";
	else if (run->mark == SCHEDULE_MARK_FIXING)
		text = "!修正失敗";
	else if (run->mark == SCHEDULE_MARK_IMPLEMENTING)
		text = "!実装失敗";
	else
		return;
	sc->failure = xstrdup(text);
	schedule_refresh(run->project_id);
}

static void
schedule_window_unlinked(__unused const char *name,
    struct event_payload *ep, __unused void *data)
{
	struct schedule_run	*run, *run1;
	struct window		*w;

	if ((w = event_payload_get_window(ep, "window")) == NULL)
		return;
	TAILQ_FOREACH_SAFE(run, &schedule_runs, entry, run1) {
		if (run->window_id != w->id)
			continue;
		if (!run->ai_seen &&
		    options_get_only(w->options, "@ai_state") == NULL)
			schedule_record_failure(run);
		TAILQ_REMOVE(&schedule_runs, run, entry);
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
schedule_card_event(struct schedule *sc, struct schedule_card_info *old,
    const struct github_card *card)
{
	const char	*old_state, *old_ci;

	old_state = old == NULL ? NULL : old->state;
	old_ci = old == NULL ? NULL : old->ci;
	switch (sc->github_event) {
	case SCHEDULE_GH_PR_REVIEW_WAITING:
		if (!card->is_pr || card->state == NULL ||
		    strcmp(card->state, "review_waiting") != 0)
			return (0);
		return (old_state == NULL ||
		    strcmp(old_state, "review_waiting") != 0);
	case SCHEDULE_GH_PR_FIX_WAITING:
		if (!card->is_pr || card->state == NULL ||
		    strcmp(card->state, "fix_waiting") != 0)
			return (0);
		return (old_state == NULL ||
		    strcmp(old_state, "fix_waiting") != 0);
	case SCHEDULE_GH_PR_CI_FAILED:
		if (!card->is_pr || card->ci == NULL ||
		    strcmp(card->ci, "failure") != 0)
			return (0);
		return (old_ci == NULL || strcmp(old_ci, "failure") != 0);
	case SCHEDULE_GH_ISSUE_OPENED:
		return (!card->is_pr && old == NULL);
	}
	return (0);
}

static void
schedule_clear_changed(struct schedule_project_cards *pc,
    const struct github_card *card)
{
	struct schedule_card	*sc;
	enum schedule_card_kind kind;

	kind = card->is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE;
	sc = schedule_find_card(pc->project_id, kind, card->number, 0);
	if (sc == NULL || sc->run_state == NULL)
		return;
	if (card->state != NULL && strcmp(sc->run_state, card->state) == 0)
		return;
	schedule_clear_auto(sc);
	schedule_clear_failure(sc);
}

static void
schedule_store_cards(struct schedule_project_cards *pc, const char *login,
    const struct github_card *cards, u_int ncards)
{
	struct schedule_card_info *info;
	u_int			 i;

	for (i = 0; i < pc->nitems; i++)
		schedule_free_card_info(&pc->items[i]);
	free(pc->items);
	pc->items = xcalloc(ncards == 0 ? 1 : ncards, sizeof *pc->items);
	pc->nitems = ncards;
	for (i = 0; i < ncards; i++) {
		info = &pc->items[i];
		info->is_pr = cards[i].is_pr;
		info->number = cards[i].number;
		info->author_trusted = cards[i].author_trusted;
		if (cards[i].state != NULL)
			info->state = xstrdup(cards[i].state);
		if (cards[i].ci != NULL)
			info->ci = xstrdup(cards[i].ci);
		if (cards[i].author != NULL)
			info->author = xstrdup(cards[i].author);
		schedule_copy_strings(&info->labels, &info->nlabels,
		    cards[i].labels, cards[i].nlabels);
		schedule_copy_strings(&info->assignees, &info->nassignees,
		    cards[i].assignees, cards[i].nassignees);
	}
	free(pc->login);
	pc->login = NULL;
	if (login != NULL)
		pc->login = xstrdup(login);
}

void
schedule_cards_changed(int64_t project_id, const char *login,
    const struct github_card *cards, u_int ncards, int loaded)
{
	struct schedule_project_cards *pc;
	struct schedule_card_info *old;
	struct schedule		*sc;
	const char		*identity;
	u_int			 i, j;

	if (!loaded || !schedule_started)
		return;
	pc = schedule_find_project_cards(project_id, 1);
	if (!pc->have) {
		schedule_store_cards(pc, login, cards, ncards);
		pc->have = 1;
		return;
	}
	identity = login;
	if (identity == NULL || *identity == '\0')
		identity = pc->login;
	for (i = 0; i < ncards; i++)
		schedule_clear_changed(pc, &cards[i]);
	for (i = 0; i < ncards; i++) {
		old = schedule_find_card_info(pc, cards[i].is_pr,
		    cards[i].number);
		for (j = 0; j < schedule_count; j++) {
			sc = &schedules[j];
			if (!sc->enabled || sc->trigger != SCHEDULE_GITHUB)
				continue;
			if (!schedule_has_project(sc, project_id)) {
				continue;
			}
			if (!schedule_card_event(sc, old, &cards[i]))
				continue;
			if (!schedule_when_matches(sc, cards[i].author_trusted,
			    cards[i].author, cards[i].assignees,
			    cards[i].nassignees, cards[i].labels,
			    cards[i].nlabels, identity))
				continue;
			schedule_run_card(project_id,
			    cards[i].is_pr ? SCHEDULE_CARD_PR :
			    SCHEDULE_CARD_ISSUE, cards[i].number, sc->prompt,
			    sc->mark, cards[i].state);
		}
	}
	schedule_store_cards(pc, login, cards, ncards);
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
		    p->prompt, p->mark, NULL);
		TAILQ_REMOVE(&schedule_pending, p, entry);
		free(p->title);
		free(p->prompt);
		free(p);
	}
	free(used);
}

void
schedule_ai_state_changed(struct session *s, struct window *w,
    const char *state)
{
	struct schedule_run	*run;
	struct schedule_card_info *info;
	struct schedule_project_cards *pc;
	struct schedule		*sc;
	enum schedule_card_kind kind;
	int64_t			 project_id, number;
	const char		*login;
	u_int			 i;
	int			 hook_waiting;

	if (s == NULL || w == NULL)
		return;
	TAILQ_FOREACH(run, &schedule_runs, entry) {
		if (run->window_id == w->id && state != NULL)
			run->ai_seen = 1;
	}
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
	pc = schedule_find_project_cards(project_id, 0);
	login = pc == NULL ? NULL : pc->login;
	info = NULL;
	if (pc != NULL && kind != SCHEDULE_CARD_TODO)
		info = schedule_find_card_info(pc,
		    kind == SCHEDULE_CARD_PR, number);
	for (i = 0; i < schedule_count; i++) {
		sc = &schedules[i];
		if (!sc->enabled || sc->trigger != SCHEDULE_HOOK ||
		    sc->hook_waiting != hook_waiting)
			continue;
		if (!schedule_has_project(sc, project_id))
			continue;
		if (sc->when_author_trusted || sc->when_assignee_me ||
		    sc->nlabels != 0) {
			if (info == NULL)
				continue;
			if (!schedule_when_matches(sc, info->author_trusted,
			    info->author, info->assignees, info->nassignees,
			    info->labels, info->nlabels, login))
				continue;
		}
		schedule_run_card(project_id, kind, number, sc->prompt,
		    sc->mark, info == NULL ? NULL : info->state);
	}
}

const char *
schedule_card_state(int64_t project_id, int is_pr, int64_t number)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(project_id,
	    is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE, number, 0);
	if (sc == NULL)
		return (NULL);
	return (sc->auto_state);
}

const char *
schedule_card_failure(int64_t project_id, int is_pr, int64_t number)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(project_id,
	    is_pr ? SCHEDULE_CARD_PR : SCHEDULE_CARD_ISSUE, number, 0);
	if (sc == NULL)
		return (NULL);
	return (sc->failure);
}

const char *
schedule_todo_state(int64_t project_id, int64_t number)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(project_id, SCHEDULE_CARD_TODO, number, 0);
	if (sc == NULL)
		return (NULL);
	return (sc->auto_state);
}

const char *
schedule_todo_failure(int64_t project_id, int64_t number)
{
	struct schedule_card	*sc;

	sc = schedule_find_card(project_id, SCHEDULE_CARD_TODO, number, 0);
	if (sc == NULL)
		return (NULL);
	return (sc->failure);
}

void
schedule_reload_settings(void)
{
	u_int	i;

	if (!schedule_started)
		return;
	schedule_free_schedules();
	schedule_load();
	for (i = 0; i < schedule_count; i++) {
		if (schedules[i].trigger != SCHEDULE_EVERY &&
		    schedules[i].trigger != SCHEDULE_DAILY &&
		    schedules[i].trigger != SCHEDULE_WEEKLY &&
		    schedules[i].trigger != SCHEDULE_MONTHLY)
			continue;
		evtimer_set(&schedules[i].timer, schedule_timer_callback,
		    &schedules[i]);
		schedule_set_timer(&schedules[i]);
	}
}

void
schedule_start(void)
{
	if (schedule_started)
		return;
	schedule_started = 1;
	schedule_unlinked_sink = events_add_sink("window-unlinked",
	    schedule_window_unlinked, NULL);
	schedule_reload_settings();
}
