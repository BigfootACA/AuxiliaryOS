#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Validate the target compiler family, target, language modes, binutils, and
# (when requested) the GCC LTO plugin.  All temporary files stay below O.

set -eu

warning_policy_file=$(dirname "$0")/Makefile.warn

die()
{
	echo "toolchain-check: $*" >&2
	exit 1
}

[ "$#" -eq 13 ] || die "internal usage error (expected 13 arguments)"
out=$1
arch=$2
cc_cmd=$3
cxx_cmd=$4
ccld_cmd=$5
as_cmd=$6
ar_cmd=$7
ranlib_cmd=$8
nm_cmd=$9
ld_cmd=${10}
lto=${11}
optimize=${12}
lto_jobs=${13}

case $lto in
0|1) ;;
*) die "LTO must be 0 or 1 (got $lto)" ;;
esac
[ "$lto" = 0 ] || [ "$optimize" != 0 ] || \
	die "LTO=1 requires OPTIMIZE to be non-zero (use LTO=0 for an unoptimized build)"
[ -r "$warning_policy_file" ] || die "warning policy is missing: $warning_policy_file"

policy_flags()
{
	awk -v language="$1" '$1 == "#" && $2 == "warning-policy" && \
		$3 == language { print $4 }' "$warning_policy_file"
}

compiler_option_supported()
{
	language=$1
	command=$2
	shift 2
	printf '%s\n' 'int compiler_option_probe;' |
		sh -c "set -- $command; exec \"\$@\" -Werror $* -x '$language' -c -o /dev/null -" \
		>/dev/null 2>&1
}

mkdir -p "$out"
probe=$out/toolchain-probe
rm -rf "$probe"
mkdir -p "$probe"

version_line()
{
	language=$1
	cmd=$2
	set -- $cmd
	[ "$#" -gt 0 ] || die "empty compiler command"
	line=$(sh "$(dirname "$0")/cc-version.sh" "$language" "$@") || \
		die "$language compiler could not be identified: $cmd"
	printf '%s\n' "$line"
}

cc_version=$(version_line c "$cc_cmd")
cxx_version=$(version_line c++ "$cxx_cmd")
ccld_version=$(version_line c++ "$ccld_cmd")
cc_family=$(printf '%s\n' "$cc_version" | awk '{print $1}')
cc_num=$(printf '%s\n' "$cc_version" | awk '{print $2}')
cc_dotted=$(printf '%s\n' "$cc_version" | awk '{print $3}')
cxx_family=$(printf '%s\n' "$cxx_version" | awk '{print $1}')
ccld_family=$(printf '%s\n' "$ccld_version" | awk '{print $1}')
ccx_num=$(printf '%s\n' "$cxx_version" | awk '{print $2}')
ccld_num=$(printf '%s\n' "$ccld_version" | awk '{print $2}')

[ "$cc_family" = "$cxx_family" ] || die "CC and CXX compiler families differ"
[ "$cc_family" = "$ccld_family" ] || die "CC and CCLD compiler families differ"
[ "$cc_num" = "$ccx_num" ] || die "CC and CXX compiler versions differ"
[ "$cc_num" = "$ccld_num" ] || die "CC and CCLD compiler versions differ"

set -- $cc_cmd
[ "$#" -gt 0 ] || die "empty CC command"
cc=$1
cc_target=$(sh -c "set -- $cc_cmd; exec \"\$@\" -dumpmachine" 2>/dev/null) || \
	die "CC cannot report its target"
ccx_target=$(sh -c "set -- $cxx_cmd; exec \"\$@\" -dumpmachine" 2>/dev/null) || \
	die "CXX cannot report its target"
ccld_target=$(sh -c "set -- $ccld_cmd; exec \"\$@\" -dumpmachine" 2>/dev/null) || \
	die "CCLD cannot report its target"
