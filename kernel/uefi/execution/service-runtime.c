/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/time/timer.h>
#include<time.h>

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

static void civil_from_days(int64_t days,uint16_t*year,uint8_t*month,uint8_t*day){
	days+=719468;
	int64_t era=(days>=0?days:days-146096)/146097;
	uint64_t doe=(uint64_t)(days-era*146097);
	uint64_t yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
	int64_t y=(int64_t)yoe+era*400;
	uint64_t doy=doe-(365*yoe+yoe/4-yoe/100);
	uint64_t mp=(5*doy+2)/153;
	uint64_t d=doy-(153*mp+2)/5+1;
	int64_t m=(int64_t)mp+(mp<10?3:-9);
	y+=(m<=2);
	*year=(uint16_t)y,*month=(uint8_t)m,*day=(uint8_t)d;
}

static efi_status get_time(efi_execution*image,const uint64_t*args){
	timespec now;
	efi_time value={0};
	efi_time_capabilities caps={.resolution=1,.accuracy=0,.sets_to_zero=false};
	if(!args[0])return EFI_INVALID_PARAMETER;
	if(kernel_clock_gettime(CLOCK_REALTIME,&now))return EFI_DEVICE_ERROR;
	if(now.tv_sec<INT64_C(-2208988800)||now.tv_sec>INT64_C(253402300799)||now.tv_nsec<0||now.tv_nsec>=1000000000)
		return EFI_DEVICE_ERROR;
	int64_t days=now.tv_sec/86400,seconds=now.tv_sec%86400;
	if(seconds<0){
		days--;
		seconds+=86400;
	}
	civil_from_days(days,&value.year,&value.month,&value.day);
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

efi_status efi_service_runtime(efi_execution*image,unsigned service,const uint64_t*args){
	if(!image||!image->domain||!args)return EFI_INVALID_PARAMETER;
	mm_struct*mm=image->domain->mm;
	if(service==64)return get_time(image,args);
	if(service==70)return get_variable(image,args);
	if(service==71)return next_variable(image,args);
	if(service==72)return set_variable(image,args);
	if(service==73){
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
	if(service==77){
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
