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
#include<sys/stat.h>
#include<sys/ioctl.h>
#include<termios.h>
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>
#include<kernel/fd.h>
#include<kernel/pipe.h>

// the address space of the calling task, NULL when it has none
static mm_struct*syscall_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static int path_parent(uintn_t dirfd,char*path,file**parent,char**leaf);

/*
 * Linux open flags into the core's file_flag. O_RDONLY is zero, so the
 * access mode has to be switched on rather than tested bit by bit.
 */
static file_flag oflags_to_file(uintn_t flags){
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
	return f;
}

// and back again, for F_GETFL
static uintn_t file_to_oflags(file_flag f){
	uintn_t o=O_RDONLY;
	if(has_bit(f,FILE_WRITE))o=has_bit(f,FILE_READ)?O_RDWR:O_WRONLY;
	if(has_bit(f,FILE_APPEND))o|=O_APPEND;
	if(has_bit(f,FILE_NONBLOCK))o|=O_NONBLOCK;
	if(has_bit(f,FILE_PATH))o|=O_PATH;
	return o;
}

/* Resolve the directory from which a path starts, taking one reference. */
static int dirfd_base(uintn_t dirfd,const char*path,file**out){
	file*base;
	task*t=task_current();
	if(unlikely(!path||!out))RET(EINVAL);
	*out=NULL;
	if(path[0]=='/'){
		if(unlikely(!(base=filesystem_get_root())))RET(ENOENT);
		base=file_ref(base);
	}else if((intn_t)dirfd==AT_FDCWD){
		base=t&&t->cwd?file_ref(t->cwd):file_ref(filesystem_get_root());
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
	task*t=task_current();
	mm_struct*mm=syscall_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!t->cwd||!mm)return -ENOENT;
	if(!buf||len==0)return -EINVAL;
	if(!file_get_path(t->cwd,path,sizeof(path)))return -ERANGE;
	used=strlen(path)+1;
	if(used>len)return -ERANGE;
	if(mm_copy_to_user(mm,buf,path,used)!=0)return -EFAULT;
	return (intn_t)used;
}

static intn_t sys_chdir(uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*dir=NULL,*old;
	task*t=task_current();
	mm_struct*mm=syscall_mm();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=file_open(base,&dir,name,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(r!=0)return -r;
	old=t->cwd,t->cwd=dir;
	if(old)file_unref(old);
	return 0;
}

static intn_t sys_mkdirat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	mm_struct*mm=syscall_mm();
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=path_parent(dirfd,name,&parent,&leaf))!=0)return -r;
	r=file_mkdir(parent,NULL,leaf,(mode_t)mode&07777);
	file_unref(parent);
	return r==0?0:-r;
}

static intn_t sys_unlinkat(uintn_t dirfd,uintn_t path,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*fo=NULL;
	mm_struct*mm=syscall_mm();
	(void)a3;(void)a4;(void)a5;
	if(flags&~AT_REMOVEDIR)return -EINVAL;
	if(!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=dirfd_base(dirfd,name,&base))!=0)return -r;
	r=file_open(base,&fo,name,FILE_PATH|FILE_NOFOLLOW);
	file_unref(base);
	if(r!=0)return -r;
	if((flags&AT_REMOVEDIR)&&fo->type!=FILE_FOLDER)r=ENOTDIR;
	else if(!(flags&AT_REMOVEDIR)&&fo->type==FILE_FOLDER)r=EISDIR;
	else r=file_remove(fo);
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_renameat(uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,uintn_t a4,uintn_t a5){
	int r;
	char oldname[FILE_PATH_MAX],newname[FILE_PATH_MAX],*leaf;
	file*base=NULL,*fo=NULL,*parent=NULL;
	mm_struct*mm=syscall_mm();
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(mm_copy_str_from_user(mm,oldname,oldpath,sizeof(oldname))!=0)return -EFAULT;
	if(mm_copy_str_from_user(mm,newname,newpath,sizeof(newname))!=0)return -EFAULT;
	if((r=dirfd_base(olddir,oldname,&base))!=0)return -r;
	r=file_open(base,&fo,oldname,FILE_PATH|FILE_NOFOLLOW);
	file_unref(base);
	if(r!=0)return -r;
	if((r=path_parent(newdir,newname,&parent,&leaf))==0)
		r=file_rename(fo,parent,leaf);
	if(parent)file_unref(parent);
	file_unref(fo);
	return r==0?0:-r;
}

