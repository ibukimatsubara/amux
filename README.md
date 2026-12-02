<p align="center"><img src="logo/amux-logomark.svg" width="128" alt="amux のアイコン"></p>

# amux

![amux — agent multiplexer](logo/amux-social.png)

amux は、TODO・GitHub の Issue・PR と、それを進める AI エージェントの会話を1つの端末にまとめるターミナルマルチプレクサです。
[tmux](https://github.com/tmux/tmux) のフォークで、tmux のセッション・ウィンドウの上に看板（カンバン）を載せています。

複数のリポジトリで Claude Code や Codex を並行して動かすと、どの会話がどの作業のものか、どれが返事を待っているかが分からなくなります。
amux では、カード1枚ごとにエージェントの会話を持たせ、看板でカードを選ぶとその会話が右に出ます。
会話が「作業中」「確認待ち」「返答済み」のどれかはカードに出るので、手が空いたときに返事を待っているカードから順に見ていけます。

![amux の画面: 左に TODO・Issue・PR のカードが並ぶ看板、右に選んだ Issue で作業中の Claude Code](docs/images/board.png)

## できること

- **看板**: プロジェクト（リポジトリのフォルダ）ごとに、TODO・実装・レビュー・承認済みの列でカードを並べます。TODO は自分で足し、Issue・PR は GitHub から取り込みます。
- **ホーム**: 全プロジェクトのうち、会話が確認待ちか返答済みのカードと、どのプロジェクトにも入っていない TODO を1画面に集めます。`amux` を起動すると最初にここを開きます。
- **セッション（会話）**: カードで `Enter` を押すと、そのカード用のエージェントの会話を開きます。1枚のカードに会話とシェルを複数持て、終わった Claude Code の会話は `claude --resume` で続きから再開できます。使えるエージェントは Claude Code・Codex・Pi・dsh-tui・Antigravity CLI（`agy`）です。
- **スニペット**: よく送る指示を定型文として登録しておくと、会話のないカードでは `Enter` で、どのカードでも操作画面（`m`）で選べて、選んだスニペットを最初の依頼にして新しい会話を始めます。
- **スケジュール**: 時刻・一定間隔・GitHub のできごと（レビュー待ちの PR、CI の失敗、新しい Issue など）・会話の返答をきっかけに、決めた指示でエージェントを動かします。PR の自動レビュー・指摘の自動修正・Issue の自動実装などのひな形が入っています（最初はすべて OFF）。
- **TODO・Issue・PR 連携**: GitHub の Issue・PR はプロジェクトの `origin` から60秒おきに取り込みます。PR のカードには CI・競合・レビューの状態が出て、看板から Approve・マージ・クローズができます。
- **通知**: 会話の確認待ち・返答済み、PR のレビュー待ち・修正待ちを、`settings.json` の `webhooks` に並べた複数の URL へ非同期で POST します。
- **CLI と MCP**: `amux session start` などのコマンドと、組み込みの MCP サーバー（`amux mcp`）で、ほかのエージェントからカードの会話を始めたり、TODO やスケジュールを扱ったりできます。

## インストール

[Releases](https://github.com/ibukimatsubara/amux/releases) で公開している版を、`install.sh` で入れます。
Release にビルド済みのファイルは付けていません。
`install.sh` がその版のソースを取ってきて手元でビルドするので、先に下の「必要なもの」を入れておきます。
Linux と macOS で動かしています。

### 必要なもの

- C のビルド: C コンパイラ・make・autoconf・automake・pkg-config・bison（または yacc）・libevent 2.x・ncurses
  - macOS（Homebrew）: `brew install autoconf automake pkg-config bison libevent ncurses utf8proc`
- Rust（`cargo`）: TODO を持つ `amux-todo` と、GitHub を取り込む `amux-github` のビルドに使います。
- `gh`: GitHub にログインしておきます（`gh auth status` で確かめられます）。
- エージェントを1つ以上: `claude`（Claude Code）・`codex`・`pi`・`dsh-tui`・`agy` のどれか。

### Release の版を入れる

次のコマンドで、指定した版をビルドして `~/.local/bin` に入れます。
最後に、入った版を `amux 0.1.0 (tmux next-3.9)` のように表示します。

```sh
curl -fsSL https://raw.githubusercontent.com/ibukimatsubara/amux/main/install.sh | sh -s -- latest
```

末尾の `latest` で、入れる版を選べます。

| 指定 | 入る版 |
|---|---|
| `latest` | いちばん新しい Release |
| `stable` | 公開から7日以上たった、いちばん新しい Release。最初の Release から7日たつまでは選べない |
| `v0.1.0` など | その番号の Release。番号は [Releases](https://github.com/ibukimatsubara/amux/releases) で確かめる |

入れる場所は `PREFIX`（既定は `~/.local`）で変えられます。
`~/.local/bin` を `PATH` に入れておきます。

### 更新する

1. 新しい版の中身を [Releases](https://github.com/ibukimatsubara/amux/releases) か [CHANGELOG.md](CHANGELOG.md) で確かめます。
2. 入れたときと同じコマンドを、もう一度実行します。`latest`・`stable` なら、その時点で当てはまる版に置き換わります。
3. 動いている amux のサーバーは古い版のままなので、`amux kill-server` で止めてから `amux` を起動し直します。

`amux kill-server` を実行すると、カードで開いている会話とシェルも終了します。
Claude Code の会話は、カードから `claude --resume` で続きを再開できます。
TODO・プロジェクト・設定は `~/.local/state/amux/` と `~/.config/amux/` に残るので、更新しても消えません。

スニペットごとのエージェント・モデル・effort より前の版は、エージェントを選んだスニペットを読めません。
前の版でスニペットを追加・直す・消すと、エージェントを選んだスニペットは本文ごと `settings.json` から消えます。
版を戻すときは、次の手順で、前の版で加えた変更と消えたスニペットの両方を残せます。

1. 前の版に戻す前に amux のサーバーを止め、`~/.config/amux/settings.json` の写しを取ります。
2. 新しい版に戻す前にもサーバーを止め、前の版で使った `settings.json` を別の名前でコピーします。
   元の `settings.json` はその場所に残します。
3. 新しい版に戻したら、サーバーを起動する前に現在の `settings.json` を開きます。
   現在の `snippets` 配列はそのまま残し、最初に取った写しから、消えた設定付きスニペットだけを配列に追加します。
   設定付きスニペットは `text` と `agent` を持つオブジェクトです。
   文字列のスニペットは戻さず、前の版での追加・変更・削除を残します。

写しでファイル全体や `snippets` 配列を置き換えると、前の版で加えた変更が失われます。

必要なツールの版や、手でビルドする手順は [docs/build.md](docs/build.md) にあります。

## 使い方

```sh
amux                             # 看板を開く（amux-todo と amux-github も一緒に起動する）
amux project add ~/Code/myrepo   # フォルダをプロジェクトとして登録する
amux todo add "牛乳を買う"        # プロジェクトなしの TODO を足す（--project で指定もできる）
amux todo due 12 2026-12-24      # TODO に期日を付ける（--clear で外す、add の --due でも付く）
```

初めて起動すると、入っているエージェントの確認と、Claude Code・Codex の履歴にあるフォルダからのプロジェクトの取り込みを案内します。

### 主なキー

amux には tmux のプレフィックスキーがありません。
キーは看板か、右に出ているカードの会話のどちらかに届きます。

| キー | 操作 |
|---|---|
| `j` / `k` | カードの上下。右の欄がそのカードの会話に変わる |
| `h` / `l`・`Tab` | 列の移動 |
| `]` / `[` | 次・前のプロジェクトへ移る（ホームは最初のプロジェクトの前） |
| `P` | フォルダを入れてプロジェクトを登録する |
| `a` | TODO を足す |
| `A` | TODO を足し、既定のエージェントで会話をすぐ開く。最初の依頼から TODO の名前を付ける |
| `Space` | TODO の状態を 未着手 → 作業中 → 完了 と回す |
| `Enter` | カードの会話に入る。会話が無いときは、スニペットがあれば選ぶダイアログを出し、無ければシェルに入る（シェルも無ければ新しい会話を始める） |
| `m` | カードの操作ダイアログ（新しい会話・過去の会話・シェル・Approve／マージ／クローズ） |
| `o` | 選んだ Issue・PR の GitHub のページをブラウザで開く |
| `r` | 今のプロジェクトの GitHub の状態を読み込み直す |
| `,` | 設定画面（テーマ・幅・既定のエージェント・プロジェクト・スケジュール・スニペット） |
| `q` | 画面を閉じる（デタッチ）。会話は動き続け、次に `amux` を起動すると戻る |

会話の中から看板へ戻るときは `Ctrl+]`・`Ctrl+q`・`Alt+q` を押します。
ダイアログ・設定画面を含む詳しい操作は [docs/poc.md](docs/poc.md) にまとめています。

### エージェントから使う（CLI・MCP）

カード・会話・プロジェクト・スケジュールは、コマンドからも扱えます。
`--json` を付けると JSON で返します。

```sh
amux help                                   # コマンドの一覧
amux session list --project myrepo         # カードの会話の一覧
echo "この Issue を実装して" | amux session start --project myrepo --about issue:12 --message-stdin
echo "依存を点検する" | amux schedule create --name 依存の点検 --daily 08:00 --project myrepo --prompt-stdin
```

同じコマンドを MCP のツールとしても出しています（`session start` は `session_start`）。

```sh
claude mcp add amux -- amux mcp             # Claude Code
claude mcp add amux -- ssh <host> amux mcp  # 別のマシンの amux を使う
```

Codex では `~/.codex/config.toml` に次を書きます。

```toml
[mcp_servers.amux]
command = "amux"
args = ["mcp"]
```

## 設定とデータの置き場所

| ファイル | 中身 |
|---|---|
| `~/.config/amux/settings.json` | キー・テーマ・TODO 欄の幅・既定のエージェント・スニペット。設定画面で変えるとすぐ保存される。手で直したら `amux reload-settings` で読み直す |
| `~/.config/amux/schedules.json` | スケジュール。無ければひな形を書き出す |
| `~/.config/amux/themes/*.json` | 自分で足すテーマ（組み込みのテーマもある） |
| `~/.local/state/amux/todo.db` | TODO とプロジェクト |
| `~/.local/state/amux/github.db` | GitHub の写し（消しても取り直せる） |

## ライセンス

amux で足した部分は MIT です（[LICENSE](LICENSE)）。
tmux から引き継いだ部分は tmux の ISC ライセンスです（[COPYING](COPYING)）。
`src/compat/` など、冒頭に別の表示があるファイルはその表示に従います。
tmux 本体の説明は [README](README) にあります。
