#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Real AuxiliaryOS -> unmodified ARM64 Linux EFI boot acceptance.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
EFI_EXECUTION="${EFI_EXECUTION:-el0}"
case "$EFI_EXECUTION" in
	el0)default_timeout=120;;
	el1)default_timeout=240;;
	*)echo 'EFI_EXECUTION must be el0 or el1' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-kvm}"
case "$QEMU_ACCEL" in
	kvm|tcg);;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
QEMU_CPU="${QEMU_CPU:-host}"
if [ "$QEMU_ACCEL" = tcg ]&&[ "$QEMU_CPU" = host ];then QEMU_CPU=cortex-a53;fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
virtualization=off
if [ "$EFI_EXECUTION" = el1 ];then virtualization=on;fi
virtualization="${QEMU_VIRTUALIZATION:-$virtualization}"
case "$virtualization" in
	on|off);;
	*)echo 'QEMU_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
GIC_VERSION="${GIC_VERSION:-2}"
case "$GIC_VERSION" in
	2|3);;
	*)echo 'GIC_VERSION must be 2 or 3' >&2;exit 2;;
esac
HANDOFF_MODE="${HANDOFF_MODE:-dt}"
case "$HANDOFF_MODE" in
	dt|acpi|generated);;
	*)echo 'HANDOFF_MODE must be dt, acpi or generated' >&2;exit 2;;
esac
DEVICE_TOPOLOGY="${DEVICE_TOPOLOGY:-virtio}"
EFI_TIMER_DRIVER="${EFI_TIMER_DRIVER:-0}"
case "$EFI_TIMER_DRIVER" in
	0|1);;
	*)echo 'EFI_TIMER_DRIVER must be0 or1' >&2;exit 2;;
esac
case "$DEVICE_TOPOLOGY" in
	virtio|usb|minimal);;
	*)echo 'DEVICE_TOPOLOGY must be virtio, usb or minimal' >&2;exit 2;;
esac
EFI_HANDOFF_TRACE="${EFI_HANDOFF_TRACE:-0}"
case "$EFI_HANDOFF_TRACE" in
	0|1);;
	*)echo 'EFI_HANDOFF_TRACE must be0 or1' >&2;exit 2;;
esac
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
if [ "${SKIP_BUILD:-0}" != 1 ];then
	env -u QEMU_CPU O="$BUILD_DIR" BUILD_JOBS="$BUILD_JOBS" \
		bash "$TOPDIR/utils/build-linux-efi.sh"
	timer_targets=()
	if [ "$EFI_TIMER_DRIVER" = 1 ];then timer_targets+=("$BUILD_DIR/utils/efi-fixtures/timer-arch-driver.efi");fi
	env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" \
		flock "$BUILD_DIR/.agent-build.lock" \
		make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" kernel.kern test-initramfs.cpio "${timer_targets[@]}"
fi
for artifact in kernel.kern test-initramfs.cpio linux-efi-build/arch/arm64/boot/Image linux-efi-initramfs.cpio;do
	[ -s "$BUILD_DIR/$artifact" ]
done
LOGDIR="$(mktemp -d "$BUILD_DIR/linux-efi-handoff.XXXXXX")"
printf 'EFI Linux handoff logs: %s\n' "$LOGDIR"
cp "$BUILD_DIR/kernel.elf" "$LOGDIR/kernel.elf"
diagnostics=(--execution "$EFI_EXECUTION" --timeout "${HANDOFF_TIMEOUT:-$default_timeout}"
	--diagnostics "$LOGDIR" --kernel-elf "$LOGDIR/kernel.elf")
if [ "$DEVICE_TOPOLOGY" = minimal ];then diagnostics+=(--minimal);fi
target_level=1
if [ "$virtualization" = on ];then target_level=2;fi
diagnostics+=(--target-level "$target_level" --gdb-socket "$LOGDIR/gdb.sock")
boot_commandline='loglevel=6 usb_gadget_functions=adb'
if [ "$EFI_HANDOFF_TRACE" = 1 ];then
	boot_commandline+=' efi_trace'
