/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"

static bool mode_info(const display_mode*mode,efi_graphics_output_mode_information*info,size_t*size){
	if(!mode->width||!mode->height||mode->width>UINT32_MAX||mode->height>UINT32_MAX||mode->width>SIZE_MAX/4)return false;
	size_t stride=mode->width*4;
	if(mode->height>SIZE_MAX/stride)return false;
	*size=stride*mode->height;
	*info=(efi_graphics_output_mode_information){
		.width=(uint32_t)mode->width,
		.height=(uint32_t)mode->height,
		.format=PIXEL_BGRA8888,
		.scan=(uint32_t)mode->width,
	};
	return true;
}

static efi_status query_mode(efi_display_state*state,efi_display_device*device,const uint64_t*args){
	if(args[1]>=device->record.mode_count||!efi_service_protocol_output(state->domain->mm,args[2],sizeof(uintn_t))||
		!efi_service_protocol_output(state->domain->mm,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	display_mode mode;
	efi_graphics_output_mode_information info;
	size_t ignored;
	if(display_endpoint_mode_get(device->endpoint,args[1],&mode)||!mode_info(&mode,&info,&ignored))return EFI_DEVICE_ERROR;
	if(!device->linear_framebuffer)info.format=PIXEL_BLT_ONLY;
	uintn_t buffer=0,size=sizeof(info);
	efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,sizeof(info),&buffer);
	if(status!=EFI_SUCCESS)return status;
	if(mm_copy_to_user(state->domain->mm,buffer,&info,sizeof(info))||mm_copy_to_user(state->domain->mm,args[2],&size,sizeof(size))||
		mm_copy_to_user(state->domain->mm,args[3],&buffer,sizeof(buffer))){
		(void)efi_domain_free_pool(state->domain,buffer);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status prepare_mode(efi_display_state*state,efi_display_device*device,size_t index,bool foreground){
	if(index>=device->record.mode_count)return EFI_UNSUPPORTED;
	display_mode mode;
	efi_graphics_output_mode_information info;
	size_t size=0,maximum=0;
	if(display_endpoint_mode_get(device->endpoint,index,&mode)||!mode_info(&mode,&info,&size))return EFI_UNSUPPORTED;
	if(!device->linear_framebuffer)info.format=PIXEL_BLT_ONLY;
	for(size_t i=0;i<device->record.mode_count;i++){
		display_mode item;
		efi_graphics_output_mode_information ignored;
		size_t bytes;
		if(display_endpoint_mode_get(device->endpoint,i,&item)||!mode_info(&item,&ignored,&bytes))return EFI_UNSUPPORTED;
		maximum=MAX(maximum,bytes);
	}
	if(!device->region){
		/* A published buffer outlives Boot Services and is mapped by the OS as
		 * a device buffer. LoaderData would let its page allocator reuse it. */
		efi_memory_type type=device->linear_framebuffer?efi_reserved_memory_type:efi_loader_data;
		/* Scanout engines often fetch through 32-bit addresses only. */
		efi_status status=device->native_framebuffer?
			efi_domain_allocate_region_below(state->domain,type,maximum,VM_READ|VM_WRITE,UINT32_MAX,&device->region):
			efi_domain_allocate_region(state->domain,type,maximum,VM_READ|VM_WRITE,&device->region);
		if(status!=EFI_SUCCESS)return status;
	}
	if(!device->shadow&&!(device->shadow=malloc(maximum)))return EFI_OUT_OF_RESOURCES;
	display_surface*surface=NULL;
	void*pixels=mm_pinned_data(device->region->memory);
	uint64_t deadline=efi_display_busy_deadline();
	int r;
	do r=display_surface_create(
		device->endpoint,pixels,mm_pinned_size(device->region->memory),mode.width,mode.height,mode.width*4,FORMAT_BGRA8888,&surface
	);
	while(efi_display_busy_retry(r,deadline));
	if(r)return r==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_DEVICE_ERROR;
	display_record previous;
	(void)display_endpoint_record_get(device->endpoint,&previous);
	if(foreground)do{
		r=display_endpoint_mode_set(device->endpoint,index);
		if(!r)r=display_surface_activate(surface);
	}while(efi_display_busy_retry(r,deadline));
	if(r){
		(void)display_endpoint_mode_set(device->endpoint,previous.current_mode);
		while(display_surface_destroy(surface)==EBUSY)task_yield();
		return EFI_DEVICE_ERROR;
	}
	display_surface*old=device->surface;
	device->surface=surface;
	device->current=index;
	device->info=info;
	device->size=size;
	(void)screen_init(&device->pixels,pixels,mm_pinned_size(device->region->memory),mode.width,mode.height,mode.width*4,FORMAT_BGRA8888);
	memset(pixels,0,size);
	memset(device->shadow,0,size);
	if(old)while(display_surface_destroy(old)==EBUSY)task_yield();
	area full={{0,0},{mode.width,mode.height}};
	if(foreground)do r=display_surface_refresh(surface,&full);
	while(efi_display_busy_retry(r,deadline));
	if(!r&&foreground)r=efi_display_worker_start(state);
	return r?EFI_DEVICE_ERROR:EFI_SUCCESS;
}

efi_status efi_display_initialize(efi_display_state*state,efi_display_device*device){
	return prepare_mode(state,device,device->record.current_mode,false);
}

efi_status efi_display_mode(efi_display_state*state,efi_display_device*device,efi_display_method method,const uint64_t*args){
	if(method==EFI_DISPLAY_QUERY_MODE)return query_mode(state,device,args);
	return prepare_mode(state,device,args[1],true);
}
