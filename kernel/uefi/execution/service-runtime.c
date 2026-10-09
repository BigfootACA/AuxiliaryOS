/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/time/timer.h>
#include<efi/efi_string.h>
#include<time.h>

static int copy_runtime_name(mm_struct*mm,uintn_t address,char16**name){
	char16*buffer=calloc(EFI_VARIABLE_NAME_MAX,sizeof(char16));
	if(!buffer)return ENOMEM;
	for(size_t i=0;i<EFI_VARIABLE_NAME_MAX;i++){
		if(mm_copy_from_user(mm,&buffer[i],address+i*sizeof(char16),sizeof(char16))){
			free(buffer);
			return EFAULT;
		}
		if(!buffer[i]){
			if(!i){
				free(buffer);
				return EINVAL;
			}
			*name=buffer;
			return 0;
		}
	}
	free(buffer);
	return ENAMETOOLONG;
}

static void civil_from_days(int64_t days,uint16_t*year,uint8_t*month,uint8_t*day){
	days+=719468;
	int64_t era=(days>=0?days:days-146096)/146097;
	uint64_t doe=(uint64_t)(days-era*146097);
	uint64_t yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
	int64_t y=(int64_t)yoe+era*400;
	uint64_t doy=doe-(365*yoe+yoe/4-yoe/100);
	uint64_t mp=(5*doy+2)/153;
	uint64_t d=doy-(153*mp+2)/5+1;
	uint64_t m=mp+(mp<10?3:-9);
	y+=(m<=2);
	*year=(uint16_t)y,*month=(uint8_t)m,*day=(uint8_t)d;
}

static efi_status get_time(efi_execution*image,const uint64_t*args){
	timespec now;
	efi_time value={0};
	efi_time_capabilities caps={.resolution=1,.accuracy=10000000,.sets_to_zero=false};
	if(kernel_clock_gettime(CLOCK_REALTIME,&now))return EFI_DEVICE_ERROR;
	if(now.tv_sec<0)return EFI_DEVICE_ERROR;
	civil_from_days(now.tv_sec/86400,&value.year,&value.month,&value.day);
	uint64_t seconds=(uint64_t)now.tv_sec%86400;
	value.hour=seconds/3600;
	value.minute=(seconds%3600)/60;
	value.second=seconds%60;
	value.nanosecond=now.tv_nsec;
	value.timezone=EFI_UNSPECIFIED_TIMEZONE;
	value.daylight=0;
	if(mm_copy_to_user(image->domain->mm,args[0],&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	if(args[1]&&mm_copy_to_user(image->domain->mm,args[1],&caps,sizeof(caps)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

efi_status efi_service_runtime(efi_execution*image,unsigned service,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	if(service==64)return get_time(image,args);
	if(service==65||service==66||service==67||service==68||service==69)return EFI_UNSUPPORTED;
	if(service==70){
		char16*name=NULL;
		efi_guid guid;
		uint32_t attributes=0;
		uintn_t size=0;
		if(copy_runtime_name(mm,args[0],&name))return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(mm,&guid,args[1],sizeof(guid))){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		if(args[2]&&mm_copy_from_user(mm,&attributes,args[2],sizeof(attributes))){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		if(mm_copy_from_user(mm,&size,args[3],sizeof(size))){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=efi_variable_get(image->domain,name,&guid,args[2]?&attributes:NULL,&size,(void*)args[4]);
		free(name);
		if(mm_copy_to_user(mm,args[3],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		if(args[2]&&mm_copy_to_user(mm,args[2],&attributes,sizeof(attributes)))return EFI_INVALID_PARAMETER;
		return status;
	}
	if(service==71){
		uintn_t size;
		char16*name=calloc(1,EFI_VARIABLE_NAME_MAX*sizeof(char16));
		efi_guid guid;
		if(!name)return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(mm,&size,args[0],sizeof(size))||size>EFI_VARIABLE_NAME_MAX*sizeof(char16)||
			size%sizeof(char16)||
			mm_copy_from_user(mm,name,args[1],size?size:sizeof(char16))||mm_copy_from_user(mm,&guid,args[2],sizeof(guid))){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		if(size&&ustrnlen(name,size/sizeof(char16))==size/sizeof(char16)){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=efi_variable_next(image->domain,&size,name,&guid);
		if(mm_copy_to_user(mm,args[0],&size,sizeof(size)))status=EFI_INVALID_PARAMETER;
		else if(status==EFI_SUCCESS&&mm_copy_to_user(mm,args[1],name,size))status=EFI_INVALID_PARAMETER;
		free(name);
		return status;
	}
	if(service==72){
		char16*name=NULL;
		efi_guid guid;
		uint32_t attributes;
		if(copy_runtime_name(mm,args[0],&name)||mm_copy_from_user(mm,&guid,args[1],sizeof(guid))||
			mm_copy_from_user(mm,&attributes,args[2],sizeof(attributes))){
			free(name);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=efi_variable_set(image->domain,name,&guid,attributes,args[3],(void*)args[4]);
		free(name);
		return status;
	}
	if(service==73){
		uint32_t value;
		mutex_lock_uninterruptible(&image->domain->lock);
		if(image->domain->state!=EFI_DOMAIN_LIVE){
			mutex_unlock(&image->domain->lock);
			return EFI_ABORTED;
		}
		value=++image->domain->monotonic_count;
		mutex_unlock(&image->domain->lock);
		return mm_copy_to_user(mm,args[0],&value,sizeof(value))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(service==77){
		uint64_t max,remaining,variable_max;
		efi_status status=efi_variable_query(image->domain,args[0],&max,&remaining,&variable_max);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(mm,args[1],&max,sizeof(max))||mm_copy_to_user(mm,args[2],&remaining,sizeof(remaining))||
			mm_copy_to_user(mm,args[3],&variable_max,sizeof(variable_max)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}
