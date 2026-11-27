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
#include<call.h>
#include<mmu.h>
#include<platform.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpufreq.h>
cpufreq_domain*cpufreq_cpu_get_domain(cpu*processor){(void)processor;return NULL;}
#define PTE_PPN_SHIFT 10
#define PTE_PRIVATE   BIT(8)
static mmu_table boot_tables[512] cdecl_attr(section(".mmu.data"),aligned(PAGE_SIZE));
static mmu_table root_table cdecl_attr(aligned(PAGE_SIZE));static uintn_t boot_used;
uintn_t riscv_kernel_satp cdecl_attr_used;
static spinlock table_lock=spinlock_initiator;
static spinlock mmu_lock=spinlock_initiator;
static bool boot_building,boot_ready,mmu_active;
static mmu_table*active_roots[ARRAYLEN(cpus_virt_map)];
static unsigned int active_slot(void){
	cpu*c=cpu_get_current();
	return c&&c->index<ARRAYLEN(active_roots)?c->index:0;
}
static mmu_table*current_root(void){return active_roots[active_slot()];}
/* Release publication makes a new leaf visible before the matching fence. */
static void pte_store(table_desc*d,uintn_t value){
	__atomic_store_n(&d->value,value,__ATOMIC_RELEASE);
}
static void pte_clear(table_desc*d){pte_store(d,0);}
static bool root_active(mmu_table*t){
	for(size_t i=0;i<ARRAYLEN(active_roots);i++)
		if(__atomic_load_n(&active_roots[i],__ATOMIC_ACQUIRE)==t)return true;
	return false;
}
void riscv_tlb_ipi(void){
	asm volatile("csrc sip,%0;fence rw,rw;sfence.vma"
		::"r"((uintn_t)RISCV_SIP_SSIP):"memory");
}
void arch_flush_tlb_all(void){
	cpu*current=cpu_get_current();
	asm volatile("fence rw,rw;sfence.vma":::"memory");
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=__atomic_load_n(&cpus_virt_map[i],__ATOMIC_ACQUIRE);
		if(!c||c==current||
			__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)!=CPU_RUNNING)continue;
		riscv_sbi_call call={
			.eid=RISCV_SBI_EXT_RFENCE,
			.fid=1,
			.a0=1,
			.a1=c->cpu_id,
			.a3=UINTN_MAX,
		};
		call=arch_sbi_call(call);
		PANIC_IF(call.error!=RISCV_SBI_SUCCESS,
			"RISC-V remote TLB fence failed: %ld",call.error);
	}
}
void arch_flush_tlb_page(uintn_t address){(void)address;arch_flush_tlb_all();}
void arch_flush_tlb_after_map(uintn_t address){(void)address;}
static uintn_t idx(uintn_t v, uint8_t l)
{
	return (v>>(PAGE_SIZE_BITS+VIRT_ADDR_LEVEL*(RISCV_MAX_LEVEL-1-l)))&BITMASK(VIRT_ADDR_LEVEL);
}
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
		root->entry[i].value=root_table.entry[i].value&~PTE_PRIVATE;
	return root;
}
void mmu_free_tbl(mmu_table*t){
	page*p;
	if(!t||boot_table(t))return;
	if((p=virt_to_page(t)))free_page(p);
}
void mmu_free_item_rec(table_desc*d,uint8_t l){
	mmu_table*n=NULL;
	if(!d||(!d->valid&&!table_desc_protnone(d)))return;
	if (l < (RISCV_MAX_LEVEL-1) && table_desc_table(d) &&
	    (d->value&PTE_PRIVATE))
		n=table_child(d);
	uintn_t flags=spinlock_lock_irqsave(&mmu_lock);
	pte_clear(d);
	spinlock_unlock_irqrestore(&mmu_lock,flags);
	/*
	 * A child must be detached on every hart before its page can be reused.
	 * Descendants of that child are already unreachable by the same flush.
	 */
	if(n){arch_flush_tlb_all();mmu_free_tbl_rec(n,l+1);}
}
void mmu_free_tbl_rec(mmu_table*t,uint8_t l){
	if(!t)return;
	/* Never free the tree a running hart still reaches through satp. */
	if(!l){
		if(t==current_root())arch_mmu_activate(&root_table);
		arch_flush_tlb_all();
		if(root_active(t)){
			log_warn("riscv mmu: refusing to free active root %p",t);
			return;
		}
	}
	if (l < (RISCV_MAX_LEVEL-1))
		for (size_t i=0; i<ARRAYLEN(t->entry); i++)
			mmu_free_item_rec(&t->entry[i], l);
	mmu_free_tbl(t);
}
void mmu_clear_page_leaf_deferred(table_desc*d){
	if(!d)return;
	/* The caller keeps the backing pinned and performs one broadcast flush
	 * after all leaves are retired, before any page can be reused.
	 */
	pte_clear(d);
}
table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	mmu_table*t=root;
	uint8_t l=0;
	if(level)*level=0;
	if(!t)return NULL;
	while(t&&l<RISCV_MAX_LEVEL){
		table_desc*d=&t->entry[idx(virt,l)];
		if(!table_desc_valid(d)){
			if(table_desc_protnone(d)){
				if(level)*level=l+1;
				return d;
			}
			/* Missing spans use the same one-based depth as leaves. */
			if(level)*level=l+1;
			return NULL;
		}
		if(table_desc_table(d)){t=table_child(d);l++;continue;}
		#if defined(__riscv_xlen)&&__riscv_xlen==32
		/* Sv32 leaf levels 1/2 map 4 MiB/pages. */
		#else
		/* Sv39 leaf levels 1/2/3 map 1 GiB/2 MiB/pages. */
		#endif
		if(level)*level=l+1;
		return d;
	}
	return NULL;
}
table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){
	return mmu_lookup_map_in(current_root()?:&root_table,virt,level);
}
void mmu_item_set_next_tbl(table_desc*d,uint8_t level,mmu_table*n){
	uintn_t p;
	if(!d||!n||level>=RISCV_MAX_LEVEL)return;
	p=mm_virt_to_phys((uintn_t)n);
	/* Boot tables are shared; runtime tables belong to the root being edited. */
	pte_store(d,(p>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|RISCV_PTE_V|
		(boot_table(n)?0:PTE_PRIVATE));
}
void mmu_item_set_block(table_desc*d,uint8_t level,uint64_t p,table_desc*t){
	if(!d||!level)return;
	pte_store(d,(p>>PAGE_SIZE_BITS)<<PTE_PPN_SHIFT|(t->value&0xfff));
}
static int split_block(table_desc*d,uint8_t level){
	mmu_table*n=alloc_table();
	if(!n)return ENOMEM;
	uint64_t base=ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT);
	uintn_t flags=d->value&0xfff;
	uintn_t span=MMU_BLOCK_SIZE(level+2);
	for(size_t i=0;i<ARRAYLEN(n->entry);i++)
		pte_store(&n->entry[i],ADDR_TO_PAGE(base+i*(uint64_t)span)<<PTE_PPN_SHIFT|flags);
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
	for(uint8_t l=0;l<RISCV_MAX_LEVEL-1;l++){
		table_desc*d=&t->entry[idx(virt,l)];
		if(!table_desc_valid(d)){
			mmu_table*n=alloc_table();
			if(!n)return NULL;
			mmu_item_set_next_tbl(d,l,n);
			__atomic_fetch_or(&d->value,PTE_PRIVATE,__ATOMIC_RELEASE);
			t=n;
		}else if(d->value&PTE_PRIVATE)t=table_child(d);
		else if(table_desc_table(d)){
			mmu_table*n=alloc_table();
			if(!n)return NULL;
			memcpy(n,table_child(d),PAGE_SIZE);
			for(size_t i=0;i<ARRAYLEN(n->entry);i++)
				n->entry[i].value&=~PTE_PRIVATE;
			mmu_item_set_next_tbl(d,l,n);
			__atomic_fetch_or(&d->value,PTE_PRIVATE,__ATOMIC_RELEASE);
			t=n;
		}else if(!split_block(d,l)){
			__atomic_fetch_or(&d->value,PTE_PRIVATE,__ATOMIC_RELEASE);
			t=table_child(d);
		}else return NULL;
	}
	return t;
}
/* Caller serializes the tree with mmu_lock and flushes after dropping it. */
static int unmap_range_locked(mmu_table*root,uint64_t virt,size_t len){
	while(len){
		uint8_t level=0;
		table_desc*d=mmu_lookup_map_in(root,virt,&level);
		if(!d){
			uintn_t span=MMU_BLOCK_SIZE(level);
			uintn_t skip=MIN(span-(virt&(span-1)),len);
			virt+=skip;
			len-=skip;
			continue;
		}
		uintn_t span=MMU_BLOCK_SIZE(level);
		/* A partial unmap must preserve the untouched pages in the leaf. */
		if(level<MMU_LAST_LEVEL&&(len<span||(virt&(span-1)))){
			if(split_block(d,level-1))RET(ENOMEM);
			continue;
		}
		pte_clear(d);
		virt+=span;
		len-=span;
	}
	return 0;
}
int mmu_map_virt_to_phy(mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags){
	uintn_t f;
	bool user=type==MEM_USER||type==MEM_USER_CODE;
	bool protnone=!flags.bits.readable&&!flags.bits.writable&&!flags.bits.executable;
	mmu_table*t;
	int r=0;
	if(user&&!mm_arch_user_range_valid((uintn_t)virt,len))RET(EACCES);
	if(protnone)f=RISCV_PTE_PROTNONE;
	else{
		f=RISCV_PTE_V|RISCV_PTE_A|RISCV_PTE_D;
		if(flags.bits.readable)f|=RISCV_PTE_R;
		if(flags.bits.writable)f|=RISCV_PTE_W;
		if(flags.bits.executable)f|=RISCV_PTE_X;
	}
	if(user)f|=RISCV_PTE_U;
	if(!root||!len||(virt|phys|len)&(PAGE_SIZE-1))RET(EINVAL);
	if(len-1>UINT64_MAX-virt||virt+len-1>(uint64_t)UINTN_MAX||
		!RISCV_PTE_VALID(phys)||
		len-1>UINT64_MAX-phys||!RISCV_PTE_VALID(phys+len-1))RET(ERANGE);
	uint64_t start=virt;
	uintn_t irq_flags=spinlock_lock_irqsave(&mmu_lock);
	while(len){
		uintn_t span=PAGE_SIZE;
		uint8_t depth_limit=RISCV_MAX_LEVEL-1;
		if(!user&&!(virt&(RISCV_SUPERPAGE_SIZE-1))&&
			!(phys&(RISCV_SUPERPAGE_SIZE-1))&&len>=RISCV_SUPERPAGE_SIZE)
			span=RISCV_SUPERPAGE_SIZE,depth_limit=RISCV_MAX_LEVEL-2;
		if(user){
			if(!(t=user_tables(root,virt))){r=ENOMEM;break;}
		}else{
			t=root;
			for(uint8_t l=0;l<depth_limit;l++){
				table_desc*d=&t->entry[idx(virt,l)];
				if(!table_desc_valid(d)){
					mmu_table*n=alloc_table();
					if(!n){r=ENOMEM;break;}
					mmu_item_set_next_tbl(d,l,n);t=n;
				}else if(table_desc_table(d))t=table_child(d);
				else if(split_block(d,l)){r=ENOMEM;break;}
				else t=table_child(d);
			}
			if(r)break;
		}
		table_desc*d=&t->entry[idx(virt,depth_limit)];
		/* Keep a finer existing tree and fill it a page at a time. */
		if(depth_limit==RISCV_MAX_LEVEL-2&&table_desc_table(d)){
			span=PAGE_SIZE,depth_limit=RISCV_MAX_LEVEL-1,t=table_child(d);
			d=&t->entry[idx(virt,depth_limit)];
		}
		pte_store(d,ADDR_TO_PAGE(phys)<<PTE_PPN_SHIFT|f);
		virt+=span;phys+=span;len-=span;
	}
	if(r&&virt>start)unmap_range_locked(root,start,virt-start);
	spinlock_unlock_irqrestore(&mmu_lock,irq_flags);
	arch_flush_tlb_all();
	return SETERR(r);
}
int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len){
	int r;
	if(!root||!len||(virt|len)&(PAGE_SIZE-1))RET(EINVAL);
	if(len-1>UINT64_MAX-virt)RET(ERANGE);
	uintn_t flags=spinlock_lock_irqsave(&mmu_lock);
	r=unmap_range_locked(root,virt,len);
	spinlock_unlock_irqrestore(&mmu_lock,flags);
	arch_flush_tlb_all();
	return SETERR(r);
}
void arch_mmu_activate(mmu_table*root){
	uintn_t p,satp,mode=RISCV_SATP_MODE_SV32;
	if(!root)return;
	__atomic_store_n(&active_roots[active_slot()],root,__ATOMIC_RELEASE);
	p=mm_virt_to_phys((uintn_t)root);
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
	__atomic_store_n(&active_roots[active_slot()],NULL,__ATOMIC_RELEASE);
	mmu_active=false;asm volatile("sfence.vma":::"memory");
}
void riscv_mmu_secondary_init(void){arch_mmu_activate(&root_table);}
uintn_t mm_phys_to_virt(uintn_t phys){return phys+VIRT_MEMORY_START;}
uintn_t mm_virt_to_phys(uintn_t virt){
	uint8_t lvl;
	table_desc*d;
	if(!virt)return UINTN_MAX;
	#if defined(__riscv_xlen)&&__riscv_xlen==32
	if((d=mmu_lookup_map(virt,&lvl))){
		uintn_t span=PAGE_SIZE<<(VIRT_ADDR_LEVEL*(RISCV_MAX_LEVEL-lvl));
		return ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT)+(virt&(span-1));
	}
	#endif
	if(virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_END&&boot_ready)
		return virt-VIRT_MEMORY_START;
	#if !defined(__riscv_xlen)||__riscv_xlen!=32
	if((d=mmu_lookup_map(virt,&lvl))){
		uintn_t span=PAGE_SIZE<<(VIRT_ADDR_LEVEL*(RISCV_MAX_LEVEL-lvl));
		return ADDR_FROM_PAGE(d->value>>PTE_PPN_SHIFT)+(virt&(span-1));
	}
	#endif
	if(!boot_ready&&RISCV_PTE_VALID(virt))return virt;
	return UINTN_MAX;
}
bool mm_arch_user_range_valid(uintn_t addr,size_t len){
	uintn_t start=(uintn_t)image_phy_start;
	size_t span=round_up((uintn_t)&kernel_end-(uintn_t)&kernel_start,PAGE_SIZE);
	if(!len||len-1>UINTN_MAX-addr)return false;
	return addr+len<=start||start+span<=addr;
}
bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){(void)mode;return len<=UINTN_MAX-addr;}
int mm_map_virt_to_phy(uintn_t v,uintn_t p,size_t l,mem_type t,memory_map_flags f){
	return mmu_map_virt_to_phy(current_root()?:&root_table,v,p,l,t,f);
}
int mm_unmap_virt(uintn_t v,size_t l){return mmu_unmap_virt(current_root()?:&root_table,v,l);}
uintn_t mm_map_kernel_phy_block(uintn_t p,size_t l,mem_type t,memory_map_flags f){
	uintn_t virt;
	uint64_t end;
	/* Before activation the identity map still covers everything handed out. */
	if(!boot_ready)return p;
	if(unlikely(!l||!RISCV_PTE_VALID(p)||l-1>UINT64_MAX-(uint64_t)p)){
		SETERR(ERANGE);return 0;
	}
	end=(uint64_t)p+l-1;
	if(unlikely(!RISCV_PTE_VALID(end))){SETERR(ERANGE);return 0;}
	if(mm_phy_is_initialized()&&mm_phy_range_nomap(p,l)){SETERR(EACCES);return 0;}
	virt=mm_phys_to_virt(p);
	int r=mm_map_virt_to_phy(virt,p,l,t,f);
	if(r){SETERR(r);return 0;}
	return virt;
}
static int map_item(mmu_table*root,memory_map*item){
	int r;
	if(item&&item->flags.bits.nomap){
		r=mmu_unmap_virt(root,item->base,item->size);
		if(!r&&item->base<VIRT_MEMORY_SIZE)
			r=mmu_unmap_virt(root,mm_phys_to_virt(item->base),MIN(item->size,VIRT_MEMORY_SIZE-item->base));
		return r;
	}
	if(!item||!item->size||!item->flags.bits.readable)return 0;
	r=mmu_map_virt_to_phy(root,item->base,item->base,item->size,item->type,item->flags);
	if(!r&&item->base+item->size<=VIRT_MEMORY_SIZE)
		r=mmu_map_virt_to_phy(root,mm_phys_to_virt(item->base),item->base,
			item->size,item->type,item->flags);
	return r;
}
void mm_mmu_update(memory_map*item){
	mmu_table*root=current_root()?:&root_table;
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
		log_debug("riscv mmu map %s 0x%"FMT_H64" size 0x%"FMT_H64,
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
	#if defined(__riscv_xlen)&&__riscv_xlen==32
	/* Identity direct map first; the executable kernel leaf must win. */
	PANIC_IF(mmu_map_virt_to_phy(&root_table,VIRT_MEMORY_START,0,VIRT_MEMORY_SIZE,MEM_HEAP,rw),
		"riscv linear map failed");
	/* The null page stays unmapped; vmalloc aliases physical zero instead. */
	mmu_unmap_virt(&root_table,VIRT_MEMORY_START,PAGE_SIZE);
	PANIC_IF(mmu_map_virt_to_phy(&root_table,0x10000000,0x10000000,PAGE_SIZE,MEM_MMIO,rw),
		"riscv console map failed");
	PANIC_IF(mmu_map_virt_to_phy(&root_table,start,start,size,MEM_KERNEL,rwx),
		"riscv identity map failed");
	#else
	PANIC_IF(mmu_map_virt_to_phy(&root_table,start,start,size,MEM_KERNEL,rwx),
		"riscv identity map failed");
	PANIC_IF(mmu_map_virt_to_phy(&root_table,0x10000000,0x10000000,PAGE_SIZE,MEM_MMIO,rw),
		"riscv console map failed");
	PANIC_IF(mmu_map_virt_to_phy(&root_table,VIRT_MEMORY_START,0,VIRT_MEMORY_SIZE,MEM_HEAP,rw),
		"riscv linear map failed");
	#endif
	boot_building=false;
	arch_mmu_activate(&root_table);
	boot_ready=true;
}
