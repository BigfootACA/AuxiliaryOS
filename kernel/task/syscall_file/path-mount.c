/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * File descriptor system calls
 *
 * Two translations run through everything here. The filesystem core returns
 * a *positive* errno and reports byte counts through an out parameter; a
 * syscall returns a *negative* errno or the count itself. And a short read
 * or write is success at both layers, never an error.
 *
 */

// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<limits.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<termios.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/storage/block.h>
#include<kernel/fs/pipe.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/mnt.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include"syscall-file-private.h"

// the address space of the calling task, NULL when it has none
mm_struct*syscall_file_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

bool syscall_file_user_range(mm_struct*mm,uintn_t start,size_t len){
	if(!len)return true;
	if(unlikely(!mm||start<VIRT_USER_START||len>UINTN_MAX-start))return false;
	return start+len<=VIRT_USER_END;
}

static bool user_permission_range(mm_struct*mm,uintn_t start,size_t len,uint32_t prot){
	vm_area*area;
	uintn_t end,cur;
	if(!syscall_file_user_range(mm,start,len))return false;
	if(!len)return true;
	end=start+len;
	spinlock_lock(&mm->lock);
	for(cur=start;cur<end;cur=MIN(end,area->end)){
		if(unlikely(!(area=mm_find_area_locked(mm,cur))||!has_bit(area->prot,prot)||area->end<=cur)){
			spinlock_unlock(&mm->lock);
			return false;
		}
	}
	spinlock_unlock(&mm->lock);
	return true;
}

// Validate the whole writable userspace interval, including an unused tail.
bool syscall_file_user_write_range(mm_struct*mm,uintn_t start,size_t len){
	return user_permission_range(mm,start,len,VM_WRITE);
}

