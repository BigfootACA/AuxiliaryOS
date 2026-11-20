#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Original Windows media, fresh native CMD/USB proof and real EBS privilege.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
EFI_EXECUTION="${EFI_EXECUTION:-el1}"
commandline='loglevel=6 efi_trace usb_gadget_functions=adb'
case "${EFI_VIRT_ENGINE:-}" in
	'');;
	nvhe)commandline+=' virt_test_engine=nvhe';;
	*)echo 'EFI_VIRT_ENGINE must be empty or nvhe' >&2;exit 2;;
esac
case "$EFI_EXECUTION" in
	el0)virtualization=off;default_accel=kvm;;
	el1)virtualization=on;default_accel=tcg;;
	*)echo 'EFI_EXECUTION must be el0 or el1' >&2;exit 2;;
esac
virtualization="${QEMU_VIRTUALIZATION:-$virtualization}"
case "$virtualization" in
	on)default_accel=tcg;;
	off)default_accel=kvm;;
	*)echo 'QEMU_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-$default_accel}"
case "$QEMU_ACCEL" in
	kvm)default_cpu=host;default_delay=1;;
	tcg)default_cpu=cortex-a710;default_delay=5;;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
QEMU_CPU="${QEMU_CPU:-$default_cpu}"
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
WINDOWS_ISO="${WINDOWS_ISO:-/home/bigfoot/CNBYDJ_PE_V4.0.0.ISO}"
WINDOWS_VERSION="${WINDOWS_VERSION:-10.0.28000.1450}"
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in [1-8]);; *)echo 'BUILD_JOBS must be between1 and8' >&2;exit 2;;esac
test -s "$WINDOWS_ISO"
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/windows-efi-handoff.XXXXXX")"
printf 'Windows EFI handoff logs: %s\n' "$LOGDIR"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:int(os.environ.get("BUILD_JOBS", "8"))])))')"
	env -u QEMU_CPU taskset -c "$build_cpu_set" \
		env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/build.log" 2>&1
fi
cp "$BUILD_DIR/kernel.kern" "$BUILD_DIR/kernel.elf" "$LOGDIR/"
cp "$BUILD_DIR/test-initramfs.cpio" "$LOGDIR/initramfs.cpio"
case_id="EFI-TEST-CASE-${KERNEL_REVISION:-$(git rev-parse --short HEAD)}-$(basename "$LOGDIR")"
printf '%s\n' "$case_id" >"$LOGDIR/EFITEST.ID"
python3 utils/efi-windows/result_disk.py "$LOGDIR/result.img" \
	--batch utils/efi-windows/accept.cmd --case-id "$LOGDIR/EFITEST.ID" \
	>"$LOGDIR/mkfs.log" 2>&1
sha256sum "$LOGDIR/kernel.kern" "$LOGDIR/kernel.elf" "$LOGDIR/initramfs.cpio" "$WINDOWS_ISO" \
	utils/efi-windows/accept.cmd >"$LOGDIR/artifacts.sha256"
machine=(-machine "virt,virtualization=$virtualization,gic-version=3,its=off"
	-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp 4 -m 4G
	-display none -monitor none -nic none -no-reboot -device ramfb -device virtio-rng-pci
	-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0
	-drive "file=$WINDOWS_ISO,format=raw,if=none,id=optical,media=cdrom,readonly=on"
	-device usb-storage,bus=xhci.0,drive=optical
	-drive "file=$LOGDIR/result.img,format=raw,if=none,id=proof,cache=writeback"
	-device usb-storage,bus=xhci.0,drive=proof,removable=on)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
python3 utils/efi-windows/run-iso.py --case "$case_id" --version "$WINDOWS_VERSION" \
	--execution "$EFI_EXECUTION" --target-level "${EFI_TARGET_LEVEL:-0}" \
	--diagnostic-ram 0x40000000:0x100000000 \
	--timeout "${WINDOWS_TIMEOUT:-7200}" --command-timeout "${WINDOWS_COMMAND_TIMEOUT:-1800}" \
	--total-timeout "${WINDOWS_TOTAL_TIMEOUT:-1800}" \
	--boot-key-delay "${WINDOWS_BOOT_KEY_DELAY:-$default_delay}" "$LOGDIR" -- \
	"$QEMU" "${machine[@]}" -S -dtb "$LOGDIR/dtb.dtb" -kernel "$LOGDIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
	-append "$commandline" -pidfile "$LOGDIR/qemu.pid" \
	-chardev "socket,id=uart,path=$LOGDIR/uart.sock,server=on,wait=off,logfile=$LOGDIR/serial.log" -serial chardev:uart \
	-qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" -gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
