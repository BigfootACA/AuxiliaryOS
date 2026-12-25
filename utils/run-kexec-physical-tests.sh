#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Actual ARM64 CPU_OFF/CPU_ON, MMU-off continuation and relocation regression.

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
	off)
		if [ "$KEXEC_TARGET_LEVEL" = el2 ];then
			echo 'EL2 requires virtualization=on' >&2
			exit 2
		fi;;
	*)echo 'QEMU_VIRTUALIZATION must be on or off' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-$default_accel}"
case "$QEMU_ACCEL" in
	kvm|tcg);;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
QEMU_CPU="${QEMU_CPU:-host}"
if [ "$QEMU_ACCEL" = tcg ]&&[ "$QEMU_CPU" = host ];then
	QEMU_CPU=cortex-a53
fi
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
	''|before|after|recursive|reset|thunk|nested|mismatch|badreset|overlap);;
	*)
		echo 'KEXEC_RUNTIME_FAULT must be before, after, recursive,' \
			'reset, thunk, nested, mismatch, badreset or overlap' >&2
		exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/kexec-physical.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'Physical kexec logs: %s\n' "$LOGDIR"
GDB_SOCKET="$BUILD_DIR/.kexec-physical-gdb.sock"
QMP_SOCKET="$BUILD_DIR/.kexec-qmp.sock"
EVENT_WAIT="$TOPDIR/utils/qemu-event-wait.py"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	if ! env -u QEMU_CPU TMPDIR="$BUILD_DIR/compiler-tmp" \
		flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO="${LTO:-0}" -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" \
		"$BUILD_DIR/utils/dump-log" \
		>"$LOGDIR/build.log" 2>&1;then
		tail -n 40 "$LOGDIR/build.log"
		exit 1
	fi
fi
capture_failure(){
	local directory="$1"
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
		-ex 'set pagination off' -ex "target remote $GDB_SOCKET" \
		-ex 'info threads' -ex 'thread apply all info registers' \
		-ex 'thread apply all info registers ESR_EL1 FAR_EL1 ELR_EL1' \
		-ex 'thread apply all bt' -ex 'p/x last_crash' -ex detach \
		>"$directory/failure.gdb.log" 2>&1 || true
}

gdb_word(){
	local dump="$1" address="$2"
	# QEMU 11 no longer pads the addresses xp prints
	awk -v a="$(printf '%x' "$address")" \
		'$1 ~ "^(0x)?0*" a ":" {print $2}' "$dump" | tail -1 | tr -d '\r'
}

runtime_state(){
	sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]*'\
' state=\(0x[0-9a-fA-F]*\) vectors=.*/\1/p' \
		"$1" | head -1
}

runtime_vectors(){
	sed -n 's/.*KEXEC_RUNTIME_FAULT mode=[0-9][0-9]*'\
' state=0x[0-9a-fA-F]* vectors=\(0x[0-9a-fA-F]*\).*/\1/p' \
		"$1" | head -1
}

retained_park_delta(){
	python3 -c '
import struct
import sys
data = open(sys.argv[1], "rb").read()
pattern = struct.pack("<II", 0xd503205f, 0x17ffffff)
hits = [offset for offset in range(0x1000, 0x1800 - 7, 4)
        if data[offset:offset + 8] == pattern]
if len(hits) != 1:
    raise SystemExit(f"expected one retained terminal loop, found {hits}")
print(hits[0] - 0x1800)
' "$BUILD_DIR/kernel/uefi/retained/image.bin"
}

