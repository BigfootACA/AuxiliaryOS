#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# UEFI DXE load app regression: load, unload and error paths against the live
# EFI service in isolated QEMU VMs.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-codex}"
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-$(bash "$TOPDIR/utils/qemu-accel.sh" "$QEMU")}"
GUEST_QEMU_CPU="${GUEST_QEMU_CPU:-${QEMU_CPU:-}}"
unset QEMU_CPU
if [ -z "$GUEST_QEMU_CPU" ];then
	if [ "$QEMU_ACCEL" = kvm ];then
		GUEST_QEMU_CPU=host
	else
		GUEST_QEMU_CPU=cortex-a710
	fi
fi
TIMEOUT="${TIMEOUT:-120}"
CPUS="${CPUS:-1 4}"
LOGDIR="$(mktemp -d "$BUILD_DIR/uefi-dxe-load.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
for fixture in error args hold uefi-app-result uefi-app-error;do
	cp "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" "$LOGDIR/root/efi/"
	chmod 755 "$LOGDIR/root/efi/$fixture.efi"
done
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
for cpus in $CPUS;do
	name="smp$cpus"
	qmp="$LOGDIR/$name.qmp"
	pidfile="$LOGDIR/$name.pid"
	log="$LOGDIR/$name.log"
	machine=(-machine virt,virtualization=off,gic-version=3 -accel "$QEMU_ACCEL" \
		-cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m 512M
		-display none -monitor none -nic none -no-reboot -device virtio-rng-pci)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/$name.dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$LOGDIR/$name.dtb" "$LOGDIR/$name.dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/$name.dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$LOGDIR/initramfs.cpio" -append \
		'loglevel=6 rdinit=/bin/uefi-dxe-load-selftest poweroff_after_test usb_gadget_functions=adb' \
		-serial "file:$log" -pidfile "$pidfile" -qmp "unix:$qmp,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1 &
	child=$!
	qemu_test_register_child "$child"
	if ! timeout "$TIMEOUT" tail --pid="$child" -f /dev/null;then
		echo "UEFI DXE load test timed out: $log";exit 1
	fi
	wait "$child"
	if grep -aEq 'FAIL:|PANIC|Unhandled CPU Exception' "$log"||
		! grep -aEq 'UEFI DXE load self test done: [1-9][0-9]* passed, 0 failed' "$log";then
		tail -60 "$log";exit 1
	fi
	grep -aE 'UEFI DXE load self test done:' "$log"
done
printf 'UEFI DXE load logs: %s\n' "$LOGDIR"
