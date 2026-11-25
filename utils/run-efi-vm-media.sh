#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(cd "${O:?O must name the session build tree}" && pwd)
mode=${1:-green}
case "$mode" in red|green|revocation-red|pmu-red|breakpoint-red|debug-red);; *) exit 2;; esac
qemu=${QEMU:-qemu-system-aarch64}
cpu=${CPU:-cortex-a710}
fixture="$out/utils/efi-fixtures/vm-media.efi"
test -s "$fixture"
run=$(mktemp -d "$out/efi-vm-media.XXXXXX")
printf 'EFI VM media logs: %s\n' "$run"
mkdir -p "$run/esp" "$run/root/efi"
cp "$fixture" "$run/esp/vm-media.efi"
cp "$fixture" "$run/root/efi/vm-media.efi"
chmod 755 "$run/root/efi/vm-media.efi"
printf 'EFI VM selected boot disk\n' > "$run/esp/proof.txt"
source utils/efi-linux/gpt-esp.sh
make_gpt_esp "$run/selected.img" 64 c79659c6-1fcf-4db1-ab59-0db4db62f308 "$run/esp"
truncate -s 8M "$run/foreign.img"
cp "${VM_MEDIA_INITRAMFS:-$out/test-initramfs.cpio}" "$run/initramfs.cpio"
(cd "$run/root" && find efi -print0 | cpio --null --quiet -o -H newc) >> "$run/initramfs.cpio"
sha256sum "$run/selected.img" "$run/foreign.img" > "$run/disks-before.sha256"
machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu "$cpu" -smp 1 -m 1024M
	-display none -monitor none -nic none -no-reboot
	-drive "if=none,id=foreign,format=raw,file=$run/foreign.img"
	-device virtio-blk-device,drive=foreign
	-drive "if=none,id=selected,format=raw,file=$run/selected.img,readonly=on"
	-device virtio-blk-device,drive=selected)
"$qemu" "${machine[@]}" -machine "dumpdtb=$run/host.dtb" > "$run/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$run/host.dtb" "$run/host.dtb" 2> "$run/dtc.log"
rc=0
python3 utils/efi-linux/vm-media-console.py "$run/serial.log" "$mode" \
	"$qemu" "${machine[@]}" -dtb "$run/host.dtb" -kernel "${VM_MEDIA_KERNEL:-$out/kernel.kern}" -initrd "$run/initramfs.cpio" \
	-append 'loglevel=6 usb_gadget_functions=adb' -serial stdio || rc=$?
sha256sum -c "$run/disks-before.sha256"
exit "$rc"
