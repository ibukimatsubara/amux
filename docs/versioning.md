# バージョンの付け方

amux のバージョンは [Semantic Versioning 2.0.0](https://semver.org/lang/ja/)（`MAJOR.MINOR.PATCH`）で付ける。
番号は amux 独自のもので、元にした tmux のバージョン（3.8 など）とは連動しない。

## 番号の上げ方

| 上げる番号 | どんな変更のとき |
| --- | --- |
| MAJOR | 利用者の手元の設定・データ・使い方が、そのままでは動かなくなる変更 |
| MINOR | 互換性を保ったままの機能追加 |
| PATCH | 互換性を保ったままの不具合修正 |

「互換性」の対象は次のものとする。

- コマンド・オプション・キー操作
- 設定ファイルの書式
- `~/.local/state/amux/` に保存するデータ（TODO・会話の一覧など）

初回リリースは `0.1.0` とする。
`1.0.0` までは、互換性を壊す変更でも MINOR を上げる（semver の 0.x の扱い）。

## タグ

タグは `v` を付けた `v0.1.0` の形にする。
このリポジトリには tmux 本家のタグ（`3.8` など、`v` なし）が入っているので、`v` を付けて区別する。

## ブランチ

| ブランチ | 役割 |
| --- | --- |
| `develop` | 既定ブランチ。作業ブランチは `develop` から切り、PR も `develop` へ出す |
| `main` | リリースするブランチ。リリースのときだけ `develop` をマージし、タグはここに打つ |

## リリースの手順

1. `configure.ac` の `AMUX_VERSION=` の行を新しいバージョンにする。
2. `CHANGELOG.md` の「未リリース」を新しいバージョンの見出しに変え、日付と元にした tmux のコミットを書く。
3. その変更を `develop` にマージし、`develop` を `main` にマージする。
4. 公開リポジトリ `ibukimatsubara/amux` に、リリースするコミットへ注釈付きタグを打って push する。

   ```sh
   git tag -a v0.1.0 -m "amux 0.1.0"
   git push https://github.com/ibukimatsubara/amux v0.1.0
   ```

5. Release を手で作る。

   ```sh
   sh tools/release.sh v0.1.0
   ```

Release は GitHub Actions では作らず、本人が `tools/release.sh` で作る。
スクリプトは `gh` で公開リポジトリだけを操作するので、どの clone から実行してもよい。
Release の本文は、タグの時点の `CHANGELOG.md` のそのバージョンの節になる。
次のときは、Release を作らずに失敗する。

- タグと `configure.ac` の `AMUX_VERSION` が違う。
- `CHANGELOG.md` にそのバージョンの節がない。
- タグが公開リポジトリに push されていない。

失敗したら直してから、タグを消して打ち直す。

```sh
git push https://github.com/ibukimatsubara/amux :refs/tags/v0.1.0
git tag -d v0.1.0
```

`amux -V` は `amux 0.1.0 (tmux next-3.9)` のように、amux のバージョンと元にした tmux のバージョンを出す。
`#{version}` と `TERM_PROGRAM_VERSION` は tmux のバージョンのままにしている。
tmux.conf やプラグインが、tmux のバージョンで分岐するためである。

## チャネル

利用者は、入れる版を `latest` と `stable` の2つのチャネルから選べる（[build.md](build.md#installsh-で入れる) の `install.sh`）。
意味は Claude Code の `autoUpdatesChannel` に合わせている。

| チャネル | 指す版 |
| --- | --- |
| `latest` | pre-release でない、いちばん新しい Release |
| `stable` | 公開から7日以上たった、pre-release でない、いちばん新しい Release |

どちらも同じ名前の git タグで、`tools/release.sh` が付け替える。
Release を作ったときは、続けて自動で付け替える。
それ以外のとき（公開から7日たって `stable` を進める、Release を pre-release に変えた・消した）は、手で付け替える。

```sh
sh tools/release.sh channels
```

選び方は `tools/channels.sh` にある。

不具合が見つかった版は、GitHub でその Release を pre-release に変え、`sh tools/release.sh channels` を実行する。
すると両方のチャネルから外れ、1つ前の版に戻る。
当てはまる版がないチャネルは、タグを消す。
そのため、最初の Release から7日たって `sh tools/release.sh channels` を実行するまでは `stable` のタグがなく、`install.sh stable` は失敗する。
直した版を出したら、通常どおりタグを打つ。

`latest`・`stable` のタグは動くので、clone した repo で `git fetch --tags` が `would clobber existing tag` で拒まれることがある。
そのときは `git fetch --tags --force` を実行する。
