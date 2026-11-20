#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR" || exit 1
BUILD_DIR="${O:-$TOPDIR/build-kvm}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
QEMU_CPU="${QEMU_CPU:-host}"
if [ "$QEMU_ACCEL" != kvm ];then QEMU_CPU=cortex-a710;fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
MACHINE=(-machine "$QEMU_MACHINE" -m 256M -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-display none -no-reboot -device virtio-rng-pci)
LOGDIR="$(mktemp -d "$BUILD_DIR/pkgd-tests.XXXXXX")"||exit 2
DTB="$LOGDIR/virt.dtb"

fail(){ echo "FAIL $1" >&2;exit 1; }
"$QEMU" "${MACHINE[@]}" -machine "dumpdtb=$DTB" >/dev/null 2>&1||
	fail "cannot dump device tree"
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||fail "dtc failed"

timeout 120 "$QEMU" "${MACHINE[@]}" -dtb "$DTB" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
	-append "loglevel=6 rdinit=/bin/pkgd-selftest poweroff_after_test usb_gadget_functions=adb" \
	-serial "file:$LOGDIR/selftest.log" >"$LOGDIR/selftest-qemu.log" 2>&1
grep -aqE 'pkgd selftest: [0-9]+ checks, 0 failures' "$LOGDIR/selftest.log"||
	fail "pkgd selftest"

timeout 600 "$QEMU" "${MACHINE[@]}" -dtb "$DTB" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
	-device virtio-gpu-pci,xres=1024,yres=768 -device virtio-keyboard-pci \
	-append "loglevel=6 package_test portal_test=1 usb_gadget_functions=adb" \
	-serial "file:$LOGDIR/package.log" >"$LOGDIR/package-qemu.log" 2>&1
grep -aqE 'pkgd selftest: [0-9]+ checks, 0 failures' "$LOGDIR/package.log"||
	fail "package selftest"
grep -aqE 'pkgd service selftest: [0-9]+ checks, 0 failures' "$LOGDIR/package.log"||
	fail "package service selftest"
grep -aqE 'Car admission selftest: [1-9][0-9]* checks, 0 failures' "$LOGDIR/package.log"||
	fail "Car admission selftest"
grep -aqE 'apphost window ACL: [1-9][0-9]* checks, 0 failures' "$LOGDIR/package.log"||
	fail "apphost window ACL"
grep -aqE 'ERROR: pkgd' "$LOGDIR/package.log" &&
	fail "normal package boot logs a pkgd error"
grep -aq 'hello-world package launched' "$LOGDIR/package.log"||
	fail "hello-world launch"
grep -aq 'signed apphost package install launch first-frame close passed' "$LOGDIR/package.log"||
	fail "signed apphost package launch"
grep -aq 'PASS: executing the shipped apphost reaches its identity guard' "$LOGDIR/package.log"||
	fail "apphost image exec"
for event in first-present rebuild input-enter 'close source=script-input';do
	grep -aqE " DEBUG: apphost\\[[0-9]+\\]: activity=apphost-test event=$event([[:space:]]|$)" \
		"$LOGDIR/package.log"||fail "apphost DEBUG event $event"
done
grep -aq 'game-2048 package launched' "$LOGDIR/package.log"||
	fail "2048 launch"
grep -aq 'PACKAGE_TEST_OK' "$LOGDIR/package.log"||
	fail "package end-to-end test"
! grep -aqE 'script:|game-2048: FAIL' "$LOGDIR/package.log"||
	fail "2048 script"
! grep -aqE 'PANIC|Unhandled CPU Exception|recursive exception|FAIL:' "$LOGDIR/package.log"||
	fail "fatal package-test output"

echo "PASS pkgd focused tests"
echo "logs: $LOGDIR"
