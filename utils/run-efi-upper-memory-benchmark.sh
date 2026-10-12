#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between1 and8' >&2;exit 2;;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
KERNEL_IMAGE="${KERNEL_IMAGE:-$BUILD_DIR/kernel.kern}"
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-upper-bench.XXXXXX")"
printf 'EFI upper memory benchmark logs: %s\n' "$LOGDIR"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/initramfs.cpio" "$BUILD_DIR/utils/efi-fixtures/upper-memory-bench.efi" >"$LOGDIR/build.log" 2>&1
fi
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
cp "$BUILD_DIR/utils/efi-fixtures/upper-memory-bench.efi" "$LOGDIR/initramfs/efi/UpperMemoryBench.efi"
chmod 755 "$LOGDIR/initramfs/efi/UpperMemoryBench.efi"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o -H newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=off,gic-version=3 -accel kvm -cpu host -smp 1 -m 256M
	-display none -monitor none -no-reboot -nic none -device virtio-gpu-pci,xres=320,yres=240)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
python3 utils/efi-linux/upper-memory-bench-console.py --log "$LOGDIR/serial.log" -- \
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/dtb.dtb" -kernel "$KERNEL_IMAGE" -initrd "$LOGDIR/initramfs.cpio" \
	-append 'loglevel=6' -serial stdio -gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
