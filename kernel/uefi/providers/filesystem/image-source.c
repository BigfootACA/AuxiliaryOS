/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"

#define EFI_FILESYSTEM_IMAGE_LIMIT (64U*1024U*1024U)

efi_status efi_filesystem_file_path(efi_domain*domain,void*data,file*f,void**path,size_t*size,uintn_t*device,size_t*matched){
	efi_file_state*state=data;
	if(!f->fs)return EFI_NOT_FOUND;
	efi_file_volume*volume=NULL;
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(candidate,l,efi_file_volume,node);
		if(!candidate->present)continue;
		if(!f->fs->anonymous&&candidate->kind==EFI_FILE_VOLUME_MOUNT&&candidate->mount_id==f->fs->mount_id)volume=candidate;
		else if(f->fs->anonymous&&f->fs->drv&&f->fs->drv->requires_device&&candidate->disk_id){
			gendisk*disk=blk_disk_get_by_dev(f->fs->dev);
			bool same=disk&&disk->registry_id==candidate->disk_id;
			blk_disk_put(disk);
			if(same&&candidate->kind==EFI_FILE_VOLUME_BLOCK)volume=candidate;
		}
	}
	if(!volume||efi_file_volume_live(domain,volume))return EFI_NOT_FOUND;
	char name[FILE_PATH_MAX];
	if(!file_get_path(f,name,sizeof(name)))return EFI_INVALID_PARAMETER;
	const char*root=volume->subdirectory?:volume->target;
	size_t skip=volume->kind==EFI_FILE_VOLUME_BLOCK||!strcmp(root,"/")?0:strlen(root);
	if(strncmp(name,root,skip)||(skip&&name[skip]&&name[skip]!='/'))return EFI_INVALID_PARAMETER;
	const char*relative=name+skip;
	if(!*relative)relative="/";
	size_t units=0;
	int r=efi_utf8_to_utf16(relative,NULL,0,&units);
	if(r)return efi_file_errno(r);
	uintn_t interface=0;
	efi_status status=efi_protocol_lookup(domain,volume->handle,&gEfiDevicePathProtocolGuid,&interface);
	if(status!=EFI_SUCCESS)return status;
	void*prefix=NULL;
	size_t prefix_size=0;
	status=efi_protocol_read_path(domain,interface,&prefix,&prefix_size);
	if(status!=EFI_SUCCESS)return status;
	size_t offset=prefix_size-sizeof(efi_device_path_protocol);
	size_t node_size=sizeof(efi_device_path_protocol)+(units+1)*sizeof(char16);
	size_t total=offset+node_size+sizeof(efi_device_path_protocol);
	uint8_t*bytes=zalloc(total);
	if(!bytes){
		free(prefix);
		return EFI_OUT_OF_RESOURCES;
	}
	memcpy(bytes,prefix,offset);
	free(prefix);
	efi_device_path_protocol*node=(void*)(bytes+offset);
	*node=(efi_device_path_protocol){MEDIA_DEVICE_PATH,MEDIA_FILEPATH_DP,node_size};
	char16*filename=(void*)(node+1);
	r=efi_utf8_to_utf16(relative,filename,units+1,&units);
	if(r){
		free(bytes);
		return efi_file_errno(r);
	}
	for(size_t i=0;i<units;i++)if(filename[i]=='/')filename[i]='\\';
	efi_device_path_protocol*end=(void*)(bytes+offset+node_size);
	*end=(efi_device_path_protocol){DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(*end)};
	*path=bytes,*size=total,*device=volume->handle,*matched=offset;
	return EFI_SUCCESS;
}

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
	const perm_cred*own=domain->cred.kernel?NULL:perm_override_set(&domain->cred);
	r=efi_file_volume_root(domain,volume,&root);
	if(!r)r=efi_file_resolve(root,root,name,EFI_FILE_MODE_READ,0,&f,&created);
	if(!r&&f->type!=FILE_NORMAL)r=ENOEXEC;
	/* As for execve; a boot loader's files need not be marked for it. */
	if(!r&&domain->private)r=file_mount_flags(f)&MS_NOEXEC?EACCES:file_permission(f,PERM_EXEC|PERM_RUN);
	if(!r)r=file_get_size(f,length);
	if(!r&&*length>EFI_FILESYSTEM_IMAGE_LIMIT)r=ENOMEM;
	if(!r){
		size_t done=0;
		void*bytes=vmalloc(*length);
		if(!bytes)r=ENOMEM;
		else{
			r=file_set_pos(f,0);
			if(!r)r=file_read(f,bytes,*length,&done);
			if(r||done!=*length){
				vfree(bytes);
				r=SETERR(EIO);
			}else *buffer=bytes;
		}
	}
	if(!domain->cred.kernel)(void)perm_override_set(own);
	file_unref(f);
	file_unref(root);
	free(name);
	return efi_file_errno(r);
}
