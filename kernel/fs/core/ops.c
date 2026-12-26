/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Remaining file operations
 *
 */

#include"fs.h"
#include<kernel/fs/fiemap.h>
#include<kernel/fs/perm.h>
#include<poll.h>
#include<kernel/task/poll.h>
#include<kernel/task/perm.h>
#include<kernel/task/task-api.h>
#include<kernel/fs/perm.h>

static filesystem_mount_move_commit_test_hook mount_move_commit_test_hook;
static void*mount_move_commit_test_context;
static file_rename_target_test_hook rename_target_test_hook;
static void*rename_target_test_context;

void file_rename_target_set_test_hook(
	file_rename_target_test_hook hook,void*context
){
	rename_target_test_hook=hook;
	rename_target_test_context=context;
}

void filesystem_set_mount_move_commit_test_hook(
	filesystem_mount_move_commit_test_hook hook,void*context
){
	mount_move_commit_test_hook=hook;
	mount_move_commit_test_context=context;
}

bool file_has_flag(file*fo,file_flag flag){
	if(unlikely(!fo))return false;
	return has_bit(fo->flags,flag);
}

uint32_t file_poll(file*fo,poll_table*table){
	fs_driver*drv;
	if(unlikely(!fo))return POLLNVAL;
	if(fo->ops&&fo->ops->poll)return fo->ops->poll(fo,table);
	if(!fo->ops&&(drv=file_driver(fo))&&drv->fs_poll)
		return drv->fs_poll(fo,table);
	/* Linux's no-poll fallback treats an operation as immediately ready. */
	return POLLIN|POLLRDNORM|POLLOUT|POLLWRNORM;
}

bool file_can_poll(file*fo){
	fs_driver*drv;
	if(unlikely(!fo))return false;
	if(fo->ops)return fo->ops->poll!=NULL;
	drv=file_driver(fo);
	return drv&&drv->fs_poll;
}

int file_statfs(file*fo,struct statfs*st){
	int r;
	filesystem*fs;
	fs_driver*drv;
	if(unlikely(!fo||!st))RET(EINVAL);
	if(unlikely(!(fs=fo->fs)||!(drv=fs->drv)))RET(EBADF);
	memzero(st,sizeof(*st));
	if(drv->fs_statfs&&unlikely((r=drv->fs_statfs(fs,st))!=0))RET(r);
	if(!st->f_type)st->f_type=(statfs_word_t)drv->sign;
	if(!st->f_bsize)st->f_bsize=PAGE_SIZE;
	if(!st->f_frsize)st->f_frsize=st->f_bsize;
	if(!st->f_namelen)st->f_namelen=FILE_NAME_MAX-1;
	uint64_t flags=file_mount_flags(fo);
	if(flags&MS_RDONLY)st->f_flags|=ST_RDONLY;
	if(flags&MS_NOSUID)st->f_flags|=ST_NOSUID;
	if(flags&MS_NODEV)st->f_flags|=ST_NODEV;
	if(flags&MS_NOEXEC)st->f_flags|=ST_NOEXEC;
	if(flags&MS_SYNCHRONOUS)st->f_flags|=ST_SYNCHRONOUS;
	if(flags&MS_MANDLOCK)st->f_flags|=ST_MANDLOCK;
	if(flags&MS_NOATIME)st->f_flags|=ST_NOATIME;
	if(flags&MS_NODIRATIME)st->f_flags|=ST_NODIRATIME;
	if(flags&MS_RELATIME)st->f_flags|=ST_RELATIME;
	if(flags&MS_NOSYMFOLLOW)st->f_flags|=ST_NOSYMFOLLOW;
	if(fs->volatile_media)st->f_flags|=ST_VOLATILE;
	st->f_fsid.__val[0]=(int32_t)(uint32_t)fs->dev;
	st->f_fsid.__val[1]=(int32_t)(uint32_t)(fs->dev>>32);
	st->f_flags|=ST_VALID;
	return 0;
}

bool file_can_direct(file*fo){
	fs_driver*drv;
	if(!fo)return false;
	if(fo->ops)return fo->ops->direct_alignment&&fo->ops->direct_alignment(fo);
	if(fo->type!=FILE_NORMAL)return false;
	drv=file_driver(fo);
	return drv&&drv->buffered_direct_io;
}

