/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"
#include"../../execution/service-time.h"
#include<kernel/fs/perm.h>
#include<kernel/ns/capable.h>

static uint64_t file_attributes(const file_metadata*metadata,file*f){
	uint64_t attributes=f->type==FILE_FOLDER?EFI_FILE_DIRECTORY:0;
	if(metadata->attributes&FILE_ATTRIBUTE_READ_ONLY)attributes|=EFI_FILE_READ_ONLY;
	if(metadata->attributes&FILE_ATTRIBUTE_HIDDEN)attributes|=EFI_FILE_HIDDEN;
	if(metadata->attributes&FILE_ATTRIBUTE_SYSTEM)attributes|=EFI_FILE_SYSTEM;
	if(metadata->attributes&FILE_ATTRIBUTE_ARCHIVE)attributes|=EFI_FILE_ARCHIVE;
	return attributes;
}

static file_attribute host_attributes(uint64_t value){
	file_attribute attributes=0;
	if(value&EFI_FILE_READ_ONLY)attributes|=FILE_ATTRIBUTE_READ_ONLY;
	if(value&EFI_FILE_HIDDEN)attributes|=FILE_ATTRIBUTE_HIDDEN;
	if(value&EFI_FILE_SYSTEM)attributes|=FILE_ATTRIBUTE_SYSTEM;
	if(value&EFI_FILE_ARCHIVE)attributes|=FILE_ATTRIBUTE_ARCHIVE;
	return attributes;
}

static void encode_time(int64_t seconds,uint64_t nanoseconds,efi_time*output){
	timespec time={.tv_sec=seconds,.tv_nsec=nanoseconds};
	(void)efi_time_from_timespec(&time,EFI_UNSPECIFIED_TIMEZONE,0,output);
}

int efi_file_build_info(file*f,bool root,void**buffer,size_t*size){
	char16 name[FILE_NAME_MAX*2];
	size_t units=0,length=0;
	file_metadata metadata;
	int r=efi_file_utf16_encode(root?"":f->name,name,ARRAY_SIZE(name),&units);
	if(r)return r;
	if((r=file_get_metadata(f,&metadata)))return r;
	if(f->type!=FILE_FOLDER&&(r=file_get_size(f,&length)))return r;
	*size=offsetof(efi_file_info,file_name)+units*sizeof(char16);
	efi_file_info*info=zalloc(*size);
	if(!info)return ENOMEM;
	info->size=*size;
	info->file_size=length;
	info->physical_size=metadata.fields&FILE_METADATA_ALLOCATION?metadata.allocated_size:length;
	if(metadata.fields&FILE_METADATA_BIRTH)encode_time(metadata.birth,metadata.birth_nsec,&info->ctime);
	if(metadata.fields&FILE_METADATA_ACCESS)encode_time(metadata.times.access,metadata.times.access_nsec,&info->atime);
	if(metadata.fields&FILE_METADATA_MODIFY)encode_time(metadata.times.modify,metadata.times.modify_nsec,&info->mtime);
	info->attr=file_attributes(&metadata,f);
	memcpy(info->file_name,name,units*sizeof(char16));
	*buffer=info;
	return 0;
}

static int volume_info(efi_file_object*object,bool label_only,void**buffer,size_t*size){
	char label[FILE_NAME_MAX];
	char16 encoded[FILE_NAME_MAX*2];
	size_t units=0;
	struct statfs stats;
	int r=filesystem_get_label(object->file->fs,label,sizeof(label));
	if(r==ENOTSUP)label[0]=0;
	else if(r)return r;
	if((r=efi_file_utf16_encode(label,encoded,ARRAY_SIZE(encoded),&units)))return r;
	if((r=file_statfs(object->file,&stats)))return r;
	size_t prefix=label_only?0:offsetof(efi_file_system_info,vol_label);
	*size=prefix+units*sizeof(char16);
	void*data=zalloc(*size);
	if(!data)return ENOMEM;
	if(!label_only){
		efi_file_system_info*info=data;
		info->size=*size;
		info->read_only=!!(object->file->fs->mount_flags&MS_RDONLY);
		uint64_t unit=stats.f_frsize;
		info->vol_size=unit&&stats.f_blocks>UINT64_MAX/unit?UINT64_MAX:unit*stats.f_blocks;
		info->free_space=unit&&stats.f_bavail>UINT64_MAX/unit?UINT64_MAX:unit*stats.f_bavail;
		info->block_size=stats.f_bsize;
	}
	memcpy((uint8_t*)data+prefix,encoded,units*sizeof(char16));
	*buffer=data;
	return 0;
}

