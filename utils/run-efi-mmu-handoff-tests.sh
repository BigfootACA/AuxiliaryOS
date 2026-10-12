#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between1 and8' >&2;exit 2;;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
EFI_HANDOFF_TRACE="${EFI_HANDOFF_TRACE:-0}"
EFI_HANDOFF_CASE="${EFI_HANDOFF_CASE:-}"
case "$EFI_HANDOFF_CASE" in
	''|gic[23]-smp[14]-mmu-on|gic[23]-smp[14]-mmu-off);;
	*)echo 'EFI_HANDOFF_CASE must name one GIC2/3, SMP1/4, MMU-on/off case' >&2;exit 2;;
esac
case "$EFI_HANDOFF_TRACE" in
	0|1);;
	*)echo 'EFI_HANDOFF_TRACE must be0 or1' >&2;exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-mmu-handoff.XXXXXX")"
printf 'EFI MMU handoff logs: %s\n' "$LOGDIR"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/initramfs.cpio" "$BUILD_DIR/utils/efi-fixtures/mmu-handoff.efi" \
		"$BUILD_DIR/utils/efi-fixtures/mmu-handoff-off.efi" >"$LOGDIR/build.log" 2>&1
fi
boot_commandline='loglevel=6'
if [ "$EFI_HANDOFF_TRACE" = 1 ];then
	cp "$BUILD_DIR/kernel.elf" "$LOGDIR/kernel.elf"
	boot_commandline+=' efi_trace'
fi
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
cp "$BUILD_DIR/utils/efi-fixtures/mmu-handoff.efi" "$LOGDIR/initramfs/efi/MmuHandoff.efi"
cp "$BUILD_DIR/utils/efi-fixtures/mmu-handoff-off.efi" "$LOGDIR/initramfs/efi/MmuHandoffOff.efi"
chmod 755 "$LOGDIR/initramfs/efi/MmuHandoff.efi"
chmod 755 "$LOGDIR/initramfs/efi/MmuHandoffOff.efi"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o -H newc --quiet >"$LOGDIR/initramfs.cpio")
for version in 2 3;do
for cpus in 1 4;do
for mmu in on off;do
	case_name="gic$version-smp$cpus-mmu-$mmu"
	if [ -n "$EFI_HANDOFF_CASE" ]&&[ "$EFI_HANDOFF_CASE" != "$case_name" ];then continue;fi
	case_dir="$LOGDIR/$case_name"
	mkdir -p "$case_dir"
	diagnostics=()
	if [ "$EFI_HANDOFF_TRACE" = 1 ];then diagnostics=(--diagnostics "$case_dir" --kernel-elf "$LOGDIR/kernel.elf");fi
	machine=(-machine "virt,virtualization=off,gic-version=$version" -accel kvm -cpu host -smp "$cpus" -m 128M
		-display none -monitor none -no-reboot -nic none -device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	python3 utils/efi-linux/mmu-console.py --log "$case_dir/serial.log" --cpus "$cpus" --mmu "$mmu" "${diagnostics[@]}" -- \
		"$QEMU" "${machine[@]}" -dtb "$case_dir/dtb.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
		-append "$boot_commandline" -serial stdio -gdb "unix:$case_dir/gdb.sock,server=on,wait=off"
	grep -aq "EFI_ARM64_CPUS_OFF_PASS: $((cpus-1))" "$case_dir/serial.log"
	printf 'PASS: pending MMU %s, GIC%s and%s vCPUs\n' "$mmu" "$version" "$cpus"
done
done
done
