#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run with an empty scratch directory and the abootimg binary.
set -eu
tool=$(realpath "$1")
cd "$2"
printf 'test kernel' > kernel
printf 'test initrd' > ramdisk
printf 'test dtb' > dtb
printf 'androidboot.test=1\n' > bootconfig
for v in 3 4; do
	mkdir "boot$v" "vendor$v"
	mkbootimg --header_version "$v" --kernel kernel --ramdisk ramdisk \
		--vendor_boot "vendor$v.img" --vendor_ramdisk ramdisk --dtb dtb \
		--cmdline test --vendor_cmdline vendor --output "boot$v.img"
	for img in boot vendor; do
		dir="$img$v"
		"$tool" unpack "$dir.img" "$dir"
		cmp ramdisk "$dir/ramdisk"
		"$tool" repack "$dir" "$dir.out"
		cmp "$dir.img" "$dir.out"
	done
done
mkdir init
mkbootimg --header_version 4 --ramdisk ramdisk --output init.img
"$tool" unpack init.img init
"$tool" repack init init.out
cmp init.img init.out
