#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Build or verify the populated read-only exFAT, NTFS and F2FS regression disk.

set -eu

SECTORS_PER_IMAGE=131072
PARTITION_STARTS=(2048 133120 264192 395264 526336 657408)
FILESYSTEMS=(exfat ntfs f2fs)
MOUNTED=
WORK=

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

root(){
	sudo -n "$@"
}

cleanup_image(){
	local status=$?
	[ -z "$MOUNTED" ]||root umount "$MOUNTED" 2>/dev/null||true
	[ -z "$WORK" ]||rm -rf -- "$WORK"
	exit "$status"
}

image_path(){
	local disk="$1" index="$2" output="$3"
	dd if="$disk" of="$output" bs=512 \
		skip="${PARTITION_STARTS[$index]}" count="$SECTORS_PER_IMAGE" \
		status=none
}

write_image(){
	local disk="$1" index="$2" image="$3"
	dd if="$image" of="$disk" bs=512 seek="${PARTITION_STARTS[$index]}" \
		conv=notrunc status=none
}

mount_exfat(){
	root mount -o "loop,uid=$(id -u),gid=$(id -g),umask=000,iocharset=utf8" "$1" "$2"
	MOUNTED="$2"
}

mount_ntfs(){
	root ntfs-3g -o "uid=$(id -u),gid=$(id -g),umask=000" "$1" "$2"
	MOUNTED="$2"
}

mount_f2fs(){
	root modprobe f2fs 2>/dev/null||true
	root mount -t f2fs "$1" "$2"
	MOUNTED="$2"
}

unmount(){
	root umount "$1"
	MOUNTED=
}

create_tree(){
	local tree="$1" unicode
	unicode=$(printf 'unicode-\344\270\226\347\225\214-\303\237.txt')
	mkdir -p "$tree/deep/one/two/three/four"
	printf 'read-only filesystem fixture\n' >"$tree/manifest.txt"
	printf 'deep leaf fixture\n' >"$tree/deep/one/two/three/four/leaf.txt"
	printf 'unicode fixture\n' >"$tree/$unicode"
	truncate -s 2M "$tree/big.bin"
	printf 'big-head\n'|dd of="$tree/big.bin" conv=notrunc status=none
	printf 'big-middle\n'|dd of="$tree/big.bin" bs=1 seek=1048576 conv=notrunc status=none
	printf 'big-tail\n'|dd of="$tree/big.bin" bs=1 seek=2097143 conv=notrunc status=none
	truncate -s 128K "$tree/sparse.bin"
	printf 'head\n'|dd of="$tree/sparse.bin" conv=notrunc status=none
	printf 'tail\n'|dd of="$tree/sparse.bin" bs=1 seek=131067 conv=notrunc status=none
	yes 'f2fs compression fixture line 0123456789'|head -n 4096 >"$tree/compressed.txt"
	dd if=/dev/urandom of="$tree/raw-unit.bin" bs=70001 count=1 status=none
}

create_exfat(){
	local image="$1" tree="$2" mount="$3"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mkfs.exfat -q -n rofs-exfat "$image" >/dev/null
	mount_exfat "$image" "$mount"
	cp -a --sparse=always "$tree/." "$mount/"
	sync
	unmount "$mount"
	fsck.exfat -n "$image" >/dev/null
}

ntfs_layout(){
	local image="$1"
	local bs spc cluster mft record_size
	bs=$(od -An -tu2 -j11 -N2 "$image")
	spc=$(od -An -tu1 -j13 -N1 "$image")
	cluster=$((bs*spc))
	mft=$(od -An -tu8 -j48 -N8 "$image")
	record_size=$(od -An -td1 -j64 -N1 "$image")
	if [ "$record_size" -lt 0 ];then
		record_size=$((1<<(-record_size)))
	else
		record_size=$((record_size*cluster))
	fi
	echo "$((mft*cluster)) $record_size"
}

ntfs_mark_compressed(){
	local image="$1" mount="$2" record base size attr data flags value
	record=$(ntfsinfo -F /compressed "$image" 2>/dev/null|
		sed -n 's/^Dumping Inode \([0-9][0-9]*\).*/\1/p'|head -1)
	[ -n "$record" ]||return 1
	read -r base size<<EOF
$(ntfs_layout "$image")
EOF
	[ "$(dd if="$image" bs=1 skip=$((base+record*size)) count=4 status=none)" = FILE ]||return 1
	attr=$(od -An -tu2 -j$((base+record*size+20)) -N2 "$image")
	[ "$(od -An -tx4 -j$((base+record*size+attr)) -N4 "$image"|tr -d ' ')" = 00000010 ]||return 1
	data=$(od -An -tu2 -j$((base+record*size+attr+20)) -N2 "$image")
	flags=$((base+record*size+attr+data+32))
	value=$(od -An -tx4 -j"$flags" -N4 "$image"|tr -d ' ')
	value=$((0x$value|0x800))
	printf "\\$(printf '%03o' $((value&255)))\\$(printf '%03o' $(((value>>8)&255)))\\$(printf '%03o' $(((value>>16)&255)))\\$(printf '%03o' $(((value>>24)&255)))"|
		dd of="$image" bs=1 seek="$flags" conv=notrunc status=none
	return 0
}