int file_fsync(file*fo,off_t start,off_t end,bool datasync){
	fs_driver*drv;
	int first,pending,fs_pending;
	int r;
	if(unlikely(!fo||start<0||end<start))RET(EINVAL);
	if((pending=file_writeback_error_take(fo)))return pending;
	if((fs_pending=filesystem_writeback_error_take(fo->fs)))return fs_pending;
	first=writeback_global_sync_scope(fo->fs);
	/* What was not yet written is lost with the device. */
	if(filesystem_gone(fo->fs))RET(EIO);
	pending=file_writeback_error_take(fo);
	fs_pending=filesystem_writeback_error_take(fo->fs);
	if(first)return first;
	if(pending)return pending;
	if(fs_pending)return fs_pending;
	if(fo->ops){
		if(unlikely(!fo->ops->sync))RET(ENOTSUP);
		r=fo->ops->sync(fo);
		return r;
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(drv->fs_fsync)r=drv->fs_fsync(fo,start,end,datasync);
	else if(unlikely(!drv->fs_sync))r=0;
	else r=drv->fs_sync(fo->fs);
	if(r)filesystem_write_failed(fo->fs,r);
	return r;
}

int file_sync(file*fo){
	return file_fsync(fo,0,INT64_MAX,false);
}

int file_writeback(file*fo,off_t start,off_t end,unsigned int flags){
	fs_driver*drv;
	if(unlikely(!fo||start<0||end<start))RET(EINVAL);
	if(fo->ops)return 0;
	drv=file_driver(fo);
	if(unlikely(!drv))RET(EBADF);
	int r=drv->fs_writeback?drv->fs_writeback(fo,start,end,flags):0;
	if(r)filesystem_write_failed(fo->fs,r);
	return r;
}

static bool is_mount_root(file*fo);

/*
 * What a new file still lacks for others to use it, under the mutation lock:
 * until its label is set they would meet it with the one of its file system.
 */
int file_create_finish(file*fo,file*parent){
	fs_driver*drv=file_driver(fo);
	int r,error;
	if(!(r=security_inode_ensure(fo))&&!(r=security_inode_init_security(fo,parent))&&
		!(r=file_attach_inode(fo)))return 0;
	if(drv&&drv->fs_remove){
		if((error=drv->fs_remove(fo))){
			log_warn("cannot take back %s after %s: %s",fo->name,strerror(r),strerror(error));
			filesystem_write_failed(fo->fs,error);
		}else file_dir_removed(fo);
	}
	return r;
}

/*
 * Lock the namespace to add an entry to dir. A folder already removed takes none, and the answer holds until the
 * unlock: removal takes the same lock.
 */
int namespace_add_begin(file*dir){
	int r=file_attach_inode(dir);
	if(r||(r=dcache_mutation_begin(dir->fs)))return r;
	if(dir->f_inode&&dir->f_inode->dead){
		dcache_mutation_end(dir->fs);
		return ENOENT;
	}
	return 0;
}

/* Roll back a namespace entry through the same invalidation gate as create. */
static int file_remove_created(file*fo,fs_driver*drv){
	int r;
	if(!fo||!drv||!drv->fs_remove)return ENOTSUP;
	if((r=dcache_mutation_begin(fo->fs))!=0)return r;
	r=drv->fs_remove(fo);
	if(!r)file_dir_removed(fo);
	dcache_mutation_end(fo->fs);
	return r;
}

int file_remove(file*fo){
	char*path;
	fs_driver*drv;
	mount_remove_guard guard;
	unsigned ended;
	int r;
	if(unlikely(!fo))RET(EINVAL);
	// the path, and the same once it is guarded
	if(unlikely(!(path=malloc(2*FILE_PATH_MAX))))RET(ENOMEM);
again:
	if(fo->url_view){r=EROFS;goto out;}
	if(file_is_extent_pinned(fo)){r=ETXTBSY;goto out;}
	if(unlikely(!(drv=file_driver(fo)))){r=EBADF;goto out;}
	if(unlikely(file_mount_flags(fo)&MS_RDONLY)){r=EROFS;goto out;}
	if(unlikely(!drv->fs_remove)){r=ENOTSUP;goto out;}
	ended=filesystem_mount_remove_ended();
	if(!file_get_path(fo,path,FILE_PATH_MAX)){r=ENAMETOOLONG;goto out;}
	r=filesystem_mount_path_remove_begin(fo,path,&guard);
	if(r==EAGAIN){
		// what was checked may be gone after that
		if((r=filesystem_mount_remove_wait(ended)))goto out;
		goto again;
	}
	if(r)goto out;
	// a folder above moved before the guard was there
	if(!file_get_path(fo,path+FILE_PATH_MAX,FILE_PATH_MAX)||strcmp(path,path+FILE_PATH_MAX)){
		filesystem_mount_path_remove_end(&guard);
		goto again;
	}
	// removing the folder a filesystem is mounted on would orphan it
	if(unlikely(fo->fs->mount==fo||fo->alias_of||is_mount_root(fo)||
		filesystem_has_mount_below(fo)))r=EBUSY;
	else if(!(r=file_may_delete(fo->parent,fo)))
		r=fo->type==FILE_FOLDER?security_inode_rmdir(fo->parent,fo):
			security_inode_unlink(fo->parent,fo);
	if(r||(r=file_dir_removing(fo))||(r=dcache_mutation_begin(fo->fs)))goto unguard;
	r=drv->fs_remove(fo);
	if(!r)file_dir_removed(fo);
	dcache_mutation_end(fo->fs);
	if(r)filesystem_write_failed(fo->fs,r);
unguard:
	filesystem_mount_path_remove_end(&guard);
out:
	free(path);
	return r;
}

int file_remove_kernel(file*fo){
	fs_driver*drv;
	int r;
	if(unlikely(!fo))RET(EINVAL);
	if(fo->url_view)RET(EROFS);
	if(file_is_extent_pinned(fo))RET(ETXTBSY);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_remove))RET(ENOTSUP);
	if(unlikely(fo->fs->mount==fo))RET(EBUSY);
	if(unlikely(fo->alias_of||is_mount_root(fo)))RET(EBUSY);
	if(unlikely(fo->type==FILE_FOLDER&&filesystem_has_mount_below(fo)))RET(EBUSY);
	if((r=file_may_delete(fo->parent,fo)))return r;
	if((r=file_dir_removing(fo))||(r=dcache_mutation_begin(fo->fs)))return r;
	r=drv->fs_remove(fo);
	if(!r)file_dir_removed(fo);
	dcache_mutation_end(fo->fs);
	if(r)filesystem_write_failed(fo->fs,r);
	return r;
}

