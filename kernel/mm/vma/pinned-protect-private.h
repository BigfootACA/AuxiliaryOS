/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_VMA_PINNED_PROTECT_PRIVATE_H
#define KERNEL_MM_VMA_PINNED_PROTECT_PRIVATE_H

#include"vma-private.h"

extern void mm_pinned_split_locked(mm_struct*mm,vm_area*area,uintn_t boundary,vm_area*tail);
extern int mm_pinned_remap_locked(mm_struct*mm,vm_area*area,uintn_t end,uint32_t prot);
extern void mm_pinned_merge_locked(mm_struct*mm,vm_area**released);

#endif
