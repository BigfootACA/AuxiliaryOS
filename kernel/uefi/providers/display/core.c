/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"
#include"../discovery.h"

#define EFI_DISPLAY_FOREGROUND_TIMEOUT_MS 1000U

static efi_display_device*find_id(efi_display_state*state,uint64_t id){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(device->record.id==id)return device;
	}
	return NULL;
}

static int refresh_edid(efi_display_state*state){
	int r=0;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l&&!r;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(!device->present)continue;
		mutex_lock_uninterruptible(&device->lock);
		r=efi_display_override_poll(state,device);
		if(!r){
			efi_status status=efi_display_edid_refresh(state,device);
			if(status!=EFI_SUCCESS)r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EAGAIN;
		}
		mutex_unlock(&device->lock);
	}
	mutex_unlock(&state->devices_lock);
	return r;
}

static int refresh_display(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	(void)domain;
	(void)kind;
	efi_display_state*state=data;
	uint64_t generation=display_inventory_generation();
	if(state->generation==generation)return refresh_edid(state);
	size_t written=0,total=0;
	int r=display_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return r;
	display_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(total&&!records)return ENOMEM;
	r=display_inventory_snapshot(records,total,&written,&total);
	if(r){
		free(records);
		return r==ENOSPC?EAGAIN:r;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	for(size_t i=0;!r&&i<written;i++)if(!find_id(state,records[i].id)){
		efi_display_device*device;
		r=efi_display_publish(state,&records[i],&device);
		if(r==ENOTSUP)r=0;
		if(r==ENODEV)r=EAGAIN;
	}
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		display_record record;
		if(display_endpoint_record_get(device->endpoint,&record)||!record.connected){
			mutex_lock_uninterruptible(&device->lock);
			device->present=false;
			efi_display_override_cancel(state,device);
			efi_protocol_remove_handle(state->domain,device->handle);
			mutex_unlock(&device->lock);
		}
	}
	if(!r)state->generation=generation;
	mutex_unlock(&state->devices_lock);
	free(records);
	if(r)return r;
	return refresh_edid(state);
}

static efi_status invoke_display(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	if(method>=EFI_DISPLAY_METHOD_COUNT)return EFI_UNSUPPORTED;
	efi_display_state*state=data;
	if(method==EFI_DISPLAY_GET_EDID)return efi_display_edid_override(state,args);
	efi_display_device*found=NULL;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(device->backing+offsetof(efi_display_backing,protocol)==args[0])found=device;
	}
	mutex_unlock(&state->devices_lock);
	if(!found)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&found->lock);
	display_record record;
	efi_status status=EFI_DEVICE_ERROR;
	if(found->present&&!display_endpoint_record_get(found->endpoint,&record)&&record.connected){
		if(method==EFI_DISPLAY_BLT)status=efi_display_blt(state,found,args);
		else status=efi_display_mode(state,found,(efi_display_method)method,args);
	}
	efi_display_mirror(found);
	mutex_unlock(&found->lock);
	return status;
}

static unsigned argument_count(unsigned method){
	switch(method){
		case EFI_DISPLAY_QUERY_MODE:return 4;
		case EFI_DISPLAY_SET_MODE:return 2;
		case EFI_DISPLAY_BLT:return 10;
		case EFI_DISPLAY_GET_EDID:return 5;
		default:return 0;
	}
}

static int create_display(efi_domain*domain,void**out){
	efi_display_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->generation=UINT64_MAX;
	mutex_init(&state->devices_lock,"efi-display-devices");
	spinlock_init(&state->worker_lock);
	state->worker_wait=(wait_queue)wait_queue_initiator("efi-display-refresh");
	if(efi_provider_stubs_create(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_METHOD_COUNT,&state->stubs)!=EFI_SUCCESS){
		free(state);
		return ENOMEM;
	}
	*out=state;
	return 0;
}

static void quiesce_display(efi_domain*domain,void*data){
	(void)domain;
	efi_display_state*state=data;
	efi_display_worker_stop(state);
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		efi_display_override_cancel(state,device);
		while(efi_display_quiesce_device(device)==EBUSY)task_yield();
	}
	mutex_unlock(&state->devices_lock);
}

static void destroy_display(efi_domain*domain,void*data){
	efi_display_state*state=data;
	quiesce_display(domain,state);
	while(state->devices){
		container_val(device,list_first(state->devices),efi_display_device,node);
		list_obj_strip(&state->devices,&device->node);
		efi_display_destroy_device(state,device);
	}
	efi_display_edid_destroy(state);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

uint64_t efi_display_busy_deadline(void){
	return timer_read_milliseconds()+EFI_DISPLAY_FOREGROUND_TIMEOUT_MS;
}

bool efi_display_busy_retry(int r,uint64_t deadline){
	if((r!=EBUSY&&r!=EAGAIN)||timer_read_milliseconds()>=deadline)return false;
	task_msleep(1);
	return true;
}

static int foreground_present(efi_domain*domain,efi_display_device*device){
	area full={{0,0},{device->pixels.width,device->pixels.height}};
	uint64_t deadline=efi_display_busy_deadline();
	int r;
	/* Composition can still own the backend after the App attaches.
	 * Yield while retaining this provider/device lifetime; success must
	 * activate and present the surface before starting its refresh worker. */
	do{
		if(!efi_event_live(domain))return ECANCELED;
		r=display_endpoint_mode_set(device->endpoint,device->current);
		if(!r)r=display_surface_activate(device->surface);
		if(!r)r=display_surface_refresh(device->surface,&full);
	}while(efi_display_busy_retry(r,deadline));
	return r==EBUSY||r==EAGAIN?ETIMEDOUT:r;
}

static int foreground_display(efi_domain*domain,void*data){
	efi_display_state*state=data;
	int r=0;
	bool activated=false;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		mutex_lock_uninterruptible(&device->lock);
		display_record record;
		if(device->present&&device->surface&&!display_endpoint_record_get(device->endpoint,&record)&&record.connected){
			int result=foreground_present(domain,device);
			if(!result)activated=true;
			else if(!r)r=result;
		}
		mutex_unlock(&device->lock);
	}
	mutex_unlock(&state->devices_lock);
	if(activated){
		int worker=efi_display_worker_start(state);
		if(!r)r=worker;
	}
	return r;
}

static const efi_provider_ops display_provider={
	.type=EFI_PROVIDER_DISPLAY,
	.create=create_display,
	.refresh=refresh_display,
	.quiesce=quiesce_display,
	.destroy=destroy_display,
	.argument_count=argument_count,
	.invoke=invoke_display,
	.foreground=foreground_display,
	.handoff=&efi_display_handoff_ops,
};

REGISTER_EFI_PROVIDER(display_provider);

static void display_changed(uint64_t generation){
	(void)generation;
	efi_provider_discovery_changed();
}

REGISTER_DISPLAY_OBSERVER(efi_display,display_changed);

static void protocol_changed(efi_domain*domain,const efi_guid*guid){
	if(guid&&memcmp(guid,&gEfiEdidOverrideProtocolGuid,sizeof(*guid)))return;
	efi_display_override_changed();
	efi_provider_discovery_schedule(domain);
}

REGISTER_EFI_PROTOCOL_OBSERVER(efi_display,protocol_changed);
