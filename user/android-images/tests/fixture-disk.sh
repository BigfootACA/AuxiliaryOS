#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
tests=$(dirname "$0")
disk=$2
root=$3
case "$1" in
prepare)
	mkdir "$root"
	sh "$tests/fixtures.sh" "$root"
	sh "$tests/boot-fixtures.sh" "$root"
	python3 "$tests/../../fastbootd/tests/packets.py" "$root"
	python3 "$tests/malformed-super.py" "$root/super.img" "$root"
	truncate -s 32M "$disk"
	mke2fs -q -F -t ext2 -O '^dir_index' -d "$root" "$disk"
	;;
check)
	for image in super signed unsigned; do
		debugfs -R "dump /$image.img $root/$image.result" "$disk"
		test -s "$root/$image.result"
	done
	lpdump -s 1 "$root/super.result" >"$root/lpdump.log"
	grep -q 'Name: root_b' "$root/lpdump.log"
	grep -q 'Name: install_b' "$root/lpdump.log"
	grep -q 'Maximum size: 1048576 bytes' "$root/lpdump.log"
	grep -q 'root_b (1024 sectors)' "$root/lpdump.log"
	grep -q 'Name: scratch_b' "$root/lpdump.log"
	grep -q 'scratch_b (8 sectors)' "$root/lpdump.log"
	python3 "$tests/../../fastbootd/tests/check-image.py" "$root"
	cmp "$root/signed.img" "$root/signed.result"
	avbtool info_image --image "$root/unsigned.result" >"$root/avbtool.log"
	grep -Eq '^Flags:[[:space:]]+1$' "$root/avbtool.log"
	grep -Eq '^Rollback Index:[[:space:]]+37$' "$root/avbtool.log"
	;;
*) exit 2 ;;
esac
