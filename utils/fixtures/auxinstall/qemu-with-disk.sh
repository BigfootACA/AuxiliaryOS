#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# The R14 launcher uses the same emulator for the DTB dump and the boot.
if [ -n "${AUXINSTALL_REMOVABLE_DISK:-}" ];then
	exec "$AUXINSTALL_QEMU" "$@" \
		-drive "if=none,id=target,file=$AUXINSTALL_DISK,format=raw" \
		-device virtio-blk-pci,drive=target,addr=0x4 \
		-device qemu-xhci,id=auxinstall-usb \
		-drive "if=none,id=removable,file=$AUXINSTALL_REMOVABLE_DISK,format=raw" \
		-device usb-storage,bus=auxinstall-usb.0,drive=removable
fi
exec "$AUXINSTALL_QEMU" "$@" -drive "if=none,id=target,file=$AUXINSTALL_DISK,format=raw" \
	-device virtio-blk-pci,drive=target,addr=0x4