int syscall_file_path_parent(
	uintn_t dirfd,char*path,file**parent,char**leaf
){
	int r;
	char*slash,*dirpath;
	file*base=NULL,*dir=NULL;
	if(unlikely(!path||!path[0]||!parent||!leaf))RET(ENOENT);
	*parent=NULL,*leaf=NULL;
	slash=strrchr(path,'/');
	if(!slash){
		if(unlikely((r=syscall_file_dirfd_base(dirfd,path,&dir))!=0))RET(r);
		*parent=dir,*leaf=path;
		return 0;
	}
	if(unlikely(!slash[1]))RET(ENOENT);
	*leaf=slash+1;
	if(slash==path)dirpath="/";
	else *slash=0,dirpath=path;
	if(unlikely((r=syscall_file_dirfd_base(dirfd,dirpath,&base))!=0))RET(r);
	r=syscall_file_open(base,&dir,dirpath,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(unlikely(r!=0))RET(r);
	*parent=dir;
	return 0;
}

static bool trim_final_slashes(char*path){
	size_t len=strlen(path);
	bool trailing=len&&path[len-1]=='/';
	while(len>1&&path[len-1]=='/')path[--len]=0;
	return trailing;
}

/* Mutation paths never follow a final symlink, even with a slash. */
static int mutation_parent(uintn_t fd,char*path,file**parent,char**leaf,int root_error){
	int r;
	if(file_path_is_url(path))return (r=syscall_file_url_authorize(path))?r:EROFS;
	if(!strcmp(path,"/"))return root_error;
	if((r=syscall_file_path_parent(fd,path,parent,leaf)))return r;
	return file_permission(*parent,PERM_EXEC);
}

/*
 * Linux open flags into the core's file_flag. O_RDONLY is zero, so the
 * access mode has to be switched on rather than tested bit by bit.
 */
file_flag syscall_file_oflags_to_file(uintn_t flags){
	file_flag f=0;
	if(has_bit(flags,O_PATH)){
		f=FILE_PATH;
		if(has_bit(flags,O_DIRECTORY))f|=FILE_DIR;
		if(has_bit(flags,O_NOFOLLOW))f|=FILE_NOFOLLOW;
		return f;
	}
	switch(flags&O_ACCMODE){
		case O_WRONLY:f|=FILE_WRITE;break;
		case O_RDWR:f|=FILE_RW;break;
		default:f|=FILE_READ;break;
	}
	if(has_bit(flags,O_CREAT))f|=FILE_CREATE;
	if(has_bit(flags,O_EXCL))f|=FILE_EXCL;
	if(has_bit(flags,O_DIRECTORY))f|=FILE_DIR;
	if(has_bit(flags,O_APPEND))f|=FILE_APPEND;
	if(has_bit(flags,O_NONBLOCK))f|=FILE_NONBLOCK;
	if(has_bit(flags,O_NOFOLLOW))f|=FILE_NOFOLLOW;
	if(has_bit(flags,O_NOCTTY))f|=FILE_NOCTTY;
	if(has_bit(flags,O_DIRECT))f|=FILE_DIRECT;
	if(has_bit(flags,O_DSYNC))f|=FILE_DSYNC;
	if(has_bit(flags,__O_SYNC))f|=FILE_SYNC;
	if(has_bit(flags,O_NOATIME))f|=FILE_NOATIME;
	return f;
}

// and back again, for F_GETFL
uintn_t syscall_file_to_oflags(file_flag f){
	uintn_t o=O_RDONLY;
	if(has_bit(f,FILE_WRITE))o=has_bit(f,FILE_READ)?O_RDWR:O_WRONLY;
	if(has_bit(f,FILE_APPEND))o|=O_APPEND;
	if(has_bit(f,FILE_NONBLOCK))o|=O_NONBLOCK;
	if(has_bit(f,FILE_PATH))o|=O_PATH;
	if(has_bit(f,FILE_DIRECT))o|=O_DIRECT;
	if(has_bit(f,FILE_DSYNC))o|=O_DSYNC;
	if(has_bit(f,FILE_SYNC))o|=O_SYNC;
	if(has_bit(f,FILE_NOATIME))o|=O_NOATIME;
	return o;
}

static bool syscall_file_url_block_allowed(task *t)
{
	nsproxy*proxy;
	file*root,*global=filesystem_get_root();
	bool allowed;
	if (!t)
		return false;
	proxy = task_nsproxy_get(t);
	root = task_get_root(t);
	allowed = task_capable(t,NS_CAP_SYS_ADMIN)&&proxy&&
		proxy->ns[NS_MNT]==ns_initial(NS_MNT)&&
		proxy->ns[NS_USER]==ns_initial(NS_USER)&&root&&root==global;
	if (root)
		file_unref(root);
	if (proxy)
		nsproxy_put(proxy);
	return allowed;
}

static int syscall_file_url_authorize_inner(const char*path,unsigned int depth){
	const char*end=strstr(path,"://");
	char scheme[FILE_NAME_MAX];
	size_t length;
	fs_driver*driver;
	task*t=task_current();
	char*source=NULL;
	if(!end)return 0;
	length=(size_t)(end-path);
	if(length>=sizeof(scheme))return ENAMETOOLONG;
	memcpy(scheme,path,length);
	scheme[length]=0;
	if (!(driver = fs_driver_lookup(scheme)))
		return syscall_file_url_block_allowed(t) ? ENODEV : EPERM;
	if(driver->fs_url_mount){
		if(unlikely(depth>=FILE_URL_NEST_MAX))RET(ELOOP);
		int r=file_url_get_source(path,&source);

		if(r)return r;
		if (file_path_is_url(source))
			r = syscall_file_url_authorize_inner(source, depth + 1U);
		else if (!strncmp(source, "block:", 6))
			r = syscall_file_url_block_allowed(t) ? 0 : EPERM;
		else
			r = 0;
		free(source);
		return r;
	}
	return syscall_file_url_block_allowed(t) ? 0 : EPERM;
}

int syscall_file_url_authorize(const char*path){
	if(unlikely(!path))RET(EINVAL);
	return syscall_file_url_authorize_inner(path,0);
}

/* Call after syscall_file_dirfd_base or syscall_file_url_authorize. */
int syscall_file_open(file*parent,file**out,const char*path,file_flag flags){
	if(file_path_is_url(path))flags|=FILE_URL;
	return file_open(parent,out,path,flags);
}

int syscall_file_open_mode(
	file*parent,file**out,const char*path,file_flag flags,mode_t mode
){
	if(file_path_is_url(path))flags|=FILE_URL;
	return file_open_mode(parent,out,path,flags,mode);
}

/* Resolve the directory from which a path starts, taking one reference. */
int syscall_file_dirfd_base(uintn_t dirfd,const char*path,file**out){
	file*base;
	task*t=task_current();
	int r;
	if(unlikely(!path||!out))RET(EINVAL);
	*out=NULL;
	if(path[0]=='/'||file_path_is_url(path)){
		if(file_path_is_url(path)&&
			unlikely((r=syscall_file_url_authorize(path))!=0))return r;
		if(unlikely(!(base=task_get_root(t))))RET(ENOENT);
	}else if((intn_t)dirfd==AT_FDCWD){
		base=task_get_cwd(t);
		if(!base)base=task_get_root(t);
		if(unlikely(!base))RET(ENOENT);
	}else if(unlikely(!(base=fd_get((int)dirfd))))RET(EBADF);
	if(unlikely(base->type!=FILE_FOLDER)){
		file_unref(base);
		RET(ENOTDIR);
	}
	*out=base;
	return 0;
}

static intn_t sys_getcwd(uintn_t buf,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char path[FILE_PATH_MAX];
	size_t used;
	int r;
	task*t=task_current();
	mm_struct*mm=syscall_file_mm();
	file*cwd=task_get_cwd(t);
	file*root=task_get_root(t);
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!cwd||!mm){
		r=-ENOENT;
		goto done;
	}
	if(!buf||len==0){
		r=-EINVAL;
		goto done;
	}
	if(!file_get_path_from_root(root,cwd,path,sizeof(path))){
		r=-ERANGE;
		goto done;
	}
	used=strlen(path)+1;
	if(used>len){
		r=-ERANGE;
		goto done;
	}
	r=mm_copy_to_user(mm,buf,path,used)==0?0:-EFAULT;
	if(!r)r=(intn_t)used;
done:
	if(root)file_unref(root);
	if(cwd)file_unref(cwd);
	return r;
}

