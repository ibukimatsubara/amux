# amux を試す（PoC）

wodker の看板（TODO・Issue・PR）と Claude Code を、amux の上で使うまでの手順です。

## 要るもの

- C のビルド: autoconf・automake・pkg-config・bison（または yacc）・libevent・ncurses
  - macOS は `brew install autoconf automake pkg-config bison libevent ncurses`
- Rust（`cargo`）
- `gh`（GitHub にログイン済み。`gh auth status` で確かめる）
- `claude`（Claude Code。TODO から開くときに使う）

## ビルドと配置

```sh
sh autogen.sh && ./configure && make
# macOS（Homebrew）では次のように configure する
# PKG_CONFIG_PATH=$(brew --prefix libevent)/lib/pkgconfig:$(brew --prefix ncurses)/lib/pkgconfig ./configure --disable-jemalloc
(cd todo-server && cargo build --release)
(cd github-server && cargo build --release)
(cd decide-server && cargo build --release)
```

amux は、自分と同じフォルダか `PATH` から `amux-todo`・`amux-github`・`amux-decide` を探して起動します。
`amux-decide` は判断キューです。構成・DB・受け渡しは [decide-server.png](decide-server.png)（元の図は [decide-server.excalidraw](decide-server.excalidraw)）にまとめています。
4つを `PATH` の通った同じフォルダに置きます。

```sh
make install                     # amux が入る
install -m 755 todo-server/target/release/amux-todo github-server/target/release/amux-github decide-server/target/release/amux-decide "$(dirname "$(command -v amux)")"
```

### 外のエージェントへ知らせる（webhook）

`~/.config/amux/settings.json` の `decide.hooks` に URL を並べると、次のときに `amux-decide` がその URL へ JSON を POST します。
Muse・Grok Bot などが、状態を読みに行かなくても判断待ちに気づけるようにするためのものです。
送るのは1回だけで、失敗しても送り直しません。
URL は `http://` だけに対応します（`https://` には送れません）。

```json
{"decide": {"hooks": ["http://<Muse の受け口>"]}}
```

| `event` | 送るとき | ほかの中身 |
| --- | --- | --- |
| `decision` | `amux-decide ask` で判断のカードが出たとき | カード全体と、答えを返す `url` |
| `session_needs_confirmation` | カードの会話が確認待ちになったとき | `session`（API の会話一覧と同じ形。`ai.session_id` で会話を操作できる） |
| `session_done` | カードの会話が返答済みになったとき | `session`（同上） |
| `review_decision` | PR が `!判断待ち` になったとき（レビューが人の判断を求めたとき、またはスケジュールの修正回数が上限に達したとき） | `project`（`id`・`name`）と `about`（`kind`・`number`・`title`） |

`decision` 以外の3つには、知らせた amux server のソケット（`server_socket`）も付けます。amux server を複数動かすと会話の id が重なるためです。
スケジュールが始めた会話の確認待ち・返答済みは送りません。結果は `review_decision` で分かるためです。
amux を起動した時点ですでに判断待ちの PR と、判断待ちの状態で新しく現れた PR も送りません。

## 使い方

```sh
amux                              # amux-todo と amux-github も一緒に起動する
amux project add ~/Code/myrepo   # プロジェクトを登録すると、そのフォルダのセッションができる
amux todo add "牛乳を買う"         # プロジェクトなしの TODO を足す（--project で指定もできる）
```

`amux` は、起動するたびにホームを開いて始まります。
ホームはプロジェクト行の左端の `0 ホーム` で、`]` / `[` でプロジェクトの看板へ移ります。
ホームの列は左から次の4つで、右の欄は看板と同じく選んだカードの会話です。

| 列 | 出すカード |
|---|---|
| TODO（プロジェクトなし） | どのプロジェクトにも入っていない TODO（すべて） |
| TODO | 全プロジェクトの TODO のうち、会話が確認待ちか返答済みのもの |
| Issue | 全プロジェクトの実装の列（Issue と draft の PR）のうち、会話が確認待ちか返答済みのもの |
| レビュー | 全プロジェクトのレビューの列の PR のうち、会話が確認待ちか返答済みのもの |

右の3列には、AI が作業中のカードと完了したカードは出しません。
カードの1行目は、確認待ち（`?`）か返答済み（`✓`）の印とプロジェクト名（Issue・PR は `#番号` も）で、2行目はタイトルです。
新しく確認待ちか返答済みになったカードほど上に並びます。
ホームで `a` を押すと、プロジェクトなしの TODO を足します。その会話はホームのフォルダ（`~`）で始まります。
プロジェクトなしの TODO は、`m` のダイアログの `プロジェクトへ移す` でプロジェクトへ移せます。開いている会話も一緒に移ります。

