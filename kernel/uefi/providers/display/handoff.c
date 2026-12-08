/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"

typedef struct efi_display_handoff_record{
	list node;
	display_handoff*display;
}efi_display_handoff_record;

typedef struct efi_display_handoff{
	list*displays;
}efi_display_handoff;

static int prepare(efi_domain*domain,void*data,void**out){
	efi_display_state*state=data;
	efi_display_handoff*handoff=zalloc(sizeof(*handoff));
	if(!handoff)return ENOMEM;
	*out=handoff;
	int error=0;
	unsigned prepared=0,unsupported=0;
	char first[sizeof(((display_record){0}).device_id)]={0};
	mutex_lock_uninterruptible(&state->devices_lock);
	/* Retain every native scanout. The loader may select any GOP, while a
	 * scratch scanout is retired by its backend's device handoff. */
	for(list*l=list_first(state->devices);l&&!error;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(!device->present||!device->surface||!device->native_framebuffer)continue;
		mutex_lock_uninterruptible(&device->lock);
		display_record boot_record={0};
		(void)display_endpoint_record_get(device->endpoint,&boot_record);
		efi_display_handoff_record*handoff_record=zalloc(sizeof(*handoff_record));
		if(!handoff_record)error=ENOMEM;
		else{
			display_handoff_frame frame={.memory=device->region->memory};
			error=display_endpoint_mode_get(device->endpoint,device->current,&frame.mode);
			if(!error){
				frame.mode.buffer_length=device->size;
				frame.mode.stride=(size_t)device->info.scan*4U;
				frame.mode.format=FORMAT_BGRA8888;
				error=display_handoff_prepare(device->endpoint,&frame,&handoff_record->display);
			}
			if(!error){
				list_obj_add(&handoff->displays,&handoff_record->node);
				if(!first[0])strlcpy(first,boot_record.device_id,sizeof(first));
				prepared++;
			}else free(handoff_record);
		}
		mutex_unlock(&device->lock);
	}
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(device->present&&device->surface&&!device->native_framebuffer)unsupported++;
	}
	mutex_unlock(&state->devices_lock);
	if(!error&&prepared)log_info(
		"EFI Runtime %"FMT_U64" handoff: %u native scanout%s, boot display %s, %u scratch scanout%s retired by devices",
		domain->id,prepared,prepared==1?"":"s",first[0]?first:"(unnamed)",
		unsupported,unsupported==1?"":"s"
	);
	return error;
}

static int drain(efi_domain*domain,void*state,void*prepared){
	(void)domain;
	(void)state;
	efi_display_handoff*handoff=prepared;
	if(!handoff)return EINVAL;
	for(list*l=list_first(handoff->displays);l;l=list_next(l)){
		container_val(record,l,efi_display_handoff_record,node);
		int error=display_handoff_drain(record->display);
		if(error)return error;
	}
	return 0;
}

static int rollback(efi_domain*domain,void*state,void*prepared){
	(void)domain;
	(void)state;
	efi_display_handoff*handoff=prepared;
	if(!handoff)return 0;
	int error=0;
	for(list*l=list_last(handoff->displays);l;l=list_prev(l)){
		container_val(record,l,efi_display_handoff_record,node);
		int result=display_handoff_rollback(record->display);
		if(result&&!error)error=result;
	}
	return error;
}

static int release(efi_domain*domain,void*state,void*prepared){
	(void)state;
	efi_display_handoff*handoff=prepared;
	if(!handoff)return 0;
	int first_error = 0;
	while(handoff->displays){
		container_val(record,list_first(handoff->displays),efi_display_handoff_record,node);
		int error=display_handoff_release(record->display);
		if(error){
			if (!first_error)
				first_error = error;
			/* The endpoint retains its own memory pin and recovery token;
			 * failed firmware cannot strand the complete EFI Runtime. */
			display_handoff_abandon(record->display);
			log_warn("EFI Runtime %"FMT_U64" display rollback retained for device recovery: %s",domain->id,strerror(error));
		}
		list_obj_strip(&handoff->displays,&record->node);
		free(record);
	}
	free(handoff);
	return first_error;
}

static int commit(efi_domain*domain,void*state,void*prepared){
	(void)domain;
	(void)state;
	efi_display_handoff*handoff=prepared;
	if(!handoff)return EINVAL;
	for(list*l=list_first(handoff->displays);l;l=list_next(l)){
		container_val(record,l,efi_display_handoff_record,node);
		int error=display_handoff_commit(record->display);
		if(error)return error;
	}
	return 0;
}

const efi_provider_handoff_ops efi_display_handoff_ops={
	.prepare=prepare,
	.drain=drain,
	.rollback=rollback,
	.release=release,
	.commit=commit,
};
