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

typedef struct user_iovec{
	uintn_t base;
	uintn_t len;
}user_iovec;

static intn_t sys_writev(uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	user_iovec iov;
	size_t i;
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
	if(fo->ops&&fo->ops->writev_user){
		size_t written=0;
		int r=fo->ops->writev_user(fo,mm,vec,cnt,&written);
		file_unref(fo);
		return r?-r:(intn_t)written;
	}
	file_unref(fo);
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov))!=0)return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((result=syscall_file_write(fd,iov.base,iov.len,a3,a4,a5))<0)return done>0?done:result;
		done+=result;
		if((uintn_t)result<iov.len)break;
	}
	return done;
}

REGISTER_SYSCALL(writev,SYS_writev,"writev",sys_writev);
