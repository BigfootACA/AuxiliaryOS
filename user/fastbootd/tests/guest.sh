#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# root owns the disposable, offline lpmake image and both stream endpoints.
root=$1
tool=/bin/fastbootd
image=$root/super.img
mkdir -p /run || exit 1
mkdir /run/fastbootd.lock || exit 1
if "$tool" "$image" _b --write <"$root/edit.in" >"$root/actual"; then exit 1; fi
[ ! -s "$root/actual" ] || exit 1
rmdir /run/fastbootd.lock || exit 1
if "$tool" /dev/vda _b --write </dev/null >"$root/actual"; then exit 1; fi
[ ! -s "$root/actual" ] || exit 1
dd if="$image" of="$root/fastbootd-before" bs=4096 count=67 2>/dev/null || exit 1
for mode in readonly invalid version short header oversized edit; do
	rc=0
	if [ "$mode" = readonly ]; then
		"$tool" "$image" _b <"$root/$mode.in" >"$root/actual" || rc=$?
	else
		"$tool" "$image" _b --write <"$root/$mode.in" >"$root/actual" || rc=$?
	fi
	case "$mode:$rc" in
		readonly:0|invalid:0|edit:0|version:1|short:1|header:1|oversized:1) ;;
		*) echo "fastbootd $mode: unexpected exit $rc"; exit 1 ;;
	esac
	cmp "$root/actual" "$root/$mode.out" || exit 1
	if [ "$mode" != edit ]; then
		dd if="$image" of="$root/fastbootd-after" bs=4096 count=67 2>/dev/null || exit 1
		cmp "$root/fastbootd-before" "$root/fastbootd-after" || exit 1
	fi
done
rm "$root/fastbootd-before" "$root/fastbootd-after"
echo 'fastbootd wire and logical partition checks passed'