static intn_t sys_chdir(uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*dir=NULL;
	task*t=task_current();
	mm_struct*mm=syscall_file_mm();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=syscall_file_dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=syscall_file_open(base,&dir,name,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(r!=0)return -r;
	// a working directory is one to search
	if((r=file_permission(dir,PERM_EXEC|PERM_CHDIR))!=0){
		file_unref(dir);
		return -r;
	}
	r=task_set_cwd(t,dir);
	file_unref(dir);
	if(r)return -r;
	return 0;
}

static intn_t sys_fchdir(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	file*dir;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(dir=fd_get((int)fd)))return -EBADF;
	if(dir->type!=FILE_FOLDER){
		file_unref(dir);
		return -ENOTDIR;
	}
	if((r=file_permission(dir,PERM_EXEC|PERM_CHDIR))==0)
		r=task_set_cwd(task_current(),dir);
	file_unref(dir);
	return -r;
}

static intn_t sys_chroot(uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*dir=NULL;
	task*t=task_current();
	mm_struct*mm=syscall_file_mm();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!mm)return -ESRCH;
	if (!task_capable(t, NS_CAP_SYS_CHROOT))
		return -EPERM;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=syscall_file_dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=syscall_file_open(base,&dir,name,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(r)return -r;
	if((r=file_permission(dir,PERM_EXEC|PERM_CHDIR))==0)
		r=task_set_root(t,dir);
	file_unref(dir);
	return -r;
}

static intn_t sys_pivot_root(
	uintn_t new_root,uintn_t put_old,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	char new_name[FILE_PATH_MAX],put_name[FILE_PATH_MAX];
	file*base=NULL,*new_dir=NULL,*put_dir=NULL;
	task*t=task_current();
	mm_struct*mm=syscall_file_mm();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!mm)return -ESRCH;
	if (!task_capable(t, NS_CAP_SYS_ADMIN))
		return -EPERM;
	if(mm_copy_str_from_user(mm,new_name,new_root,sizeof(new_name))!=0||
		mm_copy_str_from_user(mm,put_name,put_old,sizeof(put_name))!=0)
		return -EFAULT;
	if((r=syscall_file_dirfd_base(AT_FDCWD,new_name,&base))!=0)return -r;
	r=syscall_file_open(base,&new_dir,new_name,FILE_PATH|FILE_DIR);
	file_unref(base),base=NULL;
	if(r)return -r;
	if((r=syscall_file_dirfd_base(AT_FDCWD,put_name,&base))!=0)goto done;
	r=syscall_file_open(base,&put_dir,put_name,FILE_PATH|FILE_DIR);
	if(r)goto done;
	if((r=file_permission(new_dir,PERM_EXEC|PERM_CHDIR))==0&&
		(r=file_permission(put_dir,PERM_EXEC|PERM_CHDIR))==0)
		r=filesystem_pivot_root(new_dir,put_dir);
