/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"
#include<kernel/core/cmdline.h>

static bool framebuffer_mirror;

/* Some loaders write FrameBufferBase without checking PixelBltOnly. */
REGISTER_CMDLINE(efi_framebuffer_mirror){
	.key="efi_framebuffer_mirror",
	.type=cmd_cb_bool,
	.target.boolean=&framebuffer_mirror,
	.val_len=sizeof(framebuffer_mirror),
};

static const efi_guid display_path_guid={0x529C5362,0x64C0,0x4C85,{0xB1,0x1A,0xF4,0xAE,0xD9,0x84,0x13,0x6C}};

void efi_display_mirror(efi_display_device*device){
	efi_display_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->info=device->info;
	backing->mode=(efi_graphics_output_protocol_mode){
		.max_mode=(uint32_t)device->record.mode_count,
		.mode=device->surface?(uint32_t)device->current:UINT32_MAX,
		.info=(void*)(device->backing+offsetof(efi_display_backing,info)),
		.size=sizeof(backing->info),
		.fb_base.uintn=device->surface&&device->linear_framebuffer?mm_pinned_phys(device->region->memory):0,
		.fb_size=device->surface&&device->linear_framebuffer?device->size:0,
	};
}

int efi_display_publish(efi_display_state*state,const display_record*record,efi_display_device**out){
	_Static_assert(sizeof(efi_display_backing)<=PAGE_SIZE,"GOP backing fits an owned page");
	if(!record->mode_count||record->mode_count>UINT32_MAX)return ENOTSUP;
	efi_display_device*device=zalloc(sizeof(*device));
	if(!device)return ENOMEM;
	device->record=*record;
	device->current=record->current_mode;
	mutex_init(&device->lock,"efi-display-device");
	device->endpoint=display_endpoint_get_by_id(record->id);
	if(!device->endpoint){
		free(device);
		return ENODEV;
	}
	device->native_framebuffer=display_endpoint_handoff_supported(device->endpoint);
	device->linear_framebuffer=device->native_framebuffer||framebuffer_mirror;
	efi_status status=efi_domain_allocate_owned(state->domain,efi_bs_data,1,VM_READ|VM_WRITE,&device->backing);
	if(status!=EFI_SUCCESS){
		display_endpoint_put(device->endpoint);
		free(device);
		return ENOMEM;
	}
	device->handle=device->backing;
	efi_display_backing*backing=(void*)mm_phys_to_virt(device->backing);
	backing->protocol=(efi_graphics_output_protocol){
		.query_mode=(void*)(state->stubs+EFI_DISPLAY_QUERY_MODE*EFI_PROVIDER_STUB_SIZE),
		.set_mode=(void*)(state->stubs+EFI_DISPLAY_SET_MODE*EFI_PROVIDER_STUB_SIZE),
		.blt=(void*)(state->stubs+EFI_DISPLAY_BLT*EFI_PROVIDER_STUB_SIZE),
		.mode=(void*)(device->backing+offsetof(efi_display_backing,mode)),
	};
	efi_display_device_path path={
		.header={HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(path)},
		.guid=display_path_guid,
		.endpoint=record->id,
		.bus_address=record->bus_address,
		.bus_length=record->bus_length,
	};
	strlcpy(path.physical_path,record->physical_path,sizeof(path.physical_path));
	strlcpy(path.bus_path,record->bus_path,sizeof(path.bus_path));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(backing->path,&path,sizeof(path));
	memcpy(backing->path+sizeof(path),&end,sizeof(end));
	status=efi_display_initialize(state,device);
	if(status!=EFI_SUCCESS){
		efi_memory_region*region=device->region;
		efi_display_destroy_device(state,device);
		if(region)(void)efi_domain_release_region(state->domain,region);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EAGAIN;
	}
	efi_display_mirror(device);
	efi_protocol_binding pairs[]={
		{gEfiGraphicsOutputProtocolGuid,device->backing+offsetof(efi_display_backing,protocol)},
		{gEfiDevicePathProtocolGuid,device->backing+offsetof(efi_display_backing,path)},
	};
	status=efi_protocol_install_many(state->domain,&device->handle,pairs,ARRAY_SIZE(pairs),false,true,NULL,NULL);
	if(status!=EFI_SUCCESS){
		efi_memory_region*region=device->region;
		efi_display_destroy_device(state,device);
		if(region)(void)efi_domain_release_region(state->domain,region);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	}
	device->present=true;
	status=efi_display_edid_refresh(state,device);
	if(status!=EFI_SUCCESS){
		efi_memory_region*region=device->region;
		efi_display_destroy_device(state,device);
		if(region)(void)efi_domain_release_region(state->domain,region);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EAGAIN;
	}
	list_obj_add(&state->devices,&device->node);
	*out=device;
	return 0;
}

int efi_display_quiesce_device(efi_display_device*device){
	int r=0;
	if(device->surface){
		r=display_surface_destroy(device->surface);
		if(!r)device->surface=NULL;
	}
	if(!r){
		/* Domain-owned regions are unmapped by efi_regions_clear after every surface has drained. */
		device->region=NULL;
		free(device->shadow);
		device->shadow=NULL;
	}
	return r;
}

void efi_display_destroy_device(efi_display_state*state,efi_display_device*device){
	if(!device)return;
	while(efi_display_quiesce_device(device)==EBUSY)task_yield();
	if(device->handle)efi_protocol_remove_handle(state->domain,device->handle);
	efi_display_edid_device_destroy(state,device);
	if(device->backing)(void)efi_domain_free_owned(state->domain,device->backing,1);
	display_endpoint_put(device->endpoint);
	free(device);
}
