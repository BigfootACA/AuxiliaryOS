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
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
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
#include<kernel/block.h>
#include<kernel/pipe.h>

// the address space of the calling task, NULL when it has none
static mm_struct*syscall_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

/* Validate the whole writable userspace interval, including an unused tail. */
static bool user_write_range(mm_struct*mm,uintn_t start,size_t len){
	vm_area*area;
	uintn_t end,cur;
	if(!len)return true;
	if(unlikely(!mm||start<VIRT_USER_START||len>UINTN_MAX-start))return false;
	end=start+len;
	if(unlikely(end>VIRT_USER_END))return false;
	for(cur=start;cur<end;cur=MIN(end,area->end)){
		if(unlikely(!(area=mm_find_area(mm,cur))||
		   !has_bit(area->prot,VM_WRITE)||area->end<=cur))return false;
	}
	return true;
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

#define MOUNT_KNOWN_FLAGS ( \
	MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC|MS_SYNCHRONOUS|MS_REMOUNT| \
	MS_MANDLOCK|MS_DIRSYNC|MS_NOSYMFOLLOW|MS_NOATIME|MS_NODIRATIME| \
	MS_BIND|MS_MOVE|MS_REC|MS_SILENT|MS_POSIXACL|MS_UNBINDABLE| \
	MS_PRIVATE|MS_SLAVE|MS_SHARED|MS_RELATIME|MS_KERNMOUNT| \
	MS_I_VERSION|MS_STRICTATIME|MS_LAZYTIME|MS_SUBMOUNT| \
	MS_NOREMOTELOCK|MS_NOSEC|MS_BORN|MS_ACTIVE|MS_NOUSER \
)

#define MOUNT_UNSUPPORTED_FLAGS ( \
	MS_REMOUNT|MS_BIND|MS_MOVE|MS_REC|MS_UNBINDABLE|MS_PRIVATE|MS_SLAVE| \
	MS_SHARED|MS_KERNMOUNT|MS_SUBMOUNT|MS_NOREMOTELOCK|MS_NOSEC| \
	MS_BORN|MS_ACTIVE|MS_NOUSER|MS_MANDLOCK|MS_POSIXACL|MS_I_VERSION| \
	MS_SYNCHRONOUS|MS_DIRSYNC|MS_RELATIME|MS_STRICTATIME|MS_LAZYTIME \
)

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
	bool block_backed;
	mm_struct*mm=syscall_mm();
	(void)a5;
	if(!mm)return -EFAULT;
	if(unlikely((r=mount_flags_validate(&flags))!=0))return -r;
	if(!target||!type)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,target_name,target,sizeof(target_name)))!=0)
		return -r;
	if((r=mm_copy_str_from_user(mm,type_name,type,sizeof(type_name)))!=0)
		return -r;
	memzero(source_name,sizeof(source_name));
	if(source&&(r=mm_copy_str_from_user(
		mm,source_name,source,sizeof(source_name)
	))!=0)return -r;
	memzero(options,sizeof(options));
	if(data&&(r=mm_copy_str_from_user(mm,options,data,sizeof(options)))!=0)
		return -r;
	/* No current driver parses filesystem-specific mount data. */
	if(options[0])return -EOPNOTSUPP;
	block_backed=!strcmp(type_name,"fat")||!strcmp(type_name,"vfat")||
		!strcmp(type_name,"msdos")||!strcmp(type_name,"ext2")||
		!strcmp(type_name,"ext3")||!strcmp(type_name,"ext4");
	if(!strcmp(type_name,"vfat")||!strcmp(type_name,"msdos"))
		strlcpy(type_name,"fat",sizeof(type_name));
	if(strcmp(type_name,"tmpfs")&&!block_backed)
		return fs_driver_lookup(type_name)?-EOPNOTSUPP:-ENODEV;
	if((r=dirfd_base(AT_FDCWD,target_name,&base))!=0)return -r;
	r=file_open(base,&at,target_name,FILE_PATH|FILE_DIR);
	file_unref(base),base=NULL;
	if(r!=0)return -r;
	if(block_backed){
		if(!source||!source_name[0]){r=ENODEV;goto done;}
		if((r=dirfd_base(AT_FDCWD,source_name,&base))!=0)goto done;
		r=file_open(base,&device,source_name,FILE_READ);
		file_unref(base),base=NULL;
		if(r!=0)goto done;
		if(device->type!=FILE_BLOCK||!(disk=device->private)){
			r=ENOTBLK;
			goto done;
		}
		r=filesystem_mount_ex(
			at,type_name,source_name,disk,flags,options[0]?options:NULL,NULL
		);
	}else r=filesystem_mount_ex(
		at,"tmpfs",source_name[0]?source_name:"tmpfs",NULL,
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
	mm_struct*mm=syscall_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(flags&~(MNT_FORCE|MNT_DETACH|MNT_EXPIRE|UMOUNT_NOFOLLOW))return -EINVAL;
	if(flags)return -EOPNOTSUPP;
	if(!mm||!target)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,target,sizeof(name)))!=0)return -r;
	if((r=dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=file_open(base,&at,name,FILE_PATH|FILE_DIR);
	file_unref(base);
	if(r!=0)return -r;
	r=filesystem_umount(at);
	file_unref(at);
	return r==0?0:-r;
}

static intn_t sys_mkdirat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	char name[FILE_PATH_MAX],*leaf;
	file*parent=NULL;
	mm_struct*mm=syscall_mm();
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,path,sizeof(name)))!=0)return -r;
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
	st->st_dev=fo->fs?fo->fs->dev:0;
	st->st_ino=fo->ino;
	st->st_mode=(uint32_t)file_get_mode(fo);
	st->st_nlink=1;
	st->st_rdev=fo->rdev;
	st->st_size=(int64_t)size;
	st->st_blksize=PAGE_SIZE;
	st->st_blocks=(int64_t)((size+511)/512);
	return 0;
}

