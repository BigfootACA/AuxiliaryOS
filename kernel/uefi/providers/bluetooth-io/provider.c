/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../provider-private.h"
#include <efi/protocols/bluetooth_io.h>
#include <efi/protocols/service_binding.h>
#include <kernel/bluetooth/hci_core.h>
#include <kernel/firmware/efi-protocol.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task-api.h>
#include <stdlib.h>

#define BLUETOOTH_IO_METHODS 13U

typedef struct bluetooth_io_state {
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
	struct hci_dev *hdev;
} bluetooth_io_state;

static bool authorized(void){
	task *caller=task_current();
	return caller&&caller->euid==0&&task_capable(caller,NS_CAP_NET_ADMIN);
}

static efi_status invoke(efi_domain *domain,void *data,unsigned method,const uint64_t *args){
	bluetooth_io_state *state=data;
	if(!state||!state->hdev||!state->backing||!args||
		(args[0]!=state->backing&&args[0]!=state->backing+sizeof(efi_bluetooth_io_protocol)))
		return EFI_INVALID_PARAMETER;
	if(!authorized())return EFI_ACCESS_DENIED;
	(void)domain;
	(void)method;
	return EFI_UNSUPPORTED;
}

static int create(efi_domain *domain,void **output){
	bluetooth_io_state *state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*output=state;
	state->hdev=hci_get_first_dev();
	if(!state->hdev)return 0;
	int error=0;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_BLUETOOTH_IO,
		BLUETOOTH_IO_METHODS,&state->stubs);
	if(status!=EFI_SUCCESS){error=ENOMEM;goto fail;}
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS){error=ENOMEM;goto fail;}
	efi_bluetooth_io_protocol protocol={0};
	efi_service_binding_protocol binding_protocol={0};
	for(unsigned method=0;method<11;method++)
		((uintn_t *)&protocol)[method]=state->stubs+method*EFI_PROVIDER_STUB_SIZE;
	for(unsigned method=0;method<2;method++)
		((uintn_t *)&binding_protocol)[method]=state->stubs+(11+method)*EFI_PROVIDER_STUB_SIZE;
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))||
		mm_copy_to_user(domain->mm,state->backing+sizeof(protocol),&binding_protocol,
			sizeof(binding_protocol))){error=EIO;goto fail;}
	state->handle=state->backing;
	const efi_protocol_binding bindings[]={
		{gEfiBluetoothIoProtocolGuid,state->backing},
		{gEfiBluetoothIoServiceBindingProtocolGuid,state->backing+sizeof(protocol)},
	};
	status=efi_protocol_install_many(domain,&state->handle,bindings,ARRAY_SIZE(bindings),
		false,false,NULL,NULL);
	if(status!=EFI_SUCCESS){error=EIO;goto fail;}
	return 0;
fail:
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->hdev)hci_put_dev(state->hdev);
	free(state);
	*output=NULL;
	return error;
}

static void destroy(efi_domain *domain,void *data){
	bluetooth_io_state *state=data;
	if(!state)return;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->hdev)hci_put_dev(state->hdev);
	free(state);
}

static unsigned argument_count(unsigned method){
	static const uint8_t counts[BLUETOOTH_IO_METHODS]={3,3,4,4,6,5,5,4,6,2,6,2,2};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops bluetooth_io_provider={
	.type=EFI_PROVIDER_BLUETOOTH_IO,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(bluetooth_io_provider);
