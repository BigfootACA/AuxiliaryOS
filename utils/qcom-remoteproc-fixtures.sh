#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build real Qualcomm remoteproc device trees for the in-kernel binding test.
# Sources are read-only; every intermediate and output file lives under $out.

set -eu

out=${1:?usage: $0 OUTPUT_DIR [SOURCE_TREE]}
srctree=${2:-/mnt/linux-mainline}
dts="$srctree/arch/arm64/boot/dts/qcom"
cpp=${CPP:-aarch64-linux-gnu-gcc}
dtc=${DTC:-dtc}

[ -d "$dts" ] || {
	echo "qcom-remoteproc-fixtures: missing DT source tree: $dts" >&2
	exit 1
}

mkdir -p "$out"
common="-E -P -nostdinc -undef -D__DTS__ -x assembler-with-cpp"
inc="-I$srctree/include -I$dts -I$srctree/scripts/dtc/include-prefixes"

build_wrapper()
{
	name=$1
	include=$2
	extra=${3:-}
	wrapper="$out/$name.dts"
	{
		printf '/dts-v1/;\n#include "%s"\n' "$include"
		if [ -z "$extra" ]; then
			printf '/ { model = "qcom-remoteproc fixture"; };\n'
		else
			printf '%s\n' "$extra"
		fi
	} >"$wrapper"
	$cpp $common $inc "$wrapper" -o "$out/$name.pp.dts"
	$dtc -@ -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pp.dts"
}

build_top()
{
	name=$1
	source=$2
	$cpp $common $inc "$dts/$source" -o "$out/$name.pp.dts"
	$dtc -@ -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pp.dts"
}

build_wrapper msm8916 msm8916.dtsi '&mpss { status = "okay"; };'
build_wrapper sdm660 sdm660.dtsi '&remoteproc_mss { status = "okay"; };'
build_wrapper sm8750 sm8750-mtp.dts '&remoteproc_mpss { status = "okay"; };'
build_top glymur glymur-crd.dts

manifest="$out/manifest.txt"
: >"$manifest"
for soc in msm8916 sdm660 sm8750 glymur; do
	sha256sum "$out/$soc.dtb" >>"$manifest"
	$dtc -I dtb -O dts "$out/$soc.dtb" 2>/dev/null >"$out/$soc.dts.out"
	{
		echo "[$soc]"
		grep -o 'compatible = "[^"]*"' "$out/$soc.dts.out" |
			sed 's/^compatible = //' | sort -u
	} >>"$manifest"
done

echo "qcom-remoteproc-fixtures: wrote $out/manifest.txt"
