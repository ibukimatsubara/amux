#!/bin/sh
# Reads `gh release list --json tagName,isDraft,isPrerelease,publishedAt` on
# stdin and prints the tag each channel points at.  A release marked as a
# pre-release leaves both channels, which is how a bad release is pulled.
exec jq -r --argjson now "${NOW:-$(date +%s)}" '
	map(select(.isDraft | not) | select(.isPrerelease | not)
	    | .t = (.publishedAt | fromdateiso8601))
	| sort_by(.t) | reverse
	| (first // empty | "latest \(.tagName)"),
	  (map(select(.t <= $now - 7 * 86400)) | first // empty
	    | "stable \(.tagName)")
'