done:
	if(base)file_unref(base);
	if(new_dir)file_unref(new_dir);
	if(put_dir)file_unref(put_dir);
	return -r;
}

#define MOUNT_KNOWN_FLAGS ( \
	MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC|MS_SYNCHRONOUS|MS_REMOUNT| \
	MS_MANDLOCK|MS_DIRSYNC|MS_NOSYMFOLLOW|MS_NOATIME|MS_NODIRATIME| \
	MS_BIND|MS_MOVE|MS_REC|MS_SILENT|MS_POSIXACL|MS_UNBINDABLE| \
	MS_PRIVATE|MS_SLAVE|MS_SHARED|MS_RELATIME|MS_KERNMOUNT| \
	MS_I_VERSION|MS_STRICTATIME|MS_LAZYTIME|MS_SUBMOUNT| \
	MS_NOREMOTELOCK|MS_NOSEC|MS_BORN|MS_ACTIVE|MS_NOUSER \
)

#define MOUNT_UNSUPPORTED_FLAGS ( \
	MS_KERNMOUNT|MS_SUBMOUNT|MS_NOREMOTELOCK|MS_NOSEC| \
	MS_BORN|MS_ACTIVE|MS_NOUSER|MS_MANDLOCK|MS_POSIXACL|MS_I_VERSION| \
	MS_SYNCHRONOUS|MS_DIRSYNC|MS_RELATIME|MS_STRICTATIME|MS_LAZYTIME \
)

// mounting and unmounting require SYS_ADMIN in the mount namespace
static bool mount_allowed(void){
	mnt_namespace*ns=mnt_ns_current();
	bool allowed=ns_capable(ns?&ns->ns:NULL,NS_CAP_SYS_ADMIN);
	ns_put(ns?&ns->ns:NULL);
	return allowed;
}

static int mount_flags_validate(unsigned long*value){
	unsigned long flags;
	if(unlikely(!value))RET(EINVAL);
	flags=*value;
	/* Linux still accepts the old magic prefix and removes it before use. */
	if((flags&MS_MGC_MSK)==MS_MGC_VAL)flags&=~MS_MGC_MSK;
	if(flags&~MOUNT_KNOWN_FLAGS)RET(EINVAL);
	if(flags&MOUNT_UNSUPPORTED_FLAGS)RET(EOPNOTSUPP);
	*value=flags;
	return 0;
}

