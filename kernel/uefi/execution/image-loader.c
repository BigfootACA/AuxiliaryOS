/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<efi/protocols/hii_package_list.h>

int efi_image_file_read(void*context,uint64_t offset,void*buffer,size_t size){
	if(offset>INT64_MAX)return ENOEXEC;
	return file_pread(context,(off_t)offset,buffer,size);
}

static int image_types(pe_subsystem subsystem,efi_memory_type*code,efi_memory_type*data){
	switch(subsystem){
		case SUBSYS_EFI_APP:*code=efi_loader_code,*data=efi_loader_data;return 0;
		case SUBSYS_EFI_BS_DXE:*code=efi_bs_code,*data=efi_bs_data;return 0;
		case SUBSYS_EFI_RT_DXE:*code=efi_rs_code,*data=efi_rs_data;return 0;
		default:return ENOTSUP;
	}
}

int efi_image_materialize(efi_domain*domain,const pe_reader*reader,const pe_image*pe,uintn_t parent,efi_image_record**output){
	efi_image_record*record;
	efi_memory_type code,data;
	int r;
	if((r=image_types((pe_subsystem)pe->subsystem,&code,&data)))return r;
	if(!(record=zalloc(sizeof(*record))))return ENOMEM;
	*output=record;
	record->refs=1;
	record->domain=domain;
	record->parent=parent;
	record->subsystem=(pe_subsystem)pe->subsystem;
	size_t alignment=MAX(pe->alignment,PAGE_SIZE);
	size_t offset=pe->format==PE_IMAGE_TE?pe->preferred_base%alignment:0;
	record->pages=round_up((uint64_t)pe->size+alignment-PAGE_SIZE+offset,PAGE_SIZE)/PAGE_SIZE;
	efi_status status=efi_domain_allocate_image(domain,code,record->pages,&record->allocation);
	if(status!=EFI_SUCCESS)return ENOMEM;
	record->base=round_up(record->allocation,alignment)+offset;
	record->entry=record->base+pe->entry;
	if((r=pe_image_load(reader,pe,(void*)mm_phys_to_virt(record->base),pe->size,record->base)))return r;
	if((r=efi_image_hii_prepare(record,pe)))return r;
	for(size_t page=0;page<record->pages;page++){
		uintn_t address=record->allocation+page*PAGE_SIZE;
		uint32_t prot=VM_READ;
		for(size_t i=0;i<pe->section_count;i++){
			const pe_section_header*section=&pe->sections[i];
			uint64_t start=record->base+section->virtual_address;
			uint64_t end=start+MAX(section->misc.virtual_size,section->raw_data_size);
			if(start>=address+PAGE_SIZE||end<=address)continue;
			if(section->flags&PE_SCN_MEM_WRITE)prot|=VM_WRITE;
			if(section->flags&PE_SCN_MEM_EXECUTE)prot|=VM_EXEC;
		}
		status=efi_domain_protect_owned(domain,address,1,code,prot);
		if(status!=EFI_SUCCESS)return ENOMEM;
	}
	cache_inv_ins((void*)mm_phys_to_virt(record->base),pe->size);
	status=efi_domain_allocate_owned(domain,data,EFI_IMAGE_STACK_PAGES,VM_READ|VM_WRITE,&record->stack);
	if(status!=EFI_SUCCESS)return ENOMEM;
	status=efi_domain_allocate_owned(domain,efi_rs_data,1,VM_READ|VM_WRITE,&record->metadata);
	if(status!=EFI_SUCCESS)return ENOMEM;
	record->loaded_interface=record->metadata+sizeof(uintn_t);
	efi_loaded_image_protocol*loaded=(void*)mm_phys_to_virt(record->loaded_interface);
	loaded->revision=EFI_LOADED_IMAGE_PROTOCOL_REVISION1;
	loaded->parent_handle=(efi_handle)parent;
	loaded->system_table=(void*)domain->tables;
	loaded->image_base=(void*)record->base;
	loaded->image_size=pe->size;
	loaded->image_code_type=code;
	loaded->image_data_type=data;
	/* Unload is writable and initially NULL, as specified for loaded images. */
	return 0;
}

int efi_image_publish(efi_image_record*record,const void*path,size_t path_size,const void*options,size_t options_size){
	efi_domain*domain=record->domain;
	efi_loaded_image_protocol*loaded=(void*)mm_phys_to_virt(record->loaded_interface);
	if(path_size>EFI_PATH_MAX_BYTES||options_size>UINT32_MAX||options_size>EFI_PATH_MAX_BYTES)return E2BIG;
	if(record->path_prefix>path_size)return EINVAL;
	if((path_size&&!path)||(options_size&&!options))return EINVAL;
	size_t options_offset=round_up(path_size,sizeof(char16));
	record->detail_pages=round_up(options_offset+options_size,PAGE_SIZE)/PAGE_SIZE;
	if(record->detail_pages){
		efi_status status=efi_domain_allocate_owned(domain,efi_rs_data,record->detail_pages,VM_READ|VM_WRITE,&record->details);
		if(status!=EFI_SUCCESS)return ENOMEM;
	}
	if(path_size){
		memcpy((void*)mm_phys_to_virt(record->details),path,path_size);
		loaded->file_path=(void*)(record->details+record->path_prefix);
	}
	loaded->device_handle=(efi_handle)record->device;
	if(options_size){
		memcpy((void*)mm_phys_to_virt(record->details+options_offset),options,options_size);
		loaded->load_options=(void*)(record->details+options_offset);
		loaded->load_options_size=options_size;
	}
	efi_protocol_binding pairs[]={
		{gEfiLoadedImageProtocolGuid,record->loaded_interface},
		{gEfiLoadedImageDevicePathProtocolGuid,path_size?record->details:0},
		{gEfiDevicePathProtocolGuid,record->details},
		{gEfiHiiPackageListProtocolGuid,record->hii_resource},
	};
	size_t count=path_size?3:2;
	if(record->hii_resource)pairs[count++]=(efi_protocol_binding){gEfiHiiPackageListProtocolGuid,record->hii_resource};
	uintn_t handle=record->metadata;
	int r=0;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	else if(domain->image_count>=EFI_IMAGE_LIMIT)r=ENOMEM;
	else{
		list_obj_add(&domain->loaded_images,&record->node);
		domain->image_count++;
		record->registered=true;
		efi_image_ref(record);
	}
	mutex_unlock(&domain->lock);
	if(r)return r;
	/* Publish lookup ownership before protocol notifications become visible. */
	efi_status status=efi_protocol_install_many(domain,&handle,pairs,count,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS){
		efi_image_detach(record);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EINVAL;
	}
	efi_image_debug_publish(domain,record);
	return 0;
}
