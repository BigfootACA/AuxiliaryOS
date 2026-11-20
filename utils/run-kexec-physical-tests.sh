#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Actual ARM64 CPU_OFF/CPU_ON, MMU-off continuation and relocation regression.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
KEXEC_TARGET_LEVEL="${KEXEC_TARGET_LEVEL:-el1}"
case "$KEXEC_TARGET_LEVEL" in
	el1)virtualization=off;default_accel=kvm;;
	el2)virtualization=on;default_accel=tcg;;
	*)echo 'KEXEC_TARGET_LEVEL must be el1 or el2' >&2;exit 2;;
esac
virtualization="${QEMU_VIRTUALIZATION:-$virtualization}"
case "$virtualization" in
	on)default_accel=tcg;;
	off)if [ "$KEXEC_TARGET_LEVEL" = el2 ];then echo 'EL2 requires virtualization=on' >&2;exit 2;fi;;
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
GIC_VERSION="${GIC_VERSION:-2}"
case "$GIC_VERSION" in
	2|3);;
	*)echo 'GIC_VERSION must be 2 or 3' >&2;exit 2;;
esac
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	[1-8]);;
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/kexec-physical.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'Physical kexec logs: %s\n' "$LOGDIR"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	if ! env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/build.log" 2>&1;then
		tail -n 40 "$LOGDIR/build.log"
		exit 1
	fi
fi
capture_failure(){
	local directory="$1"
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
		-ex "target remote $directory/gdb.sock" -ex 'info threads' -ex 'thread apply all info registers' \
		-ex 'thread apply all bt' -ex 'p/x last_crash' -ex detach >"$directory/failure.gdb.log" 2>&1 || true
}

for cpus in 1 4;do
machine=(-machine "virt,virtualization=$virtualization,gic-version=$GIC_VERSION"
	-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m 128M
	-nic none -display none -monitor none -no-reboot)
machine+=(-device virtio-rng-pci -device virtio-keyboard-pci -device virtio-gpu-pci,xres=320,yres=240)
for mode in forward overlap;do
for attributes in original normalized;do
	case_dir="$LOGDIR/smp$cpus-$mode-$attributes"
	mkdir -p "$case_dir"
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	debugger=(-gdb "unix:$case_dir/gdb.sock,server=on,wait=off")
	if [ "${QEMU_WAIT_GDB:-0}" = 1 ];then debugger+=(-S);fi
	commandline='loglevel=6 driver_selftest=kexec-physical kexec_physical_test kernel_only_test usb_gadget_functions=adb'
	if [ "$KEXEC_TARGET_LEVEL" = el2 ];then commandline+=' kexec_physical_el2';fi
	if [ "$KEXEC_TARGET_LEVEL" = el1 ]&&[ "$virtualization" = on ];then commandline+=' kexec_physical_smc';fi
	if [ "$mode" = overlap ];then commandline+=' kexec_physical_overlap';fi
	if [ "$attributes" = normalized ];then commandline+=' kexec_runtime_map_normalized';fi
	qemu_test_register_guest "$case_dir/qemu.pid" "$case_dir/qmp.sock"
	"$QEMU" "${machine[@]}" "${debugger[@]}" -daemonize -pidfile "$case_dir/qemu.pid" \
		-qmp "unix:$case_dir/qmp.sock,server=on,wait=off" \
		-dtb "$case_dir/dtb.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$commandline" -serial "file:$case_dir/serial.log" >"$case_dir/qemu.log" 2>&1
	vm_pid="$(<"$case_dir/qemu.pid")"
	deadline=$((SECONDS+90))
	while kill -0 "$vm_pid" 2>/dev/null;do
		if grep -aEq 'FAIL|PANIC|Unexpected kernel behavior|Alloc mmu table failed' "$case_dir/serial.log";then
			capture_failure "$case_dir"
			tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
			printf 'FAIL: logs retained in %s; test processes will be cleaned up\n' "$case_dir"
			exit 1
		fi
		if [ "$SECONDS" -ge "$deadline" ];then
			capture_failure "$case_dir"
			printf 'INCOMPLETE: observation ended; logs retained in %s; test processes will be cleaned up\n' "$case_dir"
			exit 2
		fi
		sleep 0.1
	done
	if grep -aEq 'FAIL|PANIC|Unexpected kernel behavior|Alloc mmu table failed' "$case_dir/serial.log";then
		capture_failure "$case_dir"
		tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
		exit 1
	fi
	grep -aq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log"
	grep -aq "KEXEC_ARM64_PHYSICAL_PASS: ${KEXEC_TARGET_LEVEL^^} " "$case_dir/serial.log"
	if [ "$KEXEC_TARGET_LEVEL" = el2 ];then
		grep -aq 'independent EL1/EL2 bank snapshots verified' "$case_dir/serial.log"
	fi
	grep -aq "confirmed $((cpus-1)) secondary CPUs OFF through firmware" "$case_dir/serial.log"
	grep -aq 'CPU_OFF/CPU_ON verified' "$case_dir/serial.log"
	grep -aq 'retained RS verified' "$case_dir/serial.log"
	grep -aq 'RX code and independent virtual mappings verified' "$case_dir/serial.log"
	grep -aq 'notification/hook/cached stub verified' "$case_dir/serial.log"
	grep -aq 'production RS activation verified' "$case_dir/serial.log"
	grep -aq 'cacheability rejection verified' "$case_dir/serial.log"
	grep -aq 'platform register x18 preserved' "$case_dir/serial.log"
	grep -aq 'kernel image code/data/rodata retained' "$case_dir/serial.log"
	grep -aq 'platform reset and IRQ retirement verified' "$case_dir/serial.log"
	if [ "$GIC_VERSION" = 3 ];then
		grep -aEq 'stopped [1-9][0-9]* ITS engines and [1-9][0-9]* LPI redistributors' "$case_dir/serial.log"
		grep -aq 'confirmed 3 device shutdown participants stopped' "$case_dir/serial.log"
	else
		grep -aq 'confirmed 2 device shutdown participants stopped' "$case_dir/serial.log"
	fi
	test "$(grep -ac 'bound to virtio-pci' "$case_dir/serial.log")" = 3
	printf 'PASS: %s physical %s continuation, %s vCPUs, %s relocation, %s runtime attributes\n' "$QEMU_ACCEL" "$KEXEC_TARGET_LEVEL" "$cpus" "$mode" "$attributes"
	grep -aE 'kexec core self test done:|KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log"
done
done
done
