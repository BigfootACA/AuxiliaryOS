#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

top="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
reference="${1:?Linux source path required}"
shift
build="${O:-$top/build-codex}"
work="$build/pinctrl-fixtures"
qemu="${QEMU:-qemu-system-aarch64}"
accel="${QEMU_ACCEL:-$("$top/utils/qemu-accel.sh" "$qemu")}"
cpu=cortex-a710
[ "$accel" != kvm ]||cpu=host
mkdir -p "$work"
root="$work/root"
mkdir -p "$root/tests"
(cd "$root" && cpio -idmu --quiet <"$build/test-initramfs.cpio")
cmdline='loglevel=6 driver_selftest=qcom-pinctrl kernel_only_test usb_gadget_functions=adb'
printf '%s\n' "$cmdline" >"$work/cmdline"
[ "$(printf '%s\n' "$cmdline" | tr ' ' '\n' | grep -c '^usb_gadget_functions=')" = 1 ]
for soc in "$@";do
	case "$soc" in *[!a-z0-9-]*|'')exit 2;;esac
	source="$reference/arch/arm64/boot/dts/qcom/$soc.dts"
	if [ -f "$top/kernel/drivers/connections/pinctrl/qcom/tests/$soc.dts" ];then
		source="$top/kernel/drivers/connections/pinctrl/qcom/tests/$soc.dts"
	elif [ ! -f "$source" ];then
		source="$work/$soc.dts"
		printf '/dts-v1/;\n/plugin/;\n#include <dt-bindings/gpio/gpio.h>\n#include "%s.dtsi"\n' "$soc" >"$source"
	fi
	includes=(-I "$reference/include" -I "$reference/arch/arm64/boot/dts/qcom"
		-I "$top/kernel/drivers/connections/pinctrl/qcom/tests")
	[ -z "${DOWNSTREAM_DT:-}" ]||includes+=(-I "$DOWNSTREAM_DT")
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		"${includes[@]}" \
		"$source" >"$work/$soc.pp.dts"
	dtc -@ -I dts -O dtb -o "$root/tests/tlmm.dtb" \
		"$work/$soc.pp.dts" 2>"$work/$soc.dtc.log"
	# Board-only references remain external fixups in these SoC fixtures.
	cp "$root/tests/tlmm.dtb" "$work/$soc.dtb"
	(cd "$root" && find . -mindepth 1 | sort | cpio -o -H newc --quiet) >"$work/$soc-initramfs.cpio"
	status=0
	timeout 90 "$qemu" -machine virt,virtualization=off -accel "$accel" \
		-cpu "$cpu" -m 1024 -smp 2 -display none -monitor none -serial stdio \
		-no-reboot -device virtio-rng-pci -kernel "$build/kernel.kern" \
		-initrd "$work/$soc-initramfs.cpio" -append "$cmdline" \
		>"$work/$soc.log" 2>&1||status=$?
	if [ "$status" != 0 ]||! grep -Eq 'external DT:.*result 0' "$work/$soc.log"||
		grep -Eq 'external DT:.*result [1-9-]' "$work/$soc.log"||
		! grep -Eq 'Qualcomm pinctrl self test: [0-9]+ passed, 0 failed' "$work/$soc.log";then
		tail -60 "$work/$soc.log"
		exit 1
	fi
	grep -E 'TLMM external DT:|Qualcomm pinctrl self test:' "$work/$soc.log"
done
