#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
BUSYBOX="${GRUB_BUSYBOX:-/usr/bin/busybox}"
[ -s "$BUSYBOX" ]
BUSYBOX_SHA256=cec9c93c2644b8d0b0f9fb3cfec1eb4fe7937cb77893e4dcbf53e3a0195ec7e9
[ "$(sha256sum "$BUSYBOX"|awk '{print $1}')" = "$BUSYBOX_SHA256" ]||{
	echo "busybox SHA-256 mismatch" >&2
	exit 1
}
mkdir -p "$BUILD_DIR/grub-linux-initramfs/bin"
cp "$BUSYBOX" "$BUILD_DIR/grub-linux-initramfs/bin/busybox"
(cd "$BUILD_DIR/grub-linux-initramfs" &&
	printf '%s\n' bin/busybox | \
		cpio --create --format=newc --quiet >"$BUILD_DIR/linux-kvm-initramfs.cpio")
O="$BUILD_DIR" BUILD_JOBS="${BUILD_JOBS:-8}" \
	bash "$TOPDIR/utils/build-linux-efi.sh"
