/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File object life cycle
 *
 */

#include"fs.h"
#include <kernel/fs/file-lock.h>
#include <kernel/fs/record-lock.h>
#include <kernel/task/perm.h>

static uint64_t next_file_ino=1;

/* Implemented by the epoll core; removing a watch can drop file references. */
extern void epoll_release_file(file*f);

void file_get_open_cred(const file*fo,perm_cred*cred){
	if(!cred)return;
	if(fo&&fo->open_cred)*cred=*fo->open_cred;
	else perm_cred_current(cred);
}

file*file_ref(file*f){
	if(unlikely(!f))return f;
	spinlock_lock(&fs_lock);
	WARN_ON(f->refcnt<0);
	f->refcnt++;
	spinlock_unlock(&fs_lock);
	return f;
}

int file_ref_count(file*f){
	int refs;
	if(unlikely(!f))return 0;
	spinlock_lock(&fs_lock);
	refs=f->refcnt;
	spinlock_unlock(&fs_lock);
	return refs;
}

void file_fd_ref(file*f){
	if(unlikely(!f))return;
	spinlock_lock(&fs_lock);
	f->fd_refs++;
	spinlock_unlock(&fs_lock);
}

void file_fd_unref(file*f){
	bool last=false;
	if(unlikely(!f))return;
	spinlock_lock(&fs_lock);
	if(WARN_ON(!f->fd_refs)){
		spinlock_unlock(&fs_lock);
		return;
	}
	last=--f->fd_refs==0;
	spinlock_unlock(&fs_lock);
	if (last) {
		file_flock_release(f);
		epoll_release_file(f);
	}
	if(last&&f->ops&&f->ops->last_fd)f->ops->last_fd(f);
}

/*
 * Put @f on the work list if this was its last reference. Until then it is
 * shared, and its release_next belongs to whoever drops that one.
 */
static int file_drop_ref(file*f,file**work){
	void(*ref_changed)(void);
	int left;
	spinlock_lock(&fs_lock);
	if(WARN_ON(f->refcnt<=0)){
		spinlock_unlock(&fs_lock);
		return EINVAL;
	}
	ref_changed=f->ref_changed;
	left=--f->refcnt;
	spinlock_unlock(&fs_lock);
	if(ref_changed)ref_changed();
	if(!left)f->release_next=*work,*work=f;
	return 0;
}

static int file_unref_internal(file*f,bool log_deferred){
	int first_error=0,r;
	file*work=NULL;
	if(f)first_error=file_drop_ref(f,&work);
	while(work){
		int file_error=0;
		file*parent,*alias;
		filesystem*fs;
		struct mount_entry*mount;
		bool borrowed_fs;
		fs_driver*drv;
		f=work;
		work=f->release_next;
		f->release_next=NULL;
		file_flock_release(f);
		file_record_release(f);
		security_file_free(f);
		security_blob_free(f->security);
		/* ops owns state for this open; alias_of only protects shared state below */
		if(f->ops&&f->ops->close){
			r=f->ops->close(f);
			if(r)file_error=r;
		}
		if(f->f_inode){
			struct inode*inode=f->f_inode;
			f->f_inode=NULL;
			iput(inode);
		}
		if(!f->alias_of&&(f->userdata||f->private)&&
			(drv=file_driver(f))&&drv->fs_close){
			r=drv->fs_close(f);
			if(r&&!file_error)file_error=r;
		}
		if(file_error&&!first_error)first_error=file_error;
		if(log_deferred&&file_error)
			log_error("file: deferred close of %s failed: %s",
				f->name[0]?f->name:"<anonymous>",strerror(file_error));
		file_write_access_drop(f);
		/* Detach owned references before freeing; the work list drains them iteratively. */
		parent=f->parent,fs=f->fs;
		alias=f->alias_of;
		mount=f->mount;
		borrowed_fs=f->fs_borrowed;
		f->parent=NULL,f->fs=NULL,f->alias_of=NULL;
		free(f->open_cred),f->open_cred=NULL;
		f->userdata=NULL,f->private=NULL,f->ops=NULL;
		mm_mem_free(f);
		file_mount_put(mount);
		/* Push parent first so an alias is handled before it, as before. */
		if(parent&&(r=file_drop_ref(parent,&work))&&!first_error)first_error=r;
		if(alias){
			spinlock_lock(&fs_lock);
			WARN_ON(!alias->alias_users);
			if(alias->alias_users)alias->alias_users--;
			spinlock_unlock(&fs_lock);
			if((r=file_drop_ref(alias,&work))&&!first_error)first_error=r;
		}
		if(fs&&!borrowed_fs)filesystem_unref(fs);
	}
	return first_error;
}

int file_unref_close(file*f){
	return file_unref_internal(f,false);
}

void file_unref(file*f){
	(void)file_unref_internal(f,true);
}

