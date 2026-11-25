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
```

amux は、自分と同じフォルダか `PATH` から `amux-todo` と `amux-github` を探して起動します。
3つを `PATH` の通った同じフォルダに置きます。

```sh
make install                     # amux が入る
install -m 755 todo-server/target/release/amux-todo github-server/target/release/amux-github "$(dirname "$(command -v amux)")"
```

## 使い方

```sh
amux                              # amux-todo と amux-github も一緒に起動する
amux project add ~/Code/myrepo   # プロジェクトを登録すると、そのフォルダのセッションができる
```

プロジェクトを登録してあれば、`amux` はプロジェクト行の最初のプロジェクトを開いて始まります。

画面は上から、ヘッダー行（`amux v0.1.0`）、プロジェクト行、TODO 欄（左 2/3）と、選んだカードのウィンドウ（右 1/3）、ステータス行です。
ステータス行の先頭には、キーが届いている先を `board`（TODO 欄）か `shell`（右のウィンドウ）の札で出し、続けてそこで使えるキーを出します。
キーが届いている区画は、テーマの強調の色の線で囲みます。TODO 欄では選んでいる列の左右の線と上の線、右のウィンドウに入っているときは TODO 欄との区切り線と右の欄の見出しです。

| キー（TODO 欄） | 操作 |
|---|---|
| `j` / `k` | カードの上下。右の欄がそのカードのウィンドウに変わる（無ければカードの中身を出す） |
| `h` / `l`・`Tab` | 列の移動（TODO・実装・レビュー・承認済み） |
| `a` | TODO を足す |
| `Space` | TODO の状態を 未着手 → 作業中 → 完了 と回す |
| `Enter` | そのカードの Claude Code を開いて入る（あればそこへ入る）。PR のカードは、紐づく Issue のウィンドウも使う |
| `m` | 選んだカードの操作画面を開く（下の表） |
| `,` | 設定画面を開く（下の表） |
| `P` | フォルダを入れてプロジェクトを登録する |
| `]` / `[` | プロジェクト行の次・前のプロジェクトへ移る（端では反対の端へ回る） |
| `q` | amux の画面を閉じる（デタッチ）。セッションと Claude Code は動き続け、次に `amux` を起動すると戻る |

`m` の操作画面では、左の TODO 欄が選んだカードの操作メニューに変わり、右の欄にはそのカードの会話が出ます（表示だけ）。

| キー（操作画面） | 操作 |
|---|---|
| `j` / `k` | 行の上下。会話の行では、右の欄がその会話に変わる |
| `Enter` | 選んだ行を実行する。会話の行ではその会話に入る |
| `l` | 会話の行で、その会話に入る |
| `m` / `c` / `a` | GitHub のカードのマージ・クローズ・Approve |
| `1`〜`5` / `0` | GitHub のカードの状態をその列の状態に変える。`0` は GitHub に任せる |
| `n` | 新しい会話（Claude Code）を始めて入る |
| `s` | プロジェクトのフォルダでシェルを開いて入る |
| `Esc` | TODO 欄の看板へ戻る（同じカードを選んだまま） |

会話の行は、そのカードの Claude Code とシェルを新しい順に並べます。PR のカードは、紐づく Issue の会話も並べます。
マージ・クローズ・Approve と状態を選ぶと、看板へ戻ります。
操作画面から入った会話で `Ctrl+]`・`Ctrl+q`・`Alt+q` を押すと、操作画面の同じ行へ戻ります。

amux には tmux のプレフィックスキーがありません。
キーは TODO 欄の操作か、カードのウィンドウ（Claude Code）のどちらかに届き、`Ctrl+b` もウィンドウの中のプログラムへ渡ります。
ウィンドウの出力をさかのぼるときは、マウスのホイールを上へ回すとコピーモードに入ります。
Claude Code の中では `Ctrl+]`・`Ctrl+q`・`Alt+q` で TODO 欄へ戻ります。
カードが看板から消えると、そのウィンドウも閉じます（入力中なら、TODO 欄へ戻ったときに閉じます）。
キーと TODO 欄の幅は `~/.config/amux/settings.json` で変え、`amux reload-settings` で読み直します。

`,` の設定画面では、左の TODO 欄が左に分類、右にその分類の行の2段に変わります。
左で `j`/`k` を押すと分類が変わり、`l`・`Enter` で右の行へ移り、`h` で左へ戻ります。`Esc` で看板へ戻ります。
右の行で `Enter` を押すと、その場で値が変わってすぐ保存され、`reload-settings` をしなくても画面に出ます。

| 分類 | 右の行で変えられるもの |
|---|---|
| 表示 | テーマ（`terminal` と `themes/` のファイルを順に回す）、TODO 欄の幅（50・60・67・75・85% を回す）。`settings.json` に保存する |
| プロジェクト | プロジェクト行の並び順（`J` で下へ、`K` で上へ）。`d` で一覧から外し、その会話を閉じる（フォルダは消さない）。`amux project add` で同じフォルダを足すと戻る |
| スケジュール | `schedules.json` のスケジュールの ON・OFF。名前ときっかけも出す |
| ショートカットキー | 場面ごとの操作とキーの一覧（見るだけ） |

保存すると、ファイルの中のキーは名前の順に並び直します。

GitHub の列は、プロジェクトのフォルダの `git remote` の `origin` を60秒おきに確かめて出します。
Claude Code の返答が終わったときは、待たずにすぐ確かめます。

## 置き場所

- TODO とプロジェクト: `~/.local/state/amux/todo.db`
- GitHub の写し: `~/.local/state/amux/github.db`（消しても取り直せる）
- ソケット: `amux-todo` は amux と同じフォルダ（`${TMUX_TMPDIR:-/tmp}/amux-<UID>/todo.sock`）、`amux-github` は `~/.local/state/amux/github.sock`
