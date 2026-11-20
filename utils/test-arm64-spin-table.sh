#!/bin/bash
set -euo pipefail
kernel=${1:?usage: test-arm64-spin-table.sh kernel output-dir}
output=${2:?usage: test-arm64-spin-table.sh kernel output-dir}
qemu=${QEMU:-qemu-system-aarch64}
cross=${CROSS_COMPILE-aarch64-linux-gnu-}
accel=${QEMU_ACCEL:-kvm}
guest_cpu=${GUEST_QEMU_CPU:-${QEMU_CPU:-}}
unset QEMU_CPU
if [ -z "$guest_cpu" ];then
	if [ "$accel" = kvm ];then guest_cpu=host;else guest_cpu=cortex-a710;fi
fi
cmdline=${CMDLINE:-loglevel=6 driver_selftest=arm64-secondary kernel_only_test poweroff_after_test usb_gadget_functions=adb}
mkdir -p "$output"
output=$(realpath "$output")
kernel=$(realpath "$kernel")
cat >"$output/firmware.S" <<'ASM'
.section .text,"ax"
.global _start
_start:
	b primary
	.word 0
	.quad 0x80000
	.quad firmware_end - _start
	.quad 0
	.quad 0
	.quad 0
	.quad 0
	.word 0x644d5241
	.word 0
primary:
	mov x20, x0
	mov x21, #1
start_cpu:
	movz x0, #3
	movk x0, #0xc400, lsl #16
	mov x1, x21
	adr x2, parked
	mov x3, #0
	smc #0
	cbnz x0, failed
	add x21, x21, #1
	cmp x21, #4
	b.ne start_cpu
	mov x0, x20
	mov x1, #0
	mov x2, #0
	mov x3, #0
	movz x9, #0x5000, lsl #16
	br x9
failed:
	wfi
	b failed
parked:
	adr x9, release
park_wait:
	wfe
	ldr x10, [x9]
	cbz x10, park_wait
	br x10
.balign 8
.global release
release:
	.quad 0
firmware_end:
ASM
"${cross}gcc" -c -o "$output/firmware.o" "$output/firmware.S"
"${cross}ld" -Ttext=0x40080000 -e _start -o "$output/firmware.elf" "$output/firmware.o"
"${cross}objcopy" -O binary "$output/firmware.elf" "$output/firmware.bin"
release=$("${cross}nm" "$output/firmware.elf" | awk '$3=="release" {print "0x"$1}')
machine=(-machine virt,virtualization=off -accel "$accel" -cpu "$guest_cpu" -smp 4 -m 1024)
"$qemu" "${machine[@]}" -machine dumpdtb="$output/tree.dtb" -display none >"$output/dtb.log" 2>&1
fdtput -t s "$output/tree.dtb" /chosen bootargs "$cmdline"
fdtput -c "$output/tree.dtb" /reserved-memory
fdtput -t x "$output/tree.dtb" /reserved-memory '#address-cells' 2
fdtput -t x "$output/tree.dtb" /reserved-memory '#size-cells' 2
fdtput "$output/tree.dtb" /reserved-memory ranges
fdtput -c "$output/tree.dtb" /reserved-memory/firmware@40080000
fdtput -t x "$output/tree.dtb" /reserved-memory/firmware@40080000 reg 0 40080000 0 10000
fdtput "$output/tree.dtb" /reserved-memory/firmware@40080000 no-map
while read -r node;do
	case "$node" in cpu@*)
		fdtput -t s "$output/tree.dtb" "/cpus/$node" enable-method spin-table
		fdtput -t x "$output/tree.dtb" "/cpus/$node" cpu-release-addr 0 "$release"
	;;esac
done < <(fdtget -l "$output/tree.dtb" /cpus)
timeout "${TIMEOUT:-120}s" "$qemu" "${machine[@]}" -display none -no-reboot \
	-kernel "$output/firmware.bin" -dtb "$output/tree.dtb" \
	-device "loader,file=$kernel,addr=0x50000000,force-raw=on" \
	-serial "file:$output/serial.log" >"$output/qemu.log" 2>&1
rg -q 'started 3/3 secondary cpus' "$output/serial.log"
rg -q 'secondary handoff isolated=1 published=1 online=4' "$output/serial.log"
rg -q 'Powering off' "$output/serial.log"
printf '%s\n' 'PASS: shared spin-table release starts all four CPUs'
