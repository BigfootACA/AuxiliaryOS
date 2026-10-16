#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/../.." && pwd)"
profile_plugin="${EFI_PROFILE_PLUGIN:-$TOPDIR/build-agent2/utils/efi-profile/register-profile.so}"
: "${EFI_PROFILE_MAP:?Set EFI_PROFILE_MAP to the matching ELF map}"
: "${EFI_PROFILE_OUTPUT:?Set EFI_PROFILE_OUTPUT to a fresh output prefix}"
exec "${EFI_PROFILE_QEMU:-qemu-system-aarch64}" \
	-plugin "$profile_plugin,map=$EFI_PROFILE_MAP,out=$EFI_PROFILE_OUTPUT" "$@"
