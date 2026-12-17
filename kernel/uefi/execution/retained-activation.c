/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-binding-private.h"
#include<kernel/core/log.h>

static uint32_t stub_adr(uintn_t slot,uintn_t stub){
	uint32_t imm=(uint32_t)(int64_t)(slot-stub)&UINT32_C(0x1fffff);
	return UINT32_C(0x10000000)|((imm&3)<<29)|(((imm>>2)&0x7ffff)<<5)|16;
}

static bool runtime_span(const efi_retained_state*state,uintn_t address,size_t bytes,bool write,bool execute){
	if(!address||!bytes||address>UINTN_MAX-bytes)return false;
	while(bytes){
		const efi_memory_descriptor*descriptor=NULL;
		for(size_t i=0;i<state->memory_count;i++){
			const efi_memory_descriptor*next=state->memory+i;
			uintn_t start=next->physical_start.uintn;
			if(address>=start&&address-start<next->pages*PAGE_SIZE){
				descriptor=next;
				break;
			}
		}
		if(!descriptor||descriptor->attribute&EFI_MEMORY_RP)return false;
		if(write&&(descriptor->attribute&EFI_MEMORY_RO))return false;
		if(execute&&(descriptor->type!=efi_rs_code||descriptor->attribute&EFI_MEMORY_XP))return false;
		size_t count=MIN(bytes,descriptor->pages*PAGE_SIZE-(address-descriptor->physical_start.uintn));
		address+=count;
		bytes-=count;
	}
	return true;
}

static bool runtime_span_nx(const efi_retained_state*state,uintn_t address,size_t bytes){
	if(!address||!bytes||address>UINTN_MAX-bytes)return false;
	while(bytes){
		const efi_memory_descriptor*descriptor=NULL;
		for(size_t i=0;i<state->memory_count;i++){
			const efi_memory_descriptor*next=state->memory+i;
			uintn_t start=next->physical_start.uintn;
			if(address>=start&&address-start<next->pages*PAGE_SIZE){
				descriptor=next;
				break;
			}
		}
		if(!descriptor||descriptor->attribute&EFI_MEMORY_RP||!(descriptor->attribute&EFI_MEMORY_XP))return false;
		size_t count=MIN(bytes,descriptor->pages*PAGE_SIZE-(address-descriptor->physical_start.uintn));
		address+=count;
		bytes-=count;
	}
	return true;
}

static int capture_runtime(const efi_memory_descriptor*descriptor,size_t index,void*context){
	(void)index;
	efi_retained_binding*binding=context;
	efi_retained_state*state=binding->runtime->state;
	if(!(descriptor->attribute&EFI_MEMORY_RUNTIME))return 0;
	if(state->memory_count==ARRAY_SIZE(state->memory)){
		binding->map_overflow=true;
		return E2BIG;
	}
	state->memory[state->memory_count++]=*descriptor;
	return 0;
}