/* Split a creation path and resolve its parent directory. */
static int path_parent(uintn_t dirfd,char*path,file**parent,char**leaf){
	int r;
	char*slash,*dirpath;
	file*base=NULL,*dir=NULL;
	if(unlikely(!path||!path[0]||!parent||!leaf))RET(ENOENT);
	*parent=NULL,*leaf=NULL;
	slash=strrchr(path,'/');
	if(!slash){
		if(unlikely((r=dirfd_base(dirfd,path,&dir))!=0))RET(r);
		*parent=dir,*leaf=path;
		return 0;
	}
	if(unlikely(!slash[1]))RET(ENOENT);
	*leaf=slash+1;
	if(slash==path)dirpath="/";
	else *slash=0,dirpath=path;
	if(unlikely((r=dirfd_base(dirfd,dirpath,&base))!=0))RET(r);
	r=file_open(base,&dir,dirpath,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(unlikely(r!=0))RET(r);
	*parent=dir;
	return 0;
}

// ---------------------------------------------------------------- open

static intn_t sys_openat(uintn_t dirfd,uintn_t path,uintn_t flags,uintn_t mode,uintn_t a4,uintn_t a5){
	int r,fd;
	mm_struct*mm;
	file*base=NULL,*fo=NULL;
	char name[FILE_PATH_MAX];
	file_flag flag=oflags_to_file(flags);
	(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	/*
	 * AT_FDCWD means "relative to the working directory". There is no
	 * working directory yet, and file_open() already treats a NULL parent
	 * as the root, which is the same thing for a process that has never
	 * had one.
	 */
	if((r=dirfd_base(dirfd,name,&base))!=0)return -r;
	r=file_open_mode(base,&fo,name,flag,(mode_t)mode&07777);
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
	if((fd=fd_install(fo,0,has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0))<0){
		file_unref(fo);
		return fd;
	}
	return fd;
}

static intn_t sys_mknodat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t dev,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	file_type type;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	switch((mode_t)mode&S_IFMT){
		case S_IFCHR:type=FILE_CHAR;break;
		case S_IFBLK:type=FILE_BLOCK;break;
		default:return -EINVAL;
	}
	if((r=path_parent(dirfd,name,&parent,&leaf))!=0)return -r;
	r=file_mknod(parent,NULL,leaf,type,(mode_t)mode&07777,(dev_t)dev);
	file_unref(parent);
	return r==0?0:-r;
}

static intn_t sys_symlinkat(uintn_t target,uintn_t dirfd,uintn_t linkpath,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char to[FILE_PATH_MAX],name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	mm_struct*mm;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,to,target,sizeof(to))!=0)return -EFAULT;
	if(mm_copy_str_from_user(mm,name,linkpath,sizeof(name))!=0)return -EFAULT;
	if((r=path_parent(dirfd,name,&parent,&leaf))!=0)return -r;
	r=file_symlink(parent,NULL,leaf,to);
	file_unref(parent);
	return r==0?0:-r;
}

static intn_t sys_readlinkat(uintn_t dirfd,uintn_t path,uintn_t buf,uintn_t len,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*target;
	size_t used=0,cap;
	file*base=NULL,*fo=NULL;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(unlikely(len==0))return -EINVAL;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if((r=dirfd_base(dirfd,name,&base))!=0)return -r;
	r=file_open(base,&fo,name,FILE_PATH|FILE_NOFOLLOW);
	file_unref(base);
	if(r!=0)return -r;
	cap=MIN((size_t)len,(size_t)FILE_PATH_MAX);
	if(unlikely(!(target=malloc(cap)))){
		file_unref(fo);
		return -ENOMEM;
	}
	r=file_readlink(fo,target,cap,&used);
	file_unref(fo);
	if(r==0&&used&&mm_copy_to_user(mm,buf,target,used)!=0)r=EFAULT;
	free(target);
	return r==0?(intn_t)used:-r;
}

