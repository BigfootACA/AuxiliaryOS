#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Check the loader and App bitmap sizing against a span that overflows span+4095.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
top=${1:-$(cd "$here/../../.." && pwd)}
top=$(cd "$top" && pwd)
kexec="$top/tools/kexec-into-auxos"
native="$top/tools/auxos-loader-app/native"
fdt="$top/libs/libfdt/upstream/libfdt"
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/bitmap-room.XXXXXX")
trap 'rm -rf "$work"' EXIT

printf '0-fffffffffffffffe : System RAM\n' > "$work/iomem"

cc -O2 -Wall -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$kexec" -I"$fdt" -o "$work/standalone" "$here/bitmap-room-test.c" \
	"$kexec/kexec-into-auxos-load-tree.c" "$kexec/kexec-into-auxos-load-regions.c" \
	"$kexec/kexec-into-auxos-load-payload.c"
"$work/standalone" "$work/iomem"

cc -O2 -Wall -DAKL_HOST_TEST -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$native" -I"$kexec" -I"$fdt" -o "$work/app" "$here/bitmap-room-test.c" \
	"$native/tree.c" "$native/regions.c" "$native/payload.c"
"$work/app" "$work/iomem"

"$here/module-bounds-test.sh" "$top"
