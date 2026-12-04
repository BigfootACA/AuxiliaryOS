#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

edk2_commit=d46aa46c8361194521391aa581593e556c707c6e
edk2_dir="$(realpath "$2")"
host_arch="$(uname -m)"
case "$host_arch" in
	aarch64) edk2_arch=AARCH64; elf_machine=AArch64;;
	x86_64) edk2_arch=X64; elf_machine="Advanced Micro Devices X86-64";;
	*) echo "Unsupported EDK2 BaseTools host architecture: $host_arch" >&2; exit 1;;
esac
tool_dir="$(realpath -m "$1")/host/edk2-basetools/$host_arch"
host_cc="${HOSTCC:-gcc}"
host_cxx="${HOSTCXX:-g++}"
read -r -a cc_command <<<"$host_cc"
read -r -a cxx_command <<<"$host_cxx"
tools=(BrotliCompress DevicePath EfiRom GenCrc32 GenFfs GenFv GenFw GenSec
	LzmaCompress TianoCompress VfrCompile VolInfo)

if [ "$(git -C "$edk2_dir" rev-parse HEAD)" != "$edk2_commit" ];then
	echo "EDK2 source is not pinned to $edk2_commit" >&2
	exit 1
fi

check_tools(){
	local bin="$1" tool machine
	for tool in "${tools[@]}";do
		[ -x "$bin/$tool" ]||return 1
		machine="$(LC_ALL=C readelf -h "$bin/$tool" |
			awk -F ': *' '$1 ~ /^[[:space:]]*Machine$/ {print $2}')"||machine=
		if [ "$machine" != "$elf_machine" ];then
			printf 'EDK2 BaseTool %s: expected %s for %s, found %s\n' \
				"$bin/$tool" "$elf_machine" "$host_arch" "${machine:-non-ELF}" >&2
			return 2
		fi
	done
}

cc_version="$("${cc_command[@]}" --version)"
cxx_version="$("${cxx_command[@]}" --version)"
stamp="$(printf '%s\n' "$edk2_commit" "$host_arch" "$(sha256sum <"$0")" \
	"$host_cc" "$(command -v "${cc_command[0]}")" "$cc_version" \
	"$host_cxx" "$(command -v "${cxx_command[0]}")" "$cxx_version")"
mkdir -p "$tool_dir"
exec {lock}>"$tool_dir/.lock"
flock "$lock"
if [ -f "$tool_dir/stamp" ]&&[ "$(cat "$tool_dir/stamp")" = "$stamp" ];then
	if check_tools "$tool_dir/bin";then
		printf '%s\n' "$tool_dir/bin"
		exit 0
	elif [ "$?" = 2 ];then
		exit 1
	fi
fi

# Build from Git objects so the shared checkout and its binaries stay untouched.
brotli=BaseTools/Source/C/BrotliCompress/brotli
brotli_commit="$(git -C "$edk2_dir" rev-parse "$edk2_commit:$brotli")"
if [ ! -e "$edk2_dir/$brotli/.git" ];then
	echo "Pinned EDK2 Brotli submodule is required at $edk2_dir/$brotli" >&2
	exit 1
fi
work="$(mktemp -d "$tool_dir/build.XXXXXX")"
trap 'rm -rf "${work:?}"' EXIT
git -C "$edk2_dir" archive "$edk2_commit" BaseTools/Source/C MdePkg/Include |
	tar -x -C "$work"
git -C "$edk2_dir/$brotli" archive "$brotli_commit" | tar -x -C "$work/$brotli"
mkdir "$work/tmp"
# The pinned sources predate GCC's switch to C23. They also build with -Werror, so warnings that newer compilers add
# must not fail the build; EXTRA_OPTFLAGS is placed after -Werror.
env -u MAKEFLAGS -u MFLAGS TMPDIR="$work/tmp" make -C "$work/BaseTools/Source/C" \
	HOST_ARCH="$edk2_arch" CC="$host_cc -std=gnu17" CXX="$host_cxx" AR=ar EXTRA_OPTFLAGS=-Wno-error all >&2
check_tools "$work/BaseTools/Source/C/bin"
rm -f "$tool_dir/stamp"
rm -rf "$tool_dir/bin"
mv "$work/BaseTools/Source/C/bin" "$tool_dir/bin"
printf '%s\n' "$stamp" >"$work/stamp"
mv "$work/stamp" "$tool_dir/stamp"
printf '%s\n' "$tool_dir/bin"
