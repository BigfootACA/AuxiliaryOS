/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* ARM64 Stage-2 descriptor layout follows Linux arm64 KVM hyp/pgtable.c. */

#include<arch/arm64/virt-stage2.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/page.h>
#include<hyp.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define S2_TABLE_ENTRIES 512
#define S2_LEVEL_COUNT 4
#define S2_INDEX_BITS 9
#define S2_LEVEL_ONE_IPA_BITS (PAGE_SIZE_BITS+3*S2_INDEX_BITS)
#define S2_ROOT_CONCAT_BITS 4
#define S2_SL0_BASE 2
#define S2_ADDRESS_MASK UINT64_C(0x0000fffffffff000)
#define S2_TYPE_MASK UINT64_C(3)
#define S2_TABLE_OR_PAGE UINT64_C(3)
#define S2_NORMAL_WB (UINT64_C(15)<<2)
#define S2_READ (UINT64_C(1)<<6)
#define S2_WRITE (UINT64_C(1)<<7)
#define S2_INNER_SHAREABLE (UINT64_C(3)<<8)
#define S2_ACCESS_FLAG (UINT64_C(1)<<10)
#define S2_EXECUTE_NEVER (UINT64_C(2)<<53)
#define S2_VTCR_RES1 (UINT64_C(1)<<31)
#define S2_VTCR_WBWA ((UINT64_C(1)<<8)|(UINT64_C(1)<<10))
#define S2_VTCR_INNER_SHAREABLE (UINT64_C(3)<<12)
#define S2_VTCR_PS_SHIFT 16
#define S2_VTCR_SL0_SHIFT 6
#define S2_MMFR0_TGRAN4_SHIFT 28
#define S2_MMFR0_TGRAN4_2_SHIFT 40
#define S2_PA_ENCODING_48_BITS 5

typedef enum stage2_granule_support{
	STAGE2_GRANULE_INHERIT=0,
	STAGE2_GRANULE_UNSUPPORTED=1,
	STAGE2_GRANULE_SUPPORTED=2,
	STAGE2_GRANULE_LPA2=3,
}stage2_granule_support;

typedef struct stage2_page{
	struct stage2_page*next;
	page*backing;
	unsigned order;
}stage2_page;

struct arm64_stage2{
	unsigned refs;
	unsigned first_level;
	unsigned root_entries;
	virt_memory_view*view;
	stage2_page*pages;
	uint64_t*root;
	uint64_t*saved_root;
	bool revoked;
	uint64_t control;
	uint64_t physical_limit;
};

/* The diagnostic uses VMID zero and broadcasts its invalidation. */
static spinlock probe_lock=spinlock_initiator;

static unsigned first_level(unsigned ipa_bits){
	/* As in Linux, concatenate up to16 L1 roots before introducing L0.
	 * CPUs with at most42 PA bits cannot start Stage-2 at level zero. */
	return ipa_bits>S2_LEVEL_ONE_IPA_BITS+S2_ROOT_CONCAT_BITS?0:1;
}

static int stage2_configuration(unsigned ipa_bits,uint64_t*control,uint64_t*limit){
	static const unsigned pa_bits[]={32,36,40,42,44,48,52,56};
	uint64_t mmfr0;
	__asm__ volatile("mrs %0,id_aa64mmfr0_el1":"=r"(mmfr0));
	unsigned ps=mmfr0&15;
	unsigned granule=(mmfr0>>S2_MMFR0_TGRAN4_SHIFT)&15;
	stage2_granule_support stage2=(mmfr0>>S2_MMFR0_TGRAN4_2_SHIFT)&15;
	if(stage2==STAGE2_GRANULE_UNSUPPORTED||stage2>STAGE2_GRANULE_LPA2)return ENOTSUP;
	if(stage2==STAGE2_GRANULE_INHERIT&&granule>1)return ENOTSUP;
	if(ps>=ARRAY_SIZE(pa_bits))return ENOTSUP;
	if(ps>S2_PA_ENCODING_48_BITS)ps=S2_PA_ENCODING_48_BITS;
	if(ipa_bits<VIRT_MEMORY_MIN_IPA_BITS||ipa_bits>pa_bits[ps])return ENOTSUP;
	unsigned sl0=S2_SL0_BASE-first_level(ipa_bits);
	*control=S2_VTCR_RES1|S2_VTCR_WBWA|S2_VTCR_INNER_SHAREABLE;
	*control|=((uint64_t)ps<<S2_VTCR_PS_SHIFT)|((uint64_t)sl0<<S2_VTCR_SL0_SHIFT)|(64-ipa_bits);
	*limit=UINT64_C(1)<<pa_bits[ps];
	return 0;
}

int arm64_stage2_cpu_limits(unsigned*ipa_bits){
	if(!ipa_bits)return EINVAL;
	uint64_t control,limit;
	int result=stage2_configuration(VIRT_MEMORY_MIN_IPA_BITS,&control,&limit);
	if(!result)*ipa_bits=__builtin_ctzll(limit);
	return result;
}

