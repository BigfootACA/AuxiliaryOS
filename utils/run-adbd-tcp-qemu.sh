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
QEMU, QEMU_MACHINE, QEMU_ACCEL and GUEST_QEMU_CPU select the emulator.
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
trust_key="${AUXINSTALL_TRUST_KEY:-}"
[ -z "$trust_key" ]||trust_key="$(realpath "$trust_key")"
report_key="${AUXINSTALL_REPORT_KEY:-}"
[ -z "$report_key" ]||report_key="$(realpath "$report_key")"
fixture_wrap="${AUXINSTALL_FIXTURE_WRAP:-}"
[ -z "$fixture_wrap" ]||fixture_wrap="$(realpath "$fixture_wrap")"
fixture_stage="${AUXINSTALL_FIXTURE_STAGE:-}"
[ -z "$fixture_stage" ]||fixture_stage="$(realpath "$fixture_stage")"
board_serial="${AUXINSTALL_BOARD_SERIAL:-}"
slot_suffix="${AUXINSTALL_SLOT_SUFFIX:-}"
journal="${AUXINSTALL_JOURNAL:-}"
[ -z "$journal" ]||journal="$(realpath "$journal")"
cd "$topdir"
qemu="${QEMU:-qemu-system-aarch64}"
accel="${QEMU_ACCEL:-$("$topdir/utils/qemu-accel.sh" "$qemu")}"
cpu=cortex-a710
[ "$accel" != kvm ]||cpu=host
guest_cpu="${GUEST_QEMU_CPU:-${QEMU_CPU:-}}"
unset QEMU_CPU
machine=(-machine "${QEMU_MACHINE:-virt,virtualization=off}" -accel "$accel"
	-cpu "${guest_cpu:-$cpu}" -m 512 -smp 2 -display none -nic none
	-device virtio-rng-pci -device "virtio-net-pci,netdev=adb")

umask 077
mkdir -p "$build_dir" "$state"
if [ "$build" = 1 ];then
	if [ ! -s "$build_dir/.config" ];then
		env -u QEMU_CPU make O="$build_dir" ARCH=arm64 full_defconfig
	fi
	env -u QEMU_CPU make O="$build_dir" ARCH=arm64 ADB_KEYS= -j"${JOBS:-8}" \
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
if [ -n "$trust_key" ];then
	[ "$(stat -c %s "$trust_key")" = 32 ]||fail "invalid AUXINSTALL trust key: $trust_key"
	trust_id="$(sha256sum "$trust_key"|cut -c1-16)"
fi
if [ -n "$report_key" ];then
	[ "$(stat -c %s "$report_key")" = 32 ]||fail "invalid AUXINSTALL report key: $report_key"
fi
if [ -n "$fixture_wrap" ];then
	[ "$(stat -c %s "$fixture_wrap")" = 32 ]||fail "invalid AUXINSTALL fixture wrap key: $fixture_wrap"
fi
if [ -n "$fixture_stage" ];then
	[ "$(stat -c %s "$fixture_stage")" = 32 ]||fail "invalid AUXINSTALL fixture stage key: $fixture_stage"
fi
if [ -n "$board_serial" ];then
	case "$board_serial" in *$'\n'*|*$'\r'*) fail "invalid AUXINSTALL board serial";; esac
fi
case "$slot_suffix" in ''|_a|_b);; *) fail "invalid AUXINSTALL slot suffix: $slot_suffix";; esac
scratch="$(mktemp -d "$state/image.XXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
install -D -m 0600 "$keys" "$scratch/etc/adb/adb_keys"
chmod 0700 "$scratch/etc/adb"
if [ -n "$trust_key" ];then
	install -D -m 0644 "$trust_key" "$scratch/etc/trust.d/$trust_id"
	chmod 0755 "$scratch/etc/trust.d"
fi
if [ -n "$report_key" ];then
	install -D -m 0400 "$report_key" "$scratch/etc/auxinstall/report.key"
	chmod 0700 "$scratch/etc/auxinstall"
fi
if [ -n "$board_serial" ];then
	mkdir -p "$scratch/etc/auxinstall"
	printf '%s' "$board_serial" >"$scratch/etc/auxinstall/board.serial"
	chmod 0400 "$scratch/etc/auxinstall/board.serial"
	chmod 0700 "$scratch/etc/auxinstall"
fi
if [ -n "$fixture_wrap" ];then
	install -D -m 0400 "$fixture_wrap" "$scratch/etc/auxinstall-fixture/wrap"
	chmod 0700 "$scratch/etc/auxinstall-fixture"
fi
if [ -n "$fixture_stage" ];then
	install -D -m 0400 "$fixture_stage" "$scratch/etc/auxinstall-fixture/stage"
	chmod 0700 "$scratch/etc/auxinstall-fixture"
fi
if [ -n "$journal" ];then
	install -D -m 0600 "$journal" "$scratch/var/lib/auxinstall/transaction.auxj"
	chmod 0755 "$scratch/var" "$scratch/var/lib"
	chmod 0700 "$scratch/var/lib/auxinstall"
fi
mkdir -p "$scratch/auxos_meta/auxinstall"
chmod 0700 "$scratch/auxos_meta" "$scratch/auxos_meta/auxinstall"
image="$state/adbd-tcp-initramfs.cpio"
cat "$build_dir/initramfs.cpio" >"$scratch/initramfs.cpio"
(cd "$scratch"&&{
	printf '%s\n' etc/adb etc/adb/adb_keys
	[ -z "$trust_key" ]||printf '%s\n' etc/trust.d "etc/trust.d/$trust_id"
	[ -z "$report_key" ]||printf '%s\n' etc/auxinstall etc/auxinstall/report.key
	[ -z "$board_serial" ]||printf '%s\n' etc/auxinstall etc/auxinstall/board.serial
	[ -z "$fixture_wrap" ]||printf '%s\n' etc/auxinstall-fixture etc/auxinstall-fixture/wrap
	[ -z "$fixture_stage" ]||printf '%s\n' etc/auxinstall-fixture etc/auxinstall-fixture/stage
	[ -z "$journal" ]||printf '%s\n' var var/lib var/lib/auxinstall var/lib/auxinstall/transaction.auxj
	printf '%s\n' auxos_meta auxos_meta/auxinstall
}|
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
	-append "loglevel=6 androidboot.bootdevice=pci-0000:00:04.0 adb_tcp_port=5555 adb_tcp_interface=eth0 usb_gadget_functions=adb${slot_suffix:+ androidboot.slot_suffix=$slot_suffix}" \
	-serial mon:stdio
