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
EXT4_SECTORS=49152
EXT4_EXTRA_SECTORS=$((EXT4_SECTORS-SECTORS_PER_IMAGE))
PARTITION_STARTS=(2048 34816 67584 116736)
CRASH_PARTITION_START=149504
ORPHAN_PARTITION_START=182272
ANDROID_STARTS=(215040 346112)
ANDROID_SECTORS=131072
CORRUPT_BLOCK_PARTITION_START=477184
CORRUPT_INODE_PARTITION_START=509952
REVOKE_PARTITION_START=542720
PROJECT_PARTITION_START=575488
OWNED_PARTITION_START=608256
CASEFOLD_PARTITION_START=641024
CASEFOLD_SECTORS=131072
ORPHAN_RECOVERY_PARTITION_START=772096
INODE128_PARTITION_START=804864
UUID_PARTITION_START=837632
NOLARGE_PARTITION_START=870400
REVOKE64_PARTITION_START=903680
DIRNLINK_PARTITION_START=936448
ORPHAN_QUOTA_PARTITION_START=969216
ORPHAN_QUOTA_BAD_PARTITION_START=1001984
OWNED_CHOWN_PARTITION_START=1034752
DISK_SECTORS=$((OWNED_CHOWN_PARTITION_START+SECTORS_PER_IMAGE+33))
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
	local disk="$1" index="$2" output="$3" sectors="$SECTORS_PER_IMAGE"
	[ "$index" != 2 ]||sectors="$EXT4_SECTORS"
	dd if="$disk" of="$output" bs=512 \
		skip="${PARTITION_STARTS[$index]}" count="$sectors" \
		status=none
}

