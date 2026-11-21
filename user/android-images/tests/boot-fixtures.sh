#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
cd "$1"
printf 'test kernel' >kernel
printf 'test initrd' >ramdisk
printf 'test dtb' >dtb
for version in 3 4; do
	mkbootimg --header_version "$version" --kernel kernel --ramdisk ramdisk \
		--cmdline test --output "boot$version.img"
done
mkbootimg --header_version 3 --pagesize 4096 --vendor_boot vendor3.img \
	--vendor_ramdisk ramdisk --dtb dtb --vendor_cmdline vendor
printf 'recovery ramdisk' >recovery
cat ramdisk recovery >vendor4-ramdisk
mkbootimg --header_version 4 --pagesize 4096 --vendor_boot vendor4.img \
	--ramdisk_type platform --ramdisk_name platform --vendor_ramdisk_fragment ramdisk \
	--ramdisk_type recovery --ramdisk_name recovery --vendor_ramdisk_fragment recovery \
	--dtb dtb --vendor_cmdline vendor
mkbootimg --header_version 4 --ramdisk ramdisk --output init.img
