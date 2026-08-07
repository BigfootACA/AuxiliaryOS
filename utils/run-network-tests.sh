#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Focused end-to-end network test using QEMU's user-mode network. The guest
# configures eth0, resolves the 10.0.2.2 gateway with ARP, sends ICMP echo
# requests, and powers itself off. Generated artifacts stay in the build tree.

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-aarch64}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac

QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
QEMU_SMP="${QEMU_SMP:-1}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
if [ -z "${QEMU_CPU+x}" ];then
	if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU=host;else QEMU_CPU=cortex-a710;fi
fi

DTB="$BUILD_DIR/qemu-usernet-test.dtb"
LOG="$BUILD_DIR/qemu-usernet-test.log"
MACHINE=(
	-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU"
	-smp "$QEMU_SMP" -m 256M -display none -no-reboot
)
NETWORK=(
	-netdev user,id=nettest
	-device virtio-net-pci,netdev=nettest,mac=52:54:00:12:34:56
)

fail(){
	echo "FAIL: $*" >&2
	[ -f "$LOG" ]&&tail -40 "$LOG" >&2
	exit 1
}

command -v "$QEMU" >/dev/null 2>&1||fail "missing $QEMU"
command -v dtc >/dev/null 2>&1||fail "missing dtc"
command -v timeout >/dev/null 2>&1||fail "missing timeout"

make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 -j"$(nproc)" all||
	fail "ARM64 build failed"

"$QEMU" "${MACHINE[@]}" "${NETWORK[@]}" -machine dumpdtb="$DTB" \
	>/dev/null 2>&1||fail "QEMU device-tree generation failed"
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||
	fail "device-tree normalization failed"

: >"$LOG"
timeout 60s "$QEMU" "${MACHINE[@]}" "${NETWORK[@]}" \
	-dtb "$DTB" -kernel "$BUILD_DIR/kernel.kern" \
	-initrd "$BUILD_DIR/initramfs.cpio" \
	-append "loglevel=6 network_test" -serial "file:$LOG" \
	>/dev/null 2>&1||fail "QEMU network test did not power off normally"

grep -aq 'virtio-net: eth0: VirtIO network device' "$LOG"||
	fail "VirtIO network device did not probe"
[ "$(grep -ac '^Unicast reply from 10\.0\.2\.2 ' "$LOG")" = 4 ]||
	fail "arping did not receive exactly four replies"
grep -aqE '^Sent 4 probes, received 4 replies[[:space:]]*$' "$LOG"||
	fail "arping summary is not 4/4"
grep -aqE '^4 packets transmitted, 4 packets received, 0% packet loss[[:space:]]*$' "$LOG"||
	fail "ping summary does not report four replies and zero loss"
grep -aqE '^network command test passed[[:space:]]*$' "$LOG"||
	fail "guest network command sequence failed"
grep -aq 'userspace init exited with 0' "$LOG"||
	fail "network test init did not exit successfully"
if grep -aqE \
	'PANIC|Unhandled CPU Exception|recursive exception|unclaimed irq|FAIL:' \
	"$LOG";then
	fail "kernel failure found in serial log"
fi

echo "PASS: QEMU user network arping and ping (accel=$QEMU_ACCEL cpu=$QEMU_CPU)"
