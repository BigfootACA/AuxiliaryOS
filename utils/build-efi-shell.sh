#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the unmodified EDK II Shell application for AArch64.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
EDK2_DIR="${EDK2_DIR:-/home/bigfoot/code/edk2}"
basetools_bin="$(bash "$TOPDIR/utils/build-edk2-basetools.sh" "$BUILD_DIR" "$EDK2_DIR")"
mkdir -p "$BUILD_DIR/edk2-conf" "$BUILD_DIR/compiler-tmp"
exec {efi_build_lock}>"$BUILD_DIR/.agent-build.lock"
flock "$efi_build_lock"
cp "$EDK2_DIR/BaseTools/Conf/target.template" "$BUILD_DIR/edk2-conf/target.txt"
cp "$EDK2_DIR/BaseTools/Conf/tools_def.template" "$BUILD_DIR/edk2-conf/tools_def.txt"
if [ -f "$EDK2_DIR/Conf/tools_def.txt" ];then
	cp "$EDK2_DIR/Conf/tools_def.txt" "$BUILD_DIR/edk2-conf/tools_def.txt"
fi
if ! grep -q '^*_GCC5_.*_FAMILY' "$BUILD_DIR/edk2-conf/tools_def.txt";then
	cat >>"$BUILD_DIR/edk2-conf/tools_def.txt" <<'TOOLS'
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
TOOLS
fi
cp "$EDK2_DIR/BaseTools/Conf/build_rule.template" "$BUILD_DIR/edk2-conf/build_rule.txt"
export WORKSPACE="$TOPDIR"
export PACKAGES_PATH="$EDK2_DIR"
export EDK_TOOLS_PATH="$EDK2_DIR/BaseTools"
export GCC5_AARCH64_PREFIX=aarch64-linux-gnu-
export TMPDIR="$BUILD_DIR/compiler-tmp"
export PYTHONDONTWRITEBYTECODE=1
export PATH="$basetools_bin:$EDK_TOOLS_PATH/BinWrappers/PosixLike:$PATH"
cd "$TOPDIR"
build --conf "$BUILD_DIR/edk2-conf" \
	-a AARCH64 -b RELEASE -t GCC5 -n 8 -p utils/efi-fixtures/shell.dsc \
	-D "EFI_BUILD_DIR=$BUILD_DIR/edk2-shell" \
	-y "$BUILD_DIR/edk2-shell-report.txt" -Y BUILD_FLAGS
cp "$BUILD_DIR/edk2-shell/RELEASE_GCC5/AARCH64/Shell.efi" "$BUILD_DIR/shell.efi"
printf 'Shell: %s\n' "$BUILD_DIR/shell.efi"
