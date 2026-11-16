#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:?set O to the build directory}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";; esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-$(bash utils/qemu-accel.sh "$QEMU")}"
if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU="${QEMU_CPU:-host}"
else QEMU_CPU="${QEMU_CPU:-cortex-a710}";fi
if [ "${PREBUILT:-0}" != 1 ];then
	make O="$BUILD_DIR" ARCH=arm64 -j8 kernel.kern test-initramfs.cpio \
		"$BUILD_DIR/utils/efi-fixtures/reset-action.efi"
fi
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-reset-tests.XXXXXX")"
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet < "$BUILD_DIR/test-initramfs.cpio")
cp "$BUILD_DIR/utils/efi-fixtures/reset-action.efi" "$LOGDIR/root/efi/"
chmod 755 "$LOGDIR/root/efi/reset-action.efi"
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o -H newc --quiet > "$LOGDIR/initramfs.cpio")
printf 'EFI reset test logs: %s\n' "$LOGDIR"
for cpus in 1 4;do
	for test in efi-reset-denied efi-reset-action;do
		log="$LOGDIR/$test-smp$cpus.log"
		timeout 300 "$QEMU" -machine virt,virtualization=off,gic-version=3 \
			-accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp "$cpus" -m 1024 \
			-display none -monitor none -no-reboot -serial stdio \
			-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
			-append "loglevel=6 driver_selftest=$test kernel_only_test usb_gadget_functions=adb" \
			</dev/null > "$log" 2>&1
		grep -q 'RESET REQUEST' "$log"
		grep -q 'reboot: Powering off' "$log"
		if [ "$test" = efi-reset-denied ];then
			grep -q 'ResetSystem denied' "$log"
			grep -q 'unprivileged EFI reset is denied passed' "$log"
			if grep -q 'RESET CALLBACK' "$log";then exit 1;fi
		else
			grep -q 'RESET CALLBACK OK' "$log"
			if grep -q 'RESET CALLBACK BAD' "$log";then exit 1;fi
		fi
		if grep -q 'FAIL:' "$log";then exit 1;fi
		printf 'PASS: %s SMP%s\n' "$test" "$cpus"
	done
done
