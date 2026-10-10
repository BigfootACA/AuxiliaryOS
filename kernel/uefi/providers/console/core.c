/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include"../discovery.h"
#include"../../domain/notification-call.h"
#include<kernel/tty/tty.h>

static efi_console_device*find_device(efi_console_state*state,uint64_t id){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->source==EFI_CONSOLE_SOURCE_TTY&&device->record.id==id)return device;
	}
	return NULL;
}

static int refresh_console(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)domain;
	(void)kind;
	efi_console_state*state=data;
	uint64_t generation=tty_inventory_generation();
	if(generation==state->inventory_generation&&state->standard_ready&&!state->serial_pending)return efi_console_worker_start(state);
	size_t written=0,total=0;
	int r=tty_inventory_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total>EFI_CONSOLE_DEVICE_LIMIT)return ENOSPC;
	tty_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(total&&!records)return ENOMEM;
	if((r=tty_inventory_snapshot(records,total,&written,&total))||written<total){
		free(records);
		return r?:EAGAIN;
	}
	const tty_record*console=NULL;
	for(size_t i=0;i<written;i++)if(records[i].connected&&records[i].console){
		console=&records[i];
		break;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	bool serial_pending=false;
	if(!state->standard_ready)r=efi_console_prepare_standard(state,console);
	for(size_t i=0;!r&&i<written;i++){
		if(!records[i].connected)continue;
		efi_console_device*device=find_device(state,records[i].id);
		if(!device)r=efi_console_publish_device(state,&records[i],&device);
		if(!r){
			int serial=efi_console_serial_publish(device);
			if(serial==EAGAIN||serial==EBUSY||serial==EPROBE_DEFER||serial==ENODATA)serial_pending=true;
			else if(serial){
				if(serial!=device->serial_error)log_warn("EFI SerialIo %s: %s",device->record.name,strerror(serial));
			}
			device->serial_error=serial;
		}
	}
	for(list*l=list_first(state->devices);!r&&l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->source!=EFI_CONSOLE_SOURCE_TTY||!device->present)continue;
		bool found=false;
		for(size_t i=0;i<written;i++)if(records[i].id==device->record.id&&records[i].connected)found=true;
		if(found)continue;
		__atomic_store_n(&device->present,false,__ATOMIC_RELEASE);
		__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
		efi_protocol_remove_handle(state->domain,device->handle);
		for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)if(device->wait_events[wait])
			(void)efi_event_signal_pin(state->domain,device->wait_events[wait]);
	}
	if(!r)state->inventory_generation=generation;
	state->serial_pending=serial_pending;
	mutex_unlock(&state->devices_lock);
	free(records);
	if(!r)r=efi_console_worker_start(state);
	return r?:serial_pending?EAGAIN:0;
}

static bool interface_matches(efi_console_device*device,efi_console_method method,uintn_t address){
	if(method<=EFI_CONSOLE_TEXT_CURSOR)return device->output_address&&address==device->output_address;
	if(method<=EFI_CONSOLE_INPUT_READ)return device->input_address&&address==device->input_address;
	if(method<=EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY)return device->input_ex_address&&address==device->input_ex_address;
	return device->serial_supported&&device->serial_address&&address==device->serial_address;
}

static efi_status invoke_console(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_console_state*state=data;
	if(method>=EFI_CONSOLE_METHOD_COUNT)return EFI_UNSUPPORTED;
	efi_console_device*found=NULL;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(!interface_matches(device,(efi_console_method)method,args[0]))continue;
		found=device;
		break;
	}
	mutex_unlock(&state->devices_lock);
	if(!found)return EFI_INVALID_PARAMETER;
	if(method<=EFI_CONSOLE_TEXT_CURSOR)return efi_console_text(found,(efi_console_method)method,args);
	if(method<=EFI_CONSOLE_INPUT_UNREGISTER_NOTIFY)return efi_console_input(found,(efi_console_method)method,args);
	return efi_console_serial(found,(efi_console_method)method,args);
}

static int create_console(efi_domain*domain,void**output){
	int r=tty_init();
	if(r&&r!=ENODEV)return r;
	efi_console_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	mutex_init(&state->devices_lock,"efi-console-devices");
	spinlock_init(&state->worker_lock);
	state->worker_wait=(wait_queue)wait_queue_initiator("efi-console-input");
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_CONSOLE,EFI_CONSOLE_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS){
		free(state);
		return ENOMEM;
	}
	*output=state;
	return 0;
}

static void quiesce_console(efi_domain*domain,void*data){
	(void)domain;
	efi_console_state*state=data;
	efi_console_worker_stop(state);
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->keys_rx){
			tty_rx_unsubscribe(device->keys_rx);
			device->keys_rx=NULL;
		}
		if(device->serial_rx){
			tty_rx_unsubscribe(device->serial_rx);
			device->serial_rx=NULL;
		}
		efi_console_notifications_clear(device);
		for(efi_console_wait_kind wait=0;wait<EFI_CONSOLE_WAIT_COUNT;wait++)if(device->wait_handles[wait])
			(void)efi_event_set_readiness(state->domain,device->wait_handles[wait],NULL,NULL);
	}
	mutex_unlock(&state->devices_lock);
}

static void destroy_console(efi_domain*domain,void*data){
	efi_console_state*state=data;
	quiesce_console(domain,data);
	while(state->devices){
		container_val(device,list_first(state->devices),efi_console_device,node);
		list_obj_strip(&state->devices,&device->node);
		efi_console_destroy_device(device);
	}
	(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static void remove_image(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_console_state*state=data;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		mutex_lock_uninterruptible(&device->notify_lock);
		for(list*n=list_first(device->key_notifications);n;n=list_next(n)){
			container_val(registration,n,efi_console_key_notification,node);
			if(!registration->registered||registration->image!=image)continue;
			registration->registered=false;
			efi_notification_call_cancel(state->domain,registration->handle);
			efi_image_unref(registration->image);
			registration->image=NULL;
			device->notification_count--;
		}
		mutex_unlock(&device->notify_lock);
	}
	mutex_unlock(&state->devices_lock);
}

static const efi_provider_ops console_provider={
	.type=EFI_PROVIDER_CONSOLE,
	.create=create_console,
	.refresh=refresh_console,
	.destroy=destroy_console,
	.quiesce=quiesce_console,
	.image_remove=remove_image,
	.invoke=invoke_console,
};

REGISTER_EFI_PROVIDER(console_provider);

static void tty_changed(uint64_t generation){
	(void)generation;
	efi_provider_discovery_changed();
}

REGISTER_TTY_OBSERVER(efi_console,tty_changed);