static intn_t sys_mount(
	uintn_t source,uintn_t target,uintn_t type,uintn_t raw_flags,
	uintn_t data,uintn_t a5
){
	int r;
	unsigned long flags=(unsigned long)raw_flags;
	char source_name[FILE_PATH_MAX],target_name[FILE_PATH_MAX];
	char options[FILE_PATH_MAX];
	char type_name[FILE_NAME_MAX];
	file*base=NULL,*at=NULL,*device=NULL;
	gendisk*disk=NULL;
	bool block_backed,is_9p,is_virtio;
	mm_struct*mm=syscall_file_mm();
	(void)a5;
	if(!mm)return -EFAULT;
	// what is mounted decides what runs as whom, and covers what others rely on
	if(!mount_allowed())return -EPERM;
	if(unlikely((r=mount_flags_validate(&flags))!=0))return -r;
	if(!target)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,target_name,target,sizeof(target_name)))!=0)
		return -r;
	memzero(source_name,sizeof(source_name));
	if(source&&(r=mm_copy_str_from_user(
		mm,source_name,source,sizeof(source_name)
	))!=0)return -r;
	memzero(options,sizeof(options));
	if(data&&(r=mm_copy_str_from_user(mm,options,data,sizeof(options)))!=0)
		return -r;
	if((flags&MS_BIND)&&!(flags&MS_REMOUNT)){
		if(!source_name[0])return -EINVAL;
		if((r=syscall_file_dirfd_base(AT_FDCWD,source_name,&base))!=0)return -r;
		r=syscall_file_open(base,&device,source_name,FILE_PATH);
		file_unref(base);
		if(r)return -r;
		if((r=syscall_file_dirfd_base(AT_FDCWD,target_name,&base))!=0){
			file_unref(device);
			return -r;
		}
		r=syscall_file_open(base,&at,target_name,FILE_PATH);
		file_unref(base);
		if(r==0)r=filesystem_bind(device,at,flags&MS_REC);
		file_unref(device);
		file_unref(at);
		return r==0?0:-r;
	}
	if(flags&MS_MOVE){
		size_t source_len=strlen(source_name),target_len=strlen(target_name);
		file_flag source_flags=FILE_PATH,target_flags=FILE_PATH;
		if(source_len&&source_name[source_len-1]=='/')source_flags|=FILE_DIR;
		if(target_len&&target_name[target_len-1]=='/')target_flags|=FILE_DIR;
		if(!source_name[0])return -EINVAL;
		if((r=syscall_file_dirfd_base(AT_FDCWD,source_name,&base))!=0)return -r;
		r=syscall_file_open(base,&device,source_name,source_flags);
		file_unref(base);
		if(r)return -r;
		if((r=syscall_file_dirfd_base(AT_FDCWD,target_name,&base))!=0){file_unref(device);return -r;}
		r=syscall_file_open(base,&at,target_name,target_flags);
		file_unref(base);
		if(r==0)r=filesystem_move(device,at);
		file_unref(device);
		file_unref(at);
		return r==0?0:-r;
	}
	if(flags&(MS_SHARED|MS_SLAVE|MS_PRIVATE|MS_UNBINDABLE)){
		unsigned selectors=!!(flags&MS_SHARED)+!!(flags&MS_SLAVE)+
			!!(flags&MS_PRIVATE)+!!(flags&MS_UNBINDABLE);
		if(selectors!=1)return -EINVAL;
		if((r=syscall_file_dirfd_base(AT_FDCWD,target_name,&base))!=0)return -r;
		r=syscall_file_open(base,&at,target_name,FILE_PATH|FILE_DIR);
		file_unref(base);
		if(r)return -r;
		r=filesystem_set_propagation(at,flags,flags&MS_REC);
		file_unref(at);
		return r==0?0:-r;
	}
	if(flags&MS_REMOUNT){
		if((r=syscall_file_dirfd_base(AT_FDCWD,target_name,&base))!=0)return -r;
		r=syscall_file_open(base,&at,target_name,FILE_PATH);
		file_unref(base);
		if(r)return -r;
		r=filesystem_remount(at,flags);
		file_unref(at);
		return r==0?0:-r;
	}
	if(!type)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,type_name,type,sizeof(type_name)))!=0)
		return -r;
	bool is_fuse=!strcmp(type_name,"fuse")||!strncmp(type_name,"fuse.",5);
	if(is_fuse)strlcpy(type_name,"fuse",sizeof(type_name));
	is_9p=!strcmp(type_name,"9p");
	is_virtio=!strcmp(type_name,"virtio-fs");
	if(!strcmp(type_name,"vfat")||!strcmp(type_name,"msdos"))
		strlcpy(type_name,"fat",sizeof(type_name));
	fs_driver*driver=fs_driver_lookup(type_name);
	if(!driver)return -ENODEV;
	if(options[0]&&!is_fuse&&!driver->accepts_options)return -EOPNOTSUPP;
	block_backed=driver->requires_device;
	bool is_url_driver=driver->fs_url_mount&&file_path_is_url(source_name);
	if(strcmp(type_name,"tmpfs")&&strcmp(type_name,"cgroup2")&&
		strcmp(type_name,"proc")&&
		!block_backed&&!is_9p&&!is_fuse&&!is_virtio&&!is_url_driver)
		return fs_driver_lookup(type_name)?-EOPNOTSUPP:-ENODEV;
	if((r=syscall_file_dirfd_base(AT_FDCWD,target_name,&base))!=0)return -r;
	r=syscall_file_open(base,&at,target_name,FILE_PATH|FILE_DIR);
	file_unref(base),base=NULL;
	if(r!=0)return -r;
	if(block_backed){
		if(!source||!source_name[0]){
			r=ENODEV;
			goto done;
		}
		if((r=syscall_file_dirfd_base(AT_FDCWD,source_name,&base))!=0)goto done;
		r=syscall_file_open(base,&device,source_name,FILE_READ);
		file_unref(base),base=NULL;
		if(r!=0)goto done;
		if(device->type!=FILE_BLOCK||!(disk=device->private)){
			r=ENOTBLK;
			goto done;
		}
		r=filesystem_mount_ex(
			at,type_name,source_name,disk,flags,options[0]?options:NULL,NULL
		);
	}else if(is_virtio)r=source_name[0]?filesystem_mount_ex(
		at,"virtio-fs",source_name,NULL,flags,NULL,NULL
	):EINVAL;
	else if(is_url_driver){
		r=syscall_file_url_authorize(source_name);
		if(!r)r=filesystem_mount_ex(
			at,type_name,source_name,NULL,flags,NULL,NULL
		);
	}
	else if(is_fuse)r=filesystem_mount_ex(
		at,"fuse",source_name[0]?source_name:"fuse",NULL,flags,options,NULL
	);else if(is_9p)r=filesystem_mount_ex(
		at,"9p",source_name[0]?source_name:"9p",NULL,
		flags,options[0]?options:NULL,NULL
	);else r=filesystem_mount_ex(
		at,type_name,source_name[0]?source_name:type_name,NULL,
		flags,options[0]?options:NULL,NULL
	);
