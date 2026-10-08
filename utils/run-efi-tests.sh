#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# EFI foundation and native executable regression checks in isolated QEMU VMs.

set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-$(bash utils/qemu-accel.sh "$QEMU")}"
if [ "$QEMU_ACCEL" = kvm ];then
	QEMU_CPU="${QEMU_CPU:-host}"
else
	QEMU_CPU="${QEMU_CPU:-cortex-a710}"
fi
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in
	''|*[!0-9]*)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;
esac
if [ "$BUILD_JOBS" -lt 1 ]||[ "$BUILD_JOBS" -gt 8 ];then
	echo 'BUILD_JOBS must be between 1 and 8' >&2
	exit 2
fi
mkdir -p "$BUILD_DIR"
mkdir -p "$BUILD_DIR/compiler-tmp"
export TMPDIR="$BUILD_DIR/compiler-tmp"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-tests.XXXXXX")"
printf 'EFI test logs: %s\nQEMU: accel=%s cpu=%s\n' "$LOGDIR" "$QEMU_ACCEL" "$QEMU_CPU"
build_targets=("$BUILD_DIR/utils/efi-fixtures/probe.efi" "$BUILD_DIR/utils/efi-fixtures/error.efi"
	"$BUILD_DIR/utils/efi-fixtures/fault.efi" "$BUILD_DIR/utils/efi-fixtures/hold.efi")
if [ "${SKIP_BUILD:-0}" != 1 ];then
	build_targets+=("$BUILD_DIR/kernel.kern" "$BUILD_DIR/initramfs.cpio")
fi
if ! flock "$BUILD_DIR/.agent-build.lock" make O="$BUILD_DIR" ARCH=arm64 LTO=1 -j"$BUILD_JOBS" \
	"${build_targets[@]}" >"$LOGDIR/build.log" 2>&1;then
	tail -40 "$LOGDIR/build.log"
	exit 1
fi
if [ "${SKIP_HELLO_BUILD:-0}" != 1 ];then
	if ! O="$BUILD_DIR" bash utils/build-efi-hello-world.sh >"$LOGDIR/hello-world-build.log" 2>&1;then
		tail -35 "$LOGDIR/hello-world-build.log"
		exit 1
	fi
fi
mkdir -p "$LOGDIR/initramfs"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
mkdir -p "$LOGDIR/initramfs/efi"
cp "$BUILD_DIR/utils/efi-fixtures/"{probe,error,fault,hold}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{probe,error,fault,hold}.efi
chmod 755 "$LOGDIR/initramfs/efi/HelloWorld.efi"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o -H newc --quiet >"$LOGDIR/efi-initramfs.cpio")

run_case(){
	local name="$1" cpus="$2" commandline="$3"
	local dtb="$LOGDIR/$name.dtb" log="$LOGDIR/$name.log"
	local machine=(-machine virt,virtualization=off -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU"
		-smp "$cpus" -m 256M -display none -monitor none -no-reboot -device virtio-rng-pci)
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>"$LOGDIR/$name-dtc.log"
	if ! timeout 180 "$QEMU" "${machine[@]}" -dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/efi-initramfs.cpio" \
		-append "$commandline" -serial "file:$log" >"$LOGDIR/$name-qemu.log" 2>&1;then
		tail -40 "$log" "$LOGDIR/$name-qemu.log"
		echo "FAIL: $name did not complete" >&2
		return 1
	fi
	if grep -aEq 'PANIC|FAIL:|Unhandled CPU Exception|Alloc mmu table failed|self test done: [0-9]+ passed, [1-9][0-9]* failed' "$log";then
		grep -aE 'PANIC|FAIL:|Unhandled CPU Exception|Alloc mmu table failed|self test done:' "$log"
		return 1
	fi
	grep -aq 'Powering off' "$log"
	grep -aEq 'exec self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'PE self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'pinned memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI domain self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI execution self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI native service probe passed' "$log"
	grep -aq 'UEFI Hello World!' "$log"
	printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
	grep -aE '(exec|PE|pinned memory|EFI domain|EFI execution) self test done:' "$log"
}

run_case foundation-smp1 1 'loglevel=6 driver_selftest=exec,pe,pinned,efi-domain,efi-execution kernel_only_test'
run_case foundation-smp4 4 'loglevel=6 driver_selftest=exec,pe,pinned,efi-domain,efi-execution mm_selftest kernel_only_test'
grep -aEq 'memory management self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/foundation-smp4.log"
echo 'PASS: native memory management regression'
if [ "${SKIP_USERSPACE:-0}" != 1 ];then
	run_case elf-userspace 4 'loglevel=6 driver_selftest=exec,pe,pinned,efi-domain,efi-execution poweroff_after_test'
	grep -aEq 'ktest: [1-9][0-9]* passed, 0 failed' "$LOGDIR/elf-userspace.log"
	echo 'PASS: native ELF userspace syscall and exec regression'
fi
