/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File read and write
 *
 */

#include"fs.h"
#include<kernel/fs/perm.h>
#include<kernel/fs/uio.h>

static bool native_iter(file*fo,bool write){
	fs_driver*drv=file_driver(fo);
	if(fo->ops)return write?fo->ops->write_iter!=NULL:fo->ops->read_iter!=NULL;
	return drv&&(write?drv->fs_write_iter!=NULL:drv->fs_read_iter!=NULL);
}

static int buffer_iter_io(file*fo,void*buffer,size_t length,size_t*used,off_t*pos,bool write){
	struct kvec vec={buffer,length};
	struct iov_iter iter;
	iov_iter_kvec(&iter,write?ITER_SOURCE:ITER_DEST,&vec,1,length);
	int r=write?file_write_iter(fo,&iter,pos):file_read_iter(fo,&iter,pos);
	if(used)*used=length-iov_iter_count(&iter);
	return r;
}

static int file_writeback_callback(void*private){
	file*fo=private;
	fs_driver*drv;
	int r;
	if(fo->ops)r=fo->ops->sync?fo->ops->sync(fo):0;
	else if(unlikely(!(drv=file_driver(fo))))r=EBADF;
	else if(drv->fs_writeback)r=drv->fs_writeback(fo,0,INT64_MAX,0);
	else if(drv->fs_fsync)r=drv->fs_fsync(fo,0,INT64_MAX,true);
	else r=drv->fs_sync?drv->fs_sync(fo->fs):0;
	if(r)log_warn("writeback failed for %s: %s",fo->fs?fo->fs->name:"?",strerror(r));
	return r;
}

static void file_writeback_release(void*private){
	file*fo=private;
	bool drop=false;
	mutex_lock_uninterruptible(&fo->f_writeback_lock);
	/* A writer may have requeued the same entry while release was pending. */
	if(fo->f_writeback_ref&&!fo->f_writeback.queued){
		fo->f_writeback_ref=false;
		drop=true;
	}
	mutex_unlock(&fo->f_writeback_lock);
	if(drop)file_unref(fo);
}

int file_mark_writeback(file*fo,size_t bytes){
	unsigned pages;
	bool took_ref=false,drop_ref=false;
	int r;
	if(!fo||!bytes||(fo->type!=FILE_NORMAL&&fo->type!=FILE_BLOCK))return 0;
	pages=(unsigned)((bytes+PAGE_SIZE-1)/PAGE_SIZE);
	if(!pages)return EOVERFLOW;
	mutex_lock_uninterruptible(&fo->f_writeback_lock);
	if(!fo->f_writeback_ref){
		file_ref(fo);
		fo->f_writeback_ref=true;
		took_ref=true;
	}
	fo->f_writeback.release=file_writeback_release;
	r=writeback_global_mark_dirty(&fo->f_writeback,pages,
		file_writeback_callback,fo);
	if(r&&took_ref){
		fo->f_writeback_ref=false;
		drop_ref=true;
	}
	mutex_unlock(&fo->f_writeback_lock);
	if(drop_ref)file_unref(fo);
	if(r==EAGAIN){
		/* Finish existing work before synchronously flushing the unqueued write. */
		r=writeback_global_sync();
		if(!r)r=file_writeback_callback(fo);
	}
	return r;
}

static int file_write_sync(file*fo,size_t written,int result){
	int r;
	if(!written||(fo->type!=FILE_NORMAL&&fo->type!=FILE_BLOCK)||
		!(fo->flags&(FILE_SYNC|FILE_DSYNC)))return result;
	r=file_fsync(fo,0,INT64_MAX,!has_bit(fo->flags,FILE_SYNC));
	return r?r:result;
}

int file_read_at(
	file*fo,off_t off,void*buff,size_t to_read,size_t*reads
){
	size_t vreads=0;
	fs_driver*drv;
	int r;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(native_iter(fo,false))return buffer_iter_io(fo,buff,to_read,reads,&off,false);
	if((r=security_file_permission(fo,FILE_READ)))return r;
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!has_bit(fo->flags,FILE_READ)))RET(EACCES);
	if(fo->ops){
		if(unlikely(!fo->ops->read))RET(ENOTSUP);
		r=fo->ops->read(fo,buff,to_read,&vreads,&off);
	}else{
		if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
		if(unlikely(!drv->fs_read))RET(ENOTSUP);
		r=drv->fs_read(fo,buff,to_read,&vreads,&off);
	}
	if(reads)*reads=vreads;
	return r;
}

