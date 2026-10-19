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
	unsigned stopped=0;
	display_record boot={0};
	mutex_lock_uninterruptible(&state->devices_lock);
	/* A UEFI-booted OS inherits one boot display: the first GOP its loader
	 * finds. Any other scanout would read memory that OS owns and maps for
	 * no one, so the host's handoff stops it. */
	for(list*l=list_first(state->devices);l&&!error;l=list_next(l)){
		container_val(device,l,efi_display_device,node);
		if(!device->present||!device->surface||!device->native_framebuffer)continue;
		if(handoff->displays){
			stopped++;
			continue;
		}
		mutex_lock_uninterruptible(&device->lock);
		(void)display_endpoint_record_get(device->endpoint,&boot);
		efi_display_handoff_record*record=zalloc(sizeof(*record));
		if(!record)error=ENOMEM;
		else{
			display_handoff_frame frame={.memory=device->region->memory};
			error=display_endpoint_mode_get(device->endpoint,device->current,&frame.mode);
			if(!error){
				frame.mode.buffer_length=device->size;
				frame.mode.stride=(size_t)device->info.scan*4U;
				frame.mode.format=FORMAT_BGRA8888;
				error=display_handoff_prepare(device->endpoint,&frame,&record->display);
			}
			if(!error)list_obj_add(&handoff->displays,&record->node);
			else free(record);
		}
		mutex_unlock(&device->lock);
	}
	mutex_unlock(&state->devices_lock);
	if(!error&&handoff->displays)log_info(
		"EFI Runtime %"FMT_U64" handoff: boot display %s, %u other display%s disabled",
		domain->id,boot.device_id[0]?boot.device_id:"(unnamed)",stopped,stopped==1?"":"s"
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
	while(handoff->displays){
		container_val(record,list_first(handoff->displays),efi_display_handoff_record,node);
		int error=display_handoff_release(record->display);
		if(error){
			/* The endpoint retains its own memory pin and recovery token;
			 * failed firmware cannot strand the complete EFI Runtime. */
			display_handoff_abandon(record->display);
			log_warn("EFI Runtime %"FMT_U64" display rollback retained for device recovery: %s",domain->id,strerror(error));
		}
		list_obj_strip(&handoff->displays,&record->node);
		free(record);
	}
	free(handoff);
	return 0;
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
