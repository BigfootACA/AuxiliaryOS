/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _X86_64_MMU_H
#define _X86_64_MMU_H
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#define MMU_ROOT_LEVEL 0
#define MMU_LAST_LEVEL 3
#define VIRT_ADDR_LEVEL 9
#define VIRT_LEVEL_INDEX_MAX 511
#define MMU_BLOCK_SIZE(level) (PAGE_SIZE<<((3-(level))*VIRT_ADDR_LEVEL))
#define ADDR_TO_PAGE(val) (((uintn_t)(val)&PHY_ADDR_MAX)>>PAGE_SIZE_BITS)
#define ADDR_FROM_PAGE(val) (((uintn_t)(val)<<PAGE_SIZE_BITS)&PHY_ADDR_MAX)
typedef union table_desc{
	struct{
		uint64_t present:1,writable:1,user:1,write_through:1,uncached:1;
		uint64_t accessed:1,dirty:1,huge:1,global:1,valid:1,unused:2;
		uint64_t page:40,reserved:11,noexec:1;
	}cdecl_attr_packed;
	uint64_t value;
}table_desc;
#define HAVE_table_desc
typedef struct mmu_table{table_desc entry[512];}mmu_table;
#define HAVE_mmu_table
typedef union virt_addr_desc{uint64_t address;void*pointer;}virt_addr_desc;
#define HAVE_virt_addr_desc
static_assert(sizeof(table_desc)==8,"PTE size mismatch");
static_assert(sizeof(mmu_table)==PAGE_SIZE,"page table size mismatch");
header_func unsigned virt_level_index(virt_addr_desc v,uint8_t level){
	return (v.address>>(12+9*(3-level)))&511;
}
header_func bool mmu_leaf_writable(const table_desc*d){return d->writable;}
header_func void mmu_leaf_wrprotect(table_desc*d){d->writable=false;}
header_func bool mmu_leaf_user(const table_desc*d){return d&&d->user;}
header_func bool mmu_leaf_user_access(const table_desc*d){return mmu_leaf_user(d)&&d->present;}
header_func bool mmu_leaf_user_exec(const table_desc*d){return mmu_leaf_user(d)&&!d->noexec;}
extern mmu_table*mmu_linear_table;
extern mmu_table*mmu_virtual_table;
extern mmu_table*mmu_alloc_tbl(void);
extern void mmu_free_tbl(mmu_table*table);
extern void mmu_free_tbl_rec(mmu_table*table,uint8_t level);
extern void mmu_free_item_rec(table_desc*d,uint8_t level);
extern void mmu_clear_page_leaf_deferred(table_desc*d);
#define HAVE_mmu_clear_page_leaf_deferred
extern table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level);
extern table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level);
extern void mmu_item_set_next_tbl(table_desc*d,uint8_t level,mmu_table*next);
extern void mmu_item_set_block(table_desc*d,uint8_t level,uint64_t phys,table_desc*template);
extern int mmu_map_virt_to_phy(mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags);
extern int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len);
extern void arch_mmu_activate(mmu_table*root);
extern void arch_mmu_deactivate(void);
extern uintn_t x86_mmu_bootstrap(void);
#endif
