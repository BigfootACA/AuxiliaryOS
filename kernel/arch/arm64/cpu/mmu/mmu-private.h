/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_ARCH_ARM64_CPU_MMU_MMU_PRIVATE_H
#define KERNEL_ARCH_ARM64_CPU_MMU_MMU_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<platform.h>
#include<readable.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/page.h>
#include<kernel/mm/inventory.h>
#include<kernel/core/sections.h>
#include<mmu.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>
#include<reference/mair.h>
#include<reference/sctlr.h>
#include<reference/id_aa64mmfr0.h>

extern tcr_data arm64_default_tcr;
extern mair_data arm64_default_mair;
extern tcr_data arm64_mmu_setup_tcr(uintn_t bits);
extern mair_data arm64_mmu_setup_mair(void);
extern mmu_table*arm64_mmu_alloc_table_noreclaim(void);
extern void arm64_mmu_free_subtree(table_desc desc,uint8_t level);
/* Only after all parent references and hardware walks have been retired. */
extern void arm64_mmu_free_retired_subtree(table_desc desc,uint8_t level);
extern void arm64_mmu_fill_block_flags(table_desc*item,mem_type type,memory_map_flags flags);
extern void arm64_mmu_inventory_leaf(table_desc desc,uint8_t level,bool add);
extern spinlock arm64_kernel_mapping_lock;
extern bool arm64_mmu_upper_is_private(mmu_table*root);
extern int arm64_mmu_upper_mapping_check_locked(mmu_table*root,uint64_t address,size_t size);
extern int arm64_mmu_upper_unmapping_check_locked(mmu_table*root,uint64_t address,size_t size);
extern void arm64_mmu_upper_slot_changed_locked(table_desc*slot);

#endif
