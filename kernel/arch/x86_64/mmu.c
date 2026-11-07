/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmu"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include<platform.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/mm/inventory-capture.h>
#include<kernel/mm/tlb.h>

mmu_table*mmu_linear_table;
mmu_table*mmu_virtual_table;
static mmu_table boot_tables[512] cdecl_attr(section(".mmu.data"),aligned(4096));
static size_t boot_used;
static bool boot_mapping;
static spinlock table_lock=spinlock_initiator;
static spinlock mapping_lock=spinlock_initiator;
REGISTER_MM_INVENTORY_LOCK(kernel_mapping,&mapping_lock);

static bool virtual_mode(void){return image_virt_start==(void*)VIRT_KERNEL_START;}
static uintn_t read_cr3(void){uintn_t v;asm volatile("mov %%cr3,%0":"=r"(v));return v;}
static void write_cr3(uintn_t v){asm volatile("mov %0,%%cr3"::"r"(v):"memory");}

uintn_t mm_phys_to_virt(uintn_t phys){
	if(!virtual_mode())return phys;
	uintn_t base=(uintn_t)image_phy_start;
	size_t size=kernel_end-kernel_start;
	if(phys>=base&&phys-base<size)return VIRT_KERNEL_START+phys-base;
	return phys<VIRT_MEMORY_SIZE?VIRT_MEMORY_START+phys:UINTN_MAX;
}

table_desc*mmu_lookup_map_in(mmu_table*root,uintn_t virt,uint8_t*level){
	virt_addr_desc va={.address=virt};
	if(level)*level=0;
	if(!root)return NULL;
	for(uint8_t l=0;l<4;l++){
		if(level)*level=l;
		table_desc*d=&root->entry[virt_level_index(va,l)];
		if(!d->valid)return NULL;
		if(l==3||d->huge)return d;
		root=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
		if(root==(void*)UINTN_MAX)return NULL;
	}
	return NULL;
}

table_desc*mmu_lookup_map(uintn_t virt,uint8_t*level){
	mmu_table*root=(void*)mm_phys_to_virt(read_cr3()&~(PAGE_SIZE-1));
	return mmu_lookup_map_in(root,virt,level);
}

uintn_t mm_virt_to_phys(uintn_t virt){
	if(!virtual_mode())return virt;
	if(virt>=VIRT_KERNEL_START&&virt<VIRT_KERNEL_START+(kernel_end-kernel_start))
		return virt-VIRT_KERNEL_START+(uintn_t)image_phy_start;
	if(virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_END)return virt-VIRT_MEMORY_START;
	uint8_t level;
	table_desc*d=mmu_lookup_map(virt,&level);
	return d?ADDR_FROM_PAGE(d->page)+(virt&(MMU_BLOCK_SIZE(level)-1)):UINTN_MAX;
}

static mmu_table*alloc_table(void){
	mmu_table*table=NULL;
	page*p=mm_page_total_count()?alloc_pages_flags(0,0):NULL;
	if(p)table=page_to_virt(p);
	if(!table){
		uintn_t flags=spinlock_lock_irqsave(&table_lock);
		if(boot_used<ARRAYLEN(boot_tables))table=&boot_tables[boot_used++];
		spinlock_unlock_irqrestore(&table_lock,flags);
	}
	if(table)memzero(table,PAGE_SIZE);
	else SETERR(ENOMEM);
	return table;
}

mmu_table*mmu_alloc_tbl(void){
	mmu_table*root=alloc_table();
	if(root&&virtual_mode()){
		mmu_table*kernel=(void*)mm_phys_to_virt((uintn_t)mmu_virtual_table);
		memcpy(&root->entry[256],&kernel->entry[256],PAGE_SIZE/2);
	}
	return root;
}

void mmu_free_tbl(mmu_table*table){
	if(table>=boot_tables&&table<boot_tables+ARRAYLEN(boot_tables))return;
	page*p=virt_to_page(table);
	if(p)free_page(p);
}

static void inventory(table_desc d,uint8_t level,bool add){
	if(boot_mapping)return;
	if(!d.valid||!level||(!d.huge&&level<3))return;
	uintn_t phys=ADDR_FROM_PAGE(d.page);
	size_t size=MMU_BLOCK_SIZE(level);
	if(d.user)mm_inventory_user_mapping(phys,size,d.present&&!d.noexec,add);
	else if(d.present&&!d.noexec)mm_inventory_privileged_mapping(phys,size,add);
}

