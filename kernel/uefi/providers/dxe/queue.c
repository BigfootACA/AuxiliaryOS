/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-private.h"

extern const efi_guid gEfiSecurityArchProtocolGuid,gEfiCpuArchProtocolGuid,gEfiMetronomeArchProtocolGuid,gEfiTimerArchProtocolGuid;
extern const efi_guid gEfiBdsArchProtocolGuid,gEfiWatchdogTimerArchProtocolGuid,gEfiRuntimeArchProtocolGuid,gEfiVariableArchProtocolGuid;
extern const efi_guid gEfiVariableWriteArchProtocolGuid,gEfiCapsuleArchProtocolGuid,gEfiMonotonicCounterArchProtocolGuid;
extern const efi_guid gEfiResetArchProtocolGuid,gEfiRealTimeClockArchProtocolGuid;

static efi_status present(void*context,const efi_guid*guid,bool*found){
	uintn_t interface=0;
	efi_status status=efi_protocol_first(context,guid,&interface);
	if(status!=EFI_SUCCESS&&status!=EFI_NOT_FOUND)return status;
	*found=status==EFI_SUCCESS;
	return EFI_SUCCESS;
}

static bool architecture_ready(efi_domain*domain){
	const efi_guid*protocols[]={
		&gEfiSecurityArchProtocolGuid,&gEfiCpuArchProtocolGuid,&gEfiMetronomeArchProtocolGuid,&gEfiTimerArchProtocolGuid,
		&gEfiBdsArchProtocolGuid,&gEfiWatchdogTimerArchProtocolGuid,&gEfiRuntimeArchProtocolGuid,&gEfiVariableArchProtocolGuid,
		&gEfiVariableWriteArchProtocolGuid,&gEfiCapsuleArchProtocolGuid,&gEfiMonotonicCounterArchProtocolGuid,
		&gEfiResetArchProtocolGuid,&gEfiRealTimeClockArchProtocolGuid,
	};
	for(size_t i=0;i<ARRAY_SIZE(protocols);i++){
		bool found=false;
		if(present(domain,protocols[i],&found)!=EFI_SUCCESS||!found)return false;
	}
	return true;
}

static efi_dxe_driver*target(efi_dxe_state*state,const efi_guid*name){
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(!memcmp(&driver->name,name,sizeof(*name)))return driver;
	}
	return NULL;
}

static efi_status ready(efi_dxe_state*state,efi_dxe_driver*driver,bool*value,unsigned depth){
	if(depth>=64)return EFI_COMPROMISED_DATA;
	if(driver->visiting)return EFI_COMPROMISED_DATA;
	driver->visiting=true;
	efi_status status=EFI_SUCCESS;
	switch(driver->dependency.kind){
		case EFI_DEPENDENCY_BOOLEAN:
			status=efi_dxe_dependency_evaluate(
				&driver->dependency,present,state->domain,driver->requested,value
			);
			break;
		case EFI_DEPENDENCY_BEFORE:
			*value=true;
			break;
		case EFI_DEPENDENCY_AFTER:{
			efi_dxe_driver*dependency=target(state,&driver->dependency.target);
			if(!dependency||dependency==driver||dependency->state!=EFI_DXE_WAITING){
				*value=dependency!=driver;
				break;
			}
			status=ready(state,dependency,value,depth+1);
			break;
		}
	}
	driver->visiting=false;
	return status;
}

static efi_status ordered(
	efi_dxe_state*state,efi_dxe_driver*driver,efi_dxe_driver**output,size_t*count,unsigned depth
){
	if(driver->ordered)return EFI_SUCCESS;
	if(driver->visiting)return EFI_COMPROMISED_DATA;
	if(depth>=64||*count>=EFI_DXE_DRIVER_LIMIT)return EFI_OUT_OF_RESOURCES;
	driver->visiting=true;
	if(driver->dependency.kind==EFI_DEPENDENCY_AFTER){
		efi_dxe_driver*dependency=target(state,&driver->dependency.target);
		if(dependency&&dependency!=driver&&dependency->state==EFI_DXE_WAITING&&dependency->ready){
			efi_status status=ordered(state,dependency,output,count,depth+1);
			if(status!=EFI_SUCCESS)return status;
		}
	}
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(other,l,efi_dxe_driver,node);
		if(other==driver||other->state!=EFI_DXE_WAITING||!other->ready||
			other->dependency.kind!=EFI_DEPENDENCY_BEFORE||
			memcmp(&other->dependency.target,&driver->name,sizeof(driver->name)))continue;
		efi_status status=ordered(state,other,output,count,depth+1);
		if(status!=EFI_SUCCESS)return status;
	}
	output[(*count)++]=driver;
	driver->visiting=false;
	driver->ordered=true;
	return EFI_SUCCESS;
}

