#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

src=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
case $(uname -m) in
	aarch64) arch=arm64 ;;
	x86_64) arch=x86_64 ;;
	*) echo "unsupported host architecture" >&2; exit 1 ;;
esac
: "${O:?set O to the build directory}"
mkdir -p "$O"
cd "$src"
"${HOSTCC:-cc}" -std=gnu2x -O2 -ffreestanding -fshort-wchar -nostdinc \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Iinclude -Iinclude/stdc -Iinclude/arch -I"include/arch/$arch" \
	-Ilibs/libfdt/upstream/libfdt -DPAGE_SIZE_BITS=12 -DPHY_ADDR_BITS=48 \
	kernel/video/window/core.c kernel/tests/video/window-replay-host.c \
	-o "$O/window-replay-host"
"$O/window-replay-host"
