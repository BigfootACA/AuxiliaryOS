#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

out=${1:?pass the session build directory}
src=$(CDPATH="" cd -- "$(dirname -- "$0")/.." && pwd)
clang=${CLANG:-clang}
objcopy=${OBJCOPY:-llvm-objcopy}

golden=$(printf '%s%0368d%s' \
	'4143414d010000000001000040000000200000001000000020000000000000000807060504030201ffffffff01000000010000000000000002000000000000000100000000000000' 0 \
	'01000000ffffffff200001000000000008070605040302011716151413121110080000002000000008070605080000000300ffffffffffffffffffffffffffff04030201000000000807060504030201fbffffff0100000028272625242322210300070000100000018001002000000007000300000000003837363534333231')

for target in armv7a-none-eabi aarch64-none-elf;do
	"$clang" --target="$target" -ffreestanding -I"$src/include" \
		-c "$src/kernel/tests/fixtures/camera-wire-layout.c" -o "$out/camera-wire-$target.o"
	"$objcopy" --dump-section ".camera_wire=$out/camera-wire-$target.bin" "$out/camera-wire-$target.o"
	actual=$(od -An -tx1 -v "$out/camera-wire-$target.bin" | tr -d ' \n')
	if [ "$actual" != "$golden" ];then
		printf 'FAIL %s camera wire v1 differs from golden bytes\n' "$target"
		exit 1
	fi
	printf 'PASS %s camera wire v1 golden bytes\n' "$target"
done
