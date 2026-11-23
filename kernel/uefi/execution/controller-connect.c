/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

static efi_status append_children(efi_controller_operation*operation){
	efi_controller_job*job=&operation->jobs[operation->job_index];
	size_t count=0;
	efi_status status=efi_protocol_controller_handles(
		operation->domain,job->controller,0,EFI_CONTROLLER_CHILDREN,
		operation->children,ARRAY_SIZE(operation->children),&count
	);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=0;i<count;i++){
		bool seen=false;
		for(size_t j=0;j<operation->job_count;j++)if(operation->jobs[j].controller==operation->children[i])seen=true;
		if(seen)continue;
		if(operation->job_count>=ARRAY_SIZE(operation->jobs))return EFI_OUT_OF_RESOURCES;
		operation->jobs[operation->job_count++]=(efi_controller_job){.controller=operation->children[i]};
	}
	return EFI_SUCCESS;
}

efi_status efi_controller_job_identity_check(efi_controller_operation*operation){
	if(!operation||operation->job_index>=operation->job_count)return EFI_INVALID_PARAMETER;
	efi_controller_job*job=&operation->jobs[operation->job_index];
	efi_protocol_view current;
	efi_status status=efi_protocol_view_get(
		operation->domain,job->controller,&job->controller_guid,&current
	);
	return status==EFI_SUCCESS&&current.handle==job->controller_identity.handle&&
		current.interface==job->controller_identity.interface&&
		current.sequence==job->controller_identity.sequence?EFI_SUCCESS:EFI_ABORTED;
}

static efi_status call_driver(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,
	efi_binding_candidate*candidate,bool start
){
	efi_status status=efi_controller_candidate_refresh(image->domain,candidate);
	if(status!=EFI_SUCCESS)return status;
	efi_controller_job*job=&operation->jobs[operation->job_index];
	uintn_t args[]={candidate->interface,job->controller,job->root?operation->remaining:0,0};
	uintn_t function=start?(uintn_t)candidate->binding.start:(uintn_t)candidate->binding.supported;
	return efi_guest_upcall_begin(image,owner,context,candidate->record,function,args,&efi_controller_call_ops,operation);
}

bool efi_controller_connect_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation){
	for(;;){
		if(operation->job_index>=operation->job_count){
			operation->status=operation->root_started||operation->end_path?EFI_SUCCESS:EFI_NOT_FOUND;
			operation->done=true;
			return false;
		}
		efi_controller_job*job=&operation->jobs[operation->job_index];
		if(!operation->initialized){
			operation->status=efi_controller_claim_job(operation,job->controller);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			if(!efi_protocol_handle_valid(image->domain,job->controller)){
				operation->job_index++;
				continue;
			}
			if(efi_protocol_handle_identity_get(
				image->domain,job->controller,&job->controller_guid,
				&job->controller_identity
			)!=EFI_SUCCESS){
				operation->job_index++;
				continue;
			}
			operation->status=efi_controller_candidates_load(operation);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			operation->initialized=true;
			operation->binding_restarts=0;
			operation->node_started=false;
			operation->override_phase=EFI_OVERRIDE_BEGIN;
		}
		if(operation->override_phase!=EFI_OVERRIDE_DONE){
			bool pending=false;
			operation->status=efi_controller_override_advance(image,owner,context,operation,&pending);
			if(pending)return true;
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			if(efi_controller_candidates_added(operation)){
				if(++operation->binding_restarts>64){operation->status=EFI_ABORTED;operation->done=true;return false;}
				operation->status=efi_controller_candidates_load(operation);
				if(operation->status!=EFI_SUCCESS){
					operation->done=true;
					return false;
				}
				operation->override_phase=EFI_OVERRIDE_BEGIN;
				continue;
			}
		}
		if(operation->phase==EFI_CONTROLLER_SUPPORTED_RETURN){
			operation->status=efi_controller_job_identity_check(operation);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			efi_binding_candidate*candidate=&operation->candidates[operation->candidate_index];
			if(!(operation->last&MAX_BIT)){
				candidate->consumed=true;
				operation->phase=EFI_CONTROLLER_START_RETURN;
				operation->last=call_driver(image,owner,context,operation,candidate,true);
				if(operation->last==EFI_SUCCESS)return true;
				if(operation->last==EFI_OUT_OF_RESOURCES){
					operation->status=operation->last;
					operation->done=true;
					return false;
				}
			}else{
				operation->candidate_index++;
				operation->phase=EFI_CONTROLLER_SELECT;
			}
		}
		if(operation->phase==EFI_CONTROLLER_START_RETURN){
			operation->status=efi_controller_job_identity_check(operation);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			if(!(operation->last&MAX_BIT))operation->node_started=true;
			operation->candidate_index=0;
			operation->phase=EFI_CONTROLLER_SELECT;
		}
		if(operation->phase==EFI_CONTROLLER_SELECT&&efi_controller_candidates_added(operation)){
			if(++operation->binding_restarts>64){operation->status=EFI_ABORTED;operation->done=true;return false;}
			operation->status=efi_controller_candidates_load(operation);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			operation->override_phase=EFI_OVERRIDE_BEGIN;
			continue;
		}
		while(operation->candidate_index<operation->candidate_count){
			operation->status=efi_controller_job_identity_check(operation);
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			efi_binding_candidate*candidate=&operation->candidates[operation->candidate_index];
			if(candidate->consumed){
				operation->candidate_index++;
				continue;
			}
			operation->phase=EFI_CONTROLLER_SUPPORTED_RETURN;
			operation->last=call_driver(image,owner,context,operation,candidate,false);
			if(operation->last==EFI_SUCCESS)return true;
			if(operation->last==EFI_OUT_OF_RESOURCES){
				operation->status=operation->last;
				operation->done=true;
				return false;
			}
			operation->phase=EFI_CONTROLLER_SELECT;
			operation->candidate_index++;
		}
		if(job->root)operation->root_started=operation->node_started;
		if(operation->recursive){
			efi_status status=append_children(operation);
			if(status!=EFI_SUCCESS){
				operation->status=status;
				operation->done=true;
				return false;
			}
		}
		operation->job_index++;
		operation->initialized=false;
		efi_controller_candidates_clear(operation);
	}
}
