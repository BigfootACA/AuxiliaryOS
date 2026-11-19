#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Build or verify the partitioned ext2/ext3/ext4 regression disk.  The first
# four partitions exercise writable mounts and journal fallback; the last two
# carry crash-replay and unsupported-feature images.

set -eu

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
SECTORS_PER_IMAGE=32768
PARTITION_STARTS=(2048 34816 67584 100352)
CRASH_PARTITION_START=133120
ORPHAN_PARTITION_START=165888
FILESYSTEMS=(ext2 ext3 ext4 ext4-journal)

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
	dd if="$disk" of="$output" bs=1M iflag=skip_bytes,count_bytes \
		skip="$((PARTITION_STARTS[$index]*512))" \
		count="$((SECTORS_PER_IMAGE*512))" \
		status=none
}

create_disk(){
	local disk="$1" work cleanup payload acl long_target image index type mkfs_type features block blocksize sectors
	local capdir
	work="$(mktemp -d "$(dirname "$disk")/test1-ext-image.XXXXXX")"
	printf -v cleanup 'rm -rf -- %q' "$work"
	trap "$cleanup" EXIT
	payload="$work/fixture.txt"
	printf 'persistent ext filesystem fixture\n' >"$payload"
	long_target=$(printf '%4000s' '' | tr ' ' x)
	printf '%0300d' 0 >"$work/label"
	printf '%048d' 0 >"$work/padding"
	printf '\001\000\000\002\000\040\000\000\000\000\000\000\000\000\000\000\000\000\000\000' >"$work/capability"
	printf '\001\000\000\004\000\040\000\000\000\000\000\000\000\000\000\000\000\000\000\000' >"$work/capability-revision"
	printf '\001\000\000\002' >"$work/capability-short"
	acl="$work/fixture.acl"
	python3 -c '
import struct
import sys

entries = [(1, 6, 0), (2, 4, 1002), (4, 0, 0), (16, 4, 0), (32, 0, 0)]
with open(sys.argv[1], "wb") as acl_file:
	acl_file.write(struct.pack("<I", 2))
	for entry in entries:
		acl_file.write(struct.pack("<HHI", *entry))
' "$acl"

	truncate -s 100M "$disk"
	printf '%s\n' \
		'label: gpt' \
		'unit: sectors' \
		'' \
		'2048,32768,linux' \
		'34816,32768,linux' \
		'67584,32768,linux' \
		'100352,32768,linux' \
		'133120,32768,linux' \
		'165888,32768,linux' | sfdisk --quiet "$disk"

	for index in 0 1 2 3;do
		type="${FILESYSTEMS[$index]}"
		mkfs_type="$type"
		image="$work/$type.img"
		truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
		features='^dir_index'
		if [ "$type" = ext4 ];then
			# Exercise the normal ext4 feature set: checksums and their
			# explicit seed, extents, 64-bit descriptors, flex_bg and an
			# internal journal. Orphan-file recovery is outside this driver.
			features='^orphan_file'
		fi
		if [ "$type" = ext4-journal ];then
			mkfs_type=ext4
			features='^dir_index,^metadata_csum,^metadata_csum_seed,^orphan_file,^dir_nlink'
		fi
		if [ "$type" = ext4 ];then
			mke2fs -q -F -t "$mkfs_type" -b 4096 -O "$features" "$image"
		elif [ -n "$features" ];then
			mke2fs -q -F -t "$mkfs_type" -O "$features" "$image"
		else
			mke2fs -q -F -t "$mkfs_type" "$image"
		fi
		debugfs -w -R "write $payload fixture.txt" "$image" >/dev/null 2>&1
		if [ "$type" = ext4 ];then
			if [ -s "${O:-}/user/ktests.stripped.elf" ];then
				debugfs -w -R "write $O/user/ktests.stripped.elf caps-exec" "$image" >/dev/null 2>&1
				debugfs -w -R 'sif caps-exec mode 0100755' "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/capability caps-exec security.capability" "$image" >/dev/null 2>&1
				debugfs -R "ea_get -f $work/capability-verify caps-exec security.capability" "$image" >/dev/null 2>&1
				cmp "$work/capability" "$work/capability-verify"
				for file in caps-write caps-chown caps-chown-same;do
					debugfs -w -R "write $payload $file" "$image" >/dev/null 2>&1
					debugfs -w -R "ea_set -f $work/capability $file security.capability" "$image" >/dev/null 2>&1
				done
				capdir=caps-dir-chown-same
				debugfs -w -R "mkdir $capdir" "$image" >/dev/null 2>&1
				debugfs -w -R "sif $capdir mode 0042775" "$image" >/dev/null 2>&1
				debugfs -w -R \
					"ea_set -f $work/capability $capdir security.capability" \
					"$image" >/dev/null 2>&1
				debugfs -w -R 'ea_set caps-write security.external keep' "$image" >/dev/null 2>&1
				debugfs -w -R "write $payload caps-external" "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/padding caps-external security.padding" "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/label caps-external security.external" "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/capability caps-external security.capability" "$image" >/dev/null 2>&1
				block="$(debugfs -R 'stat caps-external' "$image" 2>/dev/null | awk '/File ACL:/ {print $3}')"
				blocksize="$(dumpe2fs -h "$image" 2>/dev/null | awk '/^Block size:/ {print $3}')"
				[ "$block" -gt 0 ] && [ "$blocksize" -gt 0 ]
				debugfs -w -R "write $payload caps-shared" "$image" >/dev/null 2>&1
				sectors="$(debugfs -R 'stat caps-shared' "$image" 2>/dev/null | awk '/Blockcount:/ {print $4}')"
				debugfs -w -R "sif caps-shared file_acl $block" "$image" >/dev/null 2>&1
				debugfs -w -R "sif caps-shared blocks $((sectors+blocksize/512))" "$image" >/dev/null 2>&1
				printf '\002\000\000\000' | dd of="$image" bs=1 seek="$((block*blocksize+4))" conv=notrunc status=none
				[ "$(debugfs -R 'stat caps-shared' "$image" 2>/dev/null | awk '/File ACL:/ {print $3}')" = "$block" ]
				: >"$work/capability-verify"
				debugfs -R "ea_get -f $work/capability-verify caps-shared security.capability" "$image" >/dev/null 2>&1
				cmp "$work/capability" "$work/capability-verify"
				e2fsck -fn "$image" >/dev/null 2>&1
				debugfs -w -R "write $payload caps-duplicate" "$image" >/dev/null 2>&1
				debugfs -w -R 'sif caps-duplicate mode 0100755' "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/capability caps-duplicate security.capability" "$image" >/dev/null 2>&1
				[ "$(debugfs -R 'stat caps-duplicate' "$image" 2>/dev/null | awk '/File ACL:/ {print $3}')" = 0 ]
				: >"$work/capability-verify"
				debugfs -R "ea_get -f $work/capability-verify caps-duplicate security.capability" "$image" >/dev/null 2>&1
				cmp "$work/capability" "$work/capability-verify"
				sectors="$(debugfs -R 'stat caps-duplicate' "$image" 2>/dev/null | awk '/Blockcount:/ {print $4}')"
				debugfs -w -R "sif caps-duplicate file_acl $block" "$image" >/dev/null 2>&1
				debugfs -w -R "sif caps-duplicate blocks $((sectors+blocksize/512))" "$image" >/dev/null 2>&1
				printf '\003\000\000\000' | dd of="$image" bs=1 seek="$((block*blocksize+4))" conv=notrunc status=none
				: >"$work/capability-verify"
				debugfs -R "ea_get -f $work/capability-verify caps-duplicate security.capability" "$image" >/dev/null 2>&1
				cmp "$work/capability" "$work/capability-verify"
				for invalid in revision short;do
					debugfs -w -R "write $payload caps-$invalid" "$image" >/dev/null 2>&1
					debugfs -w -R "sif caps-$invalid mode 0100755" "$image" >/dev/null 2>&1
					debugfs -w -R "ea_set -f $work/capability-$invalid caps-$invalid security.capability" "$image" >/dev/null 2>&1
					debugfs -R "ea_get -f $work/capability-verify caps-$invalid security.capability" "$image" >/dev/null 2>&1
					cmp "$work/capability-$invalid" "$work/capability-verify"
				done
			fi
			debugfs -w -R 'ea_set fixture.txt security.auxlabel system_u:object_r:file_t:s0' "$image" >/dev/null 2>&1
			debugfs -w -R "write $payload external.txt" "$image" >/dev/null 2>&1
			debugfs -w -R "ea_set -f $work/label external.txt security.external" "$image" >/dev/null 2>&1
			debugfs -R "ea_get -f $work/verify external.txt security.external" "$image" >/dev/null 2>&1
			cmp "$work/label" "$work/verify"
			debugfs -w -R "write $payload acl.txt" "$image" >/dev/null 2>&1
			debugfs -w -R 'set_inode_field acl.txt uid 1000' "$image" >/dev/null 2>&1
			debugfs -w -R 'set_inode_field acl.txt gid 1001' "$image" >/dev/null 2>&1
			debugfs -w -R 'set_inode_field acl.txt mode 0100640' "$image" >/dev/null 2>&1
			debugfs -w -R "ea_set -f $acl acl.txt system.posix_acl_access" "$image" >/dev/null 2>&1
			debugfs -R "ea_get -f $work/acl-verify acl.txt system.posix_acl_access" "$image" >/dev/null 2>&1
			cmp "$acl" "$work/acl-verify"
			debugfs -w -R "symlink long-target $long_target" "$image" >/dev/null 2>&1
			debugfs -R 'stat long-target' "$image" 2>/dev/null |
				grep -q 'Size: 4000'
		fi
		if [ "$type" = ext4-journal ];then
			if [ -s "${O:-}/user/ktests.stripped.elf" ];then
				debugfs -w -R "write $O/user/ktests.stripped.elf caps-exec" "$image" >/dev/null 2>&1
				debugfs -w -R 'sif caps-exec mode 0100755' "$image" >/dev/null 2>&1
				debugfs -w -R "ea_set -f $work/capability caps-exec security.capability" "$image" >/dev/null 2>&1
			fi
			debugfs -w -R 'ea_set fixture.txt security.auxlabel system_u:object_r:file_t:s0' "$image" >/dev/null 2>&1
			debugfs -w -R "write $payload external.txt" "$image" >/dev/null 2>&1
			debugfs -w -R "ea_set -f $work/label external.txt security.external" "$image" >/dev/null 2>&1
			debugfs -R "ea_get -f $work/verify external.txt security.external" "$image" >/dev/null 2>&1
			cmp "$work/label" "$work/verify"
		fi
		dd if="$image" of="$disk" bs=1M oflag=seek_bytes \
			seek="$((PARTITION_STARTS[$index]*512))" \
			conv=notrunc,sparse status=none
	done
	image="$work/crash.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file' "$image"
	python3 "$TOPDIR/utils/ext-crash-image.py" "$image" "$payload"
	dd if="$image" of="$disk" bs=512 \
		seek="$CRASH_PARTITION_START" conv=notrunc status=none
	image="$work/orphan.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 "$image"
	dd if="$image" of="$disk" bs=512 \
		seek="$ORPHAN_PARTITION_START" conv=notrunc status=none
	( cd "$(dirname "$disk")"&&
		sha256sum "$(basename "$disk")" >"$(basename "$disk").sha256" )
}

