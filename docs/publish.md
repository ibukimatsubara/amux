# 公開版のリポジトリを作る

開発に使っている今のリポジトリは非公開のまま残し、整えた `master` と tmux 本家のタグだけを、新しく作った空のリポジトリへ push して公開します。
今のリポジトリをそのまま public にしないのは、履歴を書き換えても PR の `refs/pull/*/head` に古いコミットが残り、自分では消せないためです。
新しいリポジトリは fork や transfer で作りません。fork にすると、今のリポジトリのコミットを SHA で引けてしまいます。

Issue・PR・`pr-evidence` ブランチの画像は、今のリポジトリに置いたままにします。

## 1. 公開する前に調べる

本家 `tmux/tmux` の master に無いコミットだけを調べます。本家のコミットはすでに公開されています。

```sh
git fetch https://github.com/tmux/tmux master:refs/up
git log master --not refs/up -p --format='%H %ae %ce%n%B'
```

この出力の追加行・コミットメッセージ・作者とコミッタのメールを、次の語で grep します。

| 探すもの | 例 |
|---|---|
| キー・トークン | `AKIA`、`ghp_`、`github_pat_`、`sk-`、`BEGIN … PRIVATE KEY` |
| 個人のパス | `/home/<ユーザー名>`、`/Users/<ユーザー名>` |
| 個人のメール | 自分の私用アドレス |
| 私用の IP | `192.168.`、`10.`、Tailscale の `100.64.0.0/10` |
| マシンの呼び名・別の案件名 | 自宅のマシン名、非公開のリポジトリ名 |

画像（`*.png` など）と `*.excalidraw` は grep では中身が分からないので、1枚ずつ目で見ます。
`*.excalidraw` は埋め込みの画像も取り出して確かめます。

## 2. コミットのメールを書き換える

手元に新しく clone し、`master` のうち本家に無いコミットだけ、作者・コミッタの私用アドレスを GitHub の noreply アドレスへ書き換えます。

```sh
git clone --single-branch --branch master https://github.com/ibukimatsubara/amux pub
cd pub
git fetch origin 'refs/tags/*:refs/tags/*'
git fetch https://github.com/tmux/tmux master:refs/up
python3 tools/rewrite-email.py . master refs/up <私用のアドレス> 92423433+ibukimatsubara@users.noreply.github.com
```

`git filter-repo` は使いません。
filter-repo が内部で使う `git fast-export` / `fast-import` は、本家のコミットの `predecessor` ヘッダーと署名を落とすので、本家のコミットとタグの SHA が変わります。
`tools/rewrite-email.py` は本家に無いコミットだけを書き直すので、本家のコミットとタグの SHA は変わりません。
書き換えたコミットの署名は内容と合わなくなるので外します。GitHub で merge したコミットは「Verified」が付かなくなります。

書き換えたあと、次をすべて確かめます。

| 確かめること | 期待する結果 |
|---|---|
| `git log master --format='%ae %ce'` に残る私用アドレス | 0件 |
| タグの SHA（`git for-each-ref refs/tags`） | 書き換え前と同じ |
| 本家との共通の祖先（`git merge-base master refs/up`） | 書き換え前と同じ |
| コミット数と最新の tree（`git rev-list --count master`、`git rev-parse master^{tree}`） | 書き換え前と同じ |
| `git fsck` | エラーなし |

## 3. 新しいリポジトリへ push する

GitHub で空のリポジトリを作り、`master` とタグだけを push します。作業用のブランチと `pr-evidence` は push しません。

```sh
git push <新しいリポジトリの URL> master --tags
```

## 開発中に守ること

- このリポジトリの `.git/config` に `user.email = 92423433+ibukimatsubara@users.noreply.github.com` を設定しておきます。worktree にも効きます。
- GitHub の設定で「Keep my email addresses private」と「Block command line pushes that expose my email」を有効にします。
- 証拠の画像を撮るときは、ウィンドウタイトル・使用量の表示・`cargo` の出力にある個人のパスが写らないようにします。
- `master` に入る文書・図には、自宅のマシンの呼び名や非公開のリポジトリ名を書きません。