static intn_t statfs_copy(file*fo,uintn_t user){
	int r;
	struct statfs st;
	mm_struct*mm=syscall_mm();
	if(!mm||!user)return -EFAULT;
	if((r=file_statfs(fo,&st))!=0)return -r;
	return mm_copy_to_user(mm,user,&st,sizeof(st))==0?0:-EFAULT;
}

static intn_t sys_statfs(
	uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	int r;
	uintn_t statbuf;
	char name[FILE_PATH_MAX];
	file*base=NULL,*fo=NULL;
	mm_struct*mm=syscall_mm();
	(void)a3;(void)a4;(void)a5;
	#if WORD_SIZE==4
	/* Linux ARM's statfs64 wrapper accepts its historical 88-byte size too. */
	if(a1!=sizeof(struct statfs)&&a1!=sizeof(struct statfs)+4)return -EINVAL;
	statbuf=a2;
	#else
	statbuf=a1;
	(void)a2;
	#endif
	if(!mm||!path)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,path,sizeof(name)))!=0)return -r;
	if((r=dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=file_open(base,&fo,name,FILE_PATH);
	file_unref(base);
	if(r!=0)return -r;
	r=(int)statfs_copy(fo,statbuf);
	file_unref(fo);
	return r;
}

static intn_t sys_fstatfs(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	intn_t r;
	uintn_t statbuf;
	file*fo;
	(void)a3;(void)a4;(void)a5;
	#if WORD_SIZE==4
	if(a1!=sizeof(struct statfs)&&a1!=sizeof(struct statfs)+4)return -EINVAL;
	statbuf=a2;
	#else
	statbuf=a1;
	(void)a2;
	#endif
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=statfs_copy(fo,statbuf);
	file_unref(fo);
	return r;
}

#define MNT_UNIQUE_ID_OFFSET (ULL(1)<<31)
#define STATMOUNT_SUPPORTED_LOCAL ( \
	STATMOUNT_SB_BASIC|STATMOUNT_MNT_BASIC|STATMOUNT_MNT_ROOT| \
	STATMOUNT_MNT_POINT|STATMOUNT_FS_TYPE|STATMOUNT_MNT_OPTS| \
	STATMOUNT_SB_SOURCE| \
	STATMOUNT_SUPPORTED_MASK \
)
#define STATMOUNT_STRING_REQ_LOCAL ( \
	STATMOUNT_MNT_ROOT|STATMOUNT_MNT_POINT|STATMOUNT_FS_TYPE| \
	STATMOUNT_MNT_OPTS|STATMOUNT_FS_SUBTYPE|STATMOUNT_SB_SOURCE| \
	STATMOUNT_OPT_ARRAY|STATMOUNT_OPT_SEC_ARRAY|STATMOUNT_MNT_UIDMAP| \
	STATMOUNT_MNT_GIDMAP \
)

