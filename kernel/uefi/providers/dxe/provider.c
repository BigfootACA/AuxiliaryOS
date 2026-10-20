/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-private.h"

static void destroy(efi_domain*domain,void*data){
	efi_dxe_state*state=data;
	efi_dxe_dispatch_clear(state);
	efi_gcd_map_free(&state->memory);
	efi_gcd_map_free(&state->io);
	efi_image_call_put(state->core);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_dxe_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_DXE,EFI_DXE_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_dxe_services table={0};
	table.header.sign=EFI_DXE_SERVICES_SIGNATURE;
	table.header.revision=EFI_DXE_SERVICES_REVISION;
	table.header.header_size=sizeof(table);
	uintn_t*slots=(void*)((uint8_t*)&table+sizeof(table.header));
	for(unsigned i=0;i<EFI_DXE_METHOD_COUNT;i++)slots[i]=state->stubs+i*EFI_PROVIDER_STUB_SIZE;
	table.header.crc32=crc32(&table,sizeof(table));
	if(mm_copy_to_user(domain->mm,state->backing,&table,sizeof(table))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	status=efi_configuration_install(domain,&gEfiDxeServicesTableGuid,state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	*data=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

unsigned efi_dxe_argument_count(unsigned method){
	switch((efi_dxe_method)method){
		case EFI_DXE_ADD_MEMORY:return 4;
		case EFI_DXE_ALLOCATE_MEMORY:case EFI_DXE_ALLOCATE_IO:return 7;
		case EFI_DXE_SET_MEMORY_ATTRIBUTES:case EFI_DXE_SET_MEMORY_CAPABILITIES:case EFI_DXE_PROCESS_FV:case EFI_DXE_ADD_IO:return 3;
		case EFI_DXE_FREE_MEMORY:case EFI_DXE_REMOVE_MEMORY:case EFI_DXE_GET_MEMORY_DESCRIPTOR:case EFI_DXE_GET_MEMORY_MAP:
		case EFI_DXE_FREE_IO:case EFI_DXE_REMOVE_IO:case EFI_DXE_GET_IO_DESCRIPTOR:case EFI_DXE_GET_IO_MAP:
		case EFI_DXE_SCHEDULE:case EFI_DXE_TRUST:return 2;
		case EFI_DXE_DISPATCH:return EFI_PROVIDER_NO_ARGUMENTS;
		default:return 0;
	}
}

static efi_status process(efi_dxe_state*state,const uint64_t*args){
	efi_domain*domain=state->domain;
	if(args[0]>UINTN_MAX||!args[1]||args[1]>EFI_FV_BYTES_LIMIT||args[2]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	void*bytes=malloc(args[1]);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_status status=EFI_INVALID_PARAMETER;
	uintn_t handle=0;
	if(!mm_copy_from_user(domain->mm,bytes,args[0],args[1])){
		status=efi_firmware_volume_publish(domain,bytes,args[1],0,&handle);
		if(status==EFI_SUCCESS&&mm_copy_to_user(domain->mm,args[2],&handle,sizeof(handle))){
			(void)efi_firmware_volume_remove(domain,handle);
			status=EFI_INVALID_PARAMETER;
		}
	}
	free(bytes);
	return status;
}

efi_status efi_dxe_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_dxe_state*state=data;
	if(method>=EFI_DXE_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(!state->core)return EFI_NOT_READY;
	switch((efi_dxe_method)method){
		case EFI_DXE_PROCESS_FV:return process(state,args);
		case EFI_DXE_SCHEDULE:case EFI_DXE_TRUST:return efi_dxe_request(state,(efi_dxe_method)method,args);
		case EFI_DXE_DISPATCH:return EFI_NOT_READY;
		default:return efi_dxe_gcd(state,(efi_dxe_method)method,args);
	}
}

efi_status efi_dxe_begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_dxe_state*state=data;
	if(method>=EFI_DXE_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(!state->core)return efi_dxe_core_begin(call,state,method,args);
	if(method==EFI_DXE_DISPATCH)return efi_dxe_dispatch_begin(call,state);
	return efi_dxe_invoke(domain,data,method,args);
}

static const efi_provider_ops dxe_provider={
	.type=EFI_PROVIDER_DXE,
	.dependencies=EFI_PROVIDER_DEPEND_FIRMWARE_VOLUME|EFI_PROVIDER_DEPEND_SECURITY,
	.create=create,
	.destroy=destroy,
	.argument_count=efi_dxe_argument_count,
	.invoke=efi_dxe_invoke,
	.begin=efi_dxe_begin,
};

REGISTER_EFI_PROVIDER(dxe_provider);