done:
	if(base)file_unref(base);
	if(device)file_unref(device);
	file_unref(at);
	return r==0?0:-r;
}

static intn_t sys_umount2(
	uintn_t target,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*at=NULL;
	file_flag open_flags=FILE_PATH;
	mm_struct*mm=syscall_file_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mount_allowed())return -EPERM;
	if(flags&~(MNT_FORCE|MNT_DETACH|MNT_EXPIRE|UMOUNT_NOFOLLOW))return -EINVAL;
	if((flags&MNT_EXPIRE)&&(flags&(MNT_FORCE|MNT_DETACH)))return -EINVAL;
	if(!mm||!target)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,target,sizeof(name)))!=0)return -r;
	if((r=syscall_file_dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	size_t length=strlen(name);
	if(length&&name[length-1]=='/')open_flags|=FILE_DIR;
	if(flags&UMOUNT_NOFOLLOW)open_flags|=FILE_NOFOLLOW;
	r=syscall_file_open(base,&at,name,open_flags);
	file_unref(base);
	if(r!=0)return -r;
	r=filesystem_umount2(at,(unsigned)flags);
	file_unref(at);
	return r==0?0:-r;
}

static intn_t sys_mkdirat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*leaf;
	file*parent=NULL,*dir=NULL;
	mm_struct*mm=syscall_file_mm();
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,path,sizeof(name)))!=0)return -r;
	/*
	 * Linux resolves trailing slashes away, so mkdir("/") and a trailing
	 * slash on an existing folder both report EEXIST, not ENOENT.
	 */
	trim_final_slashes(name);
	if(!strcmp(name,"/"))return -EEXIST;
	if((r=syscall_file_path_parent(dirfd,name,&parent,&leaf))!=0)return -r;
	// the caller's mode, which its umask or the folder's default list narrows
	if(!strcmp(leaf,".")||!strcmp(leaf,".."))r=EEXIST;
	else if(!(r=file_create(parent,&dir,leaf,FILE_DIR|FILE_READ|FILE_UMASK,(mode_t)mode&07777)))file_unref(dir);
	file_unref(parent);
	return r==0?0:-r;
}

/*
 * A name can go to another file between its lookup and the change to it, which
 * then says ENOENT. Look again, until the lookup itself finds nothing.
 */
#define NAME_TRIES 8

