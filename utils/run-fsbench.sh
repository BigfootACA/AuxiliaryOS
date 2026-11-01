#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Run the userspace filesystem benchmark with fixed QEMU arguments.

set -eu

TOPDIR=$(cd "$(dirname "$0")/.."&&pwd)
BUILD_DIR=${BUILD_DIR:-$TOPDIR/build-codex}
QEMU=${QEMU:-qemu-system-aarch64}
MACHINE=${MACHINE:--machine virt,gic-version=3,its=off -accel tcg -cpu cortex-a72 -display none}
SMP=${SMP:-2}
MEMORY=${MEMORY:-512}
DRIVE=${DRIVE:-}
GUEST_DRIVE=${GUEST_DRIVE:-/dev/vda}
GUEST_OFFSET=${GUEST_OFFSET:-}
FS=${FS:-unknown}
MOUNT=${MOUNT:-/mnt}
LOG=${LOG:-$TOPDIR/fsbench.json}

self_check(){
	command -v "$QEMU" >/dev/null 2>&1||{ echo "missing $QEMU" >&2;return 1; }
	[ -s "$TOPDIR/user/fsbench/main.c" ]||{ echo "missing fsbench source" >&2;return 1; }
	[ -s "$TOPDIR/user/fsbench/main-entry.c" ]||{ echo "missing fsbench entry" >&2;return 1; }
	[ -s "$TOPDIR/libs/cjson/upstream/cJSON.c" ]||{ echo "missing cJSON source" >&2;return 1; }
	local binary="$BUILD_DIR/fsbench-selfcheck.bin"
	mkdir -p "$BUILD_DIR"
	cc -std=gnu23 -D_GNU_SOURCE -I"$TOPDIR/include" -I"$TOPDIR/include/arch" \
		-I"$TOPDIR/libs/cjson/upstream" "$TOPDIR/user/fsbench/main.c" \
		"$TOPDIR/user/fsbench/main-entry.c" \
		"$TOPDIR/libs/cjson/upstream/cJSON.c" -pthread -o "$binary"||return 1
	"$binary" --self-check >"$LOG"||return 1
	python3 - "$LOG" <<'PY'
import json, sys
with open(sys.argv[1]) as stream:
    result = json.load(stream)
assert result == dict(schema="auxiliaryos-fsbench-v1", status="ok",
    filesystem="self-check", directory="/fixture", sequential_read_mb_s=1,
    sequential_write_mb_s=2, random_read_qd1_iops=3, random_read_qd8_iops=4,
    fsync_ms=5, create_10k_s=6, stat_10k_s=7, list_5000_s=8), result
PY
}

run(){
	local initrd="$BUILD_DIR/test-initramfs.cpio" args json
	[ -s "$initrd" ]||{ echo "missing $initrd" >&2;return 1; }
	[ -n "$DRIVE" ]||{ echo "DRIVE is required" >&2;return 1; }
	[ "$MOUNT" = /mnt ]||{ echo "MOUNT must be /mnt for the guest mount point" >&2;return 1; }
	[ ! -e "$LOG.serial" ]||{ echo "refusing to overwrite $LOG.serial" >&2;return 1; }
	args="rdinit=/usr/bin/fsbench-init fsbench_drive=$GUEST_DRIVE fsbench_fs=$FS fsbench_mount=$MOUNT"
	[ -z "$GUEST_OFFSET" ]||args="$args fsbench_offset=$GUEST_OFFSET"
	timeout "${FSBENCH_TIMEOUT:-300}" "$QEMU" $MACHINE -smp "$SMP" \
		-m "$MEMORY" -kernel "$BUILD_DIR/kernel.kern" -initrd "$initrd" \
		-drive "if=none,file=$DRIVE,format=raw,id=fsbench" \
		-device virtio-blk-pci,drive=fsbench \
		-append "loglevel=6 usb_gadget_functions=adb poweroff_after_test $args" \
		-serial file:"$LOG.serial"
	json=$(grep -m1 '^{"schema":"auxiliaryos-fsbench-v1"' "$LOG.serial" || true)
	[ -n "$json" ]||return 1
	printf '%s\n' "$json" >"$LOG"
	grep -q '"schema":"auxiliaryos-fsbench-v1"' "$LOG"
}

case ${1:-} in
	--self-check)self_check;;
	run)shift
		[ "$#" -ge 3 ]||{ echo "Usage: $0 run DRIVE FS MOUNT [OUTPUT]" >&2;exit 2; }
		DRIVE=$1 FS=$2 MOUNT=$3 LOG=${4:-$LOG};run;;
	*)echo "Usage: $0 --self-check | run DRIVE FS MOUNT [OUTPUT]" >&2;exit 2;;
esac
