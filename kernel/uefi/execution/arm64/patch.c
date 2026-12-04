/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Dynamic patching of emulated instructions.
 *
 * The first trap of an emulated instruction copies its code page to a shadow
 * page that the host maps in place of the original, with the instruction
 * replaced: by an equivalent EL0 instruction when one exists, otherwise by an
 * SVC whose immediate names the site, which the fast trap path emulates
 * without the general dispatch and return path. Guest memory is never
 * modified: data reads go to the original page, the guest's own tables keep
 * pointing at it, and after ExitBootServices the loader runs original code.
 */

#define TAG "efi-patch"
#include<reference/esr.h>
#include<kernel/core/log.h>
#include"cpu-state-private.h"
#include"../execution-private.h"
#include"../service-trace.h"
#include<kernel/mm/pinned.h>
#include<kernel/mm/cache.h>

#define PATCH_SITES 0x8000U
#define PATCH_PAGES 1024U
#define PATCH_SVC UINT32_C(0xD4000001)
#define PATCH_SVC_SITE UINT32_C(0x8000)
#define PATCH_LOG_SITES 64U

struct efi_arm64_patch_site{
	uint64_t physical;
	uint32_t instruction;
	efi_patch_kind kind;
};

struct efi_arm64_patch_page{
	uint64_t physical;
	mm_pinned_region*shadow;
	mm_pinned_region*original;
	size_t offset;
	uint32_t prot;
	uint32_t firmware_prot;
	bool active;
};

static efi_arm64_patch_page*find_page(efi_arm64_cpu_state*state,uint64_t page){
	for(unsigned i=0;i<state->patch_page_count;i++){
		efi_arm64_patch_page*entry=&state->patch_pages[i];
		if(entry->active&&entry->physical==page)return entry;
	}
	return NULL;
}

/* True while the host identity view still maps the page's shadow. */
static bool shadow_mapped(efi_arm64_cpu_state*state,const efi_arm64_patch_page*entry){
	mm_struct*mm=state->domain->mm;
	bool mapped;
	spinlock_lock(&mm->lock);
	vm_area*area=mm_find_area_locked(mm,entry->physical);
	mapped=area&&(area->flags&VM_PINNED)&&area->pinned==entry->shadow;
	spinlock_unlock(&mm->lock);
	return mapped;
}

mm_pinned_region*efi_arm64_patch_original(efi_arm64_cpu_state*state,uintn_t address,size_t*offset,uint32_t*prot){
	efi_arm64_patch_page*entry=state->patch_pages?find_page(state,round_down(address,PAGE_SIZE)):NULL;
	if(!entry||!shadow_mapped(state,entry))return NULL;
	*offset=entry->offset+(address-entry->physical);
	*prot=entry->prot;
	return mm_pinned_ref(entry->original);
}

bool efi_arm64_patch_identity_locked(efi_arm64_cpu_state*state,const vm_area*area,uint32_t*prot){
	if(!state->patch_pages||area->end-area->start!=PAGE_SIZE||!area->pinned)return false;
	const efi_arm64_patch_page*entry=find_page(state,area->start);
	if(!entry||area->pinned!=entry->shadow)return false;
	*prot=entry->prot;
	return true;
}

mm_pinned_region*efi_arm64_patch_shadow(efi_arm64_cpu_state*state,uintn_t page){
	efi_arm64_patch_page*entry=state->patch_pages?find_page(state,page):NULL;
	if(!entry||!shadow_mapped(state,entry))return NULL;
	return mm_pinned_ref(entry->shadow);
}

/* Only the identity view is remapped. Translated views keep their cached
 * entries, which still name the original code, until the guest's own TLBI:
 * flushing them here would expose a new translation regime early. */