verify_disk(){
	local disk="$1" work cleanup image index type status=0 actual expected payload
	work="$(mktemp -d "$(dirname "$disk")/test1-ext-verify.XXXXXX")"
	printf -v cleanup 'rm -rf -- %q' "$work"
	trap "$cleanup" EXIT
	actual="$work/renamed"
	expected="$work/expected"
	payload="$work/crash-payload"
	printf 'begin' >"$expected"
	truncate -s 4098 "$expected"
	printf 'persistent ext filesystem fixture\n' >"$payload"
	for index in 0 1 2 3;do
		type="${FILESYSTEMS[$index]}"
		image="$work/$type.img"
		extract_partition "$disk" "$index" "$image"
		if ! e2fsck -fn "$image";then
			echo "$type verification failed" >&2
			status=1
		fi
		if [ "$index" -le 2 ];then
			if ! debugfs -R "dump /work/renamed $actual" "$image" >/dev/null 2>&1||
				! cmp "$expected" "$actual";then
				echo "$type payload verification failed" >&2
				status=1
			fi
			unlink "$actual" 2>/dev/null||true
		fi
	done
	image="$work/crash.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$CRASH_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	if ! e2fsck -fn "$image";then
		echo "crash image verification failed" >&2
		status=1
	fi
	if ! debugfs -R "dump /crash.txt $actual" "$image" >/dev/null 2>&1||
		! cmp "$payload" "$actual";then
		echo "crash replay payload verification failed" >&2
		status=1
	fi
	image="$work/orphan.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$ORPHAN_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	if ! e2fsck -fn "$image";then
		echo "unsupported-feature image verification failed" >&2
		status=1
	fi
	return "$status"
}

[ "$#" = 2 ]||usage
need dd
need e2fsck
need mktemp
need debugfs
need cmp
need python3
need truncate
need sha256sum
case "$1" in
	create)
		need debugfs
		need dumpe2fs
		need mke2fs
		need sfdisk
		need truncate
		create_disk "$2"
		;;
	verify)verify_disk "$2";;
	*)usage;;
esac
