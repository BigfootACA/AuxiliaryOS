#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
out=${1:?usage: sh utils/tests/block-raw-lock.sh OUTPUT_DIRECTORY}
cc=${HOSTCC:-cc}
case "$("$cc" -dumpmachine)" in
	x86_64*) arch=x86_64;;
	aarch64*) arch=arm64;;
	*) echo "unsupported host compiler target" >&2; exit 2;;
esac
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")/../.."
"$cc" -std=gnu11 -Wall -Werror -O2 -ffunction-sections -fdata-sections \
	-ffreestanding -nostdinc -DPAGE_SIZE_BITS=12 -DPHY_ADDR_BITS=48 -Iinclude -Iinclude/stdc \
	-Iinclude/arch -I"include/arch/$arch" -Ilibs \
	utils/tests/block-raw-lock.c kernel/task/sync.c \
	kernel/drivers/storage/block/core.c kernel/drivers/storage/block/block-raw-io.c \
	-Wl,--gc-sections -o "$out/block-raw-lock"
"$out/block-raw-lock"