static int remap(efi_arm64_cpu_state*state,uint64_t page,mm_pinned_region*region,size_t offset,uint32_t prot,bool flush){
	mm_struct*mm=state->domain->mm;
	int error=mm_unmap_area(mm,page,PAGE_SIZE);
	if(!error)error=mm_map_pinned(mm,page,region,offset,PAGE_SIZE,prot);
	if(!error&&flush)error=efi_arm64_native_invalidate_locked(state);
	return error;
}

static void revert_page(efi_arm64_cpu_state*state,efi_arm64_patch_page*entry){
	/* Translated views may map the read-only shadow; the store must retry
	 * against the original, so drop them, as a TLB may at any time. */
	if(remap(state,entry->physical,entry->original,entry->offset,entry->firmware_prot,true))return;
	entry->active=false;
	mm_pinned_unref(entry->shadow);
	mm_pinned_unref(entry->original);
	entry->shadow=entry->original=NULL;
}

void efi_arm64_patch_flush_locked(efi_arm64_cpu_state*state){
	for(unsigned i=0;state->patch_pages&&i<state->patch_page_count;i++){
		efi_arm64_patch_page*entry=&state->patch_pages[i];
		if(entry->active)revert_page(state,entry);
	}
}

static efi_arm64_patch_page*shadow_page(efi_arm64_cpu_state*state,uint64_t page){
	efi_arm64_patch_page*entry=find_page(state,page);
	if(entry)return entry;
	if(state->patch_page_count==PATCH_PAGES)return NULL;
	size_t offset=0;
	uint32_t maximum=0;
	mm_pinned_region*original=efi_arm64_physical_pin(state,page,&offset,&maximum);
	if(!original)return NULL;
	mm_struct*mm=state->domain->mm;
	uint32_t firmware=0;
	spinlock_lock(&mm->lock);
	vm_area*area=mm_find_area_locked(mm,page);
	if(area&&(area->flags&VM_PINNED)&&area->pinned&&area->start<=page&&page<area->end)
		firmware=area->prot&maximum;
	spinlock_unlock(&mm->lock);
	if(!(firmware&VM_READ)){
		mm_pinned_unref(original);
		return NULL;
	}
	mm_pinned_region*shadow=mm_pinned_alloc(0);
	if(!shadow){
		mm_pinned_unref(original);
		return NULL;
	}
	memcpy(mm_pinned_data(shadow),(void*)mm_phys_to_virt(page),PAGE_SIZE);
	/* The copy is fetched as code from a new physical page. */
	cache_inv_ins(mm_pinned_data(shadow),PAGE_SIZE);
	/* Read-only: a guest store reverts the page instead of diverging from it. */
	if(remap(state,page,shadow,0,(firmware&~VM_WRITE)|VM_READ,false)){
		(void)remap(state,page,original,offset,firmware,false);
		mm_pinned_unref(shadow);
		mm_pinned_unref(original);
		return NULL;
	}
	entry=&state->patch_pages[state->patch_page_count++];
	*entry=(efi_arm64_patch_page){
		.physical=page,
		.shadow=shadow,
		.original=original,
		.offset=offset,
		.prot=maximum,
		.firmware_prot=firmware,
		.active=true,
	};
	return entry;
}

static int code_physical(efi_arm64_cpu_state*state,uint64_t pc,uint64_t*physical){
	if(!state->native_active){
		*physical=pc;
		return 0;
	}
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	arm64_stage1_translation translated={0};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	int error=arm64_stage1_translate(
		&state->translation,&operations,state,pc,sizeof(uint32_t),
		ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,&context,&translated
	);
	if(!error)*physical=(uint64_t)translated.physical;
	return error;
}

static uint32_t replacement(unsigned index){
	return PATCH_SVC|((PATCH_SVC_SITE|index)<<5);
}

