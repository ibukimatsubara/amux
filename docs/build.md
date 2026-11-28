# amux をソースからビルドする

amux は4つのプログラムでできています。

| プログラム | 言語 | ソース | 役割 |
|---|---|---|---|
| `amux` | C | リポジトリのルート | 端末の画面と看板。tmux のフォーク |
| `amux-todo` | Rust | `todo-server/` | TODO・プロジェクト・会話を `~/.local/state/amux/todo.db` に持つ |
| `amux-github` | Rust | `github-server/` | `gh` のログイン情報で GitHub API から Issue・PR を取り、`~/.local/state/amux/github.db` に写す |
| `amux-decide` | Rust | `decide-server/` | エージェントの判断待ちを `~/.local/state/amux/decide.db` に持ち、スマホで答える画面を出す |

`amux` は起動すると、自分と同じフォルダか `PATH` から `amux-todo`・`amux-github`・`amux-decide` を探して起動します。
見つからないと、看板の TODO と GitHub の列が空のままになり、判断キューも使えません。
4つとも作り、同じフォルダに置いてください。

## 必要なもの

| ツール | 確かめた版 | 使う場面 |
|---|---|---|
| C コンパイラ（gcc か clang）と make | gcc 13.3、GNU make 4.3 | `amux` のビルド |
| autoconf | 2.71 | `autogen.sh`（`configure` を作る） |
| automake | 1.16.5 | `autogen.sh` |
| pkg-config | 1.8.1 | `configure` がライブラリを探す |
| bison（または yacc） | 3.8.2 | `cmd-parse.y` の変換 |
| libevent（開発用ヘッダー込み） | 2.1.12 | `amux` が使う。2.x が要る |
| ncurses（開発用ヘッダー込み） | 6.4 | `amux` が使う |
| Rust（`rustc`・`cargo`） | 1.88.0 | `amux-todo`・`amux-github`・`amux-decide` のビルド。1.88 より古いと依存の crate がビルドできない |

「確かめた版」は、Ubuntu 24.04 の空のコンテナでこの手順を最後まで通したときの版です。
Rust の依存は `Cargo.lock` で固定していて、SQLite は `rusqlite` の `bundled` で一緒にビルドするので、システムの SQLite は要りません。

### Ubuntu / Debian

```sh
sudo apt-get install -y autoconf automake bison build-essential pkg-config \
    libevent-dev libncurses-dev curl git
```

Rust は [rustup](https://rustup.rs) で入れます。
ディストリビューションの `cargo` は古いことがあるので、`rustc --version` が 1.88 以上かを確かめてください。

```sh
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh
. "$HOME/.cargo/env"
```

### macOS（Homebrew）

```sh
brew install autoconf automake pkg-config bison libevent ncurses utf8proc
```

Rust は Linux と同じく rustup で入れます。
macOS の手順は `configure` の指定（下の「ビルド」）を含めて、空の環境ではまだ通していません。

## install.sh で入れる

上の「必要なもの」を入れたあと、`install.sh` を使うと、ビルドと配置をまとめて行えます。
引数には、入れる版を `latest`・`stable`・`v0.1.0` のどれかで渡します（省くと `latest`）。
`latest` と `stable` の意味は [versioning.md](versioning.md#チャネル) にあります。
`stable` は、最初の Release から7日たつと選べるようになります。

```sh
curl -fsSL https://raw.githubusercontent.com/ibukimatsubara/amux/master/install.sh | sh -s -- latest
```

`install.sh` は、指定した版を一時フォルダに clone し、下の「ビルド」「配置」と同じ手順で4つのプログラムを `~/.local/bin` に入れます。
入れる場所は `PREFIX`（既定は `~/.local`）で変えられます。
更新するときも、同じコマンドを実行し直します。
新しい版は、動いている amux のサーバーを `amux kill-server` で止め、起動し直すと使われます。

## ビルド

リポジトリのルートで実行します。

```sh
git clone https://github.com/ibukimatsubara/amux.git
cd amux

sh autogen.sh
./configure --prefix="$HOME/.local"
make -j"$(getconf _NPROCESSORS_ONLN)"

(cd todo-server && cargo build --release --locked)
(cd github-server && cargo build --release --locked)
(cd decide-server && cargo build --release --locked)
```

macOS（Homebrew）では、`configure` を次のように実行します。

```sh
PKG_CONFIG_PATH="$(brew --prefix libevent)/lib/pkgconfig:$(brew --prefix ncurses)/lib/pkgconfig" \
    ./configure --prefix="$HOME/.local" --disable-jemalloc
```

`--prefix` を省くと `/usr/local` に入り、次の `make install` に `sudo` が要ります。
`configure` は本体を `tmux` ではなく `amux` という名前で入れるように設定します（`--program-prefix` などを指定したときはそちらに従います）。

## 配置

`make install` で `amux` を入れ、同じフォルダに Rust の3つを置きます。

```sh
make install
install -m 755 todo-server/target/release/amux-todo \
    github-server/target/release/amux-github \
    decide-server/target/release/amux-decide "$HOME/.local/bin/"
```

`$HOME/.local/bin` が `PATH` に入っていれば、`amux` で起動できます。
起動すると、`amux-todo serve`・`amux-github serve`・`amux-decide serve` のプロセスが一緒に立ち上がります。

## 動かすときに使うコマンド

ビルドには要りませんが、amux は動いている間に次のコマンドを呼びます。

| コマンド | 呼ぶもの | 無いとき |
|---|---|---|
| `gh` 2.81 以上（`gh auth login` 済み） | `amux-github` | GitHub の列に Issue・PR が出ない。2.81 より古いと、エラーを出さずに列が空になる（Ubuntu 24.04 の apt の gh は 2.45 系） |
| `git` | `amux-github` | プロジェクトの GitHub のリポジトリが分からない |
| `claude`・`codex`・`pi`・`dsh-tui`・`agy` | `amux` | カードから、そのエージェントの会話を開けない。使うものだけあればよい |
| `claude`・`codex` | `amux-todo` | 会話のタイトルが付かない。`codex` が無いと使用量も出ない |
| `pi` | `amux` | 設定画面のモデル一覧に Pi のモデルが出ない |
| `xdg-open`（macOS は `open`） | `amux` | カードの Issue・PR をブラウザで開けない |

## テスト

Rust の3つは、それぞれのフォルダで `cargo test` を実行します。
`todo-server` のテストは `python3` を使います。

```sh
(cd todo-server && cargo test --locked)
(cd github-server && cargo test --locked)
(cd decide-server && cargo test --locked)
```

`todo-server` のテストは、終わったあとも `amux-todo serve` のプロセスを残します。
出力を `| grep` などのパイプにつなぐと、残ったプロセスがパイプを開いたままにするので、コマンドが終わりません。
出力はファイルに書き出してから読んでください。

`regress/` のテストは、`amux` と3つの Rust のプログラムをビルドしたあと、`regress/` で `make` を実行します。
多くのテストが `python3` を使います。
テストは `../todo-server/target/`・`../github-server/target/`・`../decide-server/target/` の `release` か `debug` から、`amux-todo`・`amux-github`・`amux-decide` を探します。
