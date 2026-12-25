#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# What EFI programs of a user without privileges can get at, on 1 and 4 cpus.
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:?set O to the build directory}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";; esac
KERNEL="${KERNEL:-$BUILD_DIR/kernel.kern}"
INITRAMFS="${INITRAMFS:-$BUILD_DIR/test-initramfs.cpio}"
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-$(bash utils/qemu-accel.sh "$QEMU")}"
if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU="${QEMU_CPU:-host}"
else QEMU_CPU="${QEMU_CPU:-cortex-a710}";fi
probe="$BUILD_DIR/utils/efi-fixtures/access-probe.efi"
selftest="$BUILD_DIR/user/efi-access-selftest.stripped.elf"
if [ "${PREBUILT:-0}" != 1 ];then
	make O="$BUILD_DIR" ARCH=arm64 -j8 kernel.kern test-initramfs.cpio "$probe" "$selftest"
fi
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-access-tests.XXXXXX")"
mkdir -p "$LOGDIR/root/efi" "$LOGDIR/root/usr/bin"
install -m 755 "$probe" "$LOGDIR/root/efi/access-probe.efi"
# its headers are whole, and what they say of the rest is not there
head -c 1024 "$probe" >"$LOGDIR/root/efi/access-broken.efi"
chmod 755 "$LOGDIR/root/efi/access-broken.efi"
install -m 644 "$probe" "$LOGDIR/root/efi/access-data.efi"
install -m 755 "$selftest" "$LOGDIR/root/usr/bin/efi-access-selftest"
cp "$INITRAMFS" "$LOGDIR/initramfs.cpio"
(cd "$LOGDIR/root" && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) >>"$LOGDIR/initramfs.cpio"
printf 'EFI access test logs: %s\n' "$LOGDIR"
result=0
for cpus in ${CPUS:-1 4};do
	log="$LOGDIR/smp$cpus.log"
	timeout 600 "$QEMU" -machine virt,virtualization=off,gic-version=3 \
		-accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp "$cpus" -m 1024 \
		-display none -monitor none -no-reboot -serial stdio \
		-kernel "$KERNEL" -initrd "$LOGDIR/initramfs.cpio" \
		-append 'loglevel=6 rdinit=/bin/efi-access-selftest poweroff_after_test usb_gadget_functions=adb' \
		</dev/null >"$log" 2>&1 || result=1
	if grep -aEq 'FAIL:|PANIC' "$log"||! grep -aEq 'EFI access self test done: [1-9][0-9]* passed, 0 failed' "$log";then
		result=1
		printf 'FAIL: EFI access SMP%s\n' "$cpus"
	else
		printf 'PASS: EFI access SMP%s\n' "$cpus"
	fi
	grep -aE 'FAIL:|PANIC|EFI access self test done' "$log" || true
done
rm -f "$LOGDIR/initramfs.cpio"
exit "$result"
