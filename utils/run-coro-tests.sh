#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
mode=$1
shift
if [ "$mode" = pack ];then
	build=$1
	out=$2
	mkdir -p "$out/root/bin" "$out/root/lib" "$out/root/tmp" "$out/root/dev"
	cp "$build/kernel.kern" "$out/kernel.kern"
	cp "$build/user/ldso.elf" "$out/root/lib/ld.so"
	cp "$build/user/libc.so" "$build/user/libcoro.so" "$out/root/lib/"
	cp "$build/user/${3:-coro-selftest}.elf" "$out/root/bin/coro-selftest"
	(cd "$out/root"&&find . -print0|sort -z|cpio --null -o -H newc --quiet) >"$out/initramfs.cpio"
	rm -r "$out/root"
	exit
fi
[ "$mode" = run ]||exit 2
arch=$1
out=$2
args="loglevel=6 rdinit=/bin/coro-selftest poweroff_after_test usb_gadget_functions=adb"
case "$arch" in
arm64)
	vm=(qemu-system-aarch64 -machine virt,virtualization=off -accel kvm
		-cpu host -kernel "$out/kernel.kern" -initrd "$out/initramfs.cpio"
		-append "$args");;
riscv64)
	vm=(qemu-system-riscv64 -machine virt -bios default -cpu rv64
		-kernel "$out/kernel.kern" -initrd "$out/initramfs.cpio" -append "$args");;
x86_64)
	args="$args console=ttyS0"
	mkdir -p "$out/esp/EFI/BOOT"
	cp "$out/kernel.kern" "$out/esp/EFI/BOOT/BOOTX64.EFI"
	cp "$out/initramfs.cpio" "$out/esp/initramfs.cpio"
	printf '%s\n' "$args" >"$out/esp/cmdline.txt"
	cp /usr/share/edk2/x64/OVMF_VARS.4m.fd "$out/vars.fd"
	vm=(qemu-system-x86_64 -machine q35 -accel kvm -cpu host
		-drive if=pflash,format=raw,unit=0,file=/usr/share/edk2/x64/OVMF_CODE.4m.fd,readonly=on
		-drive "if=pflash,format=raw,unit=1,file=$out/vars.fd"
		-drive "file=fat:rw:$out/esp,format=raw");;
*)exit 2;;
esac
status=0
timeout "${CORO_QEMU_TIMEOUT:-180}" "${vm[@]}" -smp 2 -m 1024 -display none -no-reboot \
	-serial "file:$out/test.log" >"$out/qemu.log" 2>&1||status=$?
if [ "$status" != 0 ];then
	[ "$arch" = riscv64 ]&&[ "$status" = 124 ]||exit "$status"
fi
grep -aq 'coro context: PASS' "$out/test.log"
grep -aq 'userspace init exited with 0' "$out/test.log"
running=$(grep -a 'Command line:' "$out/test.log"|head -1|tr -d '\r')
count=0
for token in $running;do
	case "$token" in usb_gadget_functions=*)
		[ "$token" = usb_gadget_functions=adb ]||exit 1
		count=$((count+1));;
	esac
done
[ "$count" = 1 ]
if grep -aqE 'FAIL|PANIC' "$out/test.log";then exit 1;fi
echo "$arch coroutine tests passed"