fill_android_groups(){
	local image="$1" free_blocks free_blocks1 free_inodes index
	read -r free_blocks free_inodes < <(dumpe2fs "$image" 2>/dev/null|awk '
		/^Group 0:/{group=1;next}
		group&&/free blocks,/{print $1,$4;exit}')
	free_blocks1=$(dumpe2fs "$image" 2>/dev/null|awk '
		/^Group 1:/{group=1;next}
		group&&/free blocks,/{print $1;exit}')
	[ -n "$free_blocks" ]&&[ -n "$free_inodes" ]||return 1
	[ -n "$free_blocks1" ]||return 1
	debugfs -w -R "write /dev/null /fill" "$image" >/dev/null 2>&1
	debugfs -w -R "fallocate /fill 0 $((free_blocks+free_blocks1-2))" "$image" \
		>/dev/null 2>&1
	for index in $(seq 0 $((free_inodes-2)));do
		debugfs -w -R "write /dev/null /fill-inode-$index" "$image" \
			>/dev/null 2>&1
	done
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
}

create_casefold_image(){
	local image="$1" payload="$2"
	truncate -s "$((CASEFOLD_SECTORS*512))" "$image"
	# Casefold plus the Android stock-style legacy GDT checksums and
	# quota.  Project quota and verity are safe only because they force
	# read-only; leaving them out keeps this fixture's rw rejection
	# attributable to the casefold feature alone.
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O '^metadata_csum_seed,^orphan_file,^64bit,^flex_bg,^resize_inode,'\
'^metadata_csum,casefold,sparse_super,large_file,filetype,dir_index,'\
'ext_attr,has_journal,extent,huge_file,dir_nlink,extra_isize,uninit_bg,quota' \
		"$image"
	debugfs -w -R 'mkdir /normal' "$image" >/dev/null 2>&1
	debugfs -w -R 'mkdir /casefold' "$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /normal/file" "$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /casefold/MixedCase" "$image" >/dev/null 2>&1
	# Keep EXTENTS_FL: opening a debugfs-created directory with only the
	# casefold bit would make e2fsck treat its extent tree as corruption.
	debugfs -w -R 'set_inode_field /casefold flags 0x40080000' "$image" \
		>/dev/null 2>&1
	# debugfs bypasses quota accounting; repair that metadata before the
	# image is used as a clean read-only fixture.
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
}

create_disk(){
	local disk="$1" work cleanup payload acl long_target image index type mkfs_type features block blocksize sectors image_sectors
	local capdir tail_count tail_i htree_i orphan_a orphan_b
	local orphan_ino dirnlink_i quota_features
	work="$(mktemp -d "$(dirname "$disk")/test1-ext-image.XXXXXX")"
	printf -v cleanup 'rm -rf -- %q' "$work"
	trap "$cleanup" EXIT
	payload="$work/fixture.txt"
	printf 'persistent ext filesystem fixture\n' >"$payload"
	long_target=$(printf '%4000s' '' | tr ' ' x)
	printf '%0300d' 0 >"$work/label"
	quota_features='^metadata_csum_seed,^orphan_file,^64bit,^flex_bg,^metadata_csum,'\
'^resize_inode,sparse_super,large_file,filetype,dir_index,ext_attr,'\
'has_journal,extent,huge_file,dir_nlink,extra_isize,uninit_bg,quota'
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

	truncate -s "$((DISK_SECTORS*512))" "$disk"
	printf '%s\n' \
		'label: gpt' \
		'unit: sectors' \
		'' \
		"${PARTITION_STARTS[0]},$SECTORS_PER_IMAGE,linux" \
		"${PARTITION_STARTS[1]},$SECTORS_PER_IMAGE,linux" \
		"${PARTITION_STARTS[2]},$EXT4_SECTORS,linux" \
		"${PARTITION_STARTS[3]},$SECTORS_PER_IMAGE,linux" \
		"$CRASH_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$ORPHAN_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"${ANDROID_STARTS[0]},$ANDROID_SECTORS,linux" \
		"${ANDROID_STARTS[1]},$ANDROID_SECTORS,linux" \
		"$CORRUPT_BLOCK_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$CORRUPT_INODE_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$REVOKE_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$PROJECT_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$OWNED_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$CASEFOLD_PARTITION_START,$CASEFOLD_SECTORS,linux" \
		"$ORPHAN_RECOVERY_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$INODE128_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$UUID_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$NOLARGE_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$REVOKE64_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$DIRNLINK_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$ORPHAN_QUOTA_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$ORPHAN_QUOTA_BAD_PARTITION_START,$SECTORS_PER_IMAGE,linux" \
		"$OWNED_CHOWN_PARTITION_START,$SECTORS_PER_IMAGE,linux" | \
		sfdisk --quiet "$disk"

	for index in 0 1 2 3;do
		type="${FILESYSTEMS[$index]}"
		mkfs_type="$type"
		image="$work/$type.img"
		image_sectors="$SECTORS_PER_IMAGE"
		[ "$type" != ext4 ]||image_sectors="$EXT4_SECTORS"
		truncate -s "$((image_sectors*512))" "$image"
		features='^dir_index'
		if [ "$type" = ext4 ];then
			# Exercise the normal ext4 feature set: checksums and their
			# explicit seed, extents, 64-bit descriptors, flex_bg and an
			# internal journal. Orphan-file recovery is outside this driver.
			features='^orphan_file,resize_inode'
		fi
		if [ "$type" = ext4 ];then
			# Keep enough inodes for a directory index with an indirect level.
			mke2fs -q -F -t "$type" -b 4096 -N 12000 -O "$features" "$image"
		elif [ "$type" = ext4-journal ];then
			mkfs_type=ext4
			features='^dir_index,^metadata_csum,^metadata_csum_seed,^orphan_file,^dir_nlink'
			mke2fs -q -F -t "$mkfs_type" -O "$features" "$image"
		else
			mke2fs -q -F -t "$type" -O "$features" "$image"
		fi
		debugfs -w -R "write $payload fixture.txt" "$image" >/dev/null 2>&1
		if [ "$type" = ext4 ];then
			blocksize=$(dumpe2fs -h "$image" 2>/dev/null|awk '/^Block size:/ {print $3}')
			[ -n "$blocksize" ]
			debugfs -w -R 'mkdir /htree' "$image" >/dev/null 2>&1
			: >"$work/htree.cmd"
			htree_i=0
			while [ "$htree_i" -lt 9000 ];do
			if [ "$htree_i" = 0 ]||[ "$htree_i" = 519 ]||[ "$htree_i" = 8999 ];then
					printf 'write %s /htree/htree-%03d-%0220d\n' \
						"$payload" "$htree_i" "$htree_i" >>"$work/htree.cmd"
				else
					printf 'write /dev/null /htree/htree-%03d-%0220d\n' \
						"$htree_i" "$htree_i" >>"$work/htree.cmd"
				fi
				htree_i=$((htree_i+1))
			done
			debugfs -w -f "$work/htree.cmd" "$image" >/dev/null 2>&1
			e2fsck -fyD "$image" >/dev/null 2>&1||:
			e2fsck -fn "$image" >/dev/null
			debugfs -R 'htree_dump /htree' "$image" 2>/dev/null|\
				grep -q 'Indirect levels: 1'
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
				# Refresh the xattr checksum after changing the shared-block refcount.
				e2fsck -fy "$image" >/dev/null 2>&1||:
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
				# Refresh the xattr checksum after changing the shared-block refcount.
				e2fsck -fy "$image" >/dev/null 2>&1||:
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
			debugfs -w -R "write $payload caps-remove" "$image" >/dev/null 2>&1
			debugfs -w -R "ea_set -f $work/capability caps-remove security.capability" "$image" >/dev/null 2>&1
			tail_count=$(((blocksize-12)/12-2))
			debugfs -w -R 'mkdir /tail' "$image" >/dev/null 2>&1
			: >"$work/tail.cmd"
			tail_i=0
			while [ "$tail_i" -lt "$tail_count" ];do
				printf 'write /dev/null /tail/a%03d\n' "$tail_i" >>"$work/tail.cmd"
				tail_i=$((tail_i+1))
			done
			debugfs -w -f "$work/tail.cmd" "$image" >/dev/null 2>&1
			[ "$(debugfs -R 'stat /tail' "$image" 2>/dev/null|awk '/Size:/ {print $NF;exit}')" = "$blocksize" ]
			head -c $((8*blocksize)) /dev/zero|tr '\0' Z >"$work/fragmented"
			debugfs -w -R "write $work/fragmented /fragmented" "$image" >/dev/null 2>&1
			debugfs -w -R 'punch /fragmented 0 0' "$image" >/dev/null 2>&1
			debugfs -w -R 'punch /fragmented 2 2' "$image" >/dev/null 2>&1
			debugfs -w -R 'punch /fragmented 4 4' "$image" >/dev/null 2>&1
			debugfs -w -R 'punch /fragmented 6 6' "$image" >/dev/null 2>&1
			e2fsck -fn "$image" >/dev/null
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
	image="$work/android-stock.img"
	truncate -s "$((ANDROID_SECTORS*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O '^metadata_csum_seed,^orphan_file,^64bit,^flex_bg,^metadata_csum,'\
'^resize_inode,sparse_super,large_file,filetype,dir_index,ext_attr,'\
'has_journal,extent,huge_file,dir_nlink,extra_isize,uninit_bg,quota' \
		"$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	fill_android_groups "$image"
	dd if="$image" of="$disk" bs=512 \
		seek="${ANDROID_STARTS[0]}" conv=notrunc status=none
	image="$work/android-meta.img"
	truncate -s "$((ANDROID_SECTORS*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O '^metadata_csum_seed,^orphan_file,^flex_bg,^resize_inode,'\
'^uninit_bg,metadata_csum,64bit,sparse_super,large_file,filetype,'\
'dir_index,ext_attr,has_journal,extent,huge_file,dir_nlink,extra_isize,quota' \
		"$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	fill_android_groups "$image"
	dd if="$image" of="$disk" bs=512 \
		seek="${ANDROID_STARTS[1]}" conv=notrunc status=none
	image="$work/corrupt-block.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,metadata_csum' "$image"
	python3 "$TOPDIR/utils/ext-corrupt-bitmap.py" "$image" block
	dd if="$image" of="$disk" bs=512 \
		seek="$CORRUPT_BLOCK_PARTITION_START" conv=notrunc status=none
	image="$work/corrupt-inode.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,metadata_csum' "$image"
	python3 "$TOPDIR/utils/ext-corrupt-bitmap.py" "$image" inode
	dd if="$image" of="$disk" bs=512 \
		seek="$CORRUPT_INODE_PARTITION_START" conv=notrunc status=none
	image="$work/revoke.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file' "$image"
	python3 "$TOPDIR/utils/ext-revoke-image.py" "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$REVOKE_PARTITION_START" conv=notrunc status=none
	image="$work/project.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,project,quota' "$image"
	tune2fs -Q prjquota "$image" >/dev/null 2>&1
	dd if="$image" of="$disk" bs=512 \
		seek="$PROJECT_PARTITION_START" conv=notrunc status=none
	image="$work/owned.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O "$quota_features" "$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	for type in owned-write owned-del owned-victim owned-chown-uid \
		owned-chown-gid owned-chown-both;do
		debugfs -w -R "write $payload /$type" "$image" >/dev/null 2>&1
		orphan_ino=$(debugfs -R "stat /$type" "$image" 2>/dev/null|\
			awk '/Inode:/{print $2;exit}')
		[ -n "$orphan_ino" ]
		debugfs -w -R "sif <$orphan_ino> uid 1000" "$image" >/dev/null 2>&1
		debugfs -w -R "sif <$orphan_ino> gid 1000" "$image" >/dev/null 2>&1
	done
	debugfs -w -R "write $payload /owned-keep" "$image" >/dev/null 2>&1
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
	uino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^User quota inode: *//p')
	gino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group quota inode: *//p')
	[ -n "$uino" ]&&[ -n "$gino" ]
	python3 "$TOPDIR/utils/ext-quota-gap.py" "$image" "$uino" "$gino"
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$OWNED_PARTITION_START" conv=notrunc status=none
	image="$work/owned-chown.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O "$quota_features" "$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	for type in chown-uid chown-gid chown-both chown-trunc;do
		debugfs -w -R "write $payload /$type" "$image" >/dev/null 2>&1
		orphan_ino=$(debugfs -R "stat /$type" "$image" 2>/dev/null|\
			awk '/Inode:/{print $2;exit}')
		[ -n "$orphan_ino" ]
		debugfs -w -R "sif <$orphan_ino> uid 1000" "$image" >/dev/null 2>&1
		debugfs -w -R "sif <$orphan_ino> gid 1000" "$image" >/dev/null 2>&1
	done
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
	uino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^User quota inode: *//p')
	gino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group quota inode: *//p')
	[ -n "$uino" ]&&[ -n "$gino" ]
	python3 "$TOPDIR/utils/ext-quota-gap.py" "$image" "$uino" "$gino" dangling
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$OWNED_CHOWN_PARTITION_START" conv=notrunc status=none
	image="$work/casefold.img"
	create_casefold_image "$image" "$payload"
	dd if="$image" of="$disk" bs=512 \
		seek="$CASEFOLD_PARTITION_START" conv=notrunc status=none
	image="$work/orphan-recovery.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,^metadata_csum' "$image"
	debugfs -w -R "write $payload /orphan-a" "$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /orphan-b" "$image" >/dev/null 2>&1
	orphan_a=$(debugfs -R 'stat /orphan-a' "$image" 2>/dev/null|awk '/Inode:/{print $2;exit}')
	orphan_b=$(debugfs -R 'stat /orphan-b' "$image" 2>/dev/null|awk '/Inode:/{print $2;exit}')
	[ -n "$orphan_a" ]&&[ -n "$orphan_b" ]
	debugfs -w -R 'unlink /orphan-a' "$image" >/dev/null 2>&1
	debugfs -w -R 'unlink /orphan-b' "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_a> links_count 0" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_b> links_count 0" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_a> dtime $orphan_b" "$image" >/dev/null 2>&1
	debugfs -w -R "set_super_value last_orphan $orphan_a" "$image" >/dev/null 2>&1
	[ "$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^First orphan inode: *//p')" = "$orphan_a" ]
	dd if="$image" of="$disk" bs=512 \
		seek="$ORPHAN_RECOVERY_PARTITION_START" conv=notrunc status=none
	image="$work/inode128.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -I 128 \
		-O '^orphan_file,^metadata_csum_seed,^dir_nlink,^extra_isize' \
		"$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /owned128" "$image" >/dev/null 2>&1
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$INODE128_PARTITION_START" conv=notrunc status=none
	image="$work/uuid.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,resize_inode' "$image"
	debugfs -w -R "write $payload /before-uuid" "$image" >/dev/null 2>&1
	e2fsck -fn "$image" >/dev/null
	tune2fs -U random "$image" >/dev/null 2>&1
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$UUID_PARTITION_START" conv=notrunc status=none
	image="$work/nolarge.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,^large_file,resize_inode' "$image"
	debugfs -w -R "write $payload /small" "$image" >/dev/null 2>&1
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$NOLARGE_PARTITION_START" conv=notrunc status=none
	image="$work/revoke64.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file' "$image"
	python3 "$TOPDIR/utils/ext-revoke-image.py" "$image" 64bit >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$REVOKE64_PARTITION_START" conv=notrunc status=none
	image="$work/dirnlink.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -O '^orphan_file,^metadata_csum_seed' "$image"
	debugfs -w -R 'mkdir /overflow' "$image" >/dev/null 2>&1
	debugfs -w -R 'mkdir /overflow/child' "$image" >/dev/null 2>&1
	debugfs -w -R 'mkdir /outside' "$image" >/dev/null 2>&1
	: >"$work/dirnlink.cmd"
	dirnlink_i=0
	while [ "$dirnlink_i" -lt 520 ];do
		printf 'write /dev/null /overflow/entry-%03d-%048d\n' \
			"$dirnlink_i" "$dirnlink_i" >>"$work/dirnlink.cmd"
		dirnlink_i=$((dirnlink_i+1))
	done
	debugfs -w -f "$work/dirnlink.cmd" "$image" >/dev/null 2>&1
	e2fsck -fyD "$image" >/dev/null 2>&1||:
	debugfs -R 'htree_dump /overflow' "$image" 2>/dev/null|\
		grep -q 'Root node dump'
	debugfs -w -R 'sif /overflow links_count 1' "$image" >/dev/null 2>&1
	e2fsck -fn "$image" >/dev/null
	dd if="$image" of="$disk" bs=512 \
		seek="$DIRNLINK_PARTITION_START" conv=notrunc status=none
	image="$work/orphan-quota.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O "$quota_features" "$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /orphan-uid" "$image" >/dev/null 2>&1
	orphan_ino=$(debugfs -R 'stat /orphan-uid' "$image" 2>/dev/null|\
		awk '/Inode:/{print $2;exit}')
	[ -n "$orphan_ino" ]
	debugfs -w -R "sif <$orphan_ino> uid 1000" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> gid 1000" "$image" >/dev/null 2>&1
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
	debugfs -w -R 'unlink /orphan-uid' "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> links_count 0" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> dtime 0" "$image" >/dev/null 2>&1
	debugfs -w -R "set_super_value last_orphan $orphan_ino" "$image" \
		>/dev/null 2>&1
	dd if="$image" of="$disk" bs=512 \
		seek="$ORPHAN_QUOTA_PARTITION_START" conv=notrunc status=none
	image="$work/orphan-quota-bad.img"
	truncate -s "$((SECTORS_PER_IMAGE*512))" "$image"
	mke2fs -q -F -t ext4 -b 4096 -I 512 -g 256 -N 1024 \
		-O "$quota_features" "$image"
	tune2fs -Q usrquota,grpquota "$image" >/dev/null 2>&1
	debugfs -w -R "write $payload /orphan-bad" "$image" >/dev/null 2>&1
	e2fsck -fy "$image" >/dev/null 2>&1||:
	e2fsck -fn "$image" >/dev/null
	orphan_ino=$(debugfs -R 'stat /orphan-bad' "$image" 2>/dev/null|\
		awk '/Inode:/{print $2;exit}')
	[ -n "$orphan_ino" ]
	debugfs -w -R "sif <$orphan_ino> uid 2000" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> gid 2000" "$image" >/dev/null 2>&1
	debugfs -w -R 'unlink /orphan-bad' "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> links_count 0" "$image" >/dev/null 2>&1
	debugfs -w -R "sif <$orphan_ino> dtime 0" "$image" >/dev/null 2>&1
	debugfs -w -R "set_super_value last_orphan $orphan_ino" "$image" \
		>/dev/null 2>&1
	dd if="$image" of="$disk" bs=512 \
		seek="$ORPHAN_QUOTA_BAD_PARTITION_START" conv=notrunc status=none
	( cd "$(dirname "$disk")"&&
		sha256sum "$(basename "$disk")" >"$(basename "$disk").sha256" )
}

verify_resize_inode(){
	local image="$1" block_size first blocks bpg desc_size reserved
	local groups desc_blocks start end actual block
	block_size=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Block size: *//p')
	first=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^First block: *//p')
	blocks=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Block count: *//p')
	bpg=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Blocks per group: *//p')
	desc_size=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group descriptor size: *//p')
	reserved=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Reserved GDT blocks: *//p')
	if ! dumpe2fs -h "$image" 2>/dev/null|grep -Eq \
		'^Filesystem features:.*[[:space:]]resize_inode([[:space:]]|$)';then
		echo "ext4 image does not declare resize_inode" >&2
		return 1
	fi
	for block in "$block_size" "$first" "$blocks" "$bpg" "$desc_size" "$reserved";do
		case "$block" in
			''|*[!0-9]*)echo "ext4 resize geometry is malformed" >&2;return 1;;
		esac
	done
	if [ "$reserved" -le 0 ];then
		echo "ext4 resize_inode has no reserved GDT blocks" >&2
		return 1
	fi
	groups=$(((blocks-first+bpg-1)/bpg))
	desc_blocks=$(((groups*desc_size+block_size-1)/block_size))
	start=$((first+1+desc_blocks))
	end=$((start+reserved-1))
	actual=$(dumpe2fs "$image" 2>/dev/null|sed -n \
		'/^Group 0:/,/^Group 1:/{s/^[[:space:]]*Reserved GDT blocks at //p}'|head -1)
	if [ "$actual" != "$start-$end" ];then
		echo "ext4 reserved GDT range $actual is not $start-$end" >&2
		return 1
	fi
	for block in "$start" "$(((start+end)/2))" "$end";do
		if ! debugfs -R "testb $block" "$image" 2>/dev/null|grep -q 'marked in use';then
			echo "ext4 reserved GDT block $block is free" >&2
			return 1
		fi
	done
	if ! debugfs -R 'testi <7>' "$image" 2>/dev/null|grep -q 'marked in use';then
		echo "ext4 resize inode 7 is free" >&2
		return 1
	fi
	return 0
}

quota_usage(){
	local image="$1" ino="$2" id="$3" file="$4"
	debugfs -R "dump <$ino> $file" "$image" >/dev/null 2>&1||{
		echo missing
		return 0
	}
	python3 - "$file" "$id" <<'PY'
import struct
import sys
data = open(sys.argv[1], "rb").read()
qid = int(sys.argv[2])
block = 1
for depth in range(4):
    index = (qid >> ((3 - depth) * 8)) & 0xFF
    offset = block * 1024 + index * 4
    if offset + 4 > len(data):
        print("missing")
        sys.exit(0)
    block = struct.unpack_from("<I", data, offset)[0]
    if not block:
        print("missing")
        sys.exit(0)
offset = block * 1024
if offset + 1024 > len(data):
    print("missing")
    sys.exit(0)
slots = (1024 - 16) // 72
for index in range(slots):
    entry = offset + 16 + index * 72
    raw = data[entry:entry + 72]
    if not any(raw):
        continue
    if struct.unpack_from("<I", raw, 0)[0] == qid:
        inodes = struct.unpack_from("<Q", data, entry + 24)[0]
        space = struct.unpack_from("<Q", data, entry + 48)[0]
        print(f"{inodes} {space}")
        sys.exit(0)
print("missing")
PY
}

verify_clean_e2fsck(){
	local image="$1" label="$2" log r
	log=$(mktemp)
	e2fsck -fn "$image" >"$log" 2>&1
	r=$?
	if [ "$r" != 0 ];then
		cat "$log" >&2
		echo "$label verification failed" >&2
	fi
	rm -f "$log"
	return "$r"
}

verify_disk(){
	local disk="$1" work cleanup image index type status=0 actual expected payload
	local orphan_head uino gino uq gq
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
		if [ "$type" = ext4 ]&&! verify_resize_inode "$image";then
			status=1
		fi
		if [ "$type" = ext4 ];then
			htree_first="$(printf 'htree-000-%0220d' 0)"
			htree_last="$(printf 'htree-8999-%0220d' 8999)"
			for entry in /htree/created "/htree/$htree_last" /tail/last;do
				if ! debugfs -R "stat $entry" "$image" 2>/dev/null|\
					grep -q '^Inode:';then
					echo "ext4 regression fixture $entry is missing" >&2
					status=1
				fi
			done
			if debugfs -R "stat /htree/$htree_first" "$image" 2>/dev/null|\
				grep -q '^Inode:';then
				echo "deleted ext4 HTree fixture /htree/$htree_first is still present" >&2
				status=1
			fi
			if debugfs -R 'ea_list caps-remove' "$image" 2>/dev/null|\
				grep -q 'security.capability';then
				echo "ext4 removexattr fixture still has a capability" >&2
				status=1
			fi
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
	for index in 0 1;do
		image="$work/android-$index.img"
		dd if="$disk" of="$image" bs=512 \
			skip="${ANDROID_STARTS[$index]}" count="$ANDROID_SECTORS" \
			status=none
		if ! e2fsck -fn "$image";then
			echo "android profile $index verification failed" >&2
			status=1
		fi
		if dumpe2fs "$image" 2>/dev/null|sed -n '/^Group 1:/p'|grep -q INODE_UNINIT||
			dumpe2fs "$image" 2>/dev/null|sed -n '/^Group 2:/p'|grep -q BLOCK_UNINIT;then
			echo "android profile $index did not initialize lazy groups" >&2
			status=1
		fi
		if ! debugfs -R "stat /android/file-000" "$image" 2>/dev/null|\
			grep -q '^Inode:';then
			echo "android profile $index payload verification failed" >&2
			status=1
		fi
		if ! python3 "$TOPDIR/utils/ext-quota-journal-check.py" "$image";then
			echo "android profile $index quota writes bypassed JBD2" >&2
			status=1
		fi
	done
	image="$work/corrupt-block.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$CORRUPT_BLOCK_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	if e2fsck -fn "$image" >/dev/null 2>&1;then
		echo "corrupt block bitmap was not detected by e2fsck" >&2
		status=1
	fi
	image="$work/corrupt-inode.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$CORRUPT_INODE_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	if e2fsck -fn "$image" >/dev/null 2>&1;then
		echo "corrupt inode bitmap was not detected by e2fsck" >&2
		status=1
	fi
	image="$work/revoke.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$REVOKE_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "revoke image"||status=1
	if ! python3 "$TOPDIR/utils/ext-revoke-check.py" "$image";then
		echo "journal revoke ignored the later block reuse" >&2
		status=1
	fi
	image="$work/project.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$PROJECT_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "project quota image"||status=1
	image="$work/owned.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$OWNED_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "non-root quota image"||status=1
	if ! debugfs -R 'stat /owned-write' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]].*Size: *0([^0-9]|$)';then
		echo "chowned and truncated quota fixture state was lost" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned-new' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]].*Size: *4096([^0-9]|$)';then
		echo "root quota fixture was charged to the wrong entry" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned-chown-uid' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *1000[[:space:]]';then
		echo "uid-only quota chown did not persist" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned-chown-gid' "$image" 2>/dev/null|\
		grep -Eq '^User: *1000[[:space:]].*Group: *0[[:space:]]';then
		echo "gid-only quota chown did not persist" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned-chown-both' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]]';then
		echo "combined quota chown did not persist" >&2
		status=1
	fi
	if debugfs -R 'stat /owned-del' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "non-root quota unlink fixture was not removed" >&2
		status=1
	fi
	if debugfs -R 'stat /owned-keep' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "non-root quota rename source still exists" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned-victim' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]]';then
		echo "non-root quota rename victim was not replaced" >&2
		status=1
	fi
	uino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^User quota inode: *//p')
	gino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group quota inode: *//p')
	uq=$(quota_usage "$image" "$uino" 0 "$work/uq.bin")
	gq=$(quota_usage "$image" "$gino" 0 "$work/gq.bin")
	if [ "$uq" != "7 36864" ]||[ "$gq" != "7 36864" ];then
		echo "root quota usage after chown was not accounted (user=$uq group=$gq)" >&2
		status=1
	fi
	uq=$(quota_usage "$image" "$uino" 1000 "$work/uq.bin")
	gq=$(quota_usage "$image" "$gino" 1000 "$work/gq.bin")
	if [ "$uq" != "1 4096" ]||[ "$gq" != "1 4096" ];then
		echo "non-root quota usage was not accounted (user=$uq group=$gq)" >&2
		status=1
	fi
	image="$work/owned-chown.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$OWNED_CHOWN_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "chown quota image"||status=1
	if ! debugfs -R 'stat /chown-uid' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *1000[[:space:]]';then
		echo "uid-only chown fixture state was lost" >&2
		status=1
	fi
	if ! debugfs -R 'stat /chown-gid' "$image" 2>/dev/null|\
		grep -Eq '^User: *1000[[:space:]].*Group: *0[[:space:]]';then
		echo "gid-only chown fixture state was lost" >&2
		status=1
	fi
	if ! debugfs -R 'stat /chown-both' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]]';then
		echo "combined chown fixture state was lost" >&2
		status=1
	fi
	if ! debugfs -R 'stat /chown-trunc' "$image" 2>/dev/null|\
		grep -Eq '^User: *0[[:space:]].*Group: *0[[:space:]].*Size: *0([^0-9]|$)';then
		echo "chowned quota fixture was not truncated" >&2
		status=1
	fi
	uino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^User quota inode: *//p')
	gino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group quota inode: *//p')
	uq=$(quota_usage "$image" "$uino" 0 "$work/uq.bin")
	gq=$(quota_usage "$image" "$gino" 0 "$work/gq.bin")
	if [ "$uq" != "5 28672" ]||[ "$gq" != "5 28672" ];then
		echo "transferred quota usage for root was not accounted (user=$uq group=$gq)" >&2
		status=1
	fi
	uq=$(quota_usage "$image" "$uino" 1000 "$work/uq.bin")
	gq=$(quota_usage "$image" "$gino" 1000 "$work/gq.bin")
	if [ "$uq" != "1 4096" ]||[ "$gq" != "1 4096" ];then
		echo "old owner quota usage after chown was not debited (user=$uq group=$gq)" >&2
		status=1
	fi
	image="$work/casefold.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$CASEFOLD_PARTITION_START" count="$CASEFOLD_SECTORS" \
		status=none
	verify_clean_e2fsck "$image" "casefold image"||status=1
	if ! dumpe2fs -h "$image" 2>/dev/null|grep -Eq \
		'^Filesystem features:.*[[:space:]]casefold([[:space:]]|$)';then
		echo "casefold image is missing the casefold feature" >&2
		status=1
	fi
	if ! debugfs -R 'stat /casefold' "$image" 2>/dev/null|grep -q 'Flags: 0x40080000';then
		echo "casefold directory flag is missing" >&2
		status=1
	fi
	if ! debugfs -R "dump /normal/file $actual" "$image" >/dev/null 2>&1||
		! cmp "$payload" "$actual";then
		echo "casefold normal-directory payload verification failed" >&2
		status=1
	fi
	unlink "$actual" 2>/dev/null||true
	image="$work/orphan-recovery.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$ORPHAN_RECOVERY_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "orphan recovery image"||status=1
	for entry in /orphan-a /orphan-b;do
		if debugfs -R "stat $entry" "$image" 2>/dev/null|grep -q '^Inode:';then
			echo "orphan recovery left $entry allocated" >&2
			status=1
		fi
	done
	orphan_head=$(dumpe2fs -h "$image" 2>/dev/null|\
		sed -n 's/^First orphan inode: *//p')
	if [ -n "$orphan_head" ]&&[ "$orphan_head" != 0 ];then
		echo "orphan recovery left superblock orphan $orphan_head" >&2
		status=1
	fi
	for entry in /probe /probe2;do
		if ! debugfs -R "stat $entry" "$image" 2>/dev/null|grep -q '^Inode:';then
			echo "orphan recovery did not keep the filesystem writable" >&2
			status=1
		fi
	done
	image="$work/inode128.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$INODE128_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "128-byte inode image"||status=1
	if [ "$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Inode size: *//p')" != 128 ];then
		echo "128-byte inode fixture lost its inode size" >&2
		status=1
	fi
	if ! debugfs -R 'stat /owned128' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "128-byte inode fixture is missing /owned128" >&2
		status=1
	fi
	image="$work/uuid.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$UUID_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "tune2fs UUID image"||status=1
	if ! debugfs -R 'stat /before-uuid' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "UUID fixture is missing /before-uuid" >&2
		status=1
	fi
	image="$work/nolarge.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$NOLARGE_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "no-large-file image"||status=1
	if ! debugfs -R 'stat /small' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "no-large-file fixture is missing /small" >&2
		status=1
	fi
	image="$work/revoke64.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$REVOKE64_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "64-bit revoke image"||status=1
	if ! python3 "$TOPDIR/utils/ext-revoke-check.py" "$image";then
		echo "64-bit journal revoke verification failed" >&2
		status=1
	fi
	image="$work/dirnlink.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$DIRNLINK_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "DIR_NLINK image"||status=1
	if ! debugfs -R 'stat /overflow' "$image" 2>/dev/null|\
		grep -Eq '^Links: *1([^0-9]|$)';then
		echo "DIR_NLINK sentinel link count was not preserved" >&2
		status=1
	fi
	if ! debugfs -R 'htree_dump /overflow' "$image" 2>/dev/null|\
		grep -q 'Root node dump';then
		echo "DIR_NLINK indexed directory lost its index" >&2
		status=1
	fi
	for entry in /overflow/child /outside/probe;do
		if ! debugfs -R "stat $entry" "$image" 2>/dev/null|\
			grep -q '^Inode:';then
			echo "DIR_NLINK fixture is missing $entry" >&2
			status=1
		fi
	done
	for entry in /overflow/newdir /outside/moved;do
		if debugfs -R "stat $entry" "$image" 2>/dev/null|\
			grep -q '^Inode:';then
			echo "DIR_NLINK fixture unexpectedly has $entry" >&2
			status=1
		fi
	done
	image="$work/orphan-quota.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$ORPHAN_QUOTA_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	verify_clean_e2fsck "$image" "non-root orphan quota image"||status=1
	uino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^User quota inode: *//p')
	gino=$(dumpe2fs -h "$image" 2>/dev/null|sed -n 's/^Group quota inode: *//p')
	uq=$(quota_usage "$image" "$uino" 1000 "$work/uq.bin")
	gq=$(quota_usage "$image" "$gino" 1000 "$work/gq.bin")
	if [ "$uq" != "0 0" ]||[ "$gq" != "0 0" ];then
		echo "non-root orphan quota was not released (user=$uq group=$gq)" >&2
		status=1
	fi
	orphan_head=$(dumpe2fs -h "$image" 2>/dev/null|\
		sed -n 's/^First orphan inode: *//p')
	if [ -n "$orphan_head" ]&&[ "$orphan_head" != 0 ];then
		echo "non-root orphan quota cleanup left orphan $orphan_head" >&2
		status=1
	fi
	if debugfs -R 'stat /orphan-uid' "$image" 2>/dev/null|grep -q '^Inode:';then
		echo "non-root orphan quota cleanup left /orphan-uid" >&2
		status=1
	fi
	if ! debugfs -R 'stat /probe' "$image" 2>/dev/null|\
		grep -Eq 'Size: *5([^0-9]|$)';then
		echo "non-root orphan quota cleanup did not keep /probe" >&2
		status=1
	fi
	image="$work/orphan-quota-bad.img"
	dd if="$disk" of="$image" bs=512 \
		skip="$ORPHAN_QUOTA_BAD_PARTITION_START" count="$SECTORS_PER_IMAGE" \
		status=none
	orphan_head=$(dumpe2fs -h "$image" 2>/dev/null|\
		sed -n 's/^First orphan inode: *//p')
	if [ -z "$orphan_head" ]||[ "$orphan_head" = 0 ];then
		echo "unsupported orphan quota owner was cleaned instead of read-only" >&2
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
need tune2fs
need dumpe2fs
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
