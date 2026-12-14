/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File mapping and whole file reads
 *
 */

#include"fs.h"
#include<kernel/mm/vma.h>

int file_mapping_policy(file*fo,file_flag access){
	if(!fo||!access)return EINVAL;
	if(unlikely(has_bit(access,FILE_WRITE)&&!has_bit(fo->flags,FILE_WRITE)))return EACCES;
	if(unlikely(fo->type==FILE_NORMAL&&has_bit(access,FILE_WRITE)&&
		(filesystem_mount_flags(fo)&MS_RDONLY)))return EROFS;
	if(unlikely(has_bit(access,FILE_EXEC)&&(filesystem_mount_flags(fo)&MS_NOEXEC)))return EACCES;
	return 0;
}

typedef struct file_mapping_mount{
	filesystem*fs;
	uint64_t mount_id;
	uint64_t revoke_flags;
}file_mapping_mount;

static bool mapping_matches_mount(const file*fo,const void*data){
	const file_mapping_mount*match=data;
	return fo&&fo->fs==match->fs&&fo->mount_id==match->mount_id;
}

static bool mapping_matches_fs(const file*fo,const void*data){
	const file_mapping_mount*match=data;
	return fo&&fo->fs==match->fs;
}

static bool mapping_matches_policy(
	const file*fo,const vm_area*area,const void*data
){
	const file_mapping_mount*match=data;
	(void)fo;
	if(match->revoke_flags&MS_NOEXEC)
		if(has_bit(area->prot,VM_EXEC))return true;
	if(match->revoke_flags&MS_RDONLY)
		if(has_bit(area->flags,VM_SHARED)&&has_bit(area->prot,VM_WRITE))return true;
	return false;
}

void file_mapping_invalidate_mount(
	filesystem*fs,uint64_t mount_id,uint64_t old_flags,uint64_t new_flags
){
	uint64_t revoke=(new_flags&(MS_RDONLY|MS_NOEXEC))&~old_flags;
	file_mapping_mount match={.fs=fs,.mount_id=mount_id,.revoke_flags=revoke};
	if(!fs)return;
	if(!revoke)return;
	(void)mm_invalidate_file_mappings_if(
		mapping_matches_mount,mapping_matches_policy,&match
	);
	(void)mm_invalidate_private_file_mappings_after_if(
		mapping_matches_mount,mapping_matches_policy,&match,0
	);
}

void file_mapping_invalidate_fs(filesystem*fs,uint64_t flags){
	file_mapping_mount match={.fs=fs,.revoke_flags=flags&MS_RDONLY};
	if(!fs||!match.revoke_flags)return;
	(void)mm_invalidate_file_mappings_if(
		mapping_matches_fs,mapping_matches_policy,&match
	);
	(void)mm_invalidate_private_file_mappings_after_if(
		mapping_matches_fs,mapping_matches_policy,&match,0
	);
}

bool file_mapping_uncached(file*fo){
	while(fo&&fo->ops){
		if(fo->ops->map_uncached)return true;
		file*next=fo->ops->mapped_from?fo->ops->mapped_from(fo):NULL;
		if(next==fo)break;
		fo=next;
	}
	return false;
}

bool file_mapping_external(file*fo){
	while(fo&&fo->ops){
		if(fo->ops->map_external)return true;
		file*next=fo->ops->mapped_from?fo->ops->mapped_from(fo):NULL;
		if(next==fo)break;
		fo=next;
	}
	return false;
}

