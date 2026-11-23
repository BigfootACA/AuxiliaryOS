#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Verify that production libc uses the target runtime's half-float helpers,
# and falls back to its own ABI-correct wrappers when the runtime lacks them.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}

failures=0
fail(){
	echo "FAIL: $*" >&2
	failures=$((failures+1))
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"

tf_symbols='__addtf3 __divtf3 __eqtf2 __extenddftf2 __extendsftf2
__fixtfdi __floatditf __floatsitf __getf2 __gttf2 __letf2 __lttf2
__multf3 __netf2 __subtf3 __trunctfdf2 __trunctfsf2 __unordtf2
__fixunstfdi __floatunditf'
half_symbols='__extendhfsf2 __truncsfhf2 __truncdfhf2'

write_runtime(){
	local target="$1" with_half="$2" symbol
	: >"$target.c"
	for symbol in $tf_symbols; do
		printf 'void %s(void) {}\n' "$symbol" >>"$target.c"
	done
	if [ "$with_half" = 1 ]; then
		for symbol in $half_symbols; do
			printf 'void %s(void) {}\n' "$symbol" >>"$target.c"
		done
	fi
	printf 'unsigned long __stack_chk_guard;\n' >>"$target.c"
	cc -c "$target.c" -o "$target.o"
	ar rcs "$target.a" "$target.o"
}

write_runtime "$output/runtime-full" 1
write_runtime "$output/runtime-nohalf" 0

write_wrapper(){
	local target="$1" archive="$2"
	cat >"$target" <<EOF
#!/bin/sh
case " \$* " in
*' -print-libgcc-file-name '*) echo "$archive"; exit 0;;
esac
case " \$* " in
*' -c '*) exec clang --target=x86_64-linux-gnu "\$@";;
*) exec clang --target=x86_64-linux-gnu -fuse-ld=lld "\$@";;
esac
EOF
	chmod +x "$target"
}

write_wrapper "$output/runtime-full-cc" "$output/runtime-full.a"
write_wrapper "$output/runtime-nohalf-cc" "$output/runtime-nohalf.a"
nm_cmd=$(command -v llvm-nm || command -v nm)

defined_half(){
	$nm_cmd -g --defined-only "$1" |
		grep -E ' (T|W) (__extendhfsf2|__truncsfhf2|__truncdfhf2)$' || true
}

build_case(){
	local dir="$1" wrapper="$2"
	make -s -C "$root" O="$dir" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
		CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" full_defconfig
	make -s -C "$root" O="$dir" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
		CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" \
		"$dir/libc/libgcc.c.o" "$dir/libc/builtin.a" \
		"$dir/user/libc/math.c.o"
}

# Runtime with all three helpers: production libc must not export half-float
# helpers that would shadow the runtime.
clang_with_runtime="$output/clang-runtime"
build_case "$clang_with_runtime" "$output/runtime-full-cc"
stub=$(awk -F= '$1=="HALF_FLOAT_STUBS" {print $2}' \
	"$clang_with_runtime/.toolchain-info")
[ "$stub" = 0 ] || {
	fail "clang x86_64 runtime probe unexpectedly requests half-float stubs"
}
[ -z "$(defined_half "$clang_with_runtime/libc/libgcc.c.o")" ] || {
	fail "production libc overrides a runtime half-float helper"
}
[ -z "$(defined_half "$clang_with_runtime/user/libc/math.c.o")" ] || {
	fail "production libc math object defines a half-float helper"
}

# Runtime without half-float helpers: production libc must define weak ABI
# wrappers and expose no trap stubs from math.c.
clang_no_runtime="$output/clang-nohalf"
build_case "$clang_no_runtime" "$output/runtime-nohalf-cc"
stub=$(awk -F= '$1=="HALF_FLOAT_STUBS" {print $2}' \
	"$clang_no_runtime/.toolchain-info")
[ "$stub" = 1 ] || {
	fail "clang x86_64 no-runtime probe did not request half-float wrappers"
}
for symbol in $half_symbols; do
	$nm_cmd -g --defined-only "$clang_no_runtime/libc/libgcc.c.o" |
		grep -q " W $symbol$" || {
		fail "production libc omitted weak half-float wrapper: $symbol"
	}
done
[ -z "$(defined_half "$clang_no_runtime/user/libc/math.c.o")" ] || {
	fail "production libc math object defines a half-float helper"
}

