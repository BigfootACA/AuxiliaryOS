#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-codex/modules}"
QEMU="${QEMU:-qemu-system-aarch64}"
ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
CPU=cortex-a710
[ "$ACCEL" != kvm ]||CPU=host
release="$(cat "$BUILD_DIR/.build-version")"
hash="$(cat "$BUILD_DIR/include/config/auto.conf" "$BUILD_DIR/.build-options"|sha256sum|cut -c1-16)"
rg -q "^#define MODULE_VERMAGIC \"$release $hash\"$" \
	"$BUILD_DIR/include/generated/module-vermagic.h"
[ "$release" = "$(cd "$TOPDIR" && git describe --tags --always --dirty)" ]
rg -q 'CC_VERSION=[^|]+' "$BUILD_DIR/.build-options"
for cpus in 1 4 none;do
	name="$BUILD_DIR/module-smp$cpus"
	smp="$cpus"
	[ "$cpus" != none ]||smp=4
	machine=(-machine virt,virtualization=off -accel "$ACCEL" -cpu "$CPU"
		-display none -no-reboot -smp "$smp" -m 512 -device virtio-rng-pci)
	if [ "$cpus" != none ];then
		machine+=(-netdev user,id=net0 -device i82559er,netdev=net0)
	fi
	"$QEMU" "${machine[@]}" -machine dumpdtb="$name.dtb" >"$name.dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$name.dtb" "$name.dtb" 2>"$name.dtc.log"
	timeout 240 "$QEMU" "${machine[@]}" -dtb "$name.dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/initramfs.cpio" \
		-append 'loglevel=7 driver_selftest=modules,usb-bind-race kernel_only_test poweroff_after_test' \
		-serial "file:$name.log" >"$name.qemu.log" 2>&1
	if rg -q 'FAIL:|PANIC|Unhandled CPU Exception|module self test done:.*[1-9][0-9]* failed' "$name.log";then
		echo "FAIL modules smp$cpus: see $name.log" >&2
		exit 1
	fi
	rg -q 'module self test done:.* 0 failed' "$name.log"
	rg -q 'USB bind/replacement race:.*result 0' "$name.log"
	if [ "$cpus" = none ];then
		rg -q 'SKIP e100 busy test:' "$name.log"
	fi
	rg -q 'kernel-only tests finished, powering off' "$name.log"
	echo "PASS modules smp$cpus: load/unload loops, dependencies, parameters, W^X, missing symbols and busy refusal"
done
