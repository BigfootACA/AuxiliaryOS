#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Real EFI images through the independent virt engine and common services.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-$BUILD_DIR/qemu-at-build/qemu-system-aarch64}"
if ! command -v "$QEMU" >/dev/null;then echo "QEMU not found: $QEMU" >&2;exit 2;fi
KERNEL_IMAGE="${KERNEL_IMAGE:-$BUILD_DIR/kernel.kern}"
KERNEL_ELF="${KERNEL_ELF:-$BUILD_DIR/kernel.elf}"
BASE_INITRAMFS="${BASE_INITRAMFS:-$BUILD_DIR/test-initramfs.cpio}"
EFI_EL1_SUITE="${EFI_EL1_SUITE:-core}"
case "$EFI_EL1_SUITE" in
	core)selector=efi-el1,efi-identity,efi-translation-lease;summary='EFI EL1 self test done:';memory=256M;default_timeout=180;;
	large)selector=efi-el1-large;summary='EFI EL1 large memory self test done:';memory=4G;default_timeout=600;;
	nv)selector=arm64-stage1-nv,efi-nv,efi-translation-lease;summary='EFI native EL2 self test done:';memory=256M;default_timeout=180;;
	bridge)selector=efi-service-bridge;summary='EFI service bridge self test done:';memory=512M;default_timeout=300;;
	*)echo 'EFI_EL1_SUITE must be core, large, nv or bridge' >&2;exit 2;;
esac
EFI_EL1_CASE="${EFI_EL1_CASE:-}"
case "$EFI_EL1_SUITE:$EFI_EL1_CASE" in
	core:|core:armv8-smp1|core:armv8-smp4|core:armv9-smp4|core:vhe-smp1|core:vhe-smp4|large:|large:armv9-large|nv:|nv:native-nv-smp1|nv:native-nv-smp4);;
	bridge:|bridge:bridge-nvhe-smp1|bridge:bridge-nvhe-smp4|bridge:bridge-vhe-smp1|bridge:bridge-vhe-smp4);;
	*)echo 'EFI_EL1_CASE must name a profile in EFI_EL1_SUITE' >&2;exit 2;;
esac
if [ "$EFI_EL1_SUITE" = bridge ];then O="$BUILD_DIR" python3 utils/test-efi-engine-policy.py;fi
EFI_EL1_VIRTUALIZATION="${EFI_EL1_VIRTUALIZATION:-on}"
case "$EFI_EL1_VIRTUALIZATION" in
	on|off);;
	*)echo 'EFI_EL1_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
EFI_EL1_TIMEOUT="${EFI_EL1_TIMEOUT:-$default_timeout}"
case "$EFI_EL1_TIMEOUT" in
	''|*[!0-9]*)echo 'EFI_EL1_TIMEOUT must be a positive integer' >&2;exit 2;;
esac
if [ "$EFI_EL1_TIMEOUT" -le 0 ];then echo 'EFI_EL1_TIMEOUT must be a positive integer' >&2;exit 2;fi
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-el1.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'EFI EL1 logs: %s\n' "$LOGDIR"
fixtures=(el1-bridge el1-spin el1-readonly-fault el1-foreign-fault el1-vector-fault el1-large-memory probe runtime callback)
if [ "$EFI_EL1_SUITE" = nv ];then fixtures+=(nv-fault nv-spin nv-readonly nv-vector nv-foreign el2-context);fi
if [ "$EFI_EL1_SUITE" = bridge ];then
	fixtures+=(protocol device-path-probe hash2-probe metronome-probe error)
fi
if [ "${PREBUILT:-0}" != 1 ];then
	mkdir -p "$BUILD_DIR/compiler-tmp"
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:8])))')"
	targets=("$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio")
	for fixture in "${fixtures[@]}";do targets+=("$BUILD_DIR/utils/efi-fixtures/$fixture.efi");done
	env -u QEMU_CPU taskset -c "$build_cpu_set" \
		env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j8 "${targets[@]}" >"$LOGDIR/build.log" 2>&1
fi
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet <"$BASE_INITRAMFS")
for fixture in "${fixtures[@]}";do
	cp "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" "$LOGDIR/root/efi/"
	chmod 755 "$LOGDIR/root/efi/$fixture.efi"