int arm64_stage2_check_cpu(const arm64_stage2*stage2){
	if(!stage2)return EINVAL;
	uint64_t control,limit;
	int result=stage2_configuration(virt_memory_view_ipa_bits(stage2->view),&control,&limit);
	if(result)return result;
	return stage2->physical_limit>limit?ENOTSUP:0;
}

static uint64_t*allocate_table(arm64_stage2*stage2,unsigned order){
	stage2_page*table=zalloc(sizeof(*table));
	size_t bytes=(size_t)PAGE_SIZE<<order;
	if(!table)return NULL;
	if(!(table->backing=alloc_pages_flags(order,0))){
		free(table);
		return NULL;
	}
	uintn_t physical=page_to_phys(table->backing);
	if((physical&(bytes-1))||physical>=stage2->physical_limit||bytes>stage2->physical_limit-physical){
		free_pages(table->backing,order);
		free(table);
		EPRET(ERANGE);
	}
	table->next=stage2->pages;
	table->order=order;
	stage2->pages=table;
	uint64_t*data=page_to_virt(table->backing);
	memzero(data,bytes);
	return data;
}

static unsigned table_index(const arm64_stage2*stage2,uint64_t address,unsigned level){
	unsigned entries=level==stage2->first_level?stage2->root_entries:S2_TABLE_ENTRIES;
	return (address>>(PAGE_SIZE_BITS+S2_INDEX_BITS*(S2_LEVEL_COUNT-1-level)))&(entries-1);
}

static int map_page(arm64_stage2*stage2,uint64_t address,uint64_t physical,unsigned access){
	uint64_t*table=stage2->root;
	for(unsigned level=stage2->first_level;level<S2_LEVEL_COUNT-1;level++){
		uint64_t*entry=&table[table_index(stage2,address,level)];
		if(!*entry){
			uint64_t*child=allocate_table(stage2,0);
			if(!child)return errno?:ENOMEM;
			*entry=mm_virt_to_phys((uintn_t)child)|S2_TABLE_OR_PAGE;
		}
		table=(void*)mm_phys_to_virt(*entry&S2_ADDRESS_MASK);
	}
	uint64_t*entry=&table[table_index(stage2,address,S2_LEVEL_COUNT-1)];
	if(*entry)return EEXIST;
	*entry=physical|S2_TABLE_OR_PAGE|S2_NORMAL_WB|S2_INNER_SHAREABLE|S2_ACCESS_FLAG;
	if(access&VIRT_MEMORY_READ)*entry|=S2_READ;
	if(access&VIRT_MEMORY_WRITE)*entry|=S2_WRITE;
	if(!(access&VIRT_MEMORY_EXECUTE))*entry|=S2_EXECUTE_NEVER;
	return 0;
}

arm64_stage2*arm64_stage2_ref(arm64_stage2*stage2){
	if(stage2)__atomic_add_fetch(&stage2->refs,1,__ATOMIC_RELAXED);
	return stage2;
}

void arm64_stage2_unref(arm64_stage2*stage2){
	if(!stage2||__atomic_sub_fetch(&stage2->refs,1,__ATOMIC_ACQ_REL))return;
	while(stage2->pages){
		stage2_page*table=stage2->pages;
		stage2->pages=table->next;
		free_pages(table->backing,table->order);
		free(table);
	}
	virt_memory_view_unref(stage2->view);
	free(stage2->saved_root);
	free(stage2);
}

arm64_stage2*arm64_stage2_create(virt_memory_view*view){
	int result;
	if(!view)EPRET(EINVAL);
	if(!virt_memory_view_valid(view))EPRET(EAGAIN);
	arm64_stage2*stage2=zalloc(sizeof(*stage2));
	if(!stage2)return NULL;
	stage2->refs=1;
	stage2->view=virt_memory_view_ref(view);
	unsigned ipa_bits=virt_memory_view_ipa_bits(view);
	if((result=stage2_configuration(ipa_bits,&stage2->control,&stage2->physical_limit)))goto fail;
	stage2->first_level=first_level(ipa_bits);
	unsigned root_order=stage2->first_level==1&&ipa_bits>S2_LEVEL_ONE_IPA_BITS?ipa_bits-S2_LEVEL_ONE_IPA_BITS:0;
	stage2->root_entries=S2_TABLE_ENTRIES<<root_order;
	stage2->saved_root=malloc(stage2->root_entries*sizeof(*stage2->saved_root));
	if(!stage2->saved_root){
		result=ENOMEM;
		goto fail;
	}
	if(!(stage2->root=allocate_table(stage2,root_order))){
		result=errno?:ENOMEM;
		goto fail;
	}
	for(unsigned id=0;id<virt_memory_view_slot_count(view);id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(view,id,&slot))continue;
		for(size_t offset=0;offset<slot.size;offset+=PAGE_SIZE){
			uintn_t physical;
			result=virt_memory_slot_page(&slot,offset,&physical);
			if(result==EFAULT&&slot.user_pages)continue;
			if(result)goto fail;
			if(physical>=stage2->physical_limit||PAGE_SIZE>stage2->physical_limit-physical){
				result=ERANGE;
				goto fail;
			}
			if((result=map_page(stage2,slot.address+offset,physical,virt_memory_slot_access(&slot,offset))))goto fail;
		}
	}
	if(!virt_memory_view_valid(view)){
		result=EAGAIN;
		goto fail;
	}
	/* A physical EL2 walker must not depend on dirty EL1 cache lines. */
	for(stage2_page*table=stage2->pages;table;table=table->next)
		cache_wb_data(page_to_virt(table->backing),(size_t)PAGE_SIZE<<table->order);
	return stage2;
