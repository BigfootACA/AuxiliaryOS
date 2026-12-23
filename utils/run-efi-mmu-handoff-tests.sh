#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
HEAD="$(git rev-parse HEAD)"
TREE="$(git rev-parse "HEAD^{tree}")"
RUN_UTC="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
printf 'HEAD=%s TREE=%s\n' "$HEAD" "$TREE"
printf 'RUN_UTC=%s\n' "$RUN_UTC"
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
KERNEL_IMAGE="${KERNEL_IMAGE:-$BUILD_DIR/kernel.kern}"
KERNEL_ELF="${KERNEL_ELF:-$BUILD_DIR/kernel.elf}"
EFI_EXECUTION="${EFI_EXECUTION:-el0}"
case "$EFI_EXECUTION" in
	el0)virtualization=off;;
	el1)virtualization=on;;
	*)echo 'EFI_EXECUTION must be el0 or el1' >&2;exit 2;;
esac
virtualization="${QEMU_VIRTUALIZATION:-$virtualization}"
case "$virtualization" in
	on)target_level=2;default_accel=tcg;;
	off)target_level=1;default_accel=kvm;;
	*)echo 'QEMU_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-$default_accel}"
handoff_context="${EFI_HANDOFF_CONTEXT:-direct}"
case "$handoff_context" in
	direct);;
	hvc)
		if [ "$EFI_EXECUTION" != el0 ]||[ "$virtualization" != on ];then
			echo 'HVC handoff tests require software execution and physical EL2' >&2
			exit 2
		fi;;
	*)echo 'EFI_HANDOFF_CONTEXT must be direct or hvc' >&2;exit 2;;
esac
case "$QEMU_ACCEL" in
	kvm|tcg);;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
QEMU_CPU="${QEMU_CPU:-host}"
if [ "$QEMU_ACCEL" = tcg ]&&[ "$QEMU_CPU" = host ];then QEMU_CPU=cortex-a53;fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
DEVICE_TOPOLOGY="${DEVICE_TOPOLOGY:-virtio}"
case "$DEVICE_TOPOLOGY" in
	virtio|minimal);;
	*)echo 'DEVICE_TOPOLOGY must be virtio or minimal' >&2;exit 2;;
esac
EFI_HANDOFF_TRACE="${EFI_HANDOFF_TRACE:-0}"
EFI_HANDOFF_CASE="${EFI_HANDOFF_CASE:-}"
EFI_HANDOFF_MEMORY="${EFI_HANDOFF_MEMORY:-512M}"
EFI_RUNTIME_VECTOR_ONLY="${EFI_RUNTIME_VECTOR_ONLY:-0}"
EFI_RUNTIME_RESET="${EFI_RUNTIME_RESET:-0}"
case "$EFI_RUNTIME_RESET" in
	0|1);;
	*)echo 'EFI_RUNTIME_RESET must be 0 or 1' >&2;exit 2;;
esac
if [ "$EFI_RUNTIME_RESET" = 1 ]&&[ "$EFI_RUNTIME_VECTOR_ONLY" != 1 ];then
	echo 'EFI_RUNTIME_RESET requires EFI_RUNTIME_VECTOR_ONLY=1' >&2
	exit 2
fi
case "$EFI_HANDOFF_CASE" in
	''|gic[23]-smp[14]-mmu-on|gic[23]-smp[14]-mmu-off);;
	*)echo 'EFI_HANDOFF_CASE must name one GIC2/3, SMP1/4, MMU-on/off case' >&2;exit 2;;
esac
case "$EFI_HANDOFF_TRACE" in
	0|1);;
	*)echo 'EFI_HANDOFF_TRACE must be0 or1' >&2;exit 2;;
esac
case "$EFI_HANDOFF_MEMORY" in
	256M|512M);;
	*)echo 'EFI_HANDOFF_MEMORY must be 256M or 512M' >&2;exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-mmu-handoff.XXXXXX")"