画面は上から、ヘッダー行（`amux v0.1.0`）、プロジェクト行、TODO 欄（左 2/3）と、選んだカードのウィンドウ（右 1/3）、ステータス行です。
ステータス行の先頭には、キーが届いている先を `board`（TODO 欄）・`home`（ホーム）か `shell`（右のウィンドウ）の札で出し、続けてそこで使えるキーを出します。
キーが届いている区画は、テーマの強調の色の線で囲みます。TODO 欄では選んでいる列の左右と上下の線、右のウィンドウに入っているときは TODO 欄との区切り線と右の欄の見出しです。

| キー（TODO 欄） | 操作 |
|---|---|
| `j` / `k` | カードの上下。右の欄がそのカードのウィンドウに変わる（無ければカードの中身を出す） |
| `h` / `l`・`Tab` | 列の移動（TODO・実装・レビュー・承認済み） |
| `a` | TODO を足す（ホームではプロジェクトなしの TODO） |
| `A` | 指示待ちの TODO を足し（ホームではプロジェクトなしの TODO）、既定のエージェントでその会話を開いて入る。最初の依頼で TODO の名前が付き（Antigravity CLI では付かず `指示待ち` のまま）、依頼せずに閉じると TODO を消す |
| `Space` | TODO の状態を 未着手 → 作業中 → 完了 と回す |
| `Enter` | そのカードの会話を開いて入る（あればそこへ入る）。無ければ settings.json の `agent` のエージェントで新しい会話を始める。PR のカードは、紐づく Issue のウィンドウも使う。スニペットを登録していると、先に選ぶダイアログを出す（下の説明） |
| `f` | 看板を消してそのカードの会話を全幅で開いて入る（無ければ `Enter` と同じく新しい会話を始める）。戻ると元の分割に戻る。スニペットを登録していても選ぶダイアログは出さない |
| `m` | 選んだカードの操作ダイアログを開く（下の表） |
| `,` | 設定画面を開く（下の表） |
| `P` | フォルダを入れてプロジェクトを登録する |
| `]` / `[` | プロジェクト行の次・前へ移る。ホームは最初のプロジェクトの前で、端では反対の端へ回る |
| `q` | amux の画面を閉じる（デタッチ）。セッションと Claude Code は動き続け、次に `amux` を起動すると戻る |

スニペット（よく送る指示の定型文）を設定画面で登録していると、`Enter` で画面の中央に選ぶダイアログが開きます。
先頭の行は、カードに開いている会話があれば `会話を開く`、無ければ `新規チャット` で、選ぶとその会話に入るか新しい会話を始めます（シェルのウィンドウには入りません）。
続く行はスニペットで、選ぶとその文字列をカードの開いている会話に入力して送ります。会話が無ければ、そのスニペットを最初の依頼にして `agent` のエージェントで会話を始めます。
スニペットを送ったあとも、キーは看板に残ります。
スニペットが1件も無いときは、ダイアログを出さずに今までどおり会話を開きます。

`m` を押すと、画面全体の中央に、看板に重ねてダイアログが開きます。色は看板と同じテーマの色です。
枠の見出しはカードの名前（Issue・PR は `#番号 タイトル`）で、その下にカードの列と状態、`新しい会話を始める`、`シェルを開く` が並びます。
`新しい会話を始める` は settings.json の `agent` のエージェントで始めます。
続く `会話` には、そのカードの会話を新しい順に並べます。Claude Code の会話は最初の依頼を受けた時点から amux-todo が覚え、終わった会話も並んで、選ぶと `claude --resume` で続きから再開します。依頼を送らずに終えた会話は残りません。Codex・Pi・dsh-tui・Antigravity CLI（`agy`）の会話は、開いている間だけ並びます。
会話の名前は最初に送った依頼の1行目で、開いている会話には 作業中・確認待ち・返答済み を出します。
`amux session start`（MCP の `session_start`）で始めた会話には、開いている間、誰が始めたかを `--by` の名前で `by Muse` のように出し、`--by` が無ければ `by CLI` と出します。看板から始めた会話には出しません。
新しい5件のあとに `すべての会話（N件）…` があり、選ぶとすべての会話を並べ直して開きます。PR のカードは、紐づく Issue の会話も並べます。
Issue・PR のカードは、最後の `操作` に Approve・マージ・クローズ（Issue はクローズだけ）とその列の状態が並びます。

