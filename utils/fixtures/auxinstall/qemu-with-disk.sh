#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# The R14 launcher uses the same emulator for the DTB dump and the boot.
exec "$AUXINSTALL_QEMU" "$@" -drive "if=none,id=target,file=$AUXINSTALL_DISK,format=raw" \
	-device virtio-blk-pci,drive=target