gdb_fault_stop(){
	local dump="$1" state="$2" wfe="$3" limit="$4"
	# A guest already parked waits in wfe and never comes back to a breakpoint.
	printf 'if $pc != 0x%x && $pc != 0x%x\n\tbreak *0x%x\n\tcontinue\nend\n' \
		"$wfe" "$((wfe+4))" "$wfe" >"$dump.park"
	timeout -s KILL "${limit}s" gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
		-ex 'set pagination off' -ex "target remote $GDB_SOCKET" \
		-x "$dump.park" \
		-ex "monitor xp /1gx $state" \
		-ex "monitor xp /1gx $((state+8))" \
		-ex "monitor xp /1gx $((state+120))" \
		-ex "monitor xp /1gx $((state+288))" \
		-ex "monitor xp /1gx $((state+420))" \
		-ex "monitor xp /1gx $((state+32))" \
		-ex "monitor xp /1gx $((state+40))" \
		-ex "monitor xp /1gx $((state+48))" \
		-ex "monitor xp /1gx $((state+24))" \
		-ex "monitor xp /1gx $((state+272))" \
		-ex "monitor xp /2gx $((state+400))" \
		-ex 'info registers pc' -ex 'info registers elr_el1' \
		-ex 'x/1wx $pc' \
		-ex detach >"$dump" 2>&1 || true
}

is_park_loop_pc(){
	local pc="$1" word="$2" wfe="$3"
	if [ -n "$pc" ]&&[ $((pc)) -eq $((wfe)) ]&&
		[ "$word" = 0xd503205f ];then return 0;fi
	[ -n "$pc" ]&&[ $((pc)) -eq $((wfe+4)) ]&&
		[ "$word" = 0x17ffffff ]
}

