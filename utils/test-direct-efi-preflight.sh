#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Check the direct EFI object entry point and its LTO=0 boundary.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 O" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
output=$(CDPATH= cd -- "$1" && pwd)
target=$output/utils/efi-fixtures/device-path-probe.c.o
trace=$output/direct-efi-preflight.trace

(cd "$root" && PWD="$root" make --trace -B O="$output" ARCH=arm64 LTO=0 "$target") \
	>"$trace" 2>&1

stamp_line=$(grep -n "update target '$output/.toolchain-check'" "$trace" |
	head -n 1 | cut -d: -f1)
target_line=$(grep -n "update target '$target'" "$trace" |
	head -n 1 | cut -d: -f1)
if [ -z "$stamp_line" ] || [ -z "$target_line" ]; then
	echo "direct EFI preflight trace is missing a required target" >&2
	exit 1
fi
if [ "$stamp_line" -ge "$target_line" ]; then
	echo "direct EFI target ran before toolchain preflight" >&2
	exit 1
fi

if readelf -S "$target" | grep -q '\.gnu\.lto_'; then
	echo "direct EFI LTO=0 object still contains GNU LTO sections" >&2
	exit 1
fi

echo "direct EFI preflight and LTO=0 object checks passed"
