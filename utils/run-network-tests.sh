#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Focused end-to-end network tests using QEMU's user-mode network. The guest
# configures eth0, resolves the 10.0.2.2 gateway with ARP, sends ICMP echo
# requests, and powers itself off. Generated artifacts stay in the build tree.

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-aarch64}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac

usage(){
	cat <<EOF
Usage: $0 [OPTION]...

Run the QEMU user-network ARP and ICMP test with a selected network device.
With no options, test virtio-net-pci to preserve the original behavior.

  -d, --device DEVICE  test one device (default: virtio)
      --all            test every known device supported by this QEMU
      --list           list device aliases, QEMU models, and availability
      --no-build       reuse an existing ARM64 kernel and initramfs
  -h, --help           display this help and exit

DEVICE is one of: virtio, e1000, e1000e, igb, vmxnet3, rtl8139, r8169.
QEMU_SMP may select 1 to 4 guest CPUs. QEMU, QEMU_MACHINE, QEMU_ACCEL,
QEMU_CPU, and O retain their existing environment-variable behavior.
EOF
}

device_model(){
	case "$1" in
		virtio)echo virtio-net-pci;;
		e1000)echo e1000;;
		e1000e)echo e1000e;;
		igb)echo igb;;
		vmxnet3)echo vmxnet3;;
		rtl8139)echo rtl8139;;
		r8169)echo rtl8169;;
		*)return 1;;
	esac
}

ALL_DEVICES=(virtio e1000 e1000e igb vmxnet3 rtl8139 r8169)
SELECTED_DEVICE=virtio
SELECT_MODE=single
SELECTION_SET=0
SKIP_BUILD=0
while [ "$#" -gt 0 ];do
	case "$1" in
		-d|--device)
			[ "$#" -ge 2 ]||{ echo "missing argument for $1" >&2;usage >&2;exit 2; }
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECTED_DEVICE="$2"
			SELECT_MODE=single
			SELECTION_SET=1
			shift 2
			;;
		--device=*)
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECTED_DEVICE="${1#*=}"
			SELECT_MODE=single
			SELECTION_SET=1
			shift
			;;
		--all)
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECT_MODE=all
			SELECTION_SET=1
			shift
			;;
		--list)
			[ "$SELECTION_SET" = 0 ]||{ echo "--list cannot be combined with --device or --all" >&2;exit 2; }
			SELECT_MODE=list
			SELECTION_SET=1
			shift
			;;
		--no-build)
			SKIP_BUILD=1
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		--)
			shift
			[ "$#" = 0 ]||{ echo "unexpected argument: $1" >&2;usage >&2;exit 2; }
			;;
		-*)
			echo "unknown option: $1" >&2
			usage >&2
			exit 2
			;;
		*)
			echo "unexpected argument: $1" >&2
			usage >&2
			exit 2
			;;
	esac
done

if [ "$SELECT_MODE" = single ]&&! device_model "$SELECTED_DEVICE" >/dev/null;then
	echo "unknown network device: $SELECTED_DEVICE" >&2
	usage >&2
	exit 2
fi

QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
QEMU_SMP="${QEMU_SMP:-1}"
case "$QEMU_SMP" in
	''|*[!0-9]*)echo "invalid QEMU_SMP value: $QEMU_SMP (expected 1 to 4)" >&2;exit 2;;
esac
if [ "$QEMU_SMP" -lt 1 ]||[ "$QEMU_SMP" -gt 4 ];then
	echo "invalid QEMU_SMP value: $QEMU_SMP (expected 1 to 4)" >&2
	exit 2
fi

LOG=""
fail(){
	echo "FAIL: $*" >&2
	[ -n "$LOG" ]&&[ -f "$LOG" ]&&tail -40 "$LOG" >&2
	exit 1
}

command -v "$QEMU" >/dev/null 2>&1||fail "missing $QEMU"
QEMU_DEVICE_HELP="$("$QEMU" -device help 2>&1)"||
	fail "cannot query QEMU network device models"

qemu_has_model(){
	local model="$1"
	printf '%s\n' "$QEMU_DEVICE_HELP"|grep -Fq "name \"$model\","
}