void efi_arm64_patch_unpatch(efi_execution*image,uint64_t pc,uint32_t*word){
	efi_arm64_cpu_state*state;
	uint64_t physical;
	if(efi_execution_el1(image->domain->execution)||efi_arm64_cpu_begin(image->domain,&state))return;
	unsigned count=__atomic_load_n(&state->patch_site_count,__ATOMIC_ACQUIRE);
	if(count&&!code_physical(state,pc,&physical))for(unsigned i=0;i<count;i++){
		const efi_arm64_patch_site*site=&state->patch_sites[i];
		if(site->physical!=physical||*word!=replacement(i))continue;
		*word=site->instruction;
		break;
	}
	efi_arm64_cpu_end(state);
}

void efi_arm64_patch_note(efi_execution*image,uint64_t pc,uint32_t instruction){
	efi_patch_kind kind=efi_execution_patch_kind(instruction);
	if(kind==EFI_PATCH_CONSTANT)kind=EFI_PATCH_DIRECT;
	efi_arm64_cpu_state*state;
	uint64_t physical;
	if(kind==EFI_PATCH_NONE||efi_execution_el1(image->domain->execution)||(pc&3U))return;
	if(efi_arm64_cpu_begin(image->domain,&state))return;
	if(state->patch_full||state->sealed||code_physical(state,pc,&physical))goto done;
	if(!state->patch_sites){
		state->patch_sites=zalloc(PATCH_SITES*sizeof(*state->patch_sites));
		state->patch_pages=zalloc(PATCH_PAGES*sizeof(*state->patch_pages));
		if(!state->patch_sites||!state->patch_pages){
			state->patch_full=true;
			goto done;
		}
	}
	unsigned count=__atomic_load_n(&state->patch_site_count,__ATOMIC_RELAXED);
	if(count==PATCH_SITES||state->patch_page_count==PATCH_PAGES){
		state->patch_full=true;
		log_info("EFI runtime %llu: patch capacity reached",(unsigned long long)state->domain->id);
		goto done;
	}
	/* Code outside this Runtime's own memory keeps trapping. */
	efi_arm64_patch_page*entry=shadow_page(state,round_down(physical,PAGE_SIZE));
	if(!entry)goto done;
	uint32_t*word=(uint32_t*)((uint8_t*)mm_pinned_data(entry->shadow)+(physical-entry->physical));
	/* Another view of the same code may have patched this word already. */
	if(*word!=instruction)goto done;
	efi_arm64_patch_site*site=&state->patch_sites[count];
	*site=(efi_arm64_patch_site){.physical=physical,.instruction=instruction,.kind=kind};
	/* Publish the site before any CPU can execute its SVC. */
	__atomic_store_n(&state->patch_site_count,count+1,__ATOMIC_RELEASE);
	__atomic_store_n(word,replacement(count),__ATOMIC_RELAXED);
	cache_inv_ins(word,sizeof(*word));
	if(!((count+1)%PATCH_LOG_SITES))log_info(
		"EFI runtime %llu: %u instructions patched on %u pages",
		(unsigned long long)state->domain->id,count+1,state->patch_page_count
	);
done:
	efi_arm64_cpu_end(state);
}

exec_fast_result efi_arm64_patch_trap(efi_execution*image,cpu_context*context){
	cpu_context_aarch64*cpu=&context->arm64;
	efi_arm64_cpu_state*state=image->arm64_translation_state;
	unsigned immediate=(unsigned)(cpu->esr&UINT16_MAX);
	if(!state||cpu->esr_data.EC!=ESR_EC_SVC_AARCH64||!(immediate&PATCH_SVC_SITE))return EXEC_FAST_NONE;
	unsigned index=immediate&~PATCH_SVC_SITE;
	if(index>=__atomic_load_n(&state->patch_site_count,__ATOMIC_ACQUIRE))return EXEC_FAST_NONE;
	const efi_arm64_patch_site*site=&state->patch_sites[index];
	/* The emulator advances ELR past the instruction it emulates. */
	cpu->elr-=sizeof(uint32_t);
	uint64_t start=arm_read_cntvct();
	bool emulated=efi_execution_emulate_word(image,context,site->instruction,true);
	efi_service_trace_patched(context,site->instruction,arm_read_cntvct()-start);
	if(!emulated){
		efi_execution_report(image,context,"patched instruction could not be emulated");
		efi_execution_abort(image,cpu->elr,"patched instruction could not be emulated");
		task_exit_signal(SIGSEGV);
	}
	switch(site->kind){
		case EFI_PATCH_DIRECT:return EXEC_FAST_DONE;
		case EFI_PATCH_RESUME:
			return efi_arm64_cpu_resume(image->domain)?EXEC_FAST_EXIT:EXEC_FAST_DONE;
		default:return EXEC_FAST_EXIT;
	}
}

