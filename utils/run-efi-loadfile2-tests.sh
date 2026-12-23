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
fixtures=(loadfile2-initrd-probe loadfile2-initrd-absent loadfile2-initrd-peer loadfile2-nested loadfile2-denied-probe hold)
targets=("$BUILD_DIR/user/efi-initrd-isolation.stripped.elf")
for fixture in "${fixtures[@]}";do targets+=("$BUILD_DIR/utils/efi-fixtures/$fixture.efi");done
if [ "${PREBUILT:-0}" != 1 ];then
	make O="$BUILD_DIR" ARCH=arm64 -j8 kernel.kern test-initramfs.cpio "${targets[@]}"
fi
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-loadfile2-tests.XXXXXX")"
mkdir -p "$LOGDIR/root/efi" "$LOGDIR/root/usr/bin"
(cd "$LOGDIR/root" && cpio -idmu --quiet < "$BUILD_DIR/test-initramfs.cpio")
for fixture in "${fixtures[@]}";do
	cp "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" "$LOGDIR/root/efi/"
	chmod 755 "$LOGDIR/root/efi/$fixture.efi"
done
cp "$BUILD_DIR/user/efi-initrd-isolation.stripped.elf" "$LOGDIR/root/usr/bin/efi-initrd-isolation"
chmod 755 "$LOGDIR/root/usr/bin/efi-initrd-isolation"
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o -H newc --quiet > "$LOGDIR/initramfs.cpio")
printf 'EFI LoadFile2 test logs: %s\n' "$LOGDIR"
for cpus in 1 4;do
	for mode in native isolation;do
		log="$LOGDIR/$mode-smp$cpus.log"
		if [ "$mode" = native ];then
			commandline='driver_selftest=efi-loadfile2-initrd kernel_only_test'
		else
			commandline='rdinit=/bin/efi-initrd-isolation poweroff_after_test'
		fi
		timeout 300 "$QEMU" -machine virt,virtualization=off,gic-version=3 \
			-accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp "$cpus" -m 1024 \
			-display none -monitor none -no-reboot -serial stdio \
			-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
			-append "loglevel=6 $commandline usb_gadget_functions=adb" </dev/null > "$log" 2>&1
		if [ "$mode" = native ];then
			grep -q 'EFI initrd LoadFile2 self test done: 1 passed, 0 failed' "$log"
		else
			grep -q 'EFI initrd FD isolation passed' "$log"
			grep -q 'userspace init exited with 0' "$log"
		fi
		if grep -Eq 'FAIL:|panic' "$log";then exit 1;fi
		printf 'PASS: LoadFile2 %s SMP%s\n' "$mode" "$cpus"
	done
done
