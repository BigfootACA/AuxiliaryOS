#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build real Qualcomm remoteproc device trees for the in-kernel binding test.
# Sources are read-only; every intermediate and output file lives under $out.

set -eu

out=${1:?usage: $0 OUTPUT_DIR [SOURCE_TREE]}
srctree=${2:-${LINUX_SRC:-/mnt/linux-mainline}}
dts="$srctree/arch/arm64/boot/dts/qcom"
cpp=${CPP:-aarch64-linux-gnu-gcc}
dtc=${DTC:-dtc}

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
	$cpp $common $inc -MMD -MP -MF "$out/$name.d" -MT "$out/.stamp" "$wrapper" -o "$out/$name.pp.dts"
	$dtc -@ -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pp.dts"
}

build_top()
{
	name=$1
	source=$2
	$cpp $common $inc -MMD -MP -MF "$out/$name.d" -MT "$out/.stamp" "$dts/$source" -o "$out/$name.pp.dts"
	$dtc -@ -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pp.dts"
}

manifest="$out/manifest.txt"
: >"$manifest"
: >"$out/fixtures.list"
while IFS='|' read -r name source kind extra; do
	printf '%s\n' "$name" >>"$out/fixtures.list"
	printf '%s\n' "$dts/$source" >"$out/$name.source"
	if [ ! -f "$dts/$source" ]; then
		echo "qcom-remoteproc-fixtures: SKIP missing $dts/$source"
		rm -f "$out/$name.dtb" "$out/$name.d"
		printf '%s\n' "$dts/$source" >"$out/$name.skip"
		continue
	fi
	rm -f "$out/$name.skip"
	if [ "$kind" = wrapper ]; then
		build_wrapper "$name" "$source" "$extra"
	else
		build_top "$name" "$source"
	fi
	sha256sum "$out/$name.dtb" >>"$manifest"
	$dtc -I dtb -O dts "$out/$name.dtb" 2>/dev/null >"$out/$name.dts.out"
	{
		echo "[$name]"
		grep -o 'compatible = "[^"]*"' "$out/$name.dts.out" |
			sed 's/^compatible = //' | sort -u
	} >>"$manifest"
done <<'FIXTURES'
msm8916|msm8916.dtsi|wrapper|&mpss { status = "okay"; };
sdm660|sdm660.dtsi|wrapper|&remoteproc_mss { status = "okay"; };
sm8750|sm8750-mtp.dts|wrapper|&remoteproc_mpss { status = "okay"; };
glymur|glymur-crd.dts|top|
FIXTURES

echo "qcom-remoteproc-fixtures: wrote $out/manifest.txt"
