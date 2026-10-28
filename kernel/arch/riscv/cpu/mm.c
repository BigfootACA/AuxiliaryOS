#include<defines.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/core/log.h>
#include<mmu.h>
#include<platform.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpufreq.h>
cpufreq_domain*cpufreq_cpu_get_domain(cpu*processor){(void)processor;return NULL;}
#define PTE_PPN_SHIFT 10
static mmu_table boot_tables[64];static mmu_table root_table;static uintn_t boot_used;static mmu_table*active_root;
static uintn_t idx(uintn_t v,uint8_t l){return (v>>(PAGE_SIZE_BITS+VIRT_ADDR_LEVEL*l))&BITMASK(VIRT_ADDR_LEVEL);}
mmu_table*mmu_alloc_tbl(void){return boot_used<ARRAYLEN(boot_tables)?&boot_tables[boot_used++]:NULL;}
void mmu_free_tbl(mmu_table*t){(void)t;}
void mmu_free_item_rec(table_desc*d,uint8_t l){(void)l;if(d){d->value=0;d->page=0;d->valid=false;}}
void mmu_free_tbl_rec(mmu_table*t,uint8_t l){(void)t;(void)l;}
void mmu_clear_page_leaf_deferred(table_desc*d){if(d){d->value=0;d->page=0;d->valid=false;}}
table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){mmu_table*t=root;uint8_t l=0;if(level)*level=0;if(!t)return NULL;while(t&&l<=3){table_desc*d=&t->entry[idx(virt,l)];if(!table_desc_valid(d))return NULL;if(level)*level=l;if(table_desc_table(d)&&l<3){t=(void*)ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT);l++;continue;}return d;}return NULL;}
table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){return mmu_lookup_map_in(active_root,virt,level);}
void mmu_item_set_next_tbl(table_desc*d,uint8_t level,mmu_table*n){uintn_t p;if(!d||!n||level>=3)return;p=mm_virt_to_phys((uintn_t)n);d->value=(p>>12)<<PTE_PPN_SHIFT|RISCV_PTE_V;d->page=p>>12;d->valid=true;}
void mmu_item_set_block(table_desc*d,uint8_t level,uint64_t p,table_desc*t){if(!d||!level)return;d->value=(p>>12)<<PTE_PPN_SHIFT|(t->value&0xfff);d->page=p>>12;d->valid=true;}
int mmu_map_virt_to_phy(mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags){uintn_t f=RISCV_PTE_V|RISCV_PTE_R|RISCV_PTE_A|RISCV_PTE_D;if(flags.bits.writable)f|=RISCV_PTE_W;if(flags.bits.executable)f|=RISCV_PTE_X;if(type==MEM_USER||type==MEM_USER_CODE)f|=RISCV_PTE_U;if(!root||!len||virt%PAGE_SIZE||phys%PAGE_SIZE)return EINVAL;while(len){mmu_table*t=root;for(uint8_t l=0;l<3;l++){table_desc*d=&t->entry[idx(virt,l)];if(!table_desc_valid(d)){mmu_table*n=mmu_alloc_tbl();if(!n)return ENOMEM;mmu_item_set_next_tbl(d,l,n);t=n;}else if(table_desc_table(d))t=(void*)ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT);else break;}table_desc*d=&t->entry[idx(virt,3)];d->value=(phys>>12)<<PTE_PPN_SHIFT|f;d->page=phys>>12;d->valid=true;virt+=PAGE_SIZE;phys+=PAGE_SIZE;len-=PAGE_SIZE;}return 0;}
int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len){while(len){table_desc*d=mmu_lookup_map_in(root,virt,NULL);if(d){d->value=0;d->page=0;d->valid=false;}virt+=PAGE_SIZE;len-=PAGE_SIZE;}return 0;}
void arch_mmu_activate(mmu_table*root){
	uintn_t p,mode=RISCV_SATP_MODE_SV32;
	active_root=root;if(!root)return;p=mm_virt_to_phys((uintn_t)root);
	#if defined(__riscv_xlen)&&__riscv_xlen==64
	mode=RISCV_SATP_MODE_SV39;
	#endif
	#if defined(__riscv_xlen)&&__riscv_xlen==64
	asm volatile("csrw satp,%0;sfence.vma"::"r"((mode<<60)|(p>>12)):"memory");
	#else
	asm volatile("csrw satp,%0;sfence.vma"::"r"((mode<<31)|(p>>12)):"memory");
	#endif
}
void arch_mmu_deactivate(void){active_root=NULL;asm volatile("sfence.vma":::"memory");}
uintn_t mm_phys_to_virt(uintn_t phys){return phys;}
uintn_t mm_virt_to_phys(uintn_t virt){return virt;}
bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){(void)mode;return len<=UINTN_MAX-addr;}
int mm_map_virt_to_phy(uintn_t v,uintn_t p,size_t l,mem_type t,memory_map_flags f){return mmu_map_virt_to_phy(active_root,v,p,l,t,f);}
int mm_unmap_virt(uintn_t v,size_t l){return mmu_unmap_virt(active_root,v,l);}
uintn_t mm_map_kernel_phy_block(uintn_t p,size_t l,mem_type t,memory_map_flags f){(void)t;(void)f;(void)l;return p;}
void mm_mmu_update(memory_map*item){
	if(item&&item->size)mmu_map_virt_to_phy(&root_table,item->base,item->base,item->size,item->type,item->flags);
}
void mm_mmu_init(void){
	memory_map item;
	log_info("riscv mmu init begin");
	for(size_t i=0;i<sizeof(root_table);i++)((unsigned char*)&root_table)[i]=0;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		log_info("riscv mmu map %s 0x%"FMT_H64" size 0x%"FMT_H64,
			item.name,item.base,item.size);
		mm_mmu_update(&item);
	}
	memory_map identity={.name="riscv-boot",.base=0,.size=PHY_ADDR_MAX,
		.type=MEM_KERNEL};
	identity.flags.num=MEM_FLAG_RWX;
	mmu_map_virt_to_phy(&root_table,identity.base,identity.base,identity.size,
		identity.type,identity.flags);
	log_info("riscv mmu identity mapped");
	log_info("riscv mmu active");
	arch_mmu_activate(NULL);
}
