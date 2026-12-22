#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later

set -eu

out=${1:?usage: $0 OUTPUT_DIR [SOURCE_TREE] [DT_SOURCES]}
if [ -n "${2:-}" ];then
	srctree=$2
elif [ -d /mnt/linux-mainline/arch/arm64/boot/dts/qcom ];then
	srctree=/mnt/linux-mainline
else
	srctree=/mnt/remote/linux-mainline
fi
posted=${3:-}
dts="$srctree/arch/arm64/boot/dts/qcom"
cpp=${CPP:-cpp}
dtc=${DTC:-dtc}

mkdir -p "$out"
common="-E -P -nostdinc -undef -D__DTS__ -x assembler-with-cpp"
inc="-I$srctree/include -I$dts -I$srctree/scripts/dtc/include-prefixes"
scan="$out/.scan.dts"
manifest="$out/PLATFORMS.new"
: >"$manifest"

if [ -n "$posted" ];then
	set -- $posted
else
	set -- "$dts"/*.dts
fi

for source do
	name=${source##*/}
	name=${name%.dts}
	if ! $cpp $common $inc "$source" -o "$scan" 2>/dev/null;then
		continue
	fi
	if ! grep -Eq '"qcom,(geni-se-qup|qupv3-geni-se|geni-se-i2c-master-hub|geni-i2c-master-hub|i2c-hub|msm-uartdm(-v1\.4)?|i2c-qup-v2\.2\.1|spi-qup-v2\.2\.1)"' "$scan";then
		continue
	fi
	$cpp $common $inc -MMD -MP -MF "$out/$name.d" -MT "$out/PLATFORMS" \
		"$source" -o "$out/$name.pp.dts"
	if ! $dtc -q -@ -I dts -O dtb -o "$out/$name.dtb" "$out/$name.pp.dts" 2>/dev/null;then
		rm -f "$out/$name.dtb" "$out/$name.pp.dts" "$out/$name.d"
		echo "qcom-serial-fixtures: skipping unbuildable $name" >&2
		continue
	fi
	printf '/fixtures/%s.dtb\n' "$name" >>"$manifest"
done

rm -f "$scan"
count=$(wc -l <"$manifest")
if [ "$count" -eq 0 ];then
	echo "qcom-serial-fixtures: no matching DT sources" >&2
	exit 1
fi
mv "$manifest" "$out/PLATFORMS"
echo "qcom-serial-fixtures: selected $count DT sources"
