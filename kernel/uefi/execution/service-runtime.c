/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-time.h"
#include<kernel/firmware/efi-variable.h>

static efi_status copy_runtime_name(mm_struct*mm,uintn_t address,size_t limit,bool allow_empty,char16**name){
	if(!address||limit<sizeof(char16)||address>UINTN_MAX-sizeof(char16)*EFI_VARIABLE_NAME_MAX)return EFI_INVALID_PARAMETER;
	char16*buffer=calloc(EFI_VARIABLE_NAME_MAX,sizeof(char16));
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	size_t characters=MIN(limit/sizeof(char16),EFI_VARIABLE_NAME_MAX);
	for(size_t i=0;i<characters;i++){
		if(mm_copy_from_user(mm,&buffer[i],address+i*sizeof(char16),sizeof(char16))){
			free(buffer);
			return EFI_INVALID_PARAMETER;
		}
		if(!buffer[i]){
			if(!i&&!allow_empty){
				free(buffer);
				return EFI_INVALID_PARAMETER;
			}
			*name=buffer;
			return EFI_SUCCESS;
		}
	}
	free(buffer);
	return EFI_INVALID_PARAMETER;
}

static efi_status get_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	char16*name=NULL;
	efi_guid guid;
	uint32_t attributes=0;
	uintn_t size=0;
	void*data=NULL;
	efi_status status;
	if(!args[1]||!args[3])return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[0],EFI_VARIABLE_NAME_MAX*sizeof(char16),false,&name);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_from_user(mm,&guid,args[1],sizeof(guid))||mm_copy_from_user(mm,&size,args[3],sizeof(size))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(args[4]&&size&&!(data=malloc(MIN(size,EFI_VARIABLE_DATA_MAX)))){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	status=efi_variable_get(image->domain,name,&guid,&attributes,&size,data);
	if(status==EFI_SUCCESS||status==EFI_BUFFER_TOO_SMALL){
		if(mm_copy_to_user(mm,args[3],&size,sizeof(size))||
			(args[2]&&mm_copy_to_user(mm,args[2],&attributes,sizeof(attributes))))status=EFI_INVALID_PARAMETER;
		else if(status==EFI_SUCCESS&&mm_copy_to_user(mm,args[4],data,size))status=EFI_INVALID_PARAMETER;
	}
done:
	free(data);
	free(name);
	return status;
}

static efi_status next_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	uintn_t size;
	char16*name=NULL;
	efi_guid guid;
	efi_status status;
	if(!args[0]||!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(mm,&size,args[0],sizeof(size))||mm_copy_from_user(mm,&guid,args[2],sizeof(guid)))
		return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[1],size,true,&name);
	if(status!=EFI_SUCCESS)return status;
	status=efi_variable_next(image->domain,&size,name,&guid);
	if(status==EFI_SUCCESS||status==EFI_BUFFER_TOO_SMALL){
		if(mm_copy_to_user(mm,args[0],&size,sizeof(size)))status=EFI_INVALID_PARAMETER;
		else if(status==EFI_SUCCESS){
			if(mm_copy_to_user(mm,args[1],name,size)||mm_copy_to_user(mm,args[2],&guid,sizeof(guid)))
				status=EFI_INVALID_PARAMETER;
		}
	}
	free(name);
	return status;
}

static efi_status set_variable(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	char16*name=NULL;
	efi_guid guid;
	void*data=NULL;
	efi_status status;
	if(!args[1]||args[2]>UINT32_MAX||args[3]>EFI_VARIABLE_DATA_MAX||(args[3]&&!args[4]))return EFI_INVALID_PARAMETER;
	status=copy_runtime_name(mm,args[0],EFI_VARIABLE_NAME_MAX*sizeof(char16),false,&name);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_from_user(mm,&guid,args[1],sizeof(guid))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(args[3]){
		if(!(data=malloc(args[3]))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		if(mm_copy_from_user(mm,data,args[4],args[3])){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=efi_variable_set(image->domain,name,&guid,(uint32_t)args[2],args[3],data);
done:
	free(data);
	free(name);
	return status;
}

efi_status efi_service_runtime(efi_execution*image,efi_service_id service,const uint64_t*args){
	if(!image||!image->domain||!args)return EFI_INVALID_PARAMETER;
	mm_struct*mm=image->domain->mm;
	switch(service){
		case EFI_SVC_GET_TIME:
		case EFI_SVC_SET_TIME:
		case EFI_SVC_GET_WAKEUP_TIME:
		case EFI_SVC_SET_WAKEUP_TIME:return efi_service_time(image,service,args);
		default:break;
	}
	if(service==EFI_SVC_GET_VARIABLE)return get_variable(image,args);
	if(service==EFI_SVC_GET_NEXT_VARIABLE_NAME)return next_variable(image,args);
	if(service==EFI_SVC_SET_VARIABLE)return set_variable(image,args);
	if(service==EFI_SVC_GET_NEXT_HIGH_MONOTONIC_COUNT){
		uint32_t value;
		if(!args[0])return EFI_INVALID_PARAMETER;
		mutex_lock_uninterruptible(&image->domain->lock);
		if(image->domain->state!=EFI_DOMAIN_LIVE){
			mutex_unlock(&image->domain->lock);
			return EFI_ABORTED;
		}
		value=++image->domain->monotonic_count;
		mutex_unlock(&image->domain->lock);
		return mm_copy_to_user(mm,args[0],&value,sizeof(value))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(service==EFI_SVC_QUERY_VARIABLE_INFO){
		uint64_t max,remaining,variable_max;
		if(args[0]>UINT32_MAX||!args[1]||!args[2]||!args[3])return EFI_INVALID_PARAMETER;
		efi_status status=efi_variable_query(image->domain,args[0],&max,&remaining,&variable_max);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(mm,args[1],&max,sizeof(max))||mm_copy_to_user(mm,args[2],&remaining,sizeof(remaining))||
			mm_copy_to_user(mm,args[3],&variable_max,sizeof(variable_max)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}
