/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TLB_H
#define _KERNEL_TLB_H
#include<stdint.h>
/* Complete invalidation on every CPU before returning backing to allocators. */
extern void arch_flush_tlb_all(void);
extern void arch_flush_tlb_page(uintn_t address);
/* Complete any invalidation the architecture still needs after mapping. */
extern void arch_flush_tlb_after_map(uintn_t address);
#endif
