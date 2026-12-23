#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-codex}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";; esac
if [ "${PREBUILT_TEST_IMAGES:-0}" != 1 ];then
	make O="$BUILD_DIR" ARCH=arm64 -j"${JOBS:-8}" all ktests
fi
TEST_DIR="$BUILD_DIR/logd-tests"
mkdir -p "$TEST_DIR/root"
cd "$TEST_DIR/root"
cpio -idu --quiet < "$BUILD_DIR/test-initramfs.cpio"
cp "$BUILD_DIR/user/ktests.stripped.elf" usr/bin/ktests
ln -sfn ktests usr/bin/logd-selftest
cp "$TOPDIR/user/logd/tests/runner.yaml" usr/lib/esysmgr/units/esysmgr-test.yaml
cp "$TOPDIR/user/logd/tests/output.yaml" usr/lib/esysmgr/units/test-log-output.yaml
cp "$TOPDIR/user/logd/tests/live.yaml" usr/lib/esysmgr/units/test-log-live.yaml
find . -mindepth 1 | sort | cpio -o --quiet -H newc > "$TEST_DIR/initramfs.cpio"
QEMU="${QEMU:-qemu-system-aarch64}"
ACCEL="${QEMU_ACCEL:-$($TOPDIR/utils/qemu-accel.sh "$QEMU")}"
CPU=cortex-a710
if [ "$ACCEL" = kvm ];then CPU=host;fi
# The 160 writers need their memory at once: 512M ends in the OOM killer.
MACHINE=(-machine virt,virtualization=off -accel "$ACCEL" -cpu "$CPU" -smp 2 -m 640M -display none -no-reboot)
"$QEMU" "${MACHINE[@]}" -machine dumpdtb="$TEST_DIR/virt.dtb" >/dev/null 2>&1
dtc -I dtb -O dtb -o "$TEST_DIR/virt.dtb" "$TEST_DIR/virt.dtb" 2>/dev/null
timeout 150 "$QEMU" "${MACHINE[@]}" -dtb "$TEST_DIR/virt.dtb" -kernel "$BUILD_DIR/kernel.kern" \
	-initrd "$TEST_DIR/initramfs.cpio" -append 'loglevel=6 esysmgr_test usb_gadget_functions=adb' \
	-serial "file:$TEST_DIR/serial.log" > "$TEST_DIR/qemu.log" 2>&1
if ! grep -aq 'logd selftest: [0-9]* passed, 0 failed' "$TEST_DIR/serial.log" ||
	grep -aq 'PANIC\|Unhandled CPU Exception\|^FAIL:' "$TEST_DIR/serial.log";then
	tail -80 "$TEST_DIR/serial.log"
	exit 1
fi
grep -a 'logd selftest:' "$TEST_DIR/serial.log"
