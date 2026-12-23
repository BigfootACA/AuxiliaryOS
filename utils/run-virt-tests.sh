#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Owned virt memory, real EL2 translations and actual EL1 vCPU execution.
# QEMU 10.2.0 needs qemu-patches/arm-at-{failed-walk,access-flag}.patch; QEMU can name a fixed binary.

set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
KERNEL_IMAGE="${KERNEL_IMAGE:-$BUILD_DIR/kernel.kern}"
KERNEL_ELF="${KERNEL_ELF:-$BUILD_DIR/kernel.elf}"
GDB="${GDB:-gdb}"
VIRT_TEST_CASE="${VIRT_TEST_CASE:-}"
case "$VIRT_TEST_CASE" in
	''|host-kvm|monitor-v8-tcg|monitor-tcg|monitor-mte-tcg|monitor-wide-tcg|monitor-nv-tcg|monitor-nv-secure-tcg|monitor-vhe-tcg);;
	*)echo 'VIRT_TEST_CASE must name a registered CPU profile' >&2;exit 2;;
esac
case_executed=0
mkdir -p "$BUILD_DIR/compiler-tmp"
export TMPDIR="$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/virt-tests.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'virt test logs: %s\n' "$LOGDIR"
if ! "$QEMU" -accel help >"$LOGDIR/accelerators.log" 2>&1;then
	cat "$LOGDIR/accelerators.log"
	exit 1
fi
if [ "${PREBUILT:-0}" != 1 ];then
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:8])))')"
	taskset -c "$build_cpu_set" flock "$BUILD_DIR/.agent-build.lock" make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j8 \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/build.log" 2>&1 || {
		tail -n 40 "$LOGDIR/build.log"
		exit 1
	}
fi

capture_failure(){
	local endpoint="$1" output="$2"
	timeout -s KILL 10s "$GDB" -batch -nx -q "$KERNEL_ELF" \
		-ex 'set pagination off' -ex "target remote $endpoint" -ex 'info threads' \
		-ex 'thread apply all info registers pc sp x0 x1 x2 x9 x10 x11 x12 x13' \
		-ex 'thread apply all info registers cpsr ESR_EL1 FAR_EL1 ELR_EL1 SCTLR_EL1 TCR_EL1 TTBR0_EL1 HCR_EL2' \
		-ex 'thread apply all bt' -ex 'p/x last_crash' \
		-ex 'x/gx &hyp_last_sequence' -ex 'p/x *(hyp_context*)&hyp_last_context' >"$output" 2>&1 || true
}