static int mount_req_copy(
	mm_struct*mm,uintn_t user,struct mnt_id_req*out
){
	uint32_t usize;
	size_t off,take,i;
	uint8_t extra[64];
	if(unlikely(!mm||!user||!out))RET(EFAULT);
	if(mm_copy_from_user(mm,&usize,user,sizeof(usize))!=0)RET(EFAULT);
	if(usize>MNT_ID_REQ_SIZE_VER1&&usize>PAGE_SIZE)RET(E2BIG);
	if(usize<MNT_ID_REQ_SIZE_VER0)RET(EINVAL);
	memzero(out,sizeof(*out));
	if(mm_copy_from_user(
		mm,out,user,MIN((size_t)usize,sizeof(*out))
	)!=0)RET(EFAULT);
	for(off=sizeof(*out);off<usize;off+=take){
		take=MIN((size_t)usize-off,sizeof(extra));
		if(mm_copy_from_user(mm,extra,user+off,take)!=0)RET(EFAULT);
		for(i=0;i<take;i++)if(extra[i])RET(E2BIG);
	}
	return 0;
}

static int mount_records_get(
	filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*records=NULL;
	size_t initial,written,total;
	int r;
	unsigned attempt;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		if(unlikely((r=filesystem_mount_snapshot(
			NULL,0,&written,&initial
		))!=0))RET(r);
		if(initial>SIZE_MAX/sizeof(*records))RET(EOVERFLOW);
		if(initial&&unlikely(!(records=zalloc(initial*sizeof(*records)))))
			RET(ENOMEM);
		r=filesystem_mount_snapshot(records,initial,&written,&total);
		if(unlikely(r!=0)){if(records)free(records);RET(r);}
		if(total<=initial){*out=records,*count=written;return 0;}
		if(records)free(records),records=NULL;
	}
	RET(EAGAIN);
}

static intn_t sys_sync(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	(void)filesystem_sync_all();
	/* Linux sync(2) does not report writeback errors to its caller. */
	return 0;
}

