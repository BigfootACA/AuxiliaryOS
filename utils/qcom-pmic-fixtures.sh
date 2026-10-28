#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
O="${O:-$TOPDIR/build-codex}"
LINUX=""
POSTED=""
declare -a DTS=()
declare -a DTBS=()

usage(){
	echo "usage: $0 --linux DIR [--posted-tree DIR] --dts KEY=FILE ... [--dtb KEY=FILE ...]" >&2
	exit 2
}

while [ $# -gt 0 ];do
	case "$1" in
		--linux)LINUX="${2:-}";shift 2;;
		--posted-tree)POSTED="${2:-}";shift 2;;
		--dts)DTS+=("${2:-}");shift 2;;
		--dtb)DTBS+=("${2:-}");shift 2;;
		-h|--help)usage;;
		*)echo "unknown argument: $1" >&2;usage;;
	esac
done

[ -n "$LINUX" ]||{ echo "missing --linux" >&2;exit 2; }
[ -d "$LINUX" ]||{ echo "missing Linux tree: $LINUX" >&2;exit 2; }
[ -z "$POSTED" ]||[ -d "$POSTED" ]||{ echo "missing posted tree: $POSTED" >&2;exit 2; }
[ ${#DTS[@]} -gt 0 ]||[ ${#DTBS[@]} -gt 0 ]||{ echo "no device trees supplied" >&2;exit 2; }
mkdir -p "$O/pmic-fixtures"
work="$O/pmic-fixtures"
root="$work/root"
manifest="$work/manifest"
: >"$manifest"

check_key(){
	case "$1" in
		''|*[!a-z0-9_-]*)echo "invalid fixture key: $1" >&2;exit 2;;
	esac
}

for item in "${DTS[@]}";do
	key="${item%%=*}";src="${item#*=}"
	check_key "$key"
	[ "$key" != "$item" ]&&[ -f "$src" ]||{ echo "missing DTS input: $item" >&2;exit 2; }
	pre="$work/$key.dts"
	dtb="$work/$key.dtb"
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		-I"$LINUX/include" -I"$LINUX/scripts/dtc/include-prefixes" \
		${POSTED:+-I"$POSTED"} \
	-I"$LINUX/arch/arm64/boot/dts/qcom" -I"$(dirname "$src")" \
		-o "$pre" "$src"
	dtc -I dts -O dtb -@ -o "$dtb" "$pre" >"$work/$key.dtc.log" 2>&1
	src_hash="$(sha256sum "$src"|cut -d' ' -f1)"
	dtb_hash="$(sha256sum "$dtb"|cut -d' ' -f1)"
	printf '%s %s %s\n' "$key" "$src_hash" "$dtb_hash" >>"$manifest"
done

for item in "${DTBS[@]}";do
	key="${item%%=*}";src="${item#*=}"
	check_key "$key"
	[ "$key" != "$item" ]&&[ -f "$src" ]||{ echo "missing DTB input: $item" >&2;exit 2; }
	dtc -I dtb -O dtb -o "$work/$key.dtb" "$src" >"$work/$key.dtc.log" 2>&1
	src_hash="$(sha256sum "$src"|cut -d' ' -f1)"
	dtb_hash="$(sha256sum "$work/$key.dtb"|cut -d' ' -f1)"
	printf '%s %s %s\n' "$key" "$src_hash" "$dtb_hash" >>"$manifest"
done

[ -f "$O/test-initramfs.cpio" ]||{
	echo "missing $O/test-initramfs.cpio; build it first" >&2
	exit 2
}
rm -rf "$root"
mkdir -p "$root/pmic-fixtures"
(cd "$root"&&cpio -idmu --quiet <"$O/test-initramfs.cpio")
cp "$work"/*.dtb "$root/pmic-fixtures/"
cp "$manifest" "$root/pmic-fixtures/manifest"
(cd "$root"&&find . -mindepth 1 | sort |
	cpio --create --quiet --format=newc) >"$O/pmic-fixtures.cpio"
rm -rf "$root"
echo "wrote $O/pmic-fixtures.cpio"
