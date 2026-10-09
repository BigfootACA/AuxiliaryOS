/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"

#define EFI_FILESYSTEM_IMAGE_LIMIT (64U*1024U*1024U)

static int path_name(const void*path,size_t size,size_t offset,char*name){
	size_t used=0;
	while(offset<size){
		efi_device_path_protocol node;
		if(size-offset<sizeof(node))return EINVAL;
		memcpy(&node,(const uint8_t*)path+offset,sizeof(node));
		if(node.length<sizeof(node)||node.length>size-offset)return EINVAL;
		if(node.type==DEVICE_PATH_TYPE_END){
			name[used]=0;
			return node.sub_type==DEVICE_PATH_SUB_TYPE_END&&used?0:ENOENT;
		}
		if(node.type!=MEDIA_DEVICE_PATH||node.sub_type!=MEDIA_FILEPATH_DP)return ENOENT;
		size_t bytes=node.length-sizeof(node);
		if(!bytes||bytes%sizeof(char16))return EINVAL;
		char16*input=malloc(bytes);
		if(!input)return ENOMEM;
		memcpy(input,(const uint8_t*)path+offset+sizeof(node),bytes);
		int r=efi_file_utf16_decode(input,bytes/sizeof(char16),name+used,FILE_PATH_MAX-used);
		free(input);
		if(r)return r;
		used+=strlen(name+used);
		offset+=node.length;
	}
	return EINVAL;
}

efi_status efi_filesystem_image_source(
	efi_domain*domain,void*data,const void*path,size_t size,bool read,void**buffer,size_t*length,uintn_t*device,size_t*matched
){
	efi_file_state*state=data;
	efi_file_volume*volume=NULL;
	uintn_t handle=0;
	size_t offset=0;
	efi_status status=efi_protocol_locate_path(domain,&gEfiSimpleFileSystemProtocolGuid,path,size,&handle,&offset);
	if(status==EFI_SUCCESS){
		for(list*l=list_first(state->volumes);l;l=list_next(l)){
			container_val(candidate,l,efi_file_volume,node);
			if(candidate->handle==handle&&candidate->present)volume=candidate;
		}
	}else{
		/* Preserve FilePath-only bootstrapping, bound to the actual root volume. */
		for(list*l=list_first(state->volumes);l;l=list_next(l)){
			container_val(candidate,l,efi_file_volume,node);
			if(candidate->present&&!strcmp(candidate->target,"/"))volume=candidate;
		}
	}
	if(!volume)return EFI_NOT_FOUND;
	char*name=malloc(FILE_PATH_MAX);
	if(!name)return EFI_OUT_OF_RESOURCES;
	int r=path_name(path,size,offset,name);
	if(r){
		free(name);
		return efi_file_errno(r);
	}
	*device=volume->handle,*matched=offset;
	if(!read){
		free(name);
		return EFI_SUCCESS;
	}
	file*root=NULL,*f=NULL;
	bool created=false;
	r=efi_file_volume_root(volume,&root);
	if(!r)r=efi_file_resolve(root,root,name,EFI_FILE_MODE_READ,0,&f,&created);
	if(!r&&f->type!=FILE_NORMAL)r=ENOEXEC;
	if(!r)r=file_get_size(f,length);
	if(!r&&*length>EFI_FILESYSTEM_IMAGE_LIMIT)r=ENOMEM;
	if(!r)r=file_read_all(f,buffer,length);
	file_unref(f);
	file_unref(root);
	free(name);
	return efi_file_errno(r);
}
