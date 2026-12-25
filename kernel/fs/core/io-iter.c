/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs.h"
#include<kernel/fs/uio.h>
#include<kernel/fs/perm.h>
#include<kernel/task/signal.h>

#define BLOCK_BOUNCE_BYTES (128U*1024U)

static int bounce_io(file*fo,struct iov_iter*iter,off_t*pos,bool write){
	fs_driver*drv=file_driver(fo);
	bool positioned=pos||fo->positional_io;
	size_t buffer_size=PAGE_SIZE;
	if(fo->type==FILE_BLOCK&&has_bit(fo->flags,FILE_DIRECT)&&fo->ops&&
		fo->ops->direct_alignment)
		buffer_size=MAX(buffer_size,fo->ops->direct_alignment(fo));
	/* A disk takes one large request much faster than many of a page. */
	size_t large=fo->type==FILE_BLOCK?MIN(iov_iter_count(iter),(size_t)BLOCK_BOUNCE_BYTES):0;
	void*buffer=large>buffer_size?malloc(large):NULL;
	int r=0;
	if(buffer)buffer_size=large;
	else if(!(buffer=malloc(buffer_size)))return ENOMEM;
	while(iov_iter_count(iter)){
		size_t want=MIN(iov_iter_count(iter),buffer_size),used=0;
		struct iov_iter cursor=*iter;
		off_t offset=0,start=0;
		if(signal_pending_fatal(task_current())){r=EINTR;break;}
		if(positioned){
			if(pos)offset=*pos;
			else if((r=file_get_pos(fo,&offset)))break;
			start=offset;
		}
		if(write){
			want=copy_from_iter(buffer,want,&cursor);
			if(!want){r=EFAULT;break;}
			if(fo->ops)r=fo->ops->write(fo,buffer,want,&used,positioned?&offset:NULL);
			else r=drv->fs_write(fo,buffer,want,&used,positioned?&offset:NULL);
			if(used>want){r=EIO;break;}
			iov_iter_advance(iter,used);
		}else{
			if(fo->ops)r=fo->ops->read(fo,buffer,want,&used,positioned?&offset:NULL);
			else r=drv->fs_read(fo,buffer,want,&used,positioned?&offset:NULL);
			if(used>want){r=EIO;break;}
			size_t copied=copy_to_iter(buffer,used,iter);
			if(copied<used){
				if(offset>=start&&(uint64_t)(offset-start)==used)offset=start+copied;
				r=EFAULT;
			}
			used=copied;
		}
		if(positioned){
			/* A failed user copy must not consume the unread file suffix. */
			if(pos)*pos=offset;
			else{
				int error=file_set_pos(fo,offset);
				if(!r)r=error;
			}
		}
		if(r||used<want)break;
	}
	free(buffer);
	return r;
}

