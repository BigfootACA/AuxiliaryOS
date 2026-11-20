/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include<crc.h>

static const efi_guid console_path_guid={0x62975E3F,0xF169,0x4E9D,{0xA0,0xD6,0x63,0xF3,0x01,0x4E,0xB2,0x98}};

static void initialize_protocols(efi_console_device*device){
	efi_console_state*state=device->state;
	efi_console_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->input=(efi_simple_text_input_protocol){
		.reset=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_RESET),
		.read_key_stroke=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_READ),
		.wait_for_key=(void*)device->wait_handles[EFI_CONSOLE_WAIT_BASIC],
	};
	backing->input_ex=(efi_simple_text_input_ex_protocol){
		.reset=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_EX_RESET),
		.read_key_stroke_ex=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_EX_READ),
		.wait_for_key_ex=(void*)device->wait_handles[EFI_CONSOLE_WAIT_EXTENDED],
		.set_state=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_SET_STATE),
		.register_key_notify=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_REGISTER_NOTIFY),
		.unregister_key_notify=(void*)efi_console_stub(state,EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY),
	};
	efi_simple_text_output_protocol output={
		.reset=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_RESET),
		.output_string=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_OUTPUT),
		.test_string=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_TEST),
		.query_mode=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_QUERY_MODE),
		.set_mode=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_SET_MODE),
		.set_attribute=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_SET_ATTRIBUTE),
		.clear_screen=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_CLEAR),
		.set_cursor_position=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_POSITION),
		.enable_cursor=(void*)efi_console_stub(state,EFI_CONSOLE_TEXT_CURSOR),
		.mode=(void*)device->mode_address,
	};
	if(device->output_address)memcpy((void*)mm_phys_to_virt(device->output_address),&output,sizeof(output));
	efi_console_mirror_mode(device);
	console_device_path path={
		.header={HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(console_device_path)-sizeof(efi_device_path_protocol)},
		.guid=console_path_guid,
		.endpoint=device->record.id,
		.backend=device->record.backend_id,
		.source=device->source,
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
	};
	memcpy(backing->path,&path,sizeof(path));
	device->serial_path_offset=offsetof(console_device_path,end);
}

static int input_attach(efi_console_device*device){
	if(!device->input_address)return 0;
	for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++){
		efi_status status;
		if(!device->wait_handles[wait]){
			status=efi_event_create(device->state->domain,0,0,0,0,&device->wait_handles[wait]);
			if(status!=EFI_SUCCESS)return ENOMEM;
			status=efi_event_pin(device->state->domain,device->wait_handles[wait],&device->wait_events[wait]);
			if(status!=EFI_SUCCESS)return EIO;
		}
		status=efi_event_set_readiness(device->state->domain,device->wait_handles[wait],efi_console_input_ready,device);
		if(status!=EFI_SUCCESS)return EIO;
	}
	if(!device->keys_rx&&device->endpoint)
		return tty_rx_subscribe(device->endpoint,EFI_CONSOLE_RAW_CAPACITY,efi_console_rx_wake,device->state,&device->keys_rx);
	return 0;
}

