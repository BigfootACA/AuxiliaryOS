#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-codex}"
QEMU="${QEMU:-qemu-system-aarch64}"
ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
CPU=cortex-a710
[ "$ACCEL" != kvm ]||CPU=host
machine=(-machine virt,virtualization=off -accel "$ACCEL" -cpu "$CPU"
	-display none -no-reboot -smp 1 -m 512 -device virtio-rng-pci)
for profile in qemu minimal;do
	output="$BUILD_DIR/$profile"
	"$QEMU" "${machine[@]}" -machine dumpdtb="$output/config-test.dtb" >"$output/config-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$output/config-test.dtb" "$output/config-test.dtb" 2>"$output/config-dtc.log"
	timeout 240 "$QEMU" "${machine[@]}" -dtb "$output/config-test.dtb" \
		-kernel "$output/kernel.kern" \
		-append 'loglevel=7 mm_selftest sched_selftest fs_selftest driver_selftest=all kernel_only_test poweroff_after_test' \
		-serial "file:$output/config-boot.log" >"$output/config-qemu.log" 2>&1
	if rg -q 'FAIL:|PANIC|Unhandled CPU Exception|self test done:.*[1-9][0-9]* failed' "$output/config-boot.log";then
		echo "FAIL $profile: see $output/config-boot.log" >&2
		exit 1
	fi
	rg -q 'kernel-only tests finished, powering off' "$output/config-boot.log"
	rg -q 'driver integration selftests skipped: disabled in configuration' "$output/config-boot.log"
	rg -q 'filesystem selftests skipped: disabled in configuration' "$output/config-boot.log"
	if [ "$profile" = qemu ];then
		aarch64-linux-gnu-ar t "$output/kernel.a" >"$output/config-objects"
		python3 "$TOPDIR/utils/test-config-manifest.py" "$output/config-objects"
		rg -q 'memory management self test done:.* 0 failed' "$output/config-boot.log"
		rg -q 'scheduler self test done:.* 0 failed' "$output/config-boot.log"
	else
		rg -q 'memory selftests skipped: disabled in configuration' "$output/config-boot.log"
		rg -q 'scheduler selftests skipped: disabled in configuration' "$output/config-boot.log"
	fi
	echo "PASS $profile: boot, selftest selection and clean shutdown"
done

output="$BUILD_DIR/config-archive"
mkdir -p "$output"
if make O="$output" full_defconfig "$output/kernel/drivers/misc/builtin.a" >"$output/mixed.log" 2>&1;then
	echo 'FAIL mixed configuration and build goals were accepted' >&2
	exit 1
fi
rg -q 'configuration goals must be run in a separate make invocation' "$output/mixed.log"
for profile in qemu minimal qemu;do
	make O="$output" "${profile}_defconfig" >"$output/configure.log" 2>&1
	make O="$output" -j4 "$output/kernel/drivers/misc/builtin.a" >"$output/build.log" 2>&1
	aarch64-linux-gnu-ar t "$output/kernel/drivers/misc/builtin.a" >"$output/objects"
	if [ "$profile" = qemu ];then
		rg -q 'virtio-balloon.c.o' "$output/objects"
	else
		! rg -q 'virtio-balloon.c.o|virtio-mem.c.o|pvpanic.c.o' "$output/objects"
	fi
done
echo 'PASS archive selection: enabled, disabled and re-enabled without cleaning'
