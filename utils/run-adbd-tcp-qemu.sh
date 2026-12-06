#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail

usage(){
	printf 'Usage: %s [--no-build] [--port PORT]\n\n' "${0##*/}"
	cat <<'HELP'
Boot an ARM64 AuxiliaryOS test image in QEMU with ADB on 127.0.0.1:PORT.
The host port defaults to 5555. Set ADB_KEYS to an Android public-key file
to authorize existing clients. Otherwise the launcher generates a test key.
O sets the build directory. ADBD_TCP_STATE sets the test image directory.
QEMU, QEMU_MACHINE, QEMU_ACCEL and QEMU_CPU select the emulator.
HELP
}

fail(){ echo "$*" >&2; exit 1; }

build=1
port=5555
while [ "$#" -gt 0 ];do
	case "$1" in
		--no-build)build=0;shift;;
		--port)
			[ "$#" -ge 2 ]||fail "--port requires a number"
			port=$2
			shift 2
			;;
		-h|--help)usage;exit 0;;
		*)usage >&2;exit 2;;
	esac
done
[[ "$port" =~ ^[1-9][0-9]{0,4}$ ]]&&[ "$port" -le 65535 ]||
	fail "invalid host port: $port"

topdir="$(cd "$(dirname "$0")/.."&&pwd)"
build_dir="$(realpath -m "${O:-$topdir/build-adbd-tcp}")"
state="$(realpath -m "${ADBD_TCP_STATE:-$build_dir/adbd-tcp}")"
keys="${ADB_KEYS:-}"
[ -z "$keys" ]||keys="$(realpath "$keys")"
cd "$topdir"
qemu="${QEMU:-qemu-system-aarch64}"
accel="${QEMU_ACCEL:-$("$topdir/utils/qemu-accel.sh" "$qemu")}"
cpu=cortex-a710
[ "$accel" != kvm ]||cpu=host
machine=(-machine "${QEMU_MACHINE:-virt,virtualization=off}" -accel "$accel"
	-cpu "${QEMU_CPU:-$cpu}" -m 512 -smp 2 -display none -nic none
	-device virtio-rng-pci -device "virtio-net-pci,netdev=adb")

umask 077
mkdir -p "$build_dir" "$state"
if [ "$build" = 1 ];then
	if [ ! -s "$build_dir/.config" ];then
		make O="$build_dir" ARCH=arm64 full_defconfig
	fi
	make O="$build_dir" ARCH=arm64 ADB_KEYS= -j"${JOBS:-8}" \
		"$build_dir/kernel.kern" "$build_dir/initramfs.cpio"
fi
for file in kernel.kern initramfs.cpio;do
	[ -s "$build_dir/$file" ]||fail "missing $build_dir/$file"
done

if [ -z "$keys" ];then
	if [ ! -s "$state/adbkey" ]||[ ! -s "$state/adbkey.pub" ];then
		"${ADB:-adb}" keygen "$state/adbkey"
	fi
	keys="$state/adbkey.pub"
	printf 'ADB private key: %s\n' "$state/adbkey"
fi
[ -s "$keys" ]||fail "missing or empty ADB public-key file: $keys"
python3 "$topdir/utils/validate-adb-keys.py" "$keys"
scratch="$(mktemp -d "$state/image.XXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
install -D -m 0600 "$keys" "$scratch/etc/adb/adb_keys"
chmod 0700 "$scratch/etc/adb"
image="$state/adbd-tcp-initramfs.cpio"
cat "$build_dir/initramfs.cpio" >"$scratch/initramfs.cpio"
(cd "$scratch"&&printf '%s\n' etc/adb etc/adb/adb_keys|
	cpio --create --quiet --format=newc --owner=0:0) >>"$scratch/initramfs.cpio"
mv "$scratch/initramfs.cpio" "$image"
rm -rf -- "$scratch"
trap - EXIT

dtb="$state/qemu.dtb"
"$topdir/utils/qemu-dumpdtb.sh" "$dtb" "$qemu" "${machine[@]}" \
	-netdev user,id=adb >/dev/null
printf 'ADB test initramfs: %s\nADB TCP endpoint: 127.0.0.1:%s\n' "$image" "$port"
exec "$qemu" "${machine[@]}" -no-reboot -dtb "$dtb" \
	-kernel "$build_dir/kernel.kern" -initrd "$image" \
	-netdev "user,id=adb,hostfwd=tcp:127.0.0.1:$port-10.0.2.15:5555" \
	-append 'loglevel=6 adb_tcp_port=5555 adb_tcp_interface=eth0 usb_gadget_functions=adb' \
	-serial mon:stdio
