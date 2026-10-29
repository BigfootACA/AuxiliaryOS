/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Independent EL2 Stage-1 spaces for the native monitor execution engine. */

#include<arch/arm64/hyp-space.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/core/irq.h>
#include<arch/arm64/platform.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define HYP_TABLE_ENTRIES 512
#define HYP_INDEX_BITS 9
#define HYP_ADDRESS_MASK UINT64_C(0x0000fffffffff000)
#define HYP_PAGE_VALID UINT64_C(3)
#define HYP_PAGE_TYPE_MASK UINT64_C(3)
#define HYP_PAGE_RO (UINT64_C(1)<<7)
#define HYP_PAGE_AF (UINT64_C(1)<<10)
#define HYP_PAGE_SHARED (UINT64_C(3)<<8)
#define HYP_PAGE_XN (UINT64_C(1)<<54)
#define HYP_PAGE_PXN (UINT64_C(1)<<53)
#define HYP_PAGE_AP_NHOST (UINT64_C(1)<<6)
#define HYP_HCR_E2H (UINT64_C(1)<<34)
#define HYP_HCR_TGE (UINT64_C(1)<<27)
#define HYP_HCR_VM (UINT64_C(1)<<0)
#define HYP_SCTLR_M (UINT64_C(1)<<0)
#define HYP_SCTLR_EE (UINT64_C(1)<<25)
#define HYP_TCR_RES1 ((UINT64_C(1)<<31)|(UINT64_C(1)<<23))
#define HYP_TCR_WB ((UINT64_C(1)<<8)|(UINT64_C(1)<<10)|(UINT64_C(3)<<12))
#define HYP_TCR_VHE_HIGH ((UINT64_C(1)<<23)|(UINT64_C(16)<<16)|(UINT64_C(1)<<24)|(UINT64_C(1)<<26))
#define HYP_TCR_VHE_HIGH_GRANULE ((UINT64_C(3)<<28)|(UINT64_C(2)<<30))
#define HYP_PS_48 5

extern char _hyp_text_start[],_hyp_text_end[];
extern char _hyp_rodata_start[],_hyp_rodata_end[];
extern char _hyp_data_start[],_hyp_data_end[];

typedef enum hyp_granule_support{
	HYP_GRANULE_4K=0,
	HYP_GRANULE_4K_LPA2=1,
	HYP_GRANULE_UNSUPPORTED=15,
}hyp_granule_support;

typedef struct hyp_table_page{
	struct hyp_table_page*next;
	page*backing;
}hyp_table_page;

struct arm64_hyp_space{
	unsigned refs;
	unsigned busy;
	bool vhe;
	uint64_t control;
	uint64_t limit;
	uint64_t*root;
	hyp_table_page*pages;
	mm_pinned_region*mailbox;
	mm_pinned_region*context;
};

static int configuration(uint64_t*control,uint64_t*limit,bool*vhe){
	static const unsigned bits[]={32,36,40,42,44,48,52,56};
	hyp_call_data info={.req={.id=HYP_CALL_INFO}};
	if(!hyp_call(&info))return errno?:ENOTSUP;
	if(info.res.error)return info.res.error;
	if(info.res.arg0!=HYP_ABI_VERSION)return EPROTO;
	if(!(info.res.arg1&HYP_FEATURE_SCOPED))return ENOTSUP;
	if(info.res.arg2&HYP_HCR_VM)return EBUSY;
	if(!arm64_host_is_vhe()){
		if(info.res.arg2&HYP_HCR_TGE)return EBUSY;
		if(info.res.arg3&HYP_SCTLR_M)return EBUSY;
	}
	if(info.res.arg3&HYP_SCTLR_EE)return ENOTSUP;
	uint64_t mmfr0;
	__asm__ volatile("mrs %0,id_aa64mmfr0_el1":"=r"(mmfr0));
	hyp_granule_support granule=(mmfr0>>28)&15;
	if(granule!=HYP_GRANULE_4K&&granule!=HYP_GRANULE_4K_LPA2)return ENOTSUP;
	unsigned ps=mmfr0&15;
	if(ps>=ARRAY_SIZE(bits))return ENOTSUP;
	if(ps>HYP_PS_48)ps=HYP_PS_48;
	*vhe=!!(info.res.arg2&HYP_HCR_E2H);
	*limit=UINT64_C(1)<<bits[ps];
	*control=16|HYP_TCR_WB;
	if(*vhe)*control|=((uint64_t)ps<<32)|HYP_TCR_VHE_HIGH|HYP_TCR_VHE_HIGH_GRANULE;
	else *control|=((uint64_t)ps<<16)|HYP_TCR_RES1;
	return 0;
}

