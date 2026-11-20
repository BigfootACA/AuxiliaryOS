#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# AuxiliaryOS userspace kexec -> unmodified native Linux, without EFI EBS.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_VIRTUALIZATION="${QEMU_VIRTUALIZATION:-off}"
case "$QEMU_VIRTUALIZATION" in
	on)default_accel=tcg;;
	off)default_accel=kvm;;
	*)echo 'QEMU_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-$default_accel}"
case "$QEMU_ACCEL" in
	kvm|tcg);;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
QEMU_CPU="${QEMU_CPU:-host}"
if [ "$QEMU_ACCEL" = tcg ]&&[ "$QEMU_CPU" = host ];then QEMU_CPU=cortex-a53;fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in [1-8]);; *)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;esac
if [ "${SKIP_BUILD:-0}" != 1 ];then
	env -u QEMU_CPU O="$BUILD_DIR" BUILD_JOBS="$BUILD_JOBS" bash utils/build-linux-efi.sh
	env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j"$BUILD_JOBS" kernel.kern test-initramfs.cpio
fi
for artifact in kernel.kern kernel.elf test-initramfs.cpio linux-efi-build/arch/arm64/boot/Image linux-efi-initramfs.cpio;do
	test -s "$BUILD_DIR/$artifact"
done
LOGDIR="$(mktemp -d "$BUILD_DIR/kexec-linux.XXXXXX")"
source utils/qemu-test-cleanup.sh
printf 'Native Linux kexec logs: %s\n' "$LOGDIR"
sha256sum "$BUILD_DIR/kernel.kern" "$BUILD_DIR/kernel.elf" "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" >"$LOGDIR/artifacts.sha256"

make_disk(){
	local image="$1" marker="$2"
	truncate -s 32M "$image"
	mkfs.fat -F 16 "$image" >"$image-mkfs.log"
	printf '%s\n' "$marker" >"$LOGDIR/marker.txt"
	mcopy -i "$image" "$LOGDIR/marker.txt" ::marker.txt
}

run_case(){
	local api="$1" cpus="$2" topology="$3"
	local directory="$LOGDIR/$api-smp$cpus-$topology"
	mkdir -p "$directory/initramfs/kexec"
	(cd "$directory/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
	cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$directory/initramfs/kexec/Image"
	cp "$BUILD_DIR/linux-efi-initramfs.cpio" "$directory/initramfs/kexec/initramfs.cpio"
	printf '%s\n' 'not-a-Linux-Image' >"$directory/initramfs/kexec/bad-image"
	(cd "$directory/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$directory/initramfs.cpio")
	make_disk "$directory/block.img" KEXEC-BLOCK-DISK
	local machine=(-machine "virt,virtualization=$QEMU_VIRTUALIZATION,gic-version=3"
		-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m 1G
		-display none -monitor none -no-reboot -nic none
		-device virtio-rng-pci -device virtio-keyboard-pci -device virtio-mouse-pci -device virtio-tablet-pci
		-device virtio-gpu-pci,xres=320,yres=240 -netdev user,id=net -device virtio-net-pci,netdev=net
		-drive "file=$directory/block.img,format=raw,if=none,id=block" -device virtio-blk-pci,drive=block)
	local extra=()
	if [ "$QEMU_VIRTUALIZATION" = on ];then
		machine+=(-S)
		extra+=(--target-level 2)
	fi
	if [ "$topology" = usb ];then
		machine+=(-m 4G -machine its=off -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0)
		for disk in a b;do
			make_disk "$directory/usb-$disk.img" KEXEC-USB-DISK
			machine+=(-drive "file=$directory/usb-$disk.img,format=raw,if=none,id=usb_$disk"
				-device "usb-storage,bus=xhci.0,drive=usb_$disk")
		done
		extra+=(--usb)
	fi
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$directory/dtb.dtb" >"$directory/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$directory/dtb.dtb" "$directory/dtb.dtb" 2>"$directory/dtc.log"
	qemu_test_register_guest "$directory/qemu.pid" "$directory/qmp.sock"
	python3 utils/kexec-linux/console.py --directory "$directory" --api "$api" --cpus "$cpus" "${extra[@]}" \
		--kernel-elf "$BUILD_DIR/kernel.elf" --linux-elf "$BUILD_DIR/linux-efi-build/vmlinux" -- \
		"$QEMU" "${machine[@]}" -pidfile "$directory/qemu.pid" -dtb "$directory/dtb.dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$directory/initramfs.cpio" \
		-append 'loglevel=6 driver_selftest=kexec-native-core,boot-fdt,sysfs-attributes,file-read-guard' \
		-serial stdio -qmp "unix:$directory/qmp.sock,server=on,wait=off" \
		-gdb "unix:$directory/gdb.sock,server=on,wait=off" >"$directory/controller.log" 2>&1 &
	local controller=$!
	qemu_test_register_child "$controller"
	if wait "$controller";then
		cat "$directory/controller.log"
	else
		local result=$?
		cat "$directory/controller.log"
		tail -n 50 "$directory/serial.log"
		return "$result"
	fi
}

for api in file raw;do
	for cpus in 1 4;do run_case "$api" "$cpus" virtio;done
	if [ "${SKIP_USB:-0}" != 1 ];then run_case "$api" 4 usb;fi
done