if [ "$SELECT_MODE" = list ];then
	printf '%-10s %-20s %s\n' DEVICE QEMU_MODEL STATUS
	for device in "${ALL_DEVICES[@]}";do
		model="$(device_model "$device")"
		if qemu_has_model "$model";then status=available;else status=unavailable;fi
		printf '%-10s %-20s %s\n' "$device" "$model" "$status"
	done
	exit 0
fi

if [ "$SELECT_MODE" = all ];then
	REQUESTED_DEVICES=("${ALL_DEVICES[@]}")
else
	REQUESTED_DEVICES=("$SELECTED_DEVICE")
fi

RUN_DEVICES=()
SKIPPED=0
for device in "${REQUESTED_DEVICES[@]}";do
	model="$(device_model "$device")"
	if qemu_has_model "$model";then
		RUN_DEVICES+=("$device")
	else
		echo "SKIP: $device (QEMU model $model is unavailable)"
		SKIPPED=$((SKIPPED+1))
	fi
done
[ "${#RUN_DEVICES[@]}" -gt 0 ]||exit 0

command -v dtc >/dev/null 2>&1||fail "missing dtc"
command -v timeout >/dev/null 2>&1||fail "missing timeout"

if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
if [ -z "${QEMU_CPU+x}" ];then
	if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU=host;else QEMU_CPU=cortex-a710;fi
fi

DTB="$BUILD_DIR/qemu-usernet-test.dtb"
MACHINE=(
	-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU"
	-smp "$QEMU_SMP" -m 256M -display none -no-reboot
)

if [ "$SKIP_BUILD" = 0 ];then
	make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 -j"$(nproc)" all||
		fail "ARM64 build failed"
else
	for artifact in kernel.kern initramfs.cpio;do
		[ -s "$BUILD_DIR/$artifact" ]||
			fail "missing existing build artifact: $BUILD_DIR/$artifact"
	done
fi

"$QEMU" "${MACHINE[@]}" -machine dumpdtb="$DTB" \
	>/dev/null 2>&1||fail "QEMU device-tree generation failed"
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||
	fail "device-tree normalization failed"

PASSED=0
for device in "${RUN_DEVICES[@]}";do
	model="$(device_model "$device")"
	if [ "$device" = virtio ];then
		LOG="$BUILD_DIR/qemu-usernet-test.log"
	else
		LOG="$BUILD_DIR/qemu-usernet-test-$device.log"
	fi
	NETWORK=(
		-netdev "user,id=nettest"
		-device "$model,netdev=nettest,mac=52:54:00:12:34:56"
	)

	: >"$LOG"
	timeout 60s "$QEMU" "${MACHINE[@]}" "${NETWORK[@]}" \
		-dtb "$DTB" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/initramfs.cpio" \
		-append "loglevel=6 network_test" -serial "file:$LOG" \
		>/dev/null 2>&1||fail "$device network test did not power off normally"

	if [ "$device" = virtio ];then
		grep -aq 'virtio-net: eth0: VirtIO network device' "$LOG"||
			fail "VirtIO network device did not probe"
	fi
	[ "$(grep -ac '^Unicast reply from 10\.0\.2\.2 ' "$LOG")" = 4 ]||
		fail "$device arping did not receive exactly four replies"
	grep -aqE '^Sent 4 probes, received 4 replies[[:space:]]*$' "$LOG"||
		fail "$device arping summary is not 4/4"
	grep -aqE '^4 packets transmitted, 4 packets received, 0% packet loss[[:space:]]*$' "$LOG"||
		fail "$device ping summary does not report four replies and zero loss"
	grep -aqE '^network command test passed[[:space:]]*$' "$LOG"||
		fail "$device guest network command sequence failed"
	grep -aq 'userspace init exited with 0' "$LOG"||
		fail "$device network test init did not exit successfully"
	if grep -aqE \
		'PANIC|Unhandled CPU Exception|recursive exception|unclaimed irq|FAIL:' \
		"$LOG";then
		fail "$device kernel failure found in serial log"
	fi

	PASSED=$((PASSED+1))
	echo "PASS: QEMU user network arping and ping (device=$device model=$model accel=$QEMU_ACCEL cpu=$QEMU_CPU)"
done

if [ "$SELECT_MODE" = all ];then
	echo "PASS: QEMU network device matrix ($PASSED passed, $SKIPPED skipped)"
fi