caller_source="$output/half-float-call.c"
caller_object="$output/half-float-call.o"
caller_binary="$output/half-float-call"
cat >"$caller_source" <<'EOF'
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t float_to_bits(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static float float_from_bits(uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

static double double_from_bits(uint64_t bits)
{
	double value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

static _Float16 half_from_bits(uint16_t bits)
{
	_Float16 value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

static uint16_t half_to_bits(_Float16 value)
{
	uint16_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static __attribute__((noinline)) float extend_half(_Float16 value)
{
	return value;
}

static __attribute__((noinline)) _Float16 truncate_float(float value)
{
	return value;
}

static __attribute__((noinline)) _Float16 truncate_double(double value)
{
	return value;
}

static int check_extend(uint16_t half, uint32_t expected)
{
	uint32_t got = float_to_bits(extend_half(half_from_bits(half)));

	if (got != expected) {
		fprintf(stderr, "extend %#x: got %#x expected %#x\n",
			half, got, expected);
		return 1;
	}
	return 0;
}

static int check_float(uint32_t input, uint16_t expected)
{
	uint16_t got = half_to_bits(truncate_float(
		float_from_bits(input)));

	if (got != expected) {
		fprintf(stderr, "float %#x: got %#x expected %#x\n",
			input, got, expected);
		return 1;
	}
	return 0;
}

static int check_double(uint64_t input, uint16_t expected)
{
	uint16_t got = half_to_bits(truncate_double(double_from_bits(input)));

	if (got != expected) {
		fprintf(stderr, "double %#llx: got %#x expected %#x\n",
			(unsigned long long)input, got, expected);
		return 1;
	}
	return 0;
}

int main(void)
{
	int failed = 0;
	uint32_t half;

	failed += check_extend(0x7c01U, 0x7fc02000U);
	failed += check_extend(0x7e00U, 0x7fc00000U);
	failed += check_extend(0x0001U, 0x33800000U);
	failed += check_extend(0x7bffU, 0x477fe000U);
	failed += check_extend(0xfc00U, 0xff800000U);
	failed += check_float(0x3f801000U, 0x3c00U);
	failed += check_float(0x3f803000U, 0x3c02U);
	failed += check_float(0x33000000U, 0x0000U);
	failed += check_float(0x33000001U, 0x0001U);
	failed += check_float(0x477ff000U, 0x7c00U);
	failed += check_double(0x40abea000b742f50ULL, 0x6afbU);
	failed += check_double(0x3ff0020000000000ULL, 0x3c00U);
	for (half = 0; half <= 0xffffU; half++) {
		uint16_t expected = (uint16_t)half;
		uint16_t got;

		if ((expected & 0x7c00U) == 0x7c00U && (expected & 0x03ffU) &&
		    !(expected & 0x0200U))
			expected |= 0x0200U;
		got = half_to_bits(truncate_float(extend_half(
			half_from_bits((uint16_t)half))));
		if (got != expected) {
			fprintf(stderr, "roundtrip %#x: got %#x expected %#x\n",
				half, got, expected);
			failed++;
			break;
		}
	}
	if (failed) {
		fprintf(stderr, "%d half-float ABI checks failed\n", failed);
		return 1;
	}
	puts("half-float ABI ok");
	return 0;
}
EOF
clang --target=x86_64-linux-gnu -O2 -ffreestanding -fno-builtin \
	-c "$caller_source" -o "$caller_object"
for symbol in $half_symbols; do
	$nm_cmd -u "$caller_object" | grep -qw "$symbol" || {
		fail "compiler did not emit a half-float libcall: $symbol"
	}
done
"$output/runtime-nohalf-cc" "$caller_object" \
	"$clang_no_runtime/libc/libgcc.c.o" "$output/runtime-nohalf.o" \
	-nodefaultlibs -lc -o "$caller_binary"
if ! "$caller_binary" >"$output/half-float-call.log" 2>&1; then
	fail "compiler-generated half-float libcalls failed"
	cat "$output/half-float-call.log" >&2
elif ! grep -Fq 'half-float ABI ok' "$output/half-float-call.log"; then
	fail "compiler-generated half-float test produced no success line"
fi

caller_source="$output/tf-runtime.c"
caller_binary="$output/tf-runtime"
{
	for symbol in $tf_symbols; do
		printf 'extern void %s(void);\n' "$symbol"
	done
	printf 'int main(void){'
	for symbol in $tf_symbols; do
		printf '%s();' "$symbol"
	done
	printf 'return 0;}\n'
} >"$caller_source"
"$output/runtime-full-cc" "$caller_source" \
	"$clang_with_runtime/user/libc/math.c.o" "$output/runtime-full.o" \
	-o "$caller_binary"
"$caller_binary"
for symbol in $tf_symbols; do
	if $nm_cmd -g --defined-only "$clang_with_runtime/user/libc/math.c.o" |
		grep -qw "$symbol"; then
		fail "production libc defines a runtime long-double helper: $symbol"
	fi
done

gcc_output="$output/gcc-x86_64"
gcc_cc=${GCC_X86_64_CC:-gcc}
gcc_cxx=${GCC_X86_64_CXX:-g++}
gcc_ccld=${GCC_X86_64_CCLD:-$gcc_cxx}
make -s -C "$root" O="$gcc_output" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
	CC="$gcc_cc" CXX="$gcc_cxx" CCLD="$gcc_ccld" full_defconfig
make -s -C "$root" O="$gcc_output" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
	CC="$gcc_cc" CXX="$gcc_cxx" CCLD="$gcc_ccld" \
	"$gcc_output/libc/libgcc.c.o" "$gcc_output/libc/builtin.a" \
	"$gcc_output/user/libc/math.c.o"
gcc_stub=$(awk -F= '$1=="HALF_FLOAT_STUBS" {print $2}' \
	"$gcc_output/.toolchain-info")
[ "$gcc_stub" = 0 ] || {
	fail "GCC x86_64 runtime probe unexpectedly requests half-float stubs"
}
[ -z "$(defined_half "$gcc_output/libc/libgcc.c.o")" ] || {
	fail "GCC x86_64 libc output defines a runtime half-float helper"
}
[ -z "$(defined_half "$gcc_output/user/libc/math.c.o")" ] || {
	fail "GCC x86_64 libc math object defines a half-float helper"
}
"$gcc_cc" "$caller_source" "$gcc_output/user/libc/math.c.o" \
	"$output/runtime-full.o" -o "$gcc_output/tf-runtime"
"$gcc_output/tf-runtime"
for symbol in $tf_symbols; do
	if $nm_cmd -g --defined-only "$gcc_output/user/libc/math.c.o" |
		grep -qw "$symbol"; then
		fail "GCC x86_64 libc output defines a runtime long-double helper: $symbol"
	fi
done
if [ "$failures" -ne 0 ]; then
	echo "$failures half-float runtime checks failed" >&2
	exit 1
fi
echo "production libc matches the probed runtime; GCC x86_64 output is unchanged"
