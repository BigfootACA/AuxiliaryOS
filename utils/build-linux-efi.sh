#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build an independent minimal upstream Linux image; no source-tree output.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
LINUX_SOURCE="${LINUX_SOURCE:-/mnt/linux-mainline}"
LINUX_INIT="${LINUX_INIT:-$TOPDIR/utils/efi-linux/init}"
LINUX_SOURCE_COMMIT=2b03881f374e95d7e868c24bfc9dbba90608da4c
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
LINUX_OUTPUT="$BUILD_DIR/linux-efi-build"
INITRAMFS="$BUILD_DIR/linux-efi-initramfs"
CONFIG="$TOPDIR/utils/efi-linux/minimal.config"
BUSYBOX_ARCHIVE="${BUSYBOX_ARCHIVE:-$BUILD_DIR/linux-kvm-initramfs.cpio}"
mkdir -p "$BUILD_DIR/compiler-tmp" "$LINUX_OUTPUT" "$INITRAMFS/bin" "$INITRAMFS/dev" "$INITRAMFS/proc" "$INITRAMFS/sys"
export TMPDIR="$BUILD_DIR/compiler-tmp"
for tool in clang ld.lld llvm-ar llvm-nm llvm-objcopy;do
	command -v "$tool" >/dev/null
done
[ -f "$LINUX_SOURCE/Makefile" ]
[ -s "$BUSYBOX_ARCHIVE" ]
[ -f "$LINUX_INIT" ]
[ "$(git -C "$LINUX_SOURCE" rev-parse HEAD)" = "$LINUX_SOURCE_COMMIT" ]||{
	echo "Linux source is not pinned to $LINUX_SOURCE_COMMIT" >&2
	exit 1
}
# Serialize the complete config/artifact operation against other users of O=.
exec {efi_build_lock}>"$BUILD_DIR/.agent-build.lock"
flock "$efi_build_lock"
if [ ! -e "$INITRAMFS/bin/busybox" ];then
	(cd "$INITRAMFS" && cpio --extract --make-directories --quiet bin/busybox <"$BUSYBOX_ARCHIVE")
fi
[ -s "$INITRAMFS/bin/busybox" ]
chmod 755 "$INITRAMFS/bin/busybox"
for applet in sh mount mkdir cat uname grep sleep sync poweroff;do
	ln -sfn busybox "$INITRAMFS/bin/$applet"
done
cp "$LINUX_INIT" "$INITRAMFS/init"
chmod 755 "$INITRAMFS/init"
(cd "$INITRAMFS" && printf '%s\n' . init bin bin/busybox bin/sh bin/mount \
	bin/mkdir bin/cat bin/uname bin/grep bin/sleep bin/sync bin/poweroff dev proc sys |
	cpio --create --format=newc --quiet >"$BUILD_DIR/linux-efi-initramfs.cpio")
linux_make=(make -C "$LINUX_SOURCE" "O=$LINUX_OUTPUT" ARCH=arm64 LLVM=1 LLVM_IAS=1
	"LD=ld.lld --threads=$BUILD_JOBS --thinlto-jobs=$BUILD_JOBS" -j"$BUILD_JOBS")
if [ ! -f "$LINUX_OUTPUT/.config" ]||[ "$CONFIG" -nt "$LINUX_OUTPUT/.config" ];then
	"${linux_make[@]}" "KCONFIG_ALLCONFIG=$CONFIG" allnoconfig
fi
for symbol in EFI EFI_STUB ACPI BINFMT_ELF BINFMT_SCRIPT LTO_CLANG_THIN SERIAL_AMBA_PL011_CONSOLE BLK_DEV_INITRD VIRTIO_BLK TMPFS \
	USB_XHCI_PCI USB_HID USB_STORAGE BLK_DEV_SD;do
	rg -q "^CONFIG_${symbol}=y$" "$LINUX_OUTPUT/.config"||{
		echo "Missing required CONFIG_$symbol in the resolved Linux configuration" >&2
		exit 1
	}
done
"${linux_make[@]}" Image
printf 'Linux EFI image: %s\nInitramfs: %s\n' "$LINUX_OUTPUT/arch/arm64/boot/Image" "$BUILD_DIR/linux-efi-initramfs.cpio"