efi_status efi_file_get_information(efi_domain*domain,efi_file_object*object,const uint64_t*args){
	efi_guid guid;
	uintn_t capacity;
	void*buffer=NULL;
	size_t size=0;
	if(!efi_service_protocol_output(domain->mm,args[2],sizeof(capacity))||
		mm_copy_from_user(domain->mm,&capacity,args[2],sizeof(capacity))||
		mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	int r;
	if(!memcmp(&guid,&gEfiFileInfoGuid,sizeof(guid)))r=efi_file_build_info(object->file,file_same_inode(object->file,object->root),&buffer,&size);
	else if(!memcmp(&guid,&gEfiFileSystemInfoGuid,sizeof(guid)))r=volume_info(object,false,&buffer,&size);
	else if(!memcmp(&guid,&gEfiFileSystemVolumeLabelInfoIdGuid,sizeof(guid)))r=volume_info(object,true,&buffer,&size);
	else return EFI_UNSUPPORTED;
	if(r)return efi_file_errno(r);
	efi_status status=EFI_SUCCESS;
	uintn_t required=size;
	if(mm_copy_to_user(domain->mm,args[2],&required,sizeof(required)))status=EFI_INVALID_PARAMETER;
	else if(capacity<size)status=EFI_BUFFER_TOO_SMALL;
	else if(!args[3]||mm_copy_to_user(domain->mm,args[3],buffer,size))status=EFI_INVALID_PARAMETER;
	free(buffer);
	return status;
}

static bool zero_time(const efi_time*time){
	efi_time zero={0};
	return !memcmp(time,&zero,sizeof(zero));
}

static int requested_time(const efi_time*time,int64_t old_sec,uint64_t old_nsec,int64_t*sec,uint64_t*nsec,bool*changed){
	*changed=false;
	if(zero_time(time))return 0;
	timespec value;
	if(!efi_time_to_timespec(time,&value))return EINVAL;
	*sec=value.tv_sec,*nsec=value.tv_nsec;
	*changed=*sec!=old_sec||*nsec!=old_nsec;
	return 0;
}

static int rename_file(efi_file_object*object,const char*name){
	file*f=object->file,*folder=NULL,*existing=NULL;
	char*path=strdup(name);
	if(!path)return ENOMEM;
	int r=0;
	if(!name[0]||!strcmp(name,f->name))goto done;
	if(file_same_inode(f,object->root)){
		r=EACCES;
		goto done;
	}
	char*last=strrchr(path,'/');
	const char*component=last?last+1:path;
	if(last){
		*last=0;
		bool created=false;
		r=efi_file_resolve(object->root,f->parent,path[0]?path:"/",EFI_FILE_MODE_READ,0,&folder,&created);
		if(r)goto done;
	}else folder=file_ref(f->parent);
	if(!component[0]||!strcmp(component,".")||!strcmp(component,".."))r=EINVAL;
	else if(!file_lookup(folder,&existing,component,FILE_READ))r=EEXIST;
	else r=file_rename(f,folder,component);
done:
	file_unref(existing);
	file_unref(folder);
	free(path);
	return r;
}

static int owner_permission(file*f){
	file_perm perm;
	perm_cred cred;
	int r=file_get_perm(f,&perm);
	if(r)return r;
	perm_cred_current(&cred);
	if(!perm_is_owner(&cred,perm.uid))r=EACCES;
	file_perm_fini(&perm);
	return r;
}

static efi_status set_file_info(efi_file_object*object,const void*data,size_t length){
	const efi_file_info*info=data;
	size_t prefix=offsetof(efi_file_info,file_name);
	if(length<prefix+sizeof(char16)||info->size<prefix+sizeof(char16)||info->size>length)return EFI_BAD_BUFFER_SIZE;
	if(info->attr&~EFI_FILE_VALID_ATTR)return EFI_INVALID_PARAMETER;
	if(!!(info->attr&EFI_FILE_DIRECTORY)!=(object->file->type==FILE_FOLDER))return EFI_ACCESS_DENIED;
	char name[FILE_PATH_MAX];
	int r=efi_file_utf16_decode(info->file_name,(info->size-prefix)/sizeof(char16),name,sizeof(name));
	if(r)return EFI_INVALID_PARAMETER;
	file_metadata current,request={0};
	size_t size=0;
	if((r=file_get_metadata(object->file,&current)))return efi_file_errno(r);
	if(object->file->type!=FILE_FOLDER&&(r=file_get_size(object->file,&size)))return efi_file_errno(r);
	bool resize=object->file->type!=FILE_FOLDER&&info->file_size!=size;
	bool rename=name[0]&&strcmp(name,object->file->name);
	bool changed=false;
	r=requested_time(&info->ctime,current.birth,current.birth_nsec,&request.birth,&request.birth_nsec,&changed);
	if(r)return EFI_INVALID_PARAMETER;
	if(changed)request.fields|=FILE_METADATA_BIRTH;
	r=requested_time(&info->atime,current.times.access,current.times.access_nsec,&request.times.access,&request.times.access_nsec,&changed);
	if(r)return EFI_INVALID_PARAMETER;
	if(changed)request.fields|=FILE_METADATA_ACCESS;
	r=requested_time(&info->mtime,current.times.modify,current.times.modify_nsec,&request.times.modify,&request.times.modify_nsec,&changed);
	if(r)return EFI_INVALID_PARAMETER;
	if(changed)request.fields|=FILE_METADATA_MODIFY;
	if(!(object->mode&EFI_FILE_MODE_WRITE)&&(resize||rename||request.fields))return EFI_ACCESS_DENIED;
	request.attributes=host_attributes(info->attr);
	if(request.attributes!=current.attributes)request.fields|=FILE_METADATA_ATTRIBUTES;
	if(info->file_size>SIZE_MAX||info->file_size>INT64_MAX)return EFI_INVALID_PARAMETER;
	if((r=file_check_metadata(object->file,&request)))return efi_file_errno(r);
	if(request.fields&&(r=owner_permission(object->file)))return efi_file_errno(r);
	/* Range/capability validation precedes persistent effects. */
	if(rename&&(r=rename_file(object,name)))return efi_file_errno(r);
	if(resize&&(r=file_truncate(object->file,info->file_size)))return efi_file_errno(r);
	return efi_file_errno(file_set_metadata(object->file,&request));
}

efi_status efi_file_set_information(efi_domain*domain,efi_file_object*object,const uint64_t*args){
	efi_guid guid;
	if(mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	bool file_info=!memcmp(&guid,&gEfiFileInfoGuid,sizeof(guid));
	bool system_info=!memcmp(&guid,&gEfiFileSystemInfoGuid,sizeof(guid));
	bool label_info=!memcmp(&guid,&gEfiFileSystemVolumeLabelInfoIdGuid,sizeof(guid));
	if(!file_info&&!system_info&&!label_info)return EFI_UNSUPPORTED;
	if(object->file->fs->mount_flags&MS_RDONLY)return EFI_WRITE_PROTECTED;
	size_t prefix=file_info?offsetof(efi_file_info,file_name):system_info?offsetof(efi_file_system_info,vol_label):0;
	if(args[2]<prefix+sizeof(char16))return EFI_BAD_BUFFER_SIZE;
	if(args[2]>prefix+FILE_PATH_MAX*sizeof(char16))return EFI_INVALID_PARAMETER;
	void*data=malloc(args[2]);
	if(!data)return EFI_OUT_OF_RESOURCES;
	efi_status status=EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,args[3],args[2]))goto done;
	if(file_info)status=set_file_info(object,data,args[2]);
	else{
		size_t length=args[2];
		if(system_info){
			efi_file_system_info*info=data;
			if(info->size<prefix+sizeof(char16)||info->size>length){
				status=EFI_BAD_BUFFER_SIZE;
				goto done;
			}
			length=info->size;
		}
		char label[FILE_NAME_MAX];
		int r=efi_file_utf16_decode((char16*)((uint8_t*)data+prefix),(length-prefix)/sizeof(char16),label,sizeof(label));
		/* A disk was asked already whether it may be written. */
		if(!r&&object->volume->kind==EFI_FILE_VOLUME_MOUNT&&!efi_domain_capable(domain,NS_CAP_SYS_ADMIN))r=EACCES;
		if(!r)r=filesystem_set_label(object->file->fs,label);
		status=efi_file_errno(r);
	}
done:
	free(data);
	return status;
}
