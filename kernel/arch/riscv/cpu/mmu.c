#include<defines.h>
#include<errno.h>
#include<kernel/mm/memory.h>
#include<mmu.h>
#include<platform.h>

static mmu_table boot_tables[64];
static mmu_table root_table;
static uintn_t boot_used;
static mmu_table*active_root;

static uintn_t index_for(uintn_t virt,uint8_t level){
	return (virt>>(PAGE_SIZE_BITS+VIRT_ADDR_LEVEL*level))&
		VIRT_LEVEL_INDEX_MAX;
}

mmu_table*mmu_alloc_tbl(void){
	if(boot_used>=ARRAYLEN(boot_tables))return NULL;
	return &boot_tables[boot_used++];
}

void mmu_free_tbl(mmu_table*table){(void)table;}
void mmu_free_item_rec(table_desc*item,uint8_t level){
	(void)level;if(item){item->value=0;item->page=0;item->valid=false;}
}
void mmu_free_tbl_rec(mmu_table*table,uint8_t level){(void)table;(void)level;}
void mmu_clear_page_leaf_deferred(table_desc*item){if(item){item->value=0;item->page=0;item->valid=false;}}

table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	mmu_table*table=root;
	uint8_t depth=0;
	if(level)*level=0;
	while(table&&depth<3){
		table_desc*item=&table->entry[index_for(virt,depth)];
		if(!table_desc_valid(item))return NULL;
		if(level)*level=depth;
		if(!table_desc_table(item))return item;
		table=(mmu_table*)(void*)ADDR_FROM_PAGE(item->value>>10);
		depth++;
	}
	return NULL;
}

table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){
	return mmu_lookup_map_in(active_root,virt,level);
}

void mmu_item_set_next_tbl(table_desc*item,uint8_t level,mmu_table*next){
	uintn_t phys;
	if(!item||!next||level>=3)return;
	phys=mm_virt_to_phys((uintn_t)next);
	item->value=((phys>>PAGE_SIZE_BITS)<<10)|RISCV_PTE_V;item->page=phys>>PAGE_SIZE_BITS;item->valid=true;
}

void mmu_item_set_block(
	table_desc*item,uint8_t level,uint64_t phys,table_desc*template
){
	if(!item||level==0)return;
	item->value=((phys>>PAGE_SIZE_BITS)<<10)|(template->value&0xfff);item->page=phys>>PAGE_SIZE_BITS;item->valid=true;
}

int mmu_map_virt_to_phy(
	mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,
	memory_map_flags flags
){
	if(!root||!len||virt%PAGE_SIZE||phys%PAGE_SIZE)return EINVAL;
	while(len){
		mmu_table*table=root;
		uint8_t depth;
		for(depth=0;depth<3;depth++){
			table_desc*item=&table->entry[index_for(virt,depth)];
			if(!table_desc_valid(item)){
				mmu_table*next=mmu_alloc_tbl();
				if(!next)return ENOMEM;
				mmu_item_set_next_tbl(item,depth,next);
				table=next;
			}else if(table_desc_table(item)){
				table=(mmu_table*)(void*)ADDR_FROM_PAGE(item->value>>10);
			}else break;
		}
		table_desc*item=&table->entry[index_for(virt,3)];
		uintn_t pte=((phys>>PAGE_SIZE_BITS)<<10)|RISCV_PTE_V;
		pte|=RISCV_PTE_R|RISCV_PTE_A|RISCV_PTE_D;
		if(flags.bits.writable)pte|=RISCV_PTE_W;
		if(flags.bits.executable)pte|=RISCV_PTE_X;
		if(type==MEM_USER||type==MEM_USER_CODE)pte|=RISCV_PTE_U;
		if(flags.bits.nonshare)pte|=RISCV_PTE_G;
		item->value=pte;item->page=phys>>PAGE_SIZE_BITS;item->valid=true;
		virt+=PAGE_SIZE;
		phys+=PAGE_SIZE;
		len-=PAGE_SIZE;
	}
	return 0;
}

int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len){
	while(len){
		table_desc*item=mmu_lookup_map_in(root,virt,NULL);
		if(item){item->value=0;item->page=0;item->valid=false;}
		virt+=PAGE_SIZE;
		len-=PAGE_SIZE;
	}
	return 0;
}

void arch_mmu_activate(mmu_table*root){
	uintn_t phys,mode=RISCV_SATP_MODE_SV32;
	active_root=root;
	if(!root)return;
	phys=mm_virt_to_phys((uintn_t)root);
	if(phys==UINTN_MAX)return;
	#if defined(__riscv_xlen)&&__riscv_xlen==64
	mode=RISCV_SATP_MODE_SV39;
	#endif
	#if defined(__riscv_xlen)&&__riscv_xlen==64
	asm volatile("csrw satp,%0;sfence.vma"::"r"((mode<<60)|(phys>>12)):"memory");
	#else
	asm volatile("csrw satp,%0;sfence.vma"::"r"((mode<<31)|(phys>>12)):"memory");
	#endif
}

void arch_mmu_deactivate(void){
	active_root=NULL;
	asm volatile("sfence.vma":::"memory");
}

void mm_mmu_update(memory_map*item){
	if(!item||!item->size)return;
	mmu_map_virt_to_phy(&root_table,item->base,item->base,item->size,item->type,item->flags);
}

void mm_mmu_init(void){
	memzero(&root_table,sizeof(root_table));
	arch_mmu_activate(&root_table);
}

bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){
	(void)mode;
	return len<=UINTN_MAX-addr;
}

int mm_map_virt_to_phy(
	uintn_t virt,uintn_t phys,size_t len,mem_type type,memory_map_flags flags
){
	return mmu_map_virt_to_phy(active_root,virt,phys,len,type,flags);
}

int mm_unmap_virt(uintn_t virt,size_t len){
	return mmu_unmap_virt(active_root,virt,len);
}

uintn_t mm_map_kernel_phy_block(
	uintn_t phys,size_t len,mem_type type,memory_map_flags flags
){
	(void)len;(void)type;(void)flags;
	return phys;
}
