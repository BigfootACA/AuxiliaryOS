#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-}"
GROUP=inventory
MAINLINE="${QCOM_PCIE_MAINLINE:-}"
INBOX="${QCOM_PCIE_INBOX:-}"

usage(){
	echo "usage: $0 --group GROUP [--output DIR] [--mainline DIR] [--inbox DIR]" >&2
	exit 2
}

while [ $# -gt 0 ];do
	case "$1" in
		--group)GROUP="${2:-}";shift 2;;
		--output)BUILD_DIR="${2:-}";shift 2;;
		--mainline)MAINLINE="${2:-}";shift 2;;
		--inbox)INBOX="${2:-}";shift 2;;
		*)usage;;
	esac
done

[ -n "$GROUP" ]||usage
[ -n "$BUILD_DIR" ]||{ echo "O or --output is required" >&2;exit 2; }
case "$BUILD_DIR" in /*);;*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;esac
for candidate in /mnt/remote/linux-mainline /mnt/linux-mainline;do
	[ -n "$MAINLINE" ]&&break
	[ -d "$candidate/arch/arm64/boot/dts/qcom" ]&&MAINLINE="$candidate"
done
for candidate in /mnt/remote/linux/linux-arm-msm-inbox-1 /mnt/linux/linux-arm-msm-inbox-1;do
	[ -n "$INBOX" ]&&break
	[ -d "$candidate/.git" ]&&INBOX="$candidate"
done
[ -n "$MAINLINE" ]||{ echo "mainline source tree not found" >&2;exit 1; }
[ -n "$INBOX" ]||{ echo "posted-patch inbox not found" >&2;exit 1; }

OUT="$BUILD_DIR/fixtures/$GROUP"
DT="$OUT/dt"
REF="$OUT/posted"
rm -rf "$DT" "$REF"
mkdir -p "$DT" "$REF"

cpp_dts(){
	local input="$1" output="$2" extra="${3:-}"
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		-I "$MAINLINE/include" \
		-I "$MAINLINE/arch/arm64/boot/dts" \
		-I "$MAINLINE/arch/arm64/boot/dts/qcom" \
		$extra "$input" -o "$output"
}

dtc_dts(){
	local input="$1" output="$2" force="${3:-}"
	dtc -I dts -O dtb -i "$MAINLINE/arch/arm64/boot/dts/qcom" \
		$force -o "$output" "$input" >"$output.log" 2>&1
}

extract_pcie_nodes(){
	local patch="$1" output="$2"
	awk '
		/^\+[ \t]*pcie[0-9]+(_phy)?:/ {capture=1;depth=0;seen=0}
		capture {
			line=$0
			sub(/^\+/,"",line)
			print line
			opens=gsub(/{/,"{",line)
			depth+=opens
			closes=gsub(/}/,"}",line)
			depth-=closes
			if(opens)seen=1
			if(seen&&depth==0){capture=0;print ""}
		}
	' "$patch" >"$output"
	[ -s "$output" ]||{ echo "no PCIe nodes extracted from $patch" >&2;return 1; }
}

posted_fixture(){
	local name="$1" object="$2" tree="$REF/$name"
	local dtsi="$tree/$name.dtsi"
	mkdir -p "$tree"
	git -C "$INBOX" show "$object":m >"$tree/$name.patch"
	extract_pcie_nodes "$tree/$name.patch" "$tree/nodes.dtsi"
	cat >"$dtsi" <<EOF
/* Extracted from the posted SoC DTSI; missing headers only affect unrelated nodes. */
#include <dt-bindings/gpio/gpio.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>
#include <dt-bindings/clock/qcom,hawi-gcc.h>
#include <dt-bindings/clock/qcom,hawi-tcsrcc.h>
#include <dt-bindings/interconnect/qcom,icc.h>
#include <dt-bindings/interconnect/qcom,hawi-rpmh.h>
#include <dt-bindings/power/qcom,rpmhpd.h>

/ {
	#address-cells = <2>;
	#size-cells = <2>;
#include "nodes.dtsi"
};
EOF
	cpp_dts "$TOPDIR/utils/qcom-pcie-fixtures/$name.dts" "$DT/$name.pp.dts" "-I $tree"
	dtc_dts "$DT/$name.pp.dts" "$DT/$name.dtb" -f
}

count=0
for wrapper in "$TOPDIR"/utils/qcom-pcie-fixtures/*.dts;do
	name="${wrapper##*/}"
	name="${name%.dts}"
	case "$name" in
		maili)posted_fixture maili 87f52ce022d04198695a44d061ba2cec3b984260;;
		hawi)posted_fixture hawi 18a4ac4158ea2886b0558eec5c29877146e100bd;;
		*)
			cpp_dts "$wrapper" "$DT/$name.pp.dts"
			dtc_dts "$DT/$name.pp.dts" "$DT/$name.dtb"
			;;
	esac
	count=$((count+1))
done
[ "$count" = 20 ]||{ echo "expected 20 fixtures, built $count" >&2;exit 1; }
for name in msm8916 msm8998 sdm660 sdm845 sm8150 sm8250 sm8350 sm8450 sm8550 \
	sm8650 sm8750 kaanapali maili hawi sc8180x sc8280xp hamoa glymur kodiak milos;do
	[ -s "$DT/$name.dtb" ]||{ echo "missing fixture $name.dtb" >&2;exit 1; }
done
cp "$TOPDIR/utils/qcom-pcie-fixtures/manifest.tsv" "$OUT/manifest.tsv"
(
	cd / || exit 1
	find "${DT#/}" -type f -name '*.dtb' | sort |
		cpio --create --quiet --format=newc
) >"$OUT/pcie-tests.cpio"
printf 'QCOM_PCIE_FIXTURES=%s\n' "$DT"