static int file_stat(file*fo,struct stat*st){
	size_t size=0;
	if(unlikely(!fo||!st))RET(EINVAL);
	memzero(st,sizeof(*st));
	if((fo->type==FILE_NORMAL||fo->type==FILE_SYMLINK)&&
	   file_get_size(fo,&size)!=0)size=0;
	st->st_ino=1;
	st->st_mode=(uint32_t)file_get_mode(fo);
	st->st_nlink=1;
	st->st_rdev=fo->rdev;
	st->st_size=(int64_t)size;
	st->st_blksize=PAGE_SIZE;
	st->st_blocks=(int64_t)((size+511)/512);
	return 0;
}

static intn_t sys_fstat(uintn_t fd,uintn_t statbuf,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	struct stat st;
	mm_struct*mm;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_stat(fo,&st);
	file_unref(fo);
	if(r!=0)return -r;
	return mm_copy_to_user(mm,statbuf,&st,sizeof(st))==0?0:-EFAULT;
}

static intn_t sys_newfstatat(uintn_t dirfd,uintn_t path,uintn_t statbuf,uintn_t flags,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX];
	file*base=NULL,*fo=NULL;
	file_flag openflag=FILE_PATH;
	struct stat st;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(flags&~AT_SYMLINK_NOFOLLOW)return -EINVAL;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_str_from_user(mm,name,path,sizeof(name))!=0)return -EFAULT;
	if(flags&AT_SYMLINK_NOFOLLOW)openflag|=FILE_NOFOLLOW;
	if((r=dirfd_base(dirfd,name,&base))!=0)return -r;
	r=file_open(base,&fo,name,openflag);
	file_unref(base);
	if(r!=0)return -r;
	r=file_stat(fo,&st);
	file_unref(fo);
	if(r!=0)return -r;
	return mm_copy_to_user(mm,statbuf,&st,sizeof(st))==0?0:-EFAULT;
}

static intn_t sys_ioctl(uintn_t fd,uintn_t action,uintn_t value,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	mm_struct*mm;
	void*bounce=NULL;
	size_t size;
	unsigned direction;
	union{
		struct termios termios;
		struct winsize winsize;
		pid_t pgrp;
	}arg;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	memzero(&arg,sizeof(arg));
	switch(action){
		case TCSETS:case TCSETSW:case TCSETSF:
			if(mm_copy_from_user(mm,&arg.termios,value,sizeof(arg.termios))!=0){
				file_unref(fo);
				return -EFAULT;
			}
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)&arg.termios);
			break;
		case TCGETS:
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)&arg.termios);
			if(r==0&&mm_copy_to_user(mm,value,&arg.termios,sizeof(arg.termios))!=0)r=EFAULT;
			break;
		case TIOCGWINSZ:
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)&arg.winsize);
			if(r==0&&mm_copy_to_user(mm,value,&arg.winsize,sizeof(arg.winsize))!=0)r=EFAULT;
			break;
		case TIOCSPGRP:
			if(mm_copy_from_user(mm,&arg.pgrp,value,sizeof(arg.pgrp))!=0){
				file_unref(fo);
				return -EFAULT;
			}
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)&arg.pgrp);
			break;
		case TIOCGPGRP:
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)&arg.pgrp);
			if(r==0&&mm_copy_to_user(mm,value,&arg.pgrp,sizeof(arg.pgrp))!=0)r=EFAULT;
			break;
		default:
			size=_IOC_SIZE(action),direction=_IOC_DIR(action);
			if(!size){r=file_ioctl(fo,action,value);break;}
			if(size>4096||!direction){r=EINVAL;break;}
			if(unlikely(!(bounce=zalloc(size)))){r=ENOMEM;break;}
			if((direction&_IOC_WRITE)&&
			   mm_copy_from_user(mm,bounce,value,size)!=0){r=EFAULT;break;}
			r=file_ioctl(fo,action,(uint64_t)(uintptr_t)bounce);
			if(r==0&&(direction&_IOC_READ)&&
			   mm_copy_to_user(mm,value,bounce,size)!=0)r=EFAULT;
			break;
	}
	free(bounce);
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_close(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	r=fd_close((int)fd);
	return r==0?0:-r;
}

