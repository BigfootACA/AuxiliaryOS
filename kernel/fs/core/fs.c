/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem object life cycle
 *
 */

#include"fs.h"

spinlock fs_lock=spinlock_initiator;
static uint32_t next_anon_dev=1;

filesystem*filesystem_ref(filesystem*f){
	if(unlikely(!f))return f;
	spinlock_lock(&fs_lock);
	WARN_ON(f->refcnt<0);
	f->refcnt++;
	spinlock_unlock(&fs_lock);
	return f;
}

void filesystem_unref(filesystem*f){
	int left;
	file*mount;
	fs_driver*drv;
	if(unlikely(!f))return;
	spinlock_lock(&fs_lock);
	if(WARN_ON(f->refcnt<=0)){
		spinlock_unlock(&fs_lock);
		return;
	}
	left=--f->refcnt;
	spinlock_unlock(&fs_lock);
	if(left!=0)return;
	/*
	 * A detached filesystem can still be referenced by open files.  Its
	 * driver state must consequently outlive the mount-table entry and is
	 * released only with the last such handle.  Calling fs_umount() from
	 * filesystem_umount() used to leave those handles pointing at freed
	 * superblock data.
	 */
	drv=f->drv;
	if(drv&&drv->fs_umount&&f->userdata)drv->fs_umount(f);
	/*
	 * The mount point holds a reference on us and we hold one on it, so
	 * filesystem_umount() has to break the cycle before this can be
	 * reached. Clear it out anyway so an unbalanced refcount does not
	 * leave a dangling pointer behind.
	 */
	mount=f->mount;
	f->mount=NULL,f->drv=NULL,f->source=NULL,f->userdata=NULL;
	mm_mem_free(f);
	if(mount)file_unref(mount);
}

filesystem*filesystem_new(void){
	filesystem*f;
	uint32_t minor;
	if(unlikely(!(f=mm_mem_alloc(sizeof(filesystem)))))EPRET(ENOMEM);
	memset(f,0,sizeof(filesystem));
	filesystem_ref(f);
	/* Major zero is Linux's anonymous-device namespace for pseudo filesystems. */
	spinlock_lock(&fs_lock);
	minor=next_anon_dev++;
	if(unlikely(next_anon_dev==0))next_anon_dev=1;
	spinlock_unlock(&fs_lock);
	f->dev=makedev(0,minor);
	return f;
}