bool efi_arm64_patch_write_fault(efi_execution*image,cpu_context*context){
	cpu_context_aarch64*cpu=&context->arm64;
	efi_arm64_cpu_state*state=image->arm64_translation_state;
	bool reverted=false;
	if(!state||!__atomic_load_n(&state->patch_site_count,__ATOMIC_ACQUIRE))return false;
	if(cpu->esr_data.EC!=ESR_EC_LOW_EL_DATA_ABRT||!cpu->esr_data.ISS.data_abrt.WnR)return false;
	/* In the identity view only a read-only single-page region can be a
	 * shadow: leave every other store to its own handler without taking
	 * the CPU state locks another thread may hold while it waits for us. */
	if(!__atomic_load_n(&state->native_active,__ATOMIC_ACQUIRE)){
		mm_struct*mm=image->domain->mm;
		spinlock_lock(&mm->lock);
		vm_area*area=mm_find_area_locked(mm,cpu->far);
		bool candidate=area&&!(area->prot&VM_WRITE)&&area->end-area->start==PAGE_SIZE;
		spinlock_unlock(&mm->lock);
		if(!candidate)return false;
	}
	if(efi_arm64_cpu_begin(image->domain,&state))return false;
	uint64_t physical=cpu->far;
	if(state->native_active){
		const arm64_stage1_context stage={.level=ARM64_STAGE1_EL1};
		arm64_stage1_translation translated={0};
		arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
		operations.read_authorized=efi_arm64_table_read_locked;
		/* Only the page is wanted: the shadow refuses writes until reverted,
		 * and the retried store is then checked against the guest view. */
		if(arm64_stage1_translate(
			&state->translation,&operations,state,cpu->far,1,ARM64_STAGE1_READ,&stage,&translated
		))goto done;
		physical=(uint64_t)translated.physical;
	}
	efi_arm64_patch_page*entry=find_page(state,round_down(physical,PAGE_SIZE));
	if(entry){
		revert_page(state,entry);
		reverted=!entry->active;
	}
done:
	efi_arm64_cpu_end(state);
	return reverted;
}

void efi_arm64_patch_reused_locked(efi_arm64_cpu_state*state,uintn_t physical,size_t pages){
	if(!state->patch_pages||!pages||physical>UINTN_MAX-pages*PAGE_SIZE)return;
	uintn_t end=physical+pages*PAGE_SIZE;
	/* New contents are written to the original page, not through the guest:
	 * a shadow would keep executing the code of the previous owner. */
	for(unsigned i=0;i<state->patch_page_count;i++){
		efi_arm64_patch_page*entry=&state->patch_pages[i];
		if(entry->active&&entry->physical>=physical&&entry->physical<end)revert_page(state,entry);
	}
}

void efi_arm64_patch_release_locked(efi_arm64_cpu_state*state){
	for(unsigned i=0;state->patch_pages&&i<state->patch_page_count;i++){
		efi_arm64_patch_page*entry=&state->patch_pages[i];
		if(!entry->active)continue;
		mm_pinned_unref(entry->shadow);
		mm_pinned_unref(entry->original);
	}
	free(state->patch_pages);
	free(state->patch_sites);
	state->patch_pages=NULL;
	state->patch_sites=NULL;
	state->patch_page_count=state->patch_site_count=0;
}
