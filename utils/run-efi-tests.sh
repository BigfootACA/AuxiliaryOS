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
AUTOCONF="$BUILD_DIR/include/config/auto.conf"
[ ! -f "$AUTOCONF" ]||. "$AUTOCONF"
EDK2_DIR="${EDK2_DIR:-/home/bigfoot/code/edk2}"
export EDK2_DIR
QEMU="${QEMU:-qemu-system-aarch64}"
GIC_VERSION="${GIC_VERSION:-2}"
case "$GIC_VERSION" in
	2|3);;
	*)echo 'GIC_VERSION must be 2 or 3' >&2;exit 2;;
esac
QEMU_ACCEL="${QEMU_ACCEL:-$(bash utils/qemu-accel.sh "$QEMU")}"
if [ "$QEMU_ACCEL" = kvm ];then
	QEMU_CPU="${QEMU_CPU:-host}"
else
	QEMU_CPU="${QEMU_CPU:-cortex-a710}"
fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
DISPLAY_DEVICE="${EFI_DISPLAY_DEVICE:-virtio-gpu-pci,xres=320,yres=240}"
case "$DISPLAY_DEVICE" in
	ramfb|virtio-gpu-pci,xres=*,yres=*) ;;
	*)echo 'EFI_DISPLAY_DEVICE must be ramfb or virtio-gpu-pci,xres=W,yres=H' >&2;exit 2;;
esac
BUILD_JOBS="${BUILD_JOBS:-8}"
EFI_TEST_LOGLEVEL="${EFI_TEST_LOGLEVEL:-6}"
EFI_DEBUG_AFTER="${EFI_DEBUG_AFTER:-0}"
# EFI_SDBOOT_ONLY consumes these prebuilt artifacts; build the loader with
# utils/build-systemd-boot.sh and supply an ARM64 Linux Image plus initramfs.
SYSTEMD_BOOT_EFI="${SYSTEMD_BOOT_EFI:-}"
SYSTEMD_BOOT_SHA256_FILE="$TOPDIR/utils/systemd-boot.sha256"
if [ -n "$SYSTEMD_BOOT_EFI" ]&&[ ! -s "$SYSTEMD_BOOT_EFI" ];then
	echo "SYSTEMD_BOOT_EFI is not a readable image: $SYSTEMD_BOOT_EFI" >&2
	exit 2
fi
if [ -n "$SYSTEMD_BOOT_EFI" ];then
	sha_file="$SYSTEMD_BOOT_SHA256_FILE"
	expected_sha256="$(awk 'NR == 1 { print $1 }' "$sha_file" 2>/dev/null || true)"
	if [ "${#expected_sha256}" -ne 64 ];then
		echo "invalid systemd-boot SHA-256 file: $SYSTEMD_BOOT_SHA256_FILE" >&2
		exit 2
	fi
	actual_sha256="$(sha256sum "$SYSTEMD_BOOT_EFI" | awk '{ print $1 }')"
	if [ "$actual_sha256" != "$expected_sha256" ];then
		echo "SYSTEMD_BOOT_EFI SHA-256 mismatch: expected $expected_sha256" >&2
		echo "got $actual_sha256" >&2
		exit 1
	fi
fi
SYSTEMD_BOOT_LINUX_IMAGE="${SYSTEMD_BOOT_LINUX_IMAGE:-}"
SYSTEMD_BOOT_LINUX_INITRAMFS="${SYSTEMD_BOOT_LINUX_INITRAMFS:-}"
if [ -n "$SYSTEMD_BOOT_LINUX_IMAGE" ]&&[ ! -s "$SYSTEMD_BOOT_LINUX_IMAGE" ];then
	echo "SYSTEMD_BOOT_LINUX_IMAGE is not a readable image: $SYSTEMD_BOOT_LINUX_IMAGE" >&2
	exit 2
fi
if [ -n "$SYSTEMD_BOOT_LINUX_INITRAMFS" ]&&[ ! -s "$SYSTEMD_BOOT_LINUX_INITRAMFS" ];then
	echo "SYSTEMD_BOOT_LINUX_INITRAMFS is not readable: $SYSTEMD_BOOT_LINUX_INITRAMFS" >&2
	exit 2
fi
if [ -n "$SYSTEMD_BOOT_EFI" ]&&
	{ [ -z "$SYSTEMD_BOOT_LINUX_IMAGE" ]||[ -z "$SYSTEMD_BOOT_LINUX_INITRAMFS" ];};then
	echo 'SYSTEMD_BOOT_EFI requires a Linux image and initramfs' >&2
	exit 2
fi
case "$EFI_DEBUG_AFTER" in
	''|*[!0-9]*)echo 'EFI_DEBUG_AFTER must be a nonnegative integer' >&2;exit 2;;
esac
case "$EFI_TEST_LOGLEVEL" in
	[0-8]|255);;
	*)echo 'EFI_TEST_LOGLEVEL must be between 0 and 8, or 255' >&2;exit 2;;
esac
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
source "$TOPDIR/utils/qemu-test-cleanup.sh"
network_echo_started=0
start_network_echo(){
	[ "$network_echo_started" = 1 ]&&return 0
	local log="$LOGDIR/network-echo.log"
	python3 utils/network-echo-server.py --tcp-port 0 --udp-port 0 >"$log" 2>&1 &
	local pid=$!
	qemu_test_register_child "$pid"
	for _ in $(seq 1 100);do
		grep -aq 'network echo server ready' "$log"&&break
		kill -0 "$pid" 2>/dev/null||break
		sleep 0.05
	done
	if ! grep -aq 'network echo server ready' "$log";then
		tail -n 20 "$log" >&2
		echo 'FAIL: network echo server did not start' >&2
		exit 1
	fi
	read -r NET_TCP_PORT NET_UDP_PORT < <(
		awk '/network echo server ports/ {print $5, $6; exit}' "$log"
	)
	if [ -z "$NET_TCP_PORT" ]||[ -z "$NET_UDP_PORT" ];then
		echo 'FAIL: network echo server did not report its ports' >&2
		exit 1
	fi
	network_echo_started=1
}
fatal_pattern='PANIC|FAIL:|Unhandled CPU Exception|Alloc mmu table failed'
fatal_pattern+='|firmware memory map changed across the boot handoff'
# Any warning but those of might_sleep, which expected_atomic_sleep_warnings() goes through.
fatal_pattern+='|Unexpected kernel behavior: ([^m]|m[^i]|mi[^g])'
failure_pattern="$fatal_pattern|self test done: [0-9]+ passed, [1-9][0-9]* failed"
summary_pattern='(exec|PE|pinned memory|EFI domain|EFI execution|EFI variable|EFI event|firmware tables|EFI configuration'
summary_pattern+='|physical inventory|EFI memory map) self test done:'
summary_pattern+='|PFN metadata span self test done:'
summary_pattern+='|AVL tree self test done:|VMA index self test done:'
summary_pattern+='|EFI notification self test done:'
summary_pattern+='|EFI RTC self test done:'
summary_pattern+='|EFI watchdog self test done:'
summary_pattern+='|EFI retained runtime self test done:'
summary_pattern+='|ACPI snapshot self test done:'
summary_pattern+='|ACPI generation self test done:'
summary_pattern+='|ARM ACPI self test done:'
summary_pattern+='|EFI retained binding self test done:'
summary_pattern+='|EFI callback self test done:'
summary_pattern+='|EFI protocol open self test done:'
summary_pattern+='|EFI image self test done:'
summary_pattern+='|EFI controller self test done:'
summary_pattern+='|EFI controller concurrent self test done:'
summary_pattern+='|EFI dispatcher self test done:'
summary_pattern+='|EFI discovery self test done:'
summary_pattern+='|EFI console self test done:|tty stream self test done:'
summary_pattern+='|EFI serial self test done:'
summary_pattern+='|EFI console redirect self test done:'
summary_pattern+='|EFI RNG self test done:'
summary_pattern+='|EFI WiFi self test done:'
summary_pattern+='|EFI network self test done:'
summary_pattern+='|Crypto hash self test done:|EFI service binding self test done:|EFI Hash2 self test done:'
summary_pattern+='|Pinned protection self test done:|EFI memory attribute self test done:'
summary_pattern+='|Pinned views self test done:'
summary_pattern+='|EFI input self test done:|input stream self test done:|input self test done:|evdev self test done:'
summary_pattern+='|EFI provider ABI self test done:'
summary_pattern+='|display endpoint self test done:'
summary_pattern+='|display handoff self test done:'
summary_pattern+='|EFI display self test done:'
summary_pattern+='|EFI EDID consumer self test done:'
summary_pattern+='|EFI load source self test done:'
summary_pattern+='|PE resource self test done:|EFI HII resource self test done:'
summary_pattern+='|EFI HII database self test done:'
summary_pattern+='|EFI HII string self test done:'
summary_pattern+='|EFI HII string package self test done:'
summary_pattern+='|EFI HII image package self test done:'
summary_pattern+='|EFI HII image self test done:'
summary_pattern+='|EFI ImageEx self test done:'
summary_pattern+='|EFI HII font package self test done:'
summary_pattern+='|EFI Font rendering self test done:'
summary_pattern+='|EFI FontEx basis self test done:'
summary_pattern+='|EFI FontEx self test done:'
summary_pattern+='|EFI UnicodeCollation self test done:'
summary_pattern+='|EFI ConfigRouting self test done:'
summary_pattern+='|EFI IFR storage self test done:'
summary_pattern+='|EFI FormBrowser2 self test done:'
summary_pattern+='|UEFI FDT loader self test done:'
summary_pattern+='|EFI firmware volume self test done:'
summary_pattern+='|EFI FV2 self test done:'
summary_pattern+='|EFI extraction self test done:'
summary_pattern+='|EFI DXE self test done:'
summary_pattern+='|TE self test done:|EFI TE self test done:'
summary_pattern+='|EFI Metronome self test done:'
summary_pattern+='|EFI Timer architectural self test done:'
summary_pattern+='|EFI MP Services self test done:'
summary_pattern+='|EFI cache self test done:'
summary_pattern+='|ARM64 stage1 self test done:|EFI ARM64 CPU self test done:|EFI ARM64 native self test done:'
summary_pattern+='|EFI identity table self test done:'
summary_pattern+='|ARM64 upper mapping self test done:'
summary_pattern+='|xHCI address context self test done:'
summary_pattern+='|ARM64 memory instruction self test done:'
summary_pattern+='|ARM64 atomic instruction self test done:'
summary_pattern+='|ARM64 thread CPU self test done:|EFI ARM64 exceptions self test done:'
summary_pattern+='|ARM64 virtual PMU self test done:|EFI ARM64 PMU self test done:'
summary_pattern+='|pinned range self test done:'
summary_pattern+='|pinned cache self test done:'
summary_pattern+='|virt memory self test done:|Virtual GIC self test done:|ARM64 Stage-2 self test done:'
summary_pattern+='|EL2 private space self test done:'
summary_pattern+='|virt identity memory self test done:'
summary_pattern+='|EFI arena self test done:'
summary_pattern+='|EFI address metadata self test done:'
summary_pattern+='|EFI conventional memory self test done:'
summary_pattern+='|EFI native alias self test done:'
summary_pattern+='|FAT read cache self test done:'
summary_pattern+='|driver removal self test done:'
summary_pattern+='|EFI map capture self test done:|Physical map reserve self test done:'
summary_pattern+='|EFI filesystem self test done:|file metadata self test done:'
summary_pattern+='|EFI block self test done:|EFI protocol capacity self test done:'
summary_pattern+='|kexec core self test done:|kexec actual Linux Image header accepted:'
summary_pattern+='|native kexec core self test done:|native boot FDT self test done:'
summary_pattern+='|sysfs attribute self test done:|file read guard self test done:'

