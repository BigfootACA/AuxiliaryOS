/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

static bool range_valid(const efi_memory_descriptor*descriptor){
	uint64_t bytes;
	if(!descriptor->pages||descriptor->pages>UINT64_MAX/EFI_RETAINED_PAGE_SIZE)return false;
	bytes=descriptor->pages*EFI_RETAINED_PAGE_SIZE;
	if(descriptor->physical_start.uintn>UINT64_MAX-bytes||descriptor->virtual_start.uintn>UINT64_MAX-bytes)return false;
	return !(descriptor->physical_start.uintn%EFI_RETAINED_PAGE_SIZE)&&!(descriptor->virtual_start.uintn%EFI_RETAINED_PAGE_SIZE);
}

static efi_status map_runtime_descriptor(efi_retained_state*state,const efi_memory_descriptor*descriptor){
	const uint64_t protections=EFI_MEMORY_RO|EFI_MEMORY_XP|EFI_MEMORY_RP;
	uintn_t start=descriptor->physical_start.uintn;
	uintn_t end=start+descriptor->pages*EFI_RETAINED_PAGE_SIZE;
	uintn_t address=start;
	while(address<end){
		size_t i;
		for(i=0;i<state->memory_count;i++)
			if(state->memory[i].physical_start.uintn==address)break;
		if(i==state->memory_count)return EFI_NOT_FOUND;
		const efi_memory_descriptor*old=state->memory+i;
		uintn_t old_end=old->physical_start.uintn+old->pages*EFI_RETAINED_PAGE_SIZE;
		if(
			old_end>end||old->type!=descriptor->type||
			((old->attribute^descriptor->attribute)&~protections)
		)return EFI_NOT_FOUND;
		if(state->proposed[i].virtual_start.uintn)return EFI_INVALID_PARAMETER;
		state->proposed[i].virtual_start.uintn=descriptor->virtual_start.uintn+(address-start);
		state->proposed[i].attribute=old->attribute;
		address=old_end;
	}
	return address==end?EFI_SUCCESS:EFI_NOT_FOUND;
}

static void flush_diagnostic(efi_retained_state*state){
	uint64_t ctr;
	__asm__ __volatile__("mrs %0,ctr_el0":"=r"(ctr));
	uintn_t line=(uintn_t)4<<((ctr>>16)&0xf);
	uintn_t start=(uintn_t)&state->diagnostic&~(line-1);
	uintn_t end=(uintn_t)&state->diagnostic+sizeof(state->diagnostic);
	for(uintn_t address=start;address<end;address+=line)
		__asm__ __volatile__("dc cvac, %0"::"r"(address):"memory");
	__asm__ __volatile__("dsb sy":::"memory");
}

static bool validation_failure(efi_retained_state*state,efi_retained_reason reason,uintn_t code_virtual,uintn_t dispatch_virtual){
	state->reason=reason;
	if(state->diagnostic.attempts!=UINT32_MAX)state->diagnostic.attempts++;
	/* Keep the first failure, except that an offset mismatch carries the
	 * addresses needed to diagnose a generic map failure that latched first. */
	if(state->diagnostic.reason==EFI_RETAINED_REASON_NONE||(
		reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET&&
		state->diagnostic.reason!=EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET
	)){
		state->diagnostic.reason=reason;
		state->diagnostic.code=state->code;
		state->diagnostic.dispatch=state->dispatch_state;
		state->diagnostic.code_virtual=code_virtual;
		state->diagnostic.dispatch_virtual=dispatch_virtual;
	}
	flush_diagnostic(state);
	return false;
}

static bool translate(efi_retained_state*state,uintn_t physical,uintn_t*virtual){
	for(size_t i=0;i<state->memory_count;i++){
		const efi_memory_descriptor*descriptor=state->proposed+i;
		uint64_t start=descriptor->physical_start.uintn,bytes=descriptor->pages*EFI_RETAINED_PAGE_SIZE;
		if(physical<start||physical-start>=bytes)continue;
		*virtual=descriptor->virtual_start.uintn+(physical-start);
		return true;
	}
	return false;
}

