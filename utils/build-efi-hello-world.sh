#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
TOPDIR="$(realpath -m -- "$TOPDIR")"
BUILD_DIR="$(realpath -m -- "$BUILD_DIR")"
case "$BUILD_DIR" in
    "$TOPDIR"|"$TOPDIR"/*)
	echo "refusing to write EFI HelloWorld outputs into source tree: $BUILD_DIR" >&2
	exit 2
;;
esac
EDK2_DIR="${EDK2_DIR:-/home/bigfoot/code/edk2}"
EDK2_COMMIT=d46aa46c8361194521391aa581593e556c707c6e
GCC5_AARCH64_PREFIX=aarch64-linux-gnu-
[ "$(git -C "$EDK2_DIR" rev-parse HEAD)" = "$EDK2_COMMIT" ]||{
	echo "EDK2 source is not pinned to $EDK2_COMMIT" >&2
	exit 1
}
[ -f "$EDK2_DIR/BaseTools/Conf/tools_def.template" ]||{
	echo "missing pinned EDK2 tools_def.template" >&2
	exit 1
}
(cd "$TOPDIR" && sha256sum --check utils/efi-fixtures/hello-world-inputs.sha256)
(cd "$EDK2_DIR" && sha256sum --check \
	"$TOPDIR/utils/efi-fixtures/edk2-hello-world-inputs.sha256")
if ! git -C "$EDK2_DIR" diff --quiet "$EDK2_COMMIT" -- \
	BaseTools/Conf BaseTools/Source/Python BaseTools/Source/C/GenFw \
	MdeModulePkg/Application/HelloWorld MdeModulePkg/Include MdePkg/Include \
	MdePkg/Library/BaseLib MdePkg/Library/BaseMemoryLib \
	MdePkg/Library/BaseDebugLibNull MdePkg/Library/BasePcdLibNull \
	MdePkg/Library/BasePrintLib MdePkg/Library/UefiMemoryAllocationLib \
	MdePkg/Library/UefiDevicePathLib MdePkg/Library/UefiLib \
	MdePkg/Library/UefiBootServicesTableLib \
	MdePkg/Library/UefiRuntimeServicesTableLib \
	MdePkg/Library/UefiApplicationEntryPoint \
	MdePkg/Library/StackCheckLibNull MdePkg/Library/CompilerIntrinsicsLib;then
	echo "EDK2 HelloWorld input sources are modified" >&2
	exit 1
fi
basetools_bin="$(bash "$TOPDIR/utils/build-edk2-basetools.sh" "$BUILD_DIR" "$EDK2_DIR")"
GENFW="$basetools_bin/GenFw"
genfw_version="$("$GENFW" --version 2>&1)"||{
	echo "EDK2 GenFw is not executable" >&2
	exit 1
}
case "$genfw_version" in
	*"GenFw Version"*);;
	*)echo "unexpected EDK2 GenFw version output" >&2;exit 1;;
esac
mkdir -p "$BUILD_DIR/edk2-conf" "$BUILD_DIR/compiler-tmp"
exec {efi_build_lock}>"$BUILD_DIR/.agent-build.lock"
flock "$efi_build_lock"
export GCC5_AARCH64_PREFIX
gcc_path="$(command -v "${GCC5_AARCH64_PREFIX}gcc")"
gcc_version="$("$gcc_path" --version|awk 'NR==1 {print}')"
toolchain_stamp="$BUILD_DIR/edk2-hello-toolchain.txt"
stamp_value="edk2=$EDK2_COMMIT\ngcc=$gcc_version\ndsc=$(sha256sum "$TOPDIR/utils/efi-fixtures/hello-world.dsc"|awk '{print $1}')\nhelper=$(sha256sum "$TOPDIR/utils/build-efi-hello-world.sh"|awk '{print $1}')\ninputs=$(sha256sum "$TOPDIR/utils/efi-fixtures/hello-world-inputs.sha256"|awk '{print $1}')\nedk2_inputs=$(sha256sum "$TOPDIR/utils/efi-fixtures/edk2-hello-world-inputs.sha256"|awk '{print $1}')\n"
stamp_value+="basetools=$(sha256sum <"$basetools_bin/../stamp")\n"
if [ ! -s "$toolchain_stamp" ]||
	[ "$(cat "$toolchain_stamp")" != "$(printf '%b' "$stamp_value")" ]||
	[ ! -s "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi" ];then
	rm -rf "$BUILD_DIR/edk2-hello"
fi
cp "$EDK2_DIR/BaseTools/Conf/target.template" "$BUILD_DIR/edk2-conf/target.txt"
cp "$EDK2_DIR/BaseTools/Conf/tools_def.template" "$BUILD_DIR/edk2-conf/tools_def.txt"
if ! grep -q '^*_GCC5_.*_FAMILY' "$BUILD_DIR/edk2-conf/tools_def.txt";then
	cat >>"$BUILD_DIR/edk2-conf/tools_def.txt" <<'EOF'
*_GCC5_*_*_FAMILY = GCC
*_GCC5_*_MAKE_PATH = make
*_GCC5_*_MAKE_FLAGS = -j8
*_GCC5_AARCH64_CC_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_CC_FLAGS = DEF(GCC_AARCH64_CC_FLAGS) -mcmodel=small
*_GCC5_AARCH64_DLINK_FLAGS = DEF(GCC_AARCH64_DLINK_FLAGS) -Wno-error
*_GCC5_AARCH64_SLINK_PATH = ENV(GCC5_AARCH64_PREFIX)gcc-ar
*_GCC5_AARCH64_DLINK_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_ASLDLINK_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_ASM_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_PP_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_VFRPP_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_ASLCC_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_ASLPP_PATH = ENV(GCC5_AARCH64_PREFIX)gcc
*_GCC5_AARCH64_RC_PATH = ENV(GCC5_AARCH64_PREFIX)objcopy
*_GCC5_AARCH64_ASLCC_FLAGS = DEF(GCC_ASLCC_FLAGS)
*_GCC5_AARCH64_ASLDLINK_FLAGS = DEF(GCC_AARCH64_ASLDLINK_FLAGS)
*_GCC5_AARCH64_ASM_FLAGS = DEF(GCC_AARCH64_ASM_FLAGS)
*_GCC5_AARCH64_DLINK2_FLAGS = DEF(GCC_AARCH64_DLINK2_FLAGS)
*_GCC5_AARCH64_PP_FLAGS = $(PLATFORM_FLAGS) DEF(GCC_PP_FLAGS)
*_GCC5_AARCH64_RC_FLAGS = DEF(GCC_AARCH64_RC_FLAGS)
*_GCC5_AARCH64_VFRPP_FLAGS = $(PLATFORM_FLAGS) DEF(GCC_VFRPP_FLAGS)
*_GCC5_AARCH64_CC_XIPFLAGS = DEF(GCC_AARCH64_CC_XIPFLAGS)
*_GCC5_*_GENFWHII_FLAGS = --hiibinpackage
EOF
fi
cp "$EDK2_DIR/BaseTools/Conf/build_rule.template" "$BUILD_DIR/edk2-conf/build_rule.txt"
export WORKSPACE="$TOPDIR"
export PACKAGES_PATH="$EDK2_DIR"
export EDK_TOOLS_PATH="$EDK2_DIR/BaseTools"
export TMPDIR="$BUILD_DIR/compiler-tmp"
export PYTHONDONTWRITEBYTECODE=1
export PATH="$basetools_bin:$EDK_TOOLS_PATH/BinWrappers/PosixLike:$PATH"
cd "$TOPDIR"
env -u QEMU_CPU build --conf "$BUILD_DIR/edk2-conf" \
	-a AARCH64 -b RELEASE -t GCC5 -n 8 -p utils/efi-fixtures/hello-world.dsc \
	-D "EFI_BUILD_DIR=$BUILD_DIR/edk2-hello" -y "$BUILD_DIR/edk2-hello-report.txt" -Y BUILD_FLAGS
printf '%b' "$stamp_value" >"$toolchain_stamp"
printf 'HelloWorld: %s\n' "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi"
