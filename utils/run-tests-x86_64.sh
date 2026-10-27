#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.."&&pwd)"
BUILD_DIR="${O:-$TOPDIR}"
case "$BUILD_DIR" in /*);;*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
QUIET=0
while getopts "qkbj:" opt;do
	case "$opt" in
		q)QUIET=1;;
		k|j):;;
		b)echo "x86 exception backtrace case is not implemented" >&2;exit 2;;
		*)exit 2;;
	esac
done
QEMU="${QEMU:-qemu-system-x86_64}"
UEFI_CODE="${UEFI_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}"
UEFI_VARS="${UEFI_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}"
mkdir -p "$BUILD_DIR"
LOGDIR="$(mktemp -d "$BUILD_DIR/x86-tests.XXXXXX")"
echo "logs: $LOGDIR"
export TMPDIR="$LOGDIR"
if [ ! -f "$BUILD_DIR/.config" ];then
	make -r -C "$TOPDIR" PWD="$TOPDIR" O="$BUILD_DIR" ARCH=x86_64 x86_64_defconfig \
		>"$LOGDIR/config.log" 2>&1
fi
if [ "${SKIP_BUILD:-0}" != 1 ];then
	make -r -C "$TOPDIR" PWD="$TOPDIR" O="$BUILD_DIR" ARCH=x86_64 LTO="${LTO:-1}" -j"${BUILD_JOBS:-32}" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" "$BUILD_DIR/utils/x86_64/abi.elf" >"$LOGDIR/build.log" 2>&1||{
		tail -30 "$LOGDIR/build.log";exit 1;
	}
fi
"$BUILD_DIR/utils/x86_64/abi.elf"||{ echo "x86 context switch ABI selftest failed";exit 1; }
echo "x86 context switch ABI selftest passed"
run_case(){
	local name="$1" args="$2" esp="$LOGDIR/esp-$1" log="$LOGDIR/$1.log"
	local cpus=1
	[ "$name" != kernel ]||cpus=4
	args="$args usb_gadget_functions=adb"
	local count=0 item
	for item in $args;do
		case "$item" in usb_gadget_functions=*)
			[ "$item" = usb_gadget_functions=adb ]||return 1
			count=$((count+1));;
		esac
	done
	[ "$count" = 1 ]||return 1
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTX64.EFI"
	cp "$BUILD_DIR/test-initramfs.cpio" "$esp/initramfs.cpio"
	printf '%s\n' "$args" >"$esp/cmdline.txt"
	cp "$UEFI_VARS" "$LOGDIR/vars-$name.fd"
	timeout "${BOOT_TIMEOUT:-720}" "$QEMU" -machine q35 -accel "${QEMU_ACCEL:-kvm}" \
		-cpu "${QEMU_CPU:-host}" -smp "$cpus" -m 512 -display none -no-reboot \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$LOGDIR/vars-$name.fd" \
		-drive file=fat:rw:"$esp",format=raw -serial "file:$log" \
		-vga none -device virtio-gpu-pci,disable-legacy=on,xres=1024,yres=768 \
		-device virtio-tablet-pci -device virtio-keyboard-pci \
		-device virtio-rng-pci,disable-legacy=on \
		>"$LOGDIR/$name-qemu.log" 2>&1||return 1
	local running
	running="$(grep -a 'Command line:' "$log"|head -1|tr -d '\r')"
	count=0
	for item in $running;do
		case "$item" in usb_gadget_functions=*)
			[ "$item" = usb_gadget_functions=adb ]||return 1
			count=$((count+1));;
		esac
	done
	[ "$count" = 1 ]||return 1
	grep -aq 'Powering off' "$log"||return 1
	if grep -aqE 'PANIC|x86 exception|FAIL:|[1-9][0-9]* failed' "$log";then
		return 1
	fi
	if [ "$name" = kernel ];then
		grep -aq 'x86 limited to one CPU; AP startup disabled until TLB shootdown exists' "$log"||return 1
		[ "$(grep -ac 'Booting kernel on CPU' "$log")" = 1 ]||return 1
		if grep -aq 'Booting secondary CPU' "$log";then return 1;fi
		grep -aq 'x86 firmware selftest: bounds and unaligned table reads passed' "$log"||return 1
		grep -aqE 'memory management self test done: [1-9][0-9]* passed, 0 failed' "$log"||return 1
		grep -aqE 'scheduler self test done: [1-9][0-9]* passed, 0 failed' "$log"||return 1
	elif [ "$name" = desktop ];then
		local component
		for component in window-manager 'window-manager mobile' shell 'shell mobile' \
			'shell mobile gestures' settings text-editor calculator assistive log-viewer;do
			grep -aqF "desktop smoke $component once passed" "$log"||return 1
		done
	else
		grep -aq 'x86 context selftest: nested trap preserved 720-byte user frame' "$log"||return 1
		grep -aqE 'ktest: [1-9][0-9]* passed, 0 failed' "$log"||return 1
	fi
	[ "$QUIET" = 1 ]||tail -n 10 "$log"
}
run_case kernel "loglevel=6 bootlogo=1 console=ttyS0,115200 x86_platform_selftest mm_selftest sched_selftest kernel_only_test"
run_case user "loglevel=6 bootlogo=1 console=ttyS0,115200 x86_context_selftest poweroff_after_test"
run_case desktop "loglevel=6 bootlogo=0 console=ttyS0,115200 desktop_smoke_test"
echo "x86_64 UEFI kernel, userspace and desktop cases passed"
