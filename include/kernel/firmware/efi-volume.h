/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_VOLUME_H
#define KERNEL_FIRMWARE_EFI_VOLUME_H

#include"efi-domain.h"

/* Copy and validate before publishing FV2 and DevicePath together. A nonzero
 * parent must expose a live FV2 protocol in this Runtime. Removed interface addresses remain
 * reserved until teardown, so cached methods cannot alias a new volume. */
extern efi_status efi_firmware_volume_publish(efi_domain*domain,const void*bytes,size_t size,uintn_t parent,uintn_t*handle);
extern efi_status efi_firmware_volume_remove(efi_domain*domain,uintn_t handle);

#endif