int file_write_at(
	file*fo,off_t off,const void*buff,size_t to_write,size_t*writes
){
	size_t vwrites=0;
	fs_driver*drv;
	file_perm_change*change=NULL;
	bool size_locked=false;
	int r;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(native_iter(fo,true)){
		r=buffer_iter_io(fo,(void*)buff,to_write,writes,&off,true);
		if(writes&&*writes){
			int wb=file_mark_writeback(fo,*writes);
			if(!r)r=wb;
		}
		return r;
	}
	if((r=security_file_permission(fo,FILE_WRITE)))return r;
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
	if(fo->url_view)RET(EROFS);
	if(fo->ops){
		if(unlikely(!fo->ops->write))RET(ENOTSUP);
		if(fo->f_mapping)mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
		r=fo->ops->write(fo,buff,to_write,&vwrites,&off);
		if(fo->f_mapping)mutex_unlock(&fo->f_mapping->size_lock);
	}else{
		if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
		if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
		if(unlikely(!drv->fs_write))RET(ENOTSUP);
		if(unlikely(!(change=file_perm_change_begin(fo))))RET(ENOMEM);
		r=to_write?file_drop_privs_locked(fo):0;
		if(!r&&fo->f_mapping){
			mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
			size_locked=true;
		}
		if(!r)r=drv->fs_write(fo,buff,to_write,&vwrites,&off);
		if(size_locked)mutex_unlock(&fo->f_mapping->size_lock);
		file_perm_change_end(change);
	}
	if(writes)*writes=vwrites;
	if(vwrites){
		int wb=file_mark_writeback(fo,vwrites);
		if(wb&&!r)r=wb;
	}
	return file_write_sync(fo,vwrites,r);
}

/*
 * Read and write at an explicit offset, leaving the handle's own position
 * exactly where it was. That is what POSIX pread and pwrite promise, and
 * without it a file mapped into an address space would have its position
 * dragged around by every page fault that read through it.
 */
int file_pread(file*fo,off_t off,void*buff,size_t to_read){
	size_t reads=0;
	int r;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(to_read==0))return 0;
	if(unlikely((r=file_read_at(fo,off,buff,to_read,&reads))!=0))RET(r);
	if(unlikely(reads!=to_read))RET(EIO);
	return 0;
}

static int file_direct_at(file*fo,off_t off,void*buff,size_t length,
	bool write){
	size_t done=0;
	int r;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(length==0))return 0;
	if(unlikely((r=security_file_permission(fo,write?FILE_WRITE:FILE_READ))))
		return r;
	if(unlikely(off<0))RET(EINVAL);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!has_bit(fo->flags,write?FILE_WRITE:FILE_READ)))RET(EACCES);
	if(write&&fo->url_view)RET(EROFS);
	if(unlikely(!fo->ops))RET(EINVAL);
	if(write){
		if(unlikely(!fo->ops->write_direct))RET(EINVAL);
		r=fo->ops->write_direct(fo,buff,length,&done,&off);
	}else{
		if(unlikely(!fo->ops->read_direct))RET(EINVAL);
		r=fo->ops->read_direct(fo,buff,length,&done,&off);
	}
	if(unlikely(r))return r;
	return done==length?0:EIO;
}

int file_pread_direct(file*fo,off_t off,void*buff,size_t to_read){
	return file_direct_at(fo,off,buff,to_read,false);
}

int file_pwrite(file*fo,off_t off,const void*buff,size_t to_write){
	size_t writes=0;
	int r;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(unlikely(to_write==0))return 0;
	if(unlikely((r=file_write_at(fo,off,buff,to_write,&writes))!=0))RET(r);
	if(unlikely(writes!=to_write))RET(EIO);
	return 0;
}

int file_pwrite_direct(file*fo,off_t off,const void*buff,size_t to_write){
	return file_direct_at(fo,off,(void*)buff,to_write,true);
}

int file_read(file*fo,void*buff,size_t to_read,size_t*reads){
	int ret;
	bool locked;
	/*
	 * The driver's counter always starts at zero. It used to be seeded
	 * from *reads, so a caller that passed an uninitialized variable made
	 * the driver report a bogus count.
	 */
	size_t vreads=0;
	fs_driver*drv;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(native_iter(fo,false))return buffer_iter_io(fo,buff,to_read,reads,NULL,false);
	if((ret=security_file_permission(fo,FILE_READ)))return ret;
	if(reads)*reads=0;
	if(unlikely(to_read==0))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(fo->ops){
		if(unlikely(!fo->ops->read))RET(ENOTSUP);
		if(unlikely(!has_bit(fo->flags,FILE_READ)))RET(EACCES);
		ret=fo->ops->read(fo,buff,to_read,&vreads,NULL);
		if(reads)*reads=vreads;
		return ret;
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_read))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_READ)))RET(EACCES);
	locked=file_has_generic_pos(fo);
	if(locked&&unlikely((ret=mutex_lock(&fo->pos_lock))!=0))RET(ret);
	ret=drv->fs_read(fo,buff,to_read,&vreads,NULL);
	if(locked)mutex_unlock(&fo->pos_lock);
	if(reads)*reads=vreads;
	return ret;
}