static intn_t sys_unlinkat(uintn_t dirfd,uintn_t path,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	unsigned tries=0;
	char name[FILE_PATH_MAX],*leaf;
	file*base=NULL,*fo=NULL;
	bool dir=flags&AT_REMOVEDIR,trailing;
	mm_struct*mm=syscall_file_mm();
	(void)a3;(void)a4;(void)a5;
	if(flags&~AT_REMOVEDIR)return -EINVAL;
	if(!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	trailing=trim_final_slashes(name);
	r=mutation_parent(dirfd,name,&base,&leaf,dir?EBUSY:EISDIR);
	if(!r){
		if(!strcmp(leaf,"."))r=dir?EINVAL:EISDIR;
		else if(!strcmp(leaf,".."))r=dir?ENOTEMPTY:EISDIR;
		else do{
			if((r=file_lookup(base,&fo,leaf,FILE_PATH|FILE_NOFOLLOW)))break;
			if((dir||trailing)&&fo->type!=FILE_FOLDER)r=ENOTDIR;
			else if(!dir&&fo->type==FILE_FOLDER)r=EISDIR;
			else r=file_remove(fo);
			file_unref(fo),fo=NULL;
		}while(r==ENOENT&&++tries<NAME_TRIES);
	}
	if(base)file_unref(base);
	return r==0?0:-r;
}

intn_t syscall_file_renameat(uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,uintn_t flags){
	int r;
	char oldname[FILE_PATH_MAX],newname[FILE_PATH_MAX],*oldleaf,*leaf;
	file*base=NULL,*fo=NULL,*parent=NULL;
	bool old_trailing,new_trailing;
	unsigned tries=0;
	mm_struct*mm=syscall_file_mm();
	if(!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,oldname,oldpath,sizeof(oldname))!=0)return -EFAULT;
	if(mm_copy_str_from_user(mm,newname,newpath,sizeof(newname))!=0)return -EFAULT;
	old_trailing=trim_final_slashes(oldname),new_trailing=trim_final_slashes(newname);
	if((r=mutation_parent(olddir,oldname,&base,&oldleaf,EBUSY)))goto done;
	if((r=mutation_parent(newdir,newname,&parent,&leaf,flags&RENAME_NOREPLACE?EEXIST:EBUSY)))goto done;
	if(!file_same_mount(base,parent)){r=EXDEV;goto done;}
	if(!strcmp(oldleaf,".")||!strcmp(oldleaf,"..")){r=EBUSY;goto done;}
	if(!strcmp(leaf,".")||!strcmp(leaf,"..")){r=flags&RENAME_NOREPLACE?EEXIST:EBUSY;goto done;}
	do{
		if(fo)file_unref(fo),fo=NULL;
		if((r=file_lookup(base,&fo,oldleaf,FILE_PATH|FILE_NOFOLLOW)))goto done;
		if((old_trailing||(new_trailing&&!(flags&RENAME_EXCHANGE)))&&fo->type!=FILE_FOLDER){r=ENOTDIR;goto done;}
		if(new_trailing&&(flags&RENAME_EXCHANGE))flags|=FILE_RENAME_TARGET_DIR;
		r=file_rename_flags(fo,parent,leaf,(unsigned)flags);
	}while(r==ENOENT&&++tries<NAME_TRIES);
done:
	if(base)file_unref(base);
	if(parent)file_unref(parent);
	if(fo)file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_renameat(uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,uintn_t a4,uintn_t a5){
	(void)a4;(void)a5;
	return syscall_file_renameat(olddir,oldpath,newdir,newpath,0);
}

// ---------------------------------------------------------------- open

static intn_t sys_openat(uintn_t dirfd,uintn_t path,uintn_t flags,uintn_t mode,uintn_t a4,uintn_t a5){
	int r,fd;
	mm_struct*mm;
	file*base=NULL,*fo=NULL;
	char name[FILE_PATH_MAX];
	file_flag flag=syscall_file_oflags_to_file(flags);
	(void)a4;(void)a5;
	if((flag&(FILE_CREATE|FILE_DIR))==(FILE_CREATE|FILE_DIR))return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	/*
	 * AT_FDCWD means "relative to the working directory". There is no
	 * working directory yet, and file_open() already treats a NULL parent
	 * as the root, which is the same thing for a process that has never
	 * had one.
	 */
	if((r=syscall_file_dirfd_base(dirfd,name,&base))!=0)return -r;
	r=syscall_file_open_mode(base,&fo,name,flag|FILE_UMASK,(mode_t)mode&07777);
	file_unref(base);
	if(r!=0)return -r;
	if(fo->type==FILE_SYMLINK&&!has_bit(flags,O_PATH)){
		file_unref(fo);
		return -ELOOP;
	}
	/*
	 * O_TRUNC is not something the core's open understands, so it is a
	 * separate step. A failure here still leaves a usable handle, so the
	 * file is opened and only the truncation is reported.
	 */
	if(has_bit(flags,O_TRUNC)&&fo->type==FILE_NORMAL&&has_bit(flag,FILE_WRITE)){
		if((r=file_truncate(fo,0))!=0){
			file_unref(fo);
			return -r;
		}
	}
	// a folder opened to be read was checked for reading just now
	if((fd=fd_install(fo,0,(has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0)|
		(fo->type==FILE_FOLDER&&!has_bit(flags,O_PATH)&&has_bit(flag,FILE_READ)?FD_LISTABLE:0)))<0){
		file_unref(fo);
		return fd;
	}
	return fd;
}

static mode_t umask_of(const task*t){
	return t?task_get_umask((task*)t):0;
}

static intn_t sys_mknodat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t dev,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	file_type type;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	switch((mode_t)mode&S_IFMT){
		case S_IFCHR:type=FILE_CHAR;break;
		case S_IFBLK:type=FILE_BLOCK;break;
		case S_IFIFO:type=FILE_PIPE;break;
		default:return -EINVAL;
	}
	if(type!=FILE_PIPE&&!task_capable(task_current(),NS_CAP_MKNOD))return -EPERM;
	if((r=syscall_file_path_parent(dirfd,name,&parent,&leaf))!=0)return -r;
	r=file_mknod(parent,NULL,leaf,type,(mode_t)mode&07777&~umask_of(task_current()),(dev_t)dev);
	file_unref(parent);
	return r==0?0:-r;
}