static bool span_mapped(efi_retained_state*state,uintn_t address,size_t bytes,bool write,bool execute){
	uintn_t expected;
	if(!bytes||address>UINTN_MAX-(bytes-1))return false;
	if(!translate(state,address,&expected))return false;
	/* Checking endpoints alone accepts holes or a discontinuous descriptor
	 * in the middle of a retained object. Walk every covered interval. */
	while(bytes){
		const efi_memory_descriptor*descriptor=NULL;
		for(size_t i=0;i<state->memory_count;i++){
			const efi_memory_descriptor*candidate=state->proposed+i;
			uintn_t start=candidate->physical_start.uintn;
			if(address>=start&&address-start<candidate->pages*EFI_RETAINED_PAGE_SIZE){
				descriptor=candidate;
				break;
			}
		}
		if(!descriptor||descriptor->attribute&EFI_MEMORY_RP)return false;
		if(write&&(descriptor->attribute&EFI_MEMORY_RO))return false;
		if(execute&&(descriptor->type!=efi_rs_code||descriptor->attribute&EFI_MEMORY_XP))return false;
		uintn_t offset=address-descriptor->physical_start.uintn;
		if(descriptor->virtual_start.uintn+offset!=expected)return false;
		size_t step=MIN(bytes,descriptor->pages*EFI_RETAINED_PAGE_SIZE-offset);
		address+=step;
		expected+=step;
		bytes-=step;
	}
	return true;
}

static bool stub_target_address(const efi_retained_state*state,size_t method,uintn_t*address){
	if(!state->stubs||method>=EFI_RETAINED_METHOD_COUNT)return false;
	if(state->stub_stride<16||state->stub_runtime_offset>EFI_RETAINED_PAGE_SIZE-EFI_RETAINED_METHOD_COUNT*sizeof(uint64_t))return false;
	uintn_t page=(state->stubs&~(uintn_t)(EFI_RETAINED_PAGE_SIZE-1))+EFI_RETAINED_PAGE_SIZE;
	*address=page+state->stub_runtime_offset+method*sizeof(uint64_t);
	return true;
}

efi_status efi_retained_convert(efi_retained_state*state,uintn_t disposition,void**address){
	if(!address||disposition&~EFI_RETAINED_OPTIONAL_POINTER)return EFI_INVALID_PARAMETER;
	if(!*address)return disposition&EFI_RETAINED_OPTIONAL_POINTER?EFI_SUCCESS:EFI_INVALID_PARAMETER;
	if(state->phase!=EFI_RETAINED_CONVERTING)return EFI_NOT_FOUND;
	uintn_t converted;
	if(!translate(state,(uintn_t)*address,&converted))return EFI_NOT_FOUND;
	*address=(void*)converted;
	return EFI_SUCCESS;
}

static efi_status prepare_map(efi_retained_state*state,uintn_t bytes,uintn_t stride,uint32_t version,const void*map){
	if(
		!map||version!=EFI_RETAINED_MEMORY_DESCRIPTOR_VERSION||stride<sizeof(efi_memory_descriptor)||
		stride%sizeof(uint64_t)||bytes%stride||!bytes||(uintn_t)map>UINTN_MAX-bytes||
		state->memory_count>EFI_RETAINED_MAP_LIMIT
	)return EFI_INVALID_PARAMETER;
	if(!state->memory_count)return EFI_NO_MAPPING;
	if(bytes/stride>EFI_RETAINED_MAP_LIMIT)return EFI_OUT_OF_RESOURCES;
	memcpy(state->proposed,state->memory,state->memory_count*sizeof(*state->proposed));
	for(size_t i=0;i<state->memory_count;i++)state->proposed[i].virtual_start.uintn=0;
	for(uintn_t offset=0;offset<bytes;offset+=stride){
		efi_memory_descriptor proposed;
		memcpy(&proposed,(const uint8_t*)map+offset,sizeof(proposed));
		if(!(proposed.attribute&EFI_MEMORY_RUNTIME))continue;
		if(!proposed.virtual_start.uintn||!range_valid(&proposed))return EFI_INVALID_PARAMETER;
		size_t i;
		for(i=0;i<state->memory_count;i++)if(state->memory[i].physical_start.uintn==proposed.physical_start.uintn)break;
		if(i==state->memory_count){
			/* Device windows the OS maps for itself (the console a loader drives,
			 * the interrupt controller) carry RUNTIME so the OS keeps them, but
			 * the retained firmware owns none of them and has nothing to move. */
			if(proposed.type==efi_mmio||proposed.type==efi_mmio_port_space)continue;
			return EFI_NOT_FOUND;
		}
		const efi_memory_descriptor*old=state->memory+i;
		(void)old;
		/* SetVirtualAddressMap supplies addresses, not new firmware access
		 * permissions. Windows omits protection reporting bits; UEFI2.11
		 * section8.4.1 still requires the original cacheability attributes. */
		efi_status status=map_runtime_descriptor(state,&proposed);
		if(status!=EFI_SUCCESS)return status;
	}
	for(size_t i=0;i<state->memory_count;i++){
		const efi_memory_descriptor*a=state->proposed+i;
		if(!a->virtual_start.uintn)return EFI_NO_MAPPING;
		uint64_t end=a->virtual_start.uintn+a->pages*EFI_RETAINED_PAGE_SIZE;
		for(size_t j=0;j<i;j++){
			const efi_memory_descriptor*b=state->proposed+j;
			uint64_t other_end=b->virtual_start.uintn+b->pages*EFI_RETAINED_PAGE_SIZE;
			if(a->virtual_start.uintn<other_end&&b->virtual_start.uintn<end)return EFI_INVALID_PARAMETER;
		}
	}
	return EFI_SUCCESS;
}

