/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"image-handler.h"
#include"../providers/provider-private.h"
#include<te.h>
#if defined(__aarch64__)
#include"arm64/cpu-state.h"
#endif

static int probe(file*f){
	uint8_t magic[2];
	size_t size;
	if(sizeof(uintn_t)!=8)return ENOEXEC;
	CHKRET(file_get_size(f,&size));
	if(size<sizeof(te_image_header))return ENOEXEC;
	CHKRET(file_pread(f,0,magic,sizeof(magic)));
	return magic[0]=='M'&&magic[1]=='Z'?0:ENOEXEC;
}

int efi_image_load_header(exec_loader*loader){
	pe_reader reader={.read=efi_image_file_read,.context=loader->file};
	pe_image*image=zalloc(sizeof(*image));
	size_t size;
	int r;
	if(!image)return ENOMEM;
	loader->userdata=image;
	loader->exec=EXEC_EFI;
	CHKRET(file_get_size(loader->file,&size));
	reader.size=size;
	if((r=pe_image_parse(&reader,image)))return r;
	switch((pe_subsystem)image->subsystem){
		case SUBSYS_EFI_APP:case SUBSYS_EFI_BS_DXE:case SUBSYS_EFI_RT_DXE:return 0;
		default:return ENOTSUP;
	}
}

int efi_image_fini(exec_loader*loader){
	pe_image_close(loader->userdata);
	free(loader->userdata);
	return 0;
}

/* Names the preparation step that failed; the caller only sees an errno. */
static int prepare_step(const char*step,int error){
	if(error)log_warn("EFI image preparation: %s failed: %s",step,strerror(error));
	return error;
}

int efi_image_prepare(exec_loader*loader,const exec_request*request,exec_image*result){
	pe_image*pe=loader->userdata;
	pe_reader reader={.read=efi_image_file_read,.context=loader->file};
	efi_execution*image;
	size_t file_size;
	int r;
	if(!(image=zalloc(sizeof(*image))))return ENOMEM;
	image->binding.ops=&efi_execution_ops;
	result->binding=&image->binding;
	image->tpl=TPL_APPLICATION;
	image->dma_handoff=request->format_flags&~EFI_EXECUTION_RESET_TO_RUNNER;
	image->reset_to_runner=(request->format_flags&EFI_EXECUTION_RESET_TO_RUNNER)!=0;
	image->explicit_domain=request->context!=NULL;
	if(request->context)image->domain=efi_domain_ref(request->context);
	else{
		perm_cred cred;
		if((r=exec_image_cred(result,&cred)))return r;
		image->domain=efi_domain_exec_get(&cred);
	}
	if(!image->domain)return errno?:ENOMEM;
	mutex_lock_uninterruptible(&image->domain->lock);
	if((image->prepared=image->domain->state==EFI_DOMAIN_LIVE))image->domain->prepared++;
	mutex_unlock(&image->domain->lock);
	if(!image->prepared)return ECANCELED;
	if((r=prepare_step("tables",efi_execution_tables_create(image->domain))))return r;
	if((r=prepare_step("providers",efi_providers_refresh(image->domain))))return r;
	if((r=efi_variables_seed_globals(image->domain))!=EFI_SUCCESS)return r==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
#if defined(__aarch64__)
	if((r=prepare_step("CPU state",efi_arm64_cpu_prepare(image->domain))))return r;
#endif
	result->mm=efi_domain_mm_get(image->domain);
	if(!result->mm)return ECANCELED;
	CHKRET(file_get_size(loader->file,&file_size));
	reader.size=file_size;
#ifdef CONFIG_SELFTEST
	if(image->domain->test_prepare_hook)image->domain->test_prepare_hook(image->domain);
#endif
	if((r=prepare_step("materialize",efi_image_materialize(image->domain,&reader,pe,0,&image->root))))return r;
	efi_image_record*record=image->root;
	efi_image_state_set(record,EFI_IMAGE_RUNNING);
	image->current=record;
	void*path=NULL;
	char image_path[FILE_PATH_MAX];
	char16*options=NULL;
	size_t path_size=0,options_size=0;
	if(!file_get_path(loader->file,image_path,sizeof(image_path)))return ENAMETOOLONG;
	efi_status origin=efi_provider_file_path(image->domain,loader->file,&path,&path_size,&record->device,&record->path_prefix);
	if(origin==EFI_NOT_FOUND&&image->domain->vm_boot_disk)return ENODEV;
	if(origin==EFI_NOT_FOUND)r=efi_path_file(image_path,record->base,pe->size,&path,&path_size);
	else r=origin==EFI_SUCCESS?0:origin==EFI_OUT_OF_RESOURCES?ENOMEM:EINVAL;
	if(r)return r;
	if((r=efi_variables_seed_image(image->domain,path,path_size))!=EFI_SUCCESS)
		return r==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	r=efi_load_options(request->argv,&options,&options_size);
	if(!r)r=efi_image_publish(record,path,path_size,options,options_size);
	free(path),free(options);
	if(r){
		log_warn("EFI image publish failed: %s",strerror(r));
		return r;
	}
	result->type=EXEC_EFI;
	result->entry=record->entry;
	result->stack=record->stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE;
	result->args[0]=record->metadata;
	result->args[1]=image->domain->tables;
	result->return_address=efi_stub_address(image->domain,EFI_SVC_RETURN);
	image->handle_key=efi_protocol_sequence_get(image->domain);
	mutex_lock_uninterruptible(&image->domain->lock);
	if(image->domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	else{
		efi_image_state_set(record,EFI_IMAGE_RUNNING);
		list_obj_add(&image->domain->images,&image->node);
		image->registered=true;
		r=0;
	}
	mutex_unlock(&image->domain->lock);
	return r;
}

REGISTER_EXEC_HANDLER(efi_native){
	.name="efi-arm64",
	.file_access=EXEC_FILE_LOADABLE,
	.probe=probe,
	.load_head=efi_image_load_header,
	.prepare=efi_image_prepare,
	.fini=efi_image_fini,
};