[ "$cc_target" = "$ccx_target" ] || die "CC and CXX targets differ"
[ "$cc_target" = "$ccld_target" ] || die "CC and CCLD targets differ"
case $arch:$cc_target in
arm64:aarch64*-linux*) ;;
arm64:*) die "arm64 target compiler is not a little-endian AArch64 Linux driver: $cc_target" ;;
x86_64:x86_64*-linux*) ;;
x86_64:*) die "x86_64 target compiler is not an x86_64 Linux driver: $cc_target" ;;
riscv64:riscv64*) ;;
riscv64:*) die "riscv64 target compiler is not a RISC-V Linux driver: $cc_target" ;;
riscv32:riscv32*) ;;
riscv32:*) die "riscv32 target compiler is not a RISC-V Linux driver: $cc_target" ;;
arm:arm*-*) ;;
arm:*) die "arm target compiler is not an ARM driver: $cc_target" ;;
*) ;;
esac

byte_order=$(
	printf '%s\n' '#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__' '#error big endian' '#endif' \
		| sh -c "set -- $cc_cmd; exec \"\$@\" -E -P -x c -" >/dev/null 2>&1
) || die "compiler target is not little endian: $cc_target"

printf '%s\n' \
	'#include <stddef.h>' \
	'int main(void) { typeof_unqual(1) value = 0; return value; }' \
	| sh -c "set -- $cc_cmd; exec \"\$@\" -std=gnu23 -Werror -x c -c -o '$probe/c23.o' -" \
	>/dev/null 2>"$probe/c23.err" || die "C23 target probe failed: $(cat "$probe/c23.err")"
printf '%s\n' \
	'consteval int compiler_consteval() { return 0; }' \
	'int main() { return compiler_consteval(); }' \
	| sh -c "set -- $cxx_cmd; \"\$@\" -std=gnu++20 \
		-Wno-unused-command-line-argument -Werror -x c++ \
		-c -o '$probe/cxx20.o' -" \
	>/dev/null 2>"$probe/cxx20.err" || \
		die "C++20 target probe failed: $(cat "$probe/cxx20.err")"

if [ "$arch" = arm64 ] && [ "$cc_family" = gcc ]; then
	for flag in $(policy_flags c); do
		printf '%s\n' 'int compiler_warning_probe;' |
			sh -c "set -- $cc_cmd; exec \"\$@\" \
				-std=gnu23 \
				-Werror '$flag' -x c -c -o /dev/null -" \
			>/dev/null 2>"$probe/warning.err" || \
			die "mandatory C warning option is unavailable: $flag"
	done
	for flag in $(policy_flags 'c++'); do
		printf '%s\n' 'int compiler_warning_probe;' |
			sh -c "set -- $cxx_cmd; exec \"\$@\" \
				-std=gnu++20 -Wno-unused-command-line-argument \
				-Werror '$flag' -x c++ -c -o /dev/null -" \
			>/dev/null 2>"$probe/cxx-warning.err" || \
			die "mandatory C++ warning option is unavailable: $flag"
	done
fi

case $arch in
arm64) asm_instruction='mov x0, x0';;
x86_64) asm_instruction='mov %rax, %rax';;
riscv64|riscv32) asm_instruction='addi x0, x0, 0';;
arm) asm_instruction='mov r0, r0';;
*) die "unsupported architecture for assembler probe: $arch";;
esac
assembler_probe()
{
	printf '%s\n' '.text' '.global compiler_asm_probe' \
		'compiler_asm_probe:' "$asm_instruction" |
		sh -c "set -- $as_cmd; \"\$@\" -c -x assembler \
			-o '$probe/asm.o' -" \
		>/dev/null 2>"$probe/asm-llvm.err" && return 0

	printf '%s\n' '.text' '.global compiler_asm_probe' \
		'compiler_asm_probe:' "$asm_instruction" |
		sh -c "set -- $as_cmd; \"\$@\" -o '$probe/asm.o' -" \
		>/dev/null 2>"$probe/asm-gnu.err"
}

if ! assembler_probe; then
	cat "$probe/asm-llvm.err" "$probe/asm-gnu.err" >"$probe/asm.err"
	die "assembler target probe failed: $(cat "$probe/asm.err")"
fi

printf '%s\n' 'void compiler_link_probe(void) {}' \
	| sh -c "set -- $cc_cmd; exec \"\$@\" -std=gnu23 -Werror -x c -c -o '$probe/link.o' -" \
	>/dev/null 2>"$probe/link-compile.err" || \
	die "link input probe failed: $(cat "$probe/link-compile.err")"
