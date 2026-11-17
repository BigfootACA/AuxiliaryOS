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
#include"block-volume-private.h"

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

filesystem*filesystem_ref_live(filesystem*f){
	if(!f)return NULL;
	spinlock_lock(&fs_lock);
	bool live=f->refcnt>0;
	if(live)f->refcnt++;
	spinlock_unlock(&fs_lock);
	return live?f:NULL;
}

static void filesystem_put(filesystem*f,bool cached){
	int left;
	file*mount;
	fs_driver*drv;
	void(*source_release)(void*source);
	void*source;
	if(unlikely(!f))return;
	spinlock_lock(&fs_lock);
	if(WARN_ON(f->refcnt<=0)){
		spinlock_unlock(&fs_lock);
		return;
	}
	if(cached)f->cache_refs--;
	left=--f->refcnt;
	if(!left)filesystem_block_volume_begin_release_locked(f);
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
	dcache_invalidate(f);
	security_sb_free(f);
	security_blob_free(f->security);
	if(drv&&drv->fs_umount&&f->userdata)drv->fs_umount(f);
	filesystem_block_volume_end_release(f);
	source_release=f->source_release;
	source=f->source;
	/*
	 * The mount point holds a reference on us and we hold one on it, so
	 * filesystem_umount() has to break the cycle before this can be
	 * reached. Clear it out anyway so an unbalanced refcount does not
	 * leave a dangling pointer behind.
	 */
	mount=f->mount;
	f->mount=NULL,f->drv=NULL,f->source=NULL,f->source_release=NULL,f->userdata=NULL;
	mm_mem_free(f);
	if(mount)file_unref(mount);
	if(source_release)source_release(source);
}

void filesystem_unref(filesystem*f){
	filesystem_put(f,false);
}

filesystem*filesystem_cache_ref(filesystem*f){
	spinlock_lock(&fs_lock);
	f->refcnt++;f->cache_refs++;
	spinlock_unlock(&fs_lock);
	return f;
}

void filesystem_cache_unref(filesystem*f){
	filesystem_put(f,true);
}

filesystem*filesystem_new(void){
	filesystem*f;
	uint32_t minor;
	if(unlikely(!(f=mm_mem_alloc(sizeof(filesystem)))))EPRET(ENOMEM);
	memset(f,0,sizeof(filesystem));
	int error=security_blob_alloc(SECURITY_BLOB_SUPERBLOCK,&f->security);
	if(!error)error=security_sb_alloc(f);
	if(error){security_sb_free(f);security_blob_free(f->security);mm_mem_free(f);EPRET(error);}
	mutex_init(&f->f_writeback_lock,"filesystem-writeback");
	mutex_init(&f->namespace_lock,"fs-namespace");
	filesystem_ref(f);
	/* Major zero is Linux's anonymous-device namespace for pseudo filesystems. */
	spinlock_lock(&fs_lock);
	minor=next_anon_dev++;
	if(unlikely(next_anon_dev==0))next_anon_dev=1;
	spinlock_unlock(&fs_lock);
	f->dev=makedev(0,minor);
	return f;
}
