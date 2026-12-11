/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<linux/sync_file.h>
#include<kernel/dma/sync-file.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/wait-event.h>

#define SYNC_FILE_MAX_FENCES 1024U

typedef struct sync_file sync_file;
typedef struct sync_file_leaf{
	dma_fence*fence;
	dma_fence_cb cb;
	sync_file*owner;
}sync_file_leaf;
struct sync_file{
	wait_queue wait;
	char name[32];
	unsigned count;
	sync_file_leaf leaves[];
};

static void fence_wake(dma_fence*f,dma_fence_cb*cb){
	(void)f;
	sync_file_leaf*leaf=container_of(cb,sync_file_leaf,cb);
	wait_queue_wake_all(&leaf->owner->wait);
}

static int sync_file_close(file*fo){
	sync_file*s=fo->private;
	for(unsigned i=0;i<s->count;i++){
		dma_fence_remove_callback(s->leaves[i].fence,&s->leaves[i].cb);
		dma_fence_put(s->leaves[i].fence);
	}
	free(s);
	fo->private=NULL;
	return 0;
}

static int fence_info(dma_fence*f,struct sync_fence_info*info){
	uintn_t flags=spinlock_lock_irqsave(f->lock);
	*info=(struct sync_fence_info){.status=f->signaled?(f->error?:1):0,
		.timestamp_ns=f->signaled?f->timestamp_ns:0};
	strlcpy(info->obj_name,f->ops->get_timeline_name(f),sizeof(info->obj_name));
	strlcpy(info->driver_name,f->ops->get_driver_name(f),sizeof(info->driver_name));
	spinlock_unlock_irqrestore(f->lock,flags);
	return info->status;
}

static int sync_file_leaf_status(sync_file*s){
	int error=0;
	bool pending=false;
	for(unsigned i=0;i<s->count;i++){
		int status=dma_fence_get_status(s->leaves[i].fence);
		if(!status)pending=true;
		else if(status<0&&!error)error=status;
	}
	return pending?0:error?:1;
}

int sync_file_status(file*fo){
	if(!sync_file_is_file(fo))return -EINVAL;
	return sync_file_leaf_status(fo->private);
}

int sync_file_wait(file*fo,uint64_t timeout_ms){
	if(!sync_file_is_file(fo))return -EINVAL;
	sync_file*s=fo->private;
	int r=wait_event_timeout(&s->wait,sync_file_leaf_status(s),timeout_ms);
	if(r)return r;
	r=sync_file_leaf_status(s);
	return r<0?r:0;
}

static uint32_t sync_file_poll(file*fo,poll_table*table){
	sync_file*s=fo->private;
	poll_wait_key(fo,&s->wait,table,POLLIN);
	return sync_file_leaf_status(s)?POLLIN:0;
}

static int sync_file_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result);
static const file_operations sync_file_ops={
	.close=sync_file_close,.poll=sync_file_poll,.ioctl=sync_file_ioctl,
};

bool sync_file_is_file(const file*fo){return fo&&fo->ops==&sync_file_ops;}

static file*create_set(dma_fence**fences,unsigned count,const char*name){
	sync_file*s=zalloc(sizeof(*s)+count*sizeof(*s->leaves));
	file*fo=file_new();
	if(!s||!fo){free(s);file_unref(fo);EPRET(ENOMEM);}
	s->wait=wait_queue_initiator("sync-file");
	s->count=count;
	if(name&&*name)strlcpy(s->name,name,sizeof(s->name));
	else snprintf(s->name,sizeof(s->name),"%s-%s%llu-%llu",
		fences[0]->ops->get_driver_name(fences[0]),fences[0]->ops->get_timeline_name(fences[0]),
		(unsigned long long)fences[0]->context,(unsigned long long)fences[0]->seqno);
	for(unsigned i=0;i<count;i++){
		sync_file_leaf*leaf=&s->leaves[i];
		leaf->fence=dma_fence_get(fences[i]);
		leaf->owner=s;
		(void)dma_fence_add_callback(leaf->fence,&leaf->cb,fence_wake);
	}
	fo->ops=&sync_file_ops,fo->private=s;
	fo->type=FILE_NORMAL,fo->mode=S_IRUSR,fo->flags=FILE_READ;
	strlcpy(fo->name,"anon_inode:[sync_file]",sizeof(fo->name));
	return fo;
}