static void append(efi_dxe_state*state,efi_dxe_driver*driver){
	efi_dxe_driver**last=&state->queue;
	while(*last)last=&(*last)->queued;
	driver->queued=NULL;
	driver->state=EFI_DXE_QUEUED;
	*last=driver;
}

efi_status efi_dxe_queue_ready(efi_dxe_state*state){
	efi_dxe_driver**queue=malloc(EFI_DXE_DRIVER_LIMIT*sizeof(*queue));
	if(!queue)return EFI_OUT_OF_RESOURCES;
	size_t count=0;
	efi_status status=EFI_SUCCESS;
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		driver->visiting=driver->ordered=driver->ready=false;
		if(driver->state==EFI_DXE_WAITING&&!efi_dxe_volume_unchanged(state,&driver->source)){
			driver->state=EFI_DXE_FAILED;
			driver->result=EFI_MEDIA_CHANGED;
		}
	}
	/* Apriori is ordered directly and deliberately ignores DEPEX. */
	for(unsigned priority=1;priority<=EFI_DXE_DRIVER_LIMIT;priority++)for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->state==EFI_DXE_WAITING&&driver->priority==priority){
			driver->ordered=true;
			queue[count++]=driver;
		}
	}
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->state!=EFI_DXE_WAITING||driver->ordered)continue;
		if(driver->no_dependency)driver->ready=architecture_ready(state->domain);
		else{
			status=ready(state,driver,&driver->ready,0);
			if(status!=EFI_SUCCESS)goto done;
		}
	}
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->state!=EFI_DXE_WAITING||driver->ordered||!driver->ready)continue;
		status=ordered(state,driver,queue,&count,0);
		if(status!=EFI_SUCCESS)goto done;
	}
	for(size_t i=0;i<count;i++)append(state,queue[i]);
done:
	free(queue);
	return status;
}

efi_status efi_dxe_request(efi_dxe_state*state,efi_dxe_method method,const uint64_t*args){
	if(args[0]>UINTN_MAX||args[1]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_guid guid;
	if(mm_copy_from_user(state->domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->volume!=args[0]||memcmp(&driver->name,&guid,sizeof(guid)))continue;
		if(method==EFI_DXE_SCHEDULE&&driver->state==EFI_DXE_WAITING&&driver->dependency.requested&&!driver->requested){
			driver->requested=true;
			state->scan_complete=false;
			return EFI_SUCCESS;
		}
		if(method==EFI_DXE_TRUST&&driver->state==EFI_DXE_UNTRUSTED&&driver->image&&driver->image->state==EFI_IMAGE_LOADED){
			driver->trusted=true;
			append(state,driver);
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_FOUND;
}

void efi_dxe_image_remove(efi_dxe_state*state,efi_image_record*image){
	if(!state||!image)return;
	for(list*l=list_first(state->drivers);l;l=list_next(l)){
		container_val(driver,l,efi_dxe_driver,node);
		if(driver->image_handle!=image->metadata)continue;
		driver->image_handle=0;
		if(driver->state==EFI_DXE_FAILED)continue;
		if(driver->state==EFI_DXE_QUEUED){
			efi_dxe_driver**link=&state->queue;
			while(*link&&*link!=driver)link=&(*link)->queued;
			if(*link)*link=driver->queued;
			driver->queued=NULL;
		}
		driver->trusted=false;
		driver->result=EFI_LOAD_ERROR;
		driver->state=EFI_DXE_UNLOADED;
	}
}

void efi_dxe_dispatch_clear(efi_dxe_state*state){
	while(state->drivers){
		container_val(driver,list_first(state->drivers),efi_dxe_driver,node);
		list_obj_strip(&state->drivers,&driver->node);
		efi_dxe_dependency_free(&driver->dependency);
		efi_image_unref(driver->image);
		free(driver);
	}
}

static efi_status request_invoke(const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args){
	return efi_dxe_request(state,(efi_dxe_method)service->method,args);
}

REGISTER_EFI_DXE_SERVICE(schedule,SCHEDULE,2,true,request_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(trust,TRUST,2,true,request_invoke,NULL);