expected_atomic_sleep_warnings(){
	python3 "$TOPDIR/utils/atomic-warning-check.py" "$1" "${CONFIG_DEBUG_ATOMIC_SLEEP:-n}"
}

printf 'EFI test logs: %s\nQEMU: accel=%s cpu=%s\n' "$LOGDIR" "$QEMU_ACCEL" "$GUEST_QEMU_CPU"
build_targets=("$BUILD_DIR/utils/efi-fixtures/probe.efi" "$BUILD_DIR/utils/efi-fixtures/error.efi"
	"$BUILD_DIR/utils/efi-fixtures/fault.efi" "$BUILD_DIR/utils/efi-fixtures/hold.efi"
	"$BUILD_DIR/utils/efi-fixtures/runtime.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/args.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/rtc.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/callback.efi" "$BUILD_DIR/utils/efi-fixtures/callback-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/protocol.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/image-parent.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/image-persist.efi" "$BUILD_DIR/utils/efi-fixtures/image-consume.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/binding-parent.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/binding-holder.efi" "$BUILD_DIR/utils/efi-fixtures/binding-peer.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/dispatch-producer.efi" "$BUILD_DIR/utils/efi-fixtures/dispatch-consumer.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/dispatch-fault-producer.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/discovery-producer.efi" "$BUILD_DIR/utils/efi-fixtures/discovery-consumer.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/console-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/serial-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/console-redir-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/rng-probe.efi" "$BUILD_DIR/utils/efi-fixtures/rng-absent.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/net-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hash2-probe.efi" "$BUILD_DIR/utils/efi-fixtures/device-path-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-attribute-probe.efi" "$BUILD_DIR/utils/efi-fixtures/memory-attribute-ro-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-attribute-nx-fault.efi" "$BUILD_DIR/utils/efi-fixtures/memory-attribute-rp-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-attribute-context.efi" "$BUILD_DIR/utils/efi-fixtures/memory-attribute-context-ro-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-attribute-context-fw-fault.efi" "$BUILD_DIR/utils/efi-fixtures/memory-attribute-context-foreign-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-attribute-image-ro-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/input-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/gop-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/edid-probe.efi" "$BUILD_DIR/utils/efi-fixtures/edid-unload.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/load-source-probe.efi" "$BUILD_DIR/utils/efi-fixtures/load-source-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hii-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hii-database-probe.efi" "$BUILD_DIR/utils/efi-fixtures/hii-database-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hii-string-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hii-image-probe.efi" "$BUILD_DIR/utils/efi-fixtures/hii-image-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/hii-image-gop-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/image-ex-probe.efi" "$BUILD_DIR/utils/efi-fixtures/image-ex-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/font-package-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/font-render-probe.efi" "$BUILD_DIR/utils/efi-fixtures/font-render-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/font-ex-probe.efi" "$BUILD_DIR/utils/efi-fixtures/font-ex-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/font-ex-image-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/config-routing-probe.efi" "$BUILD_DIR/utils/efi-fixtures/config-routing-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/config-browser-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/config-routing-route-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/ifr-variable-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/form-browser-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/form-browser-callback-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/fv-sample.fv")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/fv2-probe.efi" "$BUILD_DIR/utils/efi-fixtures/fv2-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/fv-extract.fv")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/codec-reference.bin" "$BUILD_DIR/utils/efi-fixtures/codec-uefi.bin" "$BUILD_DIR/utils/efi-fixtures/codec-tiano.bin")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/extraction-probe.efi" "$BUILD_DIR/utils/efi-fixtures/extraction-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/extraction-removed.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/dxe-probe.efi" "$BUILD_DIR/utils/efi-fixtures/dxe-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/te-native.te" "$BUILD_DIR/utils/efi-fixtures/te-parent.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/metronome-probe.efi" "$BUILD_DIR/utils/efi-fixtures/metronome-hold.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/timer-arch-probe.efi" "$BUILD_DIR/utils/efi-fixtures/timer-arch-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/timer-arch-driver.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/timer-arch-peer.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/mp-probe-1.efi" "$BUILD_DIR/utils/efi-fixtures/mp-probe-4.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/mp-ready.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/cache-probe.efi" "$BUILD_DIR/utils/efi-fixtures/cache-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/mmu-probe.efi" "$BUILD_DIR/utils/efi-fixtures/mmu-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/cached-register-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/native-alias-probe.efi" "$BUILD_DIR/utils/efi-fixtures/native-alias-write-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/native-alias-index-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/native-alias-foreign-fault.efi" "$BUILD_DIR/utils/efi-fixtures/native-alias-free.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/native-alias-upper-write-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/native-alias-upper-foreign-fault.efi" "$BUILD_DIR/utils/efi-fixtures/native-alias-upper-free.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/exception-probe.efi" "$BUILD_DIR/utils/efi-fixtures/exception-vector-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/exception-return-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/pmu-probe.efi" "$BUILD_DIR/utils/efi-fixtures/pmu-fault.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/memory-growth-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/boot-exit-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/file-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/block-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/storage-passthru-probe.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/watchdog-probe.efi" "$BUILD_DIR/utils/efi-fixtures/watchdog-cancel.efi")
build_targets+=("$BUILD_DIR/utils/efi-fixtures/watchdog-bad-data.efi")
if [ "${SKIP_BUILD:-0}" != 1 ];then
	build_targets+=("$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio")
fi
if [ "${PREBUILT:-0}" != 1 ]&&! env -u QEMU_CPU \
	flock "$BUILD_DIR/.agent-build.lock" make O="$BUILD_DIR" ARCH=arm64 EDK2_DIR="$EDK2_DIR" LTO=1 -j"$BUILD_JOBS" \
	"${build_targets[@]}" >"$LOGDIR/build.log" 2>&1;then
	tail -n 40 "$LOGDIR/build.log"
	exit 1
fi
if [ "${PREBUILT:-0}" != 1 ]&&[ "${SKIP_HELLO_BUILD:-0}" != 1 ];then
	if ! env -u QEMU_CPU O="$BUILD_DIR" \
		bash utils/build-efi-hello-world.sh >"$LOGDIR/hello-world-build.log" 2>&1;then
		tail -n 35 "$LOGDIR/hello-world-build.log"
		exit 1
	fi
