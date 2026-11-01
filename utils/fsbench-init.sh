#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
mountpoint=/mnt/fsbench
mkdir -p "$mountpoint"
mount -t "$fsbench_fs" "$fsbench_drive" "$mountpoint"
if [ "$fsbench_fs" = erofs ];then
	/usr/bin/fsbench --filesystem "$fsbench_fs" --read-only "$mountpoint" >"$fsbench_output"
else
	/usr/bin/fsbench --filesystem "$fsbench_fs" "$mountpoint" >"$fsbench_output"
fi
umount "$mountpoint"
