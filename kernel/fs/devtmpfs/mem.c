/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux memory and logging character devices
 *
 */

#define TAG "memdev"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/unusable.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/task/context.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/poll.h>
#include<platform.h>

typedef enum memdev_kind{
	MEMDEV_NULL,
	MEMDEV_ZERO,
	MEMDEV_FULL,
	MEMDEV_RANDOM,
	MEMDEV_KMSG,
}memdev_kind;

static memdev_kind kind_null=MEMDEV_NULL;
static memdev_kind kind_zero=MEMDEV_ZERO;
static memdev_kind kind_full=MEMDEV_FULL;
static memdev_kind kind_random=MEMDEV_RANDOM;
static memdev_kind kind_kmsg=MEMDEV_KMSG;
static int simple_read(
	file*fo,void*buff,size_t len,size_t*reads,off_t*pos
){
	memdev_kind kind=fo->private?*(memdev_kind*)fo->private:MEMDEV_NULL;
	if(unlikely(!buff||!reads))RET(EINVAL);
	*reads=0;
	if(kind==MEMDEV_NULL)return 0;
	if(kind==MEMDEV_KMSG){
		if(!log_access_root())RET(EACCES);
		for(;;){
			off_t start=file_io_offset(fo,pos);
			uint64_t cursor=(uint64_t)start;
			int r=log_read(&cursor,buff,len,reads);
			file_io_advance(fo,pos,(size_t)(cursor-(uint64_t)start));
			if(r!=EAGAIN||has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled())return r;
			if(unlikely((r=task_msleep_interruptible(10))!=0))return r;
		}
	}
	if(kind==MEMDEV_RANDOM){
		int r=hwrng_read_random(
			buff,len,has_bit(fo->flags,FILE_NONBLOCK)
		);
		if(r)return r;
		*reads=len;
		return 0;
	}
	memzero(buff,len);
	*reads=len;
	return 0;
}

/* One whole record per read, as Linux: a buffer too small for it is EINVAL, never a cut line. */
static int kmsg_read_user(file*fo,struct mm_struct*mm,uintn_t buff,size_t len,size_t*reads){
	size_t size=MIN(len,(size_t)LOG_LINE_MAX),got=0;
	char*line;
	int r;
	if(unlikely(!reads))RET(EINVAL);
	*reads=0;
	if(!log_access_root())RET(EACCES);
	if(unlikely(!(line=malloc(size))))RET(ENOMEM);
	for(;;){
		uint64_t cursor=(uint64_t)fo->pos;
		r=log_read_record(&cursor,line,size,&got);
		fo->pos=(off_t)cursor;
		if(r!=EAGAIN||has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled())break;
		if(unlikely((r=task_msleep_interruptible(10))!=0))break;
	}
	if(!r&&got&&mm_copy_to_user(mm,buff,line,got)!=0)r=EFAULT;
	if(!r)*reads=got;
	free(line);
	return r;
}

static int simple_write(
	file*fo,const void*buff,size_t len,size_t*writes,off_t*pos
){
	char*line=NULL;
	const char*message=line;
	log_level level=LOG_NOTICE;
	uint32_t facility=0;
	memdev_kind kind=fo->private?*(memdev_kind*)fo->private:MEMDEV_NULL;
	(void)pos;
	if(unlikely(!buff||!writes))RET(EINVAL);
	*writes=0;
	if(kind==MEMDEV_FULL)RET(ENOSPC);
	if(kind==MEMDEV_KMSG){
		task*t=task_current();
		uint64_t sequence;
		size_t n=len;
		int r;
		if(!log_access_root())RET(EACCES);
		if(!n||n>LOG_LINE_MAX-129U||memchr(buff,0,n))RET(EINVAL);
		if(unlikely(!(line=malloc(n+1))))RET(ENOMEM);
		memcpy(line,buff,n),line[n]=0;
		if(line[n-1]=='\n')line[--n]=0;
		/* Linux /dev/kmsg accepts an optional syslog <facility|level> prefix. */
		if(line[0]=='<'){
			char*end;
			unsigned long priority=strtoul(line+1,&end,10);
			if(end>line+1&&*end=='>'){
				level=(log_level)(priority&7);
				facility=(uint32_t)(priority>>3);
				message=end+1;
			}
		}
		r=log_write_record(facility,level,message,strlen(message),
			t?t->euid:0,t?t->pid:0,&sequence);
		free(line);
		if(r)RET(r);
	}
	*writes=len;
	return 0;
}

