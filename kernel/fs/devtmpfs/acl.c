/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Device-node permissions shared with IPCBUS objects. */
#define TAG "devfs-acl"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/devfs-acl.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/perm.h>

struct devfs_acl{
	spinlock lock;
	unsigned refs;
	file*node;
	bool retired;
};

devfs_acl*devfs_acl_new(void);

devfs_acl*devfs_acl_new(void){
	devfs_acl*acl=zalloc(sizeof(*acl));
	if(!acl)return NULL;
	spinlock_init(&acl->lock);
	acl->refs=1;
	return acl;
}

devfs_acl*devfs_acl_get(devfs_acl*acl){
	if(acl)__atomic_add_fetch(&acl->refs,1,__ATOMIC_RELAXED);
	return acl;
}

void devfs_acl_put(devfs_acl*acl){
	file*node=NULL;
	if(!acl||__atomic_sub_fetch(&acl->refs,1,__ATOMIC_ACQ_REL))return;
	spinlock_lock(&acl->lock);
	node=acl->node;
	acl->node=NULL;
	spinlock_unlock(&acl->lock);
	if(node)file_unref(node);
	free(acl);
}

int devfs_acl_attach(devfs_acl*acl,file*node){
	if(!acl||!node)return EINVAL;
	spinlock_lock(&acl->lock);
	if(acl->retired||acl->node){
		spinlock_unlock(&acl->lock);
		return acl->retired?ENODEV:EBUSY;
	}
	acl->node=file_ref(node);
	spinlock_unlock(&acl->lock);
	return 0;
}

file*devfs_acl_node_ref(devfs_acl*acl){
	file*node=NULL;
	if(!acl)return NULL;
	spinlock_lock(&acl->lock);
	if(!acl->retired&&acl->node)node=file_ref(acl->node);
	spinlock_unlock(&acl->lock);
	return node;
}

void devfs_acl_retire(devfs_acl*acl){
	file*node=NULL;
	if(!acl)return;
	spinlock_lock(&acl->lock);
	acl->retired=true;
	node=acl->node;
	acl->node=NULL;
	spinlock_unlock(&acl->lock);
	if(node)file_unref(node);
}

bool devfs_acl_allows(devfs_acl*acl,const perm_cred*cred,uint32_t want){
	bool allowed=false;
	if(!acl||!cred)return false;
	spinlock_lock(&acl->lock);
	if(!acl->retired&&acl->node)
		allowed=!file_permission_cred(acl->node,cred,want);
	spinlock_unlock(&acl->lock);
	return allowed;
}
