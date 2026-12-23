#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
mode=$1
shift
if [ "$mode" = pack ];then
	build=$1
	out=$2
	program=${3:-coro-selftest}
	image=$program
	init=/bin/coro-selftest
	if [ "$program" = nettools-selftest ];then
		marker=${4:-nettools self test done:}
	elif [ "$program" = tcp-mass-stress ];then
		marker=${4:-tcp-mass-stress: 512 mutual TCP streams passed}
		init=/bin/tcp-mass-stress
	else
		marker=${4:-coro context: PASS}
	fi
	mkdir -p "$out/root/usr/bin" "$out/root/tmp" "$out/root/dev"
	ln -s usr/bin "$out/root/bin"
	cp "$build/kernel.kern" "$out/kernel.kern"
	ln -s /kifs/lib "$out/root/lib"
	cp "$build/user/$image.elf" "$out/root$init"
	if [ "$program" = nettools-selftest ]||[ "$program" = tcp-mass-stress ];then
		[ "$init" = /bin/nettools ]||cp "$build/user/nettools.elf" \
			"$out/root/bin/nettools"
		for applet in arp arping bluetoothctl bluetoothd dhcpd ftpget \
			ftpput ifconfig iperf3 ip iw nc netcat netctl netd netstat \
			nslookup ntpd ping pscan rfkill route sshd telnet telnetd tftp \
			wget whois;do ln -s nettools "$out/root/bin/$applet";done
		cp "$build/user/coro-selftest.elf" "$out/root/bin/coro-selftest-child"
	fi
	printf '%s\n' "$marker" >"$out/expected-marker"
	printf '%s\n' "$init" >"$out/init-path"
	(cd "$out/root"&&find . -print0|sort -z|cpio --null -o -H newc --quiet) >"$out/initramfs.cpio"
	rm -r "$out/root"
	exit
fi
[ "$mode" = run ]||exit 2
arch=$1
out=$2
init=/bin/coro-selftest
if [ -f "$out/init-path" ];then IFS= read -r init <"$out/init-path";fi
args="loglevel=6 rdinit=$init poweroff_after_test usb_gadget_functions=adb"
case "$arch" in
arm64)
	vm=(qemu-system-aarch64 -machine virt,virtualization=off -accel kvm
		-cpu host -kernel "$out/kernel.kern" -initrd "$out/initramfs.cpio"
		-append "$args");;
arm)
	vm=(qemu-system-arm -machine virt,virtualization=off -accel tcg -cpu cortex-a7
		-kernel "$out/kernel.kern" -initrd "$out/initramfs.cpio" -append "$args");;
riscv32|riscv64)
	vm=("qemu-system-$arch" -machine virt -bios default -cpu "rv${arch#riscv}"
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
timeout "${CORO_QEMU_TIMEOUT:-180}" "${vm[@]}" -smp "${CORO_QEMU_SMP:-2}" \
	-m "${CORO_QEMU_MEMORY:-1024}" -display none -no-reboot \
	-serial "file:$out/test.log" >"$out/qemu.log" 2>&1||status=$?
if [ "$status" != 0 ];then
	[[ "$arch" == riscv* ]]&&[ "$status" = 124 ]||exit "$status"
fi
if [ -f "$out/expected-marker" ];then
	IFS= read -r marker <"$out/expected-marker"
else
	marker='coro context: PASS'
fi
grep -Faq -- "$marker" "$out/test.log"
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
