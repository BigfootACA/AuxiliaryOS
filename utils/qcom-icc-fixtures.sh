#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
soc=
linux=
output=
downstream=
posted=

usage(){
	echo "usage: $0 --soc SOC --linux DIR --output DIR [--downstream DTB] [--posted-root DIR]" >&2
	exit 2
}

while [ $# -gt 0 ];do
	case "$1" in
		--soc)soc="$2";shift 2;;
		--linux)linux="$2";shift 2;;
		--output)output="$2";shift 2;;
		--downstream)downstream="$2";shift 2;;
		--posted-root)posted="$2";shift 2;;
		*)usage;;
	esac
done
[ -n "$soc" ]&&[ -n "$linux" ]&&[ -n "$output" ]||usage
[ -d "$linux" ]||{ echo "missing reference tree: $linux" >&2;exit 1; }
mkdir -p "$output"
output="$(cd "$output"&&pwd)"
dts="$linux/arch/arm64/boot/dts/qcom"
include="$linux/include"
input="$TOPDIR/kernel/tests/drivers/qcom-icc-fixtures/$soc.dts"
[ -f "$input" ]||{ echo "missing fixture wrapper: $input" >&2;exit 1; }
socdtsi="$(sed -n 's/^#include "\([^"]*\.dtsi\)"/\1/p' "$input"|head -1)"
[ -n "$socdtsi" ]||socdtsi="$soc.dtsi"
socdtsi="$dts/$socdtsi"
posted_dtsi=
[ -z "$posted" ]||posted_dtsi="$posted/$(basename "$socdtsi")"
[ -f "$socdtsi" ]||[ -n "$posted_dtsi" -a -f "$posted_dtsi" ]||{
	echo "missing SoC DTSI: $socdtsi" >&2;exit 1;
}

build(){
	local name="$1" source="$2" extra="${3:-}" pp dtb cpplog dtclog
	pp="$output/$soc-$name.pp.dts"
	dtb="$output/$soc-$name.dtb"
	cpplog="$output/$soc-$name.cpp.log"
	dtclog="$output/$soc-$name.dtc.log"
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I "$include" -I "$dts" \
		$extra -P "$source" -o "$pp" 2>"$cpplog"
	dtc -I dts -O dtb -i "$dts" -o "$dtb" "$pp" 2>"$dtclog"
	[ -s "$dtb" ]||{ echo "empty DT output: $dtb" >&2;exit 1; }
	dtc -I dtb -O dts -o "$output/$soc-$name.resources.dts" "$dtb" 2>>"$dtclog"
}

# The wrapper is authoritative. A complete reference board supplies only the
# real external labels a standalone SoC DTSI expects, never synthetic clocks.
used_posted=
used_dtsi=
if cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I "$include" -I "$dts" \
	-P "$input" -o "$output/$soc-mainline.probe.pp.dts" >/dev/null 2>&1&&
	dtc -I dts -O dtb -o "$output/$soc-mainline.probe.dtb" \
	"$output/$soc-mainline.probe.pp.dts" >/dev/null 2>&1;then
	build mainline "$input"
	used_dtsi="$socdtsi"
else
	top="$(find "$dts" -maxdepth 1 -name "$soc*.dts" -printf '%f\n'|LC_ALL=C sort|head -1)"
	if [ -n "$top" ];then
		echo "fixture dependency: $top" >"$output/$soc-mainline.source"
		build mainline "$dts/$top"
		used_dtsi="$dts/$top"
	elif [ -n "$posted" ];then
		build mainline "$input" "-I $posted"
		used_posted=1
		used_dtsi="$posted_dtsi"
	else
		echo "no complete reference DTS for $soc" >&2;exit 1
	fi
fi
if [ -n "$posted" ]&&[ -z "$used_posted" ];then
	[ -f "$posted_dtsi" ]||{ echo "missing posted DTSI: $posted_dtsi" >&2;exit 1; }
	build mainline "$input" "-I $posted"
	used_dtsi="$posted_dtsi"
fi
if [ -n "$downstream" ];then
	[ -s "$downstream" ]||{ echo "missing downstream DTB: $downstream" >&2;exit 1; }
	dtc -I dtb -O dts -o "$output/$soc-downstream.resources.dts" "$downstream"
	cp "$downstream" "$output/$soc-downstream.dtb"
fi

{
	sha256sum "$input"
	sha256sum "${used_dtsi:-$socdtsi}"
	[ ! -f "$output/$soc-mainline.source" ]||sha256sum "$dts/$(cut -d' ' -f3- "$output/$soc-mainline.source")"
	sha256sum "$output/$soc-"*.dtb
} >"$output/$soc-sha256.txt"
{
	echo "soc $soc"
	echo "wrapper $input"
	echo "soc-dtsi $socdtsi"
	echo "providers"
	grep -E 'compatible = "qcom,[^"]*(noc|virt)[^"]*"' "$output/$soc-mainline.resources.dts"||true
	echo "consumers"
	grep -c 'interconnects =' "$output/$soc-mainline.resources.dts"||true
} >"$output/$soc-resources.txt"

base="$output/test-initramfs.cpio"
[ -s "$base" ]||{ echo "missing test initramfs: $base" >&2;exit 1; }
root="$output/icc-tests.dir"
rm -rf "$root"
mkdir -p "$root"
(cd "$root"&&cpio -idmu --quiet <"$base")
mkdir -p "$root/tests/icc"
cp "$output"/*-mainline.dtb "$root/tests/icc/"
[ -z "$downstream" ]||cp "$output"/*-downstream.dtb "$root/tests/icc/"
(cd "$root"&&find . -mindepth 1|sort|cpio --create --quiet --format=newc) >"$output/icc-tests.cpio"
rm -rf "$root" "$output/$soc-mainline.probe.pp.dts" "$output/$soc-mainline.probe.dtb"
echo "$output/icc-tests.cpio"
