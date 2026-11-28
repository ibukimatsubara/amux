#!/bin/sh

# latest is the newest published release that is not a pre-release or draft;
# stable is the newest such release published at least seven days ago.  A
# channel with no such release is printed without a tag, so its tag is removed.

PATH=/bin:/usr/bin
CHANNELS=$(readlink -f ../.github/channels.sh)
command -v jq >/dev/null || exit 0

NOW=$(date -u -d 2026-12-20T00:00:00Z +%s)
export NOW

check() {
	got=$(printf '%s' "$2" | sh "$CHANNELS")
	if [ "$got" != "$3" ]; then
		echo "$1: got"
		echo "$got"
		echo "want"
		echo "$3"
		exit 1
	fi
}

check "fresh and old releases" '[
 {"tagName":"v0.4.0","isDraft":true,"isPrerelease":false,"publishedAt":"0001-01-01T00:00:00Z"},
 {"tagName":"v0.3.1","isDraft":false,"isPrerelease":true,"publishedAt":"2026-12-19T00:00:00Z"},
 {"tagName":"v0.3.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-18T00:00:00Z"},
 {"tagName":"v0.2.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-13T00:00:00Z"},
 {"tagName":"v0.1.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-01T00:00:00Z"}
]' 'latest v0.3.0
stable v0.2.0'

check "a bad release marked as pre-release drops out of stable" '[
 {"tagName":"v0.2.0","isDraft":false,"isPrerelease":true,"publishedAt":"2026-12-01T00:00:00Z"},
 {"tagName":"v0.1.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-11-20T00:00:00Z"}
]' 'latest v0.1.0
stable v0.1.0'

check "nothing is a week old yet" '[
 {"tagName":"v0.1.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-19T00:00:00Z"}
]' 'latest v0.1.0
stable'

check "order of the list does not matter" '[
 {"tagName":"v0.1.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-01T00:00:00Z"},
 {"tagName":"v0.2.0","isDraft":false,"isPrerelease":false,"publishedAt":"2026-12-05T00:00:00Z"}
]' 'latest v0.2.0
stable v0.2.0'

check "no releases" '[]' 'latest
stable'
exit 0
