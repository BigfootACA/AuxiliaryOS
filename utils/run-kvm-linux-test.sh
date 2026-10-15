#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# One owned EL2 monitor running a real userspace VMM and unmodified Linux.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-$BUILD_DIR/qemu-at-build/qemu-system-aarch64}"
CPU="${CPU:-cortex-a53}"
LOGDIR="$(mktemp -d "$BUILD_DIR/kvm-linux.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'KVM Linux logs: %s\n' "$LOGDIR"
if [ "${PREBUILT:-0}" != 1 ];then
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:8])))')"
	taskset -c "$build_cpu_set" env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j8 \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/initramfs.cpio" "$BUILD_DIR/user/kvm-linux-test.stripped.elf" >"$LOGDIR/build.log" 2>&1
fi
mkdir -p "$LOGDIR/linux/bin" "$LOGDIR/linux/dev" "$LOGDIR/linux/proc" "$LOGDIR/linux/sys"
cp "$BUILD_DIR/linux-efi-initramfs/bin/busybox" "$LOGDIR/linux/bin/busybox"
cp utils/kvm-linux/init "$LOGDIR/linux/init"
chmod 755 "$LOGDIR/linux/init"
for applet in sh mount uname sleep poweroff;do ln -s busybox "$LOGDIR/linux/bin/$applet";done
(cd "$LOGDIR/linux" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/linux-initramfs.cpio")
dtc -I dts -O dtb -o "$LOGDIR/guest.dtb" utils/kvm-linux/guest.dts 2>"$LOGDIR/guest-dtc.log"
initrd_size="$(stat -c %s "$LOGDIR/linux-initramfs.cpio")"
fdtput -t x "$LOGDIR/guest.dtb" /chosen linux,initrd-end 0 "$(printf '%x' "$((0x42800000+initrd_size))")"
mkdir -p "$LOGDIR/outer/guest"
(cd "$LOGDIR/outer" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
cp "$BUILD_DIR/user/kvm-linux-test.stripped.elf" "$LOGDIR/outer/init"
cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/outer/guest/Image"
cp "$LOGDIR/linux-initramfs.cpio" "$LOGDIR/outer/guest/initramfs.cpio"
cp "$LOGDIR/guest.dtb" "$LOGDIR/outer/guest/guest.dtb"
(cd "$LOGDIR/outer" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu "$CPU" -smp 4 -m 256M
	-display none -monitor none -nic none -no-reboot -no-shutdown)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/outer.dtb" >"$LOGDIR/outer-dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/outer.dtb" "$LOGDIR/outer.dtb" 2>"$LOGDIR/outer-dtc.log"
qemu_test_register_guest "$LOGDIR/guest.pid" "$LOGDIR/guest.qmp"
"$QEMU" "${machine[@]}" -dtb "$LOGDIR/outer.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
	-append 'loglevel=6 poweroff_after_test' -serial "file:$LOGDIR/serial.log" -pidfile "$LOGDIR/guest.pid" \
	-qmp "unix:$LOGDIR/guest.qmp,server=on,wait=off" -gdb "unix:$LOGDIR/guest.gdb,server=on,wait=off" \
	>"$LOGDIR/qemu.log" 2>&1 &
child=$!
qemu_test_register_child "$child"
deadline=$((SECONDS+180))
while kill -0 "$child" 2>/dev/null;do
	if [ -f "$LOGDIR/serial.log" ];then
		if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|Linux exit|kvm-linux-test failed' "$LOGDIR/serial.log";then break;fi
		if grep -aq 'tests finished, powering off' "$LOGDIR/serial.log";then break;fi
	fi
	if [ "$SECONDS" -ge "$deadline" ];then break;fi
	sleep 0.1
done
if ! grep -aq 'KVM_LINUX_SHUTDOWN' "$LOGDIR/serial.log";then
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
		-ex "target remote $LOGDIR/guest.gdb" -ex 'info threads' -ex 'thread apply all bt' \
		-ex 'p/x last_crash' >"$LOGDIR/failure.gdb.log" 2>&1 || true
	tail -n 60 "$LOGDIR/serial.log"
	exit 1
fi
python3 utils/qemu-test-cleanup.py --guest "$LOGDIR/guest.pid" "$LOGDIR/guest.qmp"
wait "$child"
for marker in KVM_LINUX_USERSPACE_READY KVM_LINUX_SHELL_PASS KVM_LINUX_TIMER_PASS KVM_LINUX_SHUTDOWN;do
	grep -aq "$marker" "$LOGDIR/serial.log"
done
if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|kvm-linux-test failed' "$LOGDIR/serial.log";then exit 1;fi
printf 'PASS: unmodified Linux Image, userspace shell, timer and PSCI shutdown (%s)\n' "$CPU"