void mmu_clear_page_leaf_deferred(table_desc*d){
	if(!d||!d->valid)return;
	inventory(*d,3,false);
	__atomic_store_n(&d->value,0,__ATOMIC_RELEASE);
}

static void free_detached(mmu_table*table,uint8_t level){
	for(size_t i=0;i<512;i++){
		table_desc d=table->entry[i];
		if(!d.valid)continue;
		if(level<3&&!d.huge)
			free_detached((void*)mm_phys_to_virt(ADDR_FROM_PAGE(d.page)),level+1);
		else inventory(d,level,false);
	}
	mmu_free_tbl(table);
}

void mmu_free_item_rec(table_desc*d,uint8_t level){
	if(!d||!d->valid)return;
	table_desc old=*d;
	__atomic_store_n(&d->value,0,__ATOMIC_RELEASE);
	arch_flush_tlb_all();
	/* The detached subtree cannot be refilled after this synchronous flush. */
	if(level<3&&!old.huge)
		free_detached((void*)mm_phys_to_virt(ADDR_FROM_PAGE(old.page)),level+1);
	else inventory(old,level,false);
}

void mmu_free_tbl_rec(mmu_table*table,uint8_t level){
	if(!table||level>3)return;
	/* Upper entries share the kernel's preallocated PDPTs. */
	for(size_t i=0;i<(level?512:256);i++)mmu_free_item_rec(&table->entry[i],level);
	mmu_free_tbl(table);
}

void mmu_item_set_next_tbl(table_desc*d,uint8_t level,mmu_table*next){
	(void)level;
	table_desc value={.value=7|BIT(9)};
	value.page=ADDR_TO_PAGE(mm_virt_to_phys((uintn_t)next));
	__atomic_store_n(&d->value,value.value,__ATOMIC_RELEASE);
}

void mmu_item_set_block(table_desc*d,uint8_t level,uint64_t phys,table_desc*template){
	table_desc value=*template;
	value.valid=true,value.huge=level<3,value.page=ADDR_TO_PAGE(phys);
	__atomic_store_n(&d->value,value.value,__ATOMIC_RELEASE);
}

static int split(table_desc*d,uint8_t level){
	mmu_table*next=alloc_table();
	if(!next)return ENOMEM;
	table_desc old=*d;
	uintn_t phys=ADDR_FROM_PAGE(old.page);
	for(size_t i=0;i<512;i++)
		mmu_item_set_block(&next->entry[i],level+1,phys+i*MMU_BLOCK_SIZE(level+1),&old);
	mmu_item_set_next_tbl(d,level,next);
	arch_flush_tlb_all();
	return 0;
}

static table_desc*walk(mmu_table*root,uintn_t virt,uint8_t stop,bool create,int*error){
	virt_addr_desc va={.address=virt};
	for(uint8_t level=0;level<=stop;level++){
		table_desc*d=&root->entry[virt_level_index(va,level)];
		if(level==stop)return d;
		if(d->valid&&d->huge){
			if(split(d,level)){*error=ENOMEM;return NULL;}
		}else if(!d->valid){
			if(!create)return NULL;
			mmu_table*next=alloc_table();
			if(!next){*error=ENOMEM;return NULL;}
			mmu_item_set_next_tbl(d,level,next);
		}
		root=(void*)mm_phys_to_virt(ADDR_FROM_PAGE(d->page));
	}
	return NULL;
}

static table_desc protection(mem_type type,memory_map_flags flags){
	table_desc d={.value=0};
	d.valid=true,d.present=flags.bits.readable,d.writable=flags.bits.writable;
	d.user=type==MEM_USER||type==MEM_USER_CODE;
	d.noexec=!flags.bits.executable||type==MEM_MMIO||type==MEM_HEAP||type==MEM_AVAILABLE;
	d.uncached=type==MEM_MMIO||flags.bits.uncached||flags.bits.unbuffered;
	d.write_through=flags.bits.write_through;
	return d;
}

