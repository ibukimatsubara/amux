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

画面は上から、ヘッダー行（`amux v0.1.0`）、プロジェクト行、TODO 欄（左 2/3）と、選んだカードのウィンドウ（右 1/3）、空のステータス行です。

| キー（TODO 欄） | 操作 |
|---|---|
| `j` / `k` | カードの上下。右の欄がそのカードのウィンドウに変わる（無ければカードの中身を出す） |
| `h` / `l`・`Tab` | 列の移動（TODO・実装・レビュー・承認済み） |
| `a` | TODO を足す |
| `Space` | TODO の状態を 未着手 → 作業中 → 完了 と回す |
| `Enter` | そのカードの Claude Code を開いて入る（あればそこへ入る）。PR のカードは、紐づく Issue のウィンドウも使う |
| `m` | GitHub のカードのマージ・クローズ・Approve |
| `P` | フォルダを入れてプロジェクトを登録する |
| `]` / `[` | プロジェクト行の次・前のプロジェクトへ移る（端では反対の端へ回る） |
| `q` | amux の画面を閉じる（デタッチ）。セッションと Claude Code は動き続け、次に `amux` を起動すると戻る |

amux には tmux のプレフィックスキーがありません。
キーは TODO 欄の操作か、カードのウィンドウ（Claude Code）のどちらかに届き、`Ctrl+b` もウィンドウの中のプログラムへ渡ります。
ウィンドウの出力をさかのぼるときは、マウスのホイールを上へ回すとコピーモードに入ります。
Claude Code の中では `Ctrl+]`・`Ctrl+q`・`Alt+q` で TODO 欄へ戻ります。
カードが看板から消えると、そのウィンドウも閉じます（入力中なら、TODO 欄へ戻ったときに閉じます）。
キーと TODO 欄の幅は `~/.config/amux/settings.json` で変え、`amux reload-settings` で読み直します。

GitHub の列は、プロジェクトのフォルダの `git remote` の `origin` を60秒おきに確かめて出します。
Claude Code の返答が終わったときは、待たずにすぐ確かめます。

## 置き場所

- TODO とプロジェクト: `~/.local/state/amux/todo.db`
- GitHub の写し: `~/.local/state/amux/github.db`（消しても取り直せる）
- ソケット: `amux-todo` は amux と同じフォルダ（`${TMUX_TMPDIR:-/tmp}/amux-<UID>/todo.sock`）、`amux-github` は `~/.local/state/amux/github.sock`
