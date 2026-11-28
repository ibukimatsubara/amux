#!/bin/sh
# Copyright (c) 2026 MIBUKI
# SPDX-License-Identifier: MIT
#
# Make a GitHub Release by hand on the public repository and point the
# latest and stable tags at their releases.  Nothing runs in GitHub Actions.
#
#   sh tools/release.sh vX.Y.Z     release a tag already pushed to the public repo
#   sh tools/release.sh channels   only re-point latest and stable
#
# Everything goes through `gh` against the public repository, so it does not
# matter which clone this runs from.

set -e

REPO=${AMUX_REPO:-ibukimatsubara/amux}
TOOLS=$(dirname "$(readlink -f "$0")")

raw() {
	gh api -H 'Accept: application/vnd.github.raw' \
		"repos/$REPO/contents/$1?ref=$2"
}

release() {
	tag=$1
	version=$(raw configure.ac "$tag" | sed -n 's/^AMUX_VERSION=//p')
	if [ "v$version" != "$tag" ]; then
		echo "$tag does not match AMUX_VERSION=$version in configure.ac" >&2
		exit 1
	fi

	notes=$(mktemp)
	trap 'rm -f "$notes"' EXIT
	raw CHANGELOG.md "$tag" | awk -v head="## [$version]" '
		/^<!--/ { comment = 1 }
		comment { if (/-->/) comment = 0; next }
		index($0, head) == 1 { found = 1; next }
		found && (/^## \[/ || /^\[[^]]*\]: /) { exit }
		found { print }
	' > "$notes"
	if ! grep -q '[^[:space:]]' "$notes"; then
		echo "CHANGELOG.md has no section for [$version]" >&2
		exit 1
	fi

	gh release create "$tag" --repo "$REPO" --verify-tag \
		--title "amux $version" --notes-file "$notes"
}

channels() {
	list=$(gh release list --repo "$REPO" --limit 100 \
		--json tagName,isDraft,isPrerelease,publishedAt)
	printf '%s\n' "$list" | sh "$TOOLS/channels.sh" |
	while read -r channel tag; do
		have=$(gh api "repos/$REPO/git/matching-refs/tags/$channel" \
			--jq ".[] | select(.ref == \"refs/tags/$channel\") | .object.sha")
		if [ -z "$tag" ]; then
			if [ -n "$have" ]; then
				gh api -X DELETE "repos/$REPO/git/refs/tags/$channel"
			fi
			echo "$channel: none"
			continue
		fi
		sha=$(gh api "repos/$REPO/commits/$tag" --jq .sha)
		if [ -z "$have" ]; then
			gh api -X POST "repos/$REPO/git/refs" \
				-f ref="refs/tags/$channel" -f sha="$sha" >/dev/null
		elif [ "$have" != "$sha" ]; then
			gh api -X PATCH "repos/$REPO/git/refs/tags/$channel" \
				-f sha="$sha" -F force=true >/dev/null
		fi
		got=$(git ls-remote "https://github.com/$REPO" \
			"refs/tags/$channel" | cut -f1)
		if [ "$got" != "$sha" ]; then
			echo "$channel points at $got, not $tag ($sha)" >&2
			exit 1
		fi
		echo "$channel: $tag"
	done
}

case $1 in
v[0-9]*) release "$1"; channels ;;
channels) channels ;;
*) sed -n '8,9p' "$0" >&2; exit 2 ;;
esac