int mmu_map_virt_to_phy(mmu_table*root,uint64_t virt,uint64_t phys,size_t len,mem_type type,memory_map_flags flags){
	if(!root||!len||(virt|phys|len)&(PAGE_SIZE-1))return EINVAL;
	if(phys>PHY_ADDR_MAX||len-1>PHY_ADDR_MAX-phys||len-1>UINTN_MAX-virt)return ERANGE;
	bool kernel=virt>=VIRT_MEMORY_START;
	bool flush=false;
	uintn_t irq_flags=kernel?spinlock_lock_irqsave(&mapping_lock):0;
	table_desc template=protection(type,flags);
	int result=0;
	mm_inventory_update_begin();
	while(len){
		uint8_t level=3;
		if(!template.user&&len>=SIZE_2MB&&!((virt|phys)&(SIZE_2MB-1)))level=2;
		table_desc*d=walk(root,virt,level,true,&result);
		if(!d){result=ENOMEM;break;}
		/* Preserve an existing finer tree when remapping a large span. */
		if(level==2&&d->valid&&!d->huge){level=3;d=walk(root,virt,level,true,&result);}
		if(!d){result=ENOMEM;break;}
		flush|=d->present;
		inventory(*d,level,false);
		mmu_item_set_block(d,level,phys,&template);
		inventory(*d,level,true);
		size_t size=MMU_BLOCK_SIZE(level);
		virt+=size,phys+=size,len-=size;
	}
	/* Non-present entries cannot have cached translations on x86. */
	if(flush)arch_flush_tlb_all();
	mm_inventory_update_end();
	if(kernel)spinlock_unlock_irqrestore(&mapping_lock,irq_flags);
	return result;
}

int mmu_unmap_virt(mmu_table*root,uint64_t virt,size_t len){
	if(!root||!len||(virt|len)&(PAGE_SIZE-1)||len-1>UINTN_MAX-virt)return EINVAL;
	bool kernel=virt>=VIRT_MEMORY_START;
	uintn_t flags=kernel?spinlock_lock_irqsave(&mapping_lock):0;
	int result=0;
	mm_inventory_update_begin();
	for(size_t off=0;off<len;off+=PAGE_SIZE){
		table_desc*d=walk(root,virt+off,3,false,&result);
		if(result)break;
		if(!d||!d->valid)continue;
		mmu_clear_page_leaf_deferred(d);
	}
	arch_flush_tlb_all();
	mm_inventory_update_end();
	if(kernel)spinlock_unlock_irqrestore(&mapping_lock,flags);
	return result;
}

void arch_mmu_activate(mmu_table*root){write_cr3(mm_virt_to_phys((uintn_t)root));}
void arch_mmu_deactivate(void){write_cr3((uintn_t)mmu_virtual_table);}

int mm_map_virt_to_phy(uintn_t virt,uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	return mmu_map_virt_to_phy((void*)mm_phys_to_virt(read_cr3()),virt,phys,len,type,flags);
}

int mm_unmap_virt(uintn_t virt,size_t len){
	return mmu_unmap_virt((void*)mm_phys_to_virt(read_cr3()),virt,len);
}

uintn_t mm_map_kernel_phy_block(uintn_t phys,size_t len,mem_type type,memory_map_flags flags){
	if(!virtual_mode())return phys;
	if(phys>=VIRT_MEMORY_SIZE||len>VIRT_MEMORY_SIZE-phys){SETERR(ERANGE);return 0;}
	if(mm_phy_is_initialized()&&mm_phy_range_nomap(phys,len)){SETERR(EACCES);return 0;}
	uintn_t virt=mm_phys_to_virt(phys);
	int r=mm_map_virt_to_phy(virt,phys,len,type,flags);
	if(r){SETERR(r);return 0;}
	return virt;
}

void mm_mmu_update(memory_map*item){
	if(item->flags.bits.nomap){
		uintn_t virt=mm_phys_to_virt(item->base);
		size_t size=virt==UINTN_MAX?0:MIN(item->size,VIRT_MEMORY_SIZE-item->base);
		int r=size?mm_unmap_virt(virt,size):0;
		if(!r&&virt!=item->base)r=mm_unmap_virt(item->base,item->size);
		PANIC_IF(r,"cannot exclude no-map range 0x%"FMT_H64,item->base);
		return;
	}
	if(item->base==(uintn_t)image_phy_start&&item->size==(size_t)(kernel_end-kernel_start))return;
	PANIC_IF(!mm_map_kernel_phy_block(item->base,item->size,item->type,item->flags),
		"cannot map physical range 0x%"FMT_H64,item->base);
}

