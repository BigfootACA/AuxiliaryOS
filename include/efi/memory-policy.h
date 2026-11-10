/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_MEMORY_POLICY_H
#define EFI_MEMORY_POLICY_H
#include"efi_types.h"

static inline bool efi_memory_keep_dma(efi_memory_type type,bool stopped){
	return !stopped&&(type==efi_bs_code||type==efi_bs_data||type==efi_loader_code||type==efi_loader_data);
}
#endif
