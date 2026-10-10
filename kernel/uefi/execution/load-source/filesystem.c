/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"source-private.h"

efi_status efi_image_source_filesystem_prepare(efi_image_source_operation*operation){
	size_t at=operation->matched,units=0;
	while(at<operation->path_size){
		efi_device_path_protocol node;
		memcpy(&node,(uint8_t*)operation->path+at,sizeof(node));
		if(node.type==DEVICE_PATH_TYPE_END)break;
		if(node.type!=MEDIA_DEVICE_PATH||node.sub_type!=MEDIA_FILEPATH_DP||node.length<=sizeof(node)||
			(node.length-sizeof(node))%sizeof(char16))return EFI_INVALID_PARAMETER;
		size_t count=(node.length-sizeof(node))/sizeof(char16);
		char16 end;
		memcpy(&end,(uint8_t*)operation->path+at+node.length-sizeof(end),sizeof(end));
		if(end)return EFI_INVALID_PARAMETER;
		units+=count-1;
		at+=node.length;
	}
	if(!units)return EFI_NOT_FOUND;
	operation->filename_pages=round_up((units+1)*sizeof(char16),PAGE_SIZE)/PAGE_SIZE;
	efi_status status=efi_domain_allocate_owned(operation->domain,efi_bs_data,operation->filename_pages,VM_READ,&operation->filename);
	if(status!=EFI_SUCCESS)return status;
	char16*filename=(void*)mm_phys_to_virt(operation->filename);
	size_t used=0;
	for(at=operation->matched;at<operation->path_size;){
		efi_device_path_protocol node;
		memcpy(&node,(uint8_t*)operation->path+at,sizeof(node));
		if(node.type==DEVICE_PATH_TYPE_END)break;
		size_t count=(node.length-sizeof(node))/sizeof(char16)-1;
		memcpy(filename+used,(uint8_t*)operation->path+at+sizeof(node),count*sizeof(char16));
		used+=count;
		at+=node.length;
	}
	filename[used]=0;
	return EFI_SUCCESS;
}

static efi_status method(efi_image_source_operation*operation,uintn_t object,size_t offset,uintn_t*function){
	if(object>UINTN_MAX-offset||mm_copy_from_user(operation->domain->mm,function,object+offset,sizeof(*function)))return EFI_INVALID_PARAMETER;
	return *function?EFI_SUCCESS:EFI_UNSUPPORTED;
}

static void next(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation){
	efi_image_source_parameters*parameters=(void*)mm_phys_to_virt(operation->parameters);
	uintn_t function=0,args[5]={0};
	unsigned count=0;
	efi_status status=EFI_UNSUPPORTED;
	for(;;){
		switch(operation->phase){
			case EFI_SOURCE_OPEN_VOLUME:
				status=method(operation,operation->source.interface,offsetof(efi_simple_file_system_protocol,open_volume),&function);
				args[0]=operation->source.interface;
				args[1]=operation->parameters+offsetof(efi_image_source_parameters,root);
				count=2;
				break;
			case EFI_SOURCE_OPEN_FILE:
				status=method(operation,operation->root,offsetof(efi_file_protocol,open),&function);
				args[0]=operation->root;
				args[1]=operation->parameters+offsetof(efi_image_source_parameters,file);
				args[2]=operation->filename;
				args[3]=EFI_FILE_MODE_READ;
				args[4]=0;
				count=5;
				break;
			case EFI_SOURCE_GET_INFO:
				status=method(operation,operation->file,offsetof(efi_file_protocol,get_info),&function);
				parameters->info_guid=gEfiFileInfoGuid;
				parameters->size=operation->information?mm_pinned_size(operation->information->memory):0;
				args[0]=operation->file;
				args[1]=operation->parameters+offsetof(efi_image_source_parameters,info_guid);
				args[2]=operation->parameters+offsetof(efi_image_source_parameters,size);
				args[3]=operation->information?mm_pinned_phys(operation->information->memory):0;
				count=4;
				break;
			case EFI_SOURCE_READ_FILE:
				status=method(operation,operation->file,offsetof(efi_file_protocol,read),&function);
				parameters->size=operation->size-operation->read;
				args[0]=operation->file;
				args[1]=operation->parameters+offsetof(efi_image_source_parameters,size);
				args[2]=mm_pinned_phys(operation->buffer->memory)+operation->read;
				count=3;
				break;
			case EFI_SOURCE_CLOSE_FILE:
				if(!operation->file){
					operation->phase=EFI_SOURCE_CLOSE_ROOT;
					continue;
				}
				status=method(operation,operation->file,offsetof(efi_file_protocol,close),&function);
				args[0]=operation->file;
				count=1;
				break;
			case EFI_SOURCE_CLOSE_ROOT:
				if(!operation->root){
					efi_image_source_fallback(image,owner,context,operation,operation->result);
					return;
				}
				status=method(operation,operation->root,offsetof(efi_file_protocol,close),&function);
				args[0]=operation->root;
				count=1;
				break;
			default:break;
		}
		if(status==EFI_SUCCESS)status=efi_image_source_call(image,owner,context,operation,function,args,count);
		if(status==EFI_SUCCESS)return;
		if(operation->phase==EFI_SOURCE_CLOSE_FILE){
			if(operation->root==operation->file)operation->root=0;
			operation->file=0;
			operation->phase=EFI_SOURCE_CLOSE_ROOT;
			if(operation->result==EFI_SUCCESS)operation->result=status;
		}else if(operation->phase==EFI_SOURCE_CLOSE_ROOT){
			operation->root=0;
			if(operation->result==EFI_SUCCESS)operation->result=status;
		}else{
			operation->result=status;
			operation->closing=true;
			operation->phase=EFI_SOURCE_CLOSE_FILE;
		}
	}
}