done
if [ "$EFI_EL1_SUITE" != bridge ];then
	cp "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi" "$LOGDIR/root/efi/"
	chmod 755 "$LOGDIR/root/efi/HelloWorld.efi"
fi
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")

run_case(){
	local name="$1" cpu="$2" cpus="$3"
	if [ -n "$EFI_EL1_CASE" ]&&[ "$EFI_EL1_CASE" != "$name" ];then return;fi
	local commandline="loglevel=6 driver_selftest=$selector kernel_only_test usb_gadget_functions=adb"
	if [ "$EFI_EL1_SUITE" = nv ];then commandline+=' virt_test_engine=nvhe';fi
	if [ "$EFI_EL1_SUITE" = bridge ];then
		commandline+=' efi_trace=1'
		if [[ "$name" == bridge-nvhe-* ]];then commandline+=' virt_test_engine=nvhe';fi
	fi
	local serial="$LOGDIR/$name.log" pidfile="$LOGDIR/$name.pid" qmp="$LOGDIR/$name.qmp" debugger="$LOGDIR/$name.gdb"
	local machine=(-machine "virt,virtualization=$EFI_EL1_VIRTUALIZATION,gic-version=3,its=off" -accel tcg -cpu "$cpu" -smp "$cpus" -m "$memory"
		-display none -monitor none -nic none -no-reboot -no-shutdown)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/$name.dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$LOGDIR/$name.dtb" "$LOGDIR/$name.dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/$name.dtb" -kernel "$KERNEL_IMAGE" -initrd "$LOGDIR/initramfs.cpio" \
		-append "$commandline" -serial "file:$serial" -pidfile "$pidfile" \
		-qmp "unix:$qmp,server=on,wait=off" -gdb "unix:$debugger,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1 &
	local child=$! deadline=$((SECONDS+EFI_EL1_TIMEOUT))
	qemu_test_register_child "$child"
	while kill -0 "$child" 2>/dev/null;do
		if [ -f "$serial" ];then
			if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed' "$serial";then break;fi
			if grep -aq 'kernel-only tests finished, powering off' "$serial";then break;fi
		fi
		if [ "$SECONDS" -ge "$deadline" ];then break;fi
		sleep 0.1
	done
	if ! grep -aEq "$summary [1-9][0-9]* passed, 0 failed" "$serial";then
		timeout -s KILL 10s gdb -batch -nx -q "$KERNEL_ELF" -ex 'set pagination off' \
			-ex "target remote $debugger" -ex 'info threads' -ex 'thread apply all bt' \
			-ex 'p/x last_crash' -ex detach >"$LOGDIR/$name-failure.gdb.log" 2>&1 || true
		tail -n 60 "$serial"
		return 1
	fi
	python3 utils/qemu-test-cleanup.py --guest "$pidfile" "$qmp"
	wait "$child"
	if [ "$EFI_EL1_SUITE" = core ];then
		grep -aq 'EFI_EL1_BRIDGE_PASS' "$serial"
		grep -aq 'EFI_EL1_SPIN_READY' "$serial"
		grep -aEq 'EFI identity table self test done: [1-9][0-9]* passed, 0 failed' "$serial"
		grep -aEq 'EFI translation lease self test done: [1-9][0-9]* passed, 0 failed' \
			"$serial"
	elif [ "$EFI_EL1_SUITE" = large ];then grep -aq 'EFI_EL1_LARGE_MEMORY_PASS' "$serial"
	elif [ "$EFI_EL1_SUITE" = bridge ];then
		grep -aq 'EFI_BRIDGE_MATRIX_PASS: el0 images=8' "$serial"
		grep -aq 'EFI_BRIDGE_MATRIX_PASS: el1 images=8' "$serial"
		local engine=1
		if [[ "$name" == bridge-vhe-* ]];then
			engine=2
			grep -aq 'VHE host uses EL2 with E2H/TGE' "$serial"
		fi
		for fixture in probe runtime callback protocol device-path-probe hash2-probe metronome-probe error;do
			grep -aEq "EFI_BRIDGE_ORIGIN: /efi/$fixture.efi el0 engine=[0-9]+ mode=0 ec=0x15" "$serial"
			grep -aEq "EFI_BRIDGE_ORIGIN: /efi/$fixture.efi el1 engine=$engine mode=0x[45] ec=0x16" "$serial"
		done
	else
		grep -aEq 'ARM64 Stage1 NV registers self test done: [1-9][0-9]* passed, 0 failed' "$serial"
		grep -aq 'EFI_NV_FAULT_BANK_PASS:' "$serial"
		grep -aq 'EFI_EL2_BANKS_PASS:' "$serial"
		grep -aq 'EFI_HVC_CALLBACKS_PASS:' "$serial"
		grep -aq 'EFI_HVC_BOOT_EXIT_CONTEXT_PASS:' "$serial"
		grep -aEq 'EFI translation lease self test done: [1-9][0-9]* passed, 0 failed' \
			"$serial"
	fi
	grep -aq 'kernel-only tests finished, powering off' "$serial"
	if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Alloc mmu table failed' "$serial";then return 1;fi
	printf 'PASS: actual EFI EL1 %s suite (%s, %s CPUs)\n' "$EFI_EL1_SUITE" "$cpu" "$cpus"
	grep -aE "$summary" "$serial"
	if [ "$EFI_EL1_SUITE" = large ];then grep -a 'EFI_EL1_LARGE_MEMORY_TIME:' "$serial";fi
}