run_case(){
	local name="$1" accel="$2" cpu="$3" virtualization="$4"
	if [ -n "$VIRT_TEST_CASE" ]&&[ "$VIRT_TEST_CASE" != "$name" ];then return;fi
	case_executed=1
	local tagged_memory="${5:-off}"
	local secure="${6:-off}"
	local dtb="$LOGDIR/$name.dtb" log="$LOGDIR/$name.log"
	local pidfile="$LOGDIR/$name.pid" qmp="$LOGDIR/$name.qmp"
	local debugger="$LOGDIR/$name.gdb"
	local commandline='loglevel=6 driver_selftest=user-pages,virt-memory,virt-stage2,virt-hyp-space,virt-native,virt-core,virt-vgic'
	commandline+=',virt-user-memory,virt-cpu,virt-identity,virt-native-cache,virt-translation,virt-cache-range,virt-nested,virt-nv-at'
	commandline+=',virt-nv-register,virt-nv-at-fault,virt-nv-context,virt-nv-lower,virt-vhe-policy,virt-vhe-fdt,virt-vhe kernel_only_test'
	if [ "$secure" = on ];then commandline='loglevel=6 driver_selftest=virt-nv-fault-guard kernel_only_test';fi
	if [ "$name" = monitor-nv-tcg ];then commandline+=' virt_at_external_abort_test=1';fi
	commandline+=' usb_gadget_functions=adb'
	# The hardware coverage lines checked below are debug messages.
	commandline+=' dyndbg="file *tests/virt/arm64-*.c format NV_ +p;file *arm64-stage2-selftest.c format hardware +p'
	commandline+=';file *arm64-native-cache-selftest.c format execution +p"'
	if [ "$name" != monitor-vhe-tcg ];then commandline+=' virt_test_engine=nvhe';fi
	local machine=(-machine "virt,virtualization=$virtualization,secure=$secure,gic-version=3,its=off,mte=$tagged_memory" -accel "$accel" -cpu "$cpu"
		-smp 4 -m 512M -display none -monitor none -nic none -no-reboot -no-shutdown)
	if ! "$QEMU" "${machine[@]}" -machine "dumpdtb=$dtb" >"$LOGDIR/$name-dtb.log" 2>&1;then
		cat "$LOGDIR/$name-dtb.log"
		return 1
	fi
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$dtb" -pidfile "$pidfile" \
		-kernel "$KERNEL_IMAGE" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$commandline" \
		-serial "file:$log" -qmp "unix:$qmp,server=on,wait=off" \
		-gdb "unix:$debugger,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1 &
	local child=$! startup=$((SECONDS+10))
	qemu_test_register_child "$child"
	while [ ! -s "$pidfile" ];do
		if ! kill -0 "$child" 2>/dev/null||[ "$SECONDS" -ge "$startup" ];then
			cat "$LOGDIR/$name-qemu.log"
			return 1
		fi
		sleep 0.02
	done
	local pid="$(<"$pidfile")" deadline=$((SECONDS+120))
	while kill -0 "$pid" 2>/dev/null;do
		if [ -f "$log" ]&&grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed|self test done: [0-9]+ passed, [1-9][0-9]* failed' "$log";then
			capture_failure "$debugger" "$LOGDIR/$name-failure.gdb.log"
			tail -n 55 "$log"
			return 1
		fi
		if [ -f "$log" ]&&grep -aq 'kernel-only tests finished, powering off' "$log";then break;fi
		if [ "$SECONDS" -ge "$deadline" ];then
			capture_failure "$debugger" "$LOGDIR/$name-failure.gdb.log"
			printf 'FAIL: %s did not complete; logs retained in %s\n' "$name" "$LOGDIR" >&2
			return 1
		fi
		sleep 0.1
	done
	python3 utils/qemu-test-cleanup.py --guest "$pidfile" "$qmp"
	local qemu_result=0
	wait "$child" || qemu_result=$?
	if [ "$qemu_result" != 0 ];then
		printf 'FAIL: %s QEMU exited with %s\n' "$name" "$qemu_result" >&2
		cat "$LOGDIR/$name-qemu.log"
		return 1
	fi
	if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed' "$log";then return 1;fi
	if [ "$secure" = on ];then
		grep -aEq 'ARM64 virtual EL2 fault guard self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'NV_FAULT_BANK_UNAVAILABLE:' "$log"
		printf 'PASS: %s (EL3 permission guard, 4 CPUs)\n' "$name"
		return
	fi
	grep -aEq 'virt memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'Virtual GIC self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM64 CPU model self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'VHE host policy self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'VHE FDT bounds self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'user page pin self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM64 Stage-2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
	if [ "$virtualization" = on ];then
		grep -aEq 'EL2 private space self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'ARM64 native vCPU self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'ARM64 native cache self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'ARM64 cache range operand self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'ARM64 translation write self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'native cache execution CPUs: BSP0 AP[1-9][0-9]*' "$log"
		grep -aEq 'virt core self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'virt user memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'virt identity memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
		if [ "$name" != monitor-vhe-tcg ];then
			grep -aEq 'ARM64 virtual EL2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
		fi
		if [ "$name" = monitor-vhe-tcg ];then
			grep -aEq 'virt VHE self test done: [1-9][0-9]* passed, 0 failed' "$log"
		elif [[ "$cpu" = max* ]];then
			grep -aEq 'ARM64 NV address translation self test done: [1-9][0-9]* passed, 0 failed' "$log"
			grep -aEq 'ARM64 NV register self test done: [1-9][0-9]* passed, 0 failed' "$log"
			grep -aEq 'ARM64 NV context self test done: [1-9][0-9]* passed, 0 failed' "$log"
			grep -aEq 'ARM64 NV lower control self test done: [1-9][0-9]* passed, 0 failed' "$log"
			grep -aEq 'ARM64 NV translation fault self test done: [1-9][0-9]* passed, 0 failed' "$log"
			grep -aq 'NV_AT_EXTERNAL_ABORT_PASS:' "$log"
			grep -aq 'NV_EL2_EXECUTION_PASS:' "$log"
			grep -aq 'NV_FAULT_BANK_PASS: BSP0 AP[1-9]' "$log"
		fi
		grep -aq 'ARM64 Stage-2 hardware checks complete' "$log"
		grep -aq 'ARM64 Stage-2 width 40 hardware checks complete' "$log"
		if [ "$cpu" = neoverse-n1 ];then grep -aq 'ARM64 Stage-2 width 48 hardware checks complete' "$log";fi
		if grep -aq 'Stage-2 hardware probe unavailable' "$log";then return 1;fi
	fi
	printf 'PASS: %s (4 CPUs, %s, virtualization=%s)\n' "$name" "$accel" "$virtualization"
	grep -aE 'virt memory self test done:|ARM64 Stage-2 self test done:|EL2 private space self test done:|ARM64 native vCPU self test done:' "$log"
	grep -aE 'virt core self test done:|SKIP: generic VM lifecycle' "$log"
	grep -aE 'Virtual GIC self test done:' "$log"
	grep -aE 'user page pin self test done:|virt user memory self test done:|SKIP: ordinary VMM RAM' "$log"
}

acceleration="$(bash utils/qemu-accel.sh "$QEMU")"
if [ "$acceleration" = kvm ];then run_case host-kvm kvm host off;fi
run_case monitor-v8-tcg tcg cortex-a53 on
run_case monitor-tcg tcg cortex-a710 on
run_case monitor-mte-tcg tcg cortex-a710 on on
run_case monitor-wide-tcg tcg neoverse-n1 on
run_case monitor-nv-tcg tcg max,sve=off,sme=off on
run_case monitor-nv-secure-tcg tcg max,sve=off,sme=off on off on
run_case monitor-vhe-tcg tcg "${VIRT_TEST_VHE_CPU:-max}" on
if [ "$case_executed" != 1 ];then echo 'Selected CPU profile could not run' >&2;exit 1;fi
