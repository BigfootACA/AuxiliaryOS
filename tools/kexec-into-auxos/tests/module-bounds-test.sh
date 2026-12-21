#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Host checks for the module's reserved-memory arithmetic and bitmap bounds.
set -u

here=$(cd "$(dirname "$0")" && pwd)
top=${1:-$(cd "$here/../../.." && pwd)}
top=$(cd "$top" && pwd)
kexec="$top/tools/kexec-into-auxos"
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/module-bounds.XXXXXX")
trap 'rm -rf "$work"' EXIT

cc -O2 -Wall -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$here/kernel-shim" -I"$kexec" -o "$work/module-bounds-test" \
	"$here/module-bounds-test.c" "$kexec/kexec-into-auxos-place.c" \
	"$kexec/kexec-into-auxos-bitmap.c" || exit 1

"$work/module-bounds-test"
