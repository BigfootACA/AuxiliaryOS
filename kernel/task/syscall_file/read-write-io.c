/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<reference/esr.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include"syscall-file-private.h"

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
	if(!(mm=syscall_file_mm()))return -EFAULT;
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
		/* A short read, including none at all, is end of file. */
		if(got==0)break;
		if(mm_copy_to_user(mm,buf+done,chunk,got)!=0){
			r=EFAULT;
			break;
		}
		done+=got;
		if(got<want)break;
	}
	file_unref(fo);
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

intn_t syscall_file_write(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	int r=0;
	mm_struct*mm;
	file*fo;
	char chunk[IO_CHUNK];
	size_t put,want,done=0;
	(void)a3;(void)a4;(void)a5;
	if(len==0)return 0;
	if(!(mm=syscall_file_mm()))return -EFAULT;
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
		if(put<want)break;
	}
	file_unref(fo);
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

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
	if(!(mm=syscall_file_mm()))return -EFAULT;
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov))!=0)return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((r=sys_read(fd,iov.base,iov.len,a3,a4,a5))<0)return done>0?done:r;
		done+=r;
		if((uintn_t)r<iov.len)break;
	}
	return done;
}

REGISTER_SYSCALL(read,SYS_read,"read",sys_read);
REGISTER_SYSCALL(write,SYS_write,"write",syscall_file_write);
REGISTER_SYSCALL(readv,SYS_readv,"readv",sys_readv);