static file*file_new_with_cred(const perm_cred*cred){
	file*f;
	if(unlikely(!(f=mm_mem_alloc(sizeof(file)))))EPRET(ENOMEM);
	memset(f,0,sizeof(file));
	int error=security_blob_alloc(SECURITY_BLOB_FILE,&f->security);
	if(!error)error=security_file_alloc(f);
	if(!error&&!(f->open_cred=zalloc(sizeof(*f->open_cred))))error=ENOMEM;
	if(error){
		free(f->open_cred);
		security_file_free(f);
		security_blob_free(f->security);
		mm_mem_free(f);
		EPRET(error);
	}
	/* The credential is initialized before this file can be published. */
	if(cred)*f->open_cred=*cred;
	else perm_cred_current(f->open_cred);
	mutex_init(&f->pos_lock,"file-position");
	mutex_init(&f->f_writeback_lock,"file-writeback");
	f->f_ra.ra_pages=FILE_RA_MAX_PAGES;
	f->type=FILE_NORMAL;
	file_ref(f);
	/* Drivers replace this with their backing inode identity when available. */
	spinlock_lock(&fs_lock);
	f->ino=next_file_ino++;
	if(unlikely(next_file_ino==0))next_file_ino=1;
	spinlock_unlock(&fs_lock);
	return f;
}

file*file_new(void){
	return file_new_with_cred(NULL);
}

static file*file_new_child_cred(
	file*parent,const char*name,file_type type,const perm_cred*cred
){
	file*f;
	if(unlikely(!parent||!name||!name[0]))EPRET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX))EPRET(ENAMETOOLONG);
	if(unlikely(!(f=file_new_with_cred(cred))))return NULL;
	strlcpy(f->name,name,sizeof(f->name));
	f->type=type;
	// a child keeps its parent and its filesystem alive
	f->parent=file_ref(parent);
	f->fs=filesystem_ref(parent->fs);
	f->mount=file_mount_ref(parent->mount);
	f->mount_id=parent->mount_id;
	f->url_view=parent->url_view;
	return f;
}

file*file_new_child(file*parent,const char*name,file_type type){
	return file_new_child_cred(parent,name,type,NULL);
}

file*file_new_child_open_cred(file*parent,const char*name,file_type type){
	return file_new_child_cred(parent,name,type,parent?parent->open_cred:NULL);
}

void file_set_mount(file*fo,struct mount_entry*mount){
	struct mount_entry*old=fo->mount;
	fo->mount=file_mount_ref(mount);
	fo->mount_id=file_mount_id(mount);
	file_mount_put(old);
}

file*file_new_alias(file*source,file*parent,const char*name){
	file*f;
	if(unlikely(!source||!parent||!name||!name[0]))EPRET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX))EPRET(ENAMETOOLONG);
	if(unlikely(!(f=file_new())))return NULL;
	f->alias_of=file_ref(source);
	f->fs_borrowed=true;
	f->parent=file_ref(parent);
	/* alias_of keeps the source and its owned filesystem reference alive */
	f->fs=source->fs;
	spinlock_lock(&fs_lock);
	source->alias_users++;
	spinlock_unlock(&fs_lock);
	f->userdata=source->userdata;
	f->f_mapping=source->f_mapping;
	f->type=source->type;
	f->mode=source->mode;
	f->owner_uid=source->owner_uid;
	f->owner_gid=source->owner_gid;
	f->owner_valid=source->owner_valid;
	f->url_view=source->url_view;
	f->rdev=source->rdev;
	f->ino=source->ino;
	f->f_inode=igrab(source->f_inode);
	f->mount_id=source->mount_id;
	strlcpy(f->name,name,sizeof(f->name));
	return f;
}

file*file_new_mount_view(file*source,struct mount_entry*mount){
	file*f;
	if(unlikely(!source))return NULL;
	if(unlikely(!(f=file_new())))return NULL;
	f->alias_of=file_ref(source);
	f->parent=source->parent?file_ref(source->parent):NULL;
	f->fs=source->fs?filesystem_ref(source->fs):NULL;
	spinlock_lock(&fs_lock);
	source->alias_users++;
	spinlock_unlock(&fs_lock);
	f->userdata=source->userdata;
	f->f_mapping=source->f_mapping;
	f->type=source->type;
	f->mode=source->mode;
	f->owner_uid=source->owner_uid;
	f->owner_gid=source->owner_gid;
	f->owner_valid=source->owner_valid;
	f->url_view=source->url_view;
	f->rdev=source->rdev;
	f->ino=source->ino;
	f->f_inode=igrab(source->f_inode);
	f->flags=source->flags;
	f->mount_id=mount?file_mount_id(mount):source->mount_id;
	strlcpy(f->name,source->name,sizeof(f->name));
	file_set_mount(f,mount);
	return f;
}