int file_remove_name_kernel(file*parent,const char*name){
	fs_driver*drv;
	file*fo=NULL;
	int r;
	if(unlikely(!parent||!name||!name[0]))RET(EINVAL);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(parent->url_view))RET(EROFS);
	if(unlikely(!(drv=file_driver(parent))||!drv->fs_open))RET(EBADF);
	if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
	if((r=dcache_open_name(parent,&fo,name,FILE_PATH))!=0)RET(r);
	if(!fo)RET(ENOENT);
	r=file_remove_kernel(fo);
	file_unref(fo);
	return r;
}

/*
 * Whether fo may leave its folder for folder, as name there if given: out
 * of the one and into the other, over whatever has that name. A folder
 * moved elsewhere has its ".." changed, which takes writing it.
 */
static int may_move(file*fo,file*folder,const char*name){
	fs_driver*drv=file_driver(folder);
	file*old=NULL;
	int r;
	if((r=security_inode_rename(fo,folder,name?:fo->name)))return r;
	if((r=file_may_delete(fo->parent,fo)))return r;
	if((r=file_permission(folder,PERM_WRITE|PERM_EXEC)))return r;
	if(fo->type==FILE_FOLDER&&fo->parent&&!file_same_inode(fo->parent,folder)&&(r=file_permission(fo,PERM_WRITE)))return r;
	if(name&&drv&&drv->fs_open&&!drv->fs_open(folder,&old,name,FILE_READ)){
		r=file_may_delete(folder,old);
		file_unref(old);
	}
	return r;
}

static bool is_mount_root(file*fo){
	file*root=fo&&fo->fs?fo->fs->mount:NULL;
	if(fo&&fo->mount)return !file_same_mount(fo,fo->parent);
	return root&&fo!=filesystem_get_root()&&file_same_inode(fo,root);
}

static int mount_move_paths(file*fo,file*folder,const char*name,char*paths){
	char*folder_path=paths+FILE_PATH_MAX,*base=paths+2*FILE_PATH_MAX;
	if(!file_get_path(fo,paths,FILE_PATH_MAX)||
		!file_get_path(folder,folder_path,FILE_PATH_MAX))RET(ENAMETOOLONG);
	if(!strcmp(folder_path,"/")){
		if(strlen(folder_path)+strlen(name)+1>FILE_PATH_MAX)RET(ENAMETOOLONG);
		snprintf(base,FILE_PATH_MAX,"/%s",name);
	}else{
		if(strlen(folder_path)+strlen(name)+2>FILE_PATH_MAX)RET(ENAMETOOLONG);
		strlcpy(base,folder_path,FILE_PATH_MAX);
		strlcat(base,"/",FILE_PATH_MAX);
		strlcat(base,name,FILE_PATH_MAX);
	}
	return 0;
}

/*
 * Guards the move of fo to name in folder for as long as its driver takes;
 * paths has room for mount_move_paths() twice. EAGAIN: wait and start over.
 */
static int mount_move_guard(file*fo,file*folder,const char*name,char*paths,mount_remove_guard*guard){
	char*now=paths+3*FILE_PATH_MAX;
	for(;;){
		int r=mount_move_paths(fo,folder,name,paths);
		if(r||(r=filesystem_mount_path_move_begin(fo,paths,paths+2*FILE_PATH_MAX,guard)))return r;
		// a folder above may have moved before the guard was there
		if(!(r=mount_move_paths(fo,folder,name,now))&&!strcmp(paths,now)&&
			!strcmp(paths+FILE_PATH_MAX,now+FILE_PATH_MAX)&&
			!strcmp(paths+2*FILE_PATH_MAX,now+2*FILE_PATH_MAX))return 0;
		filesystem_mount_path_remove_end(guard);
		if(r)return r;
	}
}