static bool validate_pointers(efi_retained_state*state){
	if(
		!span_mapped(state,state->physical,sizeof(*state),true,false)||!span_mapped(state,state->code,state->code_bytes,false,true)||
		!span_mapped(state,state->dispatch,state->dispatch_bytes,true,false)||
		span_mapped(state,state->dispatch,state->dispatch_bytes,false,true)||
		!span_mapped(state,state->runtime,sizeof(efi_runtime_services),true,false)||
		!span_mapped(state,state->system,sizeof(efi_system_table),true,false)||
		!span_mapped(state,state->wrappers,EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE,false,true)||
		!span_mapped(state,state->dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,true,false)||
		state->stub_stride<16||state->stub_runtime_offset>EFI_RETAINED_PAGE_SIZE-EFI_RETAINED_METHOD_COUNT*sizeof(uint64_t)||
		state->event_count>EFI_RETAINED_EVENT_LIMIT||state->fixup_count>EFI_RETAINED_FIXUP_LIMIT
	){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,0,0);
	}
	uintn_t code_virtual,dispatch_virtual,entry_virtual;
	if(
		state->dispatch_state<state->dispatch||state->dispatch_state-state->dispatch>
			state->dispatch_bytes-EFI_RETAINED_DISPATCH_STATE_BYTES
	){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,0,0);
	}
	if(!translate(state,state->code,&code_virtual)||!translate(state,state->dispatch_state,&dispatch_virtual)){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,0,0);
	}
	if(dispatch_virtual!=code_virtual+(state->dispatch_state-state->code)){
		return validation_failure(state,EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET,code_virtual,dispatch_virtual);
	}
	if(!translate(state,*(uintn_t*)(uintn_t)state->dispatch_state,&entry_virtual)){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	if(state->stubs&&!span_mapped(state,state->stubs,(size_t)state->stub_stride*EFI_RETAINED_METHOD_COUNT,false,true)){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	if(state->stubs){
		uintn_t stub_page=state->stubs&~(uintn_t)(EFI_RETAINED_PAGE_SIZE-1);
		uintn_t target_page=stub_page+EFI_RETAINED_PAGE_SIZE;
		uintn_t stub_virtual,target_virtual;
		if(
			!span_mapped(state,target_page,EFI_RETAINED_METHOD_COUNT*sizeof(uint64_t),true,false)||
			span_mapped(state,target_page,EFI_RETAINED_METHOD_COUNT*sizeof(uint64_t),false,true)||
			!translate(state,stub_page,&stub_virtual)||!translate(state,target_page,&target_virtual)||
			target_virtual!=stub_virtual+EFI_RETAINED_PAGE_SIZE
		)return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++){
		uintn_t page=state->variable_pages[i];
		if(
			!span_mapped(state,page,EFI_RETAINED_PAGE_SIZE,true,false)||
			span_mapped(state,page,EFI_RETAINED_PAGE_SIZE,false,true)
		)return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	efi_runtime_services*runtime=(void*)(uintn_t)state->runtime;
	efi_system_table*system=(void*)(uintn_t)state->system;
	if(runtime->header.header_size!=sizeof(*runtime)||system->header.header_size!=sizeof(*system)){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	uintn_t target;
	uintn_t*functions=(void*)((uint8_t*)runtime+sizeof(efi_table_header));
	for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		if(!functions[i])continue;
		if(!translate(state,functions[i],&target)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
	}
	if(state->stubs)for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		uintn_t slot;
		if(!stub_target_address(state,i,&slot)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
		uintn_t target_address=*(const uint64_t*)(uintn_t)slot;
		if(!span_mapped(state,target_address,sizeof(uint32_t),false,true)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
	}
	if(
		(system->firmware_vendor&&!translate(state,(uintn_t)system->firmware_vendor,&target))||
		(system->cfg_table&&!translate(state,(uintn_t)system->cfg_table,&target))||
		!translate(state,(uintn_t)system->runtime_services,&target)
	){
		return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
	}
	for(size_t i=0;i<state->event_count;i++){
		efi_retained_event*event=state->events+i;
		if(!event->function||!translate(state,event->function,&target)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
		if(event->context&&!translate(state,event->context,&target)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
	}
	for(size_t i=0;i<state->fixup_count;i++){
		efi_retained_fixup*fixup=state->fixups+i;
		if(!span_mapped(state,fixup->address,sizeof(uintn_t),true,false)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
		if(fixup->original&&!translate(state,fixup->original,&target)){
			return validation_failure(state,EFI_RETAINED_REASON_MAP_INVALID,code_virtual,dispatch_virtual);
		}
	}
	state->reason=EFI_RETAINED_REASON_NONE;
	return true;
}

static void update_crc(efi_table_header*header){
	uint32_t checksum=UINT32_MAX;
	header->crc32=0;
	const uint8_t*bytes=(const void*)header;
	for(size_t i=0;i<header->header_size;i++){
		checksum^=bytes[i];
		for(unsigned bit=0;bit<8;bit++)checksum=(checksum>>1)^((checksum&1)?UINT32_C(0xedb88320):0);
	}
	header->crc32=~checksum;
}

static void convert_tables(efi_retained_state*state){
	efi_runtime_services*runtime=(void*)(uintn_t)state->runtime;
	efi_system_table*system=(void*)(uintn_t)state->system;
	uintn_t converted=0;
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++)
		if(translate(state,state->variable_pages[i],&converted))state->variable_pages[i]=converted;
	/* Convert the RW trampoline targets before publishing the Runtime table. */
	if(state->stubs)for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		uintn_t slot;
		if(!stub_target_address(state,i,&slot))continue;
		uint64_t*value=(void*)(uintn_t)slot;
		if(translate(state,*value,&converted))*value=converted;
	}
	uintn_t*functions=(void*)((uint8_t*)runtime+sizeof(efi_table_header));
	for(size_t i=0;i<EFI_RETAINED_METHOD_COUNT;i++){
		if(functions[i]&&translate(state,functions[i],&converted))functions[i]=converted;
	}
	uintn_t*context=(void*)(uintn_t)state->dispatch_state;
	if(translate(state,*context,&converted))*context=converted;
	if(system->firmware_vendor&&translate(state,(uintn_t)system->firmware_vendor,&converted))system->firmware_vendor=(void*)converted;
	if(system->cfg_table&&translate(state,(uintn_t)system->cfg_table,&converted))system->cfg_table=(void*)converted;
	if(translate(state,(uintn_t)system->runtime_services,&converted))system->runtime_services=(void*)converted;
	update_crc(&runtime->header);
	update_crc(&system->header);
	__asm__ __volatile__("dsb sy":::"memory");
}

efi_status efi_retained_set_virtual_map(efi_retained_state*state,uintn_t bytes,uintn_t stride,uint32_t version,const void*map){
	if(!efi_retained_lock(state))return EFI_NOT_READY;
	state->reason=EFI_RETAINED_REASON_NONE;
	if(state->phase!=EFI_RETAINED_PHYSICAL){
		efi_retained_unlock(state);
		return EFI_UNSUPPORTED;
	}
	efi_status status=prepare_map(state,bytes,stride,version,map);
	if(status==EFI_SUCCESS&&!validate_pointers(state))status=EFI_NO_MAPPING;
	if(status!=EFI_SUCCESS){
		efi_retained_unlock(state);
		return status;
	}
	state->phase=EFI_RETAINED_CONVERTING;
	efi_retained_unlock(state);
	/* Callbacks execute through physical pointers and may call ConvertPointer
	 * or other RS functions. No service lock is held across guest code. */
	for(size_t i=0;i<state->event_count;i++){
		efi_retained_event*event=state->events+i;
		efi_event_notify notify=(void*)event->function;
		notify((efi_event)event->handle,(void*)event->context);
	}
	if(!efi_retained_lock(state))return EFI_NOT_READY;
	/* A notification is guest code.  Revalidate its reachable physical
	 * pointers before publishing any converted value, so a bad callback cannot
	 * leave a partly converted table. */
	if(!validate_pointers(state)){
		state->phase=EFI_RETAINED_PHYSICAL;
		efi_retained_unlock(state);
		return EFI_NO_MAPPING;
	}
	for(size_t i=0;i<state->fixup_count;i++){
		efi_retained_fixup*fixup=state->fixups+i;
		uintn_t converted=0;
		if(fixup->original&&translate(state,fixup->original,&converted))*(uintn_t*)fixup->address=converted;
	}
	convert_tables(state);
	state->phase=EFI_RETAINED_VIRTUAL;
	efi_retained_unlock(state);
	return EFI_SUCCESS;
}