fi
if [ "${EFI_RUNTIME_PROPERTIES_CHECK:-0}" = 1 ];then
	boot_commandline+=' efi_trace'
	diagnostics+=(--runtime-properties)
fi
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/initramfs/efi/Linux.efi"
cp "$BUILD_DIR/linux-efi-initramfs.cpio" "$LOGDIR/initramfs/efi/linux-initramfs.cpio"
chmod 755 "$LOGDIR/initramfs/efi/Linux.efi"
if [ "$EFI_TIMER_DRIVER" = 1 ];then
	cp "$BUILD_DIR/utils/efi-fixtures/timer-arch-driver.efi" "$LOGDIR/initramfs/efi/"
	chmod 755 "$LOGDIR/initramfs/efi/timer-arch-driver.efi"
	diagnostics+=(--timer-driver)
fi
# This private extracted archive needs directories and symlinks too, including
# EFI binaries excluded by the repository's source-search ignore rules.
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine "virt,virtualization=$virtualization,gic-version=$GIC_VERSION"
	-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp 4 -m 1024M
	-display none -monitor none -no-reboot)
if [ "$DEVICE_TOPOLOGY" != minimal ];then
	machine+=(-device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
else machine+=(-nic none);fi
if [ "$DEVICE_TOPOLOGY" = usb ];then
	machine+=(-m 4G -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0)
	if [ "$GIC_VERSION" = 3 ];then machine+=(-machine its=off);fi
	printf '%s\n' 'EFI-HANDOFF-USB-DISK' >"$LOGDIR/marker.txt"
	for disk in a b;do
		image="$LOGDIR/usb-$disk.img"
		truncate -s 32M "$image"
		mkfs.fat -F 16 "$image" >"$LOGDIR/usb-$disk-mkfs.log"
		mcopy -i "$image" "$LOGDIR/marker.txt" ::marker.txt
		machine+=(-drive "file=$image,if=none,id=usb_$disk,format=raw" -device "usb-storage,bus=xhci.0,drive=usb_$disk")
	done
	diagnostics+=(--usb)
fi
boot=(-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" -append "$boot_commandline")
dtb="$LOGDIR/dtb.dtb"
if [ "$HANDOFF_MODE" = acpi ];then
	AAVMF_CODE="${AAVMF_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}"
	AAVMF_VARS="${AAVMF_VARS:-/usr/share/AAVMF/AAVMF_VARS.fd}"
	[ -s "$AAVMF_CODE" ]
	[ -s "$AAVMF_VARS" ]
	esp="$LOGDIR/esp"
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTAA64.EFI"
	cp "$LOGDIR/initramfs.cpio" "$esp/initramfs.cpio"
	printf '%s\n' "$boot_commandline" >"$esp/cmdline.txt"
	cp "$AAVMF_VARS" "$LOGDIR/vars.fd"
	machine+=(-machine acpi=on
		-drive "if=pflash,format=raw,unit=0,file=$AAVMF_CODE,readonly=on"
		-drive "if=pflash,format=raw,unit=1,file=$LOGDIR/vars.fd")
	boot=(-drive "file=fat:rw:$esp,format=raw,media=disk")
	dtb="$esp/dtb.dtb"
fi
if [ "${QEMU_WAIT_GDB:-0}" = 1 ];then machine+=(-S);fi
machine+=(-S)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>"$LOGDIR/dtc.log"
if [ "$HANDOFF_MODE" != acpi ];then boot+=(-dtb "$dtb");fi
python3 "$TOPDIR/utils/efi-linux/handoff-console.py" --log "$LOGDIR/serial.log" --mode "$HANDOFF_MODE" "${diagnostics[@]}" -- \
	"$QEMU" "${machine[@]}" "${boot[@]}" -serial stdio -qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" \
	-gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
