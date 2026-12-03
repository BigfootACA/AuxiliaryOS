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

opaque_as="$output/opaque-as"
cat >"$opaque_as" <<'EOF_AS'
#!/bin/sh
case ${1-} in
--version)
	printf '%s\n' 'opaque assembler wrapper 1.0'
	exit 0
	;;
esac
exec clang --target=aarch64-linux-gnu "$@"
EOF_AS
chmod +x "$opaque_as"

opaque_output="$output/opaque"
sh "$root/scripts/probe-toolchain.sh" "$opaque_output" arm64 \
	'clang --target=aarch64-linux-gnu' \
	'clang++ --target=aarch64-linux-gnu' \
	'clang++ --target=aarch64-linux-gnu' \
	"$opaque_as" 'aarch64-linux-gnu-ar' \
	'aarch64-linux-gnu-ranlib' 'aarch64-linux-gnu-nm' \
	'aarch64-linux-gnu-ld' 0 2 8 >/dev/null

test -s "$opaque_output/toolchain-probe/asm.o"
echo "assembler probe detects capability behind an opaque assembler wrapper"