void mm_mmu_init(void){
	memory_map item;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++)mm_mmu_update(&item);
	mmu_table*root=(void*)mm_phys_to_virt((uintn_t)mmu_virtual_table);
	memzero(root->entry,PAGE_SIZE/2);
	arch_flush_tlb_all();
}

size_t mm_inventory_kernel_execute_span_locked(uintn_t phys,size_t size,bool*executable){
	uint8_t level;
	if(!executable||!size)return 0;
	uintn_t virt=mm_phys_to_virt(phys);
	table_desc*d=mmu_lookup_map(virt,&level);
	*executable=d&&d->present&&!d->noexec&&!d->user;
	size_t span=d?MMU_BLOCK_SIZE(level)-(virt&(MMU_BLOCK_SIZE(level)-1)):PAGE_SIZE;
	return MIN(span,size);
}

size_t mm_inventory_kernel_execute_span(uintn_t phys,size_t size,bool*executable){
	uintn_t flags=spinlock_lock_irqsave(&mapping_lock);
	size_t span=mm_inventory_kernel_execute_span_locked(phys,size,executable);
	spinlock_unlock_irqrestore(&mapping_lock,flags);
	return span;
}

bool mm_inventory_kernel_executable(uintn_t phys){
	bool execute=false;
	mm_inventory_kernel_execute_span(phys,PAGE_SIZE,&execute);
	return execute;
}

bool platform_valid_address(uintn_t addr,size_t len,mode_t mode){
	if(len&&len-1>UINTN_MAX-addr)return false;
	while(len){
		uint8_t level;
		table_desc*d=mmu_lookup_map(addr,&level);
		if(!d||!d->present||(mode&2&&!d->writable)||(mode&1&&d->noexec))return false;
		size_t span=MIN(len,MMU_BLOCK_SIZE(level)-(addr&(MMU_BLOCK_SIZE(level)-1)));
		addr+=span,len-=span;
	}
	return true;
}

uintn_t x86_mmu_bootstrap(void){
	boot_mapping=true;
	x86_write_msr(0xc0000080,x86_read_msr(0xc0000080)|BIT(11));
	mmu_table*root=alloc_table();
	PANIC_IF(!root,"allocate boot root failed");
	mmu_virtual_table=mmu_linear_table=root;
	/* Every future user root shares these upper-level tables. */
	for(size_t i=256;i<512;i++){
		mmu_table*next=alloc_table();
		PANIC_IF(!next,"allocate kernel root slots failed");
		mmu_item_set_next_tbl(&root->entry[i],0,next);
	}
	memory_map_flags rwx={.num=MEM_FLAG_RWX};
	memory_map_flags rw={.num=MEM_FLAG_RW};
	PANIC_IF(mmu_map_virt_to_phy(root,0,0,SIZE_4GB,MEM_KERNEL,rwx),"identity map failed");
	PANIC_IF(mmu_map_virt_to_phy(root,VIRT_MEMORY_START,0,SIZE_4GB,MEM_HEAP,rw),"linear map failed");
	PANIC_IF(mmu_map_virt_to_phy(root,VIRT_KERNEL_START,(uintn_t)image_phy_start,
		kernel_end-kernel_start,MEM_KERNEL,rw),"kernel map failed");
	struct{uint8_t*start,*end;unsigned flags;}sections[]={
		{setuphead_start,setuphead_end,MEM_FLAG_RO},
		{setupcode_start,setupcode_end,MEM_FLAG_ROX},
		{text_start,text_end,MEM_FLAG_ROX},
		{rodata_start,rodata_end,MEM_FLAG_RO},
		{initdata_start,initdata_end,MEM_FLAG_RO},
		{symbols_start,symbols_end,MEM_FLAG_RO},
	};
	for(size_t i=0;i<ARRAYLEN(sections);i++){
		uintn_t offset=sections[i].start-kernel_start;
		size_t size=round_up(sections[i].end-sections[i].start,PAGE_SIZE);
		memory_map_flags flags={.num=sections[i].flags};
		if(!size)continue;
		PANIC_IF(mmu_map_virt_to_phy(root,VIRT_KERNEL_START+offset,
			(uintn_t)image_phy_start+offset,size,MEM_KERNEL,flags),"kernel protection failed");
	}
	boot_mapping=false;
	return (uintn_t)root;
}
