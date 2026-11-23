/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Path resolution and opening
 *
 */

#include"fs.h"
#include<kernel/task/perm.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

static file_create_test_hook file_create_test;
static void*file_create_test_context;
static file_create_conflict_test_hook file_create_conflict_test;
static void*file_create_conflict_test_context;
static file_create_failed_test_hook file_create_failed_test;
static void*file_create_failed_test_context;

/*
 * May the current task open fo as flag asks? A handle only for its path
 * reads and writes nothing. Running a file takes execute permission and
 * not read, as exec does on Linux, though the loader reads it.
 */
static int check_access(file*fo,file_flag flag){
	fs_driver*drv=file_driver(fo);
	uint32_t want=0;
	if(unlikely(!fo))RET(EINVAL);
	if(has_bit(flag,FILE_PATH))return 0;
	if(has_bit(flag,FILE_EXEC))want|=PERM_EXEC|PERM_RUN;
	else if(has_bit(flag,FILE_READ))want|=PERM_READ;
	if(has_bit(flag,FILE_WRITE))want|=PERM_WRITE;
	/*
	 * A format that keeps no owners, such as procfs, says with the mode
	 * what can be done to a file at all, by root as well: a node nobody
	 * may write cannot be written.
	 */
	if(!drv||!drv->fs_get_perm){
		if((want&PERM_READ)&&!(fo->mode&(S_IRUSR|S_IRGRP|S_IROTH)))return EACCES;
		if((want&PERM_WRITE)&&!(fo->mode&(S_IWUSR|S_IWGRP|S_IWOTH)))return EACCES;
	}
	return want?file_permission(fo,want):0;
}

/*
 * If the folder we just resolved is a mount point, hand it over to the
 * filesystem mounted there. Because there is no dentry cache the object is
 * fresh every time, so this has to be redone on every lookup rather than
 * recorded once.
 */
static int cross_mount(file*fo,file**out){
	int r;
	filesystem*fs;
	fs_driver*old;
	struct mount_entry*mount;
	file*alias;
	char path[FILE_PATH_MAX];
	if(unlikely(!fo||!out))RET(EINVAL);
	*out=file_ref(fo);
	/* Anonymous block volumes are kernel-private and never cross user mounts. */
	if(fo->fs&&fo->fs->anonymous)return 0;
	if(unlikely(!file_get_path(fo,path,sizeof(path))))return 0;
	if((r=filesystem_lookup_file_mount(path,&mount,&fs,&alias))!=0){
		file_unref(*out);
		return r;
	}
	if(alias){
		file*source=alias->alias_of?:alias;
		file*attached=file_new_alias(source,fo->parent,fo->name);
		if(attached)attached->mount_id=alias->mount_id;
		file_unref(alias);
		if(unlikely(!attached)){
			file_mount_put(mount);
			file_unref(*out);
			RET(ENOMEM);
		}
		file_set_mount(attached,mount);
		file_mount_put(mount);
		file_unref(*out);
		*out=attached;
		return 0;
	}
	if(!fs)return 0;
	if((fo->fs&&fo->fs->anonymous)||fo->type!=FILE_FOLDER){
		filesystem_unref(fs);
		file_mount_put(mount);
		return 0;
	}
	file_set_mount(fo,mount);
	file_mount_put(mount);
	// already inside that filesystem, nothing to cross
	if(fo->fs==fs){
		filesystem_unref(fs);
		return 0;
	}
	/*
	 * Let the filesystem we are leaving release whatever it attached to
	 * this handle. Simply dropping userdata would leak the node the
	 * driver referenced for us, permanently.
	 */
	if((old=file_driver(fo))&&old->fs_close&&fo->userdata)old->fs_close(fo);
	iput(fo->f_inode);fo->f_inode=NULL;
	if(fo->fs)filesystem_unref(fo->fs);
	fo->fs=fs;
	fo->mount_id=fs->mount_id;
	fo->userdata=NULL;
	if(fs->drv&&fs->drv->fs_mount&&unlikely((r=fs->drv->fs_mount(fs,fo))!=0)){
		file_unref(*out);
		*out=NULL;
		RET(r);
	}
	return 0;
}

static mode_t default_create_mode(file_flag flag){
	return has_bit(flag,FILE_DIR)?
		(S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH):
		(S_IRUSR|S_IWUSR|S_IRGRP|S_IROTH);
}

static file*file_resolution_root(file*fo){
	if(unlikely(!fo))return NULL;
	while(fo->parent)fo=fo->parent;
	return fo;
}

