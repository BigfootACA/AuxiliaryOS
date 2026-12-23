#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
QEMU="${QEMU:-$BUILD_DIR/qemu-at-build/qemu-system-aarch64}"
if ! command -v "$QEMU" >/dev/null;then echo "QEMU not found: $QEMU (set QEMU=)" >&2;exit 2;fi
KERNEL_IMAGE="${KERNEL_IMAGE:-$BUILD_DIR/kernel.kern}"
BASE_INITRAMFS="${BASE_INITRAMFS:-$BUILD_DIR/test-initramfs.cpio}"
LOGDIR="$(mktemp -d "$BUILD_DIR/efi-map-bench.XXXXXX")"
source utils/qemu-test-cleanup.sh
printf 'EFI map benchmark logs: %s\n' "$LOGDIR"
mkdir -p "$LOGDIR/root/efi"
(cd "$LOGDIR/root" && cpio -idmu --quiet <"$BASE_INITRAMFS")
cp "$BUILD_DIR/utils/efi-fixtures/map-walk-bench.efi" "$LOGDIR/root/efi/"
chmod 755 "$LOGDIR/root/efi/map-walk-bench.efi"
(cd "$LOGDIR/root" && find . -print0 | cpio --null -o --format=newc --quiet >"$LOGDIR/initramfs.cpio")
sha256sum "$KERNEL_IMAGE" "$BASE_INITRAMFS" "$BUILD_DIR/utils/efi-fixtures/map-walk-bench.efi" >"$LOGDIR/artifacts.sha256"
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu cortex-a710 -smp 4 -m 4G
	-display none -monitor none -nic none -no-reboot -no-shutdown)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/dtb.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/dtb.dtb" "$LOGDIR/dtb.dtb" 2>"$LOGDIR/dtc.log"
qemu_test_register_guest "$LOGDIR/qemu.pid" "$LOGDIR/qmp.sock"
"$QEMU" "${machine[@]}" -dtb "$LOGDIR/dtb.dtb" -kernel "$KERNEL_IMAGE" -initrd "$LOGDIR/initramfs.cpio" -append loglevel=6 \
	-pidfile "$LOGDIR/qemu.pid" -qmp "unix:$LOGDIR/qmp.sock,server=on,wait=off" \
	-chardev "socket,id=uart,path=$LOGDIR/uart.sock,server=on,wait=on,logfile=$LOGDIR/serial.log" \
	-serial chardev:uart >"$LOGDIR/qemu.log" 2>&1 &
child=$!
qemu_test_register_child "$child"
deadline=$((SECONDS+10))
while [ ! -S "$LOGDIR/uart.sock" ];do
	if ! kill -0 "$child" 2>/dev/null||[ "$SECONDS" -ge "$deadline" ];then exit 1;fi
	sleep .02
done
python3 utils/efi-windows/catalog-console.py "$LOGDIR" --execution el1 --boot-path /efi/map-walk-bench.efi \
	--stop-desktop --no-boot-key --observe-seconds 180 >"$LOGDIR/controller.log" 2>&1
grep -aq 'EFI_MAP_BENCH_PASS' "$LOGDIR/serial.log"
if grep -aEq 'PANIC|FAIL:|Alloc mmu table failed|Unexpected kernel behavior' "$LOGDIR/serial.log";then exit 1;fi
grep -a 'EFI_MAP_BENCH_TIME:' "$LOGDIR/serial.log"
