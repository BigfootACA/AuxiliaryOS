#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run against mkbootimg fixtures created by boot-fixtures.sh.
tool=$1
cd "$2" || exit 1
for image in boot3 boot4 vendor3 vendor4 init; do
	mkdir "$image" || exit 1
	"$tool" unpack "$image.img" "$image" || exit 1
	expected=ramdisk
	[ "$image" != vendor4 ] || expected=vendor4-ramdisk
	cmp "$expected" "$image/ramdisk" || exit 1
	"$tool" repack "$image" "$image.out" || exit 1
	cmp "$image.img" "$image.out" || exit 1
done