int file_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	size_t size=0;
	fs_driver*drv;
	if(unlikely(!fo||!addr))RET(EINVAL);
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely(len==0))RET(EINVAL);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	CHKRET(file_mapping_policy(fo,flag));
	if(fo->ops){
		if(unlikely(!fo->ops->map))RET(ENOTSUP);
		if(unlikely(!has_bit(fo->flags,flag&~FILE_EXEC)))RET(EACCES);
		if (unlikely(fo->type == FILE_NORMAL && has_bit(flag, FILE_WRITE) &&
			     (file_mount_flags(fo) & MS_RDONLY)))
			RET(EROFS);
		*addr=0;
		return fo->ops->map(fo,addr,off,len,flag);
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_map))RET(ENOTSUP);
	// a mapping can never grant more than the handle was opened with
	if(unlikely(!has_bit(fo->flags,flag&~FILE_EXEC)))RET(EACCES);
	if (unlikely(fo->type == FILE_NORMAL && has_bit(flag, FILE_WRITE) &&
		     (file_mount_flags(fo) & MS_RDONLY)))
		RET(EROFS);
	// a driver that can report a size must not be asked to map past it
	if(drv->fs_get_size&&drv->fs_get_size(fo,&size)==0){
		if(unlikely((size_t)off>size))RET(EINVAL);
		if(unlikely(len>size-(size_t)off))RET(EINVAL);
	}
	*addr=0;
	return drv->fs_map(fo,addr,off,len,flag);
}

int file_map_ref(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag,struct page**ref){
	size_t size=0;
	fs_driver*drv;
	if(unlikely(!fo||!addr||!ref))RET(EINVAL);
	*ref=NULL;
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely(len==0))RET(EINVAL);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	CHKRET(file_mapping_policy(fo,flag));
	if(fo->ops){
		if(unlikely(!fo->ops->map&&!fo->ops->map_ref))RET(ENOTSUP);
		if(unlikely(!has_bit(fo->flags,flag&~FILE_EXEC)))RET(EACCES);
		if (unlikely(fo->type == FILE_NORMAL && has_bit(flag, FILE_WRITE) &&
			     (file_mount_flags(fo) & MS_RDONLY)))
			RET(EROFS);
		*addr=0;
		if(fo->ops->map_ref)
			return fo->ops->map_ref(fo,addr,off,len,flag,ref);
		return fo->ops->map(fo,addr,off,len,flag);
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_map&&!drv->fs_map_ref))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,flag&~FILE_EXEC)))RET(EACCES);
	if (unlikely(fo->type == FILE_NORMAL && has_bit(flag, FILE_WRITE) &&
		     (file_mount_flags(fo) & MS_RDONLY)))
		RET(EROFS);
	if(drv->fs_get_size&&drv->fs_get_size(fo,&size)==0){
		if(unlikely((size_t)off>size))RET(EINVAL);
		if(unlikely(len>size-(size_t)off))RET(EINVAL);
	}
	*addr=0;
	if(drv->fs_map_ref)return drv->fs_map_ref(fo,addr,off,len,flag,ref);
	return drv->fs_map(fo,addr,off,len,flag);
}

/*
 * Read a whole file into a freshly allocated buffer. The buffer is one byte
 * longer than the file and that byte is zeroed, so the result can also be
 * used directly as a string. The caller frees it.
 */
int file_read_all(file*fo,void**data,size_t*len){
	int r;
	void*buff;
	size_t size=0,reads=0;
	if(unlikely(!fo||!data))RET(EINVAL);
	*data=NULL;
	if(len)*len=0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	CHKRET(file_get_size(fo,&size));
	if(unlikely(size==0))RET(ENODATA);
	// guard against a driver reporting a size that cannot be allocated
	if(unlikely(size>=BITMASK(32)))RET(EFBIG);
	if(unlikely(!(buff=mm_mem_alloc(size+1))))RET(ENOMEM);
	memset(buff,0,size+1);
	if(unlikely((r=file_set_pos(fo,0))!=0))goto fail;
	if(unlikely((r=file_read(fo,buff,size,&reads))!=0))goto fail;
	if(unlikely(reads!=size)){
		r=SETERR(EIO);
		goto fail;
	}
	*data=buff;
	if(len)*len=size;
	return 0;
	fail:
	mm_mem_free(buff);
	RET(r);
}
