#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
QEMU="${QEMU:-$BUILD_DIR/qemu-at-build/qemu-system-aarch64}"
if ! command -v "$QEMU" >/dev/null;then echo "QEMU not found: $QEMU (set QEMU=)" >&2;exit 2;fi
GIC_VERSION="${GIC_VERSION:-3}"
case "$GIC_VERSION" in
	2|3);;
	*)echo 'GIC_VERSION must be2 or3' >&2;exit 2;;
esac
LOGDIR="$(mktemp -d "$BUILD_DIR/kvm-tests.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'KVM UAPI logs: %s\n' "$LOGDIR"
mkdir -p "$BUILD_DIR/compiler-tmp"
export TMPDIR="$BUILD_DIR/compiler-tmp"
if [ "${PREBUILT:-0}" != 1 ];then
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:8])))')"
	taskset -c "$build_cpu_set" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j8 \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" \
		"$BUILD_DIR/utils/kvm-abi-linux" "$BUILD_DIR/utils/kvm-abi-repo" >"$LOGDIR/build.log" 2>&1 || {
		tail -n 45 "$LOGDIR/build.log"
		exit 1
	}
fi
"$BUILD_DIR/utils/kvm-abi-linux" >"$LOGDIR/linux-abi.txt"
"$BUILD_DIR/utils/kvm-abi-repo" >"$LOGDIR/repo-abi.txt"
diff -u "$LOGDIR/linux-abi.txt" "$LOGDIR/repo-abi.txt"
printf '%s\n' 'PASS: installed Linux and repository KVM ABI layouts/numbers agree'
mkdir -p "$LOGDIR/initramfs"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
cp "$BUILD_DIR/user/ktests.stripped.elf" "$LOGDIR/initramfs/kvm-test"
ln -sfn kvm-test "$LOGDIR/initramfs/init"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")

run_case(){
	local name="$1" accel="$2" cpu="$3" virtualization="$4" tagged="${5:-off}"
	local dtb="$LOGDIR/$name.dtb" log="$LOGDIR/$name.log" pidfile="$LOGDIR/$name.pid"
	local qmp="$LOGDIR/$name.qmp" debugger="$LOGDIR/$name.gdb"
	local machine=(-machine "virt,virtualization=$virtualization,gic-version=$GIC_VERSION,its=off,mte=$tagged" -accel "$accel" -cpu "$cpu"
		-smp 4 -m 512M -display none -monitor none -nic none -no-reboot -no-shutdown)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
		-append 'loglevel=6 rdinit=/kvm-test poweroff_after_test' -serial "file:$log" -pidfile "$pidfile" \
		-qmp "unix:$qmp,server=on,wait=off" -gdb "unix:$debugger,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1 &
	local child=$! deadline=$((SECONDS+60))
	qemu_test_register_child "$child"
	while kill -0 "$child" 2>/dev/null;do
		if [ -f "$log" ]&&grep -aEq 'FAIL:|PANIC|Unexpected kernel behavior|Alloc mmu table failed' "$log";then break;fi
		if [ -f "$log" ]&&grep -aq 'tests finished, powering off' "$log";then break;fi
		if [ "$SECONDS" -ge "$deadline" ];then break;fi
		sleep 0.1
	done
	if ! grep -aq 'tests finished, powering off' "$log"||grep -aEq 'FAIL:|PANIC|Unexpected kernel behavior' "$log";then
		timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
			-ex 'set pagination off' -ex "target remote $debugger" -ex 'info threads' -ex 'thread apply all bt' \
			-ex 'p/x last_crash' >"$LOGDIR/$name-failure.gdb.log" 2>&1 || true
		tail -n 70 "$log"
		return 1
	fi
	python3 utils/qemu-test-cleanup.py --guest "$pidfile" "$qmp"
	wait "$child"
	grep -aEq 'KVM_UAPI_TEST_DONE: [1-9][0-9]* passed, 0 failed' "$log"
	if [ "$virtualization" = on ];then
		grep -aEq 'KVM_EXECUTION_PASS: [1-9][0-9]* passed, 0 failed' "$log"
		if grep -aq 'KVM_EXECUTION_SKIP' "$log";then return 1;fi
	else grep -aq 'KVM_UAPI_BASIC_PASS:' "$log";fi
	printf 'PASS: %s (%s, 4 CPUs)\n' "$name" "$accel"
	grep -aE 'KVM_UAPI_BASIC_PASS:|KVM_EXECUTION_PASS:|KVM_UAPI_TEST_DONE:' "$log"
}

acceleration="$(bash utils/qemu-accel.sh "$QEMU")"
if [ "$acceleration" = kvm ];then run_case host-kvm kvm host off;fi
run_case armv8-tcg tcg cortex-a53 on
run_case sve-tcg tcg cortex-a710 on
run_case mte-tcg tcg cortex-a710 on on
run_case wide-tcg tcg neoverse-n1 on
