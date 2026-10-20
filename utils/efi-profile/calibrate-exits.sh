#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run only the existing real NV register test; own and reap its single guest.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
QEMU="${QEMU:-$BUILD_DIR/qemu-exit-build/qemu-system-aarch64}"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-exit-calibration.XXXXXX")"
source utils/qemu-test-cleanup.sh
printf 'EFI full-exit calibration logs: %s\n' "$LOGDIR"
python3 utils/efi-profile/map.py map "$BUILD_DIR/kernel.elf" "$LOGDIR/kernel.map" \
	--physical-base 0x40200000 --marker kernel_main
export EFI_PROFILE_MAP="$LOGDIR/kernel.map" EFI_PROFILE_OUTPUT="$LOGDIR/exits" EFI_PROFILE_QEMU="$QEMU"
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu max,sve=off,sme=off -smp 1 -m 256M
	-display none -monitor none -nic none -no-reboot -no-shutdown)
bash utils/efi-profile/exit-qemu.sh "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
qemu_test_register_guest "$LOGDIR/qemu.pid" "$LOGDIR/qmp.sock"
bash utils/efi-profile/exit-qemu.sh "${machine[@]}" -dtb "$LOGDIR/dtb.dtb" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/initramfs.cpio" \
	-append 'loglevel=6 driver_selftest=virt-nv-at,virt-nv-register kernel_only_test' \
	-pidfile "$LOGDIR/qemu.pid" -qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" \
	-serial "file:$LOGDIR/serial.log" >"$LOGDIR/qemu.log" 2>&1 &
child=$!
qemu_test_register_child "$child"
deadline=$((SECONDS+90))
while kill -0 "$child" 2>/dev/null;do
	if [ -f "$LOGDIR/serial.log" ];then
		if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed' "$LOGDIR/serial.log";then exit 1;fi
		if grep -aq 'kernel-only tests finished, powering off' "$LOGDIR/serial.log";then break;fi
	fi
	if [ "$SECONDS" -ge "$deadline" ];then echo 'FAIL: calibration deadline' >&2;exit 1;fi
	sleep .1
done
python3 utils/qemu-test-cleanup.py --guest "$LOGDIR/qemu.pid" "$LOGDIR/qmp.sock"
wait "$child"
grep -aEq 'ARM64 NV register self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/serial.log"
grep -aEq 'ARM64 NV address translation self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/serial.log"
python3 utils/efi-profile/exit-report.py "$LOGDIR" --elf "$BUILD_DIR/kernel.elf" --calibrate