create_ntfs(){
	local image="$1" tree="$2" mount="$3"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mkfs.ntfs -q -F -L rofs-ntfs "$image" >/dev/null 2>&1
	mount_ntfs "$image" "$mount"
	cp -a --sparse=always "$tree/." "$mount/"
	ln "$mount/manifest.txt" "$mount/hardlink.txt"
	ln -s manifest.txt "$mount/symlink"
	mkdir "$mount/compressed"
	sync
	unmount "$mount"
	ntfs_mark_compressed "$image" "$mount"
	mount_ntfs "$image" "$mount"
	cp "$tree/compressed.txt" "$mount/compressed/compressed.txt"
	cp "$tree/raw-unit.bin" "$mount/compressed/raw-unit.bin"
	sync
	unmount "$mount"
	ntfsinfo -F /compressed/compressed.txt "$image" 2>/dev/null|
		grep -q 'Attribute flags:.*0x0001'
	ntfsfix -n "$image" >/dev/null
}

create_f2fs(){
	local image="$1" tree="$2" source="$3" mount="$4"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mkfs.f2fs -q -f -O extra_attr,compression,encrypt -l rofs-f2fs "$image" >/dev/null
	sload.f2fs -f "$source" -c -i txt -L 2 -a lz4 "$image" >/dev/null
	mount_f2fs "$image" "$mount"
	mkdir "$mount/encrypted"
	printf 'rofs encryption passphrase\n'|
		root script -qec "f2fscrypt add_key -S 0x00112233445566778899aabbccddeeff '$mount/encrypted' && printf 'encrypted fixture\\n' >'$mount/encrypted/secret.txt'" /dev/null >/dev/null
	sync
	unmount "$mount"
	fsck.f2fs --dry-run -f "$image" >/dev/null
}

create_disk(){
	local disk="$1" work tree source image corrupt index
	work=$(mktemp -d "$(dirname "$disk")/rofs-test-image.XXXXXX")
	WORK="$work"
	trap cleanup_image EXIT
	tree="$work/tree"
	source="$work/f2fs-tree"
	mkdir -p "$work/mnt" "$tree"
	create_tree "$tree"
	cp -a "$tree" "$source"
	ln "$source/manifest.txt" "$source/hardlink.txt"
	ln -s manifest.txt "$source/symlink"

	truncate -s "$(((PARTITION_STARTS[5]+SECTORS_PER_IMAGE)*512))" "$disk"
	{
		echo 'label: dos'
		echo 'unit: sectors'
		echo
		for index in 0 1 2 3 4 5;do
			echo "${PARTITION_STARTS[$index]},$SECTORS_PER_IMAGE,7"
		done
	}|sfdisk --quiet "$disk"

	image="$work/exfat.img"
	create_exfat "$image" "$tree" "$work/mnt"
	cp "$image" "$work/exfat-corrupt.img"
	printf '\0\0'|dd of="$work/exfat-corrupt.img" bs=1 seek=510 conv=notrunc status=none
	image="$work/ntfs.img"
	create_ntfs "$image" "$tree" "$work/mnt"
	cp "$image" "$work/ntfs-corrupt.img"
	read -r corrupt _<<EOF
$(ntfs_layout "$work/ntfs-corrupt.img")
EOF
	printf 'BAD!'|dd of="$work/ntfs-corrupt.img" bs=1 seek="$corrupt" conv=notrunc status=none
	image="$work/f2fs.img"
	create_f2fs "$image" "$tree" "$source" "$work/mnt"
	cp "$image" "$work/f2fs-corrupt.img"
	corrupt=$(od -An -tu4 -j$((1024+76)) -N4 "$work/f2fs-corrupt.img")
	dd if=/dev/zero of="$work/f2fs-corrupt.img" bs=4096 seek="$corrupt" count=1 conv=notrunc status=none
	dd if=/dev/zero of="$work/f2fs-corrupt.img" bs=4096 seek="$((corrupt+512))" count=1 conv=notrunc status=none

	for index in 0 1 2;do
		write_image "$disk" "$index" "$work/${FILESYSTEMS[$index]}.img"
		write_image "$disk" "$((index+3))" "$work/${FILESYSTEMS[$index]}-corrupt.img"
	done
	( cd "$(dirname "$disk")" && sha256sum "$(basename "$disk")" >"$(basename "$disk").sha256" )
}

verify_disk(){
	local disk="$1" work image index type
	work=$(mktemp -d "$(dirname "$disk")/rofs-test-verify.XXXXXX")
	WORK="$work"
	trap cleanup_image EXIT
	( cd "$(dirname "$disk")" && sha256sum -c --status "$(basename "$disk").sha256" )||{
		echo "read-only filesystem image changed" >&2
		return 1
	}
	for index in 0 1 2;do
		type="${FILESYSTEMS[$index]}"
		image="$work/$type.img"
		image_path "$disk" "$index" "$image"
		case "$type" in
			exfat)fsck.exfat -n "$image" >/dev/null;;
			ntfs)ntfsfix -n "$image" >/dev/null;;
			f2fs)fsck.f2fs --dry-run -f "$image" >/dev/null;;
		esac||{
			echo "$type verification failed" >&2
			return 1
		}
	done
}

[ "$#" = 2 ]||usage
case "$1" in
	create)
		need cp
		need dd
		need f2fscrypt
		need fsck.exfat
		need fsck.f2fs
		need mkfs.exfat
		need mkfs.f2fs
		need mkfs.ntfs
		need mktemp
		need ntfs-3g
		need ntfsfix
		need ntfsinfo
		need od
		need sfdisk
		need sha256sum
		need sload.f2fs
		need sudo
		need truncate
		need yes
		create_disk "$2"
		;;
	verify)
		need dd
		need fsck.exfat
		need fsck.f2fs
		need mktemp
		need ntfsfix
		need sha256sum
		verify_disk "$2"
		;;
	*)usage;;
esac
