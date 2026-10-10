/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"

static void payload_free(efi_display_state*state,efi_display_edid_payload*payload){
	if(!payload)return;
	(void)efi_domain_free_owned(state->domain,payload->address,payload->pages);
	free(payload);
}

static efi_status payload_copy(efi_display_state*state,const uint8_t*bytes,size_t size,efi_display_edid_payload**out){
	*out=NULL;
	if(!size)return EFI_SUCCESS;
	efi_display_edid_payload*payload=zalloc(sizeof(*payload));
	if(!payload)return EFI_OUT_OF_RESOURCES;
	payload->pages=(size+PAGE_SIZE-1)/PAGE_SIZE;
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,payload->pages,VM_READ,&payload->address);
	if(status!=EFI_SUCCESS){
		free(payload);
		return status;
	}
	memcpy((void*)mm_phys_to_virt(payload->address),bytes,size);
	*out=payload;
	return EFI_SUCCESS;
}

static efi_status publish_override(efi_display_state*state){
	if(state->override_backing)return EFI_SUCCESS;
	uintn_t address=0;
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&address);
	if(status!=EFI_SUCCESS)return status;
	efi_edid_override_protocol*protocol=(void*)mm_phys_to_virt(address);
	protocol->get_edid=(void*)(state->stubs+EFI_DISPLAY_GET_EDID*EFI_PROVIDER_STUB_SIZE);
	uintn_t handle=address;
	status=efi_protocol_install(state->domain,&handle,&gEfiEdidOverrideProtocolGuid,address,false);
	if(status!=EFI_SUCCESS)(void)efi_domain_free_owned(state->domain,address,1);
	else{
		state->override_backing=address;
		state->override_handle=handle;
	}
	return status;
}

efi_status efi_display_edid_refresh(efi_display_state*state,efi_display_device*device){
	display_edid_snapshot snapshot;
	if(display_endpoint_edid_get(device->endpoint,&snapshot))return EFI_DEVICE_ERROR;
	if(device->guest_override_valid){
		bool replace=device->guest_edid_size&&
			(!(device->guest_edid_policy&EFI_EDID_OVERRIDE_DONT_OVERRIDE)||!snapshot.discovered_size);
		snapshot.active=replace?device->guest_edid:snapshot.discovered;
		snapshot.active_size=replace?device->guest_edid_size:snapshot.discovered_size;
	}
	efi_status status=EFI_SUCCESS;
	efi_display_edid_payload*discovered=NULL,*replacement=NULL;
	if(device->edid_initialized&&device->edid_generation==snapshot.generation&&!device->edid_dirty)goto done;
	if(snapshot.override_present&&(status=publish_override(state))!=EFI_SUCCESS)goto done;
	status=payload_copy(state,snapshot.discovered,snapshot.discovered_size,&discovered);
	if(status!=EFI_SUCCESS)goto done;
	status=payload_copy(state,snapshot.active==device->guest_edid?device->guest_edid:snapshot.replacement,
		snapshot.active==device->guest_edid?device->guest_edid_size:snapshot.replacement_size,&replacement);
	if(status!=EFI_SUCCESS)goto done;
	efi_display_backing*backing=(void*)mm_phys_to_virt(device->backing);
	efi_edid_discovered_protocol previous_discovered=backing->discovered;
	efi_edid_active_protocol previous_active=backing->active;
	backing->discovered=(efi_edid_discovered_protocol){snapshot.discovered_size,discovered?(void*)discovered->address:NULL};
	uintn_t active=0;
	if(snapshot.active_size){
		if(snapshot.active==snapshot.replacement||snapshot.active==device->guest_edid)active=replacement->address;
		else active=discovered->address;
	}
	backing->active=(efi_edid_active_protocol){snapshot.active_size,(void*)active};
	if(!device->edid_published){
		efi_protocol_binding pairs[]={
			{gEfiEdidDiscoveredProtocolGuid,device->backing+offsetof(efi_display_backing,discovered)},
			{gEfiEdidActiveProtocolGuid,device->backing+offsetof(efi_display_backing,active)},
		};
		status=efi_protocol_install_many(state->domain,&device->handle,pairs,ARRAY_SIZE(pairs),false,false,NULL,NULL);
		if(status!=EFI_SUCCESS){
			backing->discovered=previous_discovered;
			backing->active=previous_active;
			goto done;
		}
		device->edid_published=true;
	}
	/* Published byte pointers remain mapped even after metadata is replaced or hardware is removed. */
	if(discovered)list_obj_add(&device->edid_payloads,&discovered->node);
	if(replacement)list_obj_add(&device->edid_payloads,&replacement->node);
	discovered=replacement=NULL;
	device->edid_generation=snapshot.generation;
	device->edid_initialized=true;
	device->edid_dirty=false;
done:
	payload_free(state,discovered);
	payload_free(state,replacement);
	display_edid_snapshot_put(&snapshot);
	return status;
}

