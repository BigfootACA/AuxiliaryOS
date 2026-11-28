#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Print the compiler family, a sortable numeric version, and its dotted
# version.  The preprocessor is used instead of --version because wrappers
# and target drivers do not all format that output alike.

set -eu

usage()
{
	echo "usage: $0 c|c++ compiler [compiler flags ...]" >&2
	exit 2
}

[ "$#" -ge 2 ] || usage
language=$1
shift
case $language in
c) ;;
c++) ;;
*) usage ;;
esac

tmp_macros=''
if ! tmp_macros=$(printf '%s\n' \
	'#if defined(__clang__)' \
	'clang __clang_major__ __clang_minor__ __clang_patchlevel__' \
	'#elif defined(__GNUC__)' \
	'gcc __GNUC__ __GNUC_MINOR__ __GNUC_PATCHLEVEL__' \
	'#else' \
	'unknown' \
	'#endif' | "$@" -E -P -x "$language" - 2>/dev/null); then
	echo "cc-version: compiler failed for $language" >&2
	exit 1
fi

set -- $tmp_macros
[ "$#" -eq 4 ] || {
	echo "cc-version: compiler family was not identifiable" >&2
	exit 1
}
family=$1
major=$2
minor=$3
patch=$4
case $family in
gcc|clang) ;;
*)
	echo "cc-version: unknown compiler family: $tmp_macros" >&2
	exit 1
	;;
esac
case $major:$minor:$patch in
*[!0-9:]*|*::*|:*|*:)
	echo "cc-version: non-numeric compiler version: $tmp_macros" >&2
	exit 1
	;;
esac
[ "$minor" -le 99 ] && [ "$patch" -le 99 ] || {
	echo "cc-version: version component is outside 0..99: $tmp_macros" >&2
	exit 1
}
numeric=$((major * 10000 + minor * 100 + patch))
printf '%s %s %s.%s.%s\n' "$family" "$numeric" "$major" "$minor" "$patch"
