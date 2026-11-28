#!/bin/sh
# Builds amux, amux-todo, amux-github and amux-decide from a release and installs them.
#
#   sh install.sh [latest|stable|vX.Y.Z]
#
# AMUX_REPO picks the repository to clone and PREFIX the install prefix
# (default ~/.local, so the programs land in ~/.local/bin).

set -eu

ref=${1:-latest}
repo=${AMUX_REPO:-https://github.com/ibukimatsubara/amux.git}
prefix=${PREFIX:-$HOME/.local}

src=$(mktemp -d)
trap 'rm -rf "$src"' EXIT

git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$ref" \
    "$repo" "$src"
cd "$src"

sh autogen.sh
if [ "$(uname)" = Darwin ]; then
	PKG_CONFIG_PATH="$(brew --prefix libevent)/lib/pkgconfig:$(brew --prefix ncurses)/lib/pkgconfig" \
	    ./configure --prefix="$prefix" --disable-jemalloc
else
	./configure --prefix="$prefix"
fi
make -j"$(getconf _NPROCESSORS_ONLN)"
(cd todo-server && cargo build --release --locked)
(cd github-server && cargo build --release --locked)
(cd decide-server && cargo build --release --locked)

make install
install -m 755 todo-server/target/release/amux-todo \
    github-server/target/release/amux-github \
    decide-server/target/release/amux-decide "$prefix/bin/"
"$prefix/bin/amux" -V
