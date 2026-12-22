/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-binding-private.h"
#include"../domain/memory-arena.h"
#include<kernel/core/reset-handoff.h>
#include<kernel/core/cmdline.h>

static const char retained_key;

static void configure_fault(efi_retained_state*state){
	char value[8];
	state->fault.reset=state->reset;
	state->fault.cold_reset=state->cold_reset;
	state->fault.park=cmdline_get_value(value,sizeof(value),"efi_runtime_fault_park")&&
		!strcmp(value,"1");
}

static void release_binding(efi_domain_attachment*attachment){
	efi_retained_binding*binding=container_of(attachment,efi_retained_binding,attachment);
	for(size_t i=ARRAY_SIZE(binding->regions);i;i--)if(binding->regions[i-1])
		(void)efi_domain_release_region(binding->domain,binding->regions[i-1]);
	if(binding->stubs_prepared&&binding->domain->state==EFI_DOMAIN_LIVE)
		(void)efi_domain_protect_owned(binding->domain,binding->domain->stubs,1,efi_rs_code,binding->original_stub_prot);
	efi_retained_destroy(binding->runtime);
	free(binding);
}

static efi_status retained_prepare_locked(efi_domain*domain,bool*created){
	if(created)*created=false;
	efi_status status=EFI_SUCCESS;
	if(efi_domain_attachment_find(domain,&retained_key))goto done;
	mutex_lock_uninterruptible(&domain->lock);
	bool live=domain->state==EFI_DOMAIN_LIVE&&domain->tables&&domain->stubs;
	mutex_unlock(&domain->lock);
	if(!live){
		status=EFI_ABORTED;
		goto done;
	}
	efi_retained_binding*binding=zalloc(sizeof(*binding));
	if(!binding){
		status=EFI_OUT_OF_RESOURCES;
		log_warn("EFI Runtime retained preparation could not allocate binding: status %#llx",(unsigned long long)status);
		goto done;
	}
	binding->domain=domain;
	binding->attachment.key=&retained_key;
	binding->attachment.release=release_binding;
	if(!(binding->runtime=efi_retained_create())){
		status=EFI_OUT_OF_RESOURCES;
		log_warn("EFI Runtime retained preparation could not allocate service image: status %#llx",(unsigned long long)status);
		goto fail;
	}
	reset_handoff_state reset;
	if(!reset_handoff_capture(&reset)){
		efi_retained_state*state=binding->runtime->state;
		if(reset.conduit==RESET_HANDOFF_SMC)state->reset=EFI_RETAINED_RESET_SMC;
		else if(reset.conduit==RESET_HANDOFF_HVC)state->reset=EFI_RETAINED_RESET_HVC;
		state->cold_reset=reset.cold;
		state->warm_reset=reset.warm;
		state->power_off=reset.power_off;
		state->warm_argument=reset.warm_argument;
	}
	if(domain->handoff==EFI_HANDOFF_VM){
		efi_retained_state*state=binding->runtime->state;
		state->reset=EFI_RETAINED_RESET_HVC;
		state->cold_reset=state->warm_reset=UINT32_C(0x84000009);
		state->power_off=UINT32_C(0x84000008);
		state->warm_argument=0;
	}
	configure_fault(binding->runtime->state);
	efi_retained_fault_sync(binding->runtime);
#if defined(CONFIG_SELFTEST)
	mm_pinned_region*memory[]={
		binding->runtime->code,binding->runtime->dispatch,binding->runtime->thunks,binding->runtime->data
	};
	const efi_memory_type types[]={efi_rs_code,efi_rs_code,efi_rs_code,efi_rs_data};
	/* Wrapper instructions and vectors are RX; SetVirtualMap updates the
	 * wrapper's context in the adjacent RW dispatch table. */
	const uint32_t protections[]={VM_READ|VM_EXEC,VM_READ|VM_WRITE,VM_READ|VM_EXEC,VM_READ|VM_WRITE};
#else
	mm_pinned_region*memory[]={binding->runtime->code,binding->runtime->dispatch,binding->runtime->data};
	const efi_memory_type types[]={efi_rs_code,efi_rs_code,efi_rs_data};
	const uint32_t protections[]={VM_READ|VM_EXEC,VM_READ|VM_WRITE,VM_READ|VM_WRITE};
#endif
	for(size_t i=0;i<ARRAY_SIZE(memory);i++){
		status=efi_domain_adopt_region(domain,memory[i],types[i],protections[i],&binding->regions[i]);
		if(status!=EFI_SUCCESS){
			log_warn("EFI Runtime retained preparation could not adopt region %zu: status %#llx",i,(unsigned long long)status);
			goto fail;
		}
	}
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_BLOCK_COUNT;i++){
		status=efi_domain_adopt_region(
			domain,binding->runtime->variable_blocks[i],efi_rs_data,VM_READ|VM_WRITE,
			&binding->regions[4+i]
		);
		if(status!=EFI_SUCCESS){
			log_warn("EFI Runtime retained preparation could not adopt variable block %zu: status %#llx",
				i,(unsigned long long)status);
			goto fail;
		}
	}
	mutex_lock_uninterruptible(&domain->lock);
	efi_arena_view view;
	bool owned=efi_arena_find_locked(domain,domain->stubs,&view);
	if(owned){
		size_t page=(domain->stubs-mm_pinned_phys(view.memory))/PAGE_SIZE;
		efi_page_record*record=efi_arena_record(&view,page);
		owned=record->source==EFI_ALLOCATION_OWNED;
		if(owned)binding->original_stub_prot=record->prot;
	}
	mutex_unlock(&domain->lock);
	if(!owned){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	status=efi_domain_protect_owned(domain,domain->stubs,1,efi_rs_code,VM_READ|VM_EXEC);
	if(status!=EFI_SUCCESS){
		log_warn("EFI Runtime retained preparation could not protect stubs: status %#llx",(unsigned long long)status);
		goto fail;
	}
	binding->stubs_prepared=true;
	status=efi_configuration_refresh_memory_attributes(domain);
	if(status!=EFI_SUCCESS){
		log_warn("EFI Runtime retained preparation MAT refresh failed: status %#llx",(unsigned long long)status);
		goto fail;
	}
	status=efi_domain_attachment_install(domain,&binding->attachment);
	if(status!=EFI_SUCCESS){
		log_warn("EFI Runtime retained preparation could not publish binding: status %#llx",(unsigned long long)status);
		goto fail;
	}
	if(created)*created=true;
	goto done;
fail:
	release_binding(&binding->attachment);
done:
	return status;
}

