#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Verify measured toolchain flags before a production recipe and after a
# same-path toolchain replacement.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 O" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
output=$(CDPATH= cd -- "$1" && pwd)
tool_dir=$output/toolchain
mkdir -p "$tool_dir"
cc_link=$tool_dir/aarch64-linux-gnu-gcc
cc_v1=$tool_dir/aarch64-linux-gnu-gcc-v1
cc_v2=$tool_dir/aarch64-linux-gnu-gcc-v2
cat >"$cc_v1" <<'EOF'
#!/bin/sh
exec /usr/bin/aarch64-linux-gnu-gcc "$@"
EOF
cat >"$cc_v2" <<'EOF'
#!/bin/sh
if [ "${1-}" = --version ]; then
	echo 'aarch64-linux-gnu-gcc same-path toolchain replacement'
	shift
fi
exec /usr/bin/aarch64-linux-gnu-gcc "$@"
EOF
chmod +x "$cc_v1" "$cc_v2"
ln -s aarch64-linux-gnu-gcc-v1 "$cc_link"
common="ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-"
common="$common CC=$cc_link"
common="$common CXX=/usr/bin/aarch64-linux-gnu-g++"
common="$common CCLD=/usr/bin/aarch64-linux-gnu-g++"
target=$output/utils/efi-fixtures/device-path-probe.c.o

run_make()
{
	# shellcheck disable=SC2086
	PWD="$root" make -s -C "$root" O="$output" $common "$@"
}

# The first invocation must create and include measured LTO=0 values.  The
# production recipe is a separate invocation because kconfig requires that
# configuration goals stand alone.
run_make LTO=0 full_defconfig
run_make LTO=0 "$target"
grep -q '^TOOLCHAIN_LTO_COMPILE_FLAGS := -fno-lto$' \
	"$output/.toolchain-info.mk"
if readelf -S "$target" | grep -q '\.gnu\.lto_'; then
	echo "LTO=0 production object contains GNU LTO sections" >&2
	exit 1
fi

# Switching the same O= to LTO=1 must replace measured flags before the
# production recipe parses its command line.
run_make LTO=1 "$target"
grep -q '^TOOLCHAIN_LTO_COMPILE_FLAGS := -flto=' \
	"$output/.toolchain-info.mk"
grep -q '^TOOLCHAIN_AR_PLUGIN_FLAGS := --plugin ' \
	"$output/.toolchain-info.mk"
if ! readelf -S "$target" | grep -q '\.gnu\.lto_'; then
	echo "LTO=1 production object has no GNU LTO sections" >&2
	exit 1
fi

old_input=$(cat "$output/.toolchain-input")
next_link=$tool_dir/aarch64-linux-gnu-gcc.next
ln -s aarch64-linux-gnu-gcc-v2 "$next_link"
mv -Tf "$next_link" "$cc_link"

# The command string is unchanged, but the resolved tool and --version are
# different.  Force the same production recipe to observe the replacement.
run_make LTO=1 -B "$target"
new_input=$(cat "$output/.toolchain-input")
[ "$old_input" != "$new_input" ] || {
	echo "same-path toolchain replacement did not invalidate input" >&2
	exit 1
}
grep -q 'CC_VERSION=.*same-path toolchain replacement' \
	"$output/.toolchain-input"

echo "LTO restart and same-path toolchain replacement covered production recipe"