static uint64_t*new_table(arm64_hyp_space*space){
	hyp_table_page*node=zalloc(sizeof(*node));
	if(!node)return NULL;
	if(!(node->backing=alloc_pages_flags(0,0))){
		free(node);
		return NULL;
	}
	uint64_t physical=page_to_phys(node->backing);
	if(physical>=space->limit||PAGE_SIZE>space->limit-physical){
		free_page(node->backing);
		free(node);
		EPRET(ERANGE);
	}
	node->next=space->pages;
	space->pages=node;
	uint64_t*table=page_to_virt(node->backing);
	memzero(table,PAGE_SIZE);
	return table;
}

static unsigned index_for(uint64_t address,unsigned level){
	return (address>>(PAGE_SIZE_BITS+HYP_INDEX_BITS*(3-level)))&(HYP_TABLE_ENTRIES-1);
}

static int map_range(arm64_hyp_space*space,uint64_t physical,size_t size,unsigned access){
	if(!size||(physical|size)%PAGE_SIZE||physical>=space->limit||size>space->limit-physical)return EINVAL;
	if(!(access&VIRT_MEMORY_READ)||(access&~(VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE)))return EINVAL;
	if((access&VIRT_MEMORY_WRITE)&&(access&VIRT_MEMORY_EXECUTE))return EINVAL;
	uint64_t attributes=HYP_PAGE_VALID|HYP_PAGE_SHARED|HYP_PAGE_AF;
	if(!space->vhe)attributes|=HYP_PAGE_AP_NHOST;
	if(!(access&VIRT_MEMORY_WRITE))attributes|=HYP_PAGE_RO;
	if(access&VIRT_MEMORY_EXECUTE){
		if(space->vhe)attributes|=HYP_PAGE_XN;
	}else{
		attributes|=HYP_PAGE_XN;
		if(space->vhe)attributes|=HYP_PAGE_PXN;
	}
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		uint64_t address=physical+offset,*table=space->root;
		for(unsigned level=0;level<3;level++){
			uint64_t*entry=&table[index_for(address,level)];
			if(!*entry){
				uint64_t*child=new_table(space);
				if(!child)return errno?:ENOMEM;
				*entry=mm_virt_to_phys((uintn_t)child)|HYP_PAGE_VALID;
			}
			table=(void*)mm_phys_to_virt(*entry&HYP_ADDRESS_MASK);
		}
		uint64_t*entry=&table[index_for(address,3)];
		if(*entry)return EEXIST;
		*entry=address|attributes;
	}
	return 0;
}

static int map_image_range(arm64_hyp_space*space,const char*begin,const char*end,unsigned access){
	if((uintn_t)end<=(uintn_t)begin||((uintn_t)begin|(uintn_t)end)%PAGE_SIZE)return EINVAL;
	uint64_t physical=mm_virt_to_phys((uintn_t)begin);
	size_t size=(uintn_t)end-(uintn_t)begin;
	if(physical==UINTN_MAX||mm_virt_to_phys((uintn_t)end-PAGE_SIZE)!=physical+size-PAGE_SIZE)return EFAULT;
	return map_range(space,physical,size,access);
}

arm64_hyp_space*arm64_hyp_space_ref(arm64_hyp_space*space){
	if(space)__atomic_add_fetch(&space->refs,1,__ATOMIC_RELAXED);
	return space;
}

void arm64_hyp_space_unref(arm64_hyp_space*space){
	if(!space||__atomic_sub_fetch(&space->refs,1,__ATOMIC_ACQ_REL))return;
	while(space->pages){
		hyp_table_page*node=space->pages;
		space->pages=node->next;
		free_page(node->backing);
		free(node);
	}
	mm_pinned_unref(space->context);
	mm_pinned_unref(space->mailbox);
	free(space);
}

