#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# QEMU desktop smoke: boot with virtio-gpu, run window-manager/desktop-shell/
# calculator/assistive --once through init --desktop-smoke, then power off.

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR" || exit 1
BUILD_DIR="${O:-$TOPDIR/build-kvm}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac

NO_BUILD=0
PRESSURE=0
while [ $# -gt 0 ];do
	case "$1" in
		--no-build)NO_BUILD=1;shift;;
		--pressure)PRESSURE=1;shift;;
		-h|--help)
			cat <<EOF
Usage: $0 [--no-build] [--pressure]

Build (unless --no-build) and boot AuxiliaryOS under QEMU with virtio-gpu.
Init runs window-manager, desktop-shell, calculator, and assistive once each,
then the kernel powers off. Artifacts stay under \$O (default: build-kvm).
With --pressure, run the window lifecycle stress workload instead.
EOF
			exit 0
			;;
		*)echo "unknown option: $1" >&2;exit 2;;
	esac
done

QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
if [ -z "${QEMU_CPU+x}" ];then
	if [ "$QEMU_ACCEL" = kvm ];then
		QEMU_CPU=host
	else
		QEMU_CPU=cortex-a710
	fi
fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
SMP="${QEMU_SMP:-1}"
MEMORY="${QEMU_MEMORY:-512}"
BOOTLOGO="${BOOTLOGO:-1}"
MACHINE=(-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-display none -no-reboot -device virtio-rng-pci)
if [ "$PRESSURE" = 1 ];then
	LOG="$BUILD_DIR/desktop-pressure.log"
	QEMU_LOG="$BUILD_DIR/desktop-pressure-qemu.log"
	DTB="$BUILD_DIR/desktop-pressure.dtb"
else
	LOG="$BUILD_DIR/desktop-smoke.log"
	QEMU_LOG="$BUILD_DIR/desktop-smoke-qemu.log"
	DTB="$BUILD_DIR/desktop-smoke.dtb"
fi

fail(){
	echo "FAIL: $*" >&2
	exit 1
}

say(){ echo "$@"; }

if [ "$NO_BUILD" != 1 ];then
	say "building kernel and initramfs in $BUILD_DIR"
	env -u QEMU_CPU make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"${JOBS:-8}" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" ||
		fail "build failed"
fi
[ -f "$BUILD_DIR/kernel.kern" ]||fail "missing $BUILD_DIR/kernel.kern"
[ -f "$BUILD_DIR/test-initramfs.cpio" ]||fail "missing $BUILD_DIR/test-initramfs.cpio"

"$QEMU" "${MACHINE[@]}" -smp "$SMP" -m "$MEMORY" -machine dumpdtb="$DTB" >/dev/null 2>&1||
	fail "cannot dump device tree"
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||fail "dtc failed"
[ -s "$DTB" ]||fail "empty device tree"

: >"$LOG"
: >"$QEMU_LOG"
if [ "$PRESSURE" = 1 ];then
	CMDLINE="loglevel=6 desktop_pressure_test usb_gadget_functions=adb"
	say "booting desktop pressure test (accel=$QEMU_ACCEL cpu=$GUEST_QEMU_CPU)"
else
	CMDLINE="loglevel=6 bootlogo=$BOOTLOGO desktop_smoke_test usb_gadget_functions=adb"
	say "booting desktop smoke (accel=$QEMU_ACCEL cpu=$GUEST_QEMU_CPU)"
fi
timeout 180 "$QEMU" "${MACHINE[@]}" -smp "$SMP" \
	-m "$MEMORY" \
	-dtb "$DTB" -kernel "$BUILD_DIR/kernel.kern" \
	-initrd "$BUILD_DIR/test-initramfs.cpio" \
	-device virtio-gpu-pci,xres=1024,yres=768 \
	-append "$CMDLINE" \
	-serial "file:$LOG" >"$QEMU_LOG" 2>&1
status=$?
case "$status" in
	0) ;;
	124)fail "qemu timed out; see $LOG";;
	*)fail "qemu exited with status $status; see $LOG and $QEMU_LOG";;
esac

grep -aq 'PANIC\|Unhandled CPU Exception\|recursive exception' "$LOG"&&
	fail "fatal kernel fault in $LOG"
if [ "$PRESSURE" = 1 ];then
	grep -aq 'DESKTOP_PRESSURE_OK' "$LOG"||fail "desktop pressure did not complete"
	grep -aq '^window-manager: ' "$LOG"&&fail "window-manager failed during desktop pressure"
	grep -aq 'window-visible:.*flush r=' "$LOG"&&
		fail "visibility refresh timed out during desktop pressure"
	say "PASS desktop pressure"
	exit 0
fi
grep -aq 'DESKTOP_SMOKE_OK' "$LOG"||fail "missing DESKTOP_SMOKE_OK in $LOG"
grep -aq 'desktop smoke window-manager once passed' "$LOG"||
	fail "window-manager --once did not pass"
grep -aq 'desktop smoke window-manager mobile once passed' "$LOG"||
	fail "window-manager --mode mobile --once did not pass"
grep -aq 'desktop smoke shell once passed' "$LOG"||
	fail "desktop-shell --once did not pass"
grep -aq 'desktop smoke shell mobile once passed' "$LOG"||
	fail "desktop-shell --mode mobile --once did not pass"
grep -aq 'desktop smoke shell mobile gestures once passed' "$LOG"||
	fail "desktop-shell mobile gestures --once did not pass"
grep -aq 'desktop smoke shell handheld once passed' "$LOG"||
	fail "desktop-shell handheld --once did not pass"
grep -aq 'HANDHELD_EXERCISE_OK app=1 input=1 fullscreen=1 pause=1 paused=1 resume=1 lifecycle=1 ack=1' "$LOG"||
	fail "desktop-shell handheld integration exercise did not pass"
grep -aq 'desktop smoke settings once passed' "$LOG"||
	fail "settings --once did not pass"
grep -aq 'desktop smoke text-editor once passed' "$LOG"||
	fail "text-editor --once did not pass"
grep -aq 'desktop smoke calculator once passed' "$LOG"||
	fail "calculator --once did not pass"
grep -aq 'desktop smoke assistive once passed' "$LOG"||
	fail "assistive --once did not pass"
for app in abootimg acpi boot-linux uefi-dxe-load clipboard pointer-test;do
	grep -aq "desktop smoke $app once passed" "$LOG"||
		fail "$app --once did not pass"
done
grep -aq 'desktop smoke log-viewer once passed' "$LOG"||
	fail "log-viewer --once did not pass"
grep -aq 'Powering off\|tests finished, powering off' "$LOG"||
	fail "guest did not power off cleanly"
if [ "$BOOTLOGO" = 0 ]&&grep -aq 'bootlogo:' "$LOG";then
	fail "bootlogo=0 still ran the logo handover"
fi

say "PASS desktop smoke"
exit 0
