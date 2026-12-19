#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.."&&pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in /*);;*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
QUIET=0
while getopts "qkbj:" opt;do
	case "$opt" in
		q)QUIET=1;;
		k|j):;;
		b)echo "x86 exception backtrace case is not implemented" >&2;exit 2;;
		*)exit 2;;
	esac
done
QEMU="${QEMU:-qemu-system-x86_64}"
UEFI_CODE="${UEFI_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}"
UEFI_VARS="${UEFI_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}"
GUEST_QEMU_CPU="${QEMU_CPU-}"
unset QEMU_CPU QEMU_LD_PREFIX QEMU_SET_ENV QEMU_UNSET_ENV QEMU_STACK_SIZE \
	QEMU_RESERVED_VA QEMU_GDB QEMU_STRACE QEMU_LOG QEMU_LOG_FILENAME \
	QEMU_DFILTER QEMU_GUEST_BASE QEMU_ONE_INSN_PER_TB \
	QEMU_PLUGIN QEMU_MODULE_DIR QEMU_RAND_SEED QEMU_RTSIG_MAP \
	QEMU_UNAME QEMU_TRACE QEMU_ARGV0 QEMU_JITDUMP QEMU_PERFMAP \
	QEMU_TB_SIZE
if [ -z "$GUEST_QEMU_CPU" ];then
	if [ "${QEMU_ACCEL:-kvm}" = kvm ];then
		GUEST_QEMU_CPU=host
	else
		GUEST_QEMU_CPU=max
	fi
fi
mkdir -p "$BUILD_DIR"
LOGDIR="$(mktemp -d "$BUILD_DIR/x86-tests.XXXXXX")"
echo "logs: $LOGDIR"
export TMPDIR="$LOGDIR"
if [ ! -f "$BUILD_DIR/.config" ];then
	env -u QEMU_CPU make -r -C "$TOPDIR" PWD="$TOPDIR" \
		O="$BUILD_DIR" ARCH=x86_64 x86_64_defconfig \
		CC="${CC:-gcc}" CXX="${CXX:-g++}" CCLD="${CCLD:-${CXX:-g++}}" \
		>"$LOGDIR/config.log" 2>&1
fi
if [ "${SKIP_BUILD:-0}" != 1 ];then
	env -u QEMU_CPU make -r -C "$TOPDIR" PWD="$TOPDIR" O="$BUILD_DIR" \
		ARCH=x86_64 LTO="${LTO:-1}" -j"${BUILD_JOBS:-8}" \
		CC="${CC:-gcc}" CXX="${CXX:-g++}" CCLD="${CCLD:-${CXX:-g++}}" \
		TEST_FIXTURES=1 \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" "$BUILD_DIR/utils/x86_64/abi.elf" >"$LOGDIR/build.log" 2>&1||{
		tail -30 "$LOGDIR/build.log";exit 1;
	}