int file_read_user(
	file*fo,struct mm_struct*mm,uintn_t buff,size_t to_read,size_t*reads
){
	size_t vreads=0;
	int r;
	if(unlikely(!fo||!mm))RET(EINVAL);
	if((r=security_file_permission(fo,FILE_READ)))return r;
	if(unlikely(!buff))RET(EFAULT);
	if(reads)*reads=0;
	if(unlikely(!to_read))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!fo->ops||!fo->ops->read_user))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_READ)))RET(EACCES);
	r=fo->ops->read_user(fo,mm,buff,to_read,&vreads);
	if(reads)*reads=vreads;
	return r;
}

int file_write(file*fo,const void*buff,size_t to_write,size_t*writes){
	int ret;
	bool locked;
	file_perm_change*change=NULL;
	size_t vwrites=0;
	fs_driver*drv;
	bool size_locked=false;
	if(unlikely(!fo||!buff))RET(EINVAL);
	if(native_iter(fo,true)){
		ret=buffer_iter_io(fo,(void*)buff,to_write,writes,NULL,true);
		if(writes&&*writes){
			int wb=file_mark_writeback(fo,*writes);
			if(!ret)ret=wb;
		}
		return ret;
	}
	if((ret=security_file_permission(fo,FILE_WRITE)))return ret;
	if(writes)*writes=0;
	if(unlikely(to_write==0))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(fo->ops){
		if(unlikely(!fo->ops->write))RET(ENOTSUP);
		if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
		if(fo->f_mapping)mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
		ret=fo->ops->write(fo,buff,to_write,&vwrites,NULL);
		if(fo->f_mapping)mutex_unlock(&fo->f_mapping->size_lock);
		if(writes)*writes=vwrites;
		return file_write_sync(fo,vwrites,ret);
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_write))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
	if(fo->url_view)RET(EROFS);
	if(unlikely(!(change=file_perm_change_begin(fo))))RET(ENOMEM);
	if(unlikely((ret=file_drop_privs_locked(fo))!=0)){
		file_perm_change_end(change);
		return ret;
	}
	locked=file_has_generic_pos(fo);
	if(locked&&unlikely((ret=mutex_lock(&fo->pos_lock))!=0)){
		file_perm_change_end(change);
		RET(ret);
	}
	/*
	 * O_APPEND is a property of the description, so every writer sharing
	 * this handle lands at the end of the file rather than wherever the
	 * last one of them happened to leave the position.
	 */
	if(unlikely(has_bit(fo->flags,FILE_APPEND))){
		size_t size=0;
		if((ret=file_get_size(fo,&size))!=0)goto done;
		if(size>INT64_MAX){ret=EOVERFLOW;goto done;}
		if((ret=file_set_pos(fo,(off_t)size))!=0)goto done;
	}
	if(fo->f_mapping){
		mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
		size_locked=true;
	}
	ret=drv->fs_write(fo,buff,to_write,&vwrites,NULL);
done:
	if(locked)mutex_unlock(&fo->pos_lock);
	if(size_locked)mutex_unlock(&fo->f_mapping->size_lock);
	file_perm_change_end(change);
	if(writes)*writes=vwrites;
	if(vwrites){
		int wb=file_mark_writeback(fo,vwrites);
		if(wb&&!ret)ret=wb;
	}
	return file_write_sync(fo,vwrites,ret);
}

int file_write_user(
	file*fo,struct mm_struct*mm,uintn_t buff,size_t to_write,size_t*writes
){
	size_t vwrites=0;
	int r;
	if(unlikely(!fo||!mm))RET(EINVAL);
	if((r=security_file_permission(fo,FILE_WRITE)))return r;
	if(unlikely(!buff))RET(EFAULT);
	if(writes)*writes=0;
	if(unlikely(!to_write))return 0;
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(unlikely(!fo->ops||!fo->ops->write_user))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
	r=fo->ops->write_user(fo,mm,buff,to_write,&vwrites);
	if(writes)*writes=vwrites;
	if(vwrites){
		int wb=file_mark_writeback(fo,vwrites);
		if(wb&&!r)r=wb;
	}
	return file_write_sync(fo,vwrites,r);
}

bool file_is_pipe(file*fo){
	fs_driver*drv=file_driver(fo);
	return drv&&drv->is_pipe;
}

int file_tee(file*in,file*out,size_t len,size_t*copied){
	fs_driver*drv;
	if(copied)*copied=0;
	if(unlikely(!in||!out))RET(EINVAL);
	int error=security_file_permission(in,FILE_READ);
	if(!error)error=security_file_permission(out,FILE_WRITE);
	if(error)return error;
	if(unlikely(!(drv=file_driver(out))||!drv->is_pipe||file_driver(in)!=drv))
		RET(EINVAL);
	if(unlikely(!has_bit(in->flags,FILE_READ)||
		!has_bit(out->flags,FILE_WRITE)))RET(EBADF);
	if(unlikely(!drv->fs_tee))RET(EOPNOTSUPP);
	return drv->fs_tee(in,out,len,copied);
}
