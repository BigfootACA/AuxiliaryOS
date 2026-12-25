/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File position and size
 *
 * A driver only has to implement fs_set_pos/fs_get_pos when a position means
 * something unusual for it (a device, a stream). Everything else gets a
 * position kept in file.pos by the core.
 *
 */

#include"fs.h"
#include<fcntl.h>
#include<kernel/fs/metadata.h>

int file_add_pos(file*fo,int64_t pos){
	off_t off=0;
	if(unlikely(!fo))RET(EINVAL);
	// -INT64_MIN is undefined, so it can never reach the checks below
	if(unlikely(pos==INT64_MIN))RET(EINVAL);
	CHKRET(file_get_pos(fo,&off));
	// refuse to seek before the start or past the top of off_t
	if(unlikely(pos<0&&off< -pos))RET(EINVAL);
	if(unlikely(pos>0&&off>INT64_MAX-pos))RET(EOVERFLOW);
	off+=pos;
	CHKRET(file_set_pos(fo,off));
	return 0;
}

int file_set_pos(file*fo,off_t pos){
	fs_driver*drv;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(pos<0))RET(EINVAL);
	if(fo->ops&&fo->ops->set_pos)return fo->ops->set_pos(fo,pos);
	if((drv=file_driver(fo))){
		if(drv->fs_set_pos)return drv->fs_set_pos(fo,pos);
		if(drv->fs_check_pos)CHKRET(drv->fs_check_pos(fo,pos));
	}
	fo->pos=pos;
	return 0;
}

int file_get_pos(file*fo,off_t*pos){
	fs_driver*drv;
	if(unlikely(!fo||!pos))RET(EINVAL);
	if(fo->ops&&fo->ops->get_pos)return fo->ops->get_pos(fo,pos);
	if((drv=file_driver(fo))&&drv->fs_get_pos)
		return drv->fs_get_pos(fo,pos);
	*pos=fo->pos;
	return 0;
}

int file_get_pos_snapshot(file *fo, off_t *pos)
{
	if (!fo || !pos)
		RET(EINVAL);
	bool locked = file_has_generic_pos(fo);
	if (locked)
		(void)mutex_lock_uninterruptible(&fo->pos_lock);
	int result = file_get_pos(fo, pos);
	if (locked)
		mutex_unlock(&fo->pos_lock);
	return result;
}

int file_get_size(file*fo,size_t*size){
	fs_driver*drv;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(fo->ops&&fo->ops->get_size){
		*size=0;
		return fo->ops->get_size(fo,size);
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_get_size))RET(ENOTSUP);
	*size=0;
	return drv->fs_get_size(fo,size);
}

int file_get_size64(file*fo,uint64_t*size){
	fs_driver*drv;
	size_t narrow;
	int r;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(fo->ops){
		if(fo->ops->get_size64){
			*size=0;
			return fo->ops->get_size64(fo,size);
		}
		if(fo->ops->get_size){
			*size=0;
			r=fo->ops->get_size(fo,&narrow);
			if(!r)*size=narrow;
			return r;
		}
		return ENOTSUP;
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(drv->fs_get_size64){
		*size=0;
		return drv->fs_get_size64(fo,size);
	}
	if((r=file_get_size(fo,&narrow))!=0)return r;
	*size=narrow;
	return 0;
}

/*
 * Timestamps are optional: a filesystem that keeps none reports zeroes, the
 * same answer stat() gave everywhere before any of them did.
 */
int file_get_times(file*fo,file_times*times){
	fs_driver*drv;
	file_metadata metadata={0};
	if(unlikely(!fo||!times))RET(EINVAL);
	memzero(times,sizeof(*times));
	if(fo->ops&&fo->ops->get_times)return fo->ops->get_times(fo,times);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(drv->fs_get_times)return drv->fs_get_times(fo,times);
	if(!fo->ops&&drv->fs_get_metadata){
		int r=drv->fs_get_metadata(fo,&metadata);
		if(r)return r;
		if(!(metadata.fields&(FILE_METADATA_ACCESS|FILE_METADATA_MODIFY)))RET(ENOTSUP);
		*times=metadata.times;
		return 0;
	}
	RET(ENOTSUP);
}

int file_seek(file*fo,off_t off,int whence,off_t*pos){
	int r=0;
	uint64_t size=0;
	off_t base=0,want;
	bool locked;
	if(unlikely(!fo||!pos))RET(EINVAL);
	locked=file_has_generic_pos(fo);
	// only file I/O holds it, which no signal is to make a program see
	if(locked)(void)mutex_lock_uninterruptible(&fo->pos_lock);
	switch(whence){
		case SEEK_SET:
			break;
		case SEEK_CUR:
			r=file_get_pos(fo,&base);
			break;
		case SEEK_END:
			r=file_get_size64(fo,&size);
			if(r==0){
				if(size>INT64_MAX)r=EOVERFLOW;
				else
				base=(off_t)size;
			}
			break;
		default:
			r=EINVAL;
			break;
	}
	if(r==0){
		if(off==INT64_MIN||(off<0&&base< -off)||(off>0&&base>INT64_MAX-off))r=EINVAL;
		else{
			want=base+off;
			if(want<0)r=EINVAL;
			else if((r=file_set_pos(fo,want))==0)*pos=want;
		}
	}
	if(locked)mutex_unlock(&fo->pos_lock);
	return r;
}
