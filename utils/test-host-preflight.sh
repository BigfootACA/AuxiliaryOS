#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# HOSTCC-only EFI fixture objects must not require target preflight.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 O" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
output=$(CDPATH= cd -- "$1" && pwd)
trace=$output/host-preflight.make-pn

(cd "$root" && PWD="$root" make -s -pn O="$output" ARCH=arm64 LTO=0) \
	>"$trace" 2>&1
assignment=$(grep '^target-preflight-files := ' "$trace" || true)
case "$assignment" in
	*"$output/utils/efi-fixtures/decompress-host-test.c.o"*)
		echo "HOSTCC-only EFI fixture is incorrectly in target preflight" >&2
		exit 1
		;;
esac

echo "HOSTCC-only EFI fixture is outside target preflight"
