/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include"../discovery.h"

static efi_input_device*find_device(efi_input_state*state,uint64_t id){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(device->record.id==id)return device;
	}
	return NULL;
}

static int refresh_input(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)domain;
	(void)kind;
	efi_input_state*state=data;
	uint64_t generation=input_inventory_generation();
	if(generation==state->inventory_generation)return efi_input_worker_start_refresh(state);
	size_t written=0,total=0;
	int r=input_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return r;
	if(total>EFI_INPUT_DEVICE_LIMIT)return ENOSPC;
	input_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(total&&!records)return ENOMEM;
	r=input_inventory_snapshot(records,total,&written,&total);
	if(r||written<total){
		free(records);
		return r==ENOSPC?EAGAIN:r?:EAGAIN;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	for(size_t i=0;!r&&i<written;i++){
		if(!records[i].connected)continue;
		efi_input_device*device=find_device(state,records[i].id);
		if(device)continue;
		r=efi_input_publish(state,&records[i],&device);
		if(r==ENOTSUP)r=0;
		if(r==ENODEV)r=EAGAIN;
	}
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		bool found=false;
		for(size_t i=0;i<written;i++)if(records[i].id==device->record.id&&records[i].connected)found=true;
		if(found||!device->present)continue;
		mutex_lock_uninterruptible(&device->lock);
		efi_input_mark_removed(device);
		mutex_unlock(&device->lock);
	}
	if(!r)state->inventory_generation=generation;
	mutex_unlock(&state->devices_lock);
	free(records);
	if(!r)r=efi_input_worker_start_refresh(state);
	return r;
}

static efi_input_interface method_interface(efi_input_method method){
	if(method<=EFI_INPUT_BASIC_READ)return EFI_INPUT_INTERFACE_BASIC;
	if(method<=EFI_INPUT_EXTENDED_UNREGISTER_NOTIFY)return EFI_INPUT_INTERFACE_EXTENDED;
	if(method<=EFI_INPUT_RELATIVE_GET_STATE)return EFI_INPUT_INTERFACE_RELATIVE;
	return EFI_INPUT_INTERFACE_ABSOLUTE;
}

static efi_status invoke_input(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_input_state*state=data;
	if(method>=EFI_INPUT_METHOD_COUNT)return EFI_UNSUPPORTED;
	efi_input_interface interface=method_interface((efi_input_method)method);
	efi_input_device*found=NULL;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(device->addresses[interface]&&device->addresses[interface]==args[0]){
			found=device;
			break;
		}
	}
	mutex_unlock(&state->devices_lock);
	if(!found)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&found->lock);
	efi_input_process(found);
	efi_status status=EFI_DEVICE_ERROR;
	if(found->present&&efi_event_live(state->domain)){
		if(interface==EFI_INPUT_INTERFACE_BASIC||interface==EFI_INPUT_INTERFACE_EXTENDED)
			status=efi_input_keyboard(found,(efi_input_method)method,args);
		else status=efi_input_pointer(found,(efi_input_method)method,args);
	}
	efi_input_mirror(found);
	mutex_unlock(&found->lock);
	return status;
}

bool efi_input_keyboard_present(efi_input_state*state){
	if(!state)return false;
	bool present=false;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(__atomic_load_n(&device->keyboard,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&device->present,__ATOMIC_ACQUIRE)){
			present=true;
			break;
		}
	}
	mutex_unlock(&state->devices_lock);
	return present;
}

static int create_input(efi_domain*domain,void**output){
	efi_input_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	mutex_init(&state->devices_lock,"efi-input-devices");
	spinlock_init(&state->worker_lock);
	state->worker_wait=(wait_queue)wait_queue_initiator("efi-input-worker");
#ifdef CONFIG_SELFTEST
	completion_init(&state->test_keyboard_ready,"efi-input-keyboard-ready");
#endif
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_INPUT,EFI_INPUT_METHOD_COUNT,&state->stubs);
	if(status!=EFI_SUCCESS){
		free(state);
		return ENOMEM;
	}
	state->inventory_generation=UINT64_MAX;
	*output=state;
	return 0;
}

static void quiesce_input(efi_domain*domain,void*data){
	(void)domain;
	efi_input_state*state=data;
	efi_input_worker_stop(state);
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(device->subscription){
			input_stream_unsubscribe(device->subscription);
			device->subscription=NULL;
		}
		efi_key_notifications_clear(&device->notifications);
		for(efi_input_interface interface=0;interface<EFI_INPUT_INTERFACE_COUNT;interface++)if(device->wait_handles[interface])
			(void)efi_event_set_readiness(state->domain,device->wait_handles[interface],NULL,NULL);
	}
	mutex_unlock(&state->devices_lock);
}

static void destroy_input(efi_domain*domain,void*data){
	efi_input_state*state=data;
	quiesce_input(domain,data);
	while(state->devices){
		container_val(device,list_first(state->devices),efi_input_device,node);
		list_obj_strip(&state->devices,&device->node);
		efi_input_destroy_device(device);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static void remove_image(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_input_state*state=data;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		efi_key_notifications_remove_image(&device->notifications,image);
	}
	mutex_unlock(&state->devices_lock);
}

static unsigned input_argument_count(unsigned method){
	if(method>=EFI_INPUT_METHOD_COUNT)return 0;
	if(method==EFI_INPUT_EXTENDED_REGISTER_NOTIFY)return 4;
	return 2;
}

static const efi_provider_ops input_provider={
	.type=EFI_PROVIDER_INPUT,
	.dependencies=EFI_PROVIDER_DEPEND_CONSOLE,
	.create=create_input,
	.refresh=refresh_input,
	.destroy=destroy_input,
	.quiesce=quiesce_input,
	.image_remove=remove_image,
	.argument_count=input_argument_count,
	.invoke=invoke_input,
};

REGISTER_EFI_PROVIDER(input_provider);

static void input_changed(uint64_t generation){
	(void)generation;
	efi_provider_discovery_changed();
}

REGISTER_INPUT_OBSERVER(efi_input,input_changed);
