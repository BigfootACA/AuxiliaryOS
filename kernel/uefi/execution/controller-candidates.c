/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

void efi_controller_candidates_clear(efi_controller_operation*operation){
	for(size_t i=0;i<operation->candidate_count;i++)efi_image_unref(operation->candidates[i].record);
	free(operation->candidates);
	operation->candidates=NULL;
	operation->candidate_count=operation->candidate_index=0;
}

efi_status efi_controller_candidate_refresh(efi_domain*domain,efi_binding_candidate*candidate){
	uintn_t interface=0;
	efi_status status=efi_protocol_lookup(domain,candidate->handle,&gEfiDriverBindingProtocolGuid,&interface);
	if(status!=EFI_SUCCESS||!interface)return EFI_INVALID_PARAMETER;
	efi_driver_binding_protocol binding;
	if(mm_copy_from_user(domain->mm,&binding,interface,sizeof(binding)))return EFI_INVALID_PARAMETER;
	if((uintn_t)binding.driver_binding!=candidate->handle||!binding.image)return EFI_INVALID_PARAMETER;
	efi_image_record*record=efi_image_find_get(domain,(uintn_t)binding.image);
	if(!record)return EFI_INVALID_PARAMETER;
	efi_image_unref(candidate->record);
	candidate->record=record;
	candidate->binding=binding;
	candidate->interface=interface;
	return EFI_SUCCESS;
}

static bool before(const efi_binding_candidate*left,const efi_binding_candidate*right){
	if(left->precedence!=right->precedence)return left->precedence<right->precedence;
	if(left->precedence==EFI_DRIVER_FAMILY&&left->family_version!=right->family_version)return left->family_version>right->family_version;
	if(left->priority!=right->priority)return left->priority<right->priority;
	return left->binding.version>right->binding.version;
}

void efi_controller_candidates_sort(efi_controller_operation*operation){
	for(size_t i=1;i<operation->candidate_count;i++){
		efi_binding_candidate candidate=operation->candidates[i];
		size_t position=i;
		while(position&&before(&candidate,&operation->candidates[position-1])){
			operation->candidates[position]=operation->candidates[position-1];
			position--;
		}
		operation->candidates[position]=candidate;
	}
}

efi_status efi_controller_candidates_load(efi_controller_operation*operation){
	size_t capacity=efi_protocol_count(operation->domain,&gEfiDriverBindingProtocolGuid);
	if(!capacity){
		operation->binding_handle_count=0;
		efi_controller_candidates_clear(operation);
		operation->binding_sequence=efi_protocol_sequence_get(operation->domain);
		return EFI_SUCCESS;
	}
	uintn_t*handles=malloc(capacity*sizeof(*handles));
	if(!handles)return EFI_OUT_OF_RESOURCES;
	size_t count=efi_protocol_handles(operation->domain,&gEfiDriverBindingProtocolGuid,handles,capacity);
	efi_binding_candidate*candidates=count?zalloc(count*sizeof(*candidates)):NULL;
	if(count&&!candidates){
		free(handles);
		return EFI_OUT_OF_RESOURCES;
	}
	operation->binding_handle_count=count;
	size_t used=0;
	for(size_t i=0;i<count;i++){
		efi_binding_candidate candidate={.handle=handles[i],.precedence=EFI_DRIVER_BINDING,.priority=0};
		if(efi_controller_candidate_refresh(operation->domain,&candidate)!=EFI_SUCCESS)continue;
		for(size_t j=0;j<operation->candidate_count;j++){
			efi_binding_candidate*old=&operation->candidates[j];
			if(old->handle==candidate.handle&&old->record==candidate.record)candidate.consumed=old->consumed;
		}
		if(operation->jobs[operation->job_index].root)for(size_t j=0;j<operation->context_count;j++){
			if(operation->context_handles[j]!=candidate.handle&&operation->context_handles[j]!=(uintn_t)candidate.binding.image)continue;
			candidate.priority=j;
			candidate.precedence=EFI_DRIVER_CONTEXT;
			break;
		}
		size_t position=used;
		while(position&&before(&candidate,&candidates[position-1])){
			candidates[position]=candidates[position-1];
			position--;
		}
		candidates[position]=candidate;
		used++;
	}
	free(handles);
	efi_controller_candidates_clear(operation);
	operation->candidates=candidates;
	operation->candidate_count=used;
	operation->binding_sequence=efi_protocol_sequence_get(operation->domain);
	return EFI_SUCCESS;
}

bool efi_controller_candidates_added(efi_controller_operation*operation){
	return efi_protocol_sequence_get(operation->domain)!=operation->binding_sequence;
}
