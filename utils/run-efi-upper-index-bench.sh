#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run the same real EFI alias workload with the current or an explicit kernel.

set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in /*);; *)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
BUILD_JOBS="${BUILD_JOBS:-8}"
case "$BUILD_JOBS" in [1-8]);; *)echo 'BUILD_JOBS must be between 1 and 8' >&2;exit 2;;esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_ACCEL="${QEMU_ACCEL:-kvm}"
case "$QEMU_ACCEL" in
	kvm)QEMU_CPU="${QEMU_CPU:-host}";;
	tcg)QEMU_CPU="${QEMU_CPU:-cortex-a710}";;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
mkdir -p "$BUILD_DIR/compiler-tmp"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	build_cpus="$(
		python3 -c 'import os,sys; cpus=sorted(os.sched_getaffinity(0)); print(",".join(map(str,cpus[:int(sys.argv[1])])))' "$BUILD_JOBS"
	)"
	taskset -c "$build_cpus" env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/initramfs.cpio" "$BUILD_DIR/utils/efi-fixtures/native-alias-index-probe.efi"
fi
kernel="${BENCH_KERNEL:-$BUILD_DIR/kernel.kern}"
fixture="$BUILD_DIR/utils/efi-fixtures/native-alias-index-probe.efi"
test -s "$kernel"
test -s "$fixture"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-upper-index.XXXXXX")"
source utils/qemu-test-cleanup.sh
printf 'EFI upper alias benchmark: %s\n' "$LOGDIR"
sha256sum "$kernel" "$fixture" "$BUILD_DIR/initramfs.cpio" >"$LOGDIR/artifacts.sha256"
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/initramfs.cpio")
cp "$fixture" "$LOGDIR/initramfs/efi/UpperIndexBench.efi"
chmod 755 "$LOGDIR/initramfs/efi/UpperIndexBench.efi"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=off,gic-version=2 -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp 4 -m 256M
	-display none -monitor none -no-reboot -nic none -device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
qemu_test_register_guest "$LOGDIR/qemu.pid" "$LOGDIR/qmp.sock"
python3 utils/efi-linux/upper-memory-bench-console.py --kind upper-index --log "$LOGDIR/serial.log" -- \
	"$QEMU" "${machine[@]}" -pidfile "$LOGDIR/qemu.pid" -dtb "$LOGDIR/dtb.dtb" -kernel "$kernel" \
	-initrd "$LOGDIR/initramfs.cpio" -append loglevel=6 -serial stdio \
	-qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" -gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off" &
controller=$!
qemu_test_register_child "$controller"
wait "$controller"
