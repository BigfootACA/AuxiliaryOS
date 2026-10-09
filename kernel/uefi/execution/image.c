/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

static int read_file(void*context,uint64_t offset,void*buffer,size_t size){
	if(offset>INT64_MAX)return ENOEXEC;
	return file_pread(context,(off_t)offset,buffer,size);
}

static int probe(file*f){
	uint8_t magic[2];
	size_t size;
	if(sizeof(uintn_t)!=8)return ENOEXEC;
	CHKRET(file_get_size(f,&size));
	if(size<64)return ENOEXEC;
	CHKRET(file_pread(f,0,magic,sizeof(magic)));
	return magic[0]=='M'&&magic[1]=='Z'?0:ENOEXEC;
}

static int load_header(exec_loader*loader){
	pe_reader reader={.read=read_file,.context=loader->file};
	pe_image*image=zalloc(sizeof(*image));
	size_t size;
	int r;
	if(!image)return ENOMEM;
	loader->userdata=image;
	loader->exec=EXEC_EFI;
	CHKRET(file_get_size(loader->file,&size));
	reader.size=size;
	if((r=pe_image_parse(&reader,image)))return r;
	/* Driver residency, TE and DXE dispatch use the later image-service path. */
	return image->subsystem==PE_SUBSYS_EFI_APP?0:ENOTSUP;
}

static int fini(exec_loader*loader){
	pe_image_close(loader->userdata);
	free(loader->userdata);
	return 0;
}

static int prepare(exec_loader*loader,const exec_request*request,exec_image*result){
	pe_image*pe=loader->userdata;
	pe_reader reader={.read=read_file,.context=loader->file};
	efi_execution*image;
	efi_loaded_image_protocol*loaded;
	size_t file_size;
	int r;
	if(!(image=zalloc(sizeof(*image))))return ENOMEM;
	image->binding.ops=&efi_execution_ops;
	result->binding=&image->binding;
	image->tpl=TPL_APPLICATION;
	image->domain=request->context?efi_domain_ref(request->context):efi_domain_default_get();
	if(!image->domain)return errno?:ENOMEM;
	if((r=efi_execution_tables_create(image->domain)))return r;
	result->mm=efi_domain_mm_get(image->domain);
	if(!result->mm)return ECANCELED;
	image->pages=round_up((uint64_t)pe->size+MAX(pe->alignment,PAGE_SIZE)-PAGE_SIZE,PAGE_SIZE)/PAGE_SIZE;
	if(efi_domain_allocate_owned(image->domain,efi_loader_code,image->pages,VM_READ|VM_WRITE|VM_EXEC,&image->allocation)!=EFI_SUCCESS)return ENOMEM;
	image->base=round_up(image->allocation,MAX(pe->alignment,PAGE_SIZE));
	CHKRET(file_get_size(loader->file,&file_size));
	reader.size=file_size;
	if((r=pe_image_load(&reader,pe,(void*)mm_phys_to_virt(image->base),pe->size,image->base)))return r;
	for(size_t page=0;page<image->pages;page++){
		uintn_t address=image->allocation+page*PAGE_SIZE;
		uint32_t prot=VM_READ;
		for(size_t i=0;i<pe->section_count;i++){
			pe_section_header*section=&pe->sections[i];
			uint64_t start=image->base+section->virtual_address;
			uint64_t end=start+MAX(section->misc.virtual_size,section->raw_data_size);
			if(start>=address+PAGE_SIZE||end<=address)continue;
			if(section->flags&PE_SCN_MEM_WRITE)prot|=VM_WRITE;
			if(section->flags&PE_SCN_MEM_EXECUTE)prot|=VM_EXEC;
		}
		efi_memory_type type=(prot&VM_EXEC)?efi_loader_code:efi_loader_data;
		if(efi_domain_protect_owned(image->domain,address,1,type,prot)!=EFI_SUCCESS)return ENOMEM;
	}
	cache_inv_ins((void*)mm_phys_to_virt(image->base),pe->size);
	if(efi_domain_allocate_owned(image->domain,efi_loader_data,EFI_IMAGE_STACK_PAGES,VM_READ|VM_WRITE,&image->stack)!=EFI_SUCCESS)return ENOMEM;
	if(efi_domain_allocate_owned(image->domain,efi_loader_data,1,VM_READ|VM_WRITE,&image->metadata)!=EFI_SUCCESS)return ENOMEM;
	loaded=(void*)mm_phys_to_virt(image->metadata);
	loaded->revision=EFI_LOADED_IMAGE_PROTOCOL_REVISION1;
	loaded->system_table=(void*)image->domain->tables;
	loaded->image_base=(void*)image->base;
	loaded->image_size=pe->size;
	loaded->image_code_type=efi_loader_code;
	loaded->image_data_type=efi_loader_data;
	loaded->unload=(void*)efi_stub_address(image->domain,EFI_SVC_UNLOAD_IMAGE);
	void*path=NULL;
	char image_path[FILE_PATH_MAX];
	char16*options=NULL;
	size_t path_size=0,options_size=0;
	if(!file_get_path(loader->file,image_path,sizeof(image_path)))return ENAMETOOLONG;
	if((r=efi_path_file(image_path,image->base,pe->size,&path,&path_size)))return r;
	r=efi_load_options(request->argv,&options,&options_size);
	if(!r){
		image->detail_pages=round_up(path_size+options_size,PAGE_SIZE)/PAGE_SIZE;
		if(efi_domain_allocate_owned(image->domain,efi_loader_data,image->detail_pages,VM_READ|VM_WRITE,&image->details)!=EFI_SUCCESS)r=ENOMEM;
	}
	if(!r){
		memcpy((void*)mm_phys_to_virt(image->details),path,path_size);
		loaded->file_path=(void*)image->details;
		if(options_size){
			memcpy((void*)mm_phys_to_virt(image->details+path_size),options,options_size);
			loaded->load_options=(void*)(image->details+path_size);
			loaded->load_options_size=options_size;
		}
	}
	free(path),free(options);
	if(r)return r;
	uintn_t handle=image->metadata;
	if(efi_protocol_install(image->domain,&handle,&gEfiLoadedImageProtocolGuid,image->metadata,false)!=EFI_SUCCESS)return ENOMEM;
	if(efi_protocol_install(image->domain,&handle,&gEfiDevicePathProtocolGuid,image->details,false)!=EFI_SUCCESS)return ENOMEM;
	if(efi_protocol_install(image->domain,&handle,&gEfiLoadedImageDevicePathProtocolGuid,image->details,false)!=EFI_SUCCESS)return ENOMEM;
	result->type=EXEC_EFI;
	result->entry=image->base+pe->entry;
	result->stack=image->stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE;
	result->args[0]=image->metadata;
	result->args[1]=image->domain->tables;
	result->return_address=efi_stub_address(image->domain,EFI_SVC_RETURN);
	mutex_lock_uninterruptible(&image->domain->lock);
	if(image->domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	else{
		list_obj_add(&image->domain->images,&image->node);
		image->registered=true;
		r=0;
	}
	mutex_unlock(&image->domain->lock);
	return r;
}

REGISTER_EXEC_HANDLER(efi_native){
	.name="efi-arm64",
	.probe=probe,
	.load_head=load_header,
	.prepare=prepare,
	.fini=fini,
};