static intn_t sys_fsync(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_sync(fo);
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_fdatasync(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	/* The filesystem layer has no separate data-only writeback operation. */
	return sys_fsync(fd,a1,a2,a3,a4,a5);
}

static bool mount_record_contains(
	const filesystem_mount_record*parent,
	const filesystem_mount_record*child
){
	size_t len;
	if(unlikely(!parent||!child))return false;
	len=strlen(parent->target);
	if(!len||strncmp(parent->target,child->target,len))return false;
	if(len==1&&parent->target[0]=='/')return child->target[0]=='/';
	return child->target[len]==0||child->target[len]=='/';
}

static uint64_t mount_attr_from_flags(uint64_t flags){
	uint64_t attr=0;
	if(flags&MS_RDONLY)attr|=MOUNT_ATTR_RDONLY;
	if(flags&MS_NOSUID)attr|=MOUNT_ATTR_NOSUID;
	if(flags&MS_NODEV)attr|=MOUNT_ATTR_NODEV;
	if(flags&MS_NOEXEC)attr|=MOUNT_ATTR_NOEXEC;
	if(flags&MS_NOATIME)attr|=MOUNT_ATTR_NOATIME;
	else if(flags&MS_STRICTATIME)attr|=MOUNT_ATTR_STRICTATIME;
	if(flags&MS_NODIRATIME)attr|=MOUNT_ATTR_NODIRATIME;
	if(flags&MS_NOSYMFOLLOW)attr|=MOUNT_ATTR_NOSYMFOLLOW;
	return attr;
}

static int statmount_string_add(
	struct statmount*st,char*strings,size_t*used,size_t bufsize,
	uint64_t mask,const char*value,uint32_t*offset
){
	size_t len;
	if(unlikely(!st||!strings||!used||!value||!offset))RET(EINVAL);
	if(!*used)strings[(*used)++]=0;
	len=strlen(value)+1;
	if(sizeof(*st)+*used+len>bufsize)RET(EOVERFLOW);
	*offset=(uint32_t)*used;
	memcpy(strings+*used,value,len);
	*used+=len;
	st->mask|=mask;
	return 0;
}

static intn_t sys_statmount(
	uintn_t request,uintn_t buffer,uintn_t bufsize,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	struct mnt_id_req req;
	struct statmount st;
	filesystem_mount_record*records=NULL,*record=NULL;
	char*strings=NULL;
	size_t count=0,i,used=0,copy;
	uint64_t wanted;
	int r=0;
	mm_struct*mm=syscall_mm();
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~STATMOUNT_BY_FD)return -EINVAL;
	if(unlikely((r=mount_req_copy(mm,request,&req))!=0))return -r;
	if(flags&STATMOUNT_BY_FD){
		if(req.mnt_id||req.mnt_ns_id)return -EINVAL;
		return -EOPNOTSUPP;
	}
	if(req.mnt_ns_fd&&req.mnt_ns_id)return -EINVAL;
	if(req.mnt_id<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(req.mnt_ns_fd||req.mnt_ns_id)return -EOPNOTSUPP;
	if(bufsize&&!user_write_range(mm,buffer,(size_t)bufsize))return -EFAULT;
	if(unlikely((r=mount_records_get(&records,&count))!=0))return -r;
	for(i=0;i<count;i++)if(records[i].mount_id==req.mnt_id){
		record=&records[i];
		break;
	}
	if(!record){r=ENOENT;goto done;}
	memzero(&st,sizeof(st));
	wanted=req.param;
	if(wanted&STATMOUNT_STRING_REQ_LOCAL){
		if(bufsize<=sizeof(st)){r=EOVERFLOW;goto done;}
		if(unlikely(!(strings=zalloc(1+3*FILE_PATH_MAX+2*FILE_NAME_MAX)))){
			r=ENOMEM;goto done;
		}
		/* Offset zero always names an empty string, even if no field is emitted. */
		strings[0]=0,used=1;
	}
	if(wanted&STATMOUNT_SB_BASIC){
		st.mask|=STATMOUNT_SB_BASIC;
		st.sb_dev_major=major(record->dev);
		st.sb_dev_minor=minor(record->dev);
		st.sb_magic=record->magic;
		st.sb_flags=(uint32_t)(record->flags&(
			MS_RDONLY|MS_SYNCHRONOUS|MS_DIRSYNC|MS_LAZYTIME
		));
	}
	if(wanted&STATMOUNT_MNT_BASIC){
		st.mask|=STATMOUNT_MNT_BASIC;
		st.mnt_id=record->mount_id;
		st.mnt_parent_id=record->parent_id;
		st.mnt_id_old=(uint32_t)(record->mount_id-MNT_UNIQUE_ID_OFFSET);
		st.mnt_parent_id_old=(uint32_t)(record->parent_id-MNT_UNIQUE_ID_OFFSET);
		st.mnt_attr=mount_attr_from_flags(record->flags);
		st.mnt_propagation=MS_PRIVATE;
	}
	if(wanted&STATMOUNT_SUPPORTED_MASK){
		st.mask|=STATMOUNT_SUPPORTED_MASK;
		st.supported_mask=STATMOUNT_SUPPORTED_LOCAL;
	}
	if(wanted&(
		STATMOUNT_FS_TYPE|STATMOUNT_MNT_ROOT|
		STATMOUNT_MNT_POINT|STATMOUNT_MNT_OPTS|STATMOUNT_SB_SOURCE
	)){
		if((wanted&STATMOUNT_FS_TYPE)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_FS_TYPE,
			record->type,&st.fs_type
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_ROOT)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_MNT_ROOT,
			"/",&st.mnt_root
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_POINT)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_MNT_POINT,
			record->target,&st.mnt_point
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_OPTS)&&record->options[0]&&
		   unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_MNT_OPTS,
			record->options,&st.mnt_opts
		))!=0))goto done;
		if((wanted&STATMOUNT_SB_SOURCE)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_SB_SOURCE,
			record->source,&st.sb_source
		))!=0))goto done;
	}
	copy=MIN((size_t)bufsize,sizeof(st));
	if(copy>UINT32_MAX-used){r=EOVERFLOW;goto done;}
	st.size=(uint32_t)(copy+used);
	if(used&&mm_copy_to_user(mm,buffer+sizeof(st),strings,used)!=0){
		r=EFAULT;goto done;
	}
	if(copy&&mm_copy_to_user(mm,buffer,&st,copy)!=0)r=EFAULT;
done:
	if(strings)free(strings);
	if(records)free(records);
	return r==0?0:-r;
}

