//
// Created by bigfoot on 2023/10/13.
//

#ifndef _AARCH64_MMU_H
#define _AARCH64_MMU_H
#include <defines.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <kernel/mm/memory.h>
#if PAGE_SIZE==0x1000
#define VIRT_ADDR_LEVEL 9
#endif
#define MMU_ROOT_LEVEL 0
#define MMU_LAST_LEVEL 3
#define ADDR_TO_PAGE(val)     ((((uintn_t)(val))&PHY_ADDR_MAX)/PAGE_SIZE)
#define ADDR_FROM_PAGE(val)   ((((uintn_t)(val))<<PAGE_SIZE_BITS)&PHY_ADDR_MAX)
#define VIRT_LEVEL_INDEX_MAX  BITMASK(VIRT_ADDR_LEVEL)
#define MMU_BLOCK_SIZE(level) (PAGE_SIZE<<((3-MIN(3,level))*VIRT_ADDR_LEVEL))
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

#if defined(HAVE_uint16_t)&&defined(HAVE_uint64_t)&&defined(cdecl_attr_packed)
union virt_addr_desc{
	struct{
		uint16_t blk_off:PAGE_SIZE_BITS;
		#if PAGE_SIZE==0x1000
		uint16_t l3_index:VIRT_ADDR_LEVEL; // bit 12 - 20
		uint16_t l2_index:VIRT_ADDR_LEVEL; // bit 21 - 29
		uint16_t l1_index:VIRT_ADDR_LEVEL; // bit 30 - 38
		uint16_t l0_index:VIRT_ADDR_LEVEL; // bit 39 - 47
		uint16_t resv0:64-VIRT_ADDR_LEVEL*4-PAGE_SIZE_BITS-1; // bit 48 - 62
		#else
		#error Unknown page size
		#endif
		uint16_t ttbr_sel:1;  // bit 63 - 63
	}cdecl_attr_packed;
	uint64_t address;
	void*pointer;
};
#define HAVE_virt_addr_desc
#if defined(static_assert)
static_assert(sizeof(virt_addr_desc)==sizeof(uint64_t),"virt_addr_desc size mismatch");
#endif
#endif

enum table_desc_type{
	TABLE_DESC_BLOCK    = 0,
	TABLE_DESC_TABLE    = 1,
	TABLE_DESC_BLOCK_L3 = 1,
};

#if defined(HAVE_bool)&&defined(HAVE_uint16_t)&&defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&defined(cdecl_attr_packed)
union table_desc{
	struct{
		bool valid:1;            // bit  0 -  0 (VB)
		table_desc_type type:1;  // bit  1 -  1 (TB)
		uint32_t resv0:10;       // bit  2 - 11
		uint64_t page:36;        // bit 12 - 47 Page number (4k)
		uint32_t resv1:16;       // bit 48 - 63
	}cdecl_attr_packed;
	struct{
		bool valid:1;            // bit  0 -  0 (VB)
		table_desc_type type:1;  // bit  1 -  1 (TB)
		uint16_t mair_index:3;   // bit  2 -  4
		bool non_secure:1;       // bit  5 -  5 (NS)
		bool unpriv_access:1;    // bit  6 -  6 (AP)
		bool unwritable:1;       // bit  7 -  7 (AP)
		bool shareable_inner:1;  // bit  8 -  8 (SH)
		bool shareable:1;        // bit  9 -  9 (SH)
		bool accessible:1;       // bit 10 - 10 (AF)
		bool not_global:1;       // bit 11 - 11 (NG)
		uint64_t page:36;        // bit 12 - 47 Page number (4k)
		uint32_t resv0:4;        // bit 48 - 51
		bool contiguous:1;       // bit 52 - 52
		bool priv_noexec:1;      // bit 53 - 53 (PXN) Privileged executable
		bool unpriv_noexec:1;    // bit 54 - 54 (UXN) Unprivileged executable
		bool exec_synced:1;      // bit 55 - 55 Only in a template, see arm64_mmu_block_descriptor
		bool replace:1;          // bit 56 - 56 Only in a template, the same
		uint16_t resv1:7;        // bit 57 - 63
	}cdecl_attr_packed block;
	struct{
		bool valid:1;            // bit  0 -  0 (VB)
		table_desc_type type:1;  // bit  1 -  1 (TB)
		uint32_t resv0:10;       // bit  2 - 11
		uint64_t page:36;        // bit 12 - 47
		uint32_t resv1:11;       // bit 48 - 58
		bool priv_noexec:1;      // bit 59 - 59 (PXN Table) Privileged executable
		bool unpriv_noexec:1;    // bit 60 - 60 (UXN Table) Unprivileged executable
		bool unpriv_access:1;    // bit 61 - 61 (AP Table)
		bool writable:1;         // bit 62 - 62 (AP Table)
		bool non_secure:1;       // bit 63 - 63 (NS Table)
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
#endif

#if defined(HAVE_mmu_table)
extern mmu_table mmu_tbl;
// the two roots built at boot: identity map and the kernel virtual map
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
extern void arm64_mmu_note_cpu(void);
extern void mmu_free_tbl(mmu_table*tbl);
extern void mmu_free_item_rec(table_desc*dsc,uint8_t level);
/* Clear a validated level3 leaf while retaining its parent tables/backing.
 * Caller serializes the tree, keeps backing pinned, and holds an inventory
 * update until the final broadcast TLBI completes. No page may be reused first. */
extern void mmu_clear_page_leaf_deferred(table_desc*dsc);
#define HAVE_mmu_clear_page_leaf_deferred
/* The same for count entries in a row of one table, with one cache clean. */
extern void mmu_clear_page_leaves_deferred(table_desc*dsc,size_t count);
#define HAVE_mmu_clear_page_leaves_deferred
extern void mmu_free_tbl_rec(mmu_table*tbl,uint8_t level);
extern table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level);
extern table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level);
/* Live callers hold the kernel mapping lock and supply the slot's VA. */
extern int mmu_item_set_next_tbl(table_desc*item,uint8_t level,mmu_table*next,uint64_t address,bool live);
extern int mmu_item_set_block(table_desc*item,uint8_t level,uint64_t phys,table_desc*template,uint64_t address,bool live);
extern int mmu_map_virt_to_phy(mmu_table*table,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags);
/* Map count pages for a user at consecutive addresses that one last-level table
 * covers and nothing is mapped at. Maps all or none; the caller serializes the tree. */
extern int mmu_map_pages(mmu_table*table,uint64_t virt,struct page*const*pages,size_t count,mem_type type,memory_map_flags flags);
#define HAVE_mmu_map_pages
extern int mmu_unmap_virt(mmu_table*table,uint64_t virt,size_t len);
/* Exclude early memory ranges while tolerating existing holes. */
extern int mmu_unmap_virt_sparse(mmu_table*table,uint64_t virt,size_t len);
extern void arch_mmu_activate(mmu_table*root);
extern void arch_mmu_deactivate(void);
#if defined(header_func)
#if \
	defined(HAVE_virt_addr_desc)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_uint16_t)&&\
	defined(UINT16_MAX)
header_func force_inline uint16_t virt_level_index(virt_addr_desc v,uint8_t level){
	switch(level){
		case 0:return v.l0_index;
		case 1:return v.l1_index;
		case 2:return v.l2_index;
		case 3:return v.l3_index;
		default:return UINT16_MAX;
	}
}
#endif
#endif
#endif
#endif
