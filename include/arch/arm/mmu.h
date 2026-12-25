//
// Created by bigfoot on 2023/10/13.
//

#ifndef _ARM_MMU_H
#define _ARM_MMU_H
#include <defines.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel/mm/memory.h>
#if PAGE_SIZE==0x1000
#define VIRT_ADDR_LEVEL 9
#endif
#define MMU_ROOT_LEVEL       1
#define MMU_LAST_LEVEL       3
#define ADDR_TO_PAGE(val)    ((((uint64_t)(val))&PHY_ADDR_MAX)>>PAGE_SIZE_BITS)
#define ADDR_FROM_PAGE(val)  ((uintn_t)(((uint64_t)(val)<<PAGE_SIZE_BITS)&PHY_ADDR_MAX))
#define VIRT_LEVEL_INDEX_MAX BITMASK(VIRT_ADDR_LEVEL)
#define MMU_BLOCK_SIZE(level) (PAGE_SIZE<<((MMU_LAST_LEVEL-(level))*VIRT_ADDR_LEVEL))
#define MAIR_INDEX_DEFAULT       0
#define MAIR_INDEX_DEVICE        1
#define MAIR_INDEX_NON_CACHE     2
#define MAIR_INDEX_WRITE_THROUGH 3
#define MAIR_INDEX_WRITE_BACK    4

#ifndef _ASM_FILE
typedef union virt_addr_desc virt_addr_desc;
typedef enum table_desc_type table_desc_type;
typedef union table_desc table_desc;
typedef struct mmu_table mmu_table;

#if defined(HAVE_uint32_t)&&defined(cdecl_attr_packed)
union virt_addr_desc{
	struct{
		uint32_t blk_off:PAGE_SIZE_BITS;
		uint32_t l3_index:VIRT_ADDR_LEVEL;
		uint32_t l2_index:VIRT_ADDR_LEVEL;
		uint32_t l1_index:2;
	}cdecl_attr_packed;
	uint32_t address;
	void*pointer;
};
#define HAVE_virt_addr_desc
#if defined(static_assert)
static_assert(sizeof(virt_addr_desc)==sizeof(uint32_t),"virt_addr_desc size mismatch");
#endif
#endif

enum table_desc_type{
	TABLE_DESC_BLOCK    = 0,
	TABLE_DESC_TABLE    = 1,
	TABLE_DESC_BLOCK_L3 = 1,
};

#if defined(HAVE_uint64_t)&&defined(cdecl_attr_packed)
union table_desc{
	struct{
		uint64_t valid:1;
		uint64_t type:1;
		uint64_t resv0:10;
		uint64_t page:28;
		uint64_t resv1:24;
	}cdecl_attr_packed;
	struct{
		uint64_t valid:1;
		uint64_t type:1;
		uint64_t mair_index:3;
		uint64_t non_secure:1;
		uint64_t unpriv_access:1;
		uint64_t unwritable:1;
		uint64_t shareable_inner:1;
		uint64_t shareable:1;
		uint64_t accessible:1;
		uint64_t not_global:1;
		uint64_t page:28;
		uint64_t resv0:12;
		uint64_t contiguous:1;
		uint64_t priv_noexec:1;
		uint64_t unpriv_noexec:1;
		uint64_t resv1:9;
	}cdecl_attr_packed block;
	struct{
		uint64_t valid:1;
		uint64_t type:1;
		uint64_t resv0:10;
		uint64_t page:28;
		uint64_t resv1:19;
		uint64_t priv_noexec:1;
		uint64_t unpriv_noexec:1;
		uint64_t unpriv_no_access:1;
		uint64_t unwritable:1;
		uint64_t non_secure:1;
	}cdecl_attr_packed table;
	uint64_t value;
};
#define HAVE_table_desc
header_func bool mmu_leaf_writable(const table_desc*d){return !d->block.unwritable;}
header_func void mmu_leaf_wrprotect(table_desc*d){d->block.unwritable=true;}
// of user memory, though PROT_NONE may keep the user from it: that has no unpriv_access
header_func bool mmu_leaf_user(const table_desc*d){return d&&d->block.not_global;}
header_func bool mmu_leaf_user_access(const table_desc*d){return mmu_leaf_user(d)&&d->block.unpriv_access;}
header_func bool mmu_leaf_user_exec(const table_desc*d){return mmu_leaf_user_access(d)&&!d->block.unpriv_noexec;}
#if defined(static_assert)
static_assert(sizeof(table_desc)==sizeof(uint64_t),"table_desc size mismatch");
#endif
#endif

#if defined(HAVE_table_desc)
struct mmu_table{
	table_desc entry[PAGE_SIZE/sizeof(table_desc)];
};
#define HAVE_mmu_table
#if defined(static_assert)
static_assert(sizeof(mmu_table)==PAGE_SIZE,"mmu_table size mismatch");
#endif
#endif
#if defined(static_assert)
static_assert(PAGE_SIZE==0x1000,"page size mismatch");
static_assert(MMU_BLOCK_SIZE(1)==SIZE_1GB,"L1 block size mismatch");
static_assert(MMU_BLOCK_SIZE(2)==SIZE_2MB,"L2 block size mismatch");
static_assert(MMU_BLOCK_SIZE(3)==PAGE_SIZE,"L3 block size mismatch");
#endif

#if defined(HAVE_mmu_table)
extern mmu_table mmu_tbl;
extern mmu_table*mmu_linear_table;
extern mmu_table*mmu_virtual_table;
#endif
#if defined(HAVE_size_t)
extern size_t mmu_tbl_size;
#endif
#if defined(HAVE_uint64_t)
extern uint64_t mmu_tbl_usage;
#endif
extern mmu_table*mmu_alloc_tbl(void);
extern void mmu_free_tbl(mmu_table*tbl);
extern void mmu_free_item_rec(table_desc*dsc,uint8_t level);
extern void mmu_free_tbl_rec(mmu_table*tbl,uint8_t level);
extern table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level);
extern table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level);
extern int mmu_item_set_next_tbl(table_desc*item,uint8_t level,mmu_table*next);
extern void mmu_item_set_block(table_desc*item,uint8_t level,uint64_t phys,table_desc*template);
extern int mmu_map_virt_to_phy(mmu_table*table,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags);
extern int mmu_unmap_virt(mmu_table*table,uint64_t virt,size_t len);
/* Exclude early memory ranges while tolerating existing holes. */
extern int mmu_unmap_virt_sparse(mmu_table*table,uint64_t virt,size_t len);
extern void arch_mmu_activate(mmu_table*root);
extern void arch_mmu_deactivate(void);

#if defined(header_func)&&defined(HAVE_virt_addr_desc)&&defined(HAVE_uint16_t)&&defined(UINT16_MAX)
header_func force_inline uint16_t virt_level_index(virt_addr_desc v,uint8_t level){
	switch(level){
		case 1:return v.l1_index;
		case 2:return v.l2_index;
		case 3:return v.l3_index;
		default:return UINT16_MAX;
	}
}
#endif
#endif
#endif