printf '%s\n' 'ENTRY(compiler_link_probe)' > "$probe/link.lds"
sh -c "set -- $ccld_cmd; \"\$@\" -nostdlib -no-pie \
	-Wl,-T,'$probe/link.lds' '$probe/link.o' -o '$probe/probe.elf'" \
	>/dev/null 2>"$probe/link.err" || die "linker driver probe failed: $(cat "$probe/link.err")"

readelf_cmd=$(dirname "$cc")/$(printf '%s' "$cc_target" | sed 's/-$//')-readelf
if ! command -v "$readelf_cmd" >/dev/null 2>&1; then
	readelf_cmd=$(printf '%s' "$cc_target" | sed 's/-unknown-/-/')-readelf
fi
if ! command -v "$readelf_cmd" >/dev/null 2>&1; then
	readelf_cmd=$(printf '%s' "$cc_target" | sed 's/-$//')-readelf
fi
if ! command -v "$readelf_cmd" >/dev/null 2>&1; then
	readelf_cmd=readelf
fi
[ -x "$(command -v "$readelf_cmd" 2>/dev/null || true)" ] || \
	die "cannot find readelf for $cc_target"
readelf_output=$($readelf_cmd -h "$probe/probe.elf") || die "readelf failed for linked probe"
case $arch in
arm64|x86_64|riscv64) elf_class='ELF64';;
arm|riscv32) elf_class='ELF32';;
*) die "unsupported architecture for ELF probe: $arch";;
esac
printf '%s\n' "$readelf_output" | grep -q "Class:.*$elf_class" || \
	die "linked probe is not $elf_class"
case $arch in
arm64) machine='AArch64';;
x86_64) machine='X86-64';;
riscv64|riscv32) machine='RISC-V';;
arm) machine='ARM';;
esac
printf '%s\n' "$readelf_output" | grep -q "Machine:.*$machine" || \
	die "linked probe has an unexpected machine"

tool_version()
{
	name=$1
	cmd=$2
	set -- $cmd
	[ "$#" -gt 0 ] || die "$name command is empty"
	path=$(command -v "$1" 2>/dev/null || true)
	[ -n "$path" ] || die "$name tool is not found: $1"
	version=$($1 --version 2>&1 | head -n 1) || die "$name tool cannot report a version"
	printf '%s\t%s\t%s\n' "$name" "$path" "$version"
}

