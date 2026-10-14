/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_MMU_UPPER_H
#define ARCH_ARM64_MMU_UPPER_H

#include<arch/arm64/mmu.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>

typedef struct arm64_mmu_upper_space arm64_mmu_upper_space;

extern arm64_mmu_upper_space*arm64_mmu_upper_create(mmu_table*lower);
/* All users of lower must have stopped before destroying its upper space. */
extern void arm64_mmu_upper_destroy(arm64_mmu_upper_space*space);
extern bool arm64_mmu_upper_address(uint64_t address,size_t size);
extern int arm64_mmu_upper_map_page(arm64_mmu_upper_space*space,uint64_t virtual,uint64_t physical,mem_type type,memory_map_flags flags);
extern int arm64_mmu_upper_unmap_page(arm64_mmu_upper_space*space,uint64_t virtual);
/* Retire every owned guest subtree; shared kernel slots and the root survive.
 * The caller serializes guest mapping operations and retains space lifetime. */
extern int arm64_mmu_upper_clear(arm64_mmu_upper_space*space);
/* Invalidate owned leaves while keeping private table backing for reuse. */
extern int arm64_mmu_upper_invalidate(arm64_mmu_upper_space*space);
/* Root selection is generic architecture state, independent of EFI. */
extern mmu_table*arm64_mmu_upper_root_for(mmu_table*lower);
extern mmu_table*arm64_mmu_kernel_root(void);

#endif
