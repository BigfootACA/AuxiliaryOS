#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Verify that production libc uses the target runtime's half-float helpers.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"
runtime_source="$output/runtime.c"
runtime_object="$output/runtime.o"
runtime_archive="$output/runtime.a"
tf_symbols='__addtf3 __divtf3 __eqtf2 __extenddftf2 __extendsftf2
__fixtfdi __floatditf __floatsitf __getf2 __gttf2 __letf2 __lttf2
__multf3 __netf2 __subtf3 __trunctfdf2 __trunctfsf2 __unordtf2
__fixunstfdi __floatunditf'
: >"$runtime_source"
for symbol in $tf_symbols __extendhfsf2 __truncsfhf2; do
	printf 'void %s(void) {}\n' "$symbol" >>"$runtime_source"
done
printf 'unsigned long __stack_chk_guard;\n' >>"$runtime_source"
cc -c "$runtime_source" -o "$runtime_object"
ar rcs "$runtime_archive" "$runtime_object"
wrapper="$output/runtime-cc"
cat >"$wrapper" <<EOF
#!/bin/sh
case " \$* " in
*' -print-libgcc-file-name '*) echo "$runtime_archive"; exit 0;;
esac
case " \$* " in
*' -c '*) exec clang --target=x86_64-linux-gnu "\$@";;
*) exec clang --target=x86_64-linux-gnu -fuse-ld=lld "\$@";;
esac
EOF
chmod +x "$wrapper"
make -s -C "$root" O="$output" ARCH=x86_64 LTO=0 \
	CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" full_defconfig
target="$output/user/libc/math.c.o"
make -s -C "$root" O="$output" ARCH=x86_64 LTO=0 \
	CC="$wrapper" CXX="$wrapper" CCLD="$wrapper" "$target"
nm_cmd=$(command -v llvm-nm || command -v nm)
stub=$(awk -F= '$1=="HALF_FLOAT_STUBS" {print $2}' "$output/.toolchain-info")
case $stub in
0|1) ;;
*) echo "toolchain probe did not report half-float runtime support" >&2; exit 1;;
esac
defined=$($nm_cmd -g --defined-only "$target" | grep -c '__extendhfsf2' || true)
if [ "$stub" = 0 ] && [ "$defined" != 0 ]; then
	echo "production libc overrides a runtime half-float helper" >&2
	exit 1
fi
if [ "$stub" = 1 ] && [ "$defined" = 0 ]; then
	echo "production libc omitted required half-float stubs" >&2
	exit 1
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
"$wrapper" "$caller_source" "$target" "$runtime_object" -o "$caller_binary"
"$caller_binary"
for symbol in $tf_symbols; do
	if $nm_cmd -g --defined-only "$target" | grep -qw "$symbol"; then
		echo "production libc defines a runtime long-double helper: $symbol" >&2
		exit 1
	fi
done
gcc_output="$output/gcc-x86_64"
gcc_cc=${GCC_X86_64_CC:-gcc}
gcc_cxx=${GCC_X86_64_CXX:-g++}
gcc_ccld=${GCC_X86_64_CCLD:-$gcc_cxx}
make -s -C "$root" O="$gcc_output" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
	CC="$gcc_cc" CXX="$gcc_cxx" CCLD="$gcc_ccld" full_defconfig
gcc_target="$gcc_output/user/libc/math.c.o"
make -s -C "$root" O="$gcc_output" ARCH=x86_64 LTO=0 CROSS_COMPILE= \
	CC="$gcc_cc" CXX="$gcc_cxx" CCLD="$gcc_ccld" "$gcc_target"
gcc_stub=$(awk -F= '$1=="HALF_FLOAT_STUBS" {print $2}' \
	"$gcc_output/.toolchain-info")
[ "$gcc_stub" = 0 ] || {
	echo "GCC x86_64 runtime probe unexpectedly requests half-float stubs" >&2
	exit 1
}
gcc_defined=$($nm_cmd -g --defined-only "$gcc_target" |
	grep -c '__extendhfsf2' || true)
[ "$gcc_defined" = 0 ] || {
	echo "GCC x86_64 libc output defines a runtime half-float helper" >&2
	exit 1
}
	"$gcc_cc" "$caller_source" "$gcc_target" "$runtime_object" -o \
	"$gcc_output/tf-runtime"
"$gcc_output/tf-runtime"
for symbol in $tf_symbols; do
	if $nm_cmd -g --defined-only "$gcc_target" | grep -qw "$symbol"; then
		echo "GCC x86_64 libc output defines a runtime long-double helper: $symbol" >&2
		exit 1
	fi
done
echo "production libc matches the probed runtime; GCC x86_64 output is unchanged"
