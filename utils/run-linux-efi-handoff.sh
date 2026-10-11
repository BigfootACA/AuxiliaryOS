#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Real AuxiliaryOS -> unmodified ARM64 Linux EFI boot acceptance.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
if [ "${SKIP_BUILD:-0}" != 1 ];then
	O="$BUILD_DIR" BUILD_JOBS="$BUILD_JOBS" bash "$TOPDIR/utils/build-linux-efi.sh"
	TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" kernel.kern initramfs.cpio
fi
for artifact in kernel.kern initramfs.cpio linux-efi-build/arch/arm64/boot/Image linux-efi-initramfs.cpio;do
	[ -s "$BUILD_DIR/$artifact" ]
done
LOGDIR="$(mktemp -d "$BUILD_DIR/linux-efi-handoff.XXXXXX")"
printf 'EFI Linux handoff logs: %s\n' "$LOGDIR"
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/initramfs/efi/Linux.efi"
cp "$BUILD_DIR/linux-efi-initramfs.cpio" "$LOGDIR/initramfs/efi/linux-initramfs.cpio"
chmod 755 "$LOGDIR/initramfs/efi/Linux.efi"
# This private extracted archive needs directories and symlinks too, including
# EFI binaries excluded by the repository's source-search ignore rules.
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=off -accel kvm -cpu host -smp 4 -m 1024M
	-display none -monitor none -no-reboot -device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
if [ "${QEMU_WAIT_GDB:-0}" = 1 ];then machine+=(-S);fi
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
python3 "$TOPDIR/utils/efi-linux/handoff-console.py" --log "$LOGDIR/serial.log" -- \
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/dtb.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
	-append 'loglevel=6' -serial stdio -qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" \
	-gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
