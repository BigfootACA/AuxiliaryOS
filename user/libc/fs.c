/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<stdint.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<syscall.h>
#include<sys/stat.h>

#define SYS_mknodat 33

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
