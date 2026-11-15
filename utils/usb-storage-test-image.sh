#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Build the disk the USB storage fixture brings up.  The image carries a
# partition table so that the guest sees a removable disk with a partition
# on it, the way a memory card or a USB stick does.  The guest gives the
# partition a filesystem itself.

set -eu

IMAGE_SIZE=64M
PARTITION_START=2048
PARTITION_SECTORS=129024

usage(){
	echo "Usage: $0 create DISK" >&2
	exit 2
}

need(){
	command -v "$1" >/dev/null 2>&1||{
		echo "missing required tool: $1" >&2
		exit 2
	}
}

create_disk(){
	local disk="$1"
	truncate -s "$IMAGE_SIZE" "$disk"
	printf '%s\n' \
		'label: dos' \
		'unit: sectors' \
		'' \
		"$PARTITION_START,$PARTITION_SECTORS,0c" | sfdisk --quiet "$disk"
}

[ "$#" = 2 ]||usage
case "$1" in
	create)
		need sfdisk
		need truncate
		create_disk "$2"
		;;
	*)usage;;
esac