fi
if [ "${BUILD_ONLY:-0}" = 1 ];then exit;fi
mkdir -p "$LOGDIR/initramfs"
(cd "$LOGDIR/initramfs" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
mkdir -p "$LOGDIR/initramfs/efi"
if [ -n "$SYSTEMD_BOOT_EFI" ];then
	mkdir -p "$LOGDIR/initramfs/EFI/systemd" "$LOGDIR/initramfs/loader/entries"
	cp "$SYSTEMD_BOOT_EFI" "$LOGDIR/initramfs/EFI/systemd/systemd-bootaa64.efi"
	chmod 755 "$LOGDIR/initramfs/EFI/systemd/systemd-bootaa64.efi"
	printf '%s\n' 'default aurora.conf' 'timeout 1' 'editor no' \
		>"$LOGDIR/initramfs/loader/loader.conf"
	cp "$SYSTEMD_BOOT_LINUX_IMAGE" "$LOGDIR/initramfs/linux-image"
	cp "$SYSTEMD_BOOT_LINUX_INITRAMFS" "$LOGDIR/initramfs/linux-initramfs.cpio"
	chmod 644 "$LOGDIR/initramfs/linux-image" "$LOGDIR/initramfs/linux-initramfs.cpio"
	sdboot_options='earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init'
	sdboot_options+=' aux.sdboot=1 aux.quoted="two words"'
	sdboot_options+=' aux.utf16=名称 aux.empty=""'
	printf '%s\n' 'title Aurora loader compatibility' 'linux /linux-image' \
		'initrd /linux-initramfs.cpio' \
		"options $sdboot_options" \
		>"$LOGDIR/initramfs/loader/entries/aurora.conf"
fi
cp "$BUILD_DIR/utils/efi-fixtures/"{dxe-probe,dxe-fault}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{dxe-probe,dxe-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{te-native.te,te-parent.efi} "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{te-native.te,te-parent.efi}
cp "$BUILD_DIR/utils/efi-fixtures/"{metronome-probe,metronome-hold}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{metronome-probe,metronome-hold}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"timer-arch-{probe,fault,driver,peer}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"timer-arch-{probe,fault,driver,peer}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{mp-probe-1,mp-probe-4,mp-ready}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{mp-probe-1,mp-probe-4,mp-ready}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{probe,error,fault,hold,args,runtime,rtc,callback,callback-fault,protocol}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{watchdog-probe,watchdog-cancel,watchdog-bad-data}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{watchdog-probe,watchdog-cancel,watchdog-bad-data}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{image-parent,image-child,image-bs-driver,image-rt-driver}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{image-persist,image-consume}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{binding-parent,binding-driver}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{binding-holder,binding-peer}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{dispatch-driver,dispatch-producer,dispatch-consumer,dispatch-fault-producer}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{discovery-driver,discovery-producer,discovery-consumer}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/console-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/serial-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/console-redir-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{rng-probe,rng-absent}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{rng-probe,rng-absent}.efi
cp "$BUILD_DIR/utils/efi-fixtures/net-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/net-probe.efi"
cp "$BUILD_DIR/utils/efi-fixtures/hash2-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/device-path-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/device-path-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/hash2-probe.efi"
cp "$BUILD_DIR/utils/efi-fixtures/"memory-attribute-{probe,ro-fault,nx-fault,rp-fault}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"memory-attribute-{probe,ro-fault,nx-fault,rp-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"memory-attribute-context{,-ro-fault,-fw-fault,-foreign-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/memory-attribute-image-ro-fault.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"memory-attribute-context{,-ro-fault,-fw-fault,-foreign-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/memory-attribute-image-ro-fault.efi"
cp "$BUILD_DIR/utils/efi-fixtures/input-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/gop-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{edid-probe,edid-unload}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{load-source-probe,load-source-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{hii-probe,hii-app,hii-driver}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{hii-database-probe,hii-database-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/hii-string-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{hii-image-probe,hii-image-fault,hii-image-gop-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{image-ex-probe,image-ex-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/font-package-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{font-render-probe,font-render-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{font-ex-probe,font-ex-fault,font-ex-image-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{config-routing-probe,config-routing-fault,config-routing-route-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/config-browser-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/ifr-variable-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{form-browser-probe,form-browser-callback-probe}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{config-browser-probe,form-browser-probe,form-browser-callback-probe}.efi
cp "$BUILD_DIR/utils/efi-fixtures/fv-sample.fv" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{fv2-probe,fv2-fault}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{fv2-probe,fv2-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{extraction-probe,extraction-fault,extraction-removed}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{codec-reference.bin,codec-uefi.bin,fv-extract.fv} "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{extraction-probe,extraction-fault,extraction-removed}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{cache-probe,cache-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/"{mmu-probe,mmu-fault}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/cached-register-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/cached-register-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{mmu-probe,mmu-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{native-alias-probe,native-alias-write-fault,native-alias-foreign-fault,native-alias-free}.efi "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/native-alias-index-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/native-alias-index-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{native-alias-probe,native-alias-write-fault,native-alias-foreign-fault,native-alias-free}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{native-alias-upper-write-fault,native-alias-upper-foreign-fault,native-alias-upper-free}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{native-alias-upper-write-fault,native-alias-upper-foreign-fault,native-alias-upper-free}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{exception-probe,exception-vector-fault,exception-return-fault}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{exception-probe,exception-vector-fault,exception-return-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/"{pmu-probe,pmu-fault}.efi "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{pmu-probe,pmu-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/memory-growth-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/memory-growth-probe.efi"
cp "$BUILD_DIR/utils/efi-fixtures/boot-exit-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/boot-exit-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{cache-probe,cache-fault}.efi
cp "$BUILD_DIR/utils/efi-fixtures/file-probe.efi" "$LOGDIR/initramfs/efi/"
cp "$BUILD_DIR/utils/efi-fixtures/block-probe.efi" "$LOGDIR/initramfs/efi/"
if [ -f "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" ];then
	cp "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" "$LOGDIR/initramfs/efi/linux-image"
fi
cp "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/"{probe,error,fault,hold,args,runtime,rtc,callback,callback-fault,protocol}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{image-parent,image-child,image-bs-driver,image-rt-driver}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{image-persist,image-consume}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{binding-parent,binding-driver}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{binding-holder,binding-peer}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{dispatch-driver,dispatch-producer,dispatch-consumer,dispatch-fault-producer}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{discovery-driver,discovery-producer,discovery-consumer}.efi
chmod 755 "$LOGDIR/initramfs/efi/console-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/serial-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/console-redir-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/input-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/gop-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{edid-probe,edid-unload}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{load-source-probe,load-source-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{hii-probe,hii-app,hii-driver}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{hii-database-probe,hii-database-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/hii-string-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{hii-image-probe,hii-image-fault,hii-image-gop-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{image-ex-probe,image-ex-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/font-package-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/"{font-render-probe,font-render-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{font-ex-probe,font-ex-fault,font-ex-image-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/"{config-routing-probe,config-routing-fault,config-routing-route-fault}.efi
chmod 755 "$LOGDIR/initramfs/efi/ifr-variable-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/HelloWorld.efi"
chmod 755 "$LOGDIR/initramfs/efi/file-probe.efi"
chmod 755 "$LOGDIR/initramfs/efi/block-probe.efi"
cp "$BUILD_DIR/utils/efi-fixtures/storage-passthru-probe.efi" "$LOGDIR/initramfs/efi/"
chmod 755 "$LOGDIR/initramfs/efi/storage-passthru-probe.efi"
start_network_echo
printf '%s %s\n' "$NET_UDP_PORT" "$NET_TCP_PORT" >"$LOGDIR/initramfs/efi/net-ports"
chmod 755 "$LOGDIR/initramfs/efi/net-ports"
(cd "$LOGDIR/initramfs" && find . -print0 | cpio --null -o -H newc --quiet >"$LOGDIR/efi-initramfs.cpio")

debug_guest(){
	local name="$1" reason="${2:-failure}"
	timeout -s KILL 10s gdb -batch -nx -q "$BUILD_DIR/kernel.elf" \
		-ex 'set pagination off' -ex "target remote $LOGDIR/$name-gdb.sock" \
		-ex 'info threads' -ex 'thread apply all bt' -ex 'p/x last_crash' \
		-ex "source $TOPDIR/utils/gdb-tasks.py" -ex 'kernel-tasks' -ex detach \
		>"$LOGDIR/$name-$reason.gdb.log" 2>&1 || true
}

observe_guest(){
	local name="$1" vm_pid="$2" log="$3" qemu_log="$4" input_pid="${5:-}" input_log="${6:-}"
	local input_result=0 deadline=$((SECONDS+180))
	case "$name" in hii-popup-*) deadline=$((SECONDS+600));; esac
	local inspected=0 inspect_at=$((SECONDS+${EFI_DEBUG_AFTER:-0}))
	while kill -0 "$vm_pid" 2>/dev/null;do
		if [ "${EFI_DEBUG_AFTER:-0}" -gt 0 ]&&[ "$inspected" = 0 ]&&[ "$SECONDS" -ge "$inspect_at" ];then
			debug_guest "$name" snapshot
			inspected=1
		fi
		if grep -aEq "$failure_pattern" "$log";then
			debug_guest "$name"
			tail -n 40 "$log" "$qemu_log"
			printf 'FAIL: %s; logs retained in %s; test processes will be cleaned up\n' "$name" "$LOGDIR" >&2
			return 1
		fi
		if [ -n "$input_pid" ]&&! kill -0 "$input_pid" 2>/dev/null;then
			wait "$input_pid" || input_result=$?
			input_pid=''
			if [ "$input_result" != 0 ];then
				debug_guest "$name"
				tail -n 20 "$input_log"
				printf 'FAIL: %s console control; logs retained in %s\n' "$name" "$LOGDIR" >&2
				return 1
			fi
		fi
		if [ "$SECONDS" -ge "$deadline" ];then
			debug_guest "$name"
			printf 'INCOMPLETE: %s observation ended; logs retained in %s; test processes will be cleaned up\n' "$name" "$LOGDIR" >&2
			return 2
		fi
		sleep 0.1
	done
	if [ -n "$input_pid" ];then wait "$input_pid" || input_result=$?;fi
	if [ "$input_result" != 0 ];then
		tail -n 20 "$input_log"
		return 1
	fi
}

run_case(){
	local name="$1" cpus="$2" commandline="$3"
	local checks="${4:-foundation}"
	commandline="$commandline usb_gadget_functions=adb"
	local dtb="$LOGDIR/$name.dtb" log="$LOGDIR/$name.log"
	local uart="$LOGDIR/$name-uart.sock" vm_pid input_pid=''
	local qmp="$LOGDIR/$name-qmp.sock" pidfile="$LOGDIR/$name.pid"
	local memory=512M
	if [ "$checks" = xhci ];then memory=4G;fi
	local virtualization=off
	if [ "$checks" = rng ]&&[ "${EFI_RNG_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = hash2 ]&&[ "${EFI_HASH2_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = fv2 ]&&[ "${EFI_FV2_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = extraction ]&&[ "${EFI_EXTRACTION_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = dxe ]&&[ "${EFI_DXE_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = te ]&&[ "${EFI_TE_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = metronome ]&&[ "${EFI_METRONOME_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = timer_arch ]&&[ "${EFI_TIMER_ARCH_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = memory_attribute ]&&[ "${EFI_MEMORY_ATTRIBUTE_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	if [ "$checks" = hii_popup ]&&[ "${EFI_HII_POPUP_NATIVE_EL1:-0}" = 1 ];then virtualization=on;fi
	local machine=(-machine "virt,virtualization=$virtualization,gic-version=$GIC_VERSION"
		-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
		-smp "$cpus" -m "$memory" -display none -monitor none -no-reboot)
	if [ "$checks" != rng ]||[ "${EFI_RNG_NO_SOURCE:-0}" != 1 ];then machine+=(-device virtio-rng-pci);fi
	machine+=(-device virtio-keyboard-pci,id=efi_keyboard -device virtio-mouse-pci,id=efi_mouse -device virtio-tablet-pci,id=efi_tablet
		-device "$DISPLAY_DEVICE")
	if [ "$checks" = xhci ];then machine+=(-device qemu-xhci -device usb-kbd -device usb-tablet);fi
	if [ "$checks" = storage_passthru ];then
		machine+=(-device virtio-scsi-pci,id=efi-scsi
			-drive "if=none,id=efi-scsi-disk,file=$LOGDIR/efi-scsi.img,format=raw,readonly=on"
			-device scsi-hd,drive=efi-scsi-disk
			-drive "if=none,id=efi-nvme-disk,file=$LOGDIR/efi-nvme.img,format=raw,readonly=on"
			-device nvme,id=efi-nvme,serial=efi-test
			-device nvme-ns,drive=efi-nvme-disk,nsid=1)
	fi
	if [ "$checks" = foundation ]||[ "$checks" = net ];then
		start_network_echo
		machine+=(-netdev user,id=efi-net -device virtio-net-pci,netdev=efi-net,mac=52:54:00:12:34:56)
	fi
	local redir_args=()
	if [ "$checks" = redir ];then
		redir_args=(-chardev "socket,id=efi_uart2,path=$LOGDIR/$name-uart2.sock,server=on,wait=off,logfile=$LOGDIR/$name-uart2.log"
			-serial chardev:efi_uart2
			-chardev "socket,id=efi_uart3,path=$LOGDIR/$name-uart3.sock,server=on,wait=off,logfile=$LOGDIR/$name-uart3.log"
			-device pci-serial,chardev=efi_uart3)
	fi
	if [ "$checks" = redir ];then
		"$QEMU" "${machine[@]}" -serial null -serial null -machine "dumpdtb=$dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	else
		"$QEMU" "${machine[@]}" -machine "dumpdtb=$dtb" >"$LOGDIR/$name-dtb.log" 2>&1
	fi
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>"$LOGDIR/$name-dtc.log"
	qemu_test_register_guest "$pidfile" "$qmp"
	"$QEMU" "${machine[@]}" -dtb "$dtb" -daemonize -pidfile "$pidfile" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/efi-initramfs.cpio" \
		-append "$commandline" -chardev "socket,id=efi_uart,path=$uart,server=on,wait=off,logfile=$log" \
		-serial chardev:efi_uart "${redir_args[@]}" -qmp "unix:$qmp,server=on,wait=off" \
		-gdb "unix:$LOGDIR/$name-gdb.sock,server=on,wait=off" >"$LOGDIR/$name-qemu.log" 2>&1
	vm_pid="$(<"$pidfile")"
	if [ "$checks" = foundation ]||[ "$checks" = display ];then
		display_input=''
		if [ "$checks" = display ];then display_input=--display-only;fi
		python3 utils/efi-console-input.py --socket "$uart" --qmp "$qmp" --log "$log" --pid "$vm_pid" $display_input >"$LOGDIR/$name-console-input.log" 2>&1 &
		input_pid=$!
		qemu_test_register_child "$input_pid"
	fi
	if [ "$checks" = form_browser ];then
		python3 utils/efi-console-input.py --socket "$uart" --qmp "$qmp" --log "$log" --pid "$vm_pid" --form-browser-only >"$LOGDIR/$name-console-input.log" 2>&1 &
		input_pid=$!
		qemu_test_register_child "$input_pid"
	fi
	if [ "$checks" = hii_popup ];then
		python3 utils/efi-console-input.py --socket "$uart" --qmp "$qmp" \
			--log "$log" --pid "$vm_pid" --hii-popup-only \
			>"$LOGDIR/$name-console-input.log" 2>&1 &
		input_pid=$!
		qemu_test_register_child "$input_pid"
	fi
	if [ "$checks" = xhci ];then
		python3 utils/efi-windows/xhci-console.py --socket "$uart" --log "$log" --pid "$vm_pid" >"$LOGDIR/$name-console-input.log" 2>&1 &
		input_pid=$!
		qemu_test_register_child "$input_pid"
	fi
	if [ "$checks" = redir ];then
		python3 utils/efi-console-redirect.py --main-log "$log" --uart-log "$LOGDIR/$name-uart2.log" \
			--socket "$LOGDIR/$name-uart2.sock" --pid "$vm_pid" >"$LOGDIR/$name-console-input.log" 2>&1 &
		input_pid=$!
		qemu_test_register_child "$input_pid"
	fi
	observe_guest "$name" "$vm_pid" "$log" "$LOGDIR/$name-qemu.log" "$input_pid" "$LOGDIR/$name-console-input.log"
	if ! expected_atomic_sleep_warnings "$log" >"$LOGDIR/$name-atomic-warning-check.log" 2>&1;then
		echo "FAIL: $name: atomic warning matcher"
		cat "$LOGDIR/$name-atomic-warning-check.log"
		return 1
	fi
	if grep -aEq "$failure_pattern" "$log";then
		grep -aE "$fatal_pattern|self test done:" "$log"
		return 1
	fi
	if [ "$checks" = sdboot ];then
		grep -aEq 'Powering off|reboot: Power down' "$log"
	else
		grep -aq 'Powering off' "$log"
	fi
	if [ "$checks" = storage_passthru ];then
		grep -aEq 'EFI storage pass-through self test done: 1 passed, 0 failed' "$log"
		grep -aq 'EFI storage pass-through probe passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI storage pass-through (probe passed|self test done:)' "$log"
		return
	fi
	if [ "$checks" = redir ];then
		local uart2log="$LOGDIR/$name-uart2.log" uart3log="$LOGDIR/$name-uart3.log"
		local redir_count
		redir_count=$(sed -nE 's/.*EFI console redirect self test done: ([0-9]+) passed, 0 failed.*/\1/p' "$log")
		test "${redir_count:-0}" -ge 85
		grep -aq 'REDIR-STDOUT-MARK' "$log"
		grep -aq 'REDIR-ECHO redir' "$log"
		grep -aq 'REDIR-APP READY' "$log"
		grep -aq 'REDIR-APP ECHO echo42' "$log"
		grep -aq 'REDIR-APP PASS' "$log"
		grep -aq 'REDIR-ISOLATION-MARK' "$log"
		grep -aq 'REDIR-RESTORE-MARK' "$log"
		grep -aq 'REDIR-POST-REMOVE-OK' "$log"
		if grep -aq 'EFI console redirect stderr port ns16550' "$log";then
			grep -aq 'REDIR-STDERR-MARK' "$uart3log"
			! grep -aq 'REDIR-STDERR-MARK' "$uart2log"
		else
			grep -aq 'REDIR-STDERR-MARK' "$uart2log"
		fi
		! grep -aqE 'REDIR-RESTORE-MARK|REDIR-ISOLATION-MARK' "$uart2log"
		! grep -aq 'REDIR-POST-REMOVE-OK' "$uart2log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI console redirect (self test done|stderr port)' "$log"
		return
	fi
	if [ "$checks" = arena ];then
		grep -aEq 'EFI arena self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI arena cross-arena loader scan passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI arena (cross-arena loader scan passed|self test done:)' "$log"
		return
	fi
	if [ "$checks" = timer_arch ];then
		grep -aEq 'EFI Timer architectural self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI Timer periodic and software IRQs, masks and producer lifetime passed' "$log"
		if [ "${EFI_TIMER_ARCH_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI Timer native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI Timer.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = handoff ];then
		grep -aEq 'scheduler handoff self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'scheduler handoff self test done:' "$log"
		return
	fi
	if [ "$checks" = display ];then
		grep -aEq 'display endpoint self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'display handoff self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI display self test done: [1-9][0-9]* passed, 0 failed' "$log"
		if [ "$DISPLAY_DEVICE" != ramfb ];then
			grep -aEq 'EFI EDID consumer self test done: [1-9][0-9]* passed, 0 failed' "$log"
		fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE '(display endpoint|display handoff|EFI display|EFI EDID consumer) self test done:' "$log"
		return
	fi
	if [ "$checks" = font_image ];then
		grep -aEq 'EFI ImageEx self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI Font rendering self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI FontEx self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE '(EFI ImageEx|EFI Font rendering|EFI FontEx) self test done:' "$log"
		return
	fi
	if [ "$checks" = execution ];then
		grep -aEq 'EFI execution self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI boot exit validation and cancellation probe passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI execution self test done:' "$log"
		return
	fi
	if [ "$checks" = fdt_loader ];then
		grep -aEq 'UEFI FDT loader self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'UEFI FDT loader self test done:' "$log"
		return
	fi
	if [ "$checks" = display_handoff ];then
		grep -aEq 'display handoff self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'display handoff self test done:' "$log"
		return
	fi
	if [ "$checks" = metronome ];then
		grep -aEq 'EFI Metronome self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI Metronome calibrated waits and mutable methods passed' "$log"
		if [ "${EFI_METRONOME_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI Metronome native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI (Metronome|Stall).*' "$log"
		return
	fi
	if [ "$checks" = mp ];then
		grep -aEq 'EFI MP Services self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq "EFI MP Services probe passed: $cpus processor" "$log"
		grep -aq 'EFI MP Services ReadyToBoot restriction passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI MP Services (probe passed|ReadyToBoot restriction passed|self test done:)' "$log"
		return
	fi
	if [ "$checks" = te ];then
		grep -aEq 'TE self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI TE self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI DXE self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI TE native relocation and page geometry passed' "$log"
		grep -aq 'EFI TE buffer LoadImage and StartImage passed' "$log"
		grep -aq 'EFI DXE Services, GCD and real dependency dispatch passed' "$log"
		if [ "${EFI_TE_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI TE native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE '(TE|EFI DXE).*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = dxe ];then
		grep -aEq 'EFI DXE self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI DXE Services, GCD and real dependency dispatch passed' "$log"
		if [ "${EFI_DXE_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI DXE native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI DXE.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = form_browser ];then
		grep -aEq 'EFI IFR storage self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI IFR variable storage probe passed' "$log"
		grep -aq 'PASS: EFI FormBrowser2 edit ready (acknowledged QMP input)' "$LOGDIR/$name-console-input.log"
		grep -aq 'PASS: EFI FormBrowser2 defaults ready (acknowledged QMP input)' "$LOGDIR/$name-console-input.log"
		grep -aq 'PASS: EFI FormBrowser2 cancel ready (acknowledged QMP input)' "$LOGDIR/$name-console-input.log"
		printf 'PASS: %s (%s, %s vCPUs, QMP keyboard)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI IFR storage self test done:|EFI IFR variable storage probe passed' "$log"
		grep -aE 'EFI FormBrowser2 (edit|defaults) ready' "$LOGDIR/$name-console-input.log"
		return
	fi
	if [ "$checks" = hii_popup ];then
		local popup_input_log="$LOGDIR/$name-console-input.log"
		grep -aEq 'EFI HII popup self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI HII popup flow passed' "$log"
		grep -aq 'EFI HII popup stale passed' "$log"
		grep -aq 'EFI HII popup bottom passed' "$log"
		grep -aq 'EFI HII popup tpl passed' "$log"
		grep -aq 'EFI HII popup changing flow passed' "$log"
		grep -aq 'EFI HII form browser overflow passed' "$log"
		grep -aq 'EFI HII form browser worker retry passed' "$log"
		grep -aq 'EFI HII popup idle passed' "$log"
		grep -aq 'EFI HII form browser idle passed' "$log"
		grep -aEq 'EFI HII (popup|form browser) idle context switches: [0-9]+' "$log"
		grep -aq 'EFI HII keyword no-config flow passed' "$log"
		grep -aq 'EFI HII keyword unsupported flow passed' "$log"
		grep -aq 'EFI HII keyword wildcard flow passed' "$log"
		grep -aq 'EFI HII keyword frozen flow passed' "$log"
		[ "$(grep -ao 'Information: Navigate Message' "$log" | wc -l)" -eq 1 ]
		grep -aq 'Information: Popup Message' "$log"
		grep -aq 'Information: Overflow Message' "$log"
		grep -aq 'Information: Stale Message' "$log"
		grep -aq 'Information: Bottom Message' "$log"
		grep -aq 'Warning: Popup Message' "$log"
		grep -aq 'Error: Popup Message' "$log"
		grep -aq 'EFI HII popup: keyboard queue overflow' "$log"
		grep -aq 'EFI HII form browser: keyboard queue overflow' "$log"
		grep -aq 'EFI HII popup: failed to draw popup' "$log"
		LC_ALL=C grep -aq $'\xe2\x96\xba' "$log"
		if LC_ALL=C grep -aq $'\xe2\x96\xb6' "$log";then
			echo 'unexpected U+25B6 popup marker' >&2
			return 1
		fi
		grep -aq 'PASS: EFI HII popup OK ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup cancel ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup yes ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup yes-no-cancel ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup esc ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup esc no-cancel ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup o ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup stale ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup stale arrived (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup stale passed (0 UART bytes)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup nav ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup nav done (0 UART bytes)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup bottom ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup bottom passed (0 UART bytes)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup bottom ANSI option rows=1 highlight=Yes,Cancel,No' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup null ready (0 UART bytes)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup null passed (0 UART bytes)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup changing form ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup changing ready (acknowledged QMP input)' "$popup_input_log"
		grep -aq 'PASS: EFI HII popup changing closed (acknowledged QMP input)' "$popup_input_log"
		printf 'PASS: %s (%s, %s vCPUs, QMP keyboard)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI HII popup self test done:|EFI HII popup (changing )?flow passed|EFI HII form browser overflow passed|' "$log"
		grep -aE 'EFI HII keyword (no-config|unsupported|wildcard|frozen) flow passed|EFI HII (popup|form browser) idle context switches:' "$log"
		return
	fi
	if [ "$checks" = memory_attribute ];then
		grep -aEq 'Pinned protection self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'Pinned views self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI memory attribute self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI memory attribute permissions and native ABI probe passed' "$log"
		grep -aq 'EFI firmware attributes and caller-owned MMU context probe passed' "$log"
		if [ "${EFI_MEMORY_ATTRIBUTE_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI memory attribute native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'Pinned (protection|views) self test done:|EFI (memory attribute|firmware attributes).*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = extraction ];then
		grep -aEq 'EFI extraction self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI extraction protocols and resident callbacks passed' "$log"
		grep -aq 'EFI extraction concurrent volume removal passed' "$log"
		if [ "${EFI_EXTRACTION_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI extraction native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI extraction.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = fv2 ];then
		grep -aEq 'EFI FV2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI FV2 standard protocol and image-source probe passed' "$log"
		if [ "${EFI_FV2_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI FV2 native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI FV2.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = hash2 ];then
		grep -aEq 'Crypto hash self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI service binding self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI Hash2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI Hash2 standard ABI and service binding probe passed' "$log"
		if [ "${EFI_HASH2_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI Hash2 native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'Crypto hash self test done:|EFI service binding self test done:|EFI Hash2.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = rng ];then
		grep -aEq 'EFI RNG self test done: [1-9][0-9]* passed, 0 failed' "$log"
		if [ "${EFI_RNG_NO_SOURCE:-0}" = 1 ];then
			grep -aq 'EFI RNG absent-source probe passed' "$log"
		else grep -aq 'EFI RNG raw-source and standard ABI probe passed' "$log";fi
		if [ "${EFI_RNG_NATIVE_EL1:-0}" = 1 ];then grep -aq 'EFI RNG native execution: el1' "$log";fi
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI RNG.*(passed|self test done:|native execution:)' "$log"
		return
	fi
	if [ "$checks" = sdboot ];then
		grep -aq 'Boot in ' "$log"
		grep -aq 'Kernel command line:.*aux.sdboot=1' "$log"
		grep -aFq -- 'aux.quoted="two words"' "$log"
		grep -aFq -- 'aux.utf16=名称' "$log"
		grep -aFq -- 'aux.empty=""' "$log"
		grep -aq 'systemd-boot Linux command line passed' "$log"
		grep -aq 'systemd-boot Linux EFI handoff passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'Boot in |Kernel command line:.*aux.sdboot=1' "$log"
		grep -aE 'systemd-boot Linux .* passed' "$log"
		return
	fi
	if [ "$checks" = wifi ];then
		grep -aEq 'EFI WiFi self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI WiFi self test done:' "$log"
		return
	fi
	if [ "$checks" = net ];then
		grep -aEq 'EFI network self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI network probe passed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'EFI network (probe passed|self test done:)' "$log"
		return
	fi
	if [ "$checks" = atomic ];then
		grep -aEq 'ARM64 atomic instruction self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE "$summary_pattern" "$log"
		return
	fi
	if [ "$checks" = watchdog ];then
		grep -aEq 'EFI watchdog self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq 'EFI watchdog cancellation probe passed' "$log"
		[ "$(grep -ac "watchdog expired: code 0x10001.*'native-watchdog'" "$log")" = 2 ]
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE "$summary_pattern" "$log"
		return
	fi
	if [ "$checks" = cpu ];then
		grep -aEq 'EFI ARM64 CPU self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI ARM64 native self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI ARM64 exceptions self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE "$summary_pattern" "$log"
		return
	fi
	if [ "$checks" = upper ];then
		grep -aEq 'ARM64 upper mapping self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'EFI native alias self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'pinned memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE "$summary_pattern" "$log"
		return
	fi
	if [ "$checks" = xhci ];then
		grep -aEq 'xHCI address context self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aEq 'xHCI bounce self test done: [1-9][0-9]* passed, 0 failed' "$log"
		grep -aq '^EFI-XHCI-INIT-PASS' "$log"
		grep -aq 'USB HID boot keyboard ready' "$log"
		grep -aq 'QEMU USB tablet ready' "$log"
		printf 'PASS: %s (%s, %s vCPUs, actual xHCI/USB and init in4GiB)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'xHCI (address context|bounce) self test done:|^EFI-XHCI-INIT-PASS' "$log"
		return
	fi
	if [ "$checks" = hub ];then
		grep -aEq 'USB Hub handoff self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'USB Hub handoff self test done:' "$log"
		return
	fi
	if [ "$checks" = usb_lifecycle ];then
		grep -aEq 'USB lifecycle handoff self test done: [1-9][0-9]* passed, 0 failed' "$log"
		printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
		grep -aE 'USB lifecycle handoff self test done:' "$log"
		return
	fi
	grep -aEq 'exec self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'PE self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'pinned memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'kexec core self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'native kexec core self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'native boot FDT self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'sysfs attribute self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'file read guard self test done: [1-9][0-9]* passed, 0 failed' "$log"
	if [ -f "$LOGDIR/initramfs/efi/linux-image" ];then
		grep -aq 'kexec actual Linux Image header accepted:' "$log"
	fi
	grep -aEq 'EFI domain self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI execution self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'firmware tables self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ACPI snapshot self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ACPI generation self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM ACPI self test done: [1-9][0-9]* passed, 0 failed' "$log"
	if command -v iasl >/dev/null 2>&1;then
		aml_graph_args=()
		if [ -f "$LOGDIR/acpi-kernel.json" ];then aml_graph_args=(--graph "$LOGDIR");fi
		python3 utils/check-acpi-aml.py --log "$log" --output "$LOGDIR/$name-aml" "${aml_graph_args[@]}"
	fi
	if [ -f "$LOGDIR/acpi-case.json" ];then
		python3 utils/efi-windows/acpi-check.py --input "$LOGDIR" --output "$LOGDIR/$name-acpi-report.json"
	fi
	grep -aEq 'EFI configuration self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'physical inventory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'PFN metadata span self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'pinned cache self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'virt memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM64 Stage-2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI memory map self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI path protocol self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI management self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI variable self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI RNG self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI network self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI network probe passed' "$log"
	grep -aEq 'Crypto hash self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI service binding self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI Hash2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'Pinned protection self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'Pinned views self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI memory attribute self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI event self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI notification self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI RTC self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI retained runtime self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI retained binding self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI RTC service probe passed' "$log"
	grep -aEq 'EFI callback self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI callback service probe passed' "$log"
	grep -aEq 'EFI protocol open self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI protocol service probe passed' "$log"
	grep -aEq 'EFI image self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI image service probe passed' "$log"
	grep -aq 'EFI persistent image producer passed' "$log"
	grep -aq 'EFI persistent image consumer passed' "$log"
	grep -aEq 'EFI controller self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI DriverBinding service probe passed' "$log"
	grep -aEq 'EFI controller concurrent self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI concurrent binding holder passed' "$log"
	grep -aq 'EFI concurrent binding peer passed' "$log"
	grep -aEq 'EFI dispatcher self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI resident dispatch producer passed' "$log"
	grep -aq 'EFI resident dispatch consumer passed' "$log"
	grep -aEq 'EFI discovery self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI discovery producer passed' "$log"
	grep -aq 'EFI discovery consumer passed' "$log"
	grep -aEq 'EFI console self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'tty stream self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'driver removal self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI map capture self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'Physical map reserve self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI console service probe passed' "$log"
	grep -aEq 'EFI serial self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI serial service probe passed' "$log"
	grep -aEq 'EFI input self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI provider ABI self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'display endpoint self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI display self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI EDID consumer self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI load source self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'PE resource self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI HII resource self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI HII database self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI HII database probe passed' "$log"
	grep -aEq 'EFI HII string self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI HII string probe passed' "$log"
	grep -aEq 'EFI HII string package self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI HII image package self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI HII image self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI HII image probe passed' "$log"
	grep -aEq 'EFI ImageEx self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI ImageEx and decoder probe passed' "$log"
	grep -aEq 'EFI HII font package self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI font package native probe passed' "$log"
	grep -aEq 'EFI UnicodeCollation self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI Font rendering self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI Font rendering probe passed' "$log"
	grep -aEq 'EFI FontEx basis self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI FontEx self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI FontEx and generator probe passed' "$log"
	grep -aEq 'EFI ConfigRouting self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI ConfigRouting and access probe passed' "$log"
	grep -aEq 'EFI IFR storage self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI IFR variable storage probe passed' "$log"
	grep -aEq 'EFI firmware volume self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI firmware volume extracted application passed' "$log"
	grep -aEq 'EFI FV2 self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI FV2 standard protocol and image-source probe passed' "$log"
	grep -aEq 'EFI extraction self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI extraction protocols and resident callbacks passed' "$log"
	grep -aq 'EFI extraction concurrent volume removal passed' "$log"
	grep -aEq 'EFI DXE self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI DXE Services, GCD and real dependency dispatch passed' "$log"
	grep -aEq 'TE self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI TE self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI TE buffer LoadImage and StartImage passed' "$log"
	grep -aEq 'EFI Metronome self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI Metronome calibrated waits and mutable methods passed' "$log"
	grep -aEq 'EFI Timer architectural self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI Timer periodic and software IRQs, masks and producer lifetime passed' "$log"
	grep -aEq 'EFI cache self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM64 stage1 self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'ARM64 memory instruction self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI ARM64 CPU self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI identity table self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI ARM64 native self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI native alias self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI cached privilege instructions retained before TLBI and replaced after TLBI' "$log"
	grep -aq 'EFI logical EL1 MMU and ownership probe passed' "$log"
	grep -aEq 'ARM64 thread CPU self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI ARM64 exceptions self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI thread registers and recovered exception vectors passed' "$log"
	grep -aEq 'ARM64 virtual PMU self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI ARM64 PMU self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI isolated virtual PMU counter and controls passed' "$log"
	grep -aEq 'pinned range self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI arena self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI address metadata self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI conventional memory self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI large allocation and memory services passed' "$log"
	grep -aEq 'FAT read cache self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI cache maintenance and JIT probe passed' "$log"
	grep -aq 'EFI boot exit validation and cancellation probe passed' "$log"
	grep -aq 'EFI HII image resource probe passed' "$log"
	grep -aq 'EFI protocol image source probe passed' "$log"
	grep -aq 'EFI GOP framebuffer service probe passed' "$log"
	grep -aq 'EFI physical input service probe passed' "$log"
	grep -aEq 'input stream self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'input self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'evdev self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI filesystem self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI filesystem service probe passed' "$log"
	grep -aEq 'file metadata self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aEq 'EFI block self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI block service probe passed' "$log"
	grep -aEq 'EFI protocol capacity self test done: [1-9][0-9]* passed, 0 failed' "$log"
	grep -aq 'EFI_STATUS=0x8000000000000009 valid=1 exit=1' "$log"
	grep -aq 'EFI native service probe passed' "$log"
	grep -aq 'EFI runtime service probe passed' "$log"
	grep -aq 'UEFI Hello World!' "$log"
	printf 'PASS: %s (%s, %s vCPUs)\n' "$name" "$QEMU_ACCEL" "$cpus"
	grep -aE "$summary_pattern" "$log"
}

selectors='cmdline,exec,pe,pinned,efi-domain,efi-execution,firmware-tables,acpi,acpi-generation,acpi-arm,efi-config,mm-inventory'
selectors+=',avltree,vma-index'
selectors+=',mm-pfn-span,efi-map,efi-path-protocol'
selectors+=',efi-management,efi-variable,efi-event'
selectors+=',uefi-fdt-loader'
selectors+=',efi-notify'
selectors+=',efi-rtc'
selectors+=',efi-retained'
selectors+=',efi-binding'
selectors+=',efi-callback'
selectors+=',efi-protocol-open'
selectors+=',efi-image'
selectors+=',efi-controller'
selectors+=',efi-controller-concurrent'
selectors+=',efi-dispatcher'
selectors+=',efi-discovery'
selectors+=',efi-console,efi-console-input,tty-stream'
selectors+=',efi-serial'
selectors+=',efi-console-redirect'
selectors+=',efi-rng'
selectors+=',efi-net'
selectors+=',crypto-hash,efi-service-binding,efi-hash2'
selectors+=',pinned-protection,pinned-views,efi-memory-attribute'
selectors+=',input,input-stream,evdev,efi-input'
selectors+=',efi-provider-abi'
selectors+=',display-handoff'
selectors+=',display-endpoint'
selectors+=',display-handoff'
selectors+=',efi-display'
selectors+=',efi-edid-consumer'
selectors+=',efi-load-source'
selectors+=',pe-resource,efi-hii-resource'
selectors+=',efi-hii-database'
selectors+=',efi-hii-string'
selectors+=',efi-hii-string-packages'
selectors+=',efi-hii-image-packages'
selectors+=',efi-hii-image'
selectors+=',efi-image-ex'
selectors+=',efi-hii-font-packages'
selectors+=',efi-unicode-collation'
selectors+=',efi-font-render'
selectors+=',efi-font-ex-basis'
selectors+=',efi-font-ex'
selectors+=',efi-config-routing'
selectors+=',efi-configaccess'
selectors+=',efi-hii-popup'
selectors+=',efi-ifr-storage'
selectors+=',efi-firmware'
selectors+=',efi-fv2'
selectors+=',efi-extraction'
selectors+=',efi-dxe'
selectors+=',te,efi-te'
selectors+=',efi-metronome'
selectors+=',efi-timer-arch'
selectors+=',efi-mp-services'
selectors+=',efi-cache'
selectors+=',arm64-stage1,efi-arm64-cpu,efi-arm64-native'
selectors+=',efi-identity,efi-device-window,efi-cpu-arch'
selectors+=',efi-alias'
selectors+=',arm64-thread-cpu,efi-arm64-exceptions'
selectors+=',arm64-virtual-pmu,efi-arm64-pmu'
selectors+=',pinned-range,pinned-cache'
selectors+=',virt-memory,virt-stage2,virt-vgic'
selectors+=',virt-identity'
selectors+=',virt-hyp-space'
selectors+=',efi-arena,efi-address-metadata,efi-conventional'
selectors+=',fat-read-cache'
selectors+=',driver-remove'
selectors+=',efi-map-capture,efi-map-loader,physical-map-reserve'
selectors+=',efi-filesystem,file-metadata'
selectors+=',efi-block,efi-protocol-capacity'
selectors+=',kexec'
selectors+=',kexec-native-core,boot-fdt,sysfs-attributes,file-read-guard'
selectors="${EFI_SELECTORS:-$selectors}"
if [ "${#selectors}" -ge 2048 ];then
	echo 'EFI selftest selector list exceeds the kernel command-line value capacity' >&2
	exit 2
fi
if [ "${EFI_UEFI_DISPLAY_ONLY:-0}" = 1 ];then
	selectors='display-endpoint,display-handoff,efi-display'
	if [ "$DISPLAY_DEVICE" != ramfb ];then selectors+=',efi-edid-consumer';fi
	SKIP_DIRECT=1
	SKIP_USERSPACE=1
fi
if [ "${EFI_STORAGE_PASSTHRU_ONLY:-0}" = 1 ];then
	"$TOPDIR/utils/ext-test-image.sh" create "$LOGDIR/efi-scsi.img"
	"$TOPDIR/utils/ext-test-image.sh" create "$LOGDIR/efi-nvme.img"
	run_case storage-passthru 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-storage-passthru kernel_only_test" storage_passthru
	grep -aEq 'EFI storage pass-through self test done: 1 passed, 0 failed' "$LOGDIR/storage-passthru.log"
	grep -aq 'EFI storage pass-through probe passed' "$LOGDIR/storage-passthru.log"
	grep -aEq 'EFI storage pass-through SCSI partitions checked: [1-9][0-9]*' "$LOGDIR/storage-passthru.log"
	grep -aEq 'EFI storage pass-through NVMe partitions checked: [1-9][0-9]*' "$LOGDIR/storage-passthru.log"
	echo 'PASS: EFI SCSI and NVMe pass-through QEMU fixture'
	exit
fi
if [ "${EFI_MEMORY_ATTRIBUTE_ONLY:-0}" = 1 ];then
	permission_tests='pinned-protection,pinned-views,efi-memory-attribute'
	run_case memory-attribute-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$permission_tests kernel_only_test" memory_attribute
	run_case memory-attribute-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$permission_tests kernel_only_test" memory_attribute
	exit
fi
if [ "${EFI_EXTRACTION_ONLY:-0}" = 1 ];then
	run_case extraction-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-extraction kernel_only_test" extraction
	run_case extraction-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-extraction kernel_only_test" extraction
	exit
fi
if [ "${EFI_CONSOLE_REDIR_ONLY:-0}" = 1 ];then
	run_case console-redir-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-console-redirect kernel_only_test" redir
	run_case console-redir-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-console-redirect kernel_only_test" redir
	exit
fi
if [ "${EFI_DXE_ONLY:-0}" = 1 ];then
	run_case dxe-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-dxe kernel_only_test" dxe
	run_case dxe-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-dxe kernel_only_test" dxe
	exit
fi
if [ "${EFI_FORM_BROWSER_ONLY:-0}" = 1 ];then
	run_case form-browser-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-ifr-storage kernel_only_test form_browser_qmp=1" form_browser
	run_case form-browser-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-ifr-storage kernel_only_test form_browser_qmp=1" form_browser
	GIC_VERSION=3 run_case form-browser-smp1-gic3 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-ifr-storage kernel_only_test form_browser_qmp=1" form_browser
	GIC_VERSION=3 run_case form-browser-smp4-gic3 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-ifr-storage kernel_only_test form_browser_qmp=1" form_browser
	exit
fi
if [ "${EFI_HII_POPUP_ONLY:-0}" = 1 ];then
	popup_cmd="loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-hii-popup kernel_only_test hii_popup_qmp=1"
	if [ -n "${HII_POPUP_FLOW:-}" ];then popup_cmd="$popup_cmd hii_popup_flow=$HII_POPUP_FLOW";fi
	run_case hii-popup-smp1 1 "$popup_cmd" hii_popup
	run_case hii-popup-smp4 4 "$popup_cmd" hii_popup
	EFI_HII_POPUP_NATIVE_EL1=1 run_case hii-popup-vhe-smp1 1 "$popup_cmd" hii_popup
	EFI_HII_POPUP_NATIVE_EL1=1 run_case hii-popup-vhe-smp4 4 "$popup_cmd" hii_popup
	exit
fi
if [ "${EFI_TE_ONLY:-0}" = 1 ];then
	run_case te-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=pe,te,efi-te,efi-dxe kernel_only_test" te
	run_case te-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=pe,te,efi-te,efi-dxe kernel_only_test" te
	exit
fi
if [ "${EFI_METRONOME_ONLY:-0}" = 1 ];then
	run_case metronome-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-metronome kernel_only_test" metronome
	run_case metronome-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-metronome kernel_only_test" metronome
	exit
fi
if [ "${EFI_TIMER_ARCH_ONLY:-0}" = 1 ];then
	run_case timer-arch-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-timer-arch kernel_only_test" timer_arch
	run_case timer-arch-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-timer-arch kernel_only_test" timer_arch
	exit
fi
if [ "${EFI_MP_ONLY:-0}" = 1 ];then
	run_case mp-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-mp-services kernel_only_test" mp
	run_case mp-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-mp-services kernel_only_test" mp
	exit
fi
if [ "${EFI_EXECUTION_ONLY:-0}" = 1 ];then
	run_case execution-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-execution kernel_only_test" execution
	run_case execution-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-execution kernel_only_test" execution
	exit
fi
if [ "${EFI_FDT_LOADER_ONLY:-0}" = 1 ];then
	run_case fdt-loader-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=uefi-fdt-loader kernel_only_test" fdt_loader
	run_case fdt-loader-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=uefi-fdt-loader kernel_only_test" fdt_loader
	exit
fi
if [ "${EFI_SDBOOT_ONLY:-0}" = 1 ];then
	# The default suite has no Linux handoff stage and therefore cannot run the
	# sdboot case.  This focused mode is the merge evidence for that coverage.
	if [ -z "$SYSTEMD_BOOT_EFI" ]||[ -z "$SYSTEMD_BOOT_LINUX_IMAGE" ]||
		[ -z "$SYSTEMD_BOOT_LINUX_INITRAMFS" ];then
		echo 'EFI_SDBOOT_ONLY requires the loader, Linux image and initramfs' >&2
		exit 2
	fi
	run_case sdboot-smp1 1 \
		"loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-sdboot kernel_only_test" sdboot
	run_case sdboot-smp4 4 \
		"loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-sdboot kernel_only_test" sdboot
	exit
fi
if [ "${EFI_DISPLAY_HANDOFF_ONLY:-0}" = 1 ];then
	display_handoff_cmdline="loglevel=$EFI_TEST_LOGLEVEL driver_selftest=display-handoff"
	run_case display-handoff-smp4 4 "$display_handoff_cmdline kernel_only_test" display_handoff
	exit
fi
if [ "${EFI_HANDOFF_ONLY:-0}" = 1 ];then
	run_case handoff-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=sched-handoff handoff_scheduler_test kernel_only_test" handoff
	run_case handoff-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=sched-handoff handoff_scheduler_test kernel_only_test" handoff
	exit
fi
if [ "${EFI_DISPLAY_ONLY:-0}" = 1 ];then
	display_selectors='display-endpoint,display-handoff,efi-display'
	if [ "$DISPLAY_DEVICE" != ramfb ];then display_selectors+=',efi-edid-consumer';fi
	run_case display-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$display_selectors kernel_only_test" display
	run_case display-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$display_selectors kernel_only_test" display
	exit
fi
if [ "${EFI_FV2_ONLY:-0}" = 1 ];then
	run_case fv2-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-fv2 kernel_only_test" fv2
	run_case fv2-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-fv2 kernel_only_test" fv2
	exit
fi
if [ "${EFI_HASH2_ONLY:-0}" = 1 ];then
	run_case hash2-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=crypto-hash,efi-service-binding,efi-hash2 kernel_only_test" hash2
	run_case hash2-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=crypto-hash,efi-service-binding,efi-hash2 kernel_only_test" hash2
	exit
fi
if [ "${EFI_WIFI_ONLY:-0}" = 1 ];then
	run_case wifi-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-wifi kernel_only_test" wifi
	run_case wifi-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-wifi kernel_only_test" wifi
	exit
fi
if [ "${EFI_RNG_ONLY:-0}" = 1 ];then
	run_case rng-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-rng kernel_only_test" rng
	run_case rng-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-rng kernel_only_test" rng
	exit
fi
if [ "${EFI_NET_ONLY:-0}" = 1 ];then
	run_case net-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-net kernel_only_test" net
	run_case net-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-net kernel_only_test" net
	exit
fi
if [ "${EFI_CPU_ONLY:-0}" = 1 ];then
	run_case cpu-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-arm64-cpu,efi-arm64-native,efi-arm64-exceptions kernel_only_test" cpu
	run_case cpu-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-arm64-cpu,efi-arm64-native,efi-arm64-exceptions kernel_only_test" cpu
	exit
fi
if [ "${EFI_ARENA_ONLY:-0}" = 1 ];then
	run_case arena-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-arena kernel_only_test" arena
	exit
fi
if [ "${EFI_FOUNDATION_ONLY:-0}" = 1 ];then
	run_case foundation-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$selectors mm_selftest kernel_only_test"
	grep -aEq 'memory management self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/foundation-smp4.log"
	exit
fi
if [ "${EFI_FONT_IMAGE_ONLY:-0}" = 1 ];then
	run_case font-image-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-image-ex,efi-font-render,efi-font-ex kernel_only_test" font_image
	exit
fi
if [ "${EFI_USERSPACE_ONLY:-0}" = 1 ];then
	run_case elf-userspace 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$selectors poweroff_after_test"
	grep -aEq 'ktest: [1-9][0-9]* passed, 0 failed' "$LOGDIR/elf-userspace.log"
	echo 'PASS: native ELF userspace syscall and exec regression'
	exit
fi
if [ "${EFI_UPPER_ONLY:-0}" = 1 ];then
	run_case upper-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-upper,efi-alias,pinned kernel_only_test" upper
	run_case upper-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-upper,efi-alias,pinned kernel_only_test" upper
	exit
fi
if [ "${EFI_XHCI_ONLY:-0}" = 1 ];then
	run_case xhci-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=xhci-address,xhci-bounce" xhci
	run_case xhci-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=xhci-address,xhci-bounce" xhci
	run_case hub-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-hub-handoff usb_hub_handoff_test kernel_only_test" hub
	run_case hub-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-hub-handoff usb_hub_handoff_test kernel_only_test" hub
	run_case usb-lifecycle-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-lifecycle-handoff kernel_only_test" usb_lifecycle
	run_case usb-lifecycle-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-lifecycle-handoff kernel_only_test" usb_lifecycle
	exit
fi
if [ "${SKIP_DIRECT:-0}" != 1 ]&&[ "${EFI_NO_DIRECT:-0}" != 1 ];then
	run_case xhci-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=xhci-address,xhci-bounce" xhci
	run_case xhci-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=xhci-address,xhci-bounce" xhci
	run_case hub-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-hub-handoff usb_hub_handoff_test kernel_only_test" hub
	run_case hub-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-hub-handoff usb_hub_handoff_test kernel_only_test" hub
	run_case usb-lifecycle-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-lifecycle-handoff kernel_only_test" usb_lifecycle
	run_case usb-lifecycle-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=usb-lifecycle-handoff kernel_only_test" usb_lifecycle
	run_case upper-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-upper,efi-alias,pinned kernel_only_test" upper
	run_case upper-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-upper,efi-alias,pinned kernel_only_test" upper
	run_case atomic-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-atomic kernel_only_test" atomic
	run_case atomic-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=arm64-atomic kernel_only_test" atomic
	run_case watchdog-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-watchdog kernel_only_test" watchdog
	run_case watchdog-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-watchdog kernel_only_test" watchdog
	run_case console-redir-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-console-redirect kernel_only_test" redir
	run_case console-redir-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=efi-console-redirect kernel_only_test" redir
run_case foundation-smp1 1 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$selectors kernel_only_test"
run_case foundation-smp4 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$selectors mm_selftest kernel_only_test"
grep -aEq 'memory management self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/foundation-smp4.log"
echo 'PASS: native memory management regression'
if [ "${SKIP_USERSPACE:-0}" != 1 ];then
	run_case elf-userspace 4 "loglevel=$EFI_TEST_LOGLEVEL driver_selftest=$selectors poweroff_after_test"
	grep -aEq 'ktest: [1-9][0-9]* passed, 0 failed' "$LOGDIR/elf-userspace.log"
	echo 'PASS: native ELF userspace syscall and exec regression'
fi
fi

UEFI_CODE="${UEFI_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}"
UEFI_VARS="${UEFI_VARS:-/usr/share/AAVMF/AAVMF_VARS.fd}"
if [ "${SKIP_UEFI:-0}" != 1 ]&&[ -f "$UEFI_CODE" ]&&[ -f "$UEFI_VARS" ];then
	esp="$LOGDIR/esp"
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTAA64.EFI"
	cp "$LOGDIR/efi-initramfs.cpio" "$esp/initramfs.cpio"
	printf 'loglevel=%s driver_selftest=%s kernel_only_test usb_gadget_functions=adb\n' \
		"$EFI_TEST_LOGLEVEL" "$selectors" >"$esp/cmdline.txt"
	cp "$UEFI_VARS" "$LOGDIR/vars.fd"
		machine=(-machine "virt,virtualization=off,acpi=on,gic-version=$GIC_VERSION"
			-accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
		-smp 1 -m 512M -display none -monitor none -no-reboot -nic none -device virtio-rng-pci
		-device virtio-keyboard-pci,id=efi_keyboard -device virtio-mouse-pci,id=efi_mouse -device virtio-tablet-pci,id=efi_tablet
		-device "$DISPLAY_DEVICE"
		-drive "if=pflash,format=raw,unit=0,file=$UEFI_CODE,readonly=on"
		-drive "if=pflash,format=raw,unit=1,file=$LOGDIR/vars.fd")
	"$QEMU" "${machine[@]}" -machine "dumpdtb=$esp/dtb.dtb" >"$LOGDIR/uefi-dtb.log" 2>&1
	dtc -I dtb -O dtb -o "$esp/dtb.dtb" "$esp/dtb.dtb" 2>"$LOGDIR/uefi-dtc.log"
	uart="$LOGDIR/uefi-uart.sock"
	qmp="$LOGDIR/uefi-qmp.sock"
	qemu_test_register_guest "$LOGDIR/uefi.pid" "$qmp"
	"$QEMU" "${machine[@]}" -drive "file=fat:rw:$esp,format=raw,media=disk" -daemonize -pidfile "$LOGDIR/uefi.pid" \
		-chardev "socket,id=efi_uart,path=$uart,server=on,wait=off,logfile=$LOGDIR/uefi.log" \
		-serial chardev:efi_uart -qmp "unix:$qmp,server=on,wait=off" \
		-gdb "unix:$LOGDIR/uefi-gdb.sock,server=on,wait=off" >"$LOGDIR/uefi-qemu.log" 2>&1
	vm_pid="$(<"$LOGDIR/uefi.pid")"
	display_input=''
	if [ "${EFI_UEFI_DISPLAY_ONLY:-0}" = 1 ];then display_input=--display-only;fi
	python3 utils/efi-console-input.py --socket "$uart" --qmp "$qmp" --log "$LOGDIR/uefi.log" --pid "$vm_pid" $display_input >"$LOGDIR/uefi-console-input.log" 2>&1 &
	input_pid=$!
	qemu_test_register_child "$input_pid"
	observe_guest uefi "$vm_pid" "$LOGDIR/uefi.log" "$LOGDIR/uefi-qemu.log" "$input_pid" "$LOGDIR/uefi-console-input.log"
	if grep -aEq "$fatal_pattern" "$LOGDIR/uefi.log";then
		grep -aE "$fatal_pattern" "$LOGDIR/uefi.log"
		exit 1
	fi
	if [ "${EFI_UEFI_DISPLAY_ONLY:-0}" = 1 ];then
		grep -aEq 'display endpoint self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
		grep -aEq 'display handoff self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
		grep -aEq 'EFI display self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
		if [ "$DISPLAY_DEVICE" != ramfb ];then
			grep -aEq 'EFI EDID consumer self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
		fi
		grep -aq 'EFI GOP framebuffer service probe passed' "$LOGDIR/uefi.log"
		grep -aq 'Powering off' "$LOGDIR/uefi.log"
		if [ "$DISPLAY_DEVICE" = ramfb ];then
			echo 'PASS: AAVMF display providers, GOP and native framebuffer'
		else
			echo 'PASS: AAVMF display providers, GOP, EDID and native framebuffer'
		fi
	else
	grep -aEq 'inherited SMBIOS[23] source' "$LOGDIR/uefi.log"
	grep -aq 'inherited ACPI source' "$LOGDIR/uefi.log"
	grep -aEq 'firmware tables self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'ACPI snapshot self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'ACPI generation self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'ARM ACPI self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	if command -v iasl >/dev/null 2>&1;then
		aml_graph_args=()
		if [ -f "$LOGDIR/acpi-kernel.json" ];then aml_graph_args=(--graph "$LOGDIR");fi
		python3 utils/check-acpi-aml.py --log "$LOGDIR/uefi.log" --output "$LOGDIR/uefi-aml" "${aml_graph_args[@]}"
	fi
	if [ -f "$LOGDIR/acpi-case.json" ];then
		python3 utils/efi-windows/acpi-check.py --input "$LOGDIR" --output "$LOGDIR/uefi-acpi-report.json"
	fi
	grep -aEq 'EFI configuration self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI execution self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'kexec core self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	if [ -f "$LOGDIR/initramfs/efi/linux-image" ];then
		grep -aq 'kexec actual Linux Image header accepted:' "$LOGDIR/uefi.log"
	fi
	grep -aEq 'physical inventory self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'PFN metadata span self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI memory map self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI path protocol self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI management self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI variable self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI event self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI notification self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI RTC self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI retained runtime self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI retained binding self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI RTC service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI callback self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI callback service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI protocol open self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI protocol service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI image self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI image service probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI persistent image producer passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI persistent image consumer passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI controller self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI DriverBinding service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI controller concurrent self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI concurrent binding holder passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI concurrent binding peer passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI dispatcher self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI resident dispatch producer passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI resident dispatch consumer passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI discovery self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI discovery producer passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI discovery consumer passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI console self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'tty stream self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI console service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI serial self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI serial service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI input self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI provider ABI self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'display endpoint self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'display handoff self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI display self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI EDID consumer self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI load source self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'PE resource self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII resource self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII database self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI HII database probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII string self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI HII string probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII string package self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII image package self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII image self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI HII image probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ImageEx self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI ImageEx and decoder probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI HII font package self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI font package native probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI UnicodeCollation self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI Font rendering self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI Font rendering probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI FontEx basis self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI FontEx self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI FontEx and generator probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ConfigRouting self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI ConfigRouting and access probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI IFR storage self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI IFR variable storage probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI firmware volume self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI firmware volume extracted application passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI FV2 self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI FV2 standard protocol and image-source probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI extraction self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI extraction protocols and resident callbacks passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI extraction concurrent volume removal passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI DXE self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI DXE Services, GCD and real dependency dispatch passed' "$LOGDIR/uefi.log"
	grep -aEq 'TE self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI TE self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI TE buffer LoadImage and StartImage passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI Metronome self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI Metronome calibrated waits and mutable methods passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI Timer architectural self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI Timer periodic and software IRQs, masks and producer lifetime passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI cache self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'ARM64 stage1 self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'ARM64 memory instruction self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ARM64 CPU self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI identity table self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ARM64 native self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI native alias self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI logical EL1 MMU and ownership probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'ARM64 thread CPU self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ARM64 exceptions self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI thread registers and recovered exception vectors passed' "$LOGDIR/uefi.log"
	grep -aEq 'ARM64 virtual PMU self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI ARM64 PMU self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI isolated virtual PMU counter and controls passed' "$LOGDIR/uefi.log"
	grep -aEq 'pinned range self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI arena self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI address metadata self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI conventional memory self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI large allocation and memory services passed' "$LOGDIR/uefi.log"
	grep -aEq 'FAT read cache self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI cache maintenance and JIT probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI boot exit validation and cancellation probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI HII image resource probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI protocol image source probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI GOP framebuffer service probe passed' "$LOGDIR/uefi.log"
	grep -aq 'EFI physical input service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'input stream self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'input self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'evdev self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI filesystem self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI filesystem service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'file metadata self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI block self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'EFI block service probe passed' "$LOGDIR/uefi.log"
	grep -aEq 'EFI protocol capacity self test done: [1-9][0-9]* passed, 0 failed' "$LOGDIR/uefi.log"
	grep -aq 'UEFI Hello World!' "$LOGDIR/uefi.log"
	grep -aq 'Powering off' "$LOGDIR/uefi.log"
	echo 'PASS: inherit real firmware SMBIOS and execute EFI under AAVMF'
	fi
elif [ "${SKIP_UEFI:-0}" = 1 ];then
	echo 'SKIP: AAVMF case disabled by SKIP_UEFI'
else
	echo 'SKIP: AAVMF firmware images are not installed'
fi
