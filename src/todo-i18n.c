/*
 * The fixed words on the screen, in every language. tr() picks the one for
 * the language in settings.json; a new language is a new column here.
 */

#include <sys/types.h>

#include <stdlib.h>
#include <string.h>

#include "tmux.h"
#include "todo.h"

/*
 * The translations, by message and language. The English is short UI English;
 * the Japanese is what amux showed before the language setting existed.
 */
static const char *todo_messages[MSG_COUNT][LANG_COUNT] = {
	[MSG_COL_TODO]			= { "TODO", "TODO" },
	[MSG_COL_IMPLEMENT]		= { "In progress", "実装" },
	[MSG_COL_REVIEW]		= { "Review", "レビュー" },
	[MSG_COL_APPROVED]		= { "Approved", "承認済み" },
	[MSG_HOME_TAB]			= { " 0 Home ", " 0 ホーム " },
	[MSG_STATE_TODO]		= { "Not started", "未着手" },
	[MSG_STATE_IMPLEMENTING]	= { "○Implementing", "○実装中" },
	[MSG_STATE_DONE]		= { "✓Done", "✓完了" },
	[MSG_STATE_REVIEW_WAITING]	= { "Waiting for review",
					    "レビュー待ち" },
	[MSG_STATE_REVIEWING]		= { "○Reviewing", "○レビュー中" },
	[MSG_STATE_FIX_WAITING]		= { "?Waiting for fixes", "?修正待ち" },
	[MSG_STATE_FIXING]		= { "○Fixing", "○修正中" },
	[MSG_STATE_DECISION]		= { "!Needs a decision", "!判断待ち" },
	[MSG_STATE_MERGE_WAITING]	= { "✓Ready to merge",
					    "✓マージ待ち" },
	[MSG_STATE_ACTION_NEEDED]	= { "?Action needed", "?対応が必要" },
	[MSG_STATUS_DONE]		= { "Done", "完了" },
	[MSG_AI_WORKING]		= { "working", "作業中" },
	[MSG_AI_WAITING]		= { "?waiting", "?確認待ち" },
	[MSG_AI_REPLIED]		= { "✓replied", "✓返答済み" },
	[MSG_ACTION_MERGE]		= { "Merging", "マージ中" },
	[MSG_ACTION_MERGE_FAILED]	= { "!Merge failed", "!マージ失敗" },
	[MSG_ACTION_CLOSE]		= { "Closing", "クローズ中" },
	[MSG_ACTION_CLOSE_FAILED]	= { "!Close failed", "!クローズ失敗" },
	[MSG_ACTION_APPROVE]		= { "Approving", "Approve中" },
	[MSG_ACTION_APPROVE_FAILED]	= { "!Approve failed", "!Approve失敗" },
	[MSG_CONFLICT_OK]		= { "✓No conflicts", "✓競合" },
	[MSG_CONFLICT_BAD]		= { "!Conflicts", "!競合" },
	[MSG_CONFLICT_UNKNOWN]		= { "Conflicts?", "競合" },
	[MSG_DEFERRED]			= { "Deferred", "あとで判断" },
	[MSG_DIALOG_MOVE_DEFERRED]	= { "Move to deferred",
					    "あとで判断へ移動" },
	[MSG_DIALOG_BACK_LIST]		= { "Back to the list", "通常の一覧へ戻す" },
	[MSG_KEYS_SHELL]		= { "Ctrl+click opens  "
					    "Shift+drag copy  Ctrl+] board",
					    "Ctrl+クリックで開く  "
					    "Shift+ドラッグ コピー  "
					    "Ctrl+] 看板へ戻る" },
	[MSG_KEYS_DIALOG]		= { "j/k select  Enter run  Esc close",
					    "j/k 選ぶ  Enter 実行  Esc 閉じる" },
	[MSG_KEYS_SETTINGS_LEFT]	= { "j/k category  l enter  Esc board",
					    "j/k 分類  l 中へ  Esc 看板へ" },
	[MSG_KEYS_SETTINGS_PROJECTS]	= { "j/k select  J/K reorder  "
					    "Enter start folder  d remove  "
					    "h category  Esc board",
					    "j/k 選ぶ  J/K 並べ替え  "
					    "Enter 会話の開始フォルダ  "
					    "d 一覧から除く  h 分類へ  Esc 看板へ" },
	[MSG_KEYS_SETTINGS_ROWS]	= { "j/k select  Enter change  "
					    "h category  Esc board",
					    "j/k 選ぶ  Enter 変える  "
					    "h 分類へ  Esc 看板へ" },
	[MSG_KEYS_BOARD]		= { "Enter chat  f full screen  m actions  a add  "
					    ", settings  [ ] projects  q quit",
					    "Enter 会話  f 全画面  m 操作  a 追加  "
					    ", 設定  [ ] プロジェクト  q 閉じる" },
	[MSG_AGO_NOW]			= { "just now", "たった今" },
	[MSG_AGO_MIN]			= { "%lld min ago", "%lld分前" },
	[MSG_AGO_HOUR]			= { "%lld h ago", "%lld時間前" },
	[MSG_AGO_YESTERDAY]		= { "yesterday", "昨日" },
	[MSG_AGO_DAY]			= { "%lld d ago", "%lld日前" },
	[MSG_AGENT_SHELL]			= { "Shell", "シェル" },
	[MSG_DIALOG_NEW_CONV]		= { "Start a new conversation",
					    "新しい会話を始める" },
	[MSG_DIALOG_OPEN_SHELL]		= { "Open a shell", "シェルを開く" },
	[MSG_DIALOG_CONVERSATIONS]	= { "-Conversations", "-会話" },
	[MSG_DIALOG_ALL_CONV]		= { "All conversations (%u)...",
					    "すべての会話（%u件）…" },
	[MSG_DIALOG_ACTIONS]		= { "-Actions", "-操作" },
	[MSG_DIALOG_MERGE]		= { "Merge", "マージ" },
	[MSG_DIALOG_CLOSE]		= { "Close", "クローズ" },
	[MSG_DIALOG_MOVE_PROJECT]	= { "-Move to project",
					    "-プロジェクトへ移す" },
	[MSG_DIALOG_NEW_CHAT]		= { "New chat", "新規チャット" },
	[MSG_CAT_DISPLAY]		= { "Display", "表示" },
	[MSG_CAT_PROJECTS]		= { "Projects", "プロジェクト" },
	[MSG_CAT_SCHEDULES]		= { "Schedules", "スケジュール" },
	[MSG_CAT_SNIPPETS]		= { "Snippets", "スニペット" },
	[MSG_CAT_KEYS]			= { "Shortcut keys", "ショートカットキー" },
	[MSG_SET_THEME]			= { "Theme", "テーマ" },
	[MSG_SET_WIDTH]			= { "Board width", "TODO 欄の幅" },
	[MSG_SET_AGENT]			= { "Default agent", "既定のエージェント" },
	[MSG_SET_AGENT_MODEL]		= { "  Model", "  モデル" },
	[MSG_SET_LANGUAGE]		= { "Language", "言語" },
	[MSG_SET_DONE_HOURS]		= { "Hide done after", "完了を隠すまで" },
	[MSG_SET_NEVER]			= { "Never", "隠さない" },
	[MSG_SET_HOURS]			= { "%u h", "%u時間" },
	[MSG_SET_DONE_LIMIT]		= { "Done shown", "完了を出す数" },
	[MSG_SET_ALL]			= { "All", "すべて" },
	[MSG_SET_COUNT]			= { "%u", "%u件" },
	[MSG_SET_TITLE_LINES]		= { "Card title lines",
					    "カードのタイトルの行数" },
	[MSG_SET_LINES]			= { "%u", "%u行" },
	[MSG_SET_CARD_ICONS]		= { "Card icons", "カードのアイコン" },
	[MSG_SET_CARD_ICONS_NERD]	= { "Nerd Font", "Nerd Font" },
	[MSG_SET_CARD_ICONS_NONE]	= { "None", "なし" },
	[MSG_SET_SCHEDULE_AGENT]	= { "    Agent  %s",
					    "    エージェント  %s" },
	[MSG_SET_SCHEDULE_MODEL]	= { "    Model  %s", "    モデル  %s" },
	[MSG_SET_SCHEDULE_PROMPT]	= { "    Prompt  %s",
					    "    依頼文  %s" },
	[MSG_SET_SCHEDULE_AGENT_SET]	= { "Set by dsh-tui",
					    "dsh-tui の設定どおり" },
	[MSG_SET_REMOVE_PROMPT]		= { "%s: remove from the list? Its "
					    "conversations close too (y/n) ",
					    "%s を一覧から外す？ 会話も"
					    "閉じます (y/n) " },
	[MSG_SET_SNIPPET_PROMPT]	= { "Snippet: ", "スニペット: " },
	[MSG_SET_AGENT_DIR_PROMPT]	= { "Start conversations in (empty for "
					    "the project folder): ",
					    "会話を始めるフォルダ（空ならプロジェクト"
					    "のフォルダ）: " },
	[MSG_SET_AGENT_DIR_ROW]		= { "conversations in %s",
					    "会話は %s で開始" },
	[MSG_SET_AGENT_DIR_BAD]		= { "Not a folder: %s",
					    "フォルダではありません: %s" },
	[MSG_SET_SNIPPETS_EMPTY]	= { "No snippets yet. Press a to add one.",
					    "スニペットはまだありません。a で追加します。" },
	[MSG_SET_SNIPPETS_KEYS]		= { "a add   %s edit   d delete",
					    "a 追加   %s 直す   d 消す" },
	[MSG_SET_SNIPPETS_USE]		= { "On the board, %s on a card without a "
					    "conversation, or %s any time, picks a "
					    "snippet and starts a new conversation.",
					    "看板のカードで、会話のないときは %s、"
					    "いつでも %s で選べて、スニペットを新しい"
					    "会話として始められます。" },
	[MSG_SET_SNIPPET_AGENT_DEFAULT]	= { "Default (%s)", "既定（%s）" },
	[MSG_SET_AGENT_DIALOG]		= { "Agent", "エージェント" },
	[MSG_SET_MODEL_DIALOG]		= { "Model", "モデル" },
	[MSG_SET_MODEL_DEFAULT]		= { "Default", "既定" },
	[MSG_LANG_NAME]			= { "English", "日本語" },
	[MSG_KEY_BOARD]			= { "Board", "看板" },
	[MSG_KEY_OPEN]			= { "Open", "開く" },
	[MSG_KEY_FULL]			= { "Open full screen", "全画面で開く" },
	[MSG_KEY_BROWSE]		= { "Open in browser", "ブラウザで開く" },
	[MSG_KEY_MENU]			= { "Open actions", "操作画面を開く" },
	[MSG_KEY_ADD]			= { "Add a TODO", "TODO を足す" },
	[MSG_KEY_QUICK]			= { "Start with a prompt",
					    "指示を出して始める" },
	[MSG_KEY_SETTINGS]		= { "Open settings", "設定を開く" },
	[MSG_KEY_REFRESH]		= { "Reload GitHub",
					    "GitHub を読み込み直す" },
	[MSG_KEY_PROJECT]		= { "Open a project", "プロジェクトを開く" },
	[MSG_KEY_PREV_PROJECT]		= { "Previous project", "前のプロジェクト" },
	[MSG_KEY_NEXT_PROJECT]		= { "Next project", "次のプロジェクト" },
	[MSG_KEY_CYCLE]			= { "Advance the state", "状態を進める" },
	[MSG_KEY_DOWN]			= { "Down", "下へ" },
	[MSG_KEY_UP]			= { "Up", "上へ" },
	[MSG_KEY_LEFT]			= { "Left column", "左の列へ" },
	[MSG_KEY_RIGHT]			= { "Right column", "右の列へ" },
	[MSG_KEY_NEXT]			= { "Next column", "次の列へ" },
	[MSG_KEY_QUIT]			= { "Quit", "抜ける" },
	[MSG_KEY_ACTIONS]		= { "Actions", "操作画面" },
	[MSG_KEY_BACK]			= { "Back to board", "看板へ戻る" },
	[MSG_KEY_SETTINGS_SCREEN]	= { "Settings", "設定画面" },
	[MSG_KEY_EDIT_SCHEDULE]		= { "Edit schedule", "スケジュールを編集" },
	[MSG_KEY_ADD_SCHEDULE]		= { "Add schedule", "スケジュールを追加" },
	[MSG_KEY_ADD_SNIPPET]		= { "Add snippet", "スニペットを追加" },
	[MSG_KEY_EDIT_SNIPPET]		= { "Edit snippet", "スニペットを直す" },
	[MSG_KEY_DELETE_SNIPPET]	= { "Delete snippet", "スニペットを消す" },
	[MSG_KEY_CONVERSATIONS]		= { "Conversations", "会話" },
	[MSG_PICKER_REGISTERED]		= { "Registered", "登録済み" },
	[MSG_PICKER_RECOMMENDED]	= { "Suggested", "おすすめ" },
	[MSG_VIEW_NO_CARD]		= { "No card", "カードがありません" },
	[MSG_VIEW_STATE]		= { "State: %s", "状態: %s" },
	[MSG_VIEW_STATE_ACTION]		= { "State: %s%s", "状態: %s%s" },
	[MSG_VIEW_STATE_ACTION_ONLY]	= { "State: %s · %s%s",
					    "状態: %s %s%s" },
	[MSG_VIEW_ACTION_FAILED]	= { " !Action failed", " !操作失敗" },
	[MSG_ACTION_FAILED]		= { "!Action failed", "!操作失敗" },
	[MSG_VIEW_LINKED_ISSUES]	= { "Linked issues: ", "紐づく Issue: " },
	[MSG_ONBOARD_AGENTS]		= { "1. Check your agents",
					    "1. エージェントの確認" },
	[MSG_ONBOARD_INSTALLED]		= { "✓ %s  installed",
					    "✓ %s  インストール済み" },
	[MSG_ONBOARD_MISSING]		= { "– %s  not found", "– %s  未検出" },
	[MSG_ONBOARD_FOUND]		= { "Found %u project candidates in your "
					    "history.",
					    "履歴から %u 件のプロジェクト"
					    "候補を見つけました。" },
	[MSG_ONBOARD_AGENTS_KEYS]	= { "enter import projects   q quit",
					    "enter プロジェクトの取り込みへ   "
					    "q 終了" },
	[MSG_ONBOARD_IMPORT]		= { "2. Import projects",
					    "2. プロジェクトの取り込み" },
	[MSG_ONBOARD_IMPORT_DESC]	= { "Choose folders from your Claude "
					    "Code / Codex history to register.",
					    "Claude Code・Codex の履歴にある"
					    "フォルダを選んで登録します。" },
	[MSG_ONBOARD_NONE]		= { "No projects to import. Press a "
					    "to add one by hand.",
					    "履歴に取り込めるプロジェクトが"
					    "ありません。a で手で足せます。" },
	[MSG_ONBOARD_SELECT]		= { "Selected: %u   space select   "
					    "enter import   a add by hand   "
					    "q quit",
					    "選択: %u件   space 選択   "
					    "enter 取り込み   a 手で足す   "
					    "q 終了" },
	[MSG_ONBOARD_RESULT]		= { "Import results",
					    "プロジェクトの取り込み結果" },
	[MSG_ONBOARD_COUNTS]		= { "New %u / Existing %u / Failed %u",
					    "新規 %u件 / 登録済み %u件 / "
					    "失敗 %u件" },
	[MSG_ONBOARD_CREATED]		= { "✓ Registered: %s",
					    "✓ 登録しました: %s" },
	[MSG_ONBOARD_EXISTING]		= { "• Already registered: %s",
					    "• 登録済み: %s" },
	[MSG_ONBOARD_FAILED]		= { "✗ Could not register: %s",
					    "✗ 登録できません: %s" },
	[MSG_ONBOARD_MORE]		= { "...and %u more", "…ほか %u 件" },
	[MSG_ONBOARD_CONTINUE]		= { "enter continue   a add by hand   "
					    "q quit",
					    "enter 続ける   a 手で足す   q 終了" },
	[MSG_ONBOARD_BACK]		= { "enter back to the choices   "
					    "a add by hand   q quit",
					    "enter 選択に戻る   a 手で足す   "
					    "q 終了" },
	[MSG_ONBOARD_NO_FOLDER]		= { "no such folder", "フォルダがありません" },
	[MSG_ONBOARD_FOLDER_PROMPT]	= { "Folder: ", "フォルダ: " },
	[MSG_ONBOARD_PICK]		= { "Choose projects to import with space",
					    "取り込むプロジェクトを space で"
					    "選んでください" },
	[MSG_WAITING_TITLE]		= { "Waiting for instructions",
					    "指示待ち" },
	[MSG_AGENT_CONTEXT_TODO]	= { "Target: TODO \"%s\"\n"
					    "Project folder: %s",
					    "対象: TODO「%s」\n"
					    "プロジェクトのフォルダ: %s" },
	[MSG_AGENT_CONTEXT_PR]		= { "For %s, PR #%lld\n"
					    "Title: %s\n"
					    "URL: https://github.com/%s/pull/%lld\n"
					    "Project folder: %s\n"
					    "First read the body and comments with "
					    "`gh pr view %lld -R %s --comments`\n"
					    "Work on the PR's branch",
					    "対象: %s の PR #%lld\n"
					    "タイトル: %s\n"
					    "URL: https://github.com/%s/pull/%lld\n"
					    "プロジェクトのフォルダ: %s\n"
					    "はじめに `gh pr view %lld -R %s --comments` "
					    "で本文とコメントを読む\n"
					    "PRのブランチで作業を行う" },
	[MSG_AGENT_CONTEXT_ISSUE]	= { "For %s, Issue #%lld\n"
					    "Title: %s\n"
					    "URL: https://github.com/%s/issues/%lld\n"
					    "Project folder: %s\n"
					    "First read the body and comments with "
					    "`gh issue view %lld -R %s --comments`\n"
					    "Cut a worktree and implement it",
					    "対象: %s の Issue #%lld\n"
					    "タイトル: %s\n"
					    "URL: https://github.com/%s/issues/%lld\n"
					    "プロジェクトのフォルダ: %s\n"
					    "はじめに `gh issue view %lld -R %s --comments` "
					    "で本文とコメントを読む\n"
					    "worktreeを切って実装を行う" },
	[MSG_SCHEDULE_PROMPT_TODO]	= { "About TODO \"%s\"\n\n%s",
					    "TODO「%s」について\n\n%s" },
	[MSG_SCHEDULE_PROMPT_ISSUE]	= { "About Issue #%lld \"%s\"\n\n%s",
					    "Issue #%lld「%s」について\n\n%s" },
	[MSG_SCHEDULE_PROMPT_PR]	= { "About PR #%lld \"%s\"\n\n%s",
					    "PR #%lld「%s」について\n\n%s" },
	[MSG_SCHEDULE_EVERY_HOURS]	= { "Every %d h", "%d時間ごと" },
	[MSG_SCHEDULE_FAILED_REVIEW]	= { "!Review failed", "!レビュー失敗" },
	[MSG_SCHEDULE_FAILED_FIX]	= { "!Fix failed", "!修正失敗" },
	[MSG_SCHEDULE_FAILED_IMPLEMENT]	= { "!Implementation failed",
					    "!実装失敗" },
	[MSG_SCHEDULE_EVERY_MINUTES]	= { "Every %d min", "%d分ごと" },
	[MSG_SCHEDULE_EVERY_SECONDS]	= { "Every %d s", "%d秒ごと" },
	[MSG_SCHEDULE_DAILY]		= { "Daily %02d:%02d", "毎日 %02d:%02d" },
	[MSG_SCHEDULE_WEEKLY]		= { "Weekly %s %02d:%02d",
					    "毎週 %s %02d:%02d" },
	[MSG_SCHEDULE_MONTHLY]		= { "Monthly %d %02d:%02d",
					    "毎月 %d日 %02d:%02d" },
	[MSG_SCHEDULE_HOOK]		= { "Hook %s", "フック %s" },
	[MSG_DIALOG_SET_DUE]		= { "Set due date", "期日を設定" },
	[MSG_DUE_PROMPT]		= { "Due (YYYY-MM-DD or M/D, "
					    "empty clears): ",
					    "期日 (YYYY-MM-DD か M/D、"
					    "空で解除): " },
	[MSG_DUE_INVALID]		= { "Invalid date",
					    "期日が正しくありません" },
	[MSG_SET_DATE]			= { "Date", "日付" },
	[MSG_DATE_MD]			= { "M/D", "月/日" },
	[MSG_DATE_RELATIVE]		= { "Relative", "相対" },
	[MSG_DATE_ISO]			= { "YYYY-MM-DD", "YYYY-MM-DD" },
	[MSG_DUE_TODAY]			= { "today", "今日" },
	[MSG_DUE_IN]			= { "in %dd", "あと%d日" },
	[MSG_DUE_LATE]			= { "%dd late", "%d日超過" },
	[MSG_PRECHECK_FAILED]		= { "!Precheck failed",
					    "!事前チェック失敗" },
	[MSG_PRECHECK_PENDING]		= { "Not checked",
					    "未実行" },
	[MSG_PRECHECK_CHECKING]		= { "Checking",
					    "確認中" },
	[MSG_PRECHECK_RUN]		= { "Match",
					    "対象あり" },
	[MSG_PRECHECK_SKIP]		= { "No match",
					    "対象なし" },
	[MSG_PRECHECK_EXIT]		= { "Exit code",
					    "終了コード" },
	[MSG_PRECHECK_SIGNAL]		= { "Signal",
					    "シグナル" },
	[MSG_PRECHECK_TIMEOUT]		= { "Timed out",
					    "時間切れ" },
	[MSG_PRECHECK_START]		= { "Failed to start",
					    "起動失敗" },
	[MSG_PRECHECK_CWD]		= { "Project directory unavailable",
					    "プロジェクトディレクトリが利用できません" },
	[MSG_SETTINGS_BROKEN]		= { "settings.json cannot be read; "
					    "keeping the previous settings",
					    "settings.json を読み込めません。"
					    "前の設定のまま動いています" }
};

const char *
tr(enum todo_message msg)
{
	return (todo_messages[msg][todo_settings.language]);
}

/* A TODO's title for the screen: the placeholder waiting title is a fixed word. */
const char *
todo_display_title(const char *title)
{
	if (title != NULL && strcmp(title, TODO_WAITING_TITLE) == 0)
		return (tr(MSG_WAITING_TITLE));
	return (title);
}