static int mount_move_check(
	file*fo,file*folder,const char*from,const char*folder_path,
	const char*to,const char*name,bool exchange,mount_move_plan**plan,bool*removing
){
	file*dest=NULL;
	bool source_valid,folder_valid;
	bool dest_exists=false;
	int r;
	*plan=NULL;
	if((*removing=filesystem_mount_remove_file_blocked(fo)))return EAGAIN;
	r=file_open(folder,&dest,name,FILE_PATH|FILE_NOFOLLOW);
	if(r==0){
		dest_exists=true;
		*removing=filesystem_mount_remove_file_blocked(dest);
		file_unref(dest),dest=NULL;
		if(*removing)return EAGAIN;
	}else if(r!=ENOENT)return r;
	source_valid=filesystem_mount_path_still_valid(fo,from,true)==0;
	if(exchange&&!source_valid)RET(EBUSY);
	if(!source_valid){
		if(fo->type==FILE_FOLDER)RET(EBUSY);
		if(filesystem_mount_move_path_has_mounts(fo,from))RET(EBUSY);
	}
	folder_valid=filesystem_mount_path_still_valid(folder,folder_path,true)==0;
	if(exchange&&!folder_valid)RET(EBUSY);
	if(!folder_valid){
		if(fo->type==FILE_FOLDER)RET(EBUSY);
		if(source_valid&&filesystem_mount_move_path_has_mounts(fo,from))
			RET(EBUSY);
		if(dest_exists)RET(EBUSY);
		return 0;
	}
	if(!source_valid)return 0;
	if(fo->type==FILE_FOLDER&&filesystem_mount_path_is_ancestor(from,
		folder_path))RET(EINVAL);
	return filesystem_mount_move_prepare(folder,name,from,to,exchange,plan);
}

int file_move(file*fo,file*folder){
	fs_driver*drv;
	char*paths=NULL,*from,*folder_path,*base;
	mount_move_plan*plan=NULL;
	mount_remove_guard guard;
	unsigned ended;
	bool removing=false,guarded=false;
	int r;
	if(unlikely(!fo||!folder))RET(EINVAL);
	if(unlikely(folder->type!=FILE_FOLDER))RET(ENOTDIR);
again:
	if(unlikely(fo->url_view))RET(EROFS);
	if(file_is_extent_pinned(fo))RET(ETXTBSY);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_move))RET(ENOTSUP);
	if(unlikely(fo->fs->mount==fo))RET(EBUSY);
	if(unlikely(fo->alias_of||is_mount_root(fo)||!fo->parent||fo->parent->fs!=fo->fs))RET(EBUSY);
	if(unlikely(!file_same_mount(fo,folder)))RET(EXDEV);
	ended=filesystem_mount_remove_ended();
	if((r=may_move(fo,folder,fo->name)))return r;
	if(unlikely(!(paths=malloc(6*FILE_PATH_MAX))))RET(ENOMEM);
	if((r=mount_move_guard(fo,folder,fo->name,paths,&guard))!=0){
		removing=r==EAGAIN;
		goto done;
	}
	guarded=true;
	from=paths,folder_path=paths+FILE_PATH_MAX,base=paths+2*FILE_PATH_MAX;
	if((r=mount_move_check(fo,folder,from,folder_path,base,fo->name,
		false,&plan,&removing))!=0)goto done;
	if((r=namespace_add_begin(folder))){filesystem_mount_move_cancel(plan);goto done;}
	// what has the name there already is replaced, and if it is a folder it is removed as by a rename
	file*target=NULL;
	if(drv->fs_open&&(r=drv->fs_open(folder,&target,fo->name,FILE_PATH))==ENOENT)r=0;
	if(target&&file_same_inode(fo,target))file_unref(target),target=NULL;
	if(!r&&target)r=file_dir_removing(target);
	if(!r){
		r=drv->fs_move(fo,folder);
		if(!r&&target)file_dir_removed(target);
		if(r)filesystem_write_failed(fo->fs,r);
	}
	dcache_mutation_end(fo->fs);
	if(target)file_unref(target);
	if(!r&&mount_move_commit_test_hook)
		mount_move_commit_test_hook(mount_move_commit_test_context);
	if(r)filesystem_mount_move_cancel(plan);
	else filesystem_mount_move_commit(plan);
done:
	if(guarded)filesystem_mount_path_remove_end(&guard),guarded=false;
	free(paths),paths=NULL;
	// waited for with nothing held
	if(removing&&!(r=filesystem_mount_remove_wait(ended))){
		removing=false;
		goto again;
	}
	return r;
}

#define RENAME_TRIES 16

// under the mutation lock: whether the name stands for another file than the checks saw
static int rename_target_changed(fs_driver*drv,file*folder,const char*name,file*target,bool*changed){
	file*now=NULL;
	int r=drv->fs_open(folder,&now,name,FILE_PATH);
	if(r&&r!=ENOENT)return r;
	*changed=target?!file_same_inode(now,target):now!=NULL;
	if(now)file_unref(now);
	return 0;
}

int file_rename_flags(file*fo,file*folder,const char*name,unsigned flags){
	fs_driver*drv;
	file*target=NULL;
	char*paths=NULL,*from,*folder_path,*base;
	mount_move_plan*plan=NULL;
	mount_remove_guard guard;
	bool exchange=flags&FILE_RENAME_EXCHANGE;
	bool cross,removing=false,changed=false,guarded=false;
	unsigned ended,tries=0;
	int r;
	if(unlikely(!fo||!folder||!name||!name[0]))RET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX||strchr(name,'/')))RET(EINVAL);
	if(unlikely(!strcmp(name,".")||!strcmp(name,"..")))RET(EINVAL);
	if(exchange&&(flags&FILE_RENAME_NOREPLACE))RET(EINVAL);
	if(unlikely(folder->type!=FILE_FOLDER))RET(ENOTDIR);