printf 'EFI MMU handoff logs: %s\n' "$LOGDIR"
print_case_evidence(){
	local name="$1" serial="$2" errors
	errors="$(grep -acE 'WARN|ERROR' "$serial" 2>/dev/null || true)"
	errors="${errors:-0}"
	printf 'CASE=%s HEAD=%s TREE=%s RUN_UTC=%s WARN_ERROR=%s\n' \
		"$name" "$HEAD" "$TREE" "$RUN_UTC" "$errors"
	grep -aE 'WARN|ERROR' "$serial" 2>/dev/null || printf 'WARN|ERROR: none\n'
}
runtime_fault_target=()
if [ "$EFI_RUNTIME_VECTOR_ONLY" = 1 ];then
	runtime_fault_target=("$BUILD_DIR/utils/efi-fixtures/runtime-fault-handoff.efi")
fi
if [ "${SKIP_BUILD:-0}" != 1 ];then
	env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" \
		flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" "$BUILD_DIR/utils/efi-fixtures/mmu-handoff.efi" \
		"$BUILD_DIR/utils/efi-fixtures/mmu-handoff-off.efi" "$BUILD_DIR/utils/efi-fixtures/el2-context.efi" \
		"$BUILD_DIR/utils/efi-fixtures/mmu-hvc-handoff.efi" "$BUILD_DIR/utils/efi-fixtures/mmu-hvc-handoff-off.efi" \
		"${runtime_fault_target[@]}" >"$LOGDIR/build.log" 2>&1
fi
cp --reflink=auto "$KERNEL_ELF" "$LOGDIR/kernel.elf"
boot_commandline='loglevel=6 usb_gadget_functions=adb'
if [ "$EFI_RUNTIME_VECTOR_ONLY" = 1 ]&&[ "$EFI_RUNTIME_RESET" = 0 ];then
	boot_commandline+=' efi_runtime_fault_park=1'
elif [ "$EFI_RUNTIME_RESET" = 1 ];then
	boot_commandline+=' efi_runtime_fault_park=0'
fi
if [ "$EFI_RUNTIME_VECTOR_ONLY" = 1 ];then
	boot_commandline+=' dyndbg="file *boot-exit.c format retained +p"'
fi
if [ "$EFI_HANDOFF_TRACE" = 1 ];then
	boot_commandline+=' efi_trace'
fi
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
if [ "$EFI_RUNTIME_VECTOR_ONLY" != 1 ];then
	cp "$BUILD_DIR/utils/efi-fixtures/mmu-handoff.efi" "$LOGDIR/initramfs/efi/MmuHandoff.efi"
	cp "$BUILD_DIR/utils/efi-fixtures/mmu-handoff-off.efi" "$LOGDIR/initramfs/efi/MmuHandoffOff.efi"
	chmod 755 "$LOGDIR/initramfs/efi/"{MmuHandoff,MmuHandoffOff}.efi
fi
if [ "$EFI_RUNTIME_VECTOR_ONLY" = 1 ];then
	cp "$BUILD_DIR/utils/efi-fixtures/runtime-fault-handoff.efi" "$LOGDIR/initramfs/efi/RuntimeFault.efi"
	chmod 755 "$LOGDIR/initramfs/efi/RuntimeFault.efi"
fi
if [ "$handoff_context" = hvc ];then
	cp "$BUILD_DIR/utils/efi-fixtures/mmu-hvc-handoff.efi" "$LOGDIR/initramfs/efi/MmuHvcHandoff.efi"
	cp "$BUILD_DIR/utils/efi-fixtures/mmu-hvc-handoff-off.efi" "$LOGDIR/initramfs/efi/MmuHvcHandoffOff.efi"
	chmod 755 "$LOGDIR/initramfs/efi/"{MmuHvcHandoff,MmuHvcHandoffOff}.efi
fi
if [ "$EFI_EXECUTION" = el0 ]&&[ "$virtualization" = on ];then
	cp "$BUILD_DIR/utils/efi-fixtures/el2-context.efi" "$LOGDIR/initramfs/efi/El2Context.efi"
	chmod 755 "$LOGDIR/initramfs/efi/El2Context.efi"
