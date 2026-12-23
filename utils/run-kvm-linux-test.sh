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
if ! command -v "$QEMU" >/dev/null;then echo "QEMU not found: $QEMU (set QEMU=)" >&2;exit 2;fi
CPU="${CPU:-cortex-a53}"
CPUS="${CPUS:-4}"
GIC_VERSION="${GIC_VERSION:-2}"
DEBUG_VM="${DEBUG_VM:-0}"
DEBUG_AFTER="${DEBUG_AFTER:-0}"
# GICv2's emulated CPU interface makes nested TCG materially slower than GICv3.
# Stop as soon as acceptance completes, while allowing the observed 230s run.
TIMEOUT_SECONDS="${TIMEOUT_SECONDS:-420}"
case "$DEBUG_VM" in
	0|1);;
	*)echo 'DEBUG_VM must be 0 or 1' >&2;exit 2;;
esac
case "$DEBUG_AFTER" in
	''|*[!0-9]*)echo 'DEBUG_AFTER must be a nonnegative integer' >&2;exit 2;;
esac
case "$TIMEOUT_SECONDS" in
	''|*[!0-9]*|0)echo 'TIMEOUT_SECONDS must be a positive integer' >&2;exit 2;;
esac
case "$CPUS" in
	[1-8]);;
	*)echo 'CPUS must be between 1 and 8' >&2;exit 2;;
esac
case "$GIC_VERSION" in
	2|3);;
	*)echo 'GIC_VERSION must be 2 or 3' >&2;exit 2;;
esac
LOGDIR="$(mktemp -d "$BUILD_DIR/kvm-linux.XXXXXX")"
source "$TOPDIR/utils/qemu-test-cleanup.sh"
printf 'KVM Linux logs: %s\n' "$LOGDIR"
if [ "${PREBUILT:-0}" != 1 ];then
	build_cpu_set="$(python3 -c 'import os; print(",".join(map(str, sorted(os.sched_getaffinity(0))[:8])))')"
	taskset -c "$build_cpu_set" env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j8 \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" "$BUILD_DIR/user/ktests.stripped.elf" \
		"$BUILD_DIR/utils/kvm-linux/smp-workload.elf" >"$LOGDIR/build.log" 2>&1
