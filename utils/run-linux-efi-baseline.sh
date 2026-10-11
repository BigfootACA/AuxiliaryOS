#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Firmware baseline for test artifacts; this does not test AuxiliaryOS EBS.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
AAVMF_CODE="${AAVMF_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}"
AAVMF_VARS="${AAVMF_VARS:-/usr/share/AAVMF/AAVMF_VARS.fd}"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	O="$BUILD_DIR" bash "$TOPDIR/utils/build-linux-efi.sh"
fi
[ -s "$AAVMF_CODE" ]
[ -s "$AAVMF_VARS" ]
LOGDIR="$(mktemp -d "$BUILD_DIR/linux-efi-baseline.XXXXXX")"
printf 'Linux EFI baseline logs: %s\n' "$LOGDIR"
for mode in dt acpi;do
	if [ "$mode" = dt ];then
		acpi_option=off
		firmware_acpi=off
	else
		acpi_option=force
		firmware_acpi=on
	fi
	cp "$AAVMF_VARS" "$LOGDIR/$mode-vars.fd"
	python3 "$TOPDIR/utils/efi-linux/boot-console.py" --log "$LOGDIR/$mode.log" --mode "$mode" -- \
		"$QEMU" -machine "virt,acpi=$firmware_acpi" -accel kvm -cpu host -smp 4 -m 1024M -display none -monitor none -serial stdio -no-reboot \
		-device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240 \
		-drive "if=pflash,format=raw,unit=0,file=$AAVMF_CODE,readonly=on" \
		-drive "if=pflash,format=raw,unit=1,file=$LOGDIR/$mode-vars.fd" \
		-qmp "unix:$LOGDIR/$mode-qmp.sock,server=on,wait=off" \
		-gdb "unix:$LOGDIR/$mode-gdb.sock,server=on,wait=off" \
		-kernel "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" \
		-initrd "$BUILD_DIR/linux-efi-initramfs.cpio" \
		-append "earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init acpi=$acpi_option panic=0"
done
