/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs-iter-count.h"
#include<kernel/fs/uio.h>
#include<kernel/task/signal.h>
#include<errno.h>
#include<string.h>

static int get_size(file*fo,size_t*size){
	fs_iter_count*s=fo->userdata;
	*size=s->size;
	return 0;
}

static void interrupt_io(fs_iter_count*s){
	if(s->interrupt)(void)signal_send(task_current(),SIGUSR1,SI_KERNEL,0);
}

static int legacy_io(file*fo,void*buffer,size_t count,size_t*used,off_t*pos,bool write){
	fs_iter_count*s=fo->userdata;
	size_t offset=(size_t)file_io_offset(fo,pos);
	if(write)s->writes++;else s->reads++;
	*used=0;
	if(write&&s->zero_write)return 0;
	size_t end=write?s->capacity:s->size;
	if(offset>=end)return 0;
	count=MIN(count,end-offset);
	if(s->short_limit)count=MIN(count,s->short_limit);
	if(write)memcpy(s->data+offset,buffer,count);
	else memcpy(buffer,s->data+offset,count);
	*used=count;
	if(write)s->size=MAX(s->size,offset+count);
	if(!s->stationary)file_io_advance(fo,pos,count);
	interrupt_io(s);
	return 0;
}

static int legacy_read(file*fo,void*buffer,size_t count,size_t*used,off_t*pos){
	return legacy_io(fo,buffer,count,used,pos,false);
}

static int legacy_write(file*fo,const void*buffer,size_t count,size_t*used,off_t*pos){
	return legacy_io(fo,(void*)buffer,count,used,pos,true);
}

static int native_io(file*fo,struct iov_iter*iter,off_t*pos,bool write){
	fs_iter_count*s=fo->userdata;
	size_t offset=(size_t)file_io_offset(fo,pos),count=iov_iter_count(iter);
	if(write)s->writes++;else s->reads++;
	if(write&&s->zero_write)return 0;
	size_t end=write?s->capacity:s->size;
	if(offset>=end)return 0;
	count=MIN(count,end-offset);
	if(s->short_limit)count=MIN(count,s->short_limit);
	size_t done=0;
	int r=0;
	while(done<count){
		if(signal_pending_fatal(task_current())){r=EINTR;break;}
		size_t amount=MIN(count-done,PAGE_SIZE);
		size_t used=write?copy_from_iter(s->data+offset+done,amount,iter):
			copy_to_iter(s->data+offset+done,amount,iter);
		done+=used;
		if(done==used)interrupt_io(s);
		if(used<amount){r=EFAULT;break;}
	}
	if(write&&done)s->size=MAX(s->size,offset+done);
	file_io_advance(fo,pos,done);
	return r;
}

static int native_read(file*fo,struct iov_iter*iter,off_t*pos){
	return native_io(fo,iter,pos,false);
}

static int native_write(file*fo,struct iov_iter*iter,off_t*pos){
	return native_io(fo,iter,pos,true);
}

static fs_driver native_driver={
	.name="iter-count",.fs_get_size=get_size,
	.fs_read_iter=native_read,.fs_write_iter=native_write,
};
static fs_driver legacy_driver={
	.name="bounce-count",.fs_get_size=get_size,
	.fs_read=legacy_read,.fs_write=legacy_write,
};

file*fs_iter_count_file(fs_iter_count*state,bool native){
	filesystem*fs=filesystem_new();
	file*fo=file_new();
	if(!fs||!fo){
		if(fs)filesystem_unref(fs);
		if(fo)file_unref(fo);
		return NULL;
	}
	fs->anonymous=true;
	fs->drv=native?&native_driver:&legacy_driver;
	fo->fs=fs;
	fo->userdata=state;
	fo->type=FILE_NORMAL;
	fo->flags=FILE_RW;
	fo->positional_io=true;
	fo->ino=1;
	return fo;
}
