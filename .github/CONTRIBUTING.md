# Contributing to amux

Thanks for your interest in amux.
amux is a fork of [tmux](https://github.com/tmux/tmux) that adds a board of
TODOs, GitHub Issues and pull requests, and opens coding agents (Claude Code,
Codex, Pi, and others) from those cards.

Bug reports, ideas, and pull requests are all welcome.

## Before opening an issue

- Search [existing issues](https://github.com/ibukimatsubara/amux/issues),
  including closed ones.
- Check whether the problem also happens in plain tmux.
  If it does, and it is not related to the amux additions (the board, cards,
  agents, `amux-todo`, `amux-github`), please report it to
  [tmux](https://github.com/tmux/tmux/issues) instead.
- Try a build from the latest `main`.

Use the issue forms ("Bug report" or "Feature request").
They ask for the information we need to reproduce the problem.

## Building

You need a C toolchain (autoconf, automake, pkg-config, bison or yacc,
libevent, ncurses) and Rust (`cargo`).

```sh
sh autogen.sh && ./configure && make
(cd todo-server && cargo build --release)
(cd github-server && cargo build --release)
```

See [docs/poc.md](../docs/poc.md) for macOS notes, installation, and usage.

## Running tests

- C side (regression tests): `cd regress && make`.
  To run a single test: `cd regress && make TESTS=pane-prompt-row.sh LOGDIR="$(mktemp -d)"`.
  When running tests concurrently, give each `make` its own `LOGDIR`.
  The suite clears the environment: `card-agents.sh` needs Node.js on the
  default shell `PATH`, and `project-picker-edge.sh` and `project-start.sh`
  need `lsof` in `/bin`, `/usr/bin`, or `/usr/sbin`.
  Use a clean build with the default `./configure` socket settings. After
  changing the configuration, run `make clean` before rebuilding: old objects
  can retain the previous socket settings. `--with-socket-path` can bypass
  `TMUX_TMPDIR` isolation and connect tests to existing servers.
- Rust side: `cargo test` in `todo-server/` and `github-server/`.

Run the tests related to your change.
Some upstream regression tests are known to fail on `main`; if a test fails,
check whether it also fails without your change and mention it in the PR.

## Making changes

- Behaviour changes should come with a test, written first so it fails before
  the fix.
- Keep each pull request focused on one change.
  Do not mix in unrelated refactors.
- Follow the style of the surrounding code.
  C code follows the tmux / OpenBSD style
  ([style(9)](https://man.openbsd.org/style.9)).
- Read [AGENTS.md](../AGENTS.md) for the design principles.
  In short: every user action must respond immediately, and saving or syncing
  happens asynchronously afterwards.
  Do not add checks, settings, retries, fallbacks, or abstractions that the
  current requirements do not need.

## Commits and pull requests

- Branch names: `<type>/<issue number>-<short-description>`,
  for example `fix/115-board-line-junctions`.
- Commit messages and PR titles follow
  [Conventional Commits](https://www.conventionalcommits.org/):
  `type(scope): summary`, where `type` is one of `feat`, `fix`, `docs`,
  `test`, `refactor`, `perf`, `build`, `ci`, `chore`.
  Summaries may be written in English or Japanese.
- Link the issue in the PR description with `Closes #<number>`.
- Fill in the pull request template, including how you tested the change.
  Screenshots help for anything that changes the screen.

## What a closed issue means

A closed issue means the work is not planned for the near future.
See the comments on the issue to find out whether a contribution would still
be welcome.
