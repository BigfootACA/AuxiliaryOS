/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * nsfs handles.  A handle is a regular file whose identity is the namespace
 * inode; it pins that namespace after every task is gone.  The Linux ioctls
 * inspect the handle without naming it by a path.
 */
#define TAG "ns"
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<linux/nsfs.h>
#include<fcntl.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsfs.h>
#include<kernel/ns/mnt.h>
#include<kernel/ns/pid.h>
#include<kernel/task/task-api.h>

#define NSFS_MAGIC 0x6e736673U

static filesystem*nsfs_fs;
static spinlock nsfs_lock=spinlock_initiator;

static int nsfs_get_size(file*fo,size_t*size){
	(void)fo;
	if(size)*size=0;
	return 0;
}

static int nsfs_ioctl(file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result){
	ns_common*ns;
	file*handle;
	int fd;
	if(!fo||!result||!(ns=fo->userdata))RET(EINVAL);
	switch(action){
		case NS_GET_NSTYPE:
			*result=ns->type?ns->type->clone_flag:0;
			return 0;
		case NS_GET_MNTNS_ID:
			if(!ns->type||ns->type->index!=NS_MNT)RET(EINVAL);
			/* fall through */
		case NS_GET_ID:
			if(!mm||!value)RET(EFAULT);
			if(mm_copy_to_user(mm,value,&ns->instance,sizeof(ns->instance))!=0)RET(EFAULT);
			*result=0;
			return 0;
		case NS_GET_USERNS:
			if(!ns->owner)RET(EPERM);
			if(nsfs_file_open(ns->owner,&handle)!=0)RET(ENOMEM);
			fd=fd_install(handle,0,FD_CLOEXEC);
			if(fd<0)file_unref(handle);
			if(fd<0)return -fd;
			*result=fd;
			return 0;
		case NS_GET_PARENT:
			if(!ns->type||ns->type->index!=NS_PID)RET(EINVAL);
			{
				pid_namespace*active=pid_ns_active_get(task_current());
				bool visible=active&&pid_ns_is_descendant(
					container_of(ns->parent,pid_namespace,ns),active);
				pid_ns_put(active);
				if(!ns->parent||!visible)RET(EPERM);
			}
			if(nsfs_file_open(ns->parent,&handle)!=0)RET(ENOMEM);
			fd=fd_install(handle,0,FD_CLOEXEC);
			if(fd<0)file_unref(handle);
			if(fd<0)return -fd;
			*result=fd;
			return 0;
		case NS_GET_OWNER_UID:
			RET(EINVAL);
		case NS_GET_PID_FROM_PIDNS:
		case NS_GET_TGID_FROM_PIDNS:
		case NS_GET_PID_IN_PIDNS:
		case NS_GET_TGID_IN_PIDNS:
			RET(EINVAL);
		case NS_MNT_GET_INFO:{
			uint32_t mounts;
			struct mnt_ns_info info={.size=sizeof(info),.mnt_ns_id=ns->instance};
			size_t size=_IOC_SIZE(action);
			if(!ns->type||ns->type->index!=NS_MNT)RET(EINVAL);
			mounts=filesystem_mount_namespace_count(container_of(ns,mnt_namespace,ns));
			info.nr_mounts=mounts?mounts-1:0;
			if(!mm||!value)RET(EFAULT);
			if(size>sizeof(info))size=sizeof(info);
			if(mm_copy_to_user(mm,value,&info,size)!=0)RET(EFAULT);
			*result=0;
			return 0;
		}
		case NS_MNT_GET_NEXT:
		case NS_MNT_GET_PREV:
			RET(ENOENT);
		default:
			RET(ENOTTY);
	}
}

static int nsfs_close(file*fo){
	ns_common*ns=fo?fo->userdata:NULL;
	if(ns)ns_put(ns);
	if(fo)fo->userdata=NULL;
	return 0;
}

static const file_operations nsfs_ops={
	.ioctl=nsfs_ioctl,
	.close=nsfs_close,
	.get_size=nsfs_get_size,
};

static fs_driver nsfs_driver={
	.name="nsfs",
	.sign=NSFS_MAGIC,
};

static filesystem*nsfs_filesystem(void){
	spinlock_lock(&nsfs_lock);
	if(!nsfs_fs){
		nsfs_fs=filesystem_new();
		if(nsfs_fs){
			nsfs_fs->drv=&nsfs_driver;
			strlcpy(nsfs_fs->name,"nsfs",sizeof(nsfs_fs->name));
			/* Keep the pseudo filesystem alive for handles and stats. */
			filesystem_ref(nsfs_fs);
		}
	}
	spinlock_unlock(&nsfs_lock);
	return nsfs_fs;
}

int nsfs_file_open(ns_common*ns,file**out){
	file*fo;
	filesystem*fs;
	if(!ns||!out)RET(EINVAL);
	*out=NULL;
	if(!(fs=nsfs_filesystem())||!(fo=file_new()))RET(ENOMEM);
	fo->type=FILE_NORMAL;
	fo->mode=0444;
	fo->ino=ns->inum;
	fo->ops=&nsfs_ops;
	fo->userdata=ns_get(ns);
	fo->fs=filesystem_ref(fs);
	*out=fo;
	return 0;
}

bool nsfs_file_is(const file*fo){
	return fo&&fo->ops==&nsfs_ops&&fo->userdata;
}

ns_common*nsfs_file_get_ns(const file*fo){
	return nsfs_file_is(fo)?ns_get((ns_common*)fo->userdata):NULL;
}