// ---------------------------------------------------------------- read and write

/*
 * User memory is reached through the kernel's own mapping of the page rather
 * than by dereferencing the user pointer, so a bad address is EFAULT instead
 * of a fault inside the kernel. That means one bounce buffer per chunk; 512
 * bytes keeps the frame well inside the 4 KiB stack budget the build enforces.
 */
#define IO_CHUNK 512

static intn_t sys_read(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	int r=0;
	mm_struct*mm;
	file*fo;
	char chunk[IO_CHUNK];
	size_t got,want,done=0;
	(void)a3;(void)a4;(void)a5;
	if(len==0)return 0;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	while(done<len){
		want=MIN(len-done,sizeof(chunk));
		got=0;
		if((r=file_read(fo,chunk,want,&got))!=0)break;
		// a short read, including none at all, is end of file and not an error
		if(got==0)break;
		if(mm_copy_to_user(mm,buf+done,chunk,got)!=0){
			r=EFAULT;
			break;
		}
		done+=got;
		if(got<want)break;
	}
	file_unref(fo);
	// bytes that did reach the caller count, whatever went wrong after them
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

static intn_t sys_write(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	int r=0;
	mm_struct*mm;
	file*fo;
	char chunk[IO_CHUNK];
	size_t put,want,done=0;
	(void)a3;(void)a4;(void)a5;
	if(len==0)return 0;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	while(done<len){
		want=MIN(len-done,sizeof(chunk));
		put=0;
		if(mm_copy_from_user(mm,chunk,buf+done,want)!=0){
			r=EFAULT;
			break;
		}
		if((r=file_write(fo,chunk,want,&put))!=0)break;
		done+=put;
		// a driver that took less than it was offered will not take more
		if(put<want)break;
	}
	file_unref(fo);
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

/*
 * readv and writev, as a loop over the vector. Nothing here is atomic, which
 * a real implementation would have to be, but every caller in this tree uses
 * a single element vector anyway.
 */
struct user_iovec{
	uintn_t base;
	uintn_t len;
};

static intn_t sys_readv(uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	struct user_iovec iov;
	size_t i;
	intn_t r,done=0;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_mm()))return -EFAULT;
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov))!=0)
			return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((r=sys_read(fd,iov.base,iov.len,a3,a4,a5))<0)
			return done>0?done:r;
		done+=r;
		if((uintn_t)r<iov.len)break;
	}
	return done;
}

static intn_t sys_writev(uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	struct user_iovec iov;
	size_t i;
	intn_t r,done=0;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_mm()))return -EFAULT;
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov))!=0)
			return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((r=sys_write(fd,iov.base,iov.len,a3,a4,a5))<0)
			return done>0?done:r;
		done+=r;
		if((uintn_t)r<iov.len)break;
	}
	return done;
}

// ---------------------------------------------------------------- position

static intn_t sys_lseek(uintn_t fd,uintn_t off,uintn_t whence,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	off_t pos=0;
	(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_seek(fo,(off_t)off,(int)whence,&pos);
	file_unref(fo);
	return r==0?(intn_t)pos:-r;
}

static intn_t sys_ftruncate(uintn_t fd,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)len<0)return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!has_bit(fo->flags,FILE_WRITE)){
		file_unref(fo);
		return -EBADF;
	}
	r=file_truncate(fo,(size_t)len);
	file_unref(fo);
	return r==0?0:-r;
}

// ---------------------------------------------------------------- duplicate

static intn_t sys_dup(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	// the new descriptor shares the description, so it shares the position
	if((r=fd_install(fo,0,0))<0)file_unref(fo);
	return r;
}