static intn_t sys_symlinkat(uintn_t target,uintn_t dirfd,uintn_t linkpath,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char*to,name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	mm_struct*mm;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(!(to=malloc(PATH_MAX)))return -ENOMEM;
	if((r=mm_copy_str_from_user(mm,to,target,PATH_MAX))!=0){
		free(to);
		return -r;
	}
	if((r=mm_copy_str_from_user(mm,name,linkpath,sizeof(name)))!=0){
		free(to);
		return -r;
	}
	if((r=syscall_file_path_parent(dirfd,name,&parent,&leaf))!=0){
		free(to);
		return -r;
	}
	r=file_symlink(parent,NULL,leaf,to);
	file_unref(parent);
	free(to);
	return r==0?0:-r;
}

static intn_t sys_readlinkat(uintn_t dirfd,uintn_t path,uintn_t buf,uintn_t len,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*target;
	size_t used=0,copy;
	file*base=NULL,*fo=NULL;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(unlikely(len==0))return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=syscall_file_dirfd_base(dirfd,name,&base))!=0)return -r;
	r=syscall_file_open(base,&fo,name,FILE_PATH|FILE_NOFOLLOW);
	file_unref(base);
	if(r!=0)return -r;
	if(unlikely(!(target=malloc(PATH_MAX)))){
		file_unref(fo);
		return -ENOMEM;
	}
	r=file_readlink(fo,target,PATH_MAX,&used);
	file_unref(fo);
	copy=MIN(used,(size_t)len);
	if(r==0&&copy&&mm_copy_to_user(mm,buf,target,copy)!=0)r=EFAULT;
	free(target);
	return r==0?(intn_t)copy:-r;
}

REGISTER_SYSCALL(openat,SYS_openat,"openat",sys_openat);
REGISTER_SYSCALL(getcwd,SYS_getcwd,"getcwd",sys_getcwd);
REGISTER_SYSCALL(chdir,SYS_chdir,"chdir",sys_chdir);
REGISTER_SYSCALL(fchdir,SYS_fchdir,"fchdir",sys_fchdir);
REGISTER_SYSCALL(chroot,SYS_chroot,"chroot",sys_chroot);
REGISTER_SYSCALL(pivot_root,SYS_pivot_root,"pivot_root",sys_pivot_root);
REGISTER_SYSCALL(mkdirat,SYS_mkdirat,"mkdirat",sys_mkdirat);
REGISTER_SYSCALL(unlinkat,SYS_unlinkat,"unlinkat",sys_unlinkat);
REGISTER_SYSCALL(renameat,SYS_renameat,"renameat",sys_renameat);
REGISTER_SYSCALL(umount2,SYS_umount2,"umount2",sys_umount2);
REGISTER_SYSCALL(mount,SYS_mount,"mount",sys_mount);
REGISTER_SYSCALL(mknodat,SYS_mknodat,"mknodat",sys_mknodat);
REGISTER_SYSCALL(symlinkat,SYS_symlinkat,"symlinkat",sys_symlinkat);
REGISTER_SYSCALL(readlinkat,SYS_readlinkat,"readlinkat",sys_readlinkat);
