#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
top=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
: "${O:?set O to the session build directory}"
case $(uname -m) in
	aarch64)host_arch=arm64;;
	x86_64)host_arch=x86_64;;
	*)echo 'unsupported host architecture' >&2;exit 2;;
esac
mkdir -p "$O"
"${HOSTCC:-cc}" -std=gnu23 -fno-builtin -Wall -Wextra -Werror \
	-Wno-sign-compare -Wno-type-limits -DPAGE_SIZE_BITS=12 -DPHY_ADDR_BITS=48 \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$top/include" -I"$top/include/stdc" -I"$top/include/arch" \
	-I"$top/include/arch/$host_arch" -I"$top/libs" \
	"$top/tests/fd-close-exec.c" -o "$O/fd-close-exec-test"
"$O/fd-close-exec-test"
