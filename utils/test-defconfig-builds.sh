#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$TOPDIR"
PARENT="${BUILD_PARENT:-${O:-$HOME/build-local}}"
PARENT="$(realpath -m -- "$PARENT")"
parent_prefix="${PARENT%/}/"
top_prefix="${TOPDIR%/}/"
case "$parent_prefix" in
	"$top_prefix"*)
		echo "refusing BUILD_PARENT=$PARENT: it is the source tree or inside it" >&2
		exit 2
		;;
esac
case "$top_prefix" in
	"$parent_prefix"*)
		echo "refusing BUILD_PARENT=$PARENT: it contains the source tree" >&2
		exit 2
		;;
esac
if [ ! -d "$PARENT" ];then
	echo "BUILD_PARENT=$PARENT is not an existing directory" >&2
	exit 2
fi
RUN_ROOT="$(mktemp -d -- "$PARENT/defconfig-builds.XXXXXX")"
JOBS="${JOBS:-8}"
LTO="${LTO:-0}"
SUMMARY="$RUN_ROOT/compilers.tsv"
printf 'profile\tarch\tcross_compile\tcompiler\n' >"$SUMMARY"
printf 'RUN ROOT %s\n' "$RUN_ROOT"

config_arch() {
	case "$1" in
		x86_64|riscv32|riscv64)echo "$1";;
		full|minimal|module-selftest|modules|msm8916|qcs8750|qemu|sc8280xp|sdm660|sdm845|sm8550|sm8750|sm8850)echo arm64;;
		*)return 1;;
	esac
}

default_cross() {
	case "$1" in
		arm64)echo aarch64-linux-gnu-;;
		x86_64)
			if [ "$(uname -m)" = x86_64 ];then echo;else echo x86_64-linux-gnu-;fi
			;;
		riscv64)echo riscv64-linux-gnu-;;
		riscv32)
			for prefix in riscv32-linux-gnu- riscv32-unknown-linux-gnu- riscv32-buildroot-linux-gnu-;do
				command -v "${prefix}gcc" >/dev/null 2>&1&&{ echo "$prefix";return; }
			done
			echo riscv32-linux-gnu-
			;;
	esac
}

resolve_tools() {
	arch="$1"
	prefix_var="CROSS_COMPILE_$arch"
	if [ -v "$prefix_var" ];then
		eval "tool_prefix=\${$prefix_var}"
	else
		tool_prefix="$(default_cross "$arch")"
	fi
	tool_cc="${tool_prefix}gcc"
	tool_cxx="${tool_prefix}g++"
	for tool in "$tool_cc" "$tool_cxx" "${tool_prefix}as" "${tool_prefix}ar" \
		"${tool_prefix}ld" "${tool_prefix}nm" "${tool_prefix}objcopy" \
		"${tool_prefix}objdump" "${tool_prefix}ranlib" "${tool_prefix}strip";do
		if ! command -v "$tool" >/dev/null 2>&1;then
			echo "missing $tool for ARCH=$arch (set CROSS_COMPILE_$arch)" >&2
			return 1
		fi
	done
	tool_version="$("$tool_cc" --version 2>/dev/null | head -n1)"
	if [ -z "$tool_version" ];then
		echo "cannot run $tool_cc for ARCH=$arch" >&2
		return 1
	fi
	tool_defines="$("$tool_cc" -dM -E - </dev/null 2>/dev/null || true)"
	case "$tool_defines" in
		*"#define __clang__"*)echo "$tool_cc is Clang, not GCC" >&2;return 1;;
		*"#define __GNUC__"*) ;;
		*)echo "$tool_cc is not a GCC-compatible compiler" >&2;return 1;;
	esac
	tool_target="$("$tool_cc" -dumpmachine 2>/dev/null || true)"
	case "$arch:$tool_target" in
		arm64:aarch64-*|x86_64:x86_64-*|riscv64:riscv64-*|riscv32:riscv32-*) ;;
		*)echo "$tool_cc targets $tool_target, not $arch" >&2;return 1;;
	esac
}

[ "$#" -gt 0 ]||set -- "$TOPDIR"/configs/*_defconfig
ok=0
failed=0
total=0
for config in "$@";do
	if [ ! -f "$config" ];then
		config="$TOPDIR/configs/${config%_defconfig}_defconfig"
	fi
	profile="${config##*/}"
	profile="${profile%_defconfig}"
	total=$((total+1))
	canonical="$TOPDIR/configs/${profile}_defconfig"
	if [ ! -f "$canonical" ];then
		failed=$((failed+1))
		printf '%s\t?\t?\tmissing\n' "$profile" >>"$SUMMARY"
		echo "FAIL  $profile: defconfig not found" >&2
		continue
	fi
	if [ "$(realpath -m "$config")" != "$(realpath -m "$canonical")" ];then
		failed=$((failed+1))
		printf '%s\t?\t?\tunsupported\n' "$profile" >>"$SUMMARY"
		echo "FAIL  $profile: only in-tree configs/ is supported" >&2
		continue
	fi
	config="$canonical"
	profile_root="$RUN_ROOT/$profile"
	mkdir -p "$profile_root"
	log="$profile_root/build-lto$LTO.log"
	: >"$log"
	if ! arch="$(config_arch "$profile")";then
		failed=$((failed+1))
		printf '%s\t?\t?\tunknown\n' "$profile" >>"$SUMMARY"
		echo "ERROR=no ARCH mapping for $profile" >"$log"
		echo "FAIL  $profile: no ARCH mapping" >&2
		continue
	fi
	if ! resolve_tools "$arch" 2>>"$log";then
		failed=$((failed+1))
		printf '%s\t%s\t?\tunavailable\n' "$profile" "$arch" >>"$SUMMARY"
		echo "ERROR=no usable GCC for ARCH=$arch" >>"$log"
		echo "FAIL  $profile: no usable GCC for ARCH=$arch" >&2
		continue
	fi
	printf '%s\t%s\t%s\t%s\n' "$profile" "$arch" "$tool_prefix" "$tool_version" >>"$SUMMARY"
	printf 'BUILD %-24s ARCH=%s LTO=%s CC=%s\n' "$profile" "$arch" "$LTO" "$tool_cc"
	printf 'COMPILER %-24s %s\n' "$profile" "$tool_version"
	printf 'ARCH=%s\nCC=%s\nCXX=%s\nCCLD=%s\nCROSS_COMPILE=%s\nCOMPILER=%s\n\n' \
		"$arch" "$tool_cc" "$tool_cxx" "$tool_cxx" "$tool_prefix" "$tool_version" >"$log"
	profile_o="$profile_root/out"
	make_args=("O=$profile_o" "LTO=$LTO" "ARCH=$arch" "CROSS_COMPILE=$tool_prefix"
		"CC=$tool_cc" "CXX=$tool_cxx" "CCLD=$tool_cxx")
	if { make "${make_args[@]}" "${profile}_defconfig" &&
	     make "${make_args[@]}" -j"$JOBS" "$profile_o/kernel.thin.elf"; } >>"$log" 2>&1;then
		ok=$((ok+1))
		echo "PASS  $profile"
	else
		failed=$((failed+1))
		echo "FAIL  $profile: $log" >&2
		tail -40 "$log" >&2
	fi
done
if [ "$failed" -ne 0 ];then
	echo "FAIL defconfigs: $ok/$total built" >&2
	echo "Logs: $RUN_ROOT" >&2
	exit 1
fi
echo "Compiler summary: $SUMMARY"
echo "PASS defconfigs: $ok/$total built"
echo "Run root: $RUN_ROOT"
