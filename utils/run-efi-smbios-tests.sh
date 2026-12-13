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
		"$BUILD_DIR/utils/efi-fixtures/smbios-probe.efi"
fi
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-smbios-tests.XXXXXX")"
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet < "$BUILD_DIR/test-initramfs.cpio")
cp "$BUILD_DIR/utils/efi-fixtures/smbios-probe.efi" "$LOGDIR/root/efi/"
chmod 755 "$LOGDIR/root/efi/smbios-probe.efi"
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o -H newc --quiet > "$LOGDIR/initramfs.cpio")
printf 'EFI SMBIOS test logs: %s\n' "$LOGDIR"
for cpus in 1 4;do
	log="$LOGDIR/smbios-native-smp$cpus.log"
	timeout 300 "$QEMU" -machine virt,virtualization=off,gic-version=3 \
		-accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp "$cpus" -m 1024 \
		-display none -monitor none -no-reboot -serial stdio \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
		-append "loglevel=6 driver_selftest=efi-smbios-native kernel_only_test usb_gadget_functions=adb" \
		</dev/null > "$log" 2>&1
	grep -q 'EFI SMBIOS native protocol probe passed' "$log"
	grep -q 'selftest summary: 1 passed, 0 failed' "$log"
	if grep -Eq 'FAIL:|panic' "$log";then exit 1;fi
	printf 'PASS: SMBIOS native SMP%s\n' "$cpus"
done