efi_status efi_display_edid_override(efi_display_state*state,const uint64_t*args){
	if(!state->override_backing||args[0]!=state->override_backing)return EFI_INVALID_PARAMETER;
	efi_domain*domain=state->domain;
	uintn_t child=0;
	if(!efi_provider_user_range(domain->mm,args[1],sizeof(child),VM_READ)||
		mm_copy_from_user(domain->mm,&child,args[1],sizeof(child)))return EFI_INVALID_PARAMETER;
	if(!efi_service_protocol_output(domain->mm,args[2],sizeof(uint32_t))||
		!efi_service_protocol_output(domain->mm,args[3],sizeof(uintn_t))||
		!efi_service_protocol_output(domain->mm,args[4],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	efi_status status=EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(device->handle!=child||!device->present)continue;
		display_record record;
		if(display_endpoint_record_get(device->endpoint,&record)||!record.connected)break;
		display_edid_snapshot snapshot;
		if(display_endpoint_edid_get(device->endpoint,&snapshot)){
			status=EFI_DEVICE_ERROR;
			break;
		}
		if(snapshot.override_present){
			uint32_t attributes=0;
			if(snapshot.policy&DISPLAY_EDID_POLICY_DONT_OVERRIDE)attributes|=EFI_EDID_OVERRIDE_DONT_OVERRIDE;
			if(snapshot.policy&DISPLAY_EDID_POLICY_HOT_PLUG)attributes|=EFI_EDID_OVERRIDE_ENABLE_HOT_PLUG;
			uintn_t address=0,size=snapshot.replacement_size;
			status=EFI_SUCCESS;
			if(size)status=efi_domain_allocate_pool(domain,efi_bs_data,size,&address);
			if(status==EFI_SUCCESS){
				if(size)memcpy((void*)mm_phys_to_virt(address),snapshot.replacement,size);
				if(mm_copy_to_user(domain->mm,args[2],&attributes,sizeof(attributes))||
					mm_copy_to_user(domain->mm,args[3],&size,sizeof(size))||mm_copy_to_user(domain->mm,args[4],&address,sizeof(address))){
					if(address)(void)efi_domain_free_pool(domain,address);
					status=EFI_INVALID_PARAMETER;
				}
			}
		}
		display_edid_snapshot_put(&snapshot);
		break;
	}
	mutex_unlock(&state->devices_lock);
	return status;
}

void efi_display_edid_device_destroy(efi_display_state*state,efi_display_device*device){
	efi_display_override_cancel(state,device);
	free(device->guest_edid);
	while(device->edid_payloads){
		container_val(payload,list_first(device->edid_payloads),efi_display_edid_payload,node);
		list_obj_strip(&device->edid_payloads,&payload->node);
		payload_free(state,payload);
	}
}

void efi_display_edid_destroy(efi_display_state*state){
	if(state->override_handle)efi_protocol_remove_handle(state->domain,state->override_handle);
	if(state->override_backing)(void)efi_domain_free_owned(state->domain,state->override_backing,1);
}