capture_fault(){
	local directory="$1" mode="$2"
	local state vectors probe_start probe_end dump pc pc_word
	local esr elr far current x15 magic count disabled tpidrro x17
	local delta wfe remaining expected_el expected_magic expected_count
	state="$(runtime_state "$directory/serial.log")"
	vectors="$(runtime_vectors "$directory/serial.log")"
	probe_start="$(sed -n 's/.*KEXEC_RUNTIME_FAULT .*'\
' probe=\(0x[0-9a-fA-F]*\)-.*/\1/p' \
		"$directory/serial.log" | tail -1)"
	probe_end="$(sed -n 's/.*KEXEC_RUNTIME_FAULT .*'\
' probe=0x[0-9a-fA-F]*-\(0x[0-9a-fA-F]*\).*/\1/p' \
		"$directory/serial.log" | tail -1)"
	if [ -z "$state" ]||[ -z "$vectors" ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
			"mode=$mode" "missing state/vector checkpoint"
		return 1
	fi
	if [ -z "$probe_start" ]||[ -z "$probe_end" ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
			"mode=$mode" "missing deliberate fault range"
		return 1
	fi
	dump="$directory/fault.gdb.log"
	if [ ! -s "$BUILD_DIR/kernel/uefi/retained/image.bin" ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
			"mode=$mode" "missing retained image for terminal loop"
		return 1
	fi
	if ! delta="$(retained_park_delta)";then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
			"mode=$mode" "cannot identify retained terminal loop"
		return 1
	fi
	wfe=$((vectors+delta))
	remaining=$((deadline-SECONDS))
	if [ "$remaining" -le 0 ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
			"mode=$mode" "deadline expired before terminal park stop"
		return 1
	fi
	gdb_fault_stop "$dump" "$state" "$wfe" "$remaining"
	magic="$(gdb_word "$dump" "$state")"
	count="$(gdb_word "$dump" "$((state+8))")"
	disabled="$(gdb_word "$dump" "$((state+420))")"
	pc="$(awk '/^pc[[:space:]]/ {print $2}' "$dump" | tail -1)"
	pc="${pc//$'\r'/}"
	pc_word="$(awk '/^0x[0-9a-fA-F]+/ {print $NF}' "$dump" | tail -1)"
	pc_word="${pc_word//$'\r'/}"
	if ! is_park_loop_pc "$pc" "$pc_word" "$wfe";then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s debugger did not stop at terminal loop %s\n' \
			"$mode" "(pc=${pc:-missing} word=${pc_word:-missing} wfe=$(printf '0x%x' "$wfe"))"
		return 1
	fi
	expected_magic=0x544c465452585541
	expected_count=0x0000000000000001
	if [ "$mode" = recursive ]||[ "$mode" = overlap ];then
		expected_magic=0x0000000000000000
	fi
	if [ "$mode" = overlap ];then expected_count=0x0000000000000002;fi
	if [ "$magic" != "$expected_magic" ]||[ "$count" != "$expected_count" ]||
		[ "$disabled" != 0x0000000000000001 ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s unexpected fault record %s %s %s\n' \
			"$mode" "magic=${magic:-missing}" "count=${count:-missing}" \
			"disabled=${disabled:-missing}"
		return 1
	fi
	if [ "$mode" != recursive ]&&[ "$mode" != overlap ];then
		esr="$(gdb_word "$dump" "$((state+32))")"
		elr="$(gdb_word "$dump" "$((state+40))")"
		far="$(gdb_word "$dump" "$((state+48))")"
		current="$(gdb_word "$dump" "$((state+24))")"
		x15="$(gdb_word "$dump" "$((state+272))")"
		tpidrro="$(gdb_word "$dump" "$((state+120))")"
		x17="$(gdb_word "$dump" "$((state+288))")"
		expected_el=4
		if [ "$KEXEC_TARGET_LEVEL" = el2 ];then expected_el=8;fi
		if [ -z "$esr" ]||[ -z "$elr" ]||[ -z "$far" ]||
			[ -z "$current" ]||[ $((current)) -ne "$expected_el" ]||
			[ "${x15:-}" != 0x0000000000001515 ]||
			[ $(( (esr >> 26) & 63 )) -ne 37 ]||
			[ $((elr)) -lt $((probe_start)) ]||
			[ $((elr)) -ge $((probe_end)) ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s wrong ESR/FAR/ELR %s\n' \
				"$mode" \
				"(esr=$esr far=$far elr=$elr range=$probe_start-$probe_end)"
			return 1
		fi
		if [ "${tpidrro:-}" != 0x13579bdf2468ace0 ]||
			[ "${x17:-}" != 0x1717171717171717 ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s TPIDRRO/x17 mismatch %s\n' \
				"$mode" "(tpidrro=${tpidrro:-missing} x17=${x17:-missing})"
			return 1
		fi
	fi
	if [ "$mode" = thunk ];then
		if [ $((far)) -ne $((vectors)) ]||[ $((esr&0x7c)) -ne $((0x4c)) ];then
			printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=thunk %s %s\n' \
				"expected a write permission fault" \
				"(far=$far esr=$esr vectors=$vectors)"
			return 1
		fi
	elif [ "$mode" != recursive ]&&[ "$mode" != overlap ]&&
		[ "$far" != 0xbeefdeadbeefdead ];then
		printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s wrong FAR %s\n' "$mode" "$far"
		return 1
	fi
	case "$mode" in
	recursive)
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=recursive %s %s %s\n' \
			"vectors=$vectors" "state=$state" \
			"count=1 magic=0 parked=1 disabled=1";;
	thunk)
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=thunk %s %s %s\n' \
			"vectors=$vectors" "state=$state" \
			"vectors_write=1 disabled=1";;
	badreset)
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=badreset %s %s %s\n' \
			"vectors=$vectors" "state=$state" \
			"recorded=1 parked=1 first_record=1";;
	overlap)
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=overlap %s %s %s\n' \
			"vectors=$vectors" "state=$state" \
			"count=2 magic=0 parked=1 disabled=1";;
	*)
		printf 'KEXEC_RUNTIME_FAULT_PASS: mode=%s %s %s %s\n' "$mode" \
			"vectors=$vectors" "state=$state" \
			"recorded=1 disabled=1";;
	esac
}

print_case_evidence(){
	local name="$1" serial="$2" errors
	errors="$(grep -acE 'WARN|ERROR' "$serial" 2>/dev/null || true)"
	errors="${errors:-0}"
	printf 'CASE=%s HEAD=%s TREE=%s RUN_UTC=%s WARN_ERROR=%s\n' \
		"$name" "$HEAD" "$TREE" "$RUN_UTC" "$errors"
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
	machine=(-machine
		"virt,virtualization=$virtualization,gic-version=$GIC_VERSION"
		-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" -smp "$cpus"
		-m "$KEXEC_MEMORY" -nic none -display none)
	case "$KEXEC_RUNTIME_FAULT" in
		reset|nested);;
		*)machine+=(-no-reboot);;
	esac
	machine+=(-device virtio-rng-pci -device virtio-keyboard-pci
		-device virtio-gpu-pci,xres=320,yres=240)
	for mode in $mode_list;do
	for attributes in $attribute_list;do
		case_dir="$LOGDIR/smp$cpus-$mode-$attributes"
		mkdir -p "$case_dir"
		rm -f "$GDB_SOCKET" "$QMP_SOCKET"
		"$QEMU" "${machine[@]}" -machine "dumpdtb=$case_dir/dtb.dtb" \
			>"$case_dir/dtb.log" 2>&1
		dtc -I dtb -O dtb -o "$case_dir/dtb.dtb" "$case_dir/dtb.dtb" \
			2>"$case_dir/dtc.log"
		debugger=(-gdb "unix:$GDB_SOCKET,server=on,wait=off")
		paused=()
		case "$KEXEC_RUNTIME_FAULT" in
			reset|nested)paused=(-S);;
		esac
		if [ "${QEMU_WAIT_GDB:-0}" = 1 ]&&[ "${paused[0]:-}" != -S ];then
			debugger+=(-S)
		fi
		commandline='loglevel=6 driver_selftest=kexec-physical'
		commandline+=' kexec_physical_test kernel_only_test'
		commandline+=' usb_gadget_functions=adb'
		monitor=(-monitor none)
		if [ -n "$KEXEC_RUNTIME_FAULT" ];then
			commandline+=" kexec_runtime_fault=$KEXEC_RUNTIME_FAULT"
		else
			# An unexpected fault must stay for the debugger. Its reset would
			# end QEMU without a word.
			commandline+=' efi_runtime_fault_park=1'
		fi
		if [ "$KEXEC_TARGET_LEVEL" = el2 ];then
			commandline+=' kexec_physical_el2 virt_test_engine=nvhe'
		fi
		if [ "$KEXEC_TARGET_LEVEL" = el1 ]&&[ "$virtualization" = on ];then
			commandline+=' kexec_physical_smc'
		fi
		if [ "$mode" = overlap ];then
			commandline+=' kexec_physical_overlap'
		fi
		if [ "$attributes" = normalized ];then
			commandline+=' kexec_runtime_map_normalized'
		fi
		qemu_test_register_guest "$case_dir/qemu.pid" "$QMP_SOCKET"
		"$QEMU" "${machine[@]}" "${monitor[@]}" "${debugger[@]}" \
			"${paused[@]}" -daemonize -pidfile "$case_dir/qemu.pid" \
			-qmp "unix:$QMP_SOCKET,server=on,wait=off" \
			-dtb "$case_dir/dtb.dtb" -kernel "$BUILD_DIR/kernel.kern" \
			-initrd "$BUILD_DIR/test-initramfs.cpio" \
			-append "$commandline" -serial "file:$case_dir/serial.log" \
			>"$case_dir/qemu.log" 2>&1
		vm_pid="$(<"$case_dir/qemu.pid")"
		if [ -n "$KEXEC_RUNTIME_FAULT" ];then
			deadline=$((SECONDS+fault_timeout))
		else
			deadline=$((SECONDS+90))
		fi
		if [ -n "$KEXEC_RUNTIME_FAULT" ];then
			case "$KEXEC_RUNTIME_FAULT" in
			reset|nested)
				remaining=$((deadline-SECONDS))
				if [ "$remaining" -le 0 ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=$KEXEC_RUNTIME_FAULT" \
						"PSCI conduit did not reset the guest"
					exit 1
				fi
				set +e
				wait_out="$(python3 "$EVENT_WAIT" --serial "$case_dir/serial.log" \
					--qmp "$QMP_SOCKET" --pid "$vm_pid" --timeout "$remaining" --all --qmp-cont \
					--qmp-ack-checkpoint \
					--serial-re checkpoint 'KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=0x[0-9a-fA-F]+ vectors=0x[0-9a-fA-F]+ probe=0x[0-9a-fA-F]+-0x[0-9a-fA-F]+\s*$' \
					--qmp-event-after reset RESET checkpoint \
					--serial-count-after boot 'Booting kernel on CPU' 1 checkpoint \
					--reset-verdict checkpoint boot reset \
					2>"$case_dir/reset-wait.log")"
				wait_rc=$?
				set -e
				if [ "$wait_rc" != 0 ];then
					if [ "$wait_rc" = 124 ];then
						printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
							"mode=$KEXEC_RUNTIME_FAULT" \
							"PSCI conduit did not reset the guest"
					elif [ "$wait_rc" = 4 ];then
						printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
							"mode=$KEXEC_RUNTIME_FAULT" \
							"QMP monitor disconnected before the PSCI reset"
					elif [ "$wait_rc" = 5 ];then
						printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
							"mode=$KEXEC_RUNTIME_FAULT" \
							"first reboot after checkpoint had no QMP RESET (PSCI conduit did not reset the guest)"
					elif [ "$wait_rc" = 6 ];then
						printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
							"mode=$KEXEC_RUNTIME_FAULT" \
							"second reset attempt before first reboot verdict (PSCI conduit did not reset the guest)"
					else
						printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
							"mode=$KEXEC_RUNTIME_FAULT" \
							"guest exited before reporting the PSCI reset"
					fi
					exit 1
				fi
				state="$(runtime_state "$case_dir/serial.log")"
				vectors="$(runtime_vectors "$case_dir/serial.log")"
				if [ -z "$state" ]||[ -z "$vectors" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=$KEXEC_RUNTIME_FAULT" \
						"missing state/vector checkpoint"
					exit 1
				fi
				expected="$(sed -n 's/.*KEXEC_RUNTIME_PSCI_EXPECTED:'\
' x0=\(0x[0-9a-fA-F]*\) x1=0.*/\1/p' \
					"$case_dir/serial.log" | head -1)"
				if [ -z "$expected" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=$KEXEC_RUNTIME_FAULT" \
						"missing PSCI expectation"
					exit 1
				fi
				suffix='rebooted=1'
				if [ "$KEXEC_RUNTIME_FAULT" = nested ];then
					suffix='rebooted=1 nested=1'
				fi
				printf 'KEXEC_RUNTIME_FAULT_PASS: mode=%s %s %s %s psci_expected=%s\n' \
					"$KEXEC_RUNTIME_FAULT" "vectors=$vectors" \
					"state=$state" "$suffix" "$expected"
				kill "$vm_pid" 2>/dev/null || true
				wait "$vm_pid" 2>/dev/null || true
				kexec_name="kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}"
				kexec_name+="-${KEXEC_RUNTIME_FAULT}"
				print_case_evidence "$kexec_name" "$case_dir/serial.log"
				continue;;
			esac
			set +e
			wait_out="$(python3 "$EVENT_WAIT" --serial "$case_dir/serial.log" \
				--timeout "$fault_timeout" --pid "$vm_pid" \
				--serial-re checkpoint 'KEXEC_RUNTIME_FAULT mode=[0-9][0-9]* state=0x[0-9a-fA-F]+ vectors=0x[0-9a-fA-F]+ probe=0x[0-9a-fA-F]+-0x[0-9a-fA-F]+\s*$' \
				2>"$case_dir/checkpoint-wait.log")"
			wait_rc=$?
			set -e
			if [ "$wait_rc" = 124 ];then
				printf 'INCOMPLETE: %s\n' \
					"Runtime fault mode did not reach continuation"
				exit 2
			fi
			if [ "$wait_rc" != 0 ]||[[ "$wait_out" != *"EVENT=checkpoint"* ]];then
				printf 'KEXEC_RUNTIME_FAULT_FAIL: mode=%s %s\n' \
					"$KEXEC_RUNTIME_FAULT" \
					"missing complete state/vector checkpoint"
				exit 1
			fi
			case "$KEXEC_RUNTIME_FAULT" in
			mismatch)
				state="$(runtime_state "$case_dir/serial.log")"
				vectors="$(runtime_vectors "$case_dir/serial.log")"
				if [ -z "$state" ]||[ -z "$vectors" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" \
						"missing state/vector checkpoint"
					exit 1
				fi
				remaining=$((deadline-SECONDS))
				if [ "$remaining" -le 0 ];then remaining=0;fi
				set +e
				wait_out="$(python3 "$EVENT_WAIT" --serial "$case_dir/serial.log" \
					--timeout "$remaining" --pid "$vm_pid" --exit-event \
					--serial-re pass 'KEXEC_RUNTIME_SVAM_MIXED_PASS reason=2 attempts=2 phase=4\s*$' \
					2>"$case_dir/mismatch-wait.log")"
				wait_rc=$?
				set -e
				if [ "$wait_rc" != 0 ]||[[ "$wait_out" != *"EVENT=pass"* ]];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "mixed SVAM validation not reported"
					exit 1
				fi
				state_dump="$case_dir/retained-state.bin"
				rm -f "$state_dump"
				if ! timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
					-ex 'set pagination off' -ex "target remote $GDB_SOCKET" \
					-ex "monitor pmemsave $state 472 \"$state_dump\"" \
					-ex detach >"$case_dir/retained-dump.gdb.log" 2>&1||
					[ ! -s "$state_dump" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "retained state dump failed"
					cat "$case_dir/retained-dump.gdb.log" "$case_dir/retained-dump.log" 2>/dev/null || true
					exit 1
				fi
				if [ ! -x "$BUILD_DIR/utils/dump-log" ];then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "missing dump-log reader"
					exit 1
				fi
				if ! "$BUILD_DIR/utils/dump-log" -m "$state_dump" \
					--base "$state" --retained "$state" \
					>"$case_dir/retained-dump.log" 2>&1;then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "dump reader failed"
					cat "$case_dir/retained-dump.log"
					exit 1
				fi
				if ! grep -aqE 'Retained EFI state at 0x[0-9a-fA-F]+: phase=4 disabled=0 reason=0 attempts=2' \
					"$case_dir/retained-dump.log";then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "mixed failure diagnostic did not survive successful SVAM"
					cat "$case_dir/retained-dump.log"
					exit 1
				fi
				if ! grep -aqE 'WARN: EFI retained Runtime: RtCode/RtData'\
' virtual offset mismatch .*attempts=2' \
					"$case_dir/retained-dump.log";then
					printf 'KEXEC_RUNTIME_FAULT_FAIL: %s %s\n' \
						"mode=mismatch" "dump reader missing offset warning"
					cat "$case_dir/retained-dump.log"
					exit 1
				fi
				printf 'KEXEC_RUNTIME_FAULT_PASS: mode=mismatch %s %s %s\n' \
					"vectors=$vectors" "state=$state" \
					"mixed=1 no_mapping=1 reason=0 attempts=2 phase=4 warn=1"
				grep -aE '^(Retained EFI state|WARN:)' \
					"$case_dir/retained-dump.log" || true
				kill "$vm_pid" 2>/dev/null || true
				wait "$vm_pid" 2>/dev/null || true
				kexec_name="kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}"
				kexec_name+="-mismatch"
				print_case_evidence "$kexec_name" "$case_dir/serial.log"
				continue;;
			esac
			capture_fault "$case_dir" "$KEXEC_RUNTIME_FAULT"
			kill "$vm_pid" 2>/dev/null || true
			wait "$vm_pid" 2>/dev/null || true
			kexec_name="kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}"
			kexec_name+="-${KEXEC_RUNTIME_FAULT}"
			print_case_evidence "$kexec_name" "$case_dir/serial.log"
			continue
		fi
		failure_pattern='FAIL|PANIC|Unexpected kernel behavior'
		failure_pattern+='|Alloc mmu table failed'
		remaining=$((deadline-SECONDS))
		if [ "$remaining" -le 0 ];then remaining=0;fi
		set +e
		wait_out="$(python3 "$EVENT_WAIT" --serial "$case_dir/serial.log" \
			--timeout "$remaining" --pid "$vm_pid" --exit-event \
			--serial-re pass 'KEXEC_ARM64_PHYSICAL_PASS:' \
			--serial-re fail "$failure_pattern" \
			2>"$case_dir/run-wait.log")"
		wait_rc=$?
		set -e
		if [ "$wait_rc" = 124 ];then
			if grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log";then
				kill "$vm_pid" 2>/dev/null || true
				wait "$vm_pid" 2>/dev/null || true
			else
				capture_failure "$case_dir"
				printf 'INCOMPLETE: observation ended; %s %s\n' \
					"logs retained in $case_dir;" \
					"test processes will be cleaned up"
				exit 2
			fi
		elif [[ "$wait_out" == *"EVENT=fail"* ]]||[[ "$wait_out" == *"EVENT=exit"* ]]&&
			grep -aEq "$failure_pattern" "$case_dir/serial.log";then
			capture_failure "$case_dir"
			tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
			printf 'FAIL: logs retained in %s; %s\n' \
				"$case_dir" "test processes will be cleaned up"
			exit 1
		elif [[ "$wait_out" == *"EVENT=exit"* ]]&&
			! grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log";then
			capture_failure "$case_dir"
			printf 'INCOMPLETE: observation ended; %s %s\n' \
				"logs retained in $case_dir;" \
				"test processes will be cleaned up"
			exit 2
		fi
		if grep -aEq "$failure_pattern" "$case_dir/serial.log";then
			capture_failure "$case_dir"
			tail -n 40 "$case_dir/serial.log" "$case_dir/qemu.log"
			exit 1
		fi
		grep -aFq 'KEXEC_ARM64_PHYSICAL_PASS:' "$case_dir/serial.log"
		grep -aFq "KEXEC_ARM64_PHYSICAL_PASS: ${KEXEC_TARGET_LEVEL^^} " \
			"$case_dir/serial.log"
		if [ "$KEXEC_TARGET_LEVEL" = el2 ];then
			grep -aq 'independent EL1/EL2 bank snapshots verified' \
				"$case_dir/serial.log"
		fi
		grep -aq "confirmed $((cpus-1)) secondary CPUs OFF through firmware" \
			"$case_dir/serial.log"
		for expected_line in \
			'CPU_OFF/CPU_ON verified' \
			'retained RS verified' \
			'RX code and independent virtual mappings verified' \
			'notification/cached Runtime entries verified' \
			'production RS activation verified' \
			'cacheability rejection verified' \
			'platform register x18 preserved' \
			'kernel image code/data/rodata retained' \
			'platform reset and IRQ retirement verified';do
			grep -aFq "$expected_line" "$case_dir/serial.log"
		done
		if [ "$GIC_VERSION" = 3 ];then
			grep -aEq 'stopped [1-9][0-9]* ITS engines and'\
' [1-9][0-9]* LPI redistributors' \
				"$case_dir/serial.log"
		fi
		grep -aq 'confirmed 3 device shutdown participants stopped' \
			"$case_dir/serial.log"
		test "$(grep -ac 'bound to virtio-pci' "$case_dir/serial.log")" = 3
		if kill -0 "$vm_pid" 2>/dev/null;then
			kill "$vm_pid" 2>/dev/null || true
			wait "$vm_pid" 2>/dev/null || true
		fi
		print_case_evidence \
			"kexec-${KEXEC_TARGET_LEVEL}-smp${cpus}-${mode}-${attributes}" \
			"$case_dir/serial.log"
		printf 'PASS: %s %s %s\n' \
			"$QEMU_ACCEL physical $KEXEC_TARGET_LEVEL continuation," \
			"$cpus vCPUs, $mode relocation," \
			"$attributes runtime attributes"
		grep -aE 'kexec core self test done:|KEXEC_ARM64_PHYSICAL_PASS:' \
			"$case_dir/serial.log"
		if [ "$KEXEC_ONE_CASE" = 1 ];then exit 0;fi
	done
	done
	done
