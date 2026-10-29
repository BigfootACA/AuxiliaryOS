#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
PINS="$TOPDIR/libs/VERSIONS"
LISTED=0

fail(){
	echo "libs pins: $*" >&2
	exit 1
}

[ -f "$PINS" ]||fail "missing libs/VERSIONS"
while read -r path commit version;do
	case "$path" in ''|'#'*)continue;;esac
	LISTED=$((LISTED+1))
	mode=$(git -C "$TOPDIR" ls-tree HEAD -- "$path"|awk '{print $1}')
	actual=$(git -C "$TOPDIR" ls-tree HEAD -- "$path"|awk '{print $3}')
	url=$(git -C "$TOPDIR" config -f .gitmodules --get "submodule.$path.url" 2>/dev/null||true)
	[ "$mode" = 160000 ]||fail "$path is not a submodule"
	[ "$actual" = "$commit" ]||fail "$path is $actual, expected $commit"
	case "$url" in https://*|/home/bigfoot/code/libcxx)
		;;
	*)fail "$path has no pinned upstream URL";;esac
done <"$PINS"

ACTUAL=$(git -C "$TOPDIR" ls-tree -r HEAD libs|awk '$1==160000{print $4}'|wc -l)
[ "$LISTED" = "$ACTUAL" ]||fail "listed $LISTED submodules, found $ACTUAL"
echo "libs pins: PASS"
