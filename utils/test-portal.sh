#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
build=${O:-$top/build-codex}
qemu=${QEMU:-qemu-system-aarch64}
accel=$("$top/utils/qemu-accel.sh" "$qemu")
cpu=cortex-a710
[ "$accel" != kvm ]||cpu=host
mkdir -p "$build"
logs=$(mktemp -d "$build/portal-tests.XXXXXX")
echo "logs: $logs"
machine=(-machine virt,virtualization=off -accel "$accel" -cpu "$cpu" -m 512
	-smp 2 -display none -no-reboot -device virtio-rng-pci)
"$qemu" "${machine[@]}" -machine "dumpdtb=$logs/virt.dtb" >/dev/null 2>&1
dtc -I dtb -O dtb -o "$logs/virt.dtb" "$logs/virt.dtb" 2>/dev/null
timeout 90 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" -append 'loglevel=6 rdinit=/bin/portal-selftest poweroff_after_test' \
	-serial "file:$logs/portal.log" >"$logs/portal-qemu.log" 2>&1
grep -E 'portal selftest: [0-9]+ checks, 0 failures' "$logs/portal.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/portal.log"
timeout 90 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" -append 'loglevel=6 portal_test=1 rdinit=/bin/portal-selftest poweroff_after_test' \
	-serial "file:$logs/operator.log" >"$logs/operator-qemu.log" 2>&1
grep -E 'portal selftest: [0-9]+ checks, 0 failures' "$logs/operator.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/operator.log"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" -append 'loglevel=6 driver_selftest=usb kernel_only_test' \
	-serial "file:$logs/usb.log" >"$logs/usb-qemu.log" 2>&1
grep -E 'USB self test done: [0-9]+ passed, 0 failed' "$logs/usb.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/usb.log"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" -append 'loglevel=6 driver_selftest=network kernel_only_test' \
	-serial "file:$logs/network.log" >"$logs/network-qemu.log" 2>&1
grep 'network framework self test passed' "$logs/network.log"
! grep -E 'failed:|FAIL:|PANIC|Unhandled CPU Exception' "$logs/network.log"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" -append 'loglevel=6 driver_selftest=window-order-lifetime kernel_only_test' \
	-serial "file:$logs/window-order.log" >"$logs/window-order-qemu.log" 2>&1
grep 'ordering.*self test passed' "$logs/window-order.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/window-order.log"
