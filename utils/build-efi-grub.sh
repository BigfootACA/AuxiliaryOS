#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
GRUB_SOURCE="${GRUB_SOURCE:-$TOPDIR/utils/efi-fixtures/grub/upstream}"
GRUB_GNULIB="${GRUB_GNULIB:-$TOPDIR/utils/efi-fixtures/grub/gnulib}"
GRUB_BUILD="${GRUB_BUILD:-$BUILD_DIR/grub-build}"
GRUB_INSTALL="${GRUB_INSTALL:-$BUILD_DIR/grub-install}"
GRUB_COMMIT=280715ec63a3424f5cf1289302cb4ab4e98768f4
GNULIB_COMMIT=9f48fb992a3d7e96610c4ce8be969cff2d61a01b
JOBS="${BUILD_JOBS:-8}"
case "$JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
[ -f "$GRUB_SOURCE/configure.ac" ]||{ echo "missing GRUB source: $GRUB_SOURCE" >&2;exit 1; }
[ -x "$GRUB_SOURCE/configure" ]||{
	echo "missing GRUB configure; run utils/prepare-efi-grub-fixture.sh" >&2
	exit 1
}
[ -f "$GRUB_GNULIB/.git" ]||[ -d "$GRUB_GNULIB/.git" ]||{
	echo "missing gnulib source: $GRUB_GNULIB" >&2
	exit 1
}
[ "$(git -C "$GRUB_SOURCE" rev-parse HEAD)" = "$GRUB_COMMIT" ]||{
	echo "GRUB source is not pinned to $GRUB_COMMIT" >&2
	exit 1
}
[ "$(git -C "$GRUB_GNULIB" rev-parse HEAD)" = "$GNULIB_COMMIT" ]||{
	echo "gnulib source is not pinned to $GNULIB_COMMIT" >&2
	exit 1
}
mkdir -p "$GRUB_BUILD" "$GRUB_INSTALL"
if [ -f "$GRUB_BUILD/Makefile" ]&&
	! grep -Fq "VPATH = $GRUB_SOURCE" "$GRUB_BUILD/Makefile";then
	rm -rf "$GRUB_BUILD"
fi
if [ ! -f "$GRUB_BUILD/Makefile" ];then
	mkdir -p "$GRUB_BUILD"
	(cd "$GRUB_BUILD" && "$GRUB_SOURCE/configure" \
		--srcdir="$GRUB_SOURCE" \
		--prefix=/usr \
		--target=aarch64-linux-gnu \
		--with-platform=efi \
		--disable-werror \
		--disable-nls \
		TARGET_CC=aarch64-linux-gnu-gcc \
		TARGET_OBJCOPY=aarch64-linux-gnu-objcopy \
		TARGET_STRIP=aarch64-linux-gnu-strip \
		TARGET_NM=aarch64-linux-gnu-nm \
		TARGET_RANLIB=aarch64-linux-gnu-ranlib)
fi
make -C "$GRUB_BUILD" -j"$JOBS"
make -C "$GRUB_BUILD" DESTDIR="$GRUB_INSTALL" install
