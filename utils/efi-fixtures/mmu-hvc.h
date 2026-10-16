/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef UTILS_EFI_MMU_HVC_H
#define UTILS_EFI_MMU_HVC_H

#define EFI_MMU_HVC_EXIT 0x29
#define EFI_MMU_HVC_EC 0x16

#ifndef _ASM_FILE
#include<efi/efi_spec.h>
extern efi_status efi_mmu_hvc_exit(efi_handle image,uintn_t key,efi_status(*method)(efi_handle,uintn_t));
#endif
#endif
