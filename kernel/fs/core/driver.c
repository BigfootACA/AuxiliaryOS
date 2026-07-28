/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem driver registry and mounting
 *
 */

#include"fs.h"

typedef struct fs_driver_entry{
	list list;
	fs_driver*drv;
}fs_driver_entry;

static list*fs_drivers=NULL;
static spinlock drv_lock=spinlock_initiator;

static fs_driver*lookup_locked(const char*name){
	list*l;
	if((l=list_first(fs_drivers)))do{
		container_val(e,l,fs_driver_entry,list);
		if(unlikely(!e->drv))continue;
		if(strncmp(e->drv->name,name,sizeof(e->drv->name))!=0)continue;
		return e->drv;
	}while((l=list_next(l)));
	return NULL;
}

int fs_driver_register(fs_driver*drv){
	fs_driver_entry*e;
	if(unlikely(!drv||!drv->name[0]))RET(EINVAL);
	// a driver that cannot look anything up is of no use to the core
	if(unlikely(!drv->fs_open))RET(EINVAL);
	spinlock_lock(&drv_lock);
	if(unlikely(lookup_locked(drv->name))){
		spinlock_unlock(&drv_lock);
		RET(EEXIST);
	}
	if(unlikely(!(e=zalloc(sizeof(fs_driver_entry))))){
		spinlock_unlock(&drv_lock);
		RET(ENOMEM);
	}
	e->drv=drv;
	list_obj_add(&fs_drivers,&e->list);
	spinlock_unlock(&drv_lock);
	log_debug("registered filesystem driver %s",drv->name);
	return 0;
}

fs_driver*fs_driver_lookup(const char*name){
	fs_driver*drv;
	if(unlikely(!name||!name[0]))EPRET(EINVAL);
	spinlock_lock(&drv_lock);
	drv=lookup_locked(name);
	spinlock_unlock(&drv_lock);
	if(unlikely(!drv))EPRET(ENODEV);
	return drv;
}

void fs_driver_dump(void){
	list*l;
	size_t cnt=0;
	spinlock_lock(&drv_lock);
	if((l=list_first(fs_drivers)))do{
		container_val(e,l,fs_driver_entry,list);
		if(unlikely(!e->drv))continue;
		cnt++;
		log_info("filesystem driver %s",e->drv->name);
	}while((l=list_next(l)));
	spinlock_unlock(&drv_lock);
	log_info("%"FMT_S" filesystem drivers registered",cnt);
}

/*
 * Attach a filesystem to a folder.
 *
 * Only the root can be mounted on today, and that restriction is enforced
 * rather than left as a trap. A mount is recorded on one particular file
 * object, but there is no dentry cache, so every path resolution builds
 * fresh objects from the parent's driver (see file_new_child()). The root is
 * the one folder that is never re-resolved, so it is the only place where
 * recording the filesystem on the object actually sticks.
 *
 * Supporting a mount anywhere else needs a mount table keyed on the resolved
 * path, consulted by file_lookup() after each component. Until that exists,
 * accepting such a mount would create a filesystem that no lookup can ever
 * see and that filesystem_umount() can never reach, so it is refused.
 */
int filesystem_mount(
	file*at,
	const char*driver,
	const char*name,
	void*userdata,
	filesystem**out
){
	filesystem*fs;
	fs_driver*drv;
	if(unlikely(!at||!driver))RET(EINVAL);
	if(unlikely(at->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(at!=filesystem_get_root()))RET(ENOTSUP);
	// one filesystem per mount point, umount first to replace it
	if(unlikely(at->fs))RET(EBUSY);
	if(unlikely(!(drv=fs_driver_lookup(driver))))RET(ENODEV);
	if(unlikely(!(fs=filesystem_new())))RET(ENOMEM);
	fs->drv=drv;
	fs->userdata=userdata;
	strlcpy(fs->name,name?:driver,sizeof(fs->name));
	/*
	 * The mount point and the filesystem reference each other so that
	 * neither can go away while the other is in use. filesystem_umount()
	 * is what breaks the cycle.
	 */
	fs->mount=file_ref(at);
	at->fs=filesystem_ref(fs);
	filesystem_unref(fs);
	if(out)*out=at->fs;
	log_info("mounted %s (%s) on %s",fs->name,drv->name,at->name[0]?at->name:"/");
	return 0;
}

int filesystem_umount(file*at){
	filesystem*fs;
	if(unlikely(!at))RET(EINVAL);
	if(unlikely(!(fs=at->fs)))RET(EINVAL);
	// only the folder the filesystem was mounted on may unmount it
	if(unlikely(fs->mount!=at))RET(EINVAL);
	log_info("unmounting %s from %s",fs->name,at->name[0]?at->name:"/");
	// break the cycle: drop the mount point first, then our own reference
	at->fs=NULL;
	fs->mount=NULL;
	file_unref(at);
	filesystem_unref(fs);
	return 0;
}
