# amux

![amux — agent multiplexer](logo/amux-social.png)

amux is a terminal multiplexer that keeps your TODOs, GitHub issues and pull
requests, and the AI coding agent conversations working on them, in one
terminal.
It is a fork of [tmux](https://github.com/tmux/tmux) that adds a kanban board
on top of tmux sessions and windows.

When you run Claude Code or Codex in parallel across several repositories, it
gets hard to tell which conversation belongs to which task, and which one is
waiting for you.
In amux, each card owns its agent conversations, and selecting a card on the
board shows its conversation on the right.
Each card shows whether its conversation is working, waiting for you, or has
replied, so when you have a moment you can go through the waiting cards first.

![The amux screen: a board of TODO, issue and PR cards on the left, and Claude Code working on the selected issue on the right](docs/images/board.png)

## Features

- **Board**: For each project (a repository folder), cards are laid out in
  TODO, In progress, Review and Approved columns.
  You add TODOs yourself; issues and PRs are imported from GitHub.
- **Home**: Collects, across all projects, the cards whose conversation is
  waiting for you or has replied, plus the TODOs that belong to no project.
  This is the first screen when you start `amux`.
- **Sessions (conversations)**: Press `Enter` on a card to open that card's
  agent conversation.
  A card can hold several conversations and shells, and a finished Claude
  Code conversation can be resumed with `claude --resume`.
  Supported agents are Claude Code, Codex, Pi, dsh-tui and Antigravity CLI
  (`agy`).
- **Snippets**: Save instructions you send often as snippets.
  Pick one with `Enter` on a card without a conversation, or from the card
  menu (`m`) on any card, and amux starts a new conversation with that snippet
  as the first prompt.
- **Schedules**: Run agents with a fixed prompt on a time of day, at an
  interval, on a GitHub event (a PR waiting for review, a failed CI run, a new
  issue, and so on), or when a conversation replies.
  Templates are included for automatic PR review, fixing review comments, and
  implementing issues (all off by default).
- **TODOs, issues and PRs**: Issues and PRs are imported from each project's
  `origin` every 60 seconds.
  PR cards show CI, conflict and review status, and you can approve, merge or
  close a PR from the board.
- **Notifications**: When a conversation is waiting or has replied, or a PR
  is waiting for review or fixes, amux sends an asynchronous POST to every URL
  listed in `webhooks` in `settings.json`.
- **CLI and MCP**: Commands such as `amux session start` and the built-in MCP
  server (`amux mcp`) let other agents start conversations on cards and manage
  TODOs and schedules.

The screen is in English or Japanese.
By default amux picks Japanese when `LC_ALL`, `LC_MESSAGES` or `LANG` starts
with `ja`, and English otherwise.
You can change it under Display in the settings screen (`,`).

## Installation

Install a published release from
[Releases](https://github.com/ibukimatsubara/amux/releases) with `install.sh`.
Releases do not include prebuilt binaries: `install.sh` fetches the source of
that release and builds it on your machine, so install the requirements below
first.
amux runs on Linux and macOS.

### Requirements

- To build the C part: a C compiler, make, autoconf, automake, pkg-config,
  bison (or yacc), libevent 2.x and ncurses
  - macOS (Homebrew): `brew install autoconf automake pkg-config bison libevent ncurses utf8proc`
- Rust (`cargo`): builds `amux-todo`, which stores TODOs, and `amux-github`,
  which imports from GitHub.
- `gh`: logged in to GitHub (check with `gh auth status`).
- At least one agent: `claude` (Claude Code), `codex`, `pi`, `dsh-tui` or
  `agy`.

### Install a release

This command builds the given release and installs it into `~/.local/bin`.
At the end it prints the installed version, such as
`amux 0.1.0 (tmux next-3.9)`.

```sh
curl -fsSL https://raw.githubusercontent.com/ibukimatsubara/amux/main/install.sh | sh -s -- latest
```

The trailing `latest` selects the release to install.

| Argument | Installs |
|---|---|
| `latest` | The newest release |
| `stable` | The newest release that is at least 7 days old. Not available until 7 days after the first release |
| `v0.1.0`, etc. | That release. See the numbers on [Releases](https://github.com/ibukimatsubara/amux/releases) |

Set `PREFIX` (default `~/.local`) to install somewhere else.
Make sure `~/.local/bin` is in your `PATH`.

### Updating

1. Check what changed in the new release on
   [Releases](https://github.com/ibukimatsubara/amux/releases) or in
   [CHANGELOG.md](CHANGELOG.md).
2. Run the same command you installed with again.
   With `latest` or `stable`, it installs whichever release matches at that
   time.
3. A running amux server keeps using the old version, so stop it with
   `amux kill-server` and start `amux` again.

`amux kill-server` also ends the conversations and shells open on your cards.
Claude Code conversations can be resumed from the card with
`claude --resume`.
TODOs, projects and settings are kept in `~/.local/state/amux/` and
`~/.config/amux/`, so updating does not remove them.

Versions released before per-snippet agent, model and effort cannot read
snippets that have an agent selected.
If you add, edit or delete a snippet in such an older version, snippets with
an agent selected are removed from `settings.json`, text and all.
To downgrade while keeping both the changes made in the older version and the
removed snippets:

1. Before switching to the older version, stop the amux server and make a
   copy of `~/.config/amux/settings.json`.
2. Before switching back to the newer version, stop the server again and copy
   the `settings.json` used by the older version under another name.
   Leave the original `settings.json` where it is.
3. After switching back, open the current `settings.json` before starting the
   server.
   Keep the current `snippets` array as it is, and add to it only the snippets
   with settings that were removed, taken from the first copy.
   A snippet with settings is an object with `text` and `agent`.
   Do not restore plain string snippets, so that additions, changes and
   deletions made in the older version are kept.

Replacing the whole file or the whole `snippets` array with the copy loses the
changes made in the older version.

Tested tool versions and manual build steps are in
[docs/build.md](docs/build.md) (in Japanese).

## Usage

```sh
amux                             # open the board (also starts amux-todo and amux-github)
amux project add ~/Code/myrepo   # register a folder as a project
amux todo add "Buy milk"         # add a TODO with no project (or pass --project)
amux todo due 12 2026-12-24      # set a due date on TODO 12 (--clear removes it; add also takes --due)
amux project ssh myrepo g5:~/Code/myrepo  # run myrepo's card conversations and shells on g5 (--clear runs them here)
```

On first start, amux checks which agents are installed and offers to import
projects from the folders in your Claude Code and Codex history.

### Main keys

amux has no tmux prefix key.
Keys go either to the board or to the conversation of the card shown on the
right.

| Key | Action |
|---|---|
| `j` / `k` | Move between cards. The right pane switches to that card's conversation |
| `h` / `l`, `Tab` | Move between columns |
| `]` / `[` | Next / previous project (Home comes before the first project) |
| `P` | Register a project by entering a folder |
| `a` | Add a TODO |
| `A` | Add a TODO and immediately open a conversation with the default agent. The TODO is named from the first prompt |
| `Space` | Cycle a TODO through Not started → In progress → Done |
| `Enter` | Enter the card's conversation. Without one, show the snippet picker if you have snippets, otherwise enter a shell (or start a new conversation if there is no shell either) |
| `m` | Card menu (new conversation, past conversations, shell, approve / merge / close) |
| `o` | Open the selected issue or PR on GitHub in your browser |
| `r` | Reload the current project's GitHub state |
| `,` | Settings (theme, width, default agent, projects, schedules, snippets) |
| `q` | Close the screen (detach). Conversations keep running, and the next `amux` brings you back |

To go back to the board from a conversation, press `Ctrl+]`, `Ctrl+q` or
`Alt+q`.
More detail, including dialogs and the settings screen, is in
[docs/poc.md](docs/poc.md) (in Japanese).

### From agents (CLI and MCP)

Cards, conversations, projects and schedules can also be managed from the
command line.
Add `--json` to get JSON output.

```sh
amux help                                   # list commands
amux session list --project myrepo          # list card conversations
echo "Implement this issue" | amux session start --project myrepo --about issue:12 --message-stdin
echo "Review this PR" | amux session start --project myrepo --about pr:34 --agent codex --model gpt-6.2-sol --by my-bot --message-stdin
echo "Check dependencies" | amux schedule create --name dep-check --daily 08:00 --project myrepo --prompt-stdin
```

`session start` uses Claude Code with its own default model.
`--agent` (`claude`, `codex`, `pi`, `dsh-tui` or `agy`) and `--model` choose
them for that one conversation, using the model names the settings screen
lists; they do not change any setting.
A model the agent does not offer is refused with the reason, and nothing
starts.
For dsh-tui, `--model` is a route such as `deepseek-official/deepseek-v4-pro`
(a bare model name takes the provider dsh-tui's `/model` saved). dsh-tui has no
option to start on a model, so amux starts it on a home of its own
(`~/.local/state/amux/dsh-tui/`) that links everything in your home except
`~/.dsh-tui/model.json`, names the route in a patch, and opens the DSH backend
(`--backend dsh`, also over a backend your profile or `/kernel` picked). Your
`/model` choice is not changed. dsh-tui checks the model itself: one its
provider does not offer fails on the first request instead of answering with
another model. A `/model` inside such a conversation switches only that
conversation (dsh-tui notes the choice is not saved). A conversation DSH keeps
resumes on DSH from the card as well.
Schedules and snippets still start dsh-tui on its own model.

The same commands are also available as MCP tools (`session start` becomes
`session_start`).

```sh
claude mcp add amux -- amux mcp             # Claude Code
claude mcp add amux -- ssh <host> amux mcp  # use amux on another machine
```

For Codex, add this to `~/.codex/config.toml`:

```toml
[mcp_servers.amux]
command = "amux"
args = ["mcp"]
```

### Running a project on another machine

You can keep the board on this machine and run a project's card
conversations and shells on another machine over SSH.
In the settings screen (`,`), go to Projects, press `s` on the project
and enter `host:folder`, such as `g5:~/Code/myrepo` (leave it empty to run
here again), or use `amux project ssh`.
New conversations and shells on that project's cards then open with
`ssh -t host`, in that folder, under that machine's login shell.

- The board and the GitHub import still run here, from the project folder on
  this machine, so keep the repository in both places.
- Install the agents on that machine, and make sure `ssh host` logs in
  (a password prompt shows in the card's pane). If ssh cannot connect, the
  card's window closes at once; run `ssh host` in a terminal to see why.
- The login shell there must be a POSIX shell (sh, bash, zsh and so on) or
  fish.
- Cards show the state (working, waiting for you, replied) of Claude Code and
  Pi running there. Codex, agy and dsh-tui start there, but their cards show
  no state.
- Claude Code, Codex, Pi and dsh-tui get the card's target and the Issue and
  PR steps there. Codex gets them after the `developer_instructions` in
  `~/.codex/config.toml` on that machine. agy gets neither.
- dsh-tui there starts with that machine's own dsh-tui settings: a model
  chosen for one conversation (`amux session start --model`) is not applied.
- Conversations there are not recorded on this machine: they appear under
  the card's conversations only while open, so a closed one is resumed by
  running `claude --resume` and so on there, and a TODO added with `A` keeps
  its placeholder name.
- Claude Code conversations open there when amux restarts are opened again on
  that machine with `claude --resume`, the one now in the window after
  `/clear` or `/resume` included.
- Before Pi starts, an extension that only reports Pi's state is written to
  `~/.local/state/amux/ssh-pi-extension.ts` on that machine. It leaves the
  files of an amux running there alone.
- While amux-todo restarts, the project keeps running on that machine.
- Changing the machine leaves open windows where they are. A conversation
  started on the previous machine cannot be resumed on the new one, and the
  Claude Code conversations amux opens again at a restart are looked for on
  the new machine.

## Settings and data

| File | Contents |
|---|---|
| `~/.config/amux/settings.json` | Keys, theme, language, TODO pane width, default agent and snippets. Changes in the settings screen are saved immediately. Edits by hand are read within a second; if the file cannot be read as JSON, amux keeps the previous settings and shows a warning in the top line until it is fixed |
| `~/.config/amux/schedules.json` | Schedules. Written from a template if missing |
| `~/.config/amux/themes/*.json` | Your own themes (built-in themes are also available) |
| `~/.local/state/amux/todo.db` | TODOs and projects |
| `~/.local/state/amux/github.db` | Copy of GitHub data (safe to delete; it is fetched again) |

## Contributing

Bug reports, ideas and pull requests are welcome.
See [CONTRIBUTING.md](.github/CONTRIBUTING.md) before opening one, and
[SECURITY.md](SECURITY.md) for reporting security problems privately.

## License

The parts added by amux are under the MIT license ([LICENSE](LICENSE)).
The parts inherited from tmux are under the tmux ISC license
([COPYING](COPYING)).
Files with a different notice at the top, such as those in `src/compat/`,
follow that notice.
The original tmux README is in [README](README).
