#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:?O must name the built images}"
RUN_DIR="${VMMGR_RUN_DIR:?VMMGR_RUN_DIR must name the session run directory}"
QEMU="${QEMU:-qemu-system-aarch64}"
if ! grep -qx 'CONFIG_SELFTEST=y' "$BUILD_DIR/.config" 2>/dev/null;then
	echo "FAIL: vmmgrd runtime selftest needs a CONFIG_SELFTEST=y build in $BUILD_DIR" >&2
	exit 1
fi
mkdir -p "$RUN_DIR"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu max
	-smp "${VMMGR_CPUS:-2}" -m 512M -display none -monitor none -nic none -no-reboot)
dtb="$RUN_DIR/runtime.dtb"
log="$RUN_DIR/runtime.log"
pidfile="$RUN_DIR/runtime.pid"
qmp="$RUN_DIR/runtime.qmp"
deadline_seconds="${VMMGR_TEST_DEADLINE_SECONDS:-180}"
bash "$TOPDIR/utils/qemu-dumpdtb.sh" "$dtb" "$QEMU" "${machine[@]}" \
	>"$RUN_DIR/dumpdtb.log" 2>&1
qemu_test_register_guest "$pidfile" "$qmp"
: > "$log"
cmdline='loglevel=6 rdinit=/bin/vmmgrd-runtime-selftest poweroff_after_test'
cmdline+=' usb_gadget_functions=adb'
if [[ -n "${VMMGR_RUNTIME_CASE:-}" ]]; then
	cmdline+=" vmmgr_test_case=${VMMGR_RUNTIME_CASE}"
fi
"$QEMU" "${machine[@]}" -dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
	-initrd "$BUILD_DIR/test-initramfs.cpio" \
	-append "$cmdline" \
	-pidfile "$pidfile" -qmp "unix:$qmp,server=on,wait=off" -serial "file:$log" \
	-gdb "unix:$RUN_DIR/runtime.gdb,server=on,wait=off" \
	>"$RUN_DIR/qemu.log" 2>&1 &
child=$!
qemu_test_register_child "$child"
deadline=$((SECONDS+deadline_seconds))
while kill -0 "$child" 2>/dev/null; do
	if [ -f "$log" ] && grep -aq 'tests finished, powering off' "$log"; then break; fi
	if [ "$SECONDS" -ge "$deadline" ]; then
		echo "FAIL: vmmgrd runtime deadline; see $log"
		exit 1
	fi
	sleep 0.2
done
python3 "$TOPDIR/utils/qemu-test-cleanup.py" --guest "$pidfile" "$qmp"
wait "$child"
grep -aE 'vmmgrd runtime:|hyp:|virt-bus:|virt-vcpu:' "$log"
if grep -aEq 'PANIC|Unhandled CPU Exception|vmmgrd runtime: FAIL' "$log"; then exit 1; fi
grep -aEq 'vmmgrd runtime: [1-9][0-9]* passed, 0 failed' "$log"
