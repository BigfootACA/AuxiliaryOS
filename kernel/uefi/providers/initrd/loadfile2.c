/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../provider-private.h"
#include"../../execution/loadfile2-source.h"
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/load_file.h>

typedef struct efi_initrd_backing{
	efi_load_file2_protocol protocol;
	vendor_device_path vendor;
	efi_device_path_protocol end;
}efi_initrd_backing;

typedef struct efi_initrd_provider{
	uintn_t backing;
	uintn_t stubs;
	bool published;
}efi_initrd_provider;

static void destroy(efi_domain*domain,void*data){
	efi_initrd_provider*state=data;
	if(!state)return;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->initrd_handle==state->backing)domain->initrd_handle=0;
	mutex_unlock(&domain->lock);
	if(state->published)efi_protocol_remove_handle(domain,state->backing);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**output){
	efi_initrd_provider*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_INITRD,1,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_initrd_backing backing={
		.protocol={.load_file=(efi_load_file)state->stubs},
		.vendor={.header={MEDIA_DEVICE_PATH,MEDIA_VENDOR_DP,sizeof(vendor_device_path)},.guid=LINUX_EFI_INITRD_MEDIA_GUID},
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
	};
	if(mm_copy_to_user(domain->mm,state->backing,&backing,sizeof(backing)))goto fail;
	efi_protocol_binding pairs[]={
		{gEfiLoadFile2ProtocolGuid,state->backing},
		{gEfiDevicePathProtocolGuid,state->backing+offsetof(efi_initrd_backing,vendor)},
	};
	status=efi_protocol_install_many(domain,&state->backing,pairs,ARRAY_SIZE(pairs),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	state->published=true;
	mutex_lock_uninterruptible(&domain->lock);
	domain->initrd_handle=state->backing;
	mutex_unlock(&domain->lock);
	*output=state;
	return 0;
fail:
	destroy(domain,state);
	return ENOMEM;
}

static unsigned argument_count(unsigned method){
	return method==0?5:0;
}

static efi_status begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_initrd_provider*state=data;
	if(method||args[0]!=state->backing||!args[1]||!args[3])return EFI_INVALID_PARAMETER;
	if(args[2])return EFI_UNSUPPORTED;
	void*path=NULL;
	size_t length=0;
	efi_status status=efi_protocol_read_path(domain,args[1],&path,&length);
	if(status!=EFI_SUCCESS)return status;
	const efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	bool valid=length==sizeof(end)&&!memcmp(path,&end,sizeof(end));
	free(path);
	if(!valid)return EFI_NOT_FOUND;
	return efi_initrd_read(domain,efi_provider_call_owner(call),args[3],args[4]);
}

static const efi_provider_ops initrd_provider={
	.type=EFI_PROVIDER_INITRD,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.begin=begin,
};

REGISTER_EFI_PROVIDER(initrd_provider);
