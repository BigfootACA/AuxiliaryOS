#include<defines.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/tlb.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<mmu.h>
#include<platform.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpufreq.h>
cpufreq_domain*cpufreq_cpu_get_domain(cpu*processor){(void)processor;return NULL;}
#define PTE_PPN_SHIFT 10
#define PTE_PRIVATE   BIT(8)
static mmu_table boot_tables[512] cdecl_attr(section(".mmu.data"),aligned(PAGE_SIZE));
static mmu_table root_table cdecl_attr(aligned(PAGE_SIZE));static uintn_t boot_used;static mmu_table*active_root;
uintn_t riscv_kernel_satp cdecl_attr_used;
static spinlock table_lock=spinlock_initiator;
static bool boot_building,boot_ready,mmu_active;
static uintn_t idx(uintn_t v,uint8_t l){return (v>>(PAGE_SIZE_BITS+VIRT_ADDR_LEVEL*(2-l)))&BITMASK(VIRT_ADDR_LEVEL);}
static mmu_table*table_child(table_desc*d){
	uintn_t phys=ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT);
	/* Before SATP is live page tables are reached through the identity map. */
	return (void*)(mmu_active?mm_phys_to_virt(phys):phys);
}
static mmu_table*alloc_table(void){
	mmu_table*t=NULL;
	if(!boot_building){
		page*p=alloc_pages_flags(0,0);
		if(p)t=page_to_virt(p);
	}
	if(!t){
		uintn_t flags=spinlock_lock_irqsave(&table_lock);
		if(boot_used<ARRAYLEN(boot_tables))t=&boot_tables[boot_used++];
		spinlock_unlock_irqrestore(&table_lock,flags);
		if(!t){SETERR(ENOMEM);return NULL;}
	}
	memzero(t,PAGE_SIZE);
	return t;
}
static bool boot_table(mmu_table*t){
	return t==&root_table||(t>=boot_tables&&t<boot_tables+ARRAYLEN(boot_tables));
}
mmu_table*mmu_alloc_tbl(void){
	mmu_table*root=alloc_table();
	if(!root)return NULL;
	/* The kernel image is identity mapped, not only aliased in the upper half. */
	if(boot_ready)for(size_t i=0;i<ARRAYLEN(root->entry);i++)
		root->entry[i]=root_table.entry[i];
	return root;
}
void mmu_free_tbl(mmu_table*t){
	page*p;
	if(!t||boot_table(t))return;
	if((p=virt_to_page(t)))free_page(p);
}
void mmu_free_item_rec(table_desc*d,uint8_t l){
	mmu_table*n=NULL;
	if(!d||!d->valid)return;
	if(l<2&&table_desc_table(d)&&(d->value&PTE_PRIVATE))
		n=table_child(d);
	d->value=0;d->page=0;d->valid=false;
	if(n)mmu_free_tbl_rec(n,l+1);
}
void mmu_free_tbl_rec(mmu_table*t,uint8_t l){
	if(!t)return;
	/* Never free the tree a running hart still reaches through satp. */
	if(!l&&t==active_root)arch_mmu_activate(&root_table);
	if(l<2)for(size_t i=0;i<ARRAYLEN(t->entry);i++)
		mmu_free_item_rec(&t->entry[i],l);
	mmu_free_tbl(t);
}
void mmu_clear_page_leaf_deferred(table_desc*d){if(d){d->value=0;d->page=0;d->valid=false;}}
table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	mmu_table*t=root;
	uint8_t l=0;
	if(level)*level=0;
	if(!t)return NULL;
	while(t&&l<=2){
		table_desc*d=&t->entry[idx(virt,l)];
		/* A missing entry spans this level's block, not its parent's. */
		if(level)*level=l+1;
		if(!table_desc_valid(d))return NULL;
		if(table_desc_table(d)){t=table_child(d);l++;continue;}
		return d;
	}
	return NULL;
}
table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){return mmu_lookup_map_in(active_root?active_root:&root_table,virt,level);}
void mmu_item_set_next_tbl(table_desc*d,uint8_t level,mmu_table*n){uintn_t p;if(!d||!n||level>=3)return;p=mm_virt_to_phys((uintn_t)n);d->value=(p>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|RISCV_PTE_V;}
void mmu_item_set_block(table_desc*d,uint8_t level,uint64_t p,table_desc*t){if(!d||!level)return;d->value=(p>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|(t->value&0xfff);}
static int split_block(table_desc*d,uint8_t level){
	mmu_table*n=alloc_table();
	if(!n)return ENOMEM;
	uintn_t base=ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT);
	uintn_t flags=d->value&0xfff;
	for(size_t i=0;i<ARRAYLEN(n->entry);i++)
		n->entry[i].value=((base+i*PAGE_SIZE)>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|flags;
	mmu_item_set_next_tbl(d,level,n);
	return 0;
}
/*
 * User page tables start as copies of the kernel root and are detached from
 * its lower tables on first write. Without that a user page mapped at the
 * same level as a kernel identity leaf would rewrite every other process.
 */
static mmu_table*user_tables(mmu_table*root,uintn_t virt){
	mmu_table*t=root;
	for(uint8_t l=0;l<2;l++){
		table_desc*d=&t->entry[idx(virt,l)];
		if(!table_desc_valid(d)){
			mmu_table*n=alloc_table();
			if(!n)return NULL;
			mmu_item_set_next_tbl(d,l,n);d->value|=PTE_PRIVATE;t=n;
		}else if(d->value&PTE_PRIVATE)t=table_child(d);
		else if(table_desc_table(d)){
			mmu_table*n=alloc_table();
			if(!n)return NULL;
			memcpy(n,table_child(d),PAGE_SIZE);
			mmu_item_set_next_tbl(d,l,n);d->value|=PTE_PRIVATE;t=n;
		}else if(!split_block(d,l)){
			d->value|=PTE_PRIVATE;t=table_child(d);
		}else return NULL;
	}
	return t;
}
int mmu_map_virt_to_phy(mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags){
	uintn_t f=RISCV_PTE_V|RISCV_PTE_R|RISCV_PTE_A|RISCV_PTE_D;
	bool user=type==MEM_USER||type==MEM_USER_CODE;
	mmu_table*t;
	if(flags.bits.writable)f|=RISCV_PTE_W;
	if(flags.bits.executable)f|=RISCV_PTE_X;
	if(user)f|=RISCV_PTE_U;
	if(!root||!len||virt%PAGE_SIZE||phys%PAGE_SIZE)return EINVAL;
	while(len){
		uintn_t span=PAGE_SIZE;
		uint8_t depth_limit=2;
		if(!user&&!(virt&(SIZE_2MB-1))&&!(phys&(SIZE_2MB-1))&&len>=SIZE_2MB)
			span=SIZE_2MB,depth_limit=1;
		if(user){
			if(!(t=user_tables(root,virt)))return ENOMEM;
		}else{
			t=root;
			for(uint8_t l=0;l<depth_limit;l++){
				table_desc*d=&t->entry[idx(virt,l)];
				if(!table_desc_valid(d)){
					mmu_table*n=alloc_table();
					if(!n)return ENOMEM;
					mmu_item_set_next_tbl(d,l,n);t=n;
				}else if(table_desc_table(d))t=table_child(d);
				else if(split_block(d,l))return ENOMEM;
				else t=table_child(d);
			}
		}
		table_desc*d=&t->entry[idx(virt,depth_limit)];
		/* A 2 MiB leaf may replace a finer tree, a page may not. */
		if(table_desc_table(d)&&depth_limit==2)return EINVAL;
		d->value=(phys>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|f;
		virt+=span;phys+=span;len-=span;
	}
	arch_flush_tlb_all();
	return 0;
}
int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len){while(len){table_desc*d=mmu_lookup_map_in(root,virt,NULL);if(d){d->value=0;d->page=0;d->valid=false;}virt+=PAGE_SIZE;len-=PAGE_SIZE;}arch_flush_tlb_all();return 0;}
void arch_mmu_activate(mmu_table*root){
	uintn_t p,satp,mode=RISCV_SATP_MODE_SV32;
	active_root=root;if(!root)return;p=mm_virt_to_phys((uintn_t)root);
	#if defined(__riscv_xlen)&&__riscv_xlen==64
	mode=RISCV_SATP_MODE_SV39;
	satp=(mode<<60)|(p>>12);
	#else
	satp=(mode<<31)|(p>>12);
	#endif
	if(root==&root_table)riscv_kernel_satp=satp;
	asm volatile("csrw satp,%0;sfence.vma"::"r"(satp):"memory");
	mmu_active=true;
}
void arch_mmu_deactivate(void){
	/* Sv39 cannot run the kernel with satp bare; keep the kernel tree live. */
	if(boot_ready){arch_mmu_activate(&root_table);return;}
	active_root=NULL;mmu_active=false;asm volatile("sfence.vma":::"memory");
}
uintn_t mm_phys_to_virt(uintn_t phys){return phys+VIRT_MEMORY_START;}
uintn_t mm_virt_to_phys(uintn_t virt){
	uint8_t lvl;
	table_desc*d;
	if(virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_END)return virt-VIRT_MEMORY_START;
	if((d=mmu_lookup_map(virt,&lvl))){
		uintn_t span=PAGE_SIZE<<(VIRT_ADDR_LEVEL*(3-lvl));
		return ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT)+(virt&(span-1));
	}
	if(!boot_ready&&virt<=PHY_ADDR_MAX)return virt;
	return UINTN_MAX;
}
bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){(void)mode;return len<=UINTN_MAX-addr;}
int mm_map_virt_to_phy(uintn_t v,uintn_t p,size_t l,mem_type t,memory_map_flags f){return mmu_map_virt_to_phy(active_root?active_root:&root_table,v,p,l,t,f);}
int mm_unmap_virt(uintn_t v,size_t l){return mmu_unmap_virt(active_root?active_root:&root_table,v,l);}
uintn_t mm_map_kernel_phy_block(uintn_t p,size_t l,mem_type t,memory_map_flags f){
	uintn_t virt;
	/* Before activation the identity map still covers everything handed out. */
	if(!boot_ready)return p;
	if(unlikely(!l||p>PHY_ADDR_MAX||l>PHY_ADDR_MAX-p)){SETERR(ERANGE);return 0;}
	virt=mm_phys_to_virt(p);
	int r=mm_map_virt_to_phy(virt,p,l,t,f);
	if(r){SETERR(r);return 0;}
	return virt;
}
static int map_item(mmu_table*root,memory_map*item){
	int r;
	if(!item||!item->size||!item->flags.bits.readable)return 0;
	r=mmu_map_virt_to_phy(root,item->base,item->base,item->size,item->type,item->flags);
	if(!r&&item->base+item->size<=VIRT_MEMORY_SIZE)
		r=mmu_map_virt_to_phy(root,mm_phys_to_virt(item->base),item->base,
			item->size,item->type,item->flags);
	return r;
}
void mm_mmu_update(memory_map*item){
	mmu_table*root=active_root?active_root:&root_table;
	int r=map_item(root,item);
	if(r)log_error("riscv mmu map 0x%"FMT_H64" size 0x%"FMT_H64" failed: %s",
		(uint64_t)item->base,(uint64_t)item->size,strerror(r));
}
void mm_mmu_init(void){
	memory_map item;
	/* primary_setup_mmu already runs from this table; extend it in place. */
	boot_building=true;
	log_info("riscv mmu init begin");
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		log_info("riscv mmu map %s 0x%"FMT_H64" size 0x%"FMT_H64,
			item.name,item.base,item.size);
		int r=map_item(&root_table,&item);
		if(r)log_error("riscv mmu map failed: %s",strerror(r));
	}
	boot_building=false;
	log_info("riscv mmu mapped");
	arch_mmu_activate(&root_table);
	boot_ready=true;
	log_info("riscv mmu active");
}