fi
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o -H newc --quiet >"$LOGDIR/initramfs.cpio")
if [ "$EFI_RUNTIME_VECTOR_ONLY" = 1 ];then
	case_dir="$LOGDIR/runtime-vector"
	mkdir -p "$case_dir"
	machine=(-machine "virt,virtualization=off,gic-version=2" -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp 1 -m "$EFI_HANDOFF_MEMORY"
		-display none -monitor none -nic none)
	if [ "$EFI_RUNTIME_RESET" = 0 ];then machine+=(-no-reboot);fi
	if [ "$EFI_RUNTIME_RESET" = 1 ];then machine+=(-S);fi
	if [ "$DEVICE_TOPOLOGY" = virtio ];then
		machine+=(-device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
	fi
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	runtime_args=(--runtime-fault)
	if [ "$EFI_RUNTIME_RESET" = 1 ];then runtime_args+=(--runtime-reset);fi
	python3 utils/efi-linux/mmu-console.py "${runtime_args[@]}" --log "$case_dir/serial.log" --cpus 1 \
		--mmu on --kernel-elf "$LOGDIR/kernel.elf" --execution el0 --target-level 1 \
		--gdb-socket "$case_dir/gdb.sock" -- \
		"$QEMU" "${machine[@]}" -dtb "$case_dir/dtb.dtb" -kernel "$KERNEL_IMAGE" \
		-initrd "$LOGDIR/initramfs.cpio" -append "$boot_commandline" -serial stdio \
		-gdb "unix:$case_dir/gdb.sock,server=on,wait=off" \
		-qmp "unix:$case_dir/qmp.sock,server=on,wait=off"
	print_case_evidence "runtime-vector-reset${EFI_RUNTIME_RESET}" "$case_dir/serial.log"
	printf 'PASS: production EBS retained-vector fault path\n'
	exit
fi
for version in 2 3;do
for cpus in 1 4;do
for mmu in on off;do
	case_name="gic$version-smp$cpus-mmu-$mmu"
	if [ -n "$EFI_HANDOFF_CASE" ]&&[ "$EFI_HANDOFF_CASE" != "$case_name" ];then continue;fi
	case_dir="$LOGDIR/$case_name"
	mkdir -p "$case_dir"
	diagnostics=(--execution "$EFI_EXECUTION" --target-level "$target_level" --diagnostics "$case_dir" --kernel-elf "$LOGDIR/kernel.elf")
	if [ "$handoff_context" = hvc ];then diagnostics+=(--hvc-boot-exit);fi
	if [ "$EFI_EXECUTION" = el0 ]&&[ "$virtualization" = on ];then diagnostics+=(--el2-context);fi
	machine=(-machine "virt,virtualization=$virtualization,gic-version=$version"
		-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m "$EFI_HANDOFF_MEMORY"
		-display none -monitor none -no-reboot -nic none)
	if [ "$DEVICE_TOPOLOGY" = virtio ];then machine+=(-device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240);fi
	if [ "$virtualization" = on ];then
		machine+=(-S)
		diagnostics+=(--gdb-socket "$case_dir/gdb.sock")
	fi
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	python3 utils/efi-linux/mmu-console.py --log "$case_dir/serial.log" --cpus "$cpus" --mmu "$mmu" "${diagnostics[@]}" -- \
		"$QEMU" "${machine[@]}" -dtb "$case_dir/dtb.dtb" -kernel "$KERNEL_IMAGE" -initrd "$LOGDIR/initramfs.cpio" \
		-append "$boot_commandline" -serial stdio -gdb "unix:$case_dir/gdb.sock,server=on,wait=off"
	grep -aq "EFI_ARM64_CPUS_OFF_PASS: $((cpus-1))" "$case_dir/serial.log"
	print_case_evidence "$case_name" "$case_dir/serial.log"
	printf 'PASS: pending MMU %s, GIC%s and%s vCPUs\n' "$mmu" "$version" "$cpus"
done
done
done
