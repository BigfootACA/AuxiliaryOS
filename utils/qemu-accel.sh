#!/bin/sh
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Print the best QEMU accelerator for an AArch64 guest.  KVM is usable only
# when the host architecture matches, the current user can open /dev/kvm, and
# the selected QEMU binary was built with its KVM accelerator.

qemu=${1:-qemu-system-aarch64}
host_arch=${2:-$(uname -m)}
kvm_device=${3:-/dev/kvm}

if [ "$host_arch" = aarch64 ] &&
	[ -r "$kvm_device" ] && [ -w "$kvm_device" ] &&
	"$qemu" -accel help 2>/dev/null |
	grep -Eq '^[[:space:]]*kvm[[:space:]]*$';then
	printf '%s\n' kvm
else
	printf '%s\n' tcg
fi