fail:
	arm64_stage2_unref(stage2);
	EPRET(result);
}

void arm64_stage2_revoke(arm64_stage2*stage2){
	if(stage2->revoked)return;
	memcpy(stage2->saved_root,stage2->root,stage2->root_entries*sizeof(*stage2->root));
	stage2->revoked=true;
	for(unsigned index=0;index<stage2->root_entries;index++)__atomic_store_n(&stage2->root[index],0,__ATOMIC_RELEASE);
	cache_wb_data(stage2->root,(size_t)stage2->root_entries*sizeof(uint64_t));
}

int arm64_stage2_restore(arm64_stage2*stage2){
	if(!stage2)return EINVAL;
	if(!virt_memory_view_valid(stage2->view))return EAGAIN;
	if(!stage2->revoked)return 0;
	for(unsigned index=0;index<stage2->root_entries;index++)
		__atomic_store_n(&stage2->root[index],stage2->saved_root[index],__ATOMIC_RELEASE);
	cache_wb_data(stage2->root,(size_t)stage2->root_entries*sizeof(uint64_t));
	stage2->revoked=false;
	return 0;
}

uint64_t arm64_stage2_root(const arm64_stage2*stage2){
	return stage2?mm_virt_to_phys((uintn_t)stage2->root):0;
}

uint64_t arm64_stage2_control(const arm64_stage2*stage2){
	return stage2?stage2->control:0;
}

int arm64_stage2_lookup(const arm64_stage2*stage2,uint64_t address,unsigned access,uintn_t*physical){
	if(!stage2||!physical||!access||(access&~(VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE)))return EINVAL;
	if(address>=(UINT64_C(1)<<virt_memory_view_ipa_bits(stage2->view)))return EFAULT;
	const uint64_t*table=stage2->root;
	uint64_t entry=0;
	for(unsigned level=stage2->first_level;level<S2_LEVEL_COUNT;level++){
		entry=__atomic_load_n(&table[table_index(stage2,address,level)],__ATOMIC_ACQUIRE);
		if((entry&S2_TYPE_MASK)!=S2_TABLE_OR_PAGE)return EFAULT;
		if(level<S2_LEVEL_COUNT-1)table=(void*)mm_phys_to_virt(entry&S2_ADDRESS_MASK);
	}
	if((access&VIRT_MEMORY_READ)&&!(entry&S2_READ))return EACCES;
	if((access&VIRT_MEMORY_WRITE)&&!(entry&S2_WRITE))return EACCES;
	if((access&VIRT_MEMORY_EXECUTE)&&(entry&S2_EXECUTE_NEVER))return EACCES;
	*physical=(entry&S2_ADDRESS_MASK)|(address&(PAGE_SIZE-1));
	return 0;
}

int arm64_stage2_probe(const arm64_stage2*stage2,uint64_t address,bool write,uint64_t*par){
	if(!stage2||!par)return EINVAL;
	if(address>=(UINT64_C(1)<<virt_memory_view_ipa_bits(stage2->view)))return EINVAL;
	uint64_t control,limit;
	uintn_t flags=spinlock_lock_irqsave(&probe_lock);
	int result=stage2_configuration(virt_memory_view_ipa_bits(stage2->view),&control,&limit);
	if(!result&&(control!=stage2->control||limit!=stage2->physical_limit))result=ENOTSUP;
	if(!result){
		hyp_call_data data={.req={.id=HYP_CALL_STAGE2_AT}};
		data.req.arg[0]=arm64_stage2_root(stage2);
		data.req.arg[1]=stage2->control;
		data.req.arg[2]=address;
		data.req.arg[3]=write;
		if(!hyp_call(&data))result=errno?:ENOTSUP;
		else if(data.res.error)result=data.res.error;
		else *par=data.res.arg0;
	}
	spinlock_unlock_irqrestore(&probe_lock,flags);
	return result;
}
