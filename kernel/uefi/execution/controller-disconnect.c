/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

efi_status efi_controller_disconnect_jobs(efi_controller_operation*operation,uintn_t controller,uintn_t driver,uintn_t child){
	operation->jobs[0]=(efi_controller_job){.controller=controller,.driver=driver,.child=child,.root=true};
	operation->job_count=1;
	for(size_t i=0;i<operation->job_count;i++){
		efi_controller_job*job=&operation->jobs[i];
		size_t count=0;
		efi_status status=efi_protocol_controller_handles(
			operation->domain,job->controller,job->driver,EFI_CONTROLLER_CHILDREN,
			operation->children,ARRAY_SIZE(operation->children),&count
		);
		if(status!=EFI_SUCCESS)return status;
		for(size_t j=0;j<count;j++){
			uintn_t current=operation->children[j];
			if(job->child&&job->child!=current)continue;
			bool seen=false;
			for(size_t k=0;k<operation->job_count;k++)if(operation->jobs[k].controller==current)seen=true;
			if(seen)continue;
			if(operation->job_count>=ARRAY_SIZE(operation->jobs))return EFI_OUT_OF_RESOURCES;
			operation->jobs[operation->job_count++]=(efi_controller_job){.controller=current};
		}
	}
	operation->job_index=operation->job_count;
	return EFI_SUCCESS;
}

static void stop_error(efi_controller_operation*operation,efi_status status){
	if(operation->status!=EFI_SUCCESS)return;
	operation->status=status==EFI_OUT_OF_RESOURCES?status:EFI_DEVICE_ERROR;
}

static efi_status driver_children(efi_controller_operation*operation){
	efi_controller_job*job=&operation->jobs[operation->job_index-1];
	return efi_protocol_controller_handles(
		operation->domain,job->controller,operation->drivers[operation->driver_index],EFI_CONTROLLER_CHILDREN,
		operation->children,ARRAY_SIZE(operation->children),&operation->child_count
	);
}

bool efi_controller_child_buffer_fits(size_t count){
	return count<=UINTN_MAX/sizeof(uintn_t)&&
		count*sizeof(uintn_t)<=PAGE_SIZE-EFI_CONTROLLER_CHILD_BUFFER_OFFSET;
}

static efi_status stop_call(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool children
){
	efi_binding_candidate*candidate=operation->candidates;
	efi_status status=efi_controller_candidate_refresh(image->domain,candidate);
	if(status!=EFI_SUCCESS)return status;
	efi_controller_job*job=&operation->jobs[operation->job_index-1];
	uintn_t count=children?operation->child_count:0;
	uintn_t buffer=count?operation->parameters+EFI_CONTROLLER_CHILD_BUFFER_OFFSET:0;
	if(count){
		size_t bytes;
		if(!efi_controller_child_buffer_fits(count))return EFI_OUT_OF_RESOURCES;
		bytes=count*sizeof(uintn_t);
		memcpy((void*)mm_phys_to_virt(buffer),operation->children,bytes);
	}
	uintn_t args[]={candidate->interface,job->controller,count,buffer};
	return efi_guest_upcall_begin(
		image,owner,context,candidate->record,(uintn_t)candidate->binding.stop,args,&efi_controller_call_ops,operation
	);
}

static bool still_managed(efi_controller_operation*operation){
	efi_controller_job*job=&operation->jobs[operation->job_index-1];
	size_t count=0;
	efi_status status=efi_protocol_controller_handles(
		operation->domain,job->controller,operation->drivers[operation->driver_index],EFI_CONTROLLER_DRIVERS,
		operation->children,ARRAY_SIZE(operation->children),&count
	);
	return status==EFI_SUCCESS&&count!=0;
}

bool efi_controller_disconnect_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation){
	while(operation->job_index){
		if(operation->status!=EFI_SUCCESS){
			/* A failed descendant must retain its parent's protocols and graph edges. */
			operation->done=true;
			return false;
		}
		efi_controller_job*job=&operation->jobs[operation->job_index-1];
		if(!operation->initialized){
			efi_status claimed=efi_controller_claim_job(operation,job->controller);
			if(claimed!=EFI_SUCCESS){
				stop_error(operation,claimed);
				operation->job_index--;
				continue;
			}
			if(!efi_protocol_handle_valid(image->domain,job->controller)){
				operation->job_index--;
				continue;
			}
			efi_status status=efi_protocol_controller_handles(
				image->domain,job->controller,job->driver,EFI_CONTROLLER_DRIVERS,
				operation->drivers,ARRAY_SIZE(operation->drivers),&operation->driver_count
			);
			if(status!=EFI_SUCCESS){
				stop_error(operation,status);
				operation->job_index--;
				continue;
			}
			operation->driver_index=0;
			operation->initialized=true;
		}
		if(operation->phase==EFI_CONTROLLER_CHILD_STOP_RETURN){
			if(operation->last&MAX_BIT){
				stop_error(operation,operation->last);
				operation->driver_index++;
			}else{
				efi_status status=driver_children(operation);
				bool remaining=status==EFI_SUCCESS&&operation->child_count!=0;
				if(remaining&&!job->child)stop_error(operation,EFI_DEVICE_ERROR);
				if(remaining||status!=EFI_SUCCESS){
					operation->driver_index++;
				}else{
					operation->phase=EFI_CONTROLLER_STOP_RETURN;
					operation->last=stop_call(image,owner,context,operation,false);
					if(operation->last==EFI_SUCCESS)return true;
				}
			}
			if(operation->phase==EFI_CONTROLLER_CHILD_STOP_RETURN)operation->phase=EFI_CONTROLLER_SELECT;
		}
		if(operation->phase==EFI_CONTROLLER_STOP_RETURN){
			if((operation->last&MAX_BIT)||still_managed(operation))stop_error(operation,operation->last);
			operation->driver_index++;
			operation->phase=EFI_CONTROLLER_SELECT;
		}
		while(operation->driver_index<operation->driver_count){
			if(operation->status!=EFI_SUCCESS){
				operation->done=true;
				return false;
			}
			efi_controller_candidates_clear(operation);
			if(!(operation->candidates=zalloc(sizeof(*operation->candidates)))){
				operation->status=EFI_OUT_OF_RESOURCES;
				operation->done=true;
				return false;
			}
			operation->candidate_count=1;
			operation->candidates->handle=operation->drivers[operation->driver_index];
			efi_status status=driver_children(operation);
			if(status!=EFI_SUCCESS){
				stop_error(operation,status);
				operation->driver_index++;
				continue;
			}
			if(job->child){
				bool found=false;
				for(size_t i=0;i<operation->child_count;i++)if(operation->children[i]==job->child)found=true;
				if(!found){
					operation->driver_index++;
					continue;
				}
				operation->children[0]=job->child;
				operation->child_count=1;
			}
			bool children=operation->child_count!=0;
			operation->phase=children?EFI_CONTROLLER_CHILD_STOP_RETURN:EFI_CONTROLLER_STOP_RETURN;
			operation->last=stop_call(image,owner,context,operation,children);
			if(operation->last==EFI_SUCCESS)return true;
			stop_error(operation,operation->last);
			operation->driver_index++;
			operation->phase=EFI_CONTROLLER_SELECT;
		}
		efi_controller_candidates_clear(operation);
		operation->initialized=false;
		operation->job_index--;
	}
	operation->done=true;
	return false;
}