again:
	if(unlikely(fo->url_view))RET(EROFS);
	if(file_is_extent_pinned(fo))RET(ETXTBSY);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_rename||!drv->fs_open))RET(ENOTSUP);
	if(unlikely(fo->fs->mount==fo))RET(EBUSY);
	if(unlikely(fo->alias_of||is_mount_root(fo)||!fo->parent||fo->parent->fs!=fo->fs))RET(EBUSY);
	if(unlikely(!file_same_mount(fo,folder)))RET(EXDEV);
	ended=filesystem_mount_remove_ended();
	if(unlikely(!(paths=malloc(6*FILE_PATH_MAX))))RET(ENOMEM);
	if((r=mount_move_guard(fo,folder,name,paths,&guard))!=0){
		removing=r==EAGAIN;
		goto done;
	}
	guarded=true;
	from=paths,folder_path=paths+FILE_PATH_MAX,base=paths+2*FILE_PATH_MAX;
	r=dcache_open_name(folder,&target,name,FILE_PATH);
	if(r&&(r!=ENOENT||exchange))goto done;
	if(target){
		if(file_is_extent_pinned(target)){r=ETXTBSY;goto done;}
		if(flags&FILE_RENAME_NOREPLACE){r=EEXIST;goto done;}
		if((flags&FILE_RENAME_TARGET_DIR)&&target->type!=FILE_FOLDER){r=ENOTDIR;goto done;}
		if(file_same_inode(fo,target)&&(!drv->fs_rename_case||exchange||!strcmp(fo->name,name))){r=0;goto done;}
	}
	if((r=security_inode_rename(fo,folder,name)))goto done;
	// an exchange also takes the target to the name of the source
	if(exchange&&((r=security_inode_rename(target,fo->parent,fo->name))||
		(r=security_inode_unlink(fo->parent,fo))))goto done;
	cross=!file_same_inode(fo->parent,folder);
	if((r=file_may_delete(fo->parent,fo)))goto done;
	if(target){
		if((r=file_may_delete(folder,target)))goto done;
		if((r=security_inode_unlink(folder,target)))goto done;
		if(!exchange&&(r=file_dir_removing(target)))goto done;
		if(exchange&&cross&&target->type==FILE_FOLDER&&(r=file_permission(target,PERM_WRITE)))goto done;
	}else if((r=file_permission(folder,PERM_EXEC|PERM_WRITE)))goto done;
	if(cross&&fo->type==FILE_FOLDER&&(r=file_permission(fo,PERM_WRITE)))goto done;
	if(rename_target_test_hook)
		rename_target_test_hook(rename_target_test_context);
	if(exchange&&target->type==FILE_FOLDER&&filesystem_mount_path_is_ancestor(base,from)){r=EINVAL;goto done;}
	if((r=mount_move_check(fo,folder,from,folder_path,base,name,exchange,&plan,&removing))!=0)goto done;
	if((r=namespace_add_begin(folder))){filesystem_mount_move_cancel(plan);goto done;}
	if((r=rename_target_changed(drv,folder,name,target,&changed))||changed){
		dcache_mutation_end(fo->fs);
		filesystem_mount_move_cancel(plan);
		if(changed&&++tries==RENAME_TRIES)changed=false,r=EBUSY;
		goto done;
	}
	r=drv->fs_rename(fo,folder,name,target,flags&~FILE_RENAME_TARGET_DIR);
	// a folder renamed over is removed, unless both names were one folder
	if(!r&&target&&!exchange&&!file_same_inode(fo,target))file_dir_removed(target);
	dcache_mutation_end(fo->fs);
	if(r)filesystem_write_failed(fo->fs,r);
	if(!r&&mount_move_commit_test_hook)
		mount_move_commit_test_hook(mount_move_commit_test_context);
	if(r)filesystem_mount_move_cancel(plan);
	else filesystem_mount_move_commit(plan);
done:
	if(guarded)filesystem_mount_path_remove_end(&guard),guarded=false;
	if(target)file_unref(target),target=NULL;
	free(paths),paths=NULL;
	if(removing&&(r=filesystem_mount_remove_wait(ended)))return r;
	// the target may be another file now, which nothing was checked for
	if(removing||changed){
		removing=changed=false;
		goto again;
	}
	return r;
}

int file_rename(file*fo,file*folder,const char*name){
	return file_rename_flags(fo,folder,name,0);
}

int file_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	fs_driver*drv;
	if(unlikely(!fo||!result))RET(EINVAL);
	int error=security_file_ioctl(fo,action,value);
	if(error)return error;
	if((fo->type==FILE_CHAR||fo->type==FILE_BLOCK)&&
		(error=security_device_ioctl(fo,action)))return error;
	*result=0;
	if(action==FS_IOC_FIEMAP&&!fo->ops)
		return vfs_fiemap_ioctl(fo,value,mm,result);
	if(fo->ops){
		if(unlikely(!fo->ops->ioctl))RET(ENOTTY);
		return fo->ops->ioctl(fo,action,value,mm,result);
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_ioctl))RET(ENOTSUP);
	return drv->fs_ioctl(fo,action,value,mm,result);
}

