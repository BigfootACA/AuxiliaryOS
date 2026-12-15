#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Actual ARM64 CPU_OFF/CPU_ON, MMU-off continuation and relocation regression.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
HEAD="$(git rev-parse HEAD)"
TREE="$(git rev-parse "HEAD^{tree}")"
printf 'HEAD=%s TREE=%s\n' "$HEAD" "$TREE"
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
fault_timeout=30
if [ "$QEMU_ACCEL" = tcg ];then fault_timeout=240;fi
fault_timeout="${KEXEC_FAULT_TIMEOUT:-$fault_timeout}"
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
KEXEC_MEMORY="${KEXEC_MEMORY:-512M}"
case "$KEXEC_MEMORY" in
	[0-9]*M|[0-9]*G);;
	*)echo 'KEXEC_MEMORY must be a QEMU memory size in MiB or GiB' >&2;exit 2;;
esac
KEXEC_RUNTIME_FAULT="${KEXEC_RUNTIME_FAULT:-}"
KEXEC_ONE_CASE="${KEXEC_ONE_CASE:-0}"
case "$KEXEC_RUNTIME_FAULT" in
	''|before|after|recursive|reset|thunk);;
	*)echo 'KEXEC_RUNTIME_FAULT must be before, after, recursive, reset or thunk' >&2;exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/kexec-physical.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'Physical kexec logs: %s\n' "$LOGDIR"
GDB_SOCKET="$BUILD_DIR/.kexec-physical-gdb.sock"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	if ! env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO="${LTO:-0}" -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/build.log" 2>&1;then
		tail -n 40 "$LOGDIR/build.log"
		exit 1
	fi
fi
capture_failure(){
	local directory="$1"
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
		-ex "target remote $GDB_SOCKET" -ex 'info threads' -ex 'thread apply all info registers' \
		-ex 'thread apply all bt' -ex 'p/x last_crash' -ex detach >"$directory/failure.gdb.log" 2>&1 || true
}