static intn_t sys_listmount(
	uintn_t request,uintn_t buffer,uintn_t nr_ids,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	struct mnt_id_req req;
	filesystem_mount_record*records=NULL,*parent=NULL;
	uint64_t*ids=NULL;
	size_t count=0,cap,used=0,i;
	bool reverse=has_bit(flags,LISTMOUNT_REVERSE);
	int r;
	mm_struct*mm=syscall_mm();
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~LISTMOUNT_REVERSE)return -EINVAL;
	if(nr_ids>1000000)return -EOVERFLOW;
	if(nr_ids>SIZE_MAX/sizeof(*ids))return -EOVERFLOW;
	if(nr_ids&&!user_write_range(
		mm,buffer,(size_t)nr_ids*sizeof(*ids)
	))return -EFAULT;
	if(unlikely((r=mount_req_copy(mm,request,&req))!=0))return -r;
	if(req.mnt_ns_fd&&req.mnt_ns_id)return -EINVAL;
	if(req.mnt_id!=LSMT_ROOT&&req.mnt_id<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(req.mnt_ns_fd||req.mnt_ns_id)return -EOPNOTSUPP;
	if(req.param&&req.param<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(unlikely((r=mount_records_get(&records,&count))!=0))return -r;
	if(req.mnt_id!=LSMT_ROOT){
		for(i=0;i<count;i++)if(records[i].mount_id==req.mnt_id){
			parent=&records[i];
			break;
		}
		if(!parent){r=ENOENT;goto done;}
	}
	cap=MIN((size_t)nr_ids,count);
	if(cap&&unlikely(!(ids=malloc(cap*sizeof(*ids))))){r=ENOMEM;goto done;}
	if(reverse){
		for(i=count;i-->0&&used<cap;){
			filesystem_mount_record*entry=&records[i];
			if(req.param&&entry->mount_id>=req.param)continue;
			if(parent&&(entry==parent||!mount_record_contains(parent,entry)))continue;
			ids[used++]=entry->mount_id;
		}
	}else for(i=0;i<count&&used<cap;i++){
		filesystem_mount_record*entry=&records[i];
		if(req.param&&entry->mount_id<=req.param)continue;
		if(parent&&(entry==parent||!mount_record_contains(parent,entry)))continue;
		ids[used++]=entry->mount_id;
	}
	if(used&&mm_copy_to_user(mm,buffer,ids,used*sizeof(*ids))!=0){r=EFAULT;goto done;}
	r=0;
done:
	if(ids)free(ids);
	if(records)free(records);
	return r==0?(intn_t)used:-r;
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
	intn_t result=0;
	file*fo;
	mm_struct*mm;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_ioctl(fo,action,value,mm,&result);
	file_unref(fo);
	return r==0?result:-r;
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
	if(fo->ops&&fo->ops->read_user){
		got=0;
		r=file_read_user(fo,mm,buf,(size_t)len,&got);
		file_unref(fo);
		if(unlikely(got>(size_t)len))return -EIO;
		return r==0?(intn_t)got:-r;
	}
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
	if(fo->ops&&fo->ops->write_user){
		put=0;
		r=file_write_user(fo,mm,buf,(size_t)len,&put);
		file_unref(fo);
		if(unlikely(put>(size_t)len))return -EIO;
		return r==0?(intn_t)put:-r;
	}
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
			d->d_ino=child->ino;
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
REGISTER_SYSCALL(umount2,SYS_umount2,"umount2",sys_umount2);
REGISTER_SYSCALL(mount,SYS_mount,"mount",sys_mount);
REGISTER_SYSCALL(statfs,SYS_statfs,"statfs",sys_statfs);
REGISTER_SYSCALL(fstatfs,SYS_fstatfs,"fstatfs",sys_fstatfs);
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
REGISTER_SYSCALL(sync,SYS_sync,"sync",sys_sync);
REGISTER_SYSCALL(fsync,SYS_fsync,"fsync",sys_fsync);
REGISTER_SYSCALL(fdatasync,SYS_fdatasync,"fdatasync",sys_fdatasync);
REGISTER_SYSCALL(pipe2,SYS_pipe2,"pipe2",sys_pipe2);
REGISTER_SYSCALL(statmount,SYS_statmount,"statmount",sys_statmount);
REGISTER_SYSCALL(listmount,SYS_listmount,"listmount",sys_listmount);