int file_readdir_info(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	fs_driver*drv;
	if(unlikely(!fo||!name||!info||len==0))RET(EINVAL);
	if(unlikely(fo->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_readdir))RET(ENOTSUP);
	memset(name,0,len);
	memzero(info,sizeof(*info));
	info->next=index+1;
	int r=drv->fs_readdir(fo,index,name,len,info);
	if(r)return r;
	switch(info->type){
		case FILE_DT_UNKNOWN:case FILE_DT_FIFO:case FILE_DT_CHR:case FILE_DT_DIR:
		case FILE_DT_BLK:case FILE_DT_REG:case FILE_DT_LNK:case FILE_DT_SOCK:break;
		default:info->type=FILE_DT_UNKNOWN;break;
	}
	if(!name[0]||strnlen(name,len)==len||strchr(name,'/'))RET(EIO);
	return 0;
}

int file_readdir(file*fo,size_t*pos,char*name,size_t len){
	file_dirent_info info;
	int r;
	if(unlikely(!pos))RET(EINVAL);
	if((r=file_readdir_info(fo,*pos,name,len,&info)))return r;
	*pos=info.next;
	return 0;
}

int file_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	file_create_perm fn;
	int r,finish=0;
	file*fo=NULL;
	fs_driver*drv;
	if(unlikely(!parent||!out||!name||!name[0]))RET(EINVAL);
	if(parent->url_view)RET(EROFS);
	if(unlikely(strlen(name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	// a component with a separator in it must never reach a driver
	if(unlikely(strchr(name,'/')))RET(EINVAL);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!strcmp(name,".")||!strcmp(name,"..")))RET(EINVAL);
	*out=NULL;
	if(unlikely(!(drv=file_driver(parent))))RET(EBADF);
	// refuse rather than silently reopening something that already exists
	if((r=file_permission(parent,PERM_EXEC)))return r;
	if(drv->fs_open&&drv->fs_open(parent,&fo,name,FILE_READ)==0){
		file_unref(fo);
		RET(EEXIST);
	}
	// after the lookup, as on Linux: mkdir -p passes folders it cannot create
	if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_create&&!drv->fs_create_with_perm))RET(ENOTSUP);
	if((r=filesystem_mount_move_path_create_check(parent,name)))return r;
	file_create_run_conflict_test();
	r=has_bit(flag,FILE_DIR)?security_inode_mkdir(parent,name,mode):
		security_inode_create(parent,name,mode);
	if(r)return r;
	if((r=file_create_begin(parent,flag,mode,has_bit(flag,FILE_DIR),&fn)))return r;
	if((r=namespace_add_begin(parent))){file_create_end(NULL,&fn);return r;}
	if(drv->fs_create_with_perm){
		fn.perm.mode|=fn.setid;
		r=drv->fs_create_with_perm(parent,&fo,name,flag&~FILE_UMASK,&fn.perm);
		file_create_run_failed_test(fo);
		file_create_end(NULL,&fn);
	}else{
		r=drv->fs_create(parent,&fo,name,flag&~FILE_UMASK,fn.perm.mode);
		file_create_run_failed_test(fo);
		file_create_end(r?NULL:fo,&fn);
	}
	if(!r&&fo)finish=file_create_finish(fo,parent);
	dcache_mutation_end(parent->fs);
	if(r)filesystem_write_failed(parent->fs,r);
	if(unlikely(r!=0||finish)){
		if(fo)file_unref(fo);
		RET(r?:finish);
	}
	if(unlikely(!fo))RET(EIO);
	fo->flags=flag&FILE_ACCESS;
	if((r=file_write_access_track(fo))){
		(void)file_remove_created(fo,drv);
		file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

int file_create_owner(
	file*parent,file**out,const char*name,file_flag flag,
	mode_t mode,uid_t uid,gid_t gid
){
	file*fo=NULL;
	file_perm_change*change=NULL;
	fs_driver*drv;
	file_perm perm;
	unsigned what;
	int r;
	if(unlikely(!parent||!out||!name||!name[0]))RET(EINVAL);
	*out=NULL;
	if(unlikely(parent->url_view))RET(EROFS);
	if(unlikely(strlen(name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	if(unlikely(strchr(name,'/')))RET(EINVAL);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!strcmp(name,".")||!strcmp(name,"..")))RET(EINVAL);
	if(unlikely(!(drv=file_driver(parent))))RET(EBADF);
	if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
	if(unlikely((!drv->fs_create&&!drv->fs_create_with_perm)||
		(!drv->fs_set_perm&&!drv->fs_create_with_perm)))RET(ENOTSUP);
	if((r=filesystem_mount_move_path_create_check(parent,name)))RET(r);
	if(drv->fs_open&&drv->fs_open(parent,&fo,name,FILE_PATH)==0){
		file_unref(fo);
		RET(EEXIST);
	}
	mode&=07777;
	if((r=namespace_add_begin(parent))!=0)RET(r);
	perm=(file_perm){.uid=uid,.gid=gid,.mode=mode};
	if(drv->fs_create_with_perm)
		r=drv->fs_create_with_perm(parent,&fo,name,flag&~FILE_UMASK,&perm);
	else r=drv->fs_create(parent,&fo,name,flag&~FILE_UMASK,mode);
	if(r){
		dcache_mutation_end(parent->fs);
		filesystem_write_failed(parent->fs,r);
		if(fo)file_unref(fo);
		RET(r);
	}
	if(unlikely(!fo)){
		dcache_mutation_end(parent->fs);
		RET(EIO);
	}
	if(!drv->fs_create_with_perm){
		what=FILE_PERM_MODE;
		if(uid)what|=FILE_PERM_OWNER;
		if(gid)what|=FILE_PERM_GROUP;
		if(unlikely(!(change=file_perm_change_begin(fo)))){
			if(!drv->fs_remove(fo))file_dir_removed(fo);
			dcache_mutation_end(parent->fs);
			file_unref(fo);
			RET(ENOMEM);
		}
		r=drv->fs_set_perm(fo,what,&perm);
		file_perm_change_end(change);
		if(unlikely(r!=0)){
			if(!drv->fs_remove(fo))file_dir_removed(fo);
			dcache_mutation_end(parent->fs);
			filesystem_write_failed(parent->fs,r);
			file_unref(fo);
			RET(r);
		}
	}
	if((r=file_attach_inode(fo))!=0){
		if(!drv->fs_remove(fo))file_dir_removed(fo);
		dcache_mutation_end(parent->fs);
		file_unref(fo);
		RET(r);
	}
	dcache_mutation_end(parent->fs);
	fo->flags=flag&FILE_ACCESS;
	if((r=file_write_access_track(fo))){
		(void)file_remove_created(fo,drv);
		file_unref(fo);
		return r;
	}
	*out=fo;
	return 0;
}

int file_mkdir(file*parent,file**out,const char*name,mode_t mode){
	int r;
	file*fo=NULL;
	if(unlikely((r=file_create(parent,&fo,name,FILE_DIR|FILE_READ,mode))!=0))RET(r);
	if(out)*out=fo;
	else file_unref(fo);
	return 0;
}

int file_mknod(
	file*parent,file**out,const char*name,
	file_type type,mode_t mode,dev_t rdev
){
	int r,finish=0;
	file*fo=NULL;
	fs_driver*drv;
	if(unlikely(!parent||!name||!name[0]))RET(EINVAL);
	if(unlikely(type!=FILE_CHAR&&type!=FILE_BLOCK&&type!=FILE_SOCKET&&type!=FILE_PIPE))RET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX||strchr(name,'/')))RET(EINVAL);
	if(unlikely(!strcmp(name,".")||!strcmp(name,"..")))RET(EINVAL);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=file_driver(parent))))RET(EBADF);
	if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_mknod))RET(ENOTSUP);
	if((r=filesystem_mount_move_path_create_check(parent,name)))return r;
	if((r=security_inode_mknod(parent,name,mode,rdev)))return r;
	file_create_perm fn;
	if((r=file_create_begin(parent,0,mode,false,&fn)))return r;
	if((r=namespace_add_begin(parent))){file_create_end(NULL,&fn);return r;}
	r=drv->fs_mknod(parent,&fo,name,type,fn.perm.mode,rdev);
	file_create_end(r?NULL:fo,&fn);
	if(!r&&fo)finish=file_create_finish(fo,parent);
	dcache_mutation_end(parent->fs);
	if(r)filesystem_write_failed(parent->fs,r);
	if(unlikely(r!=0))RET(r);
	if(unlikely(!fo))RET(EIO);
	if(finish){
		file_unref(fo);
		return finish;
	}
	fo->flags=FILE_RW;
	if(out)*out=fo;
	else file_unref(fo);
	return 0;
}

