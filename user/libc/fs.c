/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<stdint.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<syscall.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/statvfs.h>

#if defined(__arm__)
#define SYS_mknodat 324
#define SYS_umount2 52
#define SYS_mount   21
#define SYS_pivot_root 218
#define SYS_statfs  266
#define SYS_fstatfs 267
#define SYS_sync    36
#elif defined(__x86_64__)
#define SYS_mknodat 259
#define SYS_umount2 166
#define SYS_mount   165
#define SYS_pivot_root 155
#define SYS_statfs  137
#define SYS_fstatfs 138
#define SYS_sync    162
#else
#define SYS_mknodat 33
#define SYS_umount2 39
#define SYS_mount   40
#define SYS_pivot_root 41
#define SYS_statfs  43
#define SYS_fstatfs 44
#define SYS_sync    81
#endif
#define SYS_statmount 457
#define SYS_listmount 458

static int syscall_result(intn_t result){
	if(result<0){
		errno=(int)-result;
		return -1;
	}
	errno=0;
	return (int)result;
}

int mknodat(int dirfd,const char*path,mode_t mode,dev_t dev){
	return syscall_result(syscall(
		SYS_mknodat,
		(uintn_t)(intn_t)dirfd,
		(uintn_t)path,
		(uintn_t)mode,
		(uintn_t)dev
	));
}

int mknod(const char*path,mode_t mode,dev_t dev){
	return mknodat(AT_FDCWD,path,mode,dev);
}

int mount(
	const char*source,const char*target,const char*filesystemtype,
	unsigned long mountflags,const void*data
){
	return syscall_result(syscall(
		SYS_mount,(uintn_t)source,(uintn_t)target,(uintn_t)filesystemtype,
		(uintn_t)mountflags,(uintn_t)data
	));
}

int umount2(const char*target,int flags){
	return syscall_result(syscall(
		SYS_umount2,(uintn_t)target,(uintn_t)(intn_t)flags
	));
}

int umount(const char*target){
	return umount2(target,0);
}

int pivot_root(const char*new_root,const char*put_old){
	return syscall_result(syscall(
		SYS_pivot_root,(uintn_t)new_root,(uintn_t)put_old
	));
}

void sync(void){
	(void)syscall(SYS_sync);
}

int statfs(const char*path,struct statfs*buf){
	#if WORD_SIZE==4
	return syscall_result(syscall(
		SYS_statfs,(uintn_t)path,(uintn_t)sizeof(*buf),(uintn_t)buf
	));
	#else
	return syscall_result(syscall(SYS_statfs,(uintn_t)path,(uintn_t)buf));
	#endif
}

int fstatfs(int fd,struct statfs*buf){
	#if WORD_SIZE==4
	return syscall_result(syscall(
		SYS_fstatfs,(uintn_t)(intn_t)fd,(uintn_t)sizeof(*buf),(uintn_t)buf
	));
	#else
	return syscall_result(syscall(
		SYS_fstatfs,(uintn_t)(intn_t)fd,(uintn_t)buf
	));
	#endif
}

static void statvfs_copy(const struct statfs*in,struct statvfs*out){
	*out=(struct statvfs){.f_bsize=in->f_bsize,.f_frsize=in->f_frsize,.f_blocks=in->f_blocks,
		.f_bfree=in->f_bfree,.f_bavail=in->f_bavail,.f_files=in->f_files,.f_ffree=in->f_ffree,
		.f_favail=in->f_ffree,.f_flag=in->f_flags,.f_namemax=in->f_namelen};
}

int statvfs(const char*path,struct statvfs*out){
	struct statfs st;
	if(!out){errno=EFAULT;return -1;}
	if(statfs(path,&st)<0)return -1;
	statvfs_copy(&st,out);return 0;
}

int fstatvfs(int fd,struct statvfs*out){
	struct statfs st;
	if(!out){errno=EFAULT;return -1;}
	if(fstatfs(fd,&st)<0)return -1;
	statvfs_copy(&st,out);return 0;
}

int statmount(
	const struct mnt_id_req*req,struct statmount*buf,
	size_t bufsize,unsigned int flags
){
	return syscall_result(syscall(
		SYS_statmount,(uintn_t)req,(uintn_t)buf,
		(uintn_t)bufsize,(uintn_t)flags
	));
}

ssize_t listmount(
	const struct mnt_id_req*req,uint64_t*mnt_ids,
	size_t nr_mnt_ids,unsigned int flags
){
	intn_t result=syscall(
		SYS_listmount,(uintn_t)req,(uintn_t)mnt_ids,
		(uintn_t)nr_mnt_ids,(uintn_t)flags
	);
	if(result<0){errno=(int)-result;return -1;}
	errno=0;
	return (ssize_t)result;
}

int truncate(const char*path,off_t len){
	int fd=open(path,O_WRONLY);
	int result;
	int saved;
	if(fd<0)return -1;
	result=ftruncate(fd,len);
	saved=errno;
	if(close(fd)<0&&result==0)return -1;
	errno=saved;
	return result;
}