arm64_hyp_space*arm64_hyp_space_create(mm_pinned_region*context){
	if(context&&mm_pinned_size(context)>HYP_SCOPE_CONTEXT_MAX)EPRET(E2BIG);
	uint64_t control,limit;
	bool vhe;
	uintn_t flags=irq_save();
	int result=configuration(&control,&limit,&vhe);
	irq_restore(flags);
	if(result)EPRET(result);
	arm64_hyp_space*space=zalloc(sizeof(*space));
	if(!space)return NULL;
	space->refs=1;
	space->control=control;
	space->limit=limit;
	space->vhe=vhe;
	space->context=mm_pinned_ref(context);
	if(!(space->mailbox=mm_pinned_alloc(0))||!(space->root=new_table(space))){
		result=errno?:ENOMEM;
		goto fail;
	}
	if((result=map_image_range(space,_hyp_text_start,_hyp_text_end,VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE)))goto fail;
	if((result=map_image_range(space,_hyp_rodata_start,_hyp_rodata_end,VIRT_MEMORY_READ)))goto fail;
	if((result=map_image_range(space,_hyp_data_start,_hyp_data_end,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE)))goto fail;
	if((result=map_range(space,mm_pinned_phys(space->mailbox),PAGE_SIZE,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE)))goto fail;
	if(context&&(result=map_range(space,mm_pinned_phys(context),mm_pinned_size(context),VIRT_MEMORY_READ|VIRT_MEMORY_WRITE)))goto fail;
	for(hyp_table_page*node=space->pages;node;node=node->next)cache_wb_data(page_to_virt(node->backing),PAGE_SIZE);
	return space;
fail:
	arm64_hyp_space_unref(space);
	EPRET(result);
}

uint64_t arm64_hyp_space_root(const arm64_hyp_space*space){
	return space?mm_virt_to_phys((uintn_t)space->root):0;
}

uint64_t arm64_hyp_space_control(const arm64_hyp_space*space){
	return space?space->control:0;
}

int arm64_hyp_space_lookup(const arm64_hyp_space*space,uint64_t address,unsigned access,uintn_t*physical){
	if(!space||!physical||!access||(access&~(VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE)))return EINVAL;
	if(address>=(UINT64_C(1)<<48))return EFAULT;
	const uint64_t*table=space->root;
	uint64_t entry=0;
	for(unsigned level=0;level<4;level++){
		entry=table[index_for(address,level)];
		if((entry&HYP_PAGE_TYPE_MASK)!=HYP_PAGE_VALID)return EFAULT;
		if(level<3)table=(void*)mm_phys_to_virt(entry&HYP_ADDRESS_MASK);
	}
	if((access&VIRT_MEMORY_WRITE)&&(entry&HYP_PAGE_RO))return EACCES;
	uint64_t xn=space->vhe?HYP_PAGE_PXN:HYP_PAGE_XN;
	if((access&VIRT_MEMORY_EXECUTE)&&(entry&xn))return EACCES;
	*physical=(entry&HYP_ADDRESS_MASK)|(address&(PAGE_SIZE-1));
	return 0;
}

int arm64_hyp_space_call(arm64_hyp_space*space,hyp_call_data*data){
	if(!space||!data)return EINVAL;
	arm64_hyp_space_ref(space);
	unsigned expected=0;
	if(!__atomic_compare_exchange_n(&space->busy,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED)){
		arm64_hyp_space_unref(space);
		return EBUSY;
	}
	uint64_t control,limit;
	bool vhe;
	uintn_t flags=irq_save();
	int result=configuration(&control,&limit,&vhe);
	if(!result&&(control!=space->control||limit!=space->limit||vhe!=space->vhe))result=ENOTSUP;
	if(!result){
		hyp_call_data*mailbox=mm_pinned_data(space->mailbox);
		memcpy(&mailbox->req,&data->req,sizeof(data->req));
		memzero(&mailbox->res,sizeof(mailbox->res));
		hyp_call_data call={.req={.id=HYP_CALL_SCOPED}};
		call.req.arg[0]=arm64_hyp_space_root(space);
		call.req.arg[1]=space->control;
		call.req.arg[2]=mm_pinned_phys(space->mailbox);
		call.req.arg[3]=mm_pinned_phys(space->context);
		call.req.arg[4]=mm_pinned_size(space->context);
		if(!hyp_call(&call))result=errno?:ENOTSUP;
		else if(call.res.error)result=call.res.error;
		else memcpy(&data->res,&mailbox->res,sizeof(data->res));
	}
	irq_restore(flags);
	__atomic_store_n(&space->busy,0,__ATOMIC_RELEASE);
	arm64_hyp_space_unref(space);
	return result;
}
