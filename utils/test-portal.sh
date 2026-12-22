#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
build=${O:-$top/build-codex}
qemu=${QEMU:-qemu-system-aarch64}
accel=$("$top/utils/qemu-accel.sh" "$qemu")
cpu=cortex-a710
[ "$accel" != kvm ]||cpu=host
mkdir -p "$build"
logs=$(mktemp -d "$build/portal-tests.XXXXXX")
echo "logs: $logs"
check_cmdline(){
	awk '
		/Command line: /{
			sub(/^.*Command line: /,"");gsub(/\r/,"");seen=1;count=0
			for(i=1;i<=NF;i++)if($i~/^usb_gadget_functions=/){
				count++;if($i!="usb_gadget_functions=adb")bad=1
			}
			if(count!=1)bad=1
		}
		END{exit !(seen&&!bad)}
	' "$1"
}
machine=(-machine virt,virtualization=off -accel "$accel" -cpu "$cpu" -m 512
	-smp 2 -display none -no-reboot -device virtio-rng-pci)
"$qemu" "${machine[@]}" -machine "dumpdtb=$logs/virt.dtb" >/dev/null 2>&1
dtc -I dtb -O dtb -o "$logs/virt.dtb" "$logs/virt.dtb" 2>/dev/null
cmdline='loglevel=6 usb_gadget_functions=adb rdinit=/bin/portal-selftest'
cmdline="$cmdline poweroff_after_test"
timeout 90 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" \
	-append "$cmdline" \
	-serial "file:$logs/portal.log" >"$logs/portal-qemu.log" 2>&1
if ! check_cmdline "$logs/portal.log";then
	echo "FAIL portal: running command line is not ADB-only"
	exit 1
fi
grep -E 'portal selftest: [0-9]+ checks, 0 failures' "$logs/portal.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/portal.log"
cmdline='loglevel=6 usb_gadget_functions=adb portal_test=1'
cmdline="$cmdline rdinit=/bin/portal-selftest poweroff_after_test"
timeout 90 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" \
	-append "$cmdline" \
	-serial "file:$logs/operator.log" >"$logs/operator-qemu.log" 2>&1
if ! check_cmdline "$logs/operator.log";then
	echo "FAIL operator: running command line is not ADB-only"
	exit 1
fi
grep -E 'portal selftest: [0-9]+ checks, 0 failures' "$logs/operator.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/operator.log"
cmdline='loglevel=6 usb_gadget_functions=adb driver_selftest=usb fastboot_selftest_bind=1'
cmdline="$cmdline kernel_only_test"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" \
	-append "$cmdline" \
	-serial "file:$logs/usb.log" >"$logs/usb-qemu.log" 2>&1
if ! check_cmdline "$logs/usb.log";then
	echo "FAIL usb: running command line is not ADB-only"
	exit 1
fi
grep -E 'USB self test done: [0-9]+ passed, 0 failed' "$logs/usb.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/usb.log"
cmdline='loglevel=6 usb_gadget_functions=adb driver_selftest=network'
cmdline="$cmdline kernel_only_test"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" \
	-append "$cmdline" \
	-serial "file:$logs/network.log" >"$logs/network-qemu.log" 2>&1
if ! check_cmdline "$logs/network.log";then
	echo "FAIL network: running command line is not ADB-only"
	exit 1
fi
grep 'selftest summary: 1 passed, 0 failed' "$logs/network.log"
! grep -E 'failed:|FAIL:|PANIC|Unhandled CPU Exception|selftests skipped:' "$logs/network.log"
cmdline='loglevel=6 usb_gadget_functions=adb driver_selftest=window-order-lifetime'
cmdline="$cmdline kernel_only_test"
timeout 120 "$qemu" "${machine[@]}" -dtb "$logs/virt.dtb" -kernel "$build/kernel.kern" \
	-initrd "$build/test-initramfs.cpio" \
	-append "$cmdline" \
	-serial "file:$logs/window-order.log" >"$logs/window-order-qemu.log" 2>&1
if ! check_cmdline "$logs/window-order.log";then
	echo "FAIL window-order: running command line is not ADB-only"
	exit 1
fi
grep 'ordering.*self test passed' "$logs/window-order.log"
! grep -E 'FAIL:|PANIC|Unhandled CPU Exception' "$logs/window-order.log"
