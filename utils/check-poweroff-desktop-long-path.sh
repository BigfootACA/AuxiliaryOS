#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Run the desktop poweroff test with a deliberately long O= path.  The path
# used for QMP and serial sockets must stay below the AF_UNIX sun_path limit.
#
# Usage: $0 [BUILD_DIR]

set -eu

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${1:-${O:-$TOPDIR/build-codex}}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
[ -d "$BUILD_DIR" ]||{
	echo "build directory does not exist: $BUILD_DIR" >&2
	exit 2
}
BUILD_DIR="$(cd "$BUILD_DIR" && pwd)"
for file in kernel.kern test-initramfs.cpio;do
	[ -f "$BUILD_DIR/$file" ]||{
		echo "missing build artifact: $BUILD_DIR/$file" >&2
		exit 2
	}
done

CHECK_ROOT="$BUILD_DIR/harness-long-path-check.$$"
LONG_ROOT="$CHECK_ROOT"
while [ ${#LONG_ROOT} -lt 160 ];do
	LONG_ROOT="$LONG_ROOT/deliberately-long-build-path"
done
LONG_BUILD="$LONG_ROOT/build"
OUTPUT="$LONG_ROOT/kernel-tests.check/poweroff-desktop"
OLD_SOCKET="$OUTPUT/qmp"

cleanup(){
	if [ "${KEEP:-0}" = 1 ];then
		echo "long-path artifacts kept in $CHECK_ROOT" >&2
		return
	fi
	case "$CHECK_ROOT" in
		"$BUILD_DIR"/*)
			for pass in 1 2 3;do
				[ ! -e "$CHECK_ROOT" ]&&return
				find "$CHECK_ROOT" -depth -delete 2>/dev/null||true
			done
			[ ! -e "$CHECK_ROOT" ]||{
				echo "failed to remove $CHECK_ROOT" >&2
				exit 1
			}
			;;
	esac
}
trap cleanup EXIT

if [ ${#OLD_SOCKET} -le 108 ];then
	echo "test path is not long enough: $OLD_SOCKET" >&2
	exit 2
fi

mkdir -p "$LONG_BUILD" "$OUTPUT"
ln -s "$BUILD_DIR/kernel.kern" "$LONG_BUILD/kernel.kern"
ln -s "$BUILD_DIR/test-initramfs.cpio" "$LONG_BUILD/test-initramfs.cpio"

QEMU="${QEMU:-qemu-system-aarch64}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
export QEMU QEMU_ACCEL

echo "long O= $LONG_BUILD"
echo "socket path without the fix would be ${#OLD_SOCKET} bytes: $OLD_SOCKET"
python3 "$TOPDIR/utils/test-poweroff-desktop.py" --build "$LONG_BUILD" \
	--output "$OUTPUT" --timeout "${TIMEOUT:-15}"