fi
mkdir -p "$LOGDIR/linux/bin" "$LOGDIR/linux/dev" "$LOGDIR/linux/proc" "$LOGDIR/linux/sys"
cp "$BUILD_DIR/linux-efi-initramfs/bin/busybox" "$LOGDIR/linux/bin/busybox"
cp "$BUILD_DIR/utils/kvm-linux/smp-workload.elf" "$LOGDIR/linux/init"
chmod 755 "$LOGDIR/linux/init"
ln -s busybox "$LOGDIR/linux/bin/sh"
(cd "$LOGDIR/linux" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/linux-initramfs.cpio")
dtc -I dts -O dtb -o "$LOGDIR/guest.dtb" utils/kvm-linux/guest.dts 2>"$LOGDIR/guest-dtc.log"
initrd_size="$(stat -c %s "$LOGDIR/linux-initramfs.cpio")"
fdtput -t x "$LOGDIR/guest.dtb" /chosen linux,initrd-end 0 "$(printf '%x' "$((0x42800000+initrd_size))")"
fdtput -t s "$LOGDIR/guest.dtb" /chosen bootargs \
	"earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init panic=-1 vmm_test_cpus=$CPUS usb_gadget_functions=adb"
for ((id=1;id<CPUS;id++));do
	node="/cpus/cpu@$id"
	fdtput -c "$LOGDIR/guest.dtb" "$node"
	fdtput -t s "$LOGDIR/guest.dtb" "$node" device_type cpu
	fdtput -t s "$LOGDIR/guest.dtb" "$node" compatible arm,armv8
	fdtput -t x "$LOGDIR/guest.dtb" "$node" reg "$id"
	fdtput -t s "$LOGDIR/guest.dtb" "$node" enable-method psci
done
if [ "$GIC_VERSION" = 3 ];then
	fdtput -t s "$LOGDIR/guest.dtb" /interrupt-controller@8000000 compatible arm,gic-v3
	fdtput -t x "$LOGDIR/guest.dtb" /interrupt-controller@8000000 reg \
		0 8000000 0 10000 0 80a0000 0 "$(printf '%x' "$((CPUS*0x20000))")"
fi
mkdir -p "$LOGDIR/outer/guest"
(cd "$LOGDIR/outer" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
cp "$BUILD_DIR/user/ktests.stripped.elf" "$LOGDIR/outer/kvm-linux-test"
ln -sfn kvm-linux-test "$LOGDIR/outer/init"
cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/outer/guest/Image"
cp "$LOGDIR/linux-initramfs.cpio" "$LOGDIR/outer/guest/initramfs.cpio"
cp "$LOGDIR/guest.dtb" "$LOGDIR/outer/guest/guest.dtb"
(cd "$LOGDIR/outer" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu "$CPU" -smp 4 -m 512M
	-display none -monitor none -nic none -no-reboot -no-shutdown)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/outer.dtb" >"$LOGDIR/outer-dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/outer.dtb" "$LOGDIR/outer.dtb" 2>"$LOGDIR/outer-dtc.log"
qemu_test_register_guest "$LOGDIR/guest.pid" "$LOGDIR/guest.qmp"
pause_arguments=()
if [ "$DEBUG_VM" = 1 ];then pause_arguments=(-S);fi
"$QEMU" "${machine[@]}" -dtb "$LOGDIR/outer.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initramfs.cpio" \
	-append 'loglevel=6 rdinit=/kvm-linux-test poweroff_after_test usb_gadget_functions=adb' -serial "file:$LOGDIR/serial.log" -pidfile "$LOGDIR/guest.pid" \
	-qmp "unix:$LOGDIR/guest.qmp,server=on,wait=off" -gdb "unix:$LOGDIR/guest.gdb,server=on,wait=off" \
	"${pause_arguments[@]}" >"$LOGDIR/qemu.log" 2>&1 &
child=$!
qemu_test_register_child "$child"
vm_address=''
if [ "$DEBUG_VM" = 1 ];then
	startup=$((SECONDS+10))
	while [ ! -s "$LOGDIR/guest.pid" ]||[ ! -S "$LOGDIR/guest.gdb" ];do
		if ! kill -0 "$child" 2>/dev/null||[ "$SECONDS" -ge "$startup" ];then exit 1;fi
		sleep 0.02
	done
	timeout -s KILL 20s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
		-ex "target remote $LOGDIR/guest.gdb" -ex 'break kvm_create_cpu' -ex continue \
		-ex 'printf "VMM_OWNER=%#lx\n", vm' -ex 'delete breakpoints' -ex detach >"$LOGDIR/owner.gdb.log" 2>&1
	vm_address="$(sed -n 's/^VMM_OWNER=//p' "$LOGDIR/owner.gdb.log")"
	[ -n "$vm_address" ]
fi
started=$SECONDS
deadline=$((SECONDS+TIMEOUT_SECONDS))
while kill -0 "$child" 2>/dev/null;do
	if [ "$DEBUG_AFTER" -gt 0 ]&&[ "$((SECONDS-started))" -ge "$DEBUG_AFTER" ];then
		timeout -s KILL 15s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
			-ex "target remote $LOGDIR/guest.gdb" -ex 'source utils/kvm-linux/snapshot-gdb.py' \
			-ex "kvm-snapshot $vm_address --linux \"$BUILD_DIR/linux-efi-build/vmlinux\"" \
			-ex detach >"$LOGDIR/observe.gdb.log" 2>&1 || true
		DEBUG_AFTER=0
	fi
	if [ -f "$LOGDIR/serial.log" ];then
		if grep -aEq 'PANIC|Kernel panic|FAIL:|Unexpected kernel behavior|Linux exit|kvm-linux-test failed' "$LOGDIR/serial.log";then break;fi
		if grep -aq 'tests finished, powering off' "$LOGDIR/serial.log";then break;fi
	fi
	if [ "$SECONDS" -ge "$deadline" ];then break;fi
	sleep 0.1
done
if ! grep -aq 'KVM_LINUX_SHUTDOWN' "$LOGDIR/serial.log";then
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" -ex 'set pagination off' \
		-ex "target remote $LOGDIR/guest.gdb" -ex 'info threads' -ex 'thread apply all bt' \
		-ex 'source utils/kvm-linux/snapshot-gdb.py' \
		-ex "kvm-snapshot $vm_address --linux \"$BUILD_DIR/linux-efi-build/vmlinux\"" \
		-ex 'p/x last_crash' >"$LOGDIR/failure.gdb.log" 2>&1 || true
	tail -n 60 "$LOGDIR/serial.log"
	exit 1
fi
python3 utils/qemu-test-cleanup.py --guest "$LOGDIR/guest.pid" "$LOGDIR/guest.qmp"
wait "$child"
for marker in KVM_LINUX_USERSPACE_READY KVM_LINUX_SHELL_PASS KVM_LINUX_SMP_PASS KVM_LINUX_CONSOLE_PASS KVM_LINUX_TIMER_PASS KVM_LINUX_SHUTDOWN;do
	grep -aq "$marker" "$LOGDIR/serial.log"
done
grep -aEq 'KVM_LINUX_CONSOLE_IRQS: [1-9][0-9]* bytes[1-9][0-9]*' "$LOGDIR/serial.log"
grep -aq "KVM_LINUX_SMP_PASS: cpus$CPUS " "$LOGDIR/serial.log"
if grep -aEq 'PANIC|FAIL:|Unexpected kernel behavior|kvm-linux-test failed' "$LOGDIR/serial.log";then exit 1;fi
printf 'PASS: Linux SMP/TLB/atomics/TLS, IRQ console and PSCI shutdown (%s, %s CPUs, GIC%s)\n' "$CPU" "$CPUS" "$GIC_VERSION"
