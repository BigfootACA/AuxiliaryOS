/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * POSIX file descriptor calls
 *
 * The kernel returns a negative errno; POSIX wants -1 and errno set. That
 * translation is the only thing these wrappers do, so a program written
 * against the C library sees the interface it expects while the syscall
 * layer stays the Linux one.
 *
 */

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<stdarg.h>
#include<syscall.h>

#define SYS_dup        23
#define SYS_dup3       24
#define SYS_fcntl      25
#define SYS_ftruncate  46
#define SYS_openat     56
#define SYS_close      57
#define SYS_pipe2      59
#define SYS_getdents64 61
#define SYS_lseek      62
#define SYS_read       63
#define SYS_write      64

// -errno into errno, and anything else straight through
static intn_t sysret(intn_t r){
	if(r<0){
		errno=(int)-r;
		return -1;
	}
	errno=0;
	return r;
}

int openat(int dirfd,const char*path,int flags,...){
	va_list va;
	unsigned mode=0;
	/*
	 * The mode argument only exists when the file may be created, and
	 * reading it otherwise would pull a value out of nowhere.
	 */
	if(flags&O_CREAT){
		va_start(va,flags);
		mode=va_arg(va,unsigned);
		va_end(va);
	}
	return (int)sysret(syscall(
		SYS_openat,(uintn_t)(intn_t)dirfd,
		(uintn_t)path,(uintn_t)flags,(uintn_t)mode
	));
}

int open(const char*path,int flags,...){
	va_list va;
	unsigned mode=0;
	if(flags&O_CREAT){
		va_start(va,flags);
		mode=va_arg(va,unsigned);
		va_end(va);
	}
	return openat(AT_FDCWD,path,flags,mode);
}

int close(int fd){
	return (int)sysret(syscall(SYS_close,(uintn_t)(intn_t)fd));
}

ssize_t read(int fd,void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_read,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}

ssize_t write(int fd,const void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_write,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}

off_t lseek(int fd,off_t off,int whence){
	return (off_t)sysret(syscall(
		SYS_lseek,(uintn_t)(intn_t)fd,(uintn_t)off,(uintn_t)(intn_t)whence
	));
}

int ftruncate(int fd,off_t len){
	return (int)sysret(syscall(
		SYS_ftruncate,(uintn_t)(intn_t)fd,(uintn_t)len
	));
}

int dup(int fd){
	return (int)sysret(syscall(SYS_dup,(uintn_t)(intn_t)fd));
}

int dup3(int old,int new,int flags){
	return (int)sysret(syscall(
		SYS_dup3,(uintn_t)(intn_t)old,
		(uintn_t)(intn_t)new,(uintn_t)flags
	));
}

int dup2(int old,int new){
	/*
	 * aarch64 has no dup2 syscall, only dup3, and the two differ on one
	 * point: dup2 of a descriptor onto itself is a successful no-op while
	 * dup3 rejects it. Every libc handles that here rather than in the
	 * kernel, so this one does too.
	 */
	if(old==new){
		// still has to fail if the descriptor is not open
		if(fcntl(old,F_GETFD)<0)return -1;
		return new;
	}
	return dup3(old,new,0);
}

int fcntl(int fd,int cmd,...){
	va_list va;
	uintn_t arg;
	va_start(va,cmd);
	arg=va_arg(va,uintn_t);
	va_end(va);
	return (int)sysret(syscall(
		SYS_fcntl,(uintn_t)(intn_t)fd,(uintn_t)cmd,arg
	));
}

int pipe2(int fds[2],int flags){
	return (int)sysret(syscall(SYS_pipe2,(uintn_t)fds,(uintn_t)flags));
}

int pipe(int fds[2]){
	return pipe2(fds,0);
}

ssize_t getdents64(int fd,void*buf,size_t len){
	return (ssize_t)sysret(syscall(
		SYS_getdents64,(uintn_t)(intn_t)fd,(uintn_t)buf,(uintn_t)len
	));
}
