/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs.h"
#include<kernel/fs/metadata.h>

int file_get_metadata_raw(file*fo,file_metadata*metadata){
	fs_driver*drv;
	int r;
	if(unlikely(!fo||!metadata))RET(EINVAL);
	memzero(metadata,sizeof(*metadata));
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(!fo->ops&&drv->fs_get_metadata){
		if((r=drv->fs_get_metadata(fo,metadata)))return r;
		fo->mode=metadata->mode&07777;
		return 0;
	}
	metadata->fields=FILE_METADATA_MODE|FILE_METADATA_ATTRIBUTES;
	metadata->mode=fo->mode&07777;
	if(!(metadata->mode&0222))metadata->attributes=FILE_ATTRIBUTE_READ_ONLY;
	if(file_get_times(fo,&metadata->times)==0)
		metadata->fields|=FILE_METADATA_ACCESS|FILE_METADATA_MODIFY;
	return 0;
}

int file_get_metadata(file*fo,file_metadata*metadata){
	int error=security_inode_getattr(fo);
	if(error)return error;
	return file_get_metadata_raw(fo,metadata);
}

int file_check_metadata(file*fo,const file_metadata*metadata){
	file_metadata current;
	fs_driver*drv;
	int r;
	if(unlikely(!fo||!metadata))RET(EINVAL);
	if(unlikely(metadata->fields&~FILE_METADATA_ALL))RET(EINVAL);
	if(unlikely(metadata->fields&FILE_METADATA_MODE&&metadata->mode&~07777))RET(EINVAL);
	if(unlikely(metadata->fields&FILE_METADATA_ACCESS&&metadata->times.access_nsec>=1000000000))RET(EINVAL);
	if(unlikely(metadata->fields&FILE_METADATA_MODIFY&&metadata->times.modify_nsec>=1000000000))RET(EINVAL);
	if(unlikely(metadata->fields&FILE_METADATA_BIRTH&&metadata->birth_nsec>=1000000000))RET(EINVAL);
	if(unlikely(metadata->fields&FILE_METADATA_ATTRIBUTES&&metadata->attributes&~FILE_ATTRIBUTE_ALL))RET(EINVAL);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(!metadata->fields)return 0;
	if(unlikely(fo->ops||!drv->fs_set_metadata))RET(ENOTSUP);
	if((r=file_get_metadata(fo,&current)))return r;
	if(unlikely(metadata->fields&~current.settable))RET(ENOTSUP);
	if(metadata->fields&FILE_METADATA_ATTRIBUTES){
		if(unlikely(metadata->attributes&~current.settable_attributes))RET(ENOTSUP);
		if(metadata->fields&FILE_METADATA_MODE){
			bool readonly=!(metadata->mode&0222);
			if(unlikely(readonly!=!!(metadata->attributes&FILE_ATTRIBUTE_READ_ONLY)))RET(EINVAL);
		}
	}
	if(drv->fs_check_metadata)return drv->fs_check_metadata(fo,metadata);
	return 0;
}

int file_set_metadata(file*fo,const file_metadata*metadata){
	bool mount_write=false;
	int r;
	if(fo&&fo->url_view)RET(EROFS);
	if((r=security_inode_setattr(fo,metadata?metadata->fields:0)))return r;
	if((r=file_mount_writer_get(fo)))return r;
	mount_write=true;
#ifdef CONFIG_FULL_SELFTEST
	filesystem_test_mutation_hook(fo);
#endif
	if((r=file_check_metadata(fo,metadata)))goto out;
	if(!metadata->fields){
		r=0;
		goto out;
	}
	r=fo->fs->drv->fs_set_metadata(fo,metadata);
	if(r)filesystem_write_failed(fo->fs,r);
out:
	if(mount_write)file_mount_writer_put(fo);
	return r;
}

int filesystem_get_label(filesystem*fs,char*label,size_t capacity){
	if(unlikely(!fs||!fs->drv||!label||!capacity))RET(EINVAL);
	label[0]=0;
	if(fs->drv->fs_get_label)return fs->drv->fs_get_label(fs,label,capacity);
	RET(ENOTSUP);
}

int filesystem_set_label(filesystem*fs,const char*label){
	int r;
	if(unlikely(!fs||!fs->drv||!label))RET(EINVAL);
	if(unlikely(fs->mount_flags&MS_RDONLY||fs->fixed_flags&MS_RDONLY||
		__atomic_load_n(&fs->fs_readonly,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&fs->write_stopped,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&fs->poisoned,__ATOMIC_ACQUIRE)))RET(EROFS);
	if(fs->drv->fs_set_label){
		r=fs->drv->fs_set_label(fs,label);
		if(r)filesystem_write_failed(fs,r);
		return r;
	}
	RET(ENOTSUP);
}
