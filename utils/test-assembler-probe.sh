#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Exercise a Clang compiler with the GNU assembler selected independently.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"

sh "$root/scripts/probe-toolchain.sh" "$output" arm64 \
	'clang --target=aarch64-linux-gnu' \
	'clang++ --target=aarch64-linux-gnu' \
	'clang++ --target=aarch64-linux-gnu' \
	'aarch64-linux-gnu-as' 'aarch64-linux-gnu-ar' \
	'aarch64-linux-gnu-ranlib' 'aarch64-linux-gnu-nm' \
	'aarch64-linux-gnu-ld' 0 2 8 >/dev/null

test -s "$output/toolchain-probe/asm.o"
echo "assembler probe used the selected GNU assembler"
