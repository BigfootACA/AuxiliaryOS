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
wrapper="$output/aarch64-gcc-wrapper"
probe_wrapper="$output/aarch64-gcc-probe-wrapper"
probe_header="$output/undef-policy-probe.h"
cat >"$probe_header" <<'EOF'
#if GCC_TABLE_UNDEFINED_POLICY_PROBE
#endif
EOF
cat >"$wrapper" <<EOF
#!/bin/sh
exec clang --target="\${TEST_TARGET:-riscv64}" "\$@"
EOF
chmod +x "$wrapper"
cat >"$probe_wrapper" <<EOF
#!/bin/sh
probe=0
for argument do
	case "\$argument" in
			*user/libcoro/context.c|*libs/tinycc/src/adapter.c)
				probe=1 ;;
			*libs/mbedtls/auxiliaryos.c|*libs/hivex/compat/iconv.c)
				probe=1 ;;
			*libs/mbedtls/upstream/library/aes.c|*libs/hivex/lib/node.c)
				probe=1 ;;
	esac
done
if [ "\$probe" = 1 ];then
	exec clang --target="\${TEST_TARGET:-riscv64}" \
		-Wundef -include "$probe_header" "\$@"
fi
exec clang --target="\${TEST_TARGET:-riscv64}" "\$@"
EOF
chmod +x "$probe_wrapper"
if [ "${ADAPTER_ONLY:-0}" != 1 ]; then
	make -s -C "$root" O="$output" ARCH=riscv64 LTO=0 full_defconfig
	rm -f -- "$output/user/libcoro/context.c.o" \
		"$output/user/libcoro/context.c.o.d"
	make -s -C "$root" O="$output" ARCH=riscv64 LTO=0 CROSS_COMPILE= \
		CC="$wrapper" \
		"$output/user/libcoro/context.c.o"
fi
adapter_output="$output/adapters"
mkdir -p "$adapter_output"
TEST_TARGET=aarch64-linux-gnu make -s -C "$root" O="$adapter_output" \
	ARCH=arm64 LTO=0 CROSS_COMPILE=/usr/bin/aarch64-linux-gnu- \
	CC="$wrapper" CXX="$wrapper" \
	CCLD="$wrapper" full_defconfig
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
	ARCH=arm64 LTO=0 CROSS_COMPILE=/usr/bin/aarch64-linux-gnu- \
	CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" \
	$(printf '%s\n' "$adapter_objects $external_objects")

expect_undef_warning() {
	object="$1"
	name="${object##*/}"
	compile_log="$output/undef-$name.log"
	rm -f -- "$object" "$object.d"
	if TEST_TARGET=aarch64-linux-gnu \
		make -s -C "$root" O="$adapter_output" ARCH=arm64 LTO=0 \
		CROSS_COMPILE=/usr/bin/aarch64-linux-gnu- \
		CC="$probe_wrapper" CXX="$probe_wrapper" \
		CCLD="$probe_wrapper" \
		"$object" >"$compile_log" 2>&1;then
		rc=0
	else
		rc=$?
	fi
	grep -Fq 'GCC_TABLE_UNDEFINED_POLICY_PROBE' "$compile_log" || {
		echo "first-party target suppressed the undefined-macro warning: $object" >&2
		cat "$compile_log" >&2
		return 1
	}
	printf 'Wundef diagnostic reached %s (compile rc=%s)\n' "$object" "$rc"
}

expect_undef_allowed() {
	object="$1"
	name="${object##*/}"
	compile_log="$output/undef-$name.log"
	rm -f -- "$object" "$object.d"
	TEST_TARGET=aarch64-linux-gnu \
		make -s -C "$root" O="$adapter_output" ARCH=arm64 LTO=0 \
		CROSS_COMPILE=/usr/bin/aarch64-linux-gnu- \
		CC="$probe_wrapper" CXX="$probe_wrapper" \
		CCLD="$probe_wrapper" \
		"$object" >"$compile_log" 2>&1 || {
		echo "external target rejected its scoped undef probe: $object" >&2
		cat "$compile_log" >&2
		return 1
	}
	if grep -Fq 'GCC_TABLE_UNDEFINED_POLICY_PROBE' "$compile_log";then
		echo "external source did not keep the undefined-macro warning scoped: $object" >&2
		cat "$compile_log" >&2
		return 1
	fi
}

if [ "${ADAPTER_ONLY:-0}" != 1 ];then
	expect_undef_warning "$output/user/libcoro/context.c.o"
fi
for object in $adapter_objects;do
	expect_undef_warning "$object"
done
for object in $external_objects;do
	expect_undef_allowed "$object"
done
echo "first-party targets emit undef diagnostics; imported sources keep scoped suppression"
