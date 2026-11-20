#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-}"
GROUP=inventory
while [ $# -gt 0 ];do
	case "$1" in
		--group)GROUP="${2:-}";shift 2;;
		--output)BUILD_DIR="${2:-}";shift 2;;
		*)echo "usage: $0 --group GROUP [--output DIR]" >&2;exit 2;;
	esac
done
[ -n "$BUILD_DIR" ]||{ echo "O or --output is required" >&2;exit 2; }
case "$BUILD_DIR" in /*);;*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac

case "$GROUP" in
	inventory)SUITES="qcom-pcie-dt";;
	legacy)SUITES="qcom-pcie-dt,qcom-pcie-ops";;
	modern)SUITES="qcom-pcie-dt,qcom-pcie-sid";;
	lanes)SUITES="qcom-pcie-dt,qcom-pcie-phy";;
	bifurcation|handoff)SUITES="qcom-pcie-phy";;
	hawi-gen3|hawi-maili)SUITES="qcom-pcie-dt,qcom-pcie-phy";;
	downstream)SUITES="qcom-pcie-dt,qcom-pcie-downstream";;
	recovery)SUITES="qcom-pcie-recovery";;
	epc)SUITES="pci-epc";;
	dwc-ep)SUITES="dwc-pcie-ep";;
	qcom-ep)SUITES="qcom-pcie-ep";;
	*)echo "unknown group: $GROUP" >&2;exit 2;;
esac

FIXTURES="$BUILD_DIR/fixtures/$GROUP/dt"
[ -d "$FIXTURES" ]||{ echo "fixtures missing for $GROUP; run qcom-pcie-fixtures.sh" >&2;exit 2; }
FIXTURE_CPIO="$BUILD_DIR/fixtures/$GROUP/pcie-tests.cpio"
[ -s "$FIXTURE_CPIO" ]||{ echo "fixture archive missing for $GROUP" >&2;exit 2; }
LOG="$BUILD_DIR/qcom-pcie-$GROUP.log"
DTB="$BUILD_DIR/qcom-pcie-$GROUP-virt.dtb"
INITRD="$BUILD_DIR/qcom-pcie-$GROUP-initramfs.cpio"
QEMU="${QEMU:-qemu-system-aarch64}"
ACCEL="${QEMU_ACCEL:-$(bash "$TOPDIR/utils/qemu-accel.sh" "$QEMU")}"
if [ -n "${QEMU_CPU+x}" ];then CPU="$QEMU_CPU"
elif [ "$ACCEL" = kvm ];then CPU=host
else CPU=cortex-a710;fi
unset QEMU_CPU
MACHINE=(-machine "virt,virtualization=off" -accel "$ACCEL" -cpu "$CPU" -display none -no-reboot)
"$QEMU" "${MACHINE[@]}" -smp 4 -machine dumpdtb="$DTB" >/dev/null 2>&1
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null

MERGE_DIR="$BUILD_DIR/qcom-pcie-$GROUP-initramfs"
rm -rf "$MERGE_DIR"
mkdir -p "$MERGE_DIR"
(cd "$MERGE_DIR" && cpio -id --quiet <"$BUILD_DIR/test-initramfs.cpio" &&
	cpio -id --quiet <"$FIXTURE_CPIO" &&
	find . -print | sort | cpio --create --quiet --format=newc) >"$INITRD"
rm -rf "$MERGE_DIR"
ARGS="loglevel=6 driver_selftest=$SUITES kernel_only_test poweroff_after_test"
ARGS="$ARGS qcom_pcie_fixtures=/${FIXTURES#/} usb_gadget_functions=adb"
timeout 240 "$QEMU" "${MACHINE[@]}" -smp 4 -m 512 -dtb "$DTB" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$INITRD" \
	-append "$ARGS" -serial "file:$LOG" >/dev/null 2>&1 || {
		echo "FAIL: QEMU did not complete $GROUP" >&2;tail -40 "$LOG" >&2;exit 1;
	}
awk '/Command line: /{
		sub(/^.*Command line: /, "");gsub(/\r/, "");count=0
		for(i=1;i<=NF;i++)if($i~/^usb_gadget_functions=/){
			count++;if($i!="usb_gadget_functions=adb")bad=1}
		if(count!=1)bad=1;seen=1
	}END{exit !(seen&&!bad)}' "$LOG" ||
	{ echo "FAIL: running command line is not ADB-only" >&2;exit 1; }
for suite in ${SUITES//,/ };do
	grep -qE "$suite self test done: [0-9]+ passed, 0 failed" "$LOG" ||
		{ echo "FAIL: suite $suite did not pass" >&2;exit 1; }
done
! grep -q '^FAIL:' "$LOG" ||{ echo "FAIL: selftest failure in $LOG" >&2;exit 1; }
echo "PASS: Qualcomm PCIe $GROUP focused tests ($LOG)"
