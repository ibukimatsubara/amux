#include "todo-dialog.c"
#include <assert.h>
#include <locale.h>

const char *todo_agent_display_names[TODO_AGENT_COUNT] = {"Claude Code", "Codex", "Pi", "dsh-tui", "Antigravity CLI"};
static const struct todo_model claude_models[] = {
    {"sonnet", "Sonnet", NULL}, {"custom-sonnet", "Sonnet", NULL}, {"opus", "Opus", NULL}, {"claude-sonnet-4-5-20250929", "Claude Sonnet 4", NULL}, {"claude-sonnet-4-20250514", "Claude Sonnet 4", NULL}
};
const char *todo_agent_model_name(enum todo_agent agent, const char *id) {
    u_int i;
    if (agent == TODO_AGENT_CLAUDE)
        for (i = 0; i < nitems(claude_models); i++)
            if (strcmp(claude_models[i].id, id) == 0)
                return claude_models[i].name;
    return NULL;
}
u_int todo_agent_models(enum todo_agent agent, struct todo_model **out) {
    if (agent != TODO_AGENT_CLAUDE) { *out = NULL; return 0; }
    *out = malloc(sizeof claude_models);
    memcpy(*out, claude_models, sizeof claude_models);
    return nitems(claude_models);
}
void todo_agent_models_free(struct todo_model *models) { free(models); }
int main(void) {
    struct todo_snippet a = { .text = "same", .agent_set = 1, .agent = TODO_AGENT_CLAUDE, .model = "sonnet", .effort = "high" };
    struct todo_snippet b = { .text = "same", .agent_set = 1, .agent = TODO_AGENT_CLAUDE, .model = "custom-sonnet", .effort = "high" };
    char *row_a, *row_b, *label;
    int fails = 0;
    setlocale(LC_ALL, "C.UTF-8");
    row_a = todo_snippet_settings(&a, 0); row_b = todo_snippet_settings(&b, 0);
    if (strcmp(row_a, row_b) == 0 || !strstr(row_a, "sonnet") || !strstr(row_b, "custom-sonnet")) {
        printf("FAIL: same-name models are indistinguishable: %s | %s\n", row_a, row_b); fails++;
    } else printf("PASS: same-name models remain distinguishable\n");
    free(row_a); free(row_b);
    label = xstrdup("共通の長い本文が続きます。末尾には重要な違いがあります。 最後A");
    row_a = todo_snippet_row(label, "  Codex · Example · high", &a, 50);
    if (!strstr(row_a, "…") || !strstr(row_a, "最後A") || !strstr(row_a, "Codex · Example · high") || utf8_cstrwidth(row_a) > 50) {
        printf("FAIL: long label loses its ending: %s\n", row_a); fails++;
    } else printf("PASS: long label keeps its ending and settings\n");
    free(row_a);
    a.agent_set = 0;
    if (todo_snippet_settings(&a, 0) != NULL) {
        puts("FAIL: a default snippet acquired settings"); fails++;
    } else puts("PASS: a default snippet has no settings");
    a.agent_set = 1; a.model = "opus"; a.effort = NULL;
    row_a = todo_snippet_settings(&a, 0);
    if (strcmp(row_a, "  Claude Code · Opus") != 0) {
        printf("FAIL: unique model display changed: %s\n", row_a); fails++;
    } else puts("PASS: unique model display is unchanged");
    free(row_a);
    row_a = todo_snippet_row(xstrdup("レビューして"), "  Codex · Example · high", &a, 20);
    if (strncmp(row_a, "レビューして", strlen("レビューして")) != 0 || strstr(row_a, "…")) {
        printf("FAIL: narrow label is truncated: %s\n", row_a); fails++;
    } else puts("PASS: narrow terminal keeps the label");
    free(row_a);
    row_a = todo_snippet_row(xstrdup("会話に送る"), NULL, &a, 4);
    if (strcmp(row_a, "会話に送る") != 0) {
        printf("FAIL: open-conversation label changed: %s\n", row_a); fails++;
    } else puts("PASS: open-conversation label is unchanged");
    free(row_a);
    a.model = "claude-sonnet-4-5-20250929"; a.effort = "high";
    row_b = todo_snippet_settings(&a, 0);
    row_a = todo_snippet_row(xstrdup("同じ長い本文が先頭から続きます。これはレビューのための長い共通部分です。 結末 A"), row_b, &a, 74);
    label = todo_cut(row_a, 74);
    if (!strstr(label, a.model) || !strstr(label, "結末 A") || !strstr(label, "high")) {
        printf("FAIL: long snippet with same-name model loses its ID: %s\n", label); fails++;
    } else puts("PASS: long snippet with same-name model shows its ending and ID");
    free(label); free(row_a); free(row_b);
    return fails ? 1 : 0;
}
int log_get_level(void) { return 0; }
void log_dodebug(const char *fmt, ...) { (void)fmt; }
void fatal(const char *fmt, ...) { (void)fmt; abort(); }
void fatalx(const char *fmt, ...) { (void)fmt; abort(); }
