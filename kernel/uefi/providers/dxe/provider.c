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

static void image_remove(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_dxe_image_remove(data,image);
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

static efi_status process(const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args){
	(void)service;
	efi_domain*domain=state->domain;
	if(args[0]>UINTN_MAX||!args[1]||args[1]>EFI_FV_BYTES_LIMIT||args[2]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	void*bytes=vmalloc(args[1]);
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
	vfree(bytes);
	return status;
}

REGISTER_EFI_DXE_SERVICE(process_fv,PROCESS_FV,3,false,process,NULL);

static const efi_provider_ops dxe_provider={
	.type=EFI_PROVIDER_DXE,
	.dependencies=EFI_PROVIDER_DEPEND_FIRMWARE_VOLUME|EFI_PROVIDER_DEPEND_SECURITY,
	.create=create,
	.destroy=destroy,
	.image_remove=image_remove,
	.argument_count=efi_dxe_argument_count,
	.invoke=efi_dxe_invoke,
	.begin=efi_dxe_begin,
};

REGISTER_EFI_PROVIDER(dxe_provider);