efi_status efi_retained_binding_tables(efi_retained_binding*binding){
	efi_domain*domain=binding->domain;
	efi_retained_state*state=binding->runtime->state;
	efi_system_table system;
	efi_runtime_services runtime;
	if(mm_copy_from_user(domain->mm,&system,domain->tables,sizeof(system)))return EFI_INVALID_PARAMETER;
	if(system.header.sign!=EFI_SYSTEM_TABLE_SIGNATURE||system.header.header_size!=sizeof(system))return EFI_INVALID_PARAMETER;
	uintn_t runtime_address=(uintn_t)system.runtime_services;
	if(mm_copy_from_user(domain->mm,&runtime,runtime_address,sizeof(runtime)))return EFI_INVALID_PARAMETER;
	if(runtime.header.sign!=EFI_RUNTIME_SERVICES_SIGNATURE||runtime.header.header_size!=sizeof(runtime))return EFI_INVALID_PARAMETER;
	uintn_t stubs=efi_stub_address(domain,EFI_SVC_GET_TIME);
	uintn_t stub_targets=(stubs&~(uintn_t)(PAGE_SIZE-1))+PAGE_SIZE;
	if(
		!runtime_span(state,domain->tables,sizeof(system),true,false)||!runtime_span(state,runtime_address,sizeof(runtime),true,false)||
		!runtime_span(state,stubs,EFI_RETAINED_METHOD_COUNT*EFI_STUB_SIZE,false,true)||
		runtime_span(state,stubs,EFI_RETAINED_METHOD_COUNT*EFI_STUB_SIZE,true,false)||
		!runtime_span(state,stub_targets,PAGE_SIZE,true,false)||
		runtime_span(state,stub_targets,PAGE_SIZE,false,true)||
		!runtime_span(state,mm_pinned_phys(binding->runtime->data),sizeof(*state),true,false)||
		!runtime_span(state,state->code,state->code_bytes,false,true)||
		runtime_span(state,state->code,state->code_bytes,true,false)||
		!runtime_span(state,state->dispatch,state->dispatch_bytes,true,false)||
		runtime_span(state,state->dispatch,state->dispatch_bytes,false,true)||
		!runtime_span(state,state->wrappers,EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE,false,true)||
		!runtime_span(state,state->dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,true,false)||
		runtime_span(state,state->dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,false,true)
	)return EFI_NO_MAPPING;
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++){
		uintn_t page=state->variable_pages[i];
		if(!runtime_span(state,page,EFI_RETAINED_PAGE_SIZE,true,false)){
			log_warn("EFI Runtime arm rejected variable page %zu: page is not writable",i);
			return EFI_NO_MAPPING;
		}
		if(!runtime_span_nx(state,page,EFI_RETAINED_PAGE_SIZE)){
			log_warn("EFI Runtime arm rejected variable page %zu: page is not NX",i);
			return EFI_NO_MAPPING;
		}
	}
	uintn_t*functions=(void*)((uint8_t*)&runtime+sizeof(efi_table_header));
	for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++)if((functions[i]&3)||!runtime_span(state,functions[i],4,false,true))return EFI_NO_MAPPING;
	if(system.firmware_vendor&&!runtime_span(state,(uintn_t)system.firmware_vendor,sizeof(char16),false,false))return EFI_NO_MAPPING;
	if(system.entries>EFI_CONFIGURATION_CAPACITY)return EFI_INVALID_PARAMETER;
	if(system.entries&&!runtime_span(state,(uintn_t)system.cfg_table,system.entries*sizeof(efi_configuration_table),false,false))return EFI_NO_MAPPING;
	state->system=domain->tables;
	state->runtime=runtime_address;
	binding->system_alias=(void*)mm_phys_to_virt(domain->tables);
	binding->runtime_alias=(void*)mm_phys_to_virt(runtime_address);
	binding->stubs_alias=(void*)mm_phys_to_virt(stubs);
	log_debug("conversion covers %zu firmware descriptors; runtime MMIO outside the snapshot is skipped",state->memory_count);
	return EFI_SUCCESS;
}

static efi_status capture_events(efi_retained_binding*binding){
	efi_domain*domain=binding->domain;
	efi_retained_state*state=binding->runtime->state;
	state->event_count=0;
	efi_status status=EFI_SUCCESS;
	spinlock_lock(&domain->event_lock);
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->closed||event->type!=EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE||!event->notify)continue;
		if(event->running){
			status=EFI_NOT_READY;
			break;
		}
		if(state->event_count==ARRAY_SIZE(state->events)){
			status=EFI_OUT_OF_RESOURCES;
			break;
		}
		if((event->notify&3)||!runtime_span(state,event->notify,4,false,true)){
			status=EFI_NO_MAPPING;
			break;
		}
		state->events[state->event_count++]=(efi_retained_event){.function=event->notify,.handle=event->handle,.context=event->context};
	}
	spinlock_unlock(&domain->event_lock);
	return status;
}

efi_status efi_execution_retained_arm(efi_retained_binding*binding,kexec_execution_level level,uintn_t*key){
	if(!binding||!key||(level!=KEXEC_LEVEL_EL1&&level!=KEXEC_LEVEL_EL2))return EFI_INVALID_PARAMETER;
	efi_domain*domain=binding->domain;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_status status=EFI_NOT_READY;
	if(binding->phase==EFI_RETAINED_BINDING_ACTIVE||!binding->held)goto done;
	efi_retained_state*state=binding->runtime->state;
	efi_clock_counter source=level==KEXEC_LEVEL_EL2?EFI_CLOCK_PHYSICAL_COUNTER:EFI_CLOCK_VIRTUAL_COUNTER;
	status=efi_retained_refresh(binding->runtime,domain,source);
	if(status!=EFI_SUCCESS)goto done;
	state->fault.magic=0;
	state->fault.count=0;
	state->disabled=0;
	state->reason=EFI_RETAINED_REASON_NONE;
	state->diagnostic=(efi_retained_diagnostic){0};
	efi_retained_fault_sync(binding->runtime);
	status=efi_configuration_refresh_memory_attributes(domain);
	if(status!=EFI_SUCCESS)goto done;
	state->memory_count=0;
	binding->map_overflow=false;
	size_t count=0;
	status=efi_domain_walk_memory_map(domain,capture_runtime,binding,&count,key);
	if(binding->map_overflow)status=EFI_OUT_OF_RESOURCES;
	if(status!=EFI_SUCCESS)goto done;
	status=efi_retained_binding_tables(binding);
	if(status!=EFI_SUCCESS)goto done;
	status=capture_events(binding);
	if(status!=EFI_SUCCESS)goto done;
	mutex_lock_uninterruptible(&domain->lock);
	state->high_monotonic=(uint32_t)(domain->monotonic_count>>32);
	mutex_unlock(&domain->lock);
	state->phase = EFI_RETAINED_EXITING;
	binding->phase=EFI_RETAINED_BINDING_ARMED;
done:
	mutex_unlock(&domain->lifecycle_lock);
	return status;
}

