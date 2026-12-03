#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Compile first-party targets and verify no blanket undef suppression is used.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"
log="$output/compiler-args.log"
wrapper="$output/aarch64-gcc-wrapper"
cat >"$wrapper" <<EOF
#!/bin/sh
printf '%s\\n' "\$*" >>"$log"
exec clang --target="\${TEST_TARGET:-riscv64}" "\$@"
EOF
chmod +x "$wrapper"
if [ "${ADAPTER_ONLY:-0}" != 1 ]; then
	make -s -C "$root" O="$output" ARCH=riscv64 LTO=0 full_defconfig
	make -s -C "$root" O="$output" ARCH=riscv64 LTO=0 CROSS_COMPILE= \
		CC="$wrapper" \
		"$output/user/libcoro/context.c.o"
	if grep -F -- '-Wno-undef' "$log"; then
		echo "first-party compile still uses blanket undef suppression" >&2
		exit 1
	fi
fi
adapter_output="$output/adapters"
mkdir -p "$adapter_output"
TEST_TARGET=aarch64-linux-gnu make -s -C "$root" O="$adapter_output" \
	ARCH=arm64 LTO=0 CROSS_COMPILE= full_defconfig
adapter_objects="
$adapter_output/libs/tinycc/adapter.c.o
$adapter_output/libs/mbedtls/auxiliaryos.c.o
$adapter_output/libs/hivex/compat/iconv.c.o
"
external_objects="
$adapter_output/libs/mbedtls/upstream/library/aes.c.o
$adapter_output/libs/hivex/lib/node.c.o
"
TEST_TARGET=aarch64-linux-gnu make -s -C "$root" O="$adapter_output" \
	ARCH=arm64 LTO=0 CROSS_COMPILE= \
	CROSS_COMPILE= CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" \
	$(printf '%s\n' "$adapter_objects $external_objects")
for object in $adapter_objects; do
	line=$(grep -F -- "$object" "$log" | tail -n 1 || true)
	[ -n "$line" ] || {
		echo "missing compile trace for first-party adapter: $object" >&2
		exit 1
	}
	case "$line" in
		*-Wno-undef*)
			echo "first-party adapter still uses blanket undef suppression: $object" >&2
			exit 1
			;;
	esac
done
for external in \
	"$root/libs/mbedtls/upstream/library" \
	"$root/libs/hivex/lib"; do
	grep -F -- "$external" "$log" | grep -F -- '-Wno-undef' >/dev/null || {
		echo "external source lost its scoped undef suppression: $external" >&2
		exit 1
	}
done
echo "first-party targets keep undef diagnostics and external scopes are narrow"
