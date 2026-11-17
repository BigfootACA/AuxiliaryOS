/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include<efi/protocols/input_device_path.h>

typedef bool(*efi_input_readiness)(void*context);

static const efi_input_readiness readiness[]={
	efi_input_ready_basic,
	efi_input_ready_extended,
	efi_input_ready_relative,
	efi_input_ready_absolute,
};

void efi_input_mirror(efi_input_device*device){
	if(!device->backing)return;
	efi_input_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->relative_mode=device->relative_mode;
	backing->absolute_mode=device->absolute_mode;
}

static void initialize_protocols(efi_input_device*device){
	efi_input_state*state=device->state;
	efi_input_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->basic=(efi_simple_text_input_protocol){
		.reset=(void*)efi_input_stub(state,EFI_INPUT_BASIC_RESET),
		.read_key_stroke=(void*)efi_input_stub(state,EFI_INPUT_BASIC_READ),
		.wait_for_key=(void*)device->wait_handles[EFI_INPUT_INTERFACE_BASIC],
	};
	backing->extended=(efi_simple_text_input_ex_protocol){
		.reset=(void*)efi_input_stub(state,EFI_INPUT_EXTENDED_RESET),
		.read_key_stroke_ex=(void*)efi_input_stub(state,EFI_INPUT_EXTENDED_READ),
		.wait_for_key_ex=(void*)device->wait_handles[EFI_INPUT_INTERFACE_EXTENDED],
		.set_state=(void*)efi_input_stub(state,EFI_INPUT_EXTENDED_SET_STATE),
		.register_key_notify=(void*)efi_input_stub(state,EFI_INPUT_EXTENDED_REGISTER_NOTIFY),
		.unregister_key_notify=(void*)efi_input_stub(state,EFI_INPUT_EXTENDED_UNREGISTER_NOTIFY),
	};
	backing->relative=(efi_simple_pointer_protocol){
		.reset=(void*)efi_input_stub(state,EFI_INPUT_RELATIVE_RESET),
		.get_state=(void*)efi_input_stub(state,EFI_INPUT_RELATIVE_GET_STATE),
		.wait_for_input=(void*)device->wait_handles[EFI_INPUT_INTERFACE_RELATIVE],
		.mode=(void*)(device->backing+offsetof(efi_input_backing,relative_mode)),
	};
	backing->absolute=(efi_absolute_pointer_protocol){
		.reset=(void*)efi_input_stub(state,EFI_INPUT_ABSOLUTE_RESET),
		.get_state=(void*)efi_input_stub(state,EFI_INPUT_ABSOLUTE_GET_STATE),
		.wait_for_input=(void*)device->wait_handles[EFI_INPUT_INTERFACE_ABSOLUTE],
		.mode=(void*)(device->backing+offsetof(efi_input_backing,absolute_mode)),
	};
	const efi_input_device_path path={
		.header={HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(efi_input_device_path)},
		.guid=EFI_INPUT_DEVICE_PATH_GUID,
		.endpoint=device->record.id,
		.bus=device->record.identity.bustype,
		.vendor=device->record.identity.vendor,
		.product=device->record.identity.product,
		.version=device->record.identity.version,
		.kind=device->record.kind,
	};
	const efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)};
	memcpy(backing->path,&path,sizeof(path));
	memcpy(backing->path+sizeof(path),&end,sizeof(end));
	efi_input_mirror(device);
}

static int prepare_events(efi_input_device*device){
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++){
		if(!device->addresses[interface])continue;
		efi_status status=efi_event_create(device->state->domain,0,0,0,0,&device->wait_handles[interface]);
		if(status!=EFI_SUCCESS)return ENOMEM;
		status=efi_event_pin(device->state->domain,device->wait_handles[interface],&device->wait_events[interface]);
		if(status!=EFI_SUCCESS)return EIO;
		status=efi_event_set_readiness(device->state->domain,device->wait_handles[interface],readiness[interface],device);
		if(status!=EFI_SUCCESS)return EIO;
	}
	return 0;
}

