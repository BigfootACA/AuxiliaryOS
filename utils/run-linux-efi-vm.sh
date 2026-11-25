#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:?O must name the session build tree}"
QEMU="${QEMU:-qemu-system-aarch64}"
CPU="${CPU:-cortex-a53}"
QEMU_ACCEL="${QEMU_ACCEL:-tcg}"
VIRTUALIZATION="${VIRTUALIZATION:-on}"
VM_SELFTEST="${VM_SELFTEST:-0}"
case "$VM_SELFTEST" in
	0|1)memory=1024M;;
	ram)memory=4096M;;
	*)echo 'VM_SELFTEST must be 0, 1 or ram' >&2;exit 2;;
esac
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-vm.XXXXXX")"
printf 'EFI VM logs: %s\n' "$LOGDIR"
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet < "$BUILD_DIR/test-initramfs.cpio")
for fixture in vm-exit vm-spin vm-foreign vm-attributes vm-provider-exit vm-provider-flood;do
	cp "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" "$LOGDIR/root/efi/"
	chmod 755 "$LOGDIR/root/efi/$fixture.efi"
done
if [ "$VM_SELFTEST" = ram ];then
	commandline='loglevel=6 driver_selftest=efi-vm-ram kernel_only_test usb_gadget_functions=adb'
elif [ "$VM_SELFTEST" = 1 ];then
	commandline='loglevel=6 driver_selftest=efi-vm kernel_only_test usb_gadget_functions=adb'
else
	cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/root/efi/Linux.efi"
	cp "$BUILD_DIR/linux-efi-initramfs.cpio" "$LOGDIR/root/efi/linux-initramfs.cpio"
	chmod 755 "$LOGDIR/root/efi/Linux.efi"
	commandline='loglevel=6 usb_gadget_functions=adb'
fi
if [ "$CPU" = cortex-a53 ];then commandline+=' virt_test_engine=nvhe';fi
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o --format=newc --quiet > "$LOGDIR/initramfs.cpio")
machine=(-machine "virt,virtualization=$VIRTUALIZATION,gic-version=3,its=off" -accel "$QEMU_ACCEL" -cpu "$CPU" -smp 4 -m "$memory"
	-display none -monitor none -nic none -no-reboot)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/host.dtb" > "$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/host.dtb" "$LOGDIR/host.dtb" 2>"$LOGDIR/dtc.log"
if [ "$VM_SELFTEST" != 0 ];then
	extra=(--selftest)
	if [ "$VM_SELFTEST" = ram ];then extra=(--selftest ram);fi
	if [ "$VIRTUALIZATION" = off ];then extra+=(--unsupported);fi
	python3 utils/efi-linux/vm-console.py --log "$LOGDIR/serial.log" --timeout 180 "${extra[@]}" -- \
		"$QEMU" "${machine[@]}" -dtb "$LOGDIR/host.dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$LOGDIR/initramfs.cpio" -append "$commandline" -serial stdio
else
	extra=()
	if [ "${VM_HOST_SHELL:-0}" = 1 ];then
		commandline+=' rdinit=/bin/sh'
		extra+=(--host-shell)
	fi
	if [ "${VM_PANIC:-0}" = 1 ];then extra+=(--panic);fi
	python3 utils/efi-linux/vm-console.py --log "$LOGDIR/serial.log" --timeout "${VM_CONSOLE_TIMEOUT:-600}" "${extra[@]}" -- \
		"$QEMU" "${machine[@]}" -dtb "$LOGDIR/host.dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$LOGDIR/initramfs.cpio" -append "$commandline" -serial stdio \
		-gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
fi
