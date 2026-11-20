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
ALIAS_INDEX_KIND="${ALIAS_INDEX_KIND:-upper}"
benchmark_kind="$ALIAS_INDEX_KIND-index"
case "$ALIAS_INDEX_KIND" in
	upper)fixture_name=native-alias-index-probe;guest_name=UpperIndexBench;;
	lower)fixture_name=lower-index-probe;guest_name=LowerIndexBench;;
	sparse)fixture_name=upper-sparse-bench;guest_name=UpperSparseBench;benchmark_kind=upper-sparse;;
	*)echo 'ALIAS_INDEX_KIND must be upper, lower or sparse' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-kvm}"
case "$QEMU_ACCEL" in
	kvm)QEMU_CPU="${QEMU_CPU:-host}";;
	tcg)QEMU_CPU="${QEMU_CPU:-cortex-a710}";;
	*)echo 'QEMU_ACCEL must be kvm or tcg' >&2;exit 2;;
esac
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
mkdir -p "$BUILD_DIR/compiler-tmp"
if [ "${SKIP_BUILD:-0}" != 1 ];then
	build_cpus="$(
		python3 -c 'import os,sys; cpus=sorted(os.sched_getaffinity(0)); print(",".join(map(str,cpus[:int(sys.argv[1])])))' "$BUILD_JOBS"
	)"
	env -u QEMU_CPU taskset -c "$build_cpus" \
		env TMPDIR="$BUILD_DIR/compiler-tmp" flock "$BUILD_DIR/.agent-build.lock" \
		make O="$BUILD_DIR" ARCH=arm64 LTO=1 LDFLAGS=-flto=8 -j"$BUILD_JOBS" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" "$BUILD_DIR/utils/efi-fixtures/$fixture_name.efi"
fi
kernel="${BENCH_KERNEL:-$BUILD_DIR/kernel.kern}"
archive="${BENCH_INITRAMFS:-$BUILD_DIR/test-initramfs.cpio}"
fixture="$BUILD_DIR/utils/efi-fixtures/$fixture_name.efi"
test -s "$kernel"
test -s "$archive"
test -s "$fixture"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-upper-index.XXXXXX")"
source utils/qemu-test-cleanup.sh
printf 'EFI %s alias benchmark: %s\n' "$ALIAS_INDEX_KIND" "$LOGDIR"
sha256sum "$kernel" "$fixture" "$archive" >"$LOGDIR/artifacts.sha256"
mkdir -p "$LOGDIR/initramfs/efi"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$archive")
cp "$fixture" "$LOGDIR/initramfs/efi/$guest_name.efi"
chmod 755 "$LOGDIR/initramfs/efi/$guest_name.efi"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
machine=(-machine virt,virtualization=off,gic-version=2 -accel "$QEMU_ACCEL"
	-cpu "$GUEST_QEMU_CPU" -smp 4 -m 256M
	-display none -monitor none -no-reboot -nic none -device virtio-rng-pci -device virtio-gpu-pci,xres=320,yres=240)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
qemu_test_register_guest "$LOGDIR/qemu.pid" "$LOGDIR/qmp.sock"
python3 utils/efi-linux/upper-memory-bench-console.py --kind "$benchmark_kind" --log "$LOGDIR/serial.log" -- \
	"$QEMU" "${machine[@]}" -pidfile "$LOGDIR/qemu.pid" -dtb "$LOGDIR/dtb.dtb" -kernel "$kernel" \
	-initrd "$LOGDIR/initramfs.cpio" -append loglevel=6 -serial stdio \
	-qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" -gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off" &
controller=$!
qemu_test_register_child "$controller"
wait "$controller"
