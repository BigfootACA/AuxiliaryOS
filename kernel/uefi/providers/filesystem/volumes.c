/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"

/* A vendor media node identifies a real VFS mount; it does not invent a disk. */
static const efi_guid mount_path_guid={0x3399bd41,0x7e9f,0x430e,{0x9c,0x4a,0x33,0x5b,0x95,0x4a,0x51,0x61}};

typedef struct efi_volume_backing{
	efi_simple_file_system_protocol filesystem;
	struct cdecl_attr(packed){
		efi_device_path_protocol header;
		efi_guid guid;
		uint64_t mount_id;
		uint64_t device;
		efi_device_path_protocol end;
	}path;
}efi_volume_backing;

static efi_file_volume*find_volume(efi_file_state*state,uint64_t mount_id){
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		if(volume->mount_id==mount_id)return volume;
	}
	return NULL;
}

bool efi_file_volume_live(efi_file_volume*volume){
	filesystem*fs=filesystem_lookup_mount(volume->target);
	bool live=volume->present&&fs&&fs->mount_id==volume->mount_id;
	filesystem_unref(fs);
	return live;
}

int efi_file_volume_root(efi_file_volume*volume,file**root){
	if(!efi_file_volume_live(volume))return ESTALE;
	int r=file_open(NULL,root,volume->target,FILE_READ);
	if(r)return r;
	if(!(*root)->fs||(*root)->fs->mount_id!=volume->mount_id){
		file_unref(*root),*root=NULL;
		return ESTALE;
	}
	return 0;
}

static int publish_volume(efi_domain*domain,efi_file_state*state,const filesystem_mount_record*mount){
	if(state->volume_count>=EFI_VOLUME_LIMIT)return ENOSPC;
	efi_file_volume*volume=zalloc(sizeof(*volume));
	if(!volume)return ENOMEM;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&volume->backing);
	if(status!=EFI_SUCCESS){
		free(volume);
		return ENOMEM;
	}
	efi_volume_backing*backing=(void*)mm_phys_to_virt(volume->backing);
	backing->filesystem.revision=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_REVISION1;
	backing->filesystem.open_volume=(void*)efi_file_stub(state,EFI_FILE_OPEN_VOLUME);
	backing->path.header.type=MEDIA_DEVICE_PATH;
	backing->path.header.sub_type=MEDIA_VENDOR_DP;
	backing->path.header.length=offsetof(efi_volume_backing,path.end)-offsetof(efi_volume_backing,path);
	backing->path.guid=mount_path_guid;
	backing->path.mount_id=mount->mount_id;
	backing->path.device=mount->dev;
	backing->path.end=(efi_device_path_protocol){DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)};
	efi_protocol_binding pairs[]={
		{gEfiSimpleFileSystemProtocolGuid,volume->backing},
		{gEfiDevicePathProtocolGuid,volume->backing+offsetof(efi_volume_backing,path)},
	};
	volume->handle=volume->backing;
	status=efi_protocol_install_many(domain,&volume->handle,pairs,ARRAY_SIZE(pairs),false,true,NULL,NULL);
	if(status!=EFI_SUCCESS){
		(void)efi_domain_free_owned(domain,volume->backing,1);
		free(volume);
		return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
	}
	volume->mount_id=mount->mount_id;
	volume->present=volume->seen=true;
	strlcpy(volume->target,mount->target,sizeof(volume->target));
	list_obj_add(&state->volumes,&volume->node);
	state->volume_count++;
	return 0;
}

static int refresh_volumes(efi_domain*domain,void*data){
	efi_file_state*state=data;
	uint64_t generation=filesystem_mount_generation();
	if(generation==state->mount_generation)return 0;
	filesystem_mount_record*mounts=NULL;
	size_t written=0,total=0;
	int r=filesystem_mount_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total>EFI_VOLUME_LIMIT)return ENOSPC;
	if(total&&!(mounts=zalloc(total*sizeof(*mounts))))return ENOMEM;
	r=filesystem_mount_snapshot(mounts,total,&written,&total);
	if(r||written<total){
		free(mounts);
		return r?:EAGAIN;
	}
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		volume->seen=false;
	}
	for(size_t i=0;i<written;i++){
		efi_file_volume*volume=find_volume(state,mounts[i].mount_id);
		if(volume)volume->seen=true;
		else if((r=publish_volume(domain,state,&mounts[i])))break;
	}
	if(!r)for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		if(volume->seen||!volume->present)continue;
		volume->present=false;
		efi_protocol_remove_handle(domain,volume->handle);
	}
	if(!r)state->mount_generation=generation;
	free(mounts);
	return r;
}

static int create_filesystem(efi_domain*domain,void**output){
	efi_file_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	if(efi_provider_stubs_create(domain,EFI_PROVIDER_FILESYSTEM,EFI_FILE_METHOD_COUNT,&state->stubs)!=EFI_SUCCESS){
		free(state);
		return ENOMEM;
	}
	*output=state;
	return 0;
}

static void destroy_filesystem(efi_domain*domain,void*data){
	efi_file_state*state=data;
	while(state->files){
		container_val(object,list_first(state->files),efi_file_object,node);
		list_obj_strip(&state->files,&object->node);
		efi_file_close_object(object);
		free(object);
	}
	while(state->volumes){
		container_val(volume,list_first(state->volumes),efi_file_volume,node);
		list_obj_strip(&state->volumes,&volume->node);
		efi_protocol_remove_handle(domain,volume->handle);
		(void)efi_domain_free_owned(domain,volume->backing,1);
		free(volume);
	}
	for(size_t i=0;i<ARRAY_SIZE(state->arenas);i++)if(state->arenas[i])
		(void)efi_domain_free_owned(domain,state->arenas[i],1);
	(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static const efi_provider_ops filesystem_provider={
	.type=EFI_PROVIDER_FILESYSTEM,
	.create=create_filesystem,
	.refresh=refresh_volumes,
	.destroy=destroy_filesystem,
	.invoke=efi_file_invoke,
	.image_source=efi_filesystem_image_source,
	.file_path=efi_filesystem_file_path,
};

REGISTER_EFI_PROVIDER(filesystem_provider);