void efi_execution_retained_cancel(efi_retained_binding*binding){
	if(!binding)return;
	mutex_lock_uninterruptible(&binding->domain->lifecycle_lock);
	if(binding->phase==EFI_RETAINED_BINDING_ARMED){
		binding->phase=EFI_RETAINED_BINDING_PREPARED;
		binding->runtime->state->phase=EFI_RETAINED_BOOT_SERVICES;
	}
	mutex_unlock(&binding->domain->lifecycle_lock);
}

bool efi_execution_retained_activate(efi_retained_binding*binding){
	if(!binding||binding->phase!=EFI_RETAINED_BINDING_ARMED||!binding->held)return false;
	efi_retained_state*state=binding->runtime->state;
	if(state->phase!=EFI_RETAINED_EXITING)return false;
	efi_retained_fault_sync(binding->runtime);
	state->stubs=efi_stub_address(binding->domain,EFI_SVC_GET_TIME);
	uintn_t stub_targets=(state->stubs&~(uintn_t)(PAGE_SIZE-1))+PAGE_SIZE;
	uint8_t*target_alias=(uint8_t*)mm_phys_to_virt(stub_targets)+state->stub_runtime_offset;
	uint64_t*targets=(void*)target_alias;
	for(unsigned i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		uint8_t*stub=(uint8_t*)binding->stubs_alias+(size_t)i*state->stub_stride;
		uintn_t stub_address=state->stubs+(uintn_t)i*state->stub_stride;
		uintn_t target_address=stub_targets+state->stub_runtime_offset+(uintn_t)i*sizeof(uint64_t);
		((uint32_t*)stub)[0]=stub_adr(target_address,stub_address); /* adr x16, target */
		((uint32_t*)stub)[1]=UINT32_C(0xf9400210); /* ldr x16, [x16] */
		((uint32_t*)stub)[2]=UINT32_C(0xd61f0200); /* br x16 */
		((uint32_t*)stub)[3]=UINT32_C(0xd503201f); /* nop */
		targets[i]=efi_retained_wrapper(binding->runtime,(efi_retained_method)i);
	}
	efi_system_table*system=binding->system_alias;
	system->boot_services=NULL;
	system->con_stdin_handle=NULL;
	system->con_stdin=NULL;
	system->con_stdout_handle=NULL;
	system->con_stdout=NULL;
	system->con_stderr_handle=NULL;
	system->con_stderr=NULL;
	state->phase=EFI_RETAINED_PHYSICAL;
	system->header.crc32=0;
	system->header.crc32=crc32(system,sizeof(*system));
	binding->runtime_alias->header.crc32=0;
	binding->runtime_alias->header.crc32=crc32(binding->runtime_alias,sizeof(*binding->runtime_alias));
	cache_wb_data(binding->stubs_alias,(size_t)state->stub_stride*EFI_RETAINED_METHOD_COUNT);
	cache_inv_ins(binding->stubs_alias,(size_t)state->stub_stride*EFI_RETAINED_METHOD_COUNT);
	cache_wb_data(target_alias,EFI_RETAINED_METHOD_COUNT*sizeof(uint64_t));
	cache_wb_data(system,sizeof(*system));
	cache_wb_data(binding->runtime_alias,sizeof(*binding->runtime_alias));
	cache_wb_data(state,mm_pinned_size(binding->runtime->data));
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_BLOCK_COUNT;i++)
		cache_wb_data(mm_pinned_data(binding->runtime->variable_blocks[i]),
			EFI_RETAINED_VARIABLE_BLOCK_PAGES*EFI_RETAINED_PAGE_SIZE);
	binding->phase=EFI_RETAINED_BINDING_ACTIVE;
	return true;
}