int file_symlink(file*parent,file**out,const char*name,const char*target){
	int r,finish=0;
	file*fo=NULL;
	fs_driver*drv;
	if(unlikely(!parent||!name||!name[0]||!target||!target[0]))RET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX||strchr(name,'/')))RET(EINVAL);
	if(unlikely(!strcmp(name,".")||!strcmp(name,"..")))RET(EINVAL);
	if(unlikely(strlen(target)>=PATH_MAX))RET(ENAMETOOLONG);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	if(unlikely(!(drv=file_driver(parent))))RET(EBADF);
	if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_symlink&&!drv->fs_symlink_with_perm))RET(ENOTSUP);
	if((r=filesystem_mount_move_path_create_check(parent,name)))return r;
	if((r=security_inode_symlink(parent,name,target)))return r;
	// a link's own mode means nothing, but its owner does in a sticky folder
	file_create_perm fn;
	if((r=file_create_begin(parent,0,0777,false,&fn)))return r;
	if((r=namespace_add_begin(parent))){file_create_end(NULL,&fn);return r;}
	if(drv->fs_symlink_with_perm){
		r=drv->fs_symlink_with_perm(parent,&fo,name,target,&fn.perm);
		file_create_end(NULL,&fn);
	}else{
		r=drv->fs_symlink(parent,&fo,name,target);
		file_create_end(r?NULL:fo,&fn);
	}
	if(!r&&fo)finish=file_create_finish(fo,parent);
	dcache_mutation_end(parent->fs);
	if(r)filesystem_write_failed(parent->fs,r);
	if(unlikely(r!=0))RET(r);
	if(unlikely(!fo))RET(EIO);
	if(finish){
		file_unref(fo);
		return finish;
	}
	fo->flags=FILE_READ;
	if(out)*out=fo;
	else file_unref(fo);
	return 0;
}

