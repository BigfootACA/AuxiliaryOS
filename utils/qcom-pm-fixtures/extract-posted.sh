#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

TOPDIR=${TOPDIR:?}
POSTED_SRC=${POSTED_SRC:?}
INBOX_SRC=${INBOX_SRC:?}
SOURCES=${SOURCES:-$TOPDIR/utils/qcom-pm-fixtures/sources.tsv}

test -d "$INBOX_SRC/.git" || {
	echo "posted source tree not found: $INBOX_SRC" >&2
	exit 1
}
mkdir -p "$POSTED_SRC"
awk '$2 == "posted" { print $3, $4, $5 }' "$SOURCES" |
while read -r commit path hash; do
	tmp=$(mktemp -d "${TMPDIR:-/tmp}/qcom-pm-posted.XXXXXX")
	trap 'rm -rf "$tmp"' EXIT
	git -C "$INBOX_SRC" show "$commit:m" >"$tmp/patch"
	(cd "$tmp" && git apply --include="$path" patch) || {
		echo "cannot extract $path from $commit" >&2
		exit 1
	}
	dest="$POSTED_SRC/$path"
	mkdir -p "$(dirname "$dest")"
	cp "$tmp/$path" "$dest"
	actual=$(sha256sum "$dest" | cut -d' ' -f1)
	if [ "$actual" != "$hash" ]; then
		echo "posted source hash mismatch: $path" >&2
		exit 1
	fi
	rm -rf "$tmp"
	trap - EXIT
done