| キー（ダイアログ） | 操作 |
|---|---|
| `j` / `k` | 行の上下 |
| `Enter` | 選んだ行を実行する。会話の行ではその会話に入る（終わった会話は再開する） |
| `P` | ダイアログを閉じてプロジェクトの選択を開く |
| `Esc` / `q` | 閉じて看板へ戻る（同じカードを選んだまま） |

amux には tmux のプレフィックスキーがありません。
キーは TODO 欄の操作か、カードのウィンドウ（Claude Code）のどちらかに届き、`Ctrl+b` もウィンドウの中のプログラムへ渡ります。
ウィンドウの出力をさかのぼるときは、マウスのホイールを上へ回すとコピーモードに入ります。
Claude Code の中では `Ctrl+]`・`Ctrl+q`・`Alt+q` で TODO 欄へ戻ります。
カードが看板から消えると、そのウィンドウも閉じます（入力中なら、TODO 欄へ戻ったときに閉じます）。
完了した TODO は、完了から6時間たつと看板に出なくなります。プロジェクトごとに、完了した TODO は新しく完了したものから10件まで出します。どちらも設定画面の「表示」で変えられ、隠した TODO のウィンドウは閉じません。
キーと TODO 欄の幅は `~/.config/amux/settings.json` で変え、`amux reload-settings` で読み直します。

`,` の設定画面では、左の TODO 欄が左に分類、右にその分類の行の2段に変わります。
左で `j`/`k` を押すと分類が変わり、`l`・`Enter` で右の行へ移り、`h` で左へ戻ります。`Esc` で看板へ戻ります。
右の行で `Enter` を押すと、その場で値が変わってすぐ保存され、`reload-settings` をしなくても画面に出ます。
スケジュールでは、`e` で選んだ行のスケジュールを、`a` で新しいスケジュールを `$EDITOR` で編集します。エディタを何も変えずに閉じたときや 0 以外で終わったときは保存しません。名前・きっかけ・prompt が欠けた編集も保存せず、理由と、編集内容を残した一時ファイルのパスを出します。
`schedules.json` のスケジュールには `agent`（`claude`・`codex`・`pi`）と `model` を書けます。`agent` を省くと Claude Code、`model` を省くとそのエージェントの既定のモデルで動きます。

| 分類 | 右の行で変えられるもの |
|---|---|
| 表示 | テーマ（`terminal` と `themes/` のファイルを順に回す）、TODO 欄の幅（50・60・67・75・85% を回す）、既定のエージェント（Claude Code・Codex・Pi・dsh-tui・Antigravity CLI を回す）、完了した TODO を隠すまでの時間（1・6・12・24・48時間・隠さない を回す、`todo_done_hours`）、出す完了の数（5・10・20・50件・すべて を回す、`todo_done_limit`）、カードのタイトルの行数（1・2・3行を回す。既定は1行で、長いタイトルはその行数まで折り返し、収まらない分は最後の行で切る）。`settings.json` に保存する |
| プロジェクト | プロジェクト行の並び順（`J` で下へ、`K` で上へ）。`d` で一覧から外し、その会話を閉じる（フォルダは消さない）。`amux project add` で同じフォルダを足すと戻る |
| スケジュール | `schedules.json` のスケジュールの ON・OFF（`Enter`）。各スケジュールの下の行は今いるプロジェクトの ON・OFF で、`Enter` でそのプロジェクトを `projects` に足す・外す（動くのは両方が ON のとき）。その下のエージェントとモデルの行は、`Enter` で Claude Code・Codex・Pi とそのモデル（既定を含む）から選ぶ。エージェントを変えるとモデルは既定に戻る。`e` で選んだスケジュールを、`a` で新しいスケジュールを `$EDITOR` で編集する。名前ときっかけも出す |
| スニペット | `Enter` で送る定型文（`snippets`）。`a` で足し、`Enter` で選んだ行の文字を直し、`d` で消す。`settings.json` に保存する。改行を含むスニペットは、この一覧と `Enter` の選択肢では改行を `⏎` で出す |
| ショートカットキー | 場面ごとの操作とキーの一覧（見るだけ） |

保存すると、ファイルの中のキーは名前の順に並び直します。

GitHub の列は、プロジェクトのフォルダの `git remote` の `origin` を60秒おきに確かめて出します。
Claude Code の返答が終わったときは、待たずにすぐ確かめます。

## 置き場所

- TODO とプロジェクト: `~/.local/state/amux/todo.db`
- GitHub の写し: `~/.local/state/amux/github.db`（消しても取り直せる）
- ソケット: `amux-todo` は amux と同じフォルダ（`${TMUX_TMPDIR:-/tmp}/amux-<UID>/todo.sock`）、`amux-github` は `~/.local/state/amux/github.sock`
