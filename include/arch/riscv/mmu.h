#ifndef _RISCV_MMU_H
#define _RISCV_MMU_H
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#define RISCV_PAGE_SIZE_BITS 12
#define MMU_ROOT_LEVEL 0
#if defined(__riscv_xlen) && __riscv_xlen == 32
#define VIRT_ADDR_LEVEL 10
#define RISCV_MAX_LEVEL 2
#define RISCV_SUPERPAGE_SIZE SIZE_4MB
#define MMU_LAST_LEVEL 2
#else
#define VIRT_ADDR_LEVEL 9
#define RISCV_MAX_LEVEL 3
#define RISCV_SUPERPAGE_SIZE SIZE_2MB
#define MMU_LAST_LEVEL 3
#endif
#define VIRT_LEVEL_INDEX_MAX BITMASK(VIRT_ADDR_LEVEL)
#define RISCV_PTE_PROTNONE BIT(9)
#define MMU_BLOCK_SIZE(level) \
	(PAGE_SIZE << ((RISCV_MAX_LEVEL-MIN(RISCV_MAX_LEVEL, level))*VIRT_ADDR_LEVEL))
#if defined(__riscv_xlen) && __riscv_xlen == 32
/* Linux pgtable-32.h: Sv32 PPN is 22 bits, so physical addresses are 34 bits. */
#define RISCV_PTE_PPN_BITS 22
#define RISCV_PHY_ADDR_MAX ((uint64_t)BITMASK(PAGE_SIZE_BITS+RISCV_PTE_PPN_BITS))
#define RISCV_PTE_VALID(p) ((uint64_t)(p)<=RISCV_PHY_ADDR_MAX&&(uint64_t)(p)<=(uint64_t)UINTN_MAX)
#else
#define RISCV_PTE_PPN_BITS (PHY_ADDR_BITS-PAGE_SIZE_BITS)
#define RISCV_PHY_ADDR_MAX ((uint64_t)PHY_ADDR_MAX)
#define RISCV_PTE_VALID(p) ((uint64_t)(p)<=RISCV_PHY_ADDR_MAX)
#endif
#define ADDR_TO_PAGE(val) ((((uintn_t)(val))&PHY_ADDR_MAX)/PAGE_SIZE)
#define ADDR_FROM_PAGE(val) ((((uintn_t)(val))<<PAGE_SIZE_BITS)&PHY_ADDR_MAX)
typedef struct virt_addr_desc virt_addr_desc;
typedef struct mmu_table mmu_table;
struct virt_addr_desc{uintn_t address;};
enum table_desc_type{
	TABLE_DESC_BLOCK=0,
	TABLE_DESC_TABLE=1,
	TABLE_DESC_BLOCK_L3=1
};
typedef union table_desc table_desc;
union table_desc{
	struct{
		bool valid:1;
		bool read:1;
		bool write:1;
		bool exec:1;
		bool user:1;
		bool global:1;
		bool accessed:1;
		bool dirty:1;
		uintn_t reserved:2;
		uintn_t page:RISCV_PTE_PPN_BITS;
#if BIT_LEN - 10 - RISCV_PTE_PPN_BITS > 0
		uintn_t reserved2:BIT_LEN-10-RISCV_PTE_PPN_BITS;
#endif
	};
	struct{bool unwritable;}block;
	uintn_t value;
};
struct mmu_table{table_desc entry[PAGE_SIZE/sizeof(table_desc)];};
header_func bool table_desc_valid(table_desc*d){return d&&d->valid;}
header_func bool table_desc_protnone(const table_desc*d){
	return d&&!d->valid&&(d->value&RISCV_PTE_PROTNONE);
}
#define HAVE_table_desc_protnone
header_func bool table_desc_table(table_desc*d){return d&&d->valid&&!d->read&&!d->write&&!d->exec;}
header_func bool mmu_leaf_writable(const table_desc*d){return d&&d->valid&&(d->value&(1UL<<2));}
header_func void mmu_leaf_wrprotect(table_desc*d){if(d)d->value&=~(1UL<<2);}
header_func bool mmu_leaf_user(const table_desc*d){return d&&d->user;}
header_func bool mmu_leaf_user_access(const table_desc*d){return mmu_leaf_user(d)&&d->valid&&(d->value&(1UL<<1));}
header_func bool mmu_leaf_user_exec(const table_desc*d){return mmu_leaf_user(d)&&(d->value&(1UL<<3));}
extern mmu_table*mmu_alloc_tbl(void);
extern void mmu_free_tbl(mmu_table*);
extern void mmu_free_item_rec(table_desc*,uint8_t);
extern void mmu_free_tbl_rec(mmu_table*,uint8_t);
extern void mmu_clear_page_leaf_deferred(table_desc*);
#define HAVE_mmu_clear_page_leaf_deferred
extern table_desc*mmu_lookup_map(uintn_t,uint8_t*);
extern table_desc*mmu_lookup_map_in(mmu_table*,uintn_t,uint8_t*);
extern void mmu_item_set_next_tbl(table_desc*,uint8_t,mmu_table*);
extern void mmu_item_set_block(table_desc*,uint8_t,uint64_t,table_desc*);
extern int mmu_map_virt_to_phy(mmu_table*,uint64_t,uint64_t,size_t,mem_type,memory_map_flags);
extern int mmu_unmap_virt(mmu_table*,uint64_t,size_t);
extern void arch_mmu_activate(mmu_table*);
extern void arch_mmu_deactivate(void);
extern uintn_t riscv_kernel_satp;
#endif