static efi_console_device*allocate_device(efi_console_state*state,const tty_record*record,efi_console_source source){
	_Static_assert(sizeof(efi_console_backing)<=PAGE_SIZE,"console protocol backing");
	efi_console_device*device=zalloc(sizeof(*device));
	if(!device)return NULL;
	device->state=state;
	device->source=source;
	if(record){
		device->record=*record;
		device->boot_endpoint=record->id;
		if(source!=EFI_CONSOLE_SOURCE_STANDARD_INPUT||record->input){
			device->endpoint=tty_endpoint_get_by_id(record->id);
			if(!device->endpoint){
				free(device);
				errno=EAGAIN;
				return NULL;
			}
		}
	}
	mutex_init(&device->text_lock,"efi-console-text");
	mutex_init(&device->input_lock,"efi-console-input");
	mutex_init(&device->serial_lock,"efi-console-serial");
	efi_key_notifications_init(&device->notifications,state->domain);
	spinlock_init(&device->key_lock);
	device->text_mode=(efi_simple_text_output_mode){
		.max_mode=1,
		.mode=0,
		.attribute={.num=EFI_LIGHTGRAY},
		.cursor_visible=true,
	};
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&device->backing);
	if(status!=EFI_SUCCESS){
		tty_endpoint_put(device->endpoint);
		free(device);
		errno=ENOMEM;
		return NULL;
	}
	device->handle=device->backing;
	device->mode_address=device->backing+offsetof(efi_console_backing,text_mode);
	if(source==EFI_CONSOLE_SOURCE_STANDARD_INPUT||(source==EFI_CONSOLE_SOURCE_TTY&&record&&record->input)){
		device->input_address=device->backing+offsetof(efi_console_backing,input);
		device->input_ex_address=device->backing+offsetof(efi_console_backing,input_ex);
	}
	if(source==EFI_CONSOLE_SOURCE_STANDARD_OUTPUT){
		device->output_address=state->domain->tables+offsetof(efi_execution_tables,output);
		device->handle=device->output_address;
	}else if(source==EFI_CONSOLE_SOURCE_STANDARD_ERROR){
		device->output_address=state->domain->tables+offsetof(efi_execution_tables,output)+sizeof(efi_simple_text_output_protocol);
		device->handle=device->output_address;
	}else if(source==EFI_CONSOLE_SOURCE_TTY&&record&&record->output)
		device->output_address=device->backing+offsetof(efi_console_backing,output);
	int r=input_attach(device);
	if(r){
		efi_console_destroy_device(device);
		errno=r;
		return NULL;
	}
	__atomic_store_n(&device->present,true,__ATOMIC_RELEASE);
	initialize_protocols(device);
	return device;
}

static int publish_protocols(efi_console_device*device){
	efi_protocol_binding pairs[4];
	unsigned count=0;
	if(device->input_address){
		pairs[count++]=(efi_protocol_binding){gEfiSimpleTextInProtocolGuid,device->input_address};
		pairs[count++]=(efi_protocol_binding){gEfiSimpleTextInputExProtocolGuid,device->input_ex_address};
	}
	if(device->output_address&&device->source==EFI_CONSOLE_SOURCE_TTY)
		pairs[count++]=(efi_protocol_binding){gEfiSimpleTextOutProtocolGuid,device->output_address};
	pairs[count++]=(efi_protocol_binding){gEfiDevicePathProtocolGuid,device->backing+offsetof(efi_console_backing,path)};
	efi_status status=efi_protocol_install_many(device->state->domain,&device->handle,pairs,count,false,true,NULL,NULL);
	return status==EFI_SUCCESS?0:status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

int efi_console_publish_device(efi_console_state*state,const tty_record*record,efi_console_device**output){
	efi_console_device*device=allocate_device(state,record,EFI_CONSOLE_SOURCE_TTY);
	if(!device)return errno?:ENOMEM;
	int r=publish_protocols(device);
	if(r){
		efi_console_destroy_device(device);
		return r;
	}
	list_obj_add(&state->devices,&device->node);
	*output=device;
	return 0;
}

static int standard_device(efi_console_state*state,const tty_record*record,efi_console_source source,efi_console_device**output){
	efi_console_device*device=allocate_device(state,record,source);
	if(!device)return errno?:ENOMEM;
	int r=publish_protocols(device);
	if(r){
		efi_console_destroy_device(device);
		return r;
	}
	list_obj_add(&state->devices,&device->node);
	*output=device;
	return 0;
}

int efi_console_prepare_standard(efi_console_state*state,const tty_record*record){
	int r=0;
	if(!state->standard_output)r=standard_device(state,record,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,&state->standard_output);
	if(!r&&!state->standard_error)r=standard_device(state,record,EFI_CONSOLE_SOURCE_STANDARD_ERROR,&state->standard_error);
	if(!r&&!state->standard_input)
		r=standard_device(state,record,EFI_CONSOLE_SOURCE_STANDARD_INPUT,&state->standard_input);
	if(r)return r;
	mutex_lock_uninterruptible(&state->domain->lock);
	efi_execution_tables*tables=(void*)mm_phys_to_virt(state->domain->tables);
	if(state->standard_input){
		tables->system.con_stdin=(void*)state->standard_input->input_address;
		tables->system.con_stdin_handle=(void*)state->standard_input->handle;
	}
	tables->system.header.crc32=0;
	tables->system.header.crc32=crc32(&tables->system,sizeof(tables->system));
	mutex_unlock(&state->domain->lock);
	state->standard_ready=true;
	return 0;
}

void efi_console_destroy_device(efi_console_device*device){
	if(!device)return;
	efi_console_state*state=device->state;
	if(device->keys_rx)tty_rx_unsubscribe(device->keys_rx);
	if(device->serial_rx)tty_rx_unsubscribe(device->serial_rx);
	file_unref(device->stream);
	free(device->serial_loop);
	efi_console_notifications_clear(device);
	for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++){
		if(device->wait_handles[wait]){
			(void)efi_event_set_readiness(state->domain,device->wait_handles[wait],NULL,NULL);
			(void)efi_event_close(state->domain,device->wait_handles[wait]);
		}
		if(device->wait_events[wait])efi_event_release(state->domain,device->wait_events[wait]);
	}
	if(device->source==EFI_CONSOLE_SOURCE_TTY||device->source==EFI_CONSOLE_SOURCE_STANDARD_INPUT)
		efi_protocol_remove_handle(state->domain,device->handle);
	else if(device->handle)(void)efi_protocol_modify(state->domain,device->handle,&gEfiDevicePathProtocolGuid,0,0,true);
	tty_endpoint_put(device->endpoint);
	if(device->backing)(void)efi_domain_free_owned(state->domain,device->backing,1);
	free(device);
}

