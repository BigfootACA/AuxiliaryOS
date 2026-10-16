#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
for argument;do
	if [ "$argument" = -kernel ];then
		: "${EFI_HOST_PROFILE_DIRECTORY:?Set an owned output directory for QEMU JIT records}"
		cd "$EFI_HOST_PROFILE_DIRECTORY"
		exec "${EFI_HOST_PROFILE_QEMU:-qemu-system-aarch64}" -jitdump "$@"
	fi
done
exec "${EFI_HOST_PROFILE_QEMU:-qemu-system-aarch64}" "$@"
