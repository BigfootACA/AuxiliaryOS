/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include"syscall-file-private.h"

static intn_t sys_writev(uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	kernel_iovec stack[8],*iovecs=NULL,iov;
	size_t i,total=0;
	intn_t result,done=0;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	file*fo=fd_get((int)fd);
	if(!fo)return -EBADF;
	if(!has_bit(fo->flags,FILE_WRITE)){
		file_unref(fo);
		return -EBADF;
	}
	if((result=syscall_file_import_iov(mm,vec,cnt,stack,ARRAY_SIZE(stack),&iovecs,&total))){
		file_unref(fo);
		return -result;
	}
	if(!total){
		result=0;
		goto out;
	}
	if(fo->ops&&fo->ops->writev_user){
		size_t written=0;
		int r=fo->ops->writev_user(fo,mm,iovecs,cnt,&written);
		result=r?-r:(intn_t)written;
		goto out;
	}
	file_unref(fo),fo=NULL;
	for(i=0;i<cnt;i++){
		iov=iovecs[i];
		if(iov.length==0)continue;
		if((result=syscall_file_write(fd,iov.base,iov.length,a3,a4,a5))<0){
			result=done>0?done:result;
			goto out;
		}
		done+=result;
		if((size_t)result<iov.length)break;
	}
	result=done;
out:
	if(iovecs!=stack)free(iovecs);
	if(fo)file_unref(fo);
	return result;
}

REGISTER_SYSCALL(writev,SYS_writev,"writev",sys_writev);
