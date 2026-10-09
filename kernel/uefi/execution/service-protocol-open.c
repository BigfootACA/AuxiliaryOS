/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

typedef struct protocol_interface_output{
	mm_struct*mm;
	uintn_t address;
}protocol_interface_output;

static efi_status emit_interface(uintn_t interface,void*context){
	protocol_interface_output*output=context;
	return mm_copy_to_user(output->mm,output->address,&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status open_protocol(efi_execution*image,const uint64_t*args){
	efi_guid guid;
	if(args[5]>UINT32_MAX||mm_copy_from_user(image->domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	bool test=args[5]==EFI_OPEN_PROTOCOL_TEST_PROTOCOL;
	if(!test&&!efi_service_protocol_output(image->domain->mm,args[2],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	protocol_interface_output output={.mm=image->domain->mm,.address=args[2]};
	return efi_protocol_open(image->domain,args[0],&guid,args[3],args[4],args[5],test?NULL:emit_interface,&output);
}

static efi_status open_information(efi_execution*image,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_guid guid;
	efi_open_proto_info*entries=NULL;
	size_t capacity=8,count=0;
	uintn_t buffer=0;
	efi_status status;
	if(!efi_service_protocol_output(domain->mm,args[2],sizeof(buffer))||!efi_service_protocol_output(domain->mm,args[3],sizeof(buffer)))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	for(;;){
		efi_open_proto_info*grown=realloc(entries,capacity*sizeof(*entries));
		if(!grown){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		entries=grown;
		status=efi_protocol_open_information(domain,args[0],&guid,entries,capacity,&count);
		if(status!=EFI_BUFFER_TOO_SMALL)break;
		capacity=MIN(MAX(count,capacity*2),(size_t)EFI_PROTOCOL_OPEN_LIMIT);
	}
	if(status!=EFI_SUCCESS){
		uintn_t zero=0;
		if(mm_copy_to_user(domain->mm,args[2],&zero,sizeof(zero))||mm_copy_to_user(domain->mm,args[3],&zero,sizeof(zero)))
			status=EFI_INVALID_PARAMETER;
		goto done;
	}
	status=efi_domain_allocate_pool(domain,efi_bs_data,MAX(count,(size_t)1)*sizeof(*entries),&buffer);
	if(status!=EFI_SUCCESS)goto done;
	uintn_t number=count;
	if(mm_copy_to_user(domain->mm,buffer,entries,count*sizeof(*entries))||
		mm_copy_to_user(domain->mm,args[2],&buffer,sizeof(buffer))||mm_copy_to_user(domain->mm,args[3],&number,sizeof(number)))
		status=EFI_INVALID_PARAMETER;
done:
	if(status!=EFI_SUCCESS&&buffer)efi_domain_free_pool(domain,buffer);
	free(entries);
	return status;
}

static efi_status protocols_per_handle(efi_execution*image,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_guid*guids=NULL;
	size_t capacity=8,count=0;
	uintn_t buffer=0;
	efi_status status;
	if(!efi_service_protocol_output(domain->mm,args[1],sizeof(buffer))||!efi_service_protocol_output(domain->mm,args[2],sizeof(buffer)))
		return EFI_INVALID_PARAMETER;
	for(;;){
		efi_guid*grown=realloc(guids,capacity*sizeof(*guids));
		if(!grown){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		guids=grown;
		status=efi_protocol_guids(domain,args[0],guids,capacity,&count);
		if(status!=EFI_BUFFER_TOO_SMALL)break;
		capacity=MIN(MAX(count,capacity*2),(size_t)EFI_PROTOCOL_LIMIT);
	}
	if(status!=EFI_SUCCESS)goto done;
	size_t pointers=count*sizeof(uintn_t),size=pointers+count*sizeof(*guids);
	status=efi_domain_allocate_pool(domain,efi_bs_data,size,&buffer);
	if(status!=EFI_SUCCESS)goto done;
	for(size_t i=0;i<count;i++){
		uintn_t address=buffer+pointers+i*sizeof(*guids);
		if(mm_copy_to_user(domain->mm,buffer+i*sizeof(address),&address,sizeof(address))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	uintn_t number=count;
	if(mm_copy_to_user(domain->mm,buffer+pointers,guids,count*sizeof(*guids))||
		mm_copy_to_user(domain->mm,args[1],&buffer,sizeof(buffer))||mm_copy_to_user(domain->mm,args[2],&number,sizeof(number)))
		status=EFI_INVALID_PARAMETER;
done:
	if(status!=EFI_SUCCESS&&buffer)efi_domain_free_pool(domain,buffer);
	free(guids);
	return status;
}

efi_status efi_service_protocol_open(efi_execution*image,efi_service_id service,const uint64_t*args){
	switch(service){
		case EFI_SVC_OPEN_PROTOCOL:return open_protocol(image,args);
		case EFI_SVC_OPEN_PROTOCOL_INFORMATION:return open_information(image,args);
		case EFI_SVC_PROTOCOLS_PER_HANDLE:return protocols_per_handle(image,args);
		case EFI_SVC_CLOSE_PROTOCOL:{
			efi_guid guid;
			if(mm_copy_from_user(image->domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
			return efi_protocol_close(image->domain,args[0],&guid,args[2],args[3]);
		}
		default:return EFI_UNSUPPORTED;
	}
}
