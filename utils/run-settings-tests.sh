#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-codex}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";; esac
python3 "$TOPDIR/utils/cjk-font-subset.py" --check
make O="$BUILD_DIR" ARCH=arm64 -j"${JOBS:-32}" all ktests
TEST_DIR="$BUILD_DIR/settings-tests"
rm -rf "$TEST_DIR"
mkdir -p "$TEST_DIR/root"
cd "$TEST_DIR/root"
cpio -idu --quiet < "$BUILD_DIR/test-initramfs.cpio"
cp "$BUILD_DIR/user/ktests.stripped.elf" usr/bin/ktests
ln -sfn ktests usr/bin/settings-selftest
find . -mindepth 1 | sort | cpio -o --quiet -H newc > "$TEST_DIR/initramfs.cpio"
cd "$TEST_DIR"
QEMU="${QEMU:-qemu-system-aarch64}"
ACCEL="${QEMU_ACCEL:-$($TOPDIR/utils/qemu-accel.sh "$QEMU")}"
CPU=cortex-a710
if [ "$ACCEL" = kvm ];then CPU=host;fi
MACHINE=(-machine virt,virtualization=off -accel "$ACCEL" -cpu "$CPU" -smp 2 -m 512M
	-display none -no-reboot -device virtio-rng-pci)
"$QEMU" "${MACHINE[@]}" -machine dumpdtb="$TEST_DIR/virt.dtb" >/dev/null 2>&1
dtc -I dtb -O dtb -o "$TEST_DIR/virt.dtb" "$TEST_DIR/virt.dtb" 2>/dev/null
timeout 150 "$QEMU" "${MACHINE[@]}" -dtb "$TEST_DIR/virt.dtb" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$TEST_DIR/initramfs.cpio" \
	-device virtio-gpu-pci,xres=1024,yres=768 -device virtio-tablet-pci \
	-device virtio-keyboard-pci -qmp "unix:$TEST_DIR/qmp.sock,server=on,wait=off" \
	-chardev "socket,id=con,path=$TEST_DIR/serial.sock,server=on,wait=off,logfile=$TEST_DIR/serial.log" \
	-serial chardev:con -append 'loglevel=6 rdinit=/bin/settings-selftest poweroff_after_test' \
	> "$TEST_DIR/qemu.log" 2>&1
if ! grep -aq 'settings selftest: all checks passed' "$TEST_DIR/serial.log" ||
	grep -aq 'PANIC\|Unhandled CPU Exception\|^FAIL:' "$TEST_DIR/serial.log";then
	tail -100 "$TEST_DIR/serial.log"
	exit 1
fi
grep -a 'settings selftest:' "$TEST_DIR/serial.log"
python3 "$TOPDIR/utils/test-settings-desktop.py" --build "$BUILD_DIR" \
	--output "$TEST_DIR/desktop"