capture_fault(){
	local directory="$1" mode="$2" state vectors probe_start probe_end dump page pc esr elr far current x15 magic count poll_deadline
	state="$(sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=\(0x[0-9a-fA-F]*\) vectors=.*/\1/p' "$directory/serial.log" | tail -1)"
	vectors="$(sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=0x[0-9a-fA-F]* vectors=\(0x[0-9a-fA-F]*\).*/\1/p' "$directory/serial.log" | tail -1)"
	probe_start="$(sed -n 's/.*KEXEC_RUNTIME_FAULT .* probe=\(0x[0-9a-fA-F]*\)-.*/\1/p' "$directory/serial.log" | tail -1)"
	probe_end="$(sed -n 's/.*KEXEC_RUNTIME_FAULT .* probe=0x[0-9a-fA-F]*-\(0x[0-9a-fA-F]*\).*/\1/p' "$directory/serial.log" | tail -1)"
	if [ -z "$state" ]||[ -z "$vectors" ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s missing state/vector checkpoint\n' "$mode"
		return 1
	fi
	if [ -z "$probe_start" ]||[ -z "$probe_end" ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s missing deliberate fault range\n' "$mode"
		return 1
	fi
	dump="$directory/fault.gdb.log"
	poll_deadline=$((SECONDS+fault_timeout))
	while :;do
		timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
			-ex 'set pagination off' -ex "target remote $GDB_SOCKET" \
			-ex "monitor xp /2gx $state" -ex "monitor xp /1gx $((state+32))" \
			-ex "monitor xp /1gx $((state+40))" -ex "monitor xp /1gx $((state+48))" \
			-ex "monitor xp /1gx $((state+24))" -ex "monitor xp /1gx $((state+272))" \
			-ex "monitor xp /2gx $((state+400))" \
			-ex 'info registers pc' -ex 'info registers elr_el1' -ex detach >"$dump" 2>&1 || true
		if [ "$mode" = recursive ];then
			magic="$(awk -v a="$(printf '%016x' "$state")" '$1 ~ a":" {print $2}' "$dump" | tail -1)"
			count="$(awk -v a="$(printf '%016x' "$state")" '$1 ~ a":" {print $3}' "$dump" | tail -1)"
			magic="${magic//$'\r'/}"
			count="${count//$'\r'/}"
			page=$((vectors&~0xfff))
			pc="$(awk '/^pc[[:space:]]/ {print $2}' "$dump" | tail -1)"
			pc="${pc//$'\r'/}"
			if [ "${magic:-}" = 0x0000000000000000 ]&&[ "${count:-}" = 0x0000000000000001 ]&&
				[ -n "$pc" ]&&[ $((pc)) -ge "$page" ]&&[ $((pc)) -lt $((page+0x1000)) ];then
				break
			fi
		elif grep -aEq '0x544c465452585541[[:space:]]+0x0000000000000001' "$dump";then
			break
		fi
		if [ "$SECONDS" -ge "$poll_deadline" ];then
			if [ "$mode" = recursive ];then
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=recursive expected magic=0 count=1 in vector page (magic=%s count=%s)\n' \
					"${magic:-missing}" "${count:-missing}"
			else
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s missing recorded magic/count\n' "$mode"
			fi
			return 1
		fi
		sleep 0.2
	done
	if [ "$mode" != recursive ]&& ! grep -aEq '0x544c465452585541[[:space:]]+0x0000000000000001' "$dump";then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s missing recorded magic/count\n' "$mode"
		return 1
	fi
	if [ "$mode" != recursive ];then
		esr="$(awk -v a="$(printf '%016x' "$((state+32))")" '$1 ~ a":" {print $2}' "$dump" | tail -1)"
		elr="$(awk -v a="$(printf '%016x' "$((state+40))")" '$1 ~ a":" {print $2}' "$dump" | tail -1)"
		far="$(awk -v a="$(printf '%016x' "$((state+48))")" '$1 ~ a":" {print $2}' "$dump" | tail -1)"
		esr="${esr//$'\r'/}"
		elr="${elr//$'\r'/}"
		far="${far//$'\r'/}"
		current="$(awk -v a="$(printf '%016x' "$((state+24))")" '$1 ~ a":" {print $2}' "$dump" | tr -d '\r')"
		x15="$(awk -v a="$(printf '%016x' "$((state+272))")" '$1 ~ a":" {print $2}' "$dump" | tr -d '\r')"
		local expected_el=4
		if [ "$KEXEC_TARGET_LEVEL" = el2 ];then expected_el=8;fi
		if [ -z "$esr" ]||[ -z "$elr" ]||[ -z "$far" ]||[ -z "$current" ]||
			[ $((current)) -ne "$expected_el" ]||[ "${x15:-}" != 0x0000000000001515 ]||
			[ $(( (esr >> 26) & 63 )) -ne 37 ]||
			[ $((elr)) -lt $((probe_start)) ]||[ $((elr)) -ge $((probe_end)) ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s wrong ESR/FAR/ELR (esr=%s far=%s elr=%s range=%s-%s)\n' \
				"$mode" "$esr" "$far" "$elr" "$probe_start" "$probe_end"
			return 1
		fi
	fi
	if [ "$mode" = thunk ];then
		if [ $((far)) -ne $((vectors)) ]||[ $((esr&0x7c)) -ne $((0x4c)) ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=thunk expected a write permission fault (far=%s esr=%s vectors=%s)\n' "$far" "$esr" "$vectors"
			return 1
		fi
	elif [ "$mode" != recursive ]&&[ "$far" != 0xbeefdeadbeefdead ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s wrong FAR %s\n' "$mode" "$far"
		return 1
	fi
	if [ "$mode" = recursive ];then
		magic="$(awk -v a="$(printf '%016x' "$state")" '$1 ~ a":" {print $2}' "$dump" | tail -1)"
		count="$(awk -v a="$(printf '%016x' "$state")" '$1 ~ a":" {print $3}' "$dump" | tail -1)"
		magic="${magic//$'\r'/}"
		count="${count//$'\r'/}"
		if [ "$magic" != 0x0000000000000000 ]||[ "$count" != 0x0000000000000001 ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=recursive expected magic=0 count=1 (magic=%s count=%s)\n' \
				"$magic" "$count"
			return 1
		fi
		page=$((vectors&~0xfff))
		pc="$(awk '/^pc[[:space:]]/ {print $2}' "$dump" | tail -1)"
		pc="${pc//$'\r'/}"
		if [ -z "$pc" ]||[ $((pc)) -lt "$page" ]||[ $((pc)) -ge $((page+0x1000)) ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=recursive vector page not parked\n'
			return 1
		fi
	fi
	if [ "$mode" = recursive ];then
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=recursive vectors=%s state=%s count=1 magic=0 parked=1\n' "$vectors" "$state"
	elif [ "$mode" = thunk ];then
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=thunk vectors=%s state=%s vectors_write=1\n' "$vectors" "$state"
	elif [ "$mode" = reset ];then
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=reset vectors=%s state=%s recorded=1 psci=0x84000009\n' "$vectors" "$state"
	else
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=%s vectors=%s state=%s recorded=1\n' "$mode" "$vectors" "$state"
	fi
}

print_case_evidence(){
	local name="$1" serial="$2" errors
	errors="$(grep -acE 'WARN|ERROR' "$serial" 2>/dev/null || true)"
	errors="${errors:-0}"
	printf 'CASE=%s HEAD=%s TREE=%s WARN_ERROR=%s\n' "$name" "$HEAD" "$TREE" "$errors"
	grep -aE 'WARN|ERROR' "$serial" 2>/dev/null || printf 'WARN|ERROR: none\n'
}

if [ -n "$KEXEC_RUNTIME_FAULT" ];then
	cpus_list='1'
	mode_list='forward'
	attribute_list='original'
else
	cpus_list='1 4'
	mode_list='forward overlap'
	attribute_list='original normalized'
fi
for cpus in $cpus_list;do
machine=(-machine "virt,virtualization=$virtualization,gic-version=$GIC_VERSION"
	-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp "$cpus" -m "$KEXEC_MEMORY"
	-nic none -display none)
if [ "$KEXEC_RUNTIME_FAULT" != reset ];then machine+=(-no-reboot);fi
machine+=(-device virtio-rng-pci -device virtio-keyboard-pci -device virtio-gpu-pci,xres=320,yres=240)
for mode in $mode_list;do
for attributes in $attribute_list;do
	case_dir="$LOGDIR/smp$cpus-$mode-$attributes"
	mkdir -p "$case_dir"
	rm -f "$GDB_SOCKET"
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" >"$case_dir/dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" 2>"$case_dir/dtc.log"
	debugger=(-gdb "unix:$GDB_SOCKET,server=on,wait=off")
	if [ "${QEMU_WAIT_GDB:-0}" = 1 ];then debugger+=(-S);fi
	commandline='loglevel=6 driver_selftest=kexec-physical kexec_physical_test kernel_only_test usb_gadget_functions=adb'
	monitor=(-monitor none)
	if [ -n "$KEXEC_RUNTIME_FAULT" ];then commandline+=" kexec_runtime_fault=$KEXEC_RUNTIME_FAULT";fi
	if [ "$KEXEC_TARGET_LEVEL" = el2 ];then commandline+=' kexec_physical_el2 virt_test_engine=nvhe';fi
	if [ "$KEXEC_TARGET_LEVEL" = el1 ]&&[ "$virtualization" = on ];then commandline+=' kexec_physical_smc';fi
	if [ "$mode" = overlap ];then commandline+=' kexec_physical_overlap';fi
	if [ "$attributes" = normalized ];then commandline+=' kexec_runtime_map_normalized';fi
	qemu_test_register_guest "$case_dir/qemu.pid" "$case_dir/qmp.sock"
	"$QEMU" "${machine[@]}" "${monitor[@]}" "${debugger[@]}" -daemonize -pidfile "$case_dir/qemu.pid" \
		-qmp "unix:$case_dir/qmp.sock,server=on,wait=off" \
		-dtb "$case_dir/dtb.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$commandline" -serial "file:$case_dir/serial.log" >"$case_dir/qemu.log" 2>&1
	vm_pid="$(<"$case_dir/qemu.pid")"
	if [ -n "$KEXEC_RUNTIME_FAULT" ];then deadline=$((SECONDS+fault_timeout));else deadline=$((SECONDS+90));fi
	if [ -n "$KEXEC_RUNTIME_FAULT" ];then
		while kill -0 "$vm_pid" 2>/dev/null&& ! grep -aq 'KEXEC_RUNTIME_FAULT mode=' "$case_dir/serial.log";do
			if [ "$SECONDS" -ge "$deadline" ];then
				printf 'INCOMPLETE: Runtime fault mode did not reach continuation\n'
				exit 2
			fi
			sleep 0.1
		done
		if [ "$KEXEC_RUNTIME_FAULT" = reset ];then
			state="$(sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=\(0x[0-9a-fA-F]*\) vectors=.*/\1/p' "$case_dir/serial.log" | head -1)"
			vectors="$(sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=0x[0-9a-fA-F]* vectors=\(0x[0-9a-fA-F]*\).*/\1/p' "$case_dir/serial.log" | head -1)"
			if [ -z "$state" ]||[ -z "$vectors" ];then
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=reset missing state/vector checkpoint\n'
				exit 1
			fi
			if ! grep -aEq 'KEXEC_RUNTIME_PSCI_EXPECTED: x0=0x84000009 x1=0' "$case_dir/serial.log";then
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=reset wrong PSCI call arguments\n'
				exit 1
			fi
			while kill -0 "$vm_pid" 2>/dev/null&&
				[ "$(grep -ac 'boot-serial: initialized' "$case_dir/serial.log")" -lt 2 ];do
				if [ "$SECONDS" -ge "$deadline" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=reset PSCI conduit did not reset the guest\n'
					exit 1
				fi
				sleep 0.1
			done
			if [ "$(grep -ac 'boot-serial: initialized' "$case_dir/serial.log")" -lt 2 ];then
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=reset PSCI conduit did not reset the guest\n'
				exit 1
			fi
			printf 'KEXEC_RUNTIME_FAULT_PASS: mode=reset vectors=%s state=%s rebooted=1 psci=0x84000009\n' "$vectors" "$state"
			kill "$vm_pid" 2>/dev/null || true
			wait "$vm_pid" 2>/dev/null || true
			print_case_evidence "kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}-reset" "$case_dir/serial.log"
			continue
		fi
		capture_fault "$case_dir" "$KEXEC_RUNTIME_FAULT"
		kill "$vm_pid" 2>/dev/null || true
		wait "$vm_pid" 2>/dev/null || true
		print_case_evidence "kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}-${KEXEC_RUNTIME_FAULT}" "$case_dir/serial.log"
		continue
	fi
	while ! grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log";do
		if grep -aEq 'FAIL|PANIC|Unexpected kernel behavior|Alloc mmu table failed' "$case_dir/serial.log";then
			capture_failure "$case_dir"
			tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
			printf 'FAIL: logs retained in %s; test processes will be cleaned up\n' "$case_dir"
			exit 1
		fi
		if [ "$SECONDS" -ge "$deadline" ];then
			kill "$vm_pid" 2>/dev/null || true
			wait "$vm_pid" 2>/dev/null || true
			if grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log";then break;fi
			capture_failure "$case_dir"
			printf 'INCOMPLETE: observation ended; logs retained in %s; test processes will be cleaned up\n' "$case_dir"
			exit 2
		fi
		if ! kill -0 "$vm_pid" 2>/dev/null;then break;fi
		sleep 0.1
	done
	if grep -aEq 'FAIL|PANIC|Unexpected kernel behavior|Alloc mmu table failed' "$case_dir/serial.log";then
		capture_failure "$case_dir"
		tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
		exit 1
	fi
	grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log"
	grep -aFq "KEXEC_ARM64_PHYSICAL_PASS: ${KEXEC_TARGET_LEVEL^^} " "$case_dir/serial.log"
	if [ "$KEXEC_TARGET_LEVEL" = el2 ];then
		grep -aq 'independent EL1/EL2 bank snapshots verified' "$case_dir/serial.log"
	fi
	grep -aq "confirmed $((cpus-1)) secondary CPUs OFF through firmware" "$case_dir/serial.log"
	grep -aq 'CPU_OFF/CPU_ON verified' "$case_dir/serial.log"
	grep -aq 'retained RS verified' "$case_dir/serial.log"
	grep -aq 'RX code and independent virtual mappings verified' "$case_dir/serial.log"
	grep -aq 'notification/cached Runtime entries verified' "$case_dir/serial.log"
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
	if kill -0 "$vm_pid" 2>/dev/null;then
		kill "$vm_pid" 2>/dev/null || true
		wait "$vm_pid" 2>/dev/null || true
	fi
	print_case_evidence "kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}-${mode}-${attributes}" "$case_dir/serial.log"
	printf 'PASS: %s physical %s continuation, %s vCPUs, %s relocation, %s runtime attributes\n' "$QEMU_ACCEL" "$KEXEC_TARGET_LEVEL" "$cpus" "$mode" "$attributes"
	grep -aE 'kexec core self test done:|KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log"
	if [ "$KEXEC_ONE_CASE" = 1 ];then exit 0;fi
done
done
done
