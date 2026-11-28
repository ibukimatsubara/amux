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
git config user.email 92423433+ibukimatsubara@users.noreply.github.com
git fetch origin 'refs/tags/*:refs/tags/*'
git fetch https://github.com/tmux/tmux master:refs/up
python3 tools/rewrite-email.py . master refs/up <私用のアドレス> 92423433+ibukimatsubara@users.noreply.github.com
```

`git filter-repo` は使いません。
filter-repo が内部で使う `git fast-export` / `fast-import` は、本家のコミットの `predecessor` ヘッダーと署名を落とすので、本家のコミットとタグの SHA が変わります。
`tools/rewrite-email.py` は本家に無いコミットだけを書き直すので、本家のコミットとタグの SHA は変わりません。
書き換えたコミットの署名は内容と合わなくなるので外します。GitHub で merge したコミットは「Verified」が付かなくなります。

書き換えたあと、次をすべて確かめます。
「書き換え前」の値は、clone に残る `origin/master` で取ります（例: `git rev-list --count origin/master`、`git rev-parse origin/master^{tree}`、`git merge-base origin/master refs/up`）。

| 確かめること | 期待する結果 |
|---|---|
| `git log master --format='%ae %ce'` に残る私用アドレス | 0件 |
| タグから辿れるコミットに残る私用アドレス（`git log --tags --not master refs/up --format='%H %ae %ce'`） | 0件 |
| 注釈付きタグの tagger に残る私用アドレス（`git for-each-ref refs/tags --format='%(taggeremail)'`） | 0件 |
| 本家のタグの SHA（`git for-each-ref refs/tags`） | 書き換え前と同じ |
| 本家との共通の祖先（`git merge-base master refs/up`） | 書き換え前と同じ |
| コミット数と最新の tree（`git rev-list --count master`、`git rev-parse master^{tree}`） | 書き換え前と同じ |
| `git fsck` | エラーなし |

スクリプトが動かすのは `master` だけで、タグは動かしません。
amux 自身のタグ（`v0.1.0` など）が本家に無いコミットに付いていると、書き換え前のコミットを指したまま残り、push で私用アドレスが新しいリポジトリへ入ります。
2行目が0件にならないときは、出てきたコミットの SHA を `git tag --contains <SHA>` に渡して当てはまるタグを探し、1つずつ付け直します。

1. 付け直す先を探す。書き換えても tree は変わらないので、`git log master --format='%H %T'` のうち、`git rev-parse <タグ>^{tree}` と同じ tree のコミットです。
2. 注釈付きタグなら、元のメッセージを `git tag -l --format='%(contents)' <タグ>` で控える。
3. `git tag -d <タグ>` で消し、`git tag -a <タグ> -m '<メッセージ>' <付け直す先>`（軽量タグなら `-a -m` なし）で付け直す。tagger には上で設定した noreply のアドレスが入ります。

付け直したら、表をもう一度すべて確かめます。

## 3. 新しいリポジトリへ push する

公開するリポジトリの名前は `ibukimatsubara/amux` にします。
README・`install.sh`・`SECURITY.md` がこの URL を指しているためです。
そのため、先に今の非公開リポジトリの名前を `amux-dev` に変えます。

1. GitHub の Settings で、今のリポジトリの名前を `amux-dev` に変える。
2. 手元の clone の `origin` を、すぐ新しい名前へ向け直す（worktree にも効きます）。

   ```sh
   git remote set-url origin https://github.com/ibukimatsubara/amux-dev
   ```

   名前を変えた直後は、古い URL が `amux-dev` へ転送されます。
   ところが同じ名前の新しいリポジトリを作ると転送が切れ、古い URL のままの `origin` は公開リポジトリを指します。
   向け直さないと、作業用のブランチを公開リポジトリへ push してしまいます。
   ほかのマシンの clone も、同じように向け直します。

3. GitHub で空のリポジトリ `ibukimatsubara/amux` を public で作り、`master` とタグだけを push します。作業用のブランチと `pr-evidence` は push しません。

   ```sh
   git push https://github.com/ibukimatsubara/amux master --tags
   ```

## 4. push のあとに公開リポジトリで設定する

- Settings → Code security で「Private vulnerability reporting」を有効にする。`SECURITY.md` がこの窓口を案内しています。
- 最初の Release `v0.1.0` を作る。
  `install.sh` は `latest` タグを clone するので、Release が1つも無いと README のインストール手順が失敗します。
  手順は [versioning.md](versioning.md) のとおりで、`CHANGELOG.md` に `0.1.0` の節を作る変更は、手順1より前に master へ入れておきます。
  タグは公開リポジトリへ push します。

## 開発中に守ること

- このリポジトリの `.git/config` に `user.email = 92423433+ibukimatsubara@users.noreply.github.com` を設定しておきます。worktree にも効きます。
- GitHub の設定で「Keep my email addresses private」と「Block command line pushes that expose my email」を有効にします。
- 証拠の画像を撮るときは、ウィンドウタイトル・使用量の表示・`cargo` の出力にある個人のパスが写らないようにします。
- `master` に入る文書・図には、自宅のマシンの呼び名や非公開のリポジトリ名を書きません。
