# 変更履歴

amux の利用者に関わる変更を、リリースごとに記録する。
書き方は [Keep a Changelog](https://keepachangelog.com/ja/1.1.0/) に、番号の付け方は [docs/versioning.md](docs/versioning.md) に従う。
tmux 本家の変更は [CHANGES](CHANGES) にある。

## [未リリース]

### 追加

- マウスを使うアプリの中でも、Shift+ドラッグで文字を選んでコピーできる（離すとクリップボードへ送る）。ドラッグしない Shift+クリックは、これまでどおりアプリへ渡る。
- Ctrl+クリックで、下にあるリンク（OSC 8 のリンクと `http://`・`https://` で始まる URL）を `xdg-open`（macOS は `open`）で開く。開くのは URL の文字の上だけで、隣の句読点や Markdown の見出し語では開かない。開けなかったときはステータス行に出し、ペインはそのまま使える。
- 右クリックのペインメニューにも「Open」を出す。メニューを開いた時点のリンクを開くので、その間にペインの表示が変わっても開く先は変わらない。
- シェル中の下の操作案内に、Shift+ドラッグと Ctrl+クリックを出す。

### 変更

- `set-clipboard` の既定を `on` にし、アプリがコピーした文字（OSC 52）を OS のクリップボードへ通す。アプリからのクリップボードの読み取り（`get-clipboard`）は既定で `off` にする。`set-clipboard` を自分で `on` にして `get-clipboard` の旧既定 `buffer` に頼っていた場合は、読み取りに応答しなくなる。
- 設定画面のスニペット: 未登録なら「まだありません。a で追加します。」と出し、追加・直す・消すのキーと、看板のカードで `Enter` を押して会話へ送る使い方を一覧の下に出す。

## [0.1.0] - 2026-11-28

元にした tmux: master の 4d437007（tmux 2026-11-23 時点）

最初の公開版。

### 追加

- 看板: プロジェクトごとに TODO・GitHub の Issue・PR を、TODO・実装・レビュー・承認済みの列に並べる。
- ホーム: 全プロジェクトの、返事を待っている会話のカードと、プロジェクトに入っていない TODO を1画面に集める。
- カードの会話: Claude Code・Codex・Pi・dsh-tui・Antigravity CLI（`agy`）を、カードごとに開いて続けられる。
- スニペット: よく送る指示を登録し、カードの会話へ送る。
- スケジュール: 時刻・一定間隔・GitHub のできごと・会話の返答をきっかけに、決めた指示でエージェントを動かす。
- PR のカードに CI・競合・レビューの状態を出し、看板から Approve・マージ・クローズする。
- 判断キュー `amux-decide`: エージェントの判断待ちをカードにし、スマホや外のエージェントから答える。
- webhook: 判断待ちと確認待ちを、外のエージェントへ知らせる。
- CLI と MCP サーバー（`amux mcp`）: ほかのエージェントから会話・TODO・スケジュールを扱う。
- `install.sh`: `latest`・`stable`・版の番号を選んでソースから入れる。

<!--
リリースするときは、上の「未リリース」を次の形に書き換え、空の小見出しは消す。

## [0.1.0] - YYYY-MM-DD

元にした tmux: master の <コミット>（tmux YYYY-MM-DD 時点）

### 追加

- 〜できるようにした（#番号）
-->

[未リリース]: https://github.com/ibukimatsubara/amux/compare/v0.1.0...main
[0.1.0]: https://github.com/ibukimatsubara/amux/releases/tag/v0.1.0
