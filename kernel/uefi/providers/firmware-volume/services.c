/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"volume-private.h"

typedef struct fv_read_output{
	uintn_t buffer;
	uintn_t size;
	uintn_t authentication;
	uintn_t address;
	uintn_t capacity;
}fv_read_output;

static bool writable(efi_domain*domain,uintn_t address,size_t size){
	return efi_provider_user_range(domain->mm,address,size,VM_WRITE);
}

static efi_status prepare_output(efi_domain*domain,const uint64_t*args,efi_fv_method method,fv_read_output*output){
	for(unsigned i=1;i<7;i++)if(args[i]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	bool file=method==EFI_FV_READ_FILE;
	*output=(fv_read_output){
		.buffer=args[file?2:4],
		.size=args[file?3:5],
		.authentication=args[6],
	};
	if(!efi_provider_user_range(domain->mm,output->size,sizeof(uintn_t),VM_READ|VM_WRITE)||
		!writable(domain,output->authentication,sizeof(uint32_t)))return EFI_INVALID_PARAMETER;
	if(file&&(!writable(domain,args[4],sizeof(uint8_t))||!writable(domain,args[5],sizeof(uint32_t))))return EFI_INVALID_PARAMETER;
	if(!file&&!output->buffer)return EFI_INVALID_PARAMETER;
	if(output->buffer){
		if(!efi_provider_user_range(domain->mm,output->buffer,sizeof(uintn_t),VM_READ|VM_WRITE)||
			mm_copy_from_user(domain->mm,&output->address,output->buffer,sizeof(output->address))||
			mm_copy_from_user(domain->mm,&output->capacity,output->size,sizeof(output->capacity)))return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status copy_output(
	efi_domain*domain,const fv_read_output*output,const void*bytes,size_t size,uint32_t authentication,
	const efi_fv_file*file,const uint64_t*args
){
	uintn_t address=output->address,allocated=0,required=size;
	size_t count=0;
	efi_status status=EFI_SUCCESS;
	if(output->buffer){
		if(address){
			count=MIN(size,output->capacity);
			if(count&&!writable(domain,address,count))return EFI_INVALID_PARAMETER;
			if(count<size)status=EFI_WARN_BUFFER_TOO_SMALL;
		}else{
			status=efi_domain_allocate_pool(domain,efi_bs_data,MAX(size,1),&allocated);
			if(status!=EFI_SUCCESS)return status;
			address=allocated;
			count=size;
		}
	}
	if((count&&mm_copy_to_user(domain->mm,address,bytes,count))||
		mm_copy_to_user(domain->mm,output->size,&required,sizeof(required))||
		mm_copy_to_user(domain->mm,output->authentication,&authentication,sizeof(authentication)))goto invalid;
	if(file){
		if(mm_copy_to_user(domain->mm,args[4],&file->type,sizeof(file->type))||
			mm_copy_to_user(domain->mm,args[5],&file->attributes,sizeof(file->attributes)))goto invalid;
	}
	if(allocated&&mm_copy_to_user(domain->mm,output->buffer,&allocated,sizeof(allocated)))goto invalid;
	return status;
invalid:
	if(allocated)(void)efi_domain_free_pool(domain,allocated);
	return EFI_INVALID_PARAMETER;
}

efi_status efi_fv_provider_read(efi_fv_state*state,efi_fv_device*device,efi_fv_method method,const uint64_t*args){
	efi_domain*domain=state->domain;
	if(!(device->attributes&EFI_FV2_READ_STATUS))return EFI_ACCESS_DENIED;
	fv_read_output output;
	efi_status status=prepare_output(domain,args,method,&output);
	if(status!=EFI_SUCCESS)return status;
	efi_guid name;
	if(mm_copy_from_user(domain->mm,&name,args[1],sizeof(name)))return EFI_INVALID_PARAMETER;
	const efi_fv_file*file=efi_fv_file_find(&device->view,&name);
	if(!file)return EFI_NOT_FOUND;
	if(method==EFI_FV_READ_FILE)
		return copy_output(domain,&output,device->view.bytes+file->offset,file->size,0,file,args);
	if(args[2]>UINT8_MAX)return EFI_INVALID_PARAMETER;
	efi_fv_section section={0};
	status=efi_fv_section_find(&device->view,file,(efi_section_type)args[2],args[3],NULL,NULL,&section);
	if(status==EFI_SUCCESS)status=copy_output(domain,&output,section.data,section.size,section.authentication,NULL,args);
	efi_fv_section_free(&section);
	return status;
}

efi_status efi_fv_provider_next(efi_fv_state*state,efi_fv_device*device,const uint64_t*args){
	efi_domain*domain=state->domain;
	if(!(device->attributes&EFI_FV2_READ_STATUS))return EFI_ACCESS_DENIED;
	for(unsigned i=1;i<6;i++)if(args[i]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_fv_cursor cursor;
	uint8_t type;
	if(!efi_provider_user_range(domain->mm,args[1],sizeof(cursor),VM_READ|VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[2],sizeof(type),VM_READ|VM_WRITE)||
		!writable(domain,args[3],sizeof(efi_guid))||!writable(domain,args[4],sizeof(uint32_t))||
		!writable(domain,args[5],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&cursor,args[1],sizeof(cursor))||
		mm_copy_from_user(domain->mm,&type,args[2],sizeof(type)))return EFI_INVALID_PARAMETER;
	if(cursor.volume||cursor.index){
		if(cursor.volume!=device->backing||cursor.index>device->view.count)return EFI_INVALID_PARAMETER;
	}
	for(size_t i=cursor.index;i<device->view.count;i++){
		const efi_fv_file*file=device->view.files+i;
		if(type!=EFI_FV_FILE_ALL&&file->type!=type)continue;
		uintn_t size=file->size;
		efi_fv_cursor next={device->backing,i+1};
		if(mm_copy_to_user(domain->mm,args[2],&file->type,sizeof(file->type))||
			mm_copy_to_user(domain->mm,args[3],&file->name,sizeof(file->name))||
			mm_copy_to_user(domain->mm,args[4],&file->attributes,sizeof(file->attributes))||
			mm_copy_to_user(domain->mm,args[5],&size,sizeof(size))||
			mm_copy_to_user(domain->mm,args[1],&next,sizeof(next)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	return EFI_NOT_FOUND;
}