/*
 * Called from start.S before kernel_main. The allocator's linear map has to
 * be live before the first slab page is touched, long before the firmware
 * memory map is available, so map a full direct-map window plus the code and
 * early console that run through the identity map.
 */
void primary_setup_mmu(void){
	memory_map_flags rwx={.num=MEM_FLAG_RWX};
	memory_map_flags rw={.num=MEM_FLAG_RW};
	uintn_t start=(uintn_t)image_phy_start;
	size_t size=round_up((uintn_t)&kernel_end-(uintn_t)&kernel_start,PAGE_SIZE);
	boot_building=true;
	memzero(&root_table,PAGE_SIZE);
	PANIC_IF(mmu_map_virt_to_phy(&root_table,start,start,size,MEM_KERNEL,rwx),
		"riscv identity map failed");
	PANIC_IF(mmu_map_virt_to_phy(&root_table,0x10000000,0x10000000,PAGE_SIZE,MEM_MMIO,rw),
		"riscv console map failed");
	PANIC_IF(mmu_map_virt_to_phy(&root_table,VIRT_MEMORY_START,0,VIRT_MEMORY_SIZE,MEM_HEAP,rw),
		"riscv linear map failed");
	boot_building=false;
	arch_mmu_activate(&root_table);
	boot_ready=true;
}