runtime_library=''
if [ "$cc_family" = clang ]; then
	runtime=''
	set -- $cc_cmd
	for option in "$@"; do
		case $option in
		--rtlib=*) runtime=${option#--rtlib=};;
		esac
	done
	if [ -n "$runtime" ]; then
		runtimes=$runtime
	else
		runtimes='compiler-rt libgcc'
	fi
	for runtime in $runtimes; do
		candidate=$(sh -c "set -- $cc_cmd; exec \"\$@\" \
			--rtlib=$runtime -print-libgcc-file-name" 2>/dev/null || true)
		if [ -f "$candidate" ]; then
			runtime_library=$candidate
			break
		fi
	done
else
	runtime_library=$(sh -c "set -- $cc_cmd; exec \"\$@\" \
		-print-libgcc-file-name" 2>/dev/null || true)
fi
half_float_stubs=1
if [ -n "$runtime_library" ] && [ -f "$runtime_library" ]; then
	set -- $nm_cmd
	if [ "$#" -gt 0 ]; then
		runtime_symbols=$("$@" -g --defined-only "$runtime_library" 2>/dev/null || true)
		if printf '%s\n' "$runtime_symbols" | grep -qw '__extendhfsf2' &&
			printf '%s\n' "$runtime_symbols" | grep -qw '__truncsfhf2' &&
			printf '%s\n' "$runtime_symbols" | grep -qw '__truncdfhf2'; then
			half_float_stubs=0
		fi
	fi
fi

{
	printf 'CC_FAMILY=%s\n' "$cc_family"
	printf 'CC_VERSION=%s\n' "$cc_dotted"
	printf 'CC_VERSION_NUM=%s\n' "$cc_num"
	printf 'CC_TARGET=%s\n' "$cc_target"
	if [ "$lto" = 1 ] && [ "$cc_family" = gcc ]; then
		printf 'LTO_MODE=gcc\n'
	elif [ "$lto" = 1 ]; then
		printf 'LTO_MODE=thin\n'
	else
		printf 'LTO_MODE=none\n'
	fi
	printf 'CC=%s\nCXX=%s\nCCLD=%s\n' "$cc_cmd" "$cxx_cmd" "$ccld_cmd"
	printf 'HALF_FLOAT_STUBS=%s\n' "$half_float_stubs"
	tool_version AS "$as_cmd"
	tool_version AR "$ar_cmd"
	tool_version RANLIB "$ranlib_cmd"
	tool_version NM "$nm_cmd"
	tool_version LD "$ld_cmd"
} > "$out/.toolchain-info.new"
mv -f "$out/.toolchain-info.new" "$out/.toolchain-info"

 lto_compile_flags=''
 lto_link_flags=''
if [ "$lto" = 1 ]; then
	if [ "$cc_family" = clang ]; then
		lto_compile_flags='-flto=thin'
		lto_link_flags="-flto=thin -Wl,--thinlto-jobs=$lto_jobs"
	fi
	if [ "$cc_family" = gcc ]; then
		lto_compile_flags="-flto=$lto_jobs -fno-fat-lto-objects"
		compiler_option_supported c "$cc_cmd" "-flto=$lto_jobs" || \
			die "CC does not support $lto_compile_flags"
		compiler_option_supported c "$cc_cmd" -fno-fat-lto-objects || \
			die "CC does not support $lto_compile_flags"
		lto_link_flags="-flto=$lto_jobs"
		if compiler_option_supported c++ "$ccld_cmd" -fuse-linker-plugin; then
			lto_link_flags="$lto_link_flags -fuse-linker-plugin"
		fi
		if compiler_option_supported c++ "$ccld_cmd" -Werror=lto-type-mismatch; then
			lto_link_flags="$lto_link_flags -Werror=lto-type-mismatch"
		fi
		plugin=$(sh -c "set -- $cc_cmd; exec \"\$@\" \
			-print-file-name=liblto_plugin.so" 2>/dev/null) || \
			die "CC cannot resolve liblto_plugin.so"
		[ -r "$plugin" ] && [ -f "$plugin" ] || \
			die "GCC LTO plugin is not readable: $plugin"
		cxx_plugin=$(sh -c "set -- $cxx_cmd; exec \"\$@\" \
			-print-file-name=liblto_plugin.so" 2>/dev/null) || true
		ccld_plugin=$(sh -c "set -- $ccld_cmd; exec \"\$@\" \
			-print-file-name=liblto_plugin.so" 2>/dev/null) || true
		[ "$plugin" = "$cxx_plugin" ] || die "CXX uses a different LTO plugin"
		[ "$plugin" = "$ccld_plugin" ] || die "CCLD uses a different LTO plugin"
		printf 'LTO_PLUGIN=%s\n' "$plugin" >> "$out/.toolchain-info"

		set -- $ar_cmd; ar=$1
		set -- $ranlib_cmd; ranlib=$1
		set -- $nm_cmd; nm=$1
		set -- $ccld_cmd; ccld=$1
		ar_plugin_args=
		ranlib_plugin_args=
		nm_plugin_args=
		if "$ar" --plugin "$plugin" --version >/dev/null 2>&1; then
			ar_plugin_args="--plugin $plugin"
		fi
		if "$ranlib" --plugin "$plugin" --version >/dev/null 2>&1; then
			ranlib_plugin_args="--plugin $plugin"
		fi
		if "$nm" --plugin "$plugin" --version >/dev/null 2>&1; then
			nm_plugin_args="--plugin $plugin"
		fi
		printf 'AR_PLUGIN_FLAGS=%s\nRANLIB_PLUGIN_FLAGS=%s\n' \
			"$ar_plugin_args" "$ranlib_plugin_args" >> "$out/.toolchain-info"
		printf 'NM_PLUGIN_FLAGS=%s\n' "$nm_plugin_args" >> "$out/.toolchain-info"
		cat > "$probe/lto-def.c" <<'EOF'
void lto_archive_symbol(void) {}
EOF
		cat > "$probe/lto-ref.c" <<'EOF'
void lto_archive_symbol(void);
void lto_reference(void) { lto_archive_symbol(); }
EOF
		cat > "$probe/lto-cxx.cpp" <<'EOF'
extern "C" void lto_cxx_symbol(void) {}
EOF
		$cc $lto_compile_flags -O2 -c "$probe/lto-def.c" \
			-o "$probe/lto-def.o" 2>"$probe/lto-def.err" || \
			die "CC could not produce a slim LTO object: $(cat "$probe/lto-def.err")"
		$cc $lto_compile_flags -O2 -c "$probe/lto-ref.c" \
			-o "$probe/lto-ref.o" 2>"$probe/lto-ref.err" || \
				die "CC could not produce the LTO reference object: \
			$(cat "$probe/lto-ref.err")"
		set -- $cxx_cmd
		"$1" $lto_compile_flags -O2 -c "$probe/lto-cxx.cpp" \
			-o "$probe/lto-cxx.o" 2>"$probe/lto-cxx.err" || \
			die "CXX could not produce a slim LTO object: $(cat "$probe/lto-cxx.err")"
		"$ar" $ar_plugin_args cDPrST "$probe/liblto.a" \
			"$probe/lto-def.o" "$probe/lto-cxx.o" \
			2>"$probe/lto-ar.err" || \
			die "AR could not index the slim LTO archive: $(cat "$probe/lto-ar.err")"
		"$ranlib" $ranlib_plugin_args "$probe/liblto.a" \
			2>"$probe/lto-ranlib.err" || \
				die "RANLIB could not index the slim LTO archive: \
			$(cat "$probe/lto-ranlib.err")"
		"$nm" $nm_plugin_args -g --defined-only "$probe/liblto.a" \
			> "$probe/lto-nm.out" 2>"$probe/lto-nm.err" || \
			die "NM could not read the slim LTO archive: $(cat "$probe/lto-nm.err")"
		grep -q 'lto_archive_symbol' "$probe/lto-nm.out" || \
			die "NM did not expose the slim archive symbol"
		"$ccld" $lto_link_flags \
			-nostdlib -no-pie -Wl,--no-undefined -Wl,-e,lto_reference \
			"$probe/lto-ref.o" "$probe/liblto.a" -o "$probe/lto.elf" \
			2>"$probe/lto-link.err" || \
			die "CCLD could not consume the slim archive: $(cat "$probe/lto-link.err")"
		$cc $lto_link_flags \
			-nostdlib -no-pie -Wl,--no-undefined -Wl,-e,lto_reference \
			"$probe/lto-ref.o" "$probe/liblto.a" -o "$probe/lto-cc.elf" \
			2>"$probe/lto-cc-link.err" || \
				die "CC EFI-style driver link could not consume the slim archive: \
			$(cat "$probe/lto-cc-link.err")"
		cat > "$probe/lto-mismatch-def.c" <<'EOF'
void lto_mismatch(int value) { (void)value; }
EOF
		cat > "$probe/lto-mismatch-ref.c" <<'EOF'
void lto_mismatch(void);
void lto_mismatch_reference(void) { lto_mismatch(); }
EOF
		$cc $lto_compile_flags -O2 -c "$probe/lto-mismatch-def.c" \
			-o "$probe/lto-mismatch-def.o" 2>/dev/null || \
			die "LTO mismatch definition probe failed"
		$cc $lto_compile_flags -O2 -c "$probe/lto-mismatch-ref.c" \
			-o "$probe/lto-mismatch-ref.o" 2>/dev/null || \
			die "LTO mismatch reference probe failed"
		if "$ccld" $lto_link_flags \
			-nostdlib -no-pie -Wl,-e,lto_mismatch_reference \
			"$probe/lto-mismatch-def.o" "$probe/lto-mismatch-ref.o" \
			-o "$probe/lto-mismatch.elf" >/dev/null 2>"$probe/lto-mismatch.err"; then
			die "LTO type-mismatch negative probe unexpectedly linked"
		fi
	fi
fi

if [ "$lto" = 0 ]; then
	lto_link_flags='-fno-lto'
	lto_compile_flags='-fno-lto'
fi
printf 'LTO_COMPILE_FLAGS=%s\nLTO_LINK_FLAGS=%s\n' \
	"$lto_compile_flags" "$lto_link_flags" >> "$out/.toolchain-info"

printf '%s\n' "$cc_family $cc_num $cc_dotted $cc_target"
