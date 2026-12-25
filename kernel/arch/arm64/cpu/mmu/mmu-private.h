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
extern mmu_table*arm64_mmu_alloc_boot_table(void);
extern bool arm64_mmu_free_boot_table(mmu_table*table);
extern void arm64_mmu_free_subtree(table_desc desc,uint8_t level);
/* Only after all parent references and hardware walks have been retired. */
extern void arm64_mmu_free_retired_subtree(table_desc desc,uint8_t level);
extern void arm64_mmu_fill_block_flags(table_desc*item,mem_type type,memory_map_flags flags);
extern table_desc arm64_mmu_block_descriptor(uint8_t level,uint64_t phys,table_desc*template);
extern int arm64_mmu_table_descriptor(mmu_table*next,table_desc*desc);
/* Live changes must pass arm64_mmu_live_change_safe before publication. */
extern void arm64_mmu_replace_descriptor(table_desc*slot,uint8_t level,table_desc next,bool live);
extern bool arm64_mmu_live_change_safe(table_desc old,table_desc next,uint8_t level,bool bbml2);
extern bool arm64_mmu_kernel_live(void);
extern bool arm64_mmu_has_bbml2(mmu_table*root);
extern void arm64_mmu_log_table_cost(void);
extern int arm64_mmu_map_atomic(mmu_table*root,uint64_t address,uint64_t physical,size_t length,table_desc*template,bool live);
#ifdef CONFIG_SELFTEST
/* Only isolated test roots owned by the calling task may override features. */
extern void arm64_mmu_test_bbml2(mmu_table*root,int supported);
extern void arm64_mmu_bbm_test_install(table_desc*slot,void(*hook)(unsigned,uint64_t));
extern void arm64_mmu_map_fail(mmu_table*root,unsigned alloc,unsigned publish);
/* A refused overwrite in root is expected and does not warn, NULL for none. */
extern void arm64_mmu_map_expect_overwrite(mmu_table*root);
#endif
extern void arm64_mmu_inventory_leaf(table_desc desc,uint8_t level,bool add);
extern void arm64_mmu_inventory_pages(const table_desc*item,size_t count,bool add);
extern spinlock arm64_kernel_mapping_lock;
extern bool arm64_mmu_upper_is_private(mmu_table*root);
extern int arm64_mmu_upper_mapping_check_locked(mmu_table*root,uint64_t address,size_t size);
extern int arm64_mmu_upper_unmapping_check_locked(mmu_table*root,uint64_t address,size_t size);
extern void arm64_mmu_upper_slot_changed_locked(table_desc*slot);

#endif