static int file_iter_io(file*fo,struct iov_iter*iter,off_t*pos,bool write){
	fs_driver*drv;
	file_perm_change*change=NULL;
	off_t append_pos=0,append_start=0,*io_pos=pos;
	size_t count;
	filesystem*reserved_fs=NULL;
	bool locked=false,appending=false,reservation_attempted=false;
	int r=0;
	if(!fo||!iter||iter->data_source!=write)return EINVAL;
	count=iov_iter_count(iter);
	if(pos&&*pos<0)return EINVAL;
	if(fo->type==FILE_FOLDER)return EISDIR;
	if(!has_bit(fo->flags,write?FILE_WRITE:FILE_READ))return EACCES;
	/* Asked on every transfer: the caller may have been handed the file, or relabelled. */
	if((r=security_file_permission(fo,write?FILE_WRITE:FILE_READ)))return r;
	if(write&&file_is_extent_pinned(fo))return ETXTBSY;
	if(write&&fo->url_view)return EROFS;
	drv=file_driver(fo);
	if(fo->ops){
		if(write?!fo->ops->write_iter&&!fo->ops->write:!fo->ops->read_iter&&!fo->ops->read)return ENOTSUP;
	}else{
		if(!drv)return EBADF;
		if(write&&(file_mount_flags(fo)&MS_RDONLY))return EROFS;
		if(write?!drv->fs_write_iter&&!drv->fs_write:!drv->fs_read_iter&&!drv->fs_read)return ENOTSUP;
	}
	if(!count)return 0;
	if(write&&!fo->ops&&!drv->write_skips_perm_lock&&
		!(change=file_perm_change_begin(fo)))return ENOMEM;
	if(!pos&&file_has_generic_pos(fo)){
		if((r=mutex_lock_uninterruptible(&fo->pos_lock)))goto done;
		locked=true;
	}
	if(pos||fo->positional_io||locked){
		off_t offset;
		if(pos)offset=*pos;
		else if((r=file_get_pos(fo,&offset)))goto done;
		if(offset<0||count>(uint64_t)INT64_MAX-offset){r=EINVAL;goto done;}
	}
	/* Linux also applies O_APPEND to positioned writes. */
	if(write&&!fo->ops&&has_bit(fo->flags,FILE_APPEND)){
		size_t size=0;
		if((r=file_get_size(fo,&size)))goto done;
		if(size>INT64_MAX||count>(uint64_t)INT64_MAX-size){r=EFBIG;goto done;}
		append_pos=append_start=(off_t)size;
		io_pos=&append_pos;
		appending=true;
	}
	if(change&&(r=file_drop_privs_locked(fo)))goto done;
	if(write&&!reservation_attempted){
		reservation_attempted=true;
		if((r=file_writeback_reserve(fo,&reserved_fs)))goto done;
	}
	if(write&&fo->f_mapping)mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
	if(fo->ops){
		if(write&&fo->ops->write_iter)r=fo->ops->write_iter(fo,iter,io_pos);
		else if(!write&&fo->ops->read_iter)r=fo->ops->read_iter(fo,iter,io_pos);
		else r=bounce_io(fo,iter,io_pos,write);
	}else if(write&&drv->fs_write_iter)r=drv->fs_write_iter(fo,iter,io_pos);
	else if(!write&&drv->fs_read_iter)r=drv->fs_read_iter(fo,iter,io_pos);
	else r=bounce_io(fo,iter,io_pos,write);
	if(write&&!fo->ops&&r)filesystem_write_failed(fo->fs,r);
	if(write&&fo->f_mapping)mutex_unlock(&fo->f_mapping->size_lock);
	if(appending&&count>iov_iter_count(iter)){
		off_t end=append_start+(off_t)(count-iov_iter_count(iter));
		if(pos)*pos=end;
		else{
			int error=file_set_pos(fo,end);
			if(!r)r=error;
		}
	}
	if(write&&count>iov_iter_count(iter)){
		int wb=file_mark_writeback(fo,count-iov_iter_count(iter));
		if(wb&&!r)r=wb;
	}
done:
	file_writeback_release_reservation(fo,reserved_fs);
	// not across the wait for the device
	if(locked)mutex_unlock(&fo->pos_lock);
	if(change)file_perm_change_end(change);
	if(write&&count>iov_iter_count(iter)&&
		(fo->type==FILE_NORMAL||fo->type==FILE_BLOCK)&&
		(fo->flags&(FILE_SYNC|FILE_DSYNC))){
		int sync=file_fsync(fo,0,INT64_MAX,!has_bit(fo->flags,FILE_SYNC));
		if(sync&&!fo->ops)filesystem_write_failed(fo->fs,sync);
		if(sync)r=sync;
	}
	return r;
}

int file_read_iter(file*fo,struct iov_iter*iter,off_t*pos){
	return file_iter_io(fo,iter,pos,false);
}

int file_write_iter(file*fo,struct iov_iter*iter,off_t*pos){
	return file_iter_io(fo,iter,pos,true);
}
