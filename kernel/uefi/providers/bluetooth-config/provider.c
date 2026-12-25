/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../provider-private.h"
#include <efi/protocols/bluetooth_config.h>
#include <efi/protocols/bluetooth_le_config.h>
#include <kernel/bluetooth/hci_core.h>
#include <kernel/firmware/efi-protocol.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task-api.h>
#include <stdlib.h>

#define BLUETOOTH_CONFIG_METHODS 32U

typedef struct bluetooth_config_state {
	uintn_t backing;
	uintn_t stubs;
	struct hci_dev *hdev;
	ipcbus_kconn *bus;
	uintn_t handle;
} bluetooth_config_state;

static bool authorized(void){
	task *caller=task_current();
	return caller&&caller->euid==0&&task_capable(caller,NS_CAP_NET_ADMIN);
}

static efi_status guest_copy(efi_domain *domain,uintn_t address,void *data,size_t size,
	uint32_t access){
	if(!address||address>UINTN_MAX-size||
		!efi_provider_user_range(domain->mm,address,size,access)||
		mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status guest_write(efi_domain *domain,uintn_t address,const void *data,size_t size){
	if(!address||address>UINTN_MAX-size||
		!efi_provider_user_range(domain->mm,address,size,VM_WRITE)||
		mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status call_management(bluetooth_config_state *state,const char *name,
	ipcbus_writer *writer){
	const void *data=NULL;
	size_t length=0,reply_length=0;
	uint64_t reply[16];
	int status=0;
	if(writer&&ipcbus_writer_finish(writer,&data,&length))return EFI_INVALID_PARAMETER;
	int result=ipcbus_kconn_call(state->bus,state->hdev->path,name,data,length,
		reply,sizeof(reply),&reply_length,&status,2000);
	/* The call fails with a positive errno, the method with a negative one. */
	if(!result)result=status<0?-status:status;
	return result?result==EACCES||result==EPERM?EFI_ACCESS_DENIED:
		result==ENODEV?EFI_NOT_FOUND:EFI_DEVICE_ERROR:EFI_SUCCESS;
}

static efi_status address_get(efi_domain *domain,bluetooth_config_state *state,
	const uint64_t *args){
	efi_bluetooth_address address;
	uintn_t size;
	if(guest_copy(domain,args[2],&size,sizeof(size),VM_READ|VM_WRITE)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	if(size<sizeof(address)){
		size=sizeof(address);
		(void)guest_write(domain,args[2],&size,sizeof(size));
		return EFI_BUFFER_TOO_SMALL;
	}
	uintn_t flags=spinlock_lock_irqsave(&state->hdev->lock);
	memcpy(address.address,state->hdev->bdaddr.b,sizeof(address.address));
	spinlock_unlock_irqrestore(&state->hdev->lock,flags);
	if(guest_write(domain,args[3],&address,sizeof(address))!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	size=sizeof(address);
	return guest_write(domain,args[2],&size,sizeof(size));
}

static efi_status initialize(efi_domain *domain,bluetooth_config_state *state){
	uint64_t buffer[4];
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_bool(&writer,true);
	efi_status status=call_management(state,"SetPowered",&writer);
	ipcbus_writer_fini(&writer);
	(void)domain;
	return status;
}

static efi_status connect_device(efi_domain *domain,bluetooth_config_state *state,
	const uint64_t *args){
	efi_bluetooth_address address;
	if(guest_copy(domain,args[1],&address,sizeof(address),VM_READ)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	bdaddr_t bd={0};
	memcpy(bd.b,address.address,sizeof(bd.b));
	char text[18];
	ba2str(&bd,text);
	uint64_t buffer[16];
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Address");
	ipcbus_write_string(&writer,text);
	ipcbus_write_key(&writer,"AddressType");
	ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"LE");
	ipcbus_write_bool(&writer,false);
	ipcbus_write_map_end(&writer);
	efi_status status=call_management(state,"Connect",&writer);
	ipcbus_writer_fini(&writer);
	return status;
}

static efi_status invoke(efi_domain *domain,void *data,unsigned method,const uint64_t *args){
	bluetooth_config_state *state=data;
	if(!state||!state->hdev||!state->backing||!args||
		(args[0]!=state->backing&&args[0]!=state->backing+sizeof(efi_bluetooth_config_protocol)))
		return EFI_INVALID_PARAMETER;
	if(!authorized())return EFI_ACCESS_DENIED;
	if(method==0||method==20)return initialize(domain,state);
	if(method==2)return connect_device(domain,state,args);
	if(method==4||method==24)return address_get(domain,state,args);
	if(method==1||method==21){
		uint64_t buffer[4];
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,buffer,sizeof(buffer));
		ipcbus_write_null(&writer);
		efi_status status=call_management(state,"StartDiscovery",&writer);
		ipcbus_writer_fini(&writer);
		return status;
	}
	return EFI_UNSUPPORTED;
}

static int create(efi_domain *domain,void **output){
	bluetooth_config_state *state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*output=state;
	state->hdev=hci_get_first_dev();
	if(!state->hdev)return 0;
	int error=ipcbus_kconn_create(65536,&state->bus);
	if(error)goto fail;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_BLUETOOTH_CONFIG,
		BLUETOOTH_CONFIG_METHODS,&state->stubs);
	if(status!=EFI_SUCCESS){error=ENOMEM;goto fail;}
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS){error=ENOMEM;goto fail;}
	efi_bluetooth_config_protocol config={0};
	efi_bluetooth_le_config_protocol le={0};
	for(unsigned method=0;method<11;method++)
		((uintn_t *)&config)[method]=state->stubs+method*EFI_PROVIDER_STUB_SIZE;
	for(unsigned method=0;method<12;method++)
		((uintn_t *)&le)[method]=state->stubs+(20+method)*EFI_PROVIDER_STUB_SIZE;
	if(mm_copy_to_user(domain->mm,state->backing,&config,sizeof(config))||
		mm_copy_to_user(domain->mm,state->backing+sizeof(config),&le,sizeof(le))){error=EIO;goto fail;}
	state->handle=state->backing;
	const efi_protocol_binding bindings[]={
		{gEfiBluetoothConfigProtocolGuid,state->backing},
		{gEfiBluetoothLeConfigProtocolGuid,state->backing+sizeof(config)},
	};
	status=efi_protocol_install_many(domain,&state->handle,bindings,ARRAY_SIZE(bindings),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS){error=EIO;goto fail;}
	return 0;
fail:
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->bus)ipcbus_kconn_destroy(state->bus);
	if(state->hdev)hci_put_dev(state->hdev);
	free(state);
	*output=NULL;
	return error;
}

static void destroy(efi_domain *domain,void *data){
	bluetooth_config_state *state=data;
	if(!state)return;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	if(state->bus)ipcbus_kconn_destroy(state->bus);
	if(state->hdev)hci_put_dev(state->hdev);
	free(state);
}

static unsigned argument_count(unsigned method){
	static const uint8_t counts[BLUETOOTH_CONFIG_METHODS]={
		1,5,2,3,4,4,5,4,4,4,4,0,0,4,0,0,0,0,0,0,
		1,6,5,3,4,4,5,3,5,3,3,3,
	};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops bluetooth_config_provider={
	.type=EFI_PROVIDER_BLUETOOTH_CONFIG,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(bluetooth_config_provider);
