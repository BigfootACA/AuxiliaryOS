#ifndef _RISCV_MMU_H
#define _RISCV_MMU_H
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#define RISCV_PAGE_SIZE_BITS 12
#define MMU_ROOT_LEVEL 0
#define VIRT_ADDR_LEVEL 9
#define VIRT_LEVEL_INDEX_MAX BITMASK(VIRT_ADDR_LEVEL)
#define MMU_BLOCK_SIZE(level) (PAGE_SIZE<<((3-MIN(3,level))*VIRT_ADDR_LEVEL))
#define ADDR_TO_PAGE(val) ((((uintn_t)(val))&PHY_ADDR_MAX)/PAGE_SIZE)
#define ADDR_FROM_PAGE(val) ((((uintn_t)(val))<<PAGE_SIZE_BITS)&PHY_ADDR_MAX)
typedef struct virt_addr_desc virt_addr_desc;
typedef struct table_desc table_desc;
typedef struct mmu_table mmu_table;
struct virt_addr_desc{uintn_t address;};
struct table_desc{uintn_t value;uintn_t page;bool valid;struct{bool unwritable;} block;};
struct mmu_table{table_desc entry[PAGE_SIZE/sizeof(table_desc)];};
header_func bool table_desc_valid(table_desc*d){return d&&d->valid;}
header_func bool table_desc_table(table_desc*d){return d&&d->valid&&!(d->value&14);}
header_func bool mmu_leaf_writable(const table_desc*d){return d&&d->valid&&!(d->value&(1UL<<2));}
header_func void mmu_leaf_wrprotect(table_desc*d){if(d)d->value&=~(1UL<<2);}
extern mmu_table*mmu_alloc_tbl(void);
extern void mmu_free_tbl(mmu_table*);
extern void mmu_free_item_rec(table_desc*,uint8_t);
extern void mmu_free_tbl_rec(mmu_table*,uint8_t);
extern void mmu_clear_page_leaf_deferred(table_desc*);
extern table_desc*mmu_lookup_map(uintn_t,uint8_t*);
extern table_desc*mmu_lookup_map_in(mmu_table*,uintn_t,uint8_t*);
extern void mmu_item_set_next_tbl(table_desc*,uint8_t,mmu_table*);
extern void mmu_item_set_block(table_desc*,uint8_t,uint64_t,table_desc*);
extern int mmu_map_virt_to_phy(mmu_table*,uint64_t,uint64_t,size_t,mem_type,memory_map_flags);
extern int mmu_unmap_virt(mmu_table*,uint64_t,size_t);
extern void arch_mmu_activate(mmu_table*);
extern void arch_mmu_deactivate(void);
#endif
