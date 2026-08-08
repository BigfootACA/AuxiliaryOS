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
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>
#include<kernel/context.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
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
static spinlock random_lock=spinlock_initiator;
static uint64_t random_state=UINT64_C(0x243f6a8885a308d3);

static uint64_t random_word(void){
	uint64_t value;
	random_state^=(uint64_t)arm_read_cntpct()+UINT64_C(0x9e3779b97f4a7c15);
	random_state+=UINT64_C(0x9e3779b97f4a7c15);
	value=random_state;
	value=(value^(value>>30))*UINT64_C(0xbf58476d1ce4e5b9);
	value=(value^(value>>27))*UINT64_C(0x94d049bb133111eb);
	return value^(value>>31);
}

static void random_fill(void*buffer,size_t length){
	unsigned char*out=buffer;
	spinlock_lock(&random_lock);
	while(length){
		uint64_t value=random_word();
		size_t chunk=MIN(length,sizeof(value));
		memcpy(out,&value,chunk),out+=chunk,length-=chunk;
	}
	spinlock_unlock(&random_lock);
}

static void random_mix(const void*buffer,size_t length){
	const unsigned char*data=buffer;
	spinlock_lock(&random_lock);
	for(size_t i=0;i<length;i++){
		random_state^=data[i];
		random_state*=UINT64_C(0x100000001b3);
		random_state^=random_state>>29;
	}
	spinlock_unlock(&random_lock);
}

static int simple_read(file*fo,void*buff,size_t len,size_t*reads){
	memdev_kind kind=fo->private?*(memdev_kind*)fo->private:MEMDEV_NULL;
	if(unlikely(!buff||!reads))RET(EINVAL);
	*reads=0;
	if(kind==MEMDEV_NULL)return 0;
	if(kind==MEMDEV_KMSG){
		for(;;){
			uint64_t cursor=(uint64_t)fo->pos;
			int r=log_read(&cursor,buff,len,reads);
			fo->pos=(off_t)cursor;
			if(r!=EAGAIN||has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled())return r;
			if(unlikely((r=task_msleep_interruptible(10))!=0))return r;
		}
	}
	if(kind==MEMDEV_RANDOM){
		random_fill(buff,len);
		*reads=len;
		return 0;
	}
	memzero(buff,len);
	*reads=len;
	return 0;
}

static int simple_write(file*fo,const void*buff,size_t len,size_t*writes){
	char line[513];
	const char*message=line;
	log_level level=LOG_NOTICE;
	memdev_kind kind=fo->private?*(memdev_kind*)fo->private:MEMDEV_NULL;
	if(unlikely(!buff||!writes))RET(EINVAL);
	*writes=0;
	if(kind==MEMDEV_FULL)RET(ENOSPC);
	if(kind==MEMDEV_RANDOM)random_mix(buff,len);
	if(kind==MEMDEV_KMSG){
		size_t n=MIN(len,sizeof(line)-1);
		memcpy(line,buff,n),line[n]=0;
		if(n&&line[n-1]=='\n')line[n-1]=0;
		/* Linux /dev/kmsg accepts an optional syslog <facility|level> prefix. */
		if(line[0]=='<'){
			char*end;
			unsigned long priority=strtoul(line+1,&end,10);
			if(end>line+1&&*end=='>'){
				level=(log_level)(priority&7),message=end+1;
			}
		}
		log_printf(level,"%s",message);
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

static int mem_access(file*fo,void*buff,size_t len,size_t*done,bool write){
	memory_map item;
	size_t chunk,total=0;
	uintn_t phys,virt;
	if(unlikely(!fo||!buff||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	while(total<len){
		phys=(uintn_t)fo->pos+total;
		if(unlikely(phys<(uintn_t)fo->pos||!mm_lookup_phy_map_item(&item,phys)))break;
		if(unlikely(write&&!item.flags.bits.writable))break;
		if(unlikely(!write&&!item.flags.bits.readable))break;
		chunk=MIN(len-total,(size_t)(item.base+item.size-phys));
		if(unlikely(chunk==0||(virt=mm_phys_to_virt(phys))==0))break;
		if(write)memcpy((void*)virt,(const char*)buff+total,chunk);
		else memcpy((char*)buff+total,(const void*)virt,chunk);
		total+=chunk;
	}
	fo->pos+=(off_t)total;
	*done=total;
	return total||len==0?0:EFAULT;
}

static int mem_read(file*fo,void*buff,size_t len,size_t*reads){
	return mem_access(fo,buff,len,reads,false);
}

static int mem_write(file*fo,const void*buff,size_t len,size_t*writes){
	return mem_access(fo,(void*)buff,len,writes,true);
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
	.set_pos=simple_set_pos,
	.get_pos=simple_get_pos,
};

static const file_operations mem_ops={
	.read=mem_read,
	.write=mem_write,
	.get_size=mem_get_size,
};

int memdev_init(void){
	int r;
	mode_t rw=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH;
	mode_t rootrw=S_IRUSR|S_IWUSR|S_IRGRP;
	if(unlikely((r=devfs_register("mem",FILE_CHAR,makedev(1,1),rootrw,&mem_ops,NULL))!=0))RET(r);
	if(unlikely((r=devfs_register("null",FILE_CHAR,makedev(1,3),rw,&simple_ops,&kind_null))!=0))RET(r);
	if(unlikely((r=devfs_register("zero",FILE_CHAR,makedev(1,5),rw,&simple_ops,&kind_zero))!=0))RET(r);
	if(unlikely((r=devfs_register("full",FILE_CHAR,makedev(1,7),rw,&simple_ops,&kind_full))!=0))RET(r);
	if(unlikely((r=devfs_register("random",FILE_CHAR,makedev(1,8),rw,&simple_ops,&kind_random))!=0))RET(r);
	if(unlikely((r=devfs_register("urandom",FILE_CHAR,makedev(1,9),rw,&simple_ops,&kind_random))!=0))RET(r);
	if(unlikely((r=devfs_register("kmsg",FILE_CHAR,makedev(1,11),rootrw,&simple_ops,&kind_kmsg))!=0))RET(r);
	return 0;
}
