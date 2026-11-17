#!/bin/sh
set -eu

build=$1
work=$2
qemu=${QEMU:-qemu-system-aarch64}
dtb="$work/pmu-ppi-affinity.dtb"
log="$work/pmu-ppi-affinity.log"
mkdir -p "$work"

"$qemu" -machine "virt,gic-version=3,virtualization=off,dumpdtb=$dtb" \
	-accel tcg -cpu cortex-a76 -smp 4 -m 1024 -display none
set --
for cpu in 0 1 2 3; do
	set -- "$@" "$(fdtget -t x "$dtb" "/cpus/cpu@$cpu" phandle)"
done
fdtput -t x "$dtb" /pmu interrupt-affinity "$@"

timeout 90 "$qemu" -machine virt,gic-version=3,virtualization=off \
	-accel tcg -cpu cortex-a76 -smp 4 -m 1024 -display none -no-reboot \
	-dtb "$dtb" -kernel "$build/kernel.kern" -initrd "$build/test-initramfs.cpio" \
	-append 'loglevel=6 driver_selftest=pmu-cpus,pmu-irq-cpus kernel_only_test poweroff_after_test' \
	-serial "file:$log"

for cpu in 0 1 2 3; do
	grep -q "PMU CPU $cpu .* counter advanced" "$log"
	grep -q "PMU CPU $cpu .* overflow delivered" "$log"
done
grep -q 'PMU CPU counters passed' "$log"
grep -q 'PMU CPU overflow interrupts passed' "$log"
if grep -q 'File exists\|selftest: FAIL' "$log"; then
	exit 1
fi
printf 'PASS: PPI affinity counters and interrupts on all CPUs\n'
