# 変更履歴

amux の利用者に関わる変更を、リリースごとに記録する。
書き方は [Keep a Changelog](https://keepachangelog.com/ja/1.1.0/) に、番号の付け方は [docs/versioning.md](docs/versioning.md) に従う。
tmux 本家の変更は [CHANGES](CHANGES) にある。

## [未リリース]

### 修正

- Claude Code の会話の中から amux を起動すると、看板の A で作った TODO が「指示待ち」のまま名前が付かないことがあった。名前を付ける `claude -p`（Codex は `codex exec`）が、amux を起動したときの環境変数で動いていて、その会話が終わると使えなくなる `ANTHROPIC_BASE_URL` などをそのまま使っていたため。名前付けは、最初の指示を受けた会話と同じ環境で動くようにした（#50）。

## [0.2.0] - 2026-12-03

元にした tmux: master の 4d437007（tmux 2026-11-23 時点）

### 追加

- TODO に期日を付けられる。看板で `m` →「期日を設定」から `YYYY-MM-DD` か `M/D`（今年）を入れる（空で外す）。エージェントは `amux todo due ID DATE`・`amux todo add --due DATE` と、同じ名前の MCP のツールで付けられる。
- Issue の本文に `期日: YYYY-MM-DD` か `Due: YYYY-MM-DD` の行があれば、その日を Issue の期日にする。
- TODO はタイトルの1行目、Issue は番号の行の右端に期日を出す。過ぎたものは赤、今日のものは黄色。設定画面の表示の「日付」で、月/日・相対（あと3日・2日超過）・YYYY-MM-DD を選べる。
- マウスを使うアプリの中でも、Shift+ドラッグで文字を選んでコピーできる（離すとクリップボードへ送る）。ドラッグしない Shift+クリックは、これまでどおりアプリへ渡る。
- Ctrl+クリックで、下にあるリンク（OSC 8 のリンクと `http://`・`https://` で始まる URL）を `xdg-open`（macOS は `open`）で開く。開くのは URL の文字の上だけで、隣の句読点や Markdown の見出し語では開かない。開けなかったときはステータス行に出し、ペインはそのまま使える。
- 右クリックのペインメニューにも「Open」を出す。メニューを開いた時点のリンクを開くので、その間にペインの表示が変わっても開く先は変わらない。
- シェル中の下の操作案内に、Shift+ドラッグと Ctrl+クリックを出す。
- 設定画面の表示: 既定のエージェントの下でモデルと effort を選べる。カードから始める会話はその設定で起動する。
- カードの状態変化（確認待ち・返答済み・レビュー待ち・修正待ち）を、`settings.json` の `webhooks` に並べた複数の URL へ POST するようにした。送信は非同期で、失敗しても再送しない。

### 変更

- Issue・PR のカードから開いたエージェントに、最初に `gh issue view`・`gh pr view`（`--comments` 付き）で本文とコメントを読むよう伝える。
- v0.1.0 の webhook 通知の設定 `decide.hooks` は読まなくなった。送り先は `webhooks` に書き直す。送る JSON の形と `event` 名（`session_needs_confirmation`・`session_done`・`review_decision` → `state_changed`）も変わった。
- `set-clipboard` の既定を `on` にし、アプリがコピーした文字（OSC 52）を OS のクリップボードへ通す。アプリからのクリップボードの読み取り（`get-clipboard`）は既定で `off` にする。`set-clipboard` を自分で `on` にして `get-clipboard` の旧既定 `buffer` に頼っていた場合は、読み取りに応答しなくなる。
- 設定画面のスニペット: 未登録なら「まだありません。a で追加します。」と出し、追加・直す・消すのキーと看板での使い方を一覧の下に出す。
- 看板とホーム: 会話のあるカードの `Enter` はその会話へ入る。スニペットの選択は会話のないカードの `Enter` と操作画面（`m`）だけになり、選んだスニペットは新しい会話として始まる。
- 会話のあるカードの `Enter` はスニペットを登録していないときもその会話に入る（以前は一番新しい窓に入り、シェルのこともあった）。
- 右側の表示と `f`（全画面）も、あとからシェルを開いたカードでは会話を出す（以前は一番新しいシェルを出していた）。
- スニペットのダイアログの `新規チャット` は、開いている間に会話ができていても新しい会話を始める。
- スニペットごとに、会話を始めるエージェント・モデル・effort を設定画面で選べる。選択肢はスケジュールと同じで、選んでいないスニペットは今までどおり既定のエージェントで始める。

### 削除

- 判断キュー（`amux-decide`）と、判断キュー専用の webhook 通知を外した。

### 修正

- SSH から起動した amux サーバーへローカルの端末からつなぐと、新しい窓に `SSH_CLIENT`・`SSH_TTY` が残り、Antigravity CLI（`agy`）が SSH 接続とみなして未ログインになっていた。`update-environment` の既定に `SSH_CLIENT`・`SSH_TTY` を足した。新しい窓やカードの会話は、操作した端末の `SSH_CLIENT`・`SSH_CONNECTION`・`SSH_TTY` を受け取る。同じセッションに SSH とローカルの端末を同時につないでも、それぞれの端末の値になる。セッションに明示した値・削除・非表示の指定は優先する（#28）。ただし `-E` なしで再接続すると、`update-environment` の変数は接続元の値に戻る（tmux と同じ）。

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

[未リリース]: https://github.com/ibukimatsubara/amux/compare/v0.2.0...main
[0.2.0]: https://github.com/ibukimatsubara/amux/releases/tag/v0.2.0
[0.1.0]: https://github.com/ibukimatsubara/amux/releases/tag/v0.1.0