int efi_input_publish(efi_input_state*state,const input_record*record,efi_input_device**out){
	_Static_assert(sizeof(efi_input_backing)<=PAGE_SIZE,"EFI input protocol backing");
	efi_input_device*device=zalloc(sizeof(*device));
	if(!device)return ENOMEM;
	device->state=state;
	device->record=*record;
	mutex_init(&device->lock,"efi-input-device");
	efi_key_notifications_init(&device->notifications,state->domain);
	if(!(device->endpoint=input_endpoint_get_by_id(record->id))){
		free(device);
		return ENODEV;
	}
	int r=input_stream_subscribe(device->endpoint,EFI_INPUT_EVENT_CAPACITY,efi_input_wake,state,&device->subscription,&device->sample);
	if(r)goto fail;
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++)device->reset_sequence[interface]=device->sample.sequence;
	(void)efi_input_keyboard_initialize(device);
	efi_input_pointer_initialize(device);
	if(!device->keyboard&&!device->relative&&!device->absolute){
		r=ENOTSUP;
		goto fail;
	}
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&device->backing);
	if(status!=EFI_SUCCESS){
		r=ENOMEM;
		goto fail;
	}
	device->handle=device->backing;
	if(device->keyboard){
		device->addresses[EFI_INPUT_INTERFACE_BASIC]=device->backing+offsetof(efi_input_backing,basic);
		device->addresses[EFI_INPUT_INTERFACE_EXTENDED]=device->backing+offsetof(efi_input_backing,extended);
	}
	if(device->relative)device->addresses[EFI_INPUT_INTERFACE_RELATIVE]=device->backing+offsetof(efi_input_backing,relative);
	if(device->absolute)device->addresses[EFI_INPUT_INTERFACE_ABSOLUTE]=device->backing+offsetof(efi_input_backing,absolute);
	if((r=prepare_events(device)))goto fail;
	initialize_protocols(device);
	efi_protocol_binding pairs[5];
	unsigned count=0;
	if(device->keyboard){
		pairs[count++]=(efi_protocol_binding){gEfiSimpleTextInProtocolGuid,device->addresses[EFI_INPUT_INTERFACE_BASIC]};
		pairs[count++]=(efi_protocol_binding){gEfiSimpleTextInputExProtocolGuid,device->addresses[EFI_INPUT_INTERFACE_EXTENDED]};
	}
	if(device->relative)pairs[count++]=(efi_protocol_binding){gEfiSimplePointerProtocolGuid,device->addresses[EFI_INPUT_INTERFACE_RELATIVE]};
	if(device->absolute)pairs[count++]=(efi_protocol_binding){gEfiAbsolutePointerProtocolGuid,device->addresses[EFI_INPUT_INTERFACE_ABSOLUTE]};
	pairs[count++]=(efi_protocol_binding){gEfiDevicePathProtocolGuid,device->backing+offsetof(efi_input_backing,path)};
	status=efi_protocol_install_many(state->domain,&device->handle,pairs,count,false,true,NULL,NULL);
	if(status!=EFI_SUCCESS){
		r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
		goto fail;
	}
	__atomic_store_n(&device->present,true,__ATOMIC_RELEASE);
	list_obj_add(&state->devices,&device->node);
#ifdef CONFIG_SELFTEST
	if(device->keyboard)complete(&state->test_keyboard_ready);
#endif
	*out=device;
	return 0;
fail:
	efi_input_destroy_device(device);
	return r;
}

void efi_input_destroy_device(efi_input_device*device){
	if(!device)return;
	efi_input_state*state=device->state;
	if(device->subscription)input_stream_unsubscribe(device->subscription);
	efi_key_notifications_clear(&device->notifications);
	for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++){
		if(device->wait_handles[interface]){
			(void)efi_event_set_readiness(state->domain,device->wait_handles[interface],NULL,NULL);
			(void)efi_event_close(state->domain,device->wait_handles[interface]);
		}
		if(device->wait_events[interface])efi_event_release(state->domain,device->wait_events[interface]);
	}
	if(device->handle)efi_protocol_remove_handle(state->domain,device->handle);
	input_endpoint_put(device->endpoint);
	if(device->backing)(void)efi_domain_free_owned(state->domain,device->backing,1);
	free(device);
}
