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

## リリースの手順

1. `configure.ac` の `AMUX_VERSION=` の行を新しいバージョンにする。
2. `CHANGELOG.md` の「未リリース」を新しいバージョンの見出しに変え、日付と元にした tmux のコミットを書く。
3. その変更を master にマージする。
4. マージ後の master に注釈付きタグを打って push する。

   ```sh
   git tag -a v0.1.0 -m "amux 0.1.0"
   git push origin v0.1.0
   ```

タグを push すると、`.github/workflows/release.yml` が GitHub の Release を作る。
Release の本文は、`CHANGELOG.md` のそのバージョンの節になる。
次のときは、Release を作らずに失敗する。

- タグと `configure.ac` の `AMUX_VERSION` が違う。
- `CHANGELOG.md` にそのバージョンの節がない。
- ビルドが通らない。

失敗したら、直して master にマージし、タグを消してから打ち直す。

```sh
git push origin :refs/tags/v0.1.0
git tag -d v0.1.0
```

`amux -V` は `amux 0.1.0 (tmux next-3.9)` のように、amux のバージョンと元にした tmux のバージョンを出す。
`#{version}` と `TERM_PROGRAM_VERSION` は tmux のバージョンのままにしている。
tmux.conf やプラグインが、tmux のバージョンで分岐するためである。