fi
"$BUILD_DIR/utils/x86_64/abi.elf"||{ echo "x86 context switch ABI selftest failed";exit 1; }
echo "x86 context switch ABI selftest passed"
run_case(){
	local name="$1" args="$2" esp="$LOGDIR/esp-$1" log="$LOGDIR/$1.log"
	local cpus="${X86_TEST_CPUS:-4}"
	local status=0
	local limit="${BOOT_TIMEOUT:-1800}"
	case "$name" in tlb-timeout|late-ap)limit=60;;esac
	args="$args usb_gadget_functions=adb"
	local count=0 item
	for item in $args;do
		case "$item" in usb_gadget_functions=*)
			[ "$item" = usb_gadget_functions=adb ]||return 1
			count=$((count+1));;
		esac
	done
	[ "$count" = 1 ]||return 1
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTX64.EFI"
	cp "$BUILD_DIR/test-initramfs.cpio" "$esp/initramfs.cpio"
	printf '%s\n' "$args" >"$esp/cmdline.txt"
	cp "$UEFI_VARS" "$LOGDIR/vars-$name.fd"
	timeout "$limit" "$QEMU" -machine q35 -accel "${QEMU_ACCEL:-kvm}" \
		-cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m 512 -display none -no-reboot \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$LOGDIR/vars-$name.fd" \
		-drive file=fat:rw:"$esp",format=raw -serial "file:$log" \
		-qmp "unix:$LOGDIR/$name.qmp,server=on,wait=off" \
		-gdb "unix:$LOGDIR/$name.gdb,server=on,wait=off" \
		-vga none -device virtio-gpu-pci,disable-legacy=on,xres=1024,yres=768 \
		-device virtio-tablet-pci -device virtio-keyboard-pci \
		-device virtio-rng-pci,disable-legacy=on \
		>"$LOGDIR/$name-qemu.log" 2>&1||status=$?
	local running
	running="$(grep -a 'Command line:' "$log"|head -1|tr -d '\r')"
	count=0
	for item in $running;do
		case "$item" in usb_gadget_functions=*)
			[ "$item" = usb_gadget_functions=adb ]||return 1
			count=$((count+1));;
		esac
	done
	[ "$count" = 1 ]||return 1
	case "$name" in
		tlb-timeout)
			[ "$status" = 124 ]||return 1
			grep -aq 'x86 TLB completion timed out:.*pending APIC mask .*0000000000000002' "$log"||return 1
			if grep -aq 'TLB timeout incorrectly returned' "$log";then return 1;fi
			return 0;;
		late-ap)
			[ "$status" = 124 ]||return 1
			grep -aq 'x86 late AP test: rejected before online publication' "$log"||return 1
			grep -aq 'startup closed, late APs discarded' "$log"||return 1
			if grep -aq 'Booting secondary CPU' "$log";then return 1;fi
			return 0;;
	esac
	[ "$status" = 0 ]||return 1
	grep -aq 'Powering off' "$log"||return 1
	if grep -aqE 'PANIC|x86 exception|FAIL:|[1-9][0-9]* failed' "$log";then
		return 1
	fi
	grep -aq "x86 discovered $cpus CPUs" "$log"||return 1
	[ "$(grep -ac 'Booting kernel on CPU' "$log")" = 1 ]||return 1
	[ "$(grep -ac 'Booting secondary CPU' "$log"||true)" = "$((cpus-1))" ]||return 1
	if [ "$name" = scheduler ];then
		grep -aqE 'scheduler self test done: [1-9][0-9]* passed, 0 failed' "$log"||return 1
		return 0
	fi
	if [ "$name" = audio ];then
		grep -aqE 'audio-alsa self test: [1-9][0-9]* passed, 0 failed' "$log"||return 1
		return 0
	fi
	if [ "$name" = rtc ];then
		if grep -aqE 'INFO: selftest: (starting|finished) x86-rtc([[:space:]]|$)|INFO: selftest: CLOCK_REALTIME matches the CMOS RTC after task init (passed|skipped)|INFO: x86-rtc-test: x86 RTC realtime self test passed' "$log";then
			return 1
		fi
		grep -aqE 'selftest summary: [1-9][0-9]* passed, 0 failed' "$log"||return 1
		return 0
	fi
	if [ "$name" = kernel ];then
		grep -aq 'x86 map scope test: fresh/non-present maps 0 shootdowns; replace/protect/unmap/detach passed' "$log"||return 1
		grep -aq 'x86 firmware selftest: bounds and unaligned table reads passed' "$log"||return 1
		grep -aq 'x86 delayed NMI test: waited for completion' "$log"||return 1
		grep -aq 'x86 missed NMI test: retry completed the invalidation' "$log"||return 1
		grep -aq 'x86 paused sender test: completed targets survived the deadline' "$log"||return 1
		grep -aq 'x86 subtree reuse test: 64 detach/free/reuse rounds with remote walkers passed' "$log"||return 1
		grep -aq 'x86 TLB shootdown stress: 3 readers, 2048 remaps, 0 stale reads; IRQ-off lock wait passed' "$log"||return 1
		grep -aq 'console policy: first value, comma options and 16 fallback combinations passed' "$log"||return 1
		grep -aqE 'memory management self test done: [1-9][0-9]* passed, 0 failed' "$log"||return 1
		grep -aqE 'scheduler self test done: [1-9][0-9]* passed, 0 failed' "$log"||return 1
	elif [ "$name" = desktop ]||[ "$name" = bootlogo-off ];then
		local component
		for component in window-manager 'window-manager mobile' shell 'shell mobile' \
			'shell mobile gestures' settings text-editor calculator assistive log-viewer;do
			grep -aqF "desktop smoke $component once passed" "$log"||return 1
		done
		if [ "$name" = bootlogo-off ];then
			grep -aq 'bootlogo: disabled at early boot' "$log"||return 1
			if grep -aq 'bootlogo: first frame' "$log";then return 1;fi
		fi
	else
		grep -aq 'x86 context selftest: nested trap preserved 720-byte user frame' "$log"||return 1
		grep -aqE 'ktest: [1-9][0-9]* passed, 0 failed' "$log"||return 1
	fi
	[ "$QUIET" = 1 ]||tail -n 10 "$log"
}
passed_cases=0
for test_case in ${X86_TEST_CASES:-kernel user desktop bootlogo-off tlb-timeout late-ap};do
	begin=$SECONDS
	case "$test_case" in
		kernel)run_case kernel "loglevel=6 bootlogo=1 console=ttyS0,115200 console=ttyS1,9600 x86_platform_selftest driver_selftest=tty-console-policy mm_selftest sched_selftest kernel_only_test";;
		user)run_case user "loglevel=6 bootlogo=1 console=ttyS0,115200 x86_context_selftest poweroff_after_test ${X86_KTEST_ONLY:+ktest_only=$X86_KTEST_ONLY}";;
		desktop)run_case desktop "loglevel=6 bootlogo=0 console=ttyS0,115200 desktop_smoke_test";;
		bootlogo-off)run_case bootlogo-off "loglevel=6 bootlogo=0 console=ttyS0,115200 desktop_smoke_test";;
		tlb-timeout)run_case tlb-timeout "loglevel=6 panic=0 console=ttyS0 x86_tlb_timeout_test mm_selftest kernel_only_test";;
		late-ap)run_case late-ap "loglevel=6 panic=0 console=ttyS0 x86_smp_late_test kernel_only_test";;
		scheduler)run_case scheduler "loglevel=6 bootlogo=0 console=ttyS0 sched_selftest kernel_only_test";;
		audio)run_case audio "loglevel=6 console=ttyS0 driver_selftest=audio-alsa kernel_only_test";;
		rtc)run_case rtc "loglevel=6 console=ttyS0 driver_selftest=x86-rtc kernel_only_test";;
		*)echo "unknown x86 case: $test_case" >&2;exit 2;;
	esac
	passed_cases=$((passed_cases+1))
	echo "x86 profile $test_case passed in $((SECONDS-begin)) seconds"
done
echo "PASS: $passed_cases x86 profiles, 0 failures"