static bool file_same_identity(const file*left,const file*right){
	return file_same_inode(left,right);
}

static bool file_beneath_root(file*root,file*fo){
	file*at;
	if(!root)return true;
	if(!fo)return false;
	if(file_same_identity(root,filesystem_get_root()))return true;
	for(at=fo;at;at=at->parent)
		if(file_same_identity(at,root))return true;
	return false;
}

#ifdef CONFIG_PROTECTED_SYMLINKS
static int may_follow_link(file*dir,file*link){
	file_perm parent,perm;
	unsigned sticky=S_ISVTX|S_IWOTH;
	int r=file_get_perm(dir,&parent);
	if(r)return r;
	if((parent.mode&sticky)==sticky){
		r=file_get_perm(link,&perm);
		if(!r){
			task*t=task_current();
			if(perm.uid!=(t?t->euid:0)&&perm.uid!=parent.uid)r=EACCES;
			file_perm_fini(&perm);
		}
	}
	file_perm_fini(&parent);
	return r;
}
#endif

/*
 * One component, made when it is not there and flag says FILE_CREATE, which
 * *created then says, if given.
 */
static int file_lookup_mode(
	file*parent,file**out,const char*name,file_flag flag,mode_t mode,
	bool*created,bool must_dir
){
	int r;
	file*fo=NULL;
	fs_driver*drv;
	bool created_now=false;
	if(created)*created=false;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	if(unlikely(strlen(name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	// a component with a separator in it must never reach a driver
	if(unlikely(strchr(name,'/')))RET(EINVAL);
	if(unlikely(parent->type!=FILE_FOLDER))RET(ENOTDIR);
	*out=NULL;
	if(!name[0]){
		*out=file_ref(parent);
		return 0;
	}
	// looking anything up in a folder takes searching it, "." and ".." too
	if((r=file_permission(parent,PERM_EXEC)))return r;
	// "." is the folder itself, ".." at the root stays at the root
	if(strcmp(name,".")==0){
		*out=file_ref(parent);
		return 0;
	}
	if(strcmp(name,"..")==0){
		*out=file_ref(parent->parent?:parent);
		return 0;
	}
	/*
	 * A folder with no filesystem is a bare mount point, so there is
	 * nothing below it. The root looks like this until something is
	 * mounted on it.
	 */
	if(unlikely(!(drv=file_driver(parent))))RET(ENOENT);
	if(unlikely(!drv->fs_open))RET(ENOTSUP);
	r=dcache_lookup(parent,&fo,name,flag&(FILE_ACCESS|FILE_STATUS|FILE_PATH));
	if(r!=0){
		// nothing there, create it if the caller asked us to
		if(r!=ENOENT||!has_bit(flag,FILE_CREATE))RET(r);
		if(must_dir)RET(EISDIR);
		if(parent->url_view)RET(EROFS);
		if(unlikely(file_mount_flags(parent)&MS_RDONLY))RET(EROFS);
		if(unlikely(!drv->fs_create&&!drv->fs_create_with_perm))RET(ENOTSUP);
		if((r=filesystem_mount_move_path_create_check(parent,name))!=0)return r;
		if(file_create_test)file_create_test(file_create_test_context);
		if(file_create_conflict_test)
			file_create_conflict_test(file_create_conflict_test_context);
		r=has_bit(flag,FILE_DIR)?security_inode_mkdir(parent,name,mode):
			security_inode_create(parent,name,mode);
		if(r)return r;
		file_create_perm fn;
		if((r=file_create_begin(parent,flag,mode,has_bit(flag,FILE_DIR),&fn)))return r;
		if((r=dcache_mutation_begin(parent->fs))){file_create_end(NULL,&fn);return r;}
		if(drv->fs_create_with_perm){
			fn.perm.mode|=fn.setid;
			r=drv->fs_create_with_perm(parent,&fo,name,flag&~FILE_UMASK,&fn.perm);
			if(file_create_failed_test)
				file_create_failed_test(file_create_failed_test_context,fo);
			file_create_end(NULL,&fn);
		}else{
			r=drv->fs_create(parent,&fo,name,flag&~FILE_UMASK,fn.perm.mode);
			if(file_create_failed_test)
				file_create_failed_test(file_create_failed_test_context,fo);
			file_create_end(r?NULL:fo,&fn);
		}
		dcache_mutation_end(parent->fs);
		if(r)filesystem_write_failed(parent->fs,r);
		if(unlikely(r!=0)){
			if(fo)file_unref(fo);
			RET(r);
		}
		if(unlikely(!fo))RET(EIO);
		if((r=security_inode_ensure(fo))||
		   (r=security_inode_init_security(fo,parent))||
		   (r=file_attach_inode(fo))){
			if(drv->fs_remove&&!dcache_mutation_begin(fo->fs)){
				(void)drv->fs_remove(fo);
				dcache_mutation_end(fo->fs);
			}
			file_unref(fo);
			return r;
		}
		if(created)*created=true;
		created_now=true;
	}else if(unlikely(has_bit(flag,FILE_EXCL)&&has_bit(flag,FILE_CREATE))){
		file_unref(fo);
		RET(EEXIST);
	}
	if(unlikely(!fo))RET(ENOENT);
	/*
	 * A file this call just created cannot be a mount point or alias:
	 * its parent was already crossed and the name did not exist before.
	 * Do not turn a rename that started after our gate check into a
	 * restart that loses createdness (O_EXCL/EEXIST or EACCES).
	 */
	if(created_now){
		fo->flags=flag&FILE_ACCESS;
		*out=fo;
		return 0;
	}
	if(has_bit(flag,FILE_PRIVATE)){
		fo->flags=flag&FILE_ACCESS;
		*out=fo;
		return 0;
	}
	file*crossed=NULL;
	if(unlikely((r=cross_mount(fo,&crossed))!=0)){
		file_unref(fo);
		RET(r);
	}
	file_unref(fo);
	fo=crossed;
	fo->flags=flag&FILE_ACCESS;
	*out=fo;
	return 0;
}

int file_lookup(file*parent,file**out,const char*name,file_flag flag){
	int r=file_lookup_mode(parent,out,name,flag,default_create_mode(flag),NULL,false);
	if(r)return r;
	if((r=file_attach_inode(*out))){file_unref(*out);*out=NULL;return r;}
	if((r=file_write_access_track(*out))){
		file_unref(*out);
		*out=NULL;
		return r;
	}
	return 0;
}

/*
 * Walk path one component at a time. cur always holds a reference, so an
 * error anywhere along the way releases exactly what we acquired and leaves
 * the caller's base alone.
 *
 * fresh reports whether the handle we end up with was produced by a driver
 * for this call. "", "." and ".." resolve to a folder that already exists
 * and is shared with everyone else holding it, so the caller must not write
 * per handle state into the result. created reports whether this call made
 * it, which then needs no permission to be opened as asked.
 */
typedef struct resolve_buffers{
	char*storage;
}resolve_buffers;

static int resolve(
	file*root,file*base,file**out,const char*path,file_flag flag,mode_t mode,
	bool*fresh,bool*created,unsigned depth,bool must_dir,resolve_buffers*buffers
){
	int r;
	size_t n;
	const char*p=path,*sep;
	char name[FILE_NAME_MAX];
	file*cur=file_ref(base),*next=NULL;
	file*linkbase;
	if(unlikely(depth>40)){
		file_unref(cur);
		RET(ELOOP);
	}
	*fresh=false;
	*created=false;
	for(;;){
		// collapse runs of separators, which also skips a leading one
		while(*p=='/')p++;
		if(!*p)break;
		sep=strchrnul(p,'/');
		n=sep-p;
		if(unlikely(n>=sizeof(name))){
			r=SETERR(ENAMETOOLONG);
			goto fail;
		}
		memcpy(name,p,n),name[n]=0;
		p=sep;
		/*
		 * Only the last component is opened with the caller's flags,
		 * the directories on the way just have to be traversable.
		 */
		while(*p=='/')p++;
		bool trailing=!*p&&*sep;
		bool follow=*p||trailing||!has_bit(flag,FILE_NOFOLLOW);
		if(trailing&&has_bit(flag,FILE_CREATE)&&!has_bit(flag,FILE_DIR)&&strcmp(name,".")&&strcmp(name,"..")){
			r=cur->type==FILE_FOLDER?file_permission(cur,PERM_EXEC):SETERR(ENOTDIR);
			if(!r)r=SETERR(EISDIR);
			goto fail;
		}
		/* The filesystem root is also the '..' boundary of a chroot. */
		if(root&&file_same_identity(cur,root)&&!strcmp(name,"..")){
			r=file_permission(cur,PERM_EXEC);
			if(!r)next=file_ref(cur);
		}else r=file_lookup_mode(
			cur,&next,name,*p?FILE_READ:flag,mode,*p?NULL:created,
			!*p&&must_dir
		);
		if(unlikely(r!=0))goto fail;
#ifdef CONFIG_PROTECTED_SYMLINKS
		if(next->type==FILE_SYMLINK&&!*p&&(follow||must_dir)&&
			(r=may_follow_link(cur,next)))goto fail;
#endif
		if(next->type==FILE_SYMLINK&&(file_mount_flags(next)&MS_NOSYMFOLLOW)&&
			(follow||must_dir)){
			r=SETERR(ELOOP);
			goto fail;
		}
		/* O_NOFOLLOW refuses a final link unless O_PATH asks for the link. */
		if(next->type==FILE_SYMLINK&&!must_dir&&!follow&&
			!has_bit(flag,FILE_PATH)){
			r=SETERR(ELOOP);
			goto fail;
		}
		if(next->type==FILE_SYMLINK&&!*p&&(follow||must_dir)){
			fs_driver*link_drv=file_driver(next);
			if(link_drv&&link_drv->fs_open_link){
				file*handle=NULL;
				if((r=security_inode_readlink(next)))goto fail;
				r=link_drv->fs_open_link(next,&handle);
				if(r!=0&&r!=1)goto fail;
				if(r==1){
					if(unlikely(!handle)){
						r=SETERR(ENOENT);
						goto fail;
					}
					if(unlikely(!file_beneath_root(root,handle))){
						file_unref(handle);
						r=SETERR(EXDEV);
						goto fail;
					}
					if((trailing||must_dir)&&handle->type!=FILE_FOLDER){
						file_unref(handle);
						r=SETERR(ENOTDIR);
						goto fail;
					}
					file_unref(cur),cur=handle;
					file_unref(next),next=NULL;
					*fresh=true;
					continue;
				}
			}
		}
		if(next->type==FILE_SYMLINK&&(follow||must_dir)){
			char*target,*joined;
			size_t used=0;
			target=buffers->storage;
			joined=buffers->storage+(1+(depth&1U))*PATH_MAX;
			if(unlikely((r=file_readlink(next,target,PATH_MAX,&used))!=0))goto fail;
			if(unlikely(used==0||used>=PATH_MAX)){
				r=SETERR(used==0?ENOENT:ENAMETOOLONG);
				goto fail;
			}
			target[used]=0;
			if(*sep){
				if(unlikely(snprintf(joined,PATH_MAX,"%s/%s",target,p)>=PATH_MAX)){
					r=SETERR(ENAMETOOLONG);
					goto fail;
				}
			}else strlcpy(joined,target,PATH_MAX);
			linkbase=file_ref(target[0]=='/'?
				(cur->fs&&cur->fs->anonymous?file_resolution_root(cur):root):cur);
			file_unref(next),next=NULL;
			file_unref(cur),cur=NULL;
			r=resolve(root,linkbase,out,joined,flag,mode,fresh,created,depth+1,
				must_dir,buffers);
			file_unref(linkbase);
			return r;
		}
		if(trailing&&next->type!=FILE_FOLDER){
			r=SETERR(ENOTDIR);
			goto fail;
		}
		*fresh=strcmp(name,".")!=0&&strcmp(name,"..")!=0;
		file_unref(cur);
		cur=next,next=NULL;
	}
	if(unlikely(must_dir&&cur->type!=FILE_FOLDER)){
		r=SETERR(ENOTDIR);
		goto fail;
	}
	*out=cur;
	return 0;
	fail:
	if(next)file_unref(next);
	file_unref(cur);
	*out=NULL;
	*fresh=false;
	*created=false;
	return r;
}

int file_open_mode(
	file*parent,file**out,const char*name,file_flag flag,mode_t mode
){
	int r;
	bool fresh=false,created=false,url_open;
	file*fo=NULL,*base,*root;
	resolve_buffers symlink={0};
	if(unlikely(!out||!name))RET(EINVAL);
	*out=NULL;
	url_open=has_bit(flag,FILE_URL);
	flag&=(file_flag)~FILE_URL;
	if(url_open&&file_path_is_url(name))return file_url_open_mode(out,name,flag,mode);
	/*
	 * An empty path would fall straight out of resolve() as the base
	 * directory, so opening "" would silently succeed and hand back a
	 * folder. Callers treat a successful open as "the named thing exists".
	 */
	if(unlikely(!name[0]))RET(ENOENT);
	if(parent&&parent->url_view&&
		(has_bit(flag,FILE_WRITE)||has_bit(flag,FILE_CREATE)))RET(EROFS);
	/* An absolute path and a missing parent start at the task's root. */
	root=task_get_root(task_current());
	if(!root){
		file*global=filesystem_get_root();
		if(global)root=file_ref(global);
	}
	base=(name[0]=='/'||!parent)?file_ref(root):file_ref(parent);
	if(unlikely(!base))RET(ENOENT);
	if(unlikely(!root))root=file_ref(base);
	if(unlikely(!(symlink.storage=malloc(3*PATH_MAX)))){
		file_unref(root);
		file_unref(base);
		RET(ENOMEM);
	}
	r=resolve(root,base,&fo,name,flag,mode,&fresh,&created,0,
		name[strlen(name)-1]=='/',&symlink);
	free(symlink.storage);
	file_unref(root);
	file_unref(base);
	if(unlikely(r!=0))RET(r);
	/* Normal names return EEXIST in lookup, before following a link. */
	if(unlikely(!created&&has_bit(flag,FILE_CREATE)&&has_bit(flag,FILE_EXCL))){
		file_unref(fo);
		RET(EEXIST);
	}
	if(unlikely(fo->type==FILE_FOLDER&&!has_bit(flag,FILE_PATH)&&
		(has_bit(flag,FILE_WRITE)||(has_bit(flag,FILE_CREATE)&&!has_bit(flag,FILE_DIR))))){
		file_unref(fo);
		RET(EISDIR);
	}
	if(unlikely(has_bit(flag,FILE_DIRECT)&&fo->type!=FILE_CHAR&&fo->type!=FILE_BLOCK&&!file_can_direct(fo))){
		file_unref(fo);
		RET(EINVAL);
	}
	if(unlikely(has_bit(flag,FILE_WRITE)&&fo->url_view)){
		file_unref(fo);
		RET(EROFS);
	}
	if(unlikely(has_bit(flag,FILE_WRITE)&&(file_mount_flags(fo)&MS_RDONLY)&&fo->type!=FILE_CHAR&&fo->type!=FILE_BLOCK)){
		file_unref(fo);
		RET(EROFS);
	}
	if(unlikely(has_bit(flag,FILE_EXEC)&&(file_mount_flags(fo)&MS_NOEXEC))){
		file_unref(fo);
		RET(EACCES);
	}
	if(unlikely((fo->type==FILE_CHAR||fo->type==FILE_BLOCK)&&
		((file_mount_flags(fo)&MS_NODEV)||fo->url_view)&&
		!has_bit(flag,FILE_PATH))){
		file_unref(fo);
		RET(EACCES);
	}
	if(unlikely(has_bit(flag,FILE_DIR)&&fo->type!=FILE_FOLDER)){
		file_unref(fo);
		RET(ENOTDIR);
	}
	/* Socket inodes are connection names, not openable data files. */
	if(unlikely(fo->type==FILE_SOCKET&&!has_bit(flag,FILE_PATH))){
		file_unref(fo);
		RET(ENXIO);
	}
	// what this open made is the caller's to use as it asked, whatever its mode
	if(!created&&unlikely((r=check_access(fo,flag))!=0)){
		file_unref(fo);
		return r;
	}
	if(has_bit(flag,FILE_NOATIME)){
		r=file_noatime_permission(fo);
		if(r){file_unref(fo);return r;}
	}
	if((r=security_file_open(fo,flag))){file_unref(fo);return r;}
	fs_driver*drv=file_driver(fo);
	if(!has_bit(flag,FILE_PATH)&&drv&&drv->fs_open_file){
		file*opened=NULL;
		r=drv->fs_open_file(fo,&opened,flag);
		if(!r&&opened!=fo)file_set_mount(opened,fo->mount);
		file_unref(fo);
		if(r)return r;
		fo=opened;fresh=true;
	}
	/*
	 * Only a handle this call created may have its per handle state set.
	 * "/" and any path ending in "." or ".." give back a folder that other
	 * holders are using, and writing to it would corrupt their view.
	 */
	if(fresh){
		fo->flags=flag&(FILE_ACCESS|FILE_STATUS|FILE_PATH|FILE_NOCTTY);
		fo->pos=0;
	}
	if((r=file_write_access_track(fo))){
		file_unref(fo);
		return r;
	}
	if((fo->type==FILE_CHAR||fo->type==FILE_BLOCK)&&!has_bit(flag,FILE_PATH)&&unlikely((r=devfs_bind(fo))!=0)){
		file_unref(fo);
		RET(r);
	}
	if(unlikely(has_bit(flag,FILE_DIRECT)&&!file_can_direct(fo))){
		file_unref(fo);
		RET(EINVAL);
	}
	if(fo->ops)fo->positional_io=fo->ops->positional_io;
	else fo->positional_io=fo->type==FILE_NORMAL;
	if((r=file_attach_inode(fo))){file_unref(fo);return r;}
	if(!fo->open_cred_inherited)file_capture_open_cred(fo);
	*out=fo;
	return 0;
}

int file_open(file*parent,file**out,const char*name,file_flag flag){
	return file_open_mode(parent,out,name,flag,default_create_mode(flag));
}

int file_open_private(
	file*parent,file**out,const char*name,file_flag flag,mode_t mode
){
	int r;
	bool created=false;
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	*out=NULL;
	r=file_lookup_mode(parent,out,name,flag,mode,&created,false);
	if(r)return r;
	if(unlikely(has_bit(flag,FILE_DIR)&&(*out)->type!=FILE_FOLDER)){
		file_unref(*out),*out=NULL;
		RET(ENOTDIR);
	}
	if(unlikely(has_bit(flag,FILE_WRITE)&&(*out)->fs&&
		((*out)->fs->mount_flags&MS_RDONLY))){
		file_unref(*out),*out=NULL;
		RET(EROFS);
	}
	return 0;
}

static file_open_retry_test_hook file_open_retry_test;
static void*file_open_retry_test_context;

void file_open_set_retry_test_hook(
	file_open_retry_test_hook hook,void*context
){
	file_open_retry_test=hook;
	file_open_retry_test_context=context;
}

void file_create_set_test_hook(file_create_test_hook hook,void*context){
	file_create_test=hook;
	file_create_test_context=context;
}

void file_create_set_conflict_test_hook(
	file_create_conflict_test_hook hook,void*context
){
	file_create_conflict_test=hook;
	file_create_conflict_test_context=context;
}

void file_create_run_conflict_test(void){
	if(file_create_conflict_test)
		file_create_conflict_test(file_create_conflict_test_context);
}

void file_create_run_failed_test(file*fo){
	if(file_create_failed_test)
		file_create_failed_test(file_create_failed_test_context,fo);
}

void file_create_set_failed_test_hook(
	file_create_failed_test_hook hook,void*context
){
	file_create_failed_test=hook;
	file_create_failed_test_context=context;
}

int file_open_retry(
	file*parent,file**out,const char*name,file_flag flag
){
	int r=0;
	unsigned yields=0;
	uint64_t deadline=0;
	fs_mount_restart_action action;
	filesystem_mount_restart_block_begin();
	for(;;){
		r=file_open(parent,out,name,flag);
		if(r!=EAGAIN)break;
		if(file_open_retry_test)
			file_open_retry_test(file_open_retry_test_context);
		action=filesystem_mount_restart_retry(&deadline);
		if(action==FS_MOUNT_RESTART_WAITED)continue;
		if(action==FS_MOUNT_RESTART_EXPIRED)break;
		if(++yields>=64)break;
		task_yield();
	}
	filesystem_mount_restart_block_end();
	return r;
}

/* Resolve a path from an explicit root, without the task's view of '/'. */
int file_open_from_root(
	file*root,file**out,const char*path,file_flag flag
){
	bool fresh=false,created=false;
	file*base=NULL,*fo=NULL;
	resolve_buffers symlink={0};
	int r;
	if(unlikely(!root||!out||!path))RET(EINVAL);
	*out=NULL;
	if(unlikely(!path[0]))RET(ENOENT);
	base=file_ref(root);
	if(unlikely(!(symlink.storage=malloc(3*PATH_MAX)))){
		file_unref(base);
		RET(ENOMEM);
	}
	r=resolve(root,base,&fo,path,flag,0,&fresh,&created,0,
		path[strlen(path)-1]=='/',&symlink);
	free(symlink.storage);
	file_unref(base);
	if(r)return r;
	if(unlikely(has_bit(flag,FILE_DIR)&&fo->type!=FILE_FOLDER)){
		file_unref(fo);
		RET(ENOTDIR);
	}
	if((r=file_attach_inode(fo))){file_unref(fo);return r;}
	*out=fo;
	return 0;
}

int file_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	return file_unref_close(fo);
}
