#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Reversible whole-scheduler handoff with real kernel and EL0 threads.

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
	*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/scheduler-handoff.XXXXXX")"
printf 'Scheduler handoff logs: %s\n' "$LOGDIR"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	if ! TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/build.log" 2>&1;then
		tail -n 40 "$LOGDIR/build.log"
		exit 1
	fi
fi
for cpus in 1 4;do
	case_dir="$LOGDIR/smp$cpus"
	mkdir -p "$case_dir"
	machine=(-machine virt,virtualization=off -accel kvm -cpu host -smp "$cpus" -m 256M
		-nic none -display none -monitor none -no-reboot)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	debugger=(-gdb "unix:$case_dir/gdb.sock,server=on,wait=off")
	if [ "${QEMU_WAIT_GDB:-0}" = 1 ];then debugger+=(-S);fi
	result=0
	timeout 90 "$QEMU" "${machine[@]}" "${debugger[@]}" -dtb "$case_dir/dtb.dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append 'loglevel=6 driver_selftest=sched-handoff handoff_scheduler_test kernel_only_test' \
		-serial "file:$case_dir/serial.log" >"$case_dir/qemu.log" 2>&1 || result=$?
	if [ "$result" != 0 ]||grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed' "$case_dir/serial.log";then
		tail -n 45 "$case_dir/serial.log" "$case_dir/qemu.log"
		exit 1
	fi
	grep -aEq 'scheduler handoff self test done: [1-9][0-9]* passed, 0 failed' "$case_dir/serial.log"
	grep -aq 'Powering off' "$case_dir/serial.log"
	printf 'PASS: reversible scheduler handoff with %s KVM vCPUs\n' "$cpus"
	grep -a 'scheduler handoff self test done:' "$case_dir/serial.log"
done