/*
 * Rebind a prepared standard console to another port. The caller holds the
 * provider devices lock; endpoint readers and writers additionally serialize
 * on the text and input locks. The endpoint reference is consumed, the
 * target record replaces the visible identity, and the vendor device path
 * updates endpoint and backend together so the protocol handles keep naming
 * the port they now route to. A fresh input stream starts empty; a failed
 * subscription leaves the previous stream untouched.
 */
int efi_console_rebind_standard(efi_console_device*device,tty_endpoint*endpoint,uint64_t bound,const tty_record*target){
	efi_console_state*state=device->state;
	switch(device->source){
		case EFI_CONSOLE_SOURCE_STANDARD_INPUT:{
			tty_rx_subscription*keys_rx=NULL;
			int r=tty_rx_subscribe(endpoint,EFI_CONSOLE_RAW_CAPACITY,efi_console_rx_wake,state,&keys_rx);
			if(r){
				tty_endpoint_put(endpoint);
				return r;
			}
			if(device->keys_rx)tty_rx_unsubscribe(device->keys_rx);
			device->keys_rx=keys_rx;
			mutex_lock_uninterruptible(&device->input_lock);
			spinlock_lock(&device->key_lock);
			efi_terminal_key_reset(&device->decoder);
			device->key_head=0;
			device->rx_dropped=0;
			__atomic_store_n(&device->key_count,0,__ATOMIC_RELEASE);
			__atomic_store_n(&device->input_error,false,__ATOMIC_RELEASE);
			spinlock_unlock(&device->key_lock);
			mutex_unlock(&device->input_lock);
			tty_endpoint*previous=device->endpoint;
			device->endpoint=endpoint;
			tty_endpoint_put(previous);
			__atomic_store_n(&device->present,true,__ATOMIC_RELEASE);
			break;
		}
		case EFI_CONSOLE_SOURCE_STANDARD_OUTPUT:case EFI_CONSOLE_SOURCE_STANDARD_ERROR:
			mutex_lock_uninterruptible(&device->text_lock);
			tty_endpoint_put(device->endpoint);
			device->endpoint=endpoint;
			mutex_unlock(&device->text_lock);
			break;
		default:
			tty_endpoint_put(endpoint);
			return EINVAL;
	}
	efi_console_backing*backing=(void*)mm_phys_to_virt(device->backing);
	console_device_path path;
	memcpy(&path,backing->path,sizeof(path));
	path.endpoint=target->id;
	path.backend=target->backend_id;
	memcpy(backing->path,&path,sizeof(path));
	device->record=*target;
	device->bound_endpoint=bound;
	if(device->source==EFI_CONSOLE_SOURCE_STANDARD_INPUT)efi_console_rx_wake(state);
	for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)
		if(device->wait_events[wait])(void)efi_event_signal_pin(state->domain,device->wait_events[wait]);
	return 0;
}