efi_status efi_execution_retained_prepare(efi_domain*domain){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_status status=retained_prepare_locked(domain,NULL);
	mutex_unlock(&domain->lifecycle_lock);
	return status;
}

efi_status efi_execution_retained_prepare_for_exit(efi_domain*domain){
	if(!domain)return EFI_INVALID_PARAMETER;
	bool created=false;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_status status=retained_prepare_locked(domain,&created);
	mutex_unlock(&domain->lifecycle_lock);
	if(status==EFI_SUCCESS){
		mutex_lock_uninterruptible(&domain->lock);
		domain->retained_prepare_failed=false;
		domain->retained_prepare_status=EFI_SUCCESS;
		mutex_unlock(&domain->lock);
	}
	return status==EFI_SUCCESS&&created?EFI_INVALID_PARAMETER:status;
}

uintn_t efi_execution_retained_vectors(const efi_retained_binding*binding){
	return binding?efi_retained_vectors(binding->runtime):0;
}

efi_status efi_execution_retained_hold(efi_domain*domain,kexec_plan*plan,efi_retained_binding**out){
	if(!domain||!plan||!out)return EFI_INVALID_PARAMETER;
	*out=NULL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,&retained_key);
	efi_status status=EFI_NOT_READY;
	if(!attachment)goto done;
	efi_retained_binding*binding=container_of(attachment,efi_retained_binding,attachment);
	if(binding->phase!=EFI_RETAINED_BINDING_PREPARED||binding->held)goto done;
	mutex_lock_uninterruptible(&domain->lock);
	for(list*l=list_first(domain->regions);l;l=list_next(l)){
		container_val(region,l,efi_memory_region,node);
		if(region->type!=efi_rs_code&&region->type!=efi_rs_data)continue;
		uint32_t permissions=KEXEC_MEMORY_READ;
		if(region->prot&VM_WRITE)permissions|=KEXEC_MEMORY_WRITE;
		if(region->prot&VM_EXEC)permissions|=KEXEC_MEMORY_EXECUTE;
		int error=kexec_plan_preserve(plan,region->memory,0,mm_pinned_size(region->memory),permissions);
		if(error){
			status=error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_INVALID_PARAMETER;
			break;
		}
	}
	if(status==EFI_NOT_READY){
		int error=kexec_plan_preserve(plan,domain->memory,0,mm_pinned_size(domain->memory),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
		if(error==ENOMEM)status=EFI_OUT_OF_RESOURCES;
		else status=error?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	for(list*l=list_first(domain->arenas);status==EFI_SUCCESS&&l;l=list_next(l)){
		container_val(arena,l,efi_memory_arena,node);
		int error=kexec_plan_preserve(plan,arena->memory,0,mm_pinned_size(arena->memory),KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
		if(error)status=error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_INVALID_PARAMETER;
	}
	if(status==EFI_SUCCESS)binding->arena_generation=domain->arena_generation;
	mutex_unlock(&domain->lock);
	if(status!=EFI_SUCCESS)goto done;
	status=efi_domain_attachment_pin(domain,attachment);
	if(status!=EFI_SUCCESS)goto done;
	binding->held=true;
	*out=binding;
	status=EFI_SUCCESS;
done:
	mutex_unlock(&domain->lifecycle_lock);
	return status;
}

void efi_execution_retained_release(efi_retained_binding*binding){
	if(!binding)return;
	efi_domain*domain=binding->domain;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	bool release=binding->held&&(binding->phase!=EFI_RETAINED_BINDING_ACTIVE||domain->handoff==EFI_HANDOFF_VM);
	if(release){
		binding->phase=EFI_RETAINED_BINDING_PREPARED;
		binding->runtime->state->phase=EFI_RETAINED_BOOT_SERVICES;
		binding->held=false;
	}
	mutex_unlock(&domain->lifecycle_lock);
	if(release)efi_domain_attachment_unpin(domain,&binding->attachment);
}

efi_status efi_execution_retained_hold_vm(efi_domain*domain,efi_retained_binding**out){
	if(!domain||!out||domain->handoff!=EFI_HANDOFF_VM)return EFI_INVALID_PARAMETER;
	*out=NULL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,&retained_key);
	efi_status status=EFI_NOT_READY;
	if(attachment){
		efi_retained_binding*binding=container_of(attachment,efi_retained_binding,attachment);
		if(binding->phase==EFI_RETAINED_BINDING_PREPARED&&!binding->held){
			status=efi_domain_attachment_pin(domain,attachment);
			if(status==EFI_SUCCESS){
				binding->held=true;
				binding->arena_generation=domain->arena_generation;
				*out=binding;
			}
		}
	}
	mutex_unlock(&domain->lifecycle_lock);
	return status;
}
