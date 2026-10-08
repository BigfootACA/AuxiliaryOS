#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
EDK2_DIR="${EDK2_DIR:-/home/bigfoot/code/edk2}"
mkdir -p "$BUILD_DIR/edk2-conf" "$BUILD_DIR/compiler-tmp"
cp "$EDK2_DIR/BaseTools/Conf/target.template" "$BUILD_DIR/edk2-conf/target.txt"
cp "$EDK2_DIR/BaseTools/Conf/tools_def.template" "$BUILD_DIR/edk2-conf/tools_def.txt"
cp "$EDK2_DIR/BaseTools/Conf/build_rule.template" "$BUILD_DIR/edk2-conf/build_rule.txt"
export WORKSPACE="$TOPDIR"
export PACKAGES_PATH="$EDK2_DIR"
export EDK_TOOLS_PATH="$EDK2_DIR/BaseTools"
export GCC5_AARCH64_PREFIX=aarch64-linux-gnu-
export TMPDIR="$BUILD_DIR/compiler-tmp"
export PYTHONDONTWRITEBYTECODE=1
export PATH="$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH"
cd "$TOPDIR"
flock "$BUILD_DIR/.agent-build.lock" build --conf "$BUILD_DIR/edk2-conf" \
	-a AARCH64 -b RELEASE -t GCC5 -n 8 -p utils/efi-fixtures/hello-world.dsc \
	-D "EFI_BUILD_DIR=$BUILD_DIR/edk2-hello" -y "$BUILD_DIR/edk2-hello-report.txt" -Y BUILD_FLAGS
printf 'HelloWorld: %s\n' "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi"