run_skip_case(){
	local name="$1" initrd="$2" serial="$LOGDIR/$1.log" pidfile="$LOGDIR/$1.pid" qmp="$LOGDIR/$1.qmp"
	local machine=(-machine virt,virtualization=off,gic-version=3,its=off -accel tcg -cpu cortex-a53 -smp 1 -m 256M
		-display none -monitor none -nic none -no-reboot -no-shutdown)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/$name.dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$LOGDIR/$name.dtb" "$LOGDIR/$name.dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/$name.dtb" -kernel "$KERNEL_IMAGE" -initrd "$initrd" \
		-append 'loglevel=6 driver_selftest=efi-el1-large kernel_only_test usb_gadget_functions=adb' -serial "file:$serial" -pidfile "$pidfile" \
		-qmp "unix:$qmp,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1 &
	local child=$! deadline=$((SECONDS+60))
	qemu_test_register_child "$child"
	while kill -0 "$child" 2>/dev/null;do
		if grep -aEq 'FAIL:|PANIC|kernel-only tests finished, powering off' "$serial" 2>/dev/null;then break;fi
		if [ "$SECONDS" -ge "$deadline" ];then break;fi
		sleep .1
	done
	if ! grep -aq 'actual large EFI EL1 memory activation skipped:' "$serial";then
		tail -n 40 "$serial"
		return 1
	fi
	grep -aq 'kernel-only tests finished, powering off' "$serial"
	if grep -aEq 'FAIL:|PANIC|Unexpected kernel behavior' "$serial";then return 1;fi
	python3 utils/qemu-test-cleanup.py --guest "$pidfile" "$qmp"
	wait "$child"
	printf 'PASS: large EL1 selector skips %s without a false failure\n' "$name"
}

if [ "$EFI_EL1_SUITE" = bridge ];then
	run_case bridge-nvhe-smp1 max,sve=off,sme=off 1
	run_case bridge-nvhe-smp4 max,sve=off,sme=off 4
	run_case bridge-vhe-smp1 max,sve=off,sme=off 1
	run_case bridge-vhe-smp4 max,sve=off,sme=off 4
	exit
fi
if [ "$EFI_EL1_SUITE" = nv ];then
	run_case native-nv-smp1 max,sve=off,sme=off 1
	run_case native-nv-smp4 max,sve=off,sme=off 4
	exit
fi
if [ "$EFI_EL1_SUITE" = large ];then
	run_case armv9-large cortex-a710 4
	(cd "$LOGDIR/root" && find . ! -path './efi/el1-large-memory.efi' -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/missing.cpio")
	run_skip_case missing-fixture "$LOGDIR/missing.cpio"
	run_skip_case unavailable-el2 "$LOGDIR/initramfs.cpio"
	exit
fi
run_case armv8-smp1 cortex-a53 1
run_case armv8-smp4 cortex-a53 4
run_case armv9-smp4 cortex-a710 4
run_case vhe-smp1 max 1
run_case vhe-smp4 max 4
