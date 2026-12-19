#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
export PATH=/bin:/usr/bin
mountpoint=/run/android-image-fixtures
mkdir -p "$mountpoint" || exit 1
mount -t ext2 -o rw /dev/vda "$mountpoint" || exit 1
status=0
negative=
grep -q 'lp_test_negative=1' /proc/cmdline && negative=negative
if sh /tests/android-images/boot-roundtrip.sh /bin/abootimg "$mountpoint"; then
	sh /tests/android-images/exercise.sh /bin/android-images \
		"$mountpoint/super.img" "$mountpoint/signed.img" \
		"$mountpoint/unsigned.img" "$mountpoint/key.avbpubkey" "$negative" || status=$?
	if [ "$status" -eq 0 ]; then
		sh /tests/android-images/fastbootd.sh "$mountpoint" || status=$?
	fi
else
	status=$?
fi
cd / || exit 1
sync
umount "$mountpoint" || umount -l "$mountpoint" || exit 1
[ "$status" -eq 0 ] || exit 1
printf '%s\n' 'Android image fixtures: all checks passed'
