#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Build or verify the partitioned ext2/ext3/ext4 regression disk used by the
# one complete QEMU test run.  Keeping all three filesystems on one drive
# exercises the real partition and block-device paths without adding boots.

set -eu

SECTORS_PER_IMAGE=32768
PARTITION_STARTS=(2048 34816 67584)
FILESYSTEMS=(ext2 ext3 ext4)

usage(){
	echo "Usage: $0 create DISK" >&2
	echo "       $0 verify DISK" >&2
	exit 2
}

need(){
	command -v "$1" >/dev/null 2>&1||{
		echo "missing required tool: $1" >&2
		exit 2
	}
}

extract_partition(){
	local disk="$1" index="$2" output="$3"
	dd if="$disk" of="$output" bs=512 \
		skip="${PARTITION_STARTS[$index]}" count="$SECTORS_PER_IMAGE" \
		status=none
}

create_disk(){
	local disk="$1" work cleanup payload image index type features
	work="$(mktemp -d "$(dirname "$disk")/test1-ext-image.XXXXXX")"
	printf -v cleanup 'rm -rf -- %q' "$work"
	trap "$cleanup" EXIT
	payload="$work/fixture.txt"
	printf 'persistent ext filesystem fixture\n' >"$payload"
	printf '%0300d' 0 >"$work/label"

	truncate -s 52M "$disk"
	printf '%s\n' \
		'label: dos' \
		'unit: sectors' \
		'' \
		'2048,32768,83' \
		'34816,32768,83' \
		'67584,32768,83' | sfdisk --quiet "$disk"

	for index in 0 1 2;do
		type="${FILESYSTEMS[$index]}"
		image="$work/$type.img"
		truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
		features='^dir_index'
		if [ "$type" = ext4 ];then
			# Metadata checksums are separately accepted for read-only access;
			# this image intentionally exercises the writable non-checksummed
			# ext4 path, including extents and 64-bit group descriptors. Disable
			# the checksum-dependent seed/orphan features and unlimited directory
			# link counts as well so every metadata update remains verifiable.
			features='^dir_index,^metadata_csum,^metadata_csum_seed,^orphan_file,^dir_nlink'
		fi
		mke2fs -q -F -t "$type" -O "$features" "$image"
		debugfs -w -R "write $payload fixture.txt" "$image" >/dev/null 2>&1
		if [ "$type" = ext4 ];then
			debugfs -w -R 'ea_set fixture.txt security.auxlabel ext-label' "$image" >/dev/null 2>&1
			debugfs -w -R "write $payload external.txt" "$image" >/dev/null 2>&1
			debugfs -w -R "ea_set -f $work/label external.txt security.auxlabel" "$image" >/dev/null 2>&1
			debugfs -R "ea_get -f $work/verify external.txt security.auxlabel" "$image" >/dev/null 2>&1
			cmp "$work/label" "$work/verify"
		fi
		dd if="$image" of="$disk" bs=512 \
			seek="${PARTITION_STARTS[$index]}" conv=notrunc status=none
	done
}

verify_disk(){
	local disk="$1" work cleanup image index type status=0
	work="$(mktemp -d "$(dirname "$disk")/test1-ext-verify.XXXXXX")"
	printf -v cleanup 'rm -rf -- %q' "$work"
	trap "$cleanup" EXIT
	for index in 0 1 2;do
		type="${FILESYSTEMS[$index]}"
		image="$work/$type.img"
		extract_partition "$disk" "$index" "$image"
		if ! e2fsck -fn "$image";then
			echo "$type verification failed" >&2
			status=1
		fi
	done
	return "$status"
}

[ "$#" = 2 ]||usage
need dd
need e2fsck
need mktemp
case "$1" in
	create)
		need debugfs
		need mke2fs
		need sfdisk
		need truncate
		create_disk "$2"
		;;
	verify)verify_disk "$2";;
	*)usage;;
esac