static int simple_set_pos(file*fo,off_t pos){
	(void)pos;
	fo->pos=0;
	return 0;
}

static int simple_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(unlikely(!pos))RET(EINVAL);
	*pos=0;
	return 0;
}

static int mem_access(
	file*fo,void*buff,size_t len,size_t*done,bool write,off_t*pos
){
	memory_map item;
	size_t chunk,total=0;
	uintn_t phys,virt;
	int err=EFAULT;
	off_t off=file_io_offset(fo,pos);
	if(unlikely(!fo||!buff||!done||off<0))RET(EINVAL);
	*done=0;
	while(total<len){
		phys=(uintn_t)off+total;
		if(unlikely(phys<(uintn_t)off||!mm_lookup_phy_map_item(&item,phys)))break;
		if(unlikely(write&&!item.flags.bits.writable))break;
		if(unlikely(!write&&!item.flags.bits.readable))break;
		chunk=MIN(len-total,(size_t)(item.base+item.size-phys));
		/* a page the old system keeps has no linear alias to touch */
		if(unlikely(mm_range_marked(phys,chunk))){
			err=EACCES;
			break;
		}
		if(unlikely(chunk==0||(virt=mm_phys_to_virt(phys))==0))break;
		if(write)memcpy((void*)virt,(const char*)buff+total,chunk);
		else memcpy((char*)buff+total,(const void*)virt,chunk);
		total+=chunk;
	}
	file_io_advance(fo,pos,total);
	*done=total;
	return total||len==0?0:err;
}

static int mem_read(file*fo,void*buff,size_t len,size_t*reads,off_t*pos){
	return mem_access(fo,buff,len,reads,false,pos);
}

static int mem_write(
	file*fo,const void*buff,size_t len,size_t*writes,off_t*pos
){
	return mem_access(fo,(void*)buff,len,writes,true,pos);
}

static int mem_get_size(file*fo,size_t*size){
	(void)fo;
	if(unlikely(!size))RET(EINVAL);
	*size=(size_t)PHY_ADDR_MAX;
	return 0;
}

static const file_operations simple_ops={
	.read=simple_read,
	.write=simple_write,
	.positional_io=true,
	.set_pos=simple_set_pos,
	.get_pos=simple_get_pos,
};

static uint32_t kmsg_poll(file*fo,poll_table*table){
	return log_poll(fo,(uint64_t)fo->pos,table);
}

static const file_operations kmsg_ops={
	.poll=kmsg_poll,
	.read=simple_read,
	.read_user=kmsg_read_user,
	.write=simple_write,
	.positional_io=true,
	.set_pos=simple_set_pos,
	.get_pos=simple_get_pos,
};

static const file_operations mem_ops={
	.read=mem_read,
	.write=mem_write,
	.positional_io=true,
	.get_size=mem_get_size,
};

#ifdef CONFIG_MM_SELFTEST
const file_operations*memdev_test_ops(void){
	return &mem_ops;
}
#endif

int memdev_init(void){
	int r;
	mode_t rw=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH;
	mode_t rootrw=S_IRUSR|S_IWUSR;
	if(unlikely((r=devfs_register("mem",FILE_CHAR,makedev(1,1),rootrw,&mem_ops,NULL))!=0))RET(r);
	if(unlikely((r=devfs_register("null",FILE_CHAR,makedev(1,3),rw,&simple_ops,&kind_null))!=0))RET(r);
	if(unlikely((r=devfs_register("zero",FILE_CHAR,makedev(1,5),rw,&simple_ops,&kind_zero))!=0))RET(r);
	if(unlikely((r=devfs_register("full",FILE_CHAR,makedev(1,7),rw,&simple_ops,&kind_full))!=0))RET(r);
	if(unlikely((r=devfs_register("random",FILE_CHAR,makedev(1,8),rw,&simple_ops,&kind_random))!=0))RET(r);
	if(unlikely((r=devfs_register("urandom",FILE_CHAR,makedev(1,9),rw,&simple_ops,&kind_random))!=0))RET(r);
	if(unlikely((r=devfs_register("kmsg",FILE_CHAR,makedev(1,11),rootrw,&kmsg_ops,&kind_kmsg))!=0))RET(r);
	return 0;
}