file*sync_file_create(dma_fence*fence){
	if(!fence)EPRET(EINVAL);
	return create_set(&fence,1,NULL);
}

static bool fence_first(dma_fence*a,dma_fence*b){
	if(a->context!=b->context)return a->context<b->context;
	if(a->seqno!=b->seqno)return a->seqno>b->seqno;
	return (uintptr_t)a<(uintptr_t)b;
}

static file*merge_files(sync_file*a,sync_file*b,const char*name){
	unsigned capacity=a->count+b->count,left=0,right=0,unique=0;
	dma_fence**fences=malloc(capacity*sizeof(*fences));
	if(!fences)EPRET(ENOMEM);
	/* A timeline may retire out of order; keep its latest point only. */
	while(left<a->count||right<b->count){
		dma_fence*x=left<a->count?a->leaves[left].fence:NULL;
		dma_fence*y=right<b->count?b->leaves[right].fence:NULL;
		bool take_left=!y||(x&&fence_first(x,y));
		dma_fence*f=take_left?x:y;
		if(take_left)left++;else right++;
		if(!unique||f->context!=fences[unique-1]->context)fences[unique++]=f;
	}
	file*fo=NULL;
	if(unique>SYNC_FILE_MAX_FENCES)errno=E2BIG;
	else fo=create_set(fences,unique,name);
	free(fences);
	return fo;
}

static int ioctl_merge(sync_file*s,uintn_t value,mm_struct*mm){
	struct sync_merge_data data;
	if(mm_copy_from_user(mm,&data,value,sizeof(data)))return EFAULT;
	if(data.flags||data.pad)return EINVAL;
	file*second=fd_get(data.fd2);
	if(!sync_file_is_file(second)){file_unref(second);return ENOENT;}
	data.name[sizeof(data.name)-1]=0;
	file*joined=merge_files(s,second->private,data.name);
	file_unref(second);
	if(!joined)return errno?:ENOMEM;
	int fd=fd_reserve(0),r=0;
	if(fd<0){file_unref(joined);return -fd;}
	data.fence=fd;
	if(mm_copy_to_user(mm,value,&data,sizeof(data)))r=EFAULT;
	else if((r=fd_install_reserved(fd,joined,FD_CLOEXEC))>=0)return 0;
	else r=-r;
	fd_unreserve(fd);
	file_unref(joined);
	return r;
}

static int ioctl_info(sync_file*s,uintn_t value,mm_struct*mm){
	struct sync_file_info info;
	if(mm_copy_from_user(mm,&info,value,sizeof(info)))return EFAULT;
	if(info.flags||info.pad)return EINVAL;
	if(info.num_fences){
		if(info.num_fences<s->count)return EINVAL;
		if(info.sync_fence_info>UINTPTR_MAX)return EFAULT;
		size_t size=s->count*sizeof(struct sync_fence_info);
		struct sync_fence_info*details=zalloc(size);
		if(!details)return ENOMEM;
		for(unsigned i=0;i<s->count;i++)fence_info(s->leaves[i].fence,&details[i]);
		int r=mm_copy_to_user(mm,(uintn_t)info.sync_fence_info,details,size);
		free(details);
		if(r)return EFAULT;
	}
	info.status=sync_file_leaf_status(s);
	info.num_fences=s->count;
	strlcpy(info.name,s->name,sizeof(info.name));
	return mm_copy_to_user(mm,value,&info,sizeof(info))?EFAULT:0;
}

static int sync_file_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	sync_file*s=fo->private;
	*result=0;
	if(action!=SYNC_IOC_MERGE&&action!=SYNC_IOC_FILE_INFO&&action!=SYNC_IOC_SET_DEADLINE)return ENOTTY;
	if(value>UINTPTR_MAX)return EFAULT;
	if(action==SYNC_IOC_MERGE)return ioctl_merge(s,(uintn_t)value,mm);
	if(action==SYNC_IOC_FILE_INFO)return ioctl_info(s,(uintn_t)value,mm);
	struct sync_set_deadline deadline;
	if(mm_copy_from_user(mm,&deadline,(uintn_t)value,sizeof(deadline)))return EFAULT;
	if(deadline.pad)return EINVAL;
	for(unsigned i=0;i<s->count;i++)dma_fence_set_deadline(s->leaves[i].fence,deadline.deadline_ns);
	return 0;
}