static intn_t sys_dup3(uintn_t old,uintn_t new,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	(void)a3;(void)a4;(void)a5;
	// unlike dup2, dup3 refuses the no-op rather than silently succeeding
	if(old==new)return -EINVAL;
	if((intn_t)new<0||new>=FD_MAX)return -EBADF;
	if(!(fo=fd_get((int)old)))return -EBADF;
	if((r=fd_install_at((int)new,fo,has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0))<0)
		file_unref(fo);
	return r;
}

static intn_t sys_fcntl(uintn_t fd,uintn_t cmd,uintn_t arg,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	fd_entry*e;
	(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	switch(cmd){
		case F_DUPFD:
		case F_DUPFD_CLOEXEC:
			if((intn_t)arg<0||arg>=FD_MAX){
				file_unref(fo);
				return -EINVAL;
			}
			r=fd_install(fo,(int)arg,cmd==F_DUPFD_CLOEXEC?FD_CLOEXEC:0);
			if(r<0)file_unref(fo);
			return r;
		case F_GETFD:
			file_unref(fo);
			if(!(e=fd_get_entry((int)fd)))return -EBADF;
			return (intn_t)e->flags;
		case F_SETFD:
			file_unref(fo);
			if(!(e=fd_get_entry((int)fd)))return -EBADF;
			e->flags=(uint32_t)(arg&FD_CLOEXEC);
			return 0;
		case F_GETFL:
			r=(int)file_to_oflags(fo->flags);
			file_unref(fo);
			return r;
		case F_SETFL:
			/*
			 * Only the status flags can be changed after the fact.
			 * The access mode is fixed at open time, and letting
			 * fcntl widen it would be a way around the mode check.
			 */
			fo->flags&=~FILE_STATUS;
			fo->flags|=oflags_to_file(arg)&FILE_STATUS;
			file_unref(fo);
			return 0;
		default:
			file_unref(fo);
			return -EINVAL;
	}
}

// ---------------------------------------------------------------- directories

/*
 * The Linux getdents64 record. The name follows d_type and is NUL
 * terminated, and d_reclen covers the whole thing including padding to an
 * eight byte boundary.
 */
struct linux_dirent64{
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

#define DT_UNKNOWN 0
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10

static uint8_t file_dtype(file_type type){
	switch(type){
		case FILE_CHAR:return DT_CHR;
		case FILE_FOLDER:return DT_DIR;
		case FILE_BLOCK:return DT_BLK;
		case FILE_SYMLINK:return DT_LNK;
		case FILE_NORMAL:return DT_REG;
		default:return DT_UNKNOWN;
	}
}

static intn_t sys_getdents64(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	file*fo,*child=NULL;
	fd_entry*e;
	size_t done=0,reclen;
	char name[FILE_NAME_MAX];
	char rec[sizeof(struct linux_dirent64)+FILE_NAME_MAX+8];
	struct linux_dirent64*d=(struct linux_dirent64*)rec;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(fo->type!=FILE_FOLDER){
		file_unref(fo);
		return -ENOTDIR;
	}
	/*
	 * The cursor lives in the descriptor rather than the description. "/"
	 * and any path ending in "." or ".." resolve to an object other
	 * processes are also holding, so a cursor kept there would be shared
	 * between unrelated readers.
	 */
	if(!(e=fd_get_entry((int)fd))){
		file_unref(fo);
		return -EBADF;
	}
	for(;;){
		size_t nlen;
		if(file_readdir(fo,e->dir_pos,name,sizeof(name))!=0)break;
		nlen=strlen(name);
		reclen=round_up(sizeof(struct linux_dirent64)+nlen+1,8);
		if(done+reclen>len){
			// nothing fitted at all, so the buffer is simply too small
			if(done==0){
				file_unref(fo);
				return -EINVAL;
			}
			break;
		}
		memzero(rec,reclen);
		d->d_ino=e->dir_pos+1;
		d->d_off=(int64_t)(e->dir_pos+1);
		d->d_reclen=(uint16_t)reclen;
		d->d_type=DT_UNKNOWN;
		// the only way to learn the type is to open it, so do that
		if(file_open(fo,&child,name,FILE_PATH|FILE_NOFOLLOW)==0){
			d->d_type=file_dtype(child->type);
			file_unref(child),child=NULL;
		}
		memcpy(d->d_name,name,nlen);
		if(mm_copy_to_user(mm,buf+done,rec,reclen)!=0){
			file_unref(fo);
			return done>0?(intn_t)done:-EFAULT;
		}
		done+=reclen;
		e->dir_pos++;
	}
	file_unref(fo);
	return (intn_t)done;
}

// ---------------------------------------------------------------- pipes

static intn_t sys_pipe2(uintn_t fds,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r,out[2];
	mm_struct*mm;
	file*rd=NULL,*wr=NULL;
	uint32_t fdflags=has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if((r=pipe_create(&rd,&wr,has_bit(flags,O_NONBLOCK)?FILE_NONBLOCK:0))!=0)
		return -r;
	if((out[0]=fd_install(rd,0,fdflags))<0){
		file_unref(rd);
		file_unref(wr);
		return out[0];
	}
	if((out[1]=fd_install(wr,0,fdflags))<0){
		fd_close(out[0]);
		file_unref(wr);
		return out[1];
	}
	/*
	 * Handing the numbers back can fail on a bad pointer, and by then the
	 * descriptors exist. Close them rather than leaking two into a process
	 * that never learned their numbers.
	 */
	if(mm_copy_to_user(mm,fds,out,sizeof(out))!=0){
		fd_close(out[0]);
		fd_close(out[1]);
		return -EFAULT;
	}
	return 0;
}

// ---------------------------------------------------------------- table

REGISTER_SYSCALL(openat,SYS_openat,"openat",sys_openat);
REGISTER_SYSCALL(getcwd,SYS_getcwd,"getcwd",sys_getcwd);
REGISTER_SYSCALL(chdir,SYS_chdir,"chdir",sys_chdir);
REGISTER_SYSCALL(mkdirat,SYS_mkdirat,"mkdirat",sys_mkdirat);
REGISTER_SYSCALL(unlinkat,SYS_unlinkat,"unlinkat",sys_unlinkat);
REGISTER_SYSCALL(renameat,SYS_renameat,"renameat",sys_renameat);
REGISTER_SYSCALL(mknodat,SYS_mknodat,"mknodat",sys_mknodat);
REGISTER_SYSCALL(symlinkat,SYS_symlinkat,"symlinkat",sys_symlinkat);
REGISTER_SYSCALL(close,SYS_close,"close",sys_close);
REGISTER_SYSCALL(read,SYS_read,"read",sys_read);
REGISTER_SYSCALL(write,SYS_write,"write",sys_write);
REGISTER_SYSCALL(readv,SYS_readv,"readv",sys_readv);
REGISTER_SYSCALL(writev,SYS_writev,"writev",sys_writev);
REGISTER_SYSCALL(lseek,SYS_lseek,"lseek",sys_lseek);
REGISTER_SYSCALL(ftruncate,SYS_ftruncate,"ftruncate",sys_ftruncate);
REGISTER_SYSCALL(dup,SYS_dup,"dup",sys_dup);
REGISTER_SYSCALL(dup3,SYS_dup3,"dup3",sys_dup3);
REGISTER_SYSCALL(fcntl,SYS_fcntl,"fcntl",sys_fcntl);
REGISTER_SYSCALL(ioctl,SYS_ioctl,"ioctl",sys_ioctl);
REGISTER_SYSCALL(getdents64,SYS_getdents64,"getdents64",sys_getdents64);
REGISTER_SYSCALL(readlinkat,SYS_readlinkat,"readlinkat",sys_readlinkat);
REGISTER_SYSCALL(newfstatat,SYS_newfstatat,"newfstatat",sys_newfstatat);
REGISTER_SYSCALL(fstat,SYS_fstat,"fstat",sys_fstat);
REGISTER_SYSCALL(pipe2,SYS_pipe2,"pipe2",sys_pipe2);