int file_link(file*source,file*parent,const char*name){
	fs_driver*drv;
	int r;
	if(!source||!parent||!name||!name[0]||strchr(name,'/')||
		!strcmp(name,".")||!strcmp(name,".."))return EINVAL;
	if(strlen(name)>=FILE_NAME_MAX)return ENAMETOOLONG;
	if(parent->type!=FILE_FOLDER)return ENOTDIR;
	if(!parent->fs)return EBADF;
	if(!file_same_mount(source,parent))return EXDEV;
	if(source->type==FILE_FOLDER)return EPERM;
	if(source->url_view||parent->url_view||(file_mount_flags(parent)&MS_RDONLY))return EROFS;
	drv=file_driver(parent);
	if(!drv||!drv->fs_link)return ENOSYS;
	if((r=file_permission(parent,PERM_WRITE|PERM_EXEC)))return r;
	file_perm perm={0};
	perm_cred cred;
	perm_cred_current(&cred);
	if((r=file_get_perm(source,&perm)))return r;
	bool owner=perm_is_owner(&cred,perm.uid);
	bool ordinary=source->type==FILE_NORMAL&&!(perm.mode&S_ISUID)&&
		!((perm.mode&S_ISGID)&&(perm.mode&S_IXGRP));
	file_perm_fini(&perm);
	if(!owner&&(!ordinary||file_permission(source,PERM_READ|PERM_WRITE)))return EPERM;
	if((r=filesystem_mount_move_path_create_check(parent,name)))return r;
	if((r=security_inode_link(source,parent,name)))return r;
	if((r=namespace_add_begin(parent))!=0)return r;
	r=drv->fs_link(source,parent,name);
	dcache_mutation_end(parent->fs);
	if(r)filesystem_write_failed(parent->fs,r);
	return r;
}

int file_readlink(file*fo,char*target,size_t len,size_t*used){
	fs_driver*drv;
	int r;
	if(unlikely(!fo||!target||len==0))RET(EINVAL);
	if(used)*used=0;
	if(unlikely(fo->type!=FILE_SYMLINK))RET(EINVAL);
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(!drv->fs_readlink))RET(ENOTSUP);
	if((r=security_inode_readlink(fo)))return r;
	return drv->fs_readlink(fo,target,len,used);
}

mode_t file_get_mode(file*fo){
	mode_t type;
	if(unlikely(!fo))return 0;
	switch(fo->type){
		case FILE_FOLDER:type=S_IFDIR;break;
		case FILE_SYMLINK:type=S_IFLNK;break;
		case FILE_CHAR:type=S_IFCHR;break;
		case FILE_BLOCK:type=S_IFBLK;break;
		case FILE_SOCKET:type=S_IFSOCK;break;
		case FILE_PIPE:type=S_IFIFO;break;
		default:type=S_IFREG;break;
	}
	return type|(fo->mode&07777);
}

int file_truncate(file*fo,uint64_t size){
	fs_driver*drv;
	file_perm_change*change;
	int r;
	if(unlikely(!fo))RET(EINVAL);
	if((r=security_inode_setattr(fo,0)))return r;
	if(fo->url_view)RET(EROFS);
	if(file_is_extent_pinned(fo))RET(ETXTBSY);
	if(unlikely(fo->type==FILE_FOLDER))RET(EISDIR);
	if(fo->ops){
		if(unlikely(!fo->ops->truncate))RET(EINVAL);
		if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
		if((r=file_drop_privs_locked(fo)))return r;
		fo->mapping_truncate_done=false;
		if(fo->f_mapping)mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
		r=fo->ops->truncate(fo,size);
		if(!r&&fo->f_mapping&&!fo->mapping_truncate_done)
			r=filemap_truncate(fo->f_mapping,size);
		if(fo->f_mapping)mutex_unlock(&fo->f_mapping->size_lock);
		fo->mapping_truncate_done=false;
		return r;
	}
	if(unlikely(!(drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	if(unlikely(!drv->fs_truncate))RET(ENOTSUP);
	if(unlikely(!has_bit(fo->flags,FILE_WRITE)))RET(EACCES);
	if(!(change=file_perm_change_begin(fo)))RET(ENOMEM);
	if((r=file_drop_privs_locked(fo))){
		filesystem_write_failed(fo->fs,r);
		file_perm_change_end(change);
		return r;
	}
	fo->mapping_truncate_done=false;
	if(fo->f_mapping)mutex_lock_uninterruptible(&fo->f_mapping->size_lock);
	r=drv->fs_truncate(fo,size);
	if(!r&&fo->f_mapping&&!fo->mapping_truncate_done)
		r=filemap_truncate(fo->f_mapping,size);
	if(r)filesystem_write_failed(fo->fs,r);
	if(fo->f_mapping)mutex_unlock(&fo->f_mapping->size_lock);
	fo->mapping_truncate_done=false;
	file_perm_change_end(change);
	return r;
}