void efi_image_source_filesystem_begin(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation){
	next(image,owner,context,operation);
}

void efi_image_source_filesystem(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status){
	efi_domain*domain=operation->domain;
	efi_image_source_parameters parameters={0};
	if(mm_copy_from_user(domain->mm,&parameters,operation->parameters,sizeof(parameters)))status=EFI_INVALID_PARAMETER;
	if(operation->closing){
		if(status!=EFI_SUCCESS&&operation->result==EFI_SUCCESS)operation->result=status;
		if(operation->phase==EFI_SOURCE_CLOSE_FILE){
			if(operation->root==operation->file)operation->root=0;
			operation->file=0;
			operation->phase=EFI_SOURCE_CLOSE_ROOT;
		}else operation->root=0;
		next(image,owner,context,operation);
		return;
	}
	if(operation->phase==EFI_SOURCE_OPEN_VOLUME){
		if(status==EFI_SUCCESS&&!parameters.root)status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS){
			operation->root=parameters.root;
			operation->phase=EFI_SOURCE_OPEN_FILE;
		}
	}else if(operation->phase==EFI_SOURCE_OPEN_FILE){
		if(status==EFI_SUCCESS&&!parameters.file)status=EFI_INVALID_PARAMETER;
		if(status==EFI_SUCCESS){
			operation->file=parameters.file;
			operation->phase=EFI_SOURCE_GET_INFO;
		}
	}else if(operation->phase==EFI_SOURCE_GET_INFO){
		if(status==EFI_BUFFER_TOO_SMALL){
			if(!parameters.size||parameters.size>EFI_IMAGE_FILE_INFO_LIMIT||++operation->attempts>EFI_IMAGE_SOURCE_RETRIES)status=EFI_BAD_BUFFER_SIZE;
			else{
				status=efi_image_source_region(operation,&operation->information,parameters.size);
				if(status==EFI_SUCCESS){
					next(image,owner,context,operation);
					return;
				}
			}
		}else if(status==EFI_SUCCESS){
			efi_file_info info;
			if(!operation->information||parameters.size<sizeof(info)||parameters.size>mm_pinned_size(operation->information->memory)||
				mm_copy_from_user(domain->mm,&info,mm_pinned_phys(operation->information->memory),sizeof(info)))status=EFI_INVALID_PARAMETER;
			else if(info.size<sizeof(info)||info.size>parameters.size||(info.attr&EFI_FILE_DIRECTORY)||!info.file_size)status=EFI_LOAD_ERROR;
			else if(info.file_size>EFI_IMAGE_SOURCE_LIMIT)status=EFI_OUT_OF_RESOURCES;
			else{
				operation->size=info.file_size;
				status=efi_image_source_region(operation,&operation->buffer,operation->size);
				operation->phase=EFI_SOURCE_READ_FILE;
			}
		}
	}else if(operation->phase==EFI_SOURCE_READ_FILE&&status==EFI_SUCCESS){
		if(!parameters.size||parameters.size>operation->size-operation->read)status=EFI_LOAD_ERROR;
		else{
			operation->read+=parameters.size;
			if(operation->read==operation->size){
				operation->result=EFI_SUCCESS;
				operation->closing=true;
				operation->phase=EFI_SOURCE_CLOSE_FILE;
			}
		}
	}
	if(status!=EFI_SUCCESS){
		operation->result=status;
		operation->closing=true;
		operation->phase=EFI_SOURCE_CLOSE_FILE;
	}
	next(image,owner,context,operation);
}
