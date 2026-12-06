#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
target=${1:?usage: check-build.sh auxiliaryos|host|emscripten|wasi OUTPUT_DIR}
out=${2:?output directory required}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")/../../.."
unset QEMU_CPU
case "$target" in
auxiliaryos)
	exec make O="$out" ARCH="${ARCH:-arm64}" -j"${JOBS:-8}" "$out/user/auxinstall-selftest.elf"
	;;
host) compiler=${CC:-cc} ;;
emscripten) compiler=${EMCC:-emcc} ;;
wasi) compiler=${WASI_CC:-${WASI_SDK_PATH:?set WASI_SDK_PATH or WASI_CC}/bin/clang} ;;
*) echo "unknown target: $target" >&2; exit 2 ;;
esac
src=user/libauxinstall
mono=libs/monocypher/upstream/src
if [ "$target" = host ]; then
	python3 "$src/tests/vector-header.py" "$src/tests/vectors.json" > "$out/auxinstall-vectors.h"
	"$compiler" -std=c11 -Wall -Wextra -Werror ${CFLAGS:-} \
		-Iinclude -I"$out" -I"$mono" -I"$mono/optional" \
		"$src"/*.c "$src/tests/selftest.c" "$mono/monocypher.c" "$mono/optional/monocypher-ed25519.c" \
		-o "$out/auxinstall-selftest"
	python3 "$src/tests/verify-vectors.py" --c-check "$out/auxinstall-selftest"
else
	for file in "$src"/*.c "$mono/monocypher.c" "$mono/optional/monocypher-ed25519.c"; do
		"$compiler" -std=c11 -ffreestanding -Wall -Wextra -Werror \
			-Iinclude -I"$mono" -I"$mono/optional" -c "$file" -o "$out/${file##*/}.o"
	done
fi
