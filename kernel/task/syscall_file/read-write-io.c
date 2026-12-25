/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdlib.h>
#include<limits.h>
#include"syscall-file-private.h"
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/fs/pipe.h>
#include<kernel/fs/uio.h>
#include<kernel/core/iovec.h>
#include<kernel/security/security.h>
#include"syscall-file-private.h"

#define MAX_RW_COUNT ((size_t)INT_MAX&~(PAGE_SIZE-1))
#define SYSCALL_IOV_MAX_BYTES ((size_t)INT32_MAX & ~(size_t)(PAGE_SIZE-1))

static int direct_check(file*fo,uintn_t address,size_t length){
	size_t alignment;
	if(!length||!fo||fo->type!=FILE_BLOCK||!has_bit(fo->flags,FILE_DIRECT))return 0;
	if(!fo->ops||!fo->ops->direct_alignment||
		!(alignment=fo->ops->direct_alignment(fo)))return EINVAL;
	return address%alignment||length%alignment?EINVAL:0;
}

static int special_io(file*fo,struct iov_iter*iter,bool write){
	int r=0;
	while(iov_iter_count(iter)){
		uintn_t address;
		size_t want,used=0;
		if(iter->iter_type==ITER_UBUF){
			address=(uintn_t)iter->ubuf+iter->iov_offset;
			want=iov_iter_count(iter);
		}else{
			if(!iter->nr_segs)break;
			if(iter->iov_offset==iter->iov->iov_len){
				iter->iov++;iter->nr_segs--;iter->iov_offset=0;
				continue;
			}
			address=(uintn_t)iter->iov->iov_base+iter->iov_offset;
			want=MIN(iov_iter_count(iter),iter->iov->iov_len-iter->iov_offset);
		}
		r=write?file_write_user(fo,iter->mm,address,want,&used):
			file_read_user(fo,iter->mm,address,want,&used);
		if(used>want)return EIO;
		iov_iter_advance(iter,used);
		if(r||used<want)break;
	}
	return r;
}

static intn_t user_io(file*fo,struct iov_iter*iter,off_t*pos){
	size_t count=iov_iter_count(iter);
	bool write=iter->data_source;
	int r;
	if(!fo)return -EBADF;
	if(pos&&!fo->positional_io)r=ESPIPE;
	else if(!has_bit(fo->flags,write?FILE_WRITE:FILE_READ))r=EBADF;
	else if(!pos&&fo->ops&&!(write?fo->ops->write_iter:fo->ops->read_iter)&&
		(write?fo->ops->write_user!=NULL:fo->ops->read_user!=NULL))
		r=special_io(fo,iter,write);
	else r=write?file_write_iter(fo,iter,pos):file_read_iter(fo,iter,pos);
	size_t done=count-iov_iter_count(iter);
	return done?(intn_t)done:-r;
}

static intn_t scalar_io(uintn_t fd,uintn_t buffer,size_t length,off_t*pos,bool write){
	mm_struct*mm=syscall_file_mm();
	struct iov_iter iter;
	if(pos&&*pos<0)return -EINVAL;
	length=MIN(length,MAX_RW_COUNT);
	if(length>UINTN_MAX-buffer)return -EFAULT;
	if(!mm)return -EFAULT;
	file*fo=fd_get((int)fd);
	if(write&&!pos&&fo&&!fo->ops&&file_is_pipe(fo)&&length<=PIPE_BUF_SIZE){
		char*atomic_buffer=malloc(length?:1);
		size_t used=0;
		int r;
		if(!atomic_buffer){file_unref(fo);return -ENOMEM;}
		if(mm_copy_from_user(mm,atomic_buffer,buffer,length)){
			free(atomic_buffer);
			file_unref(fo);
			return -EFAULT;
		}
		r=file_write(fo,atomic_buffer,length,&used);
		free(atomic_buffer);
		file_unref(fo);
		if(used>length)return -EIO;
		return r?-r:(intn_t)used;
	}
	if(fo){
		int r=direct_check(fo,buffer,length);
		if(r){file_unref(fo);return -r;}
	}
	iov_iter_ubuf(&iter,write?ITER_SOURCE:ITER_DEST,(void*)buffer,length);
	intn_t result=user_io(fo,&iter,pos);
	if(fo)file_unref(fo);
	return result;
}

static intn_t sys_read(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return scalar_io(fd,buffer,length,NULL,false);
}

intn_t syscall_file_write(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return scalar_io(fd,buffer,length,NULL,true);
}

static intn_t vector_io(uintn_t fd,uintn_t vector,size_t count,off_t*pos,bool write){
	mm_struct*mm=syscall_file_mm();
	kernel_iovec stack[8],*imported=NULL;
	struct iovec*iov;
	struct iov_iter iter;
	file*fo=NULL;
	size_t total=0;
	intn_t result;
	int r;
	if(pos&&*pos<0)return -EINVAL;
	if(count>1024)return -EINVAL;
	if(!mm)return -EFAULT;
	if(count>0&&count*sizeof(*iov)>UINTN_MAX-vector)return -EFAULT;
	if(!(iov=malloc(MAX(count,1)*sizeof(*iov))))return -ENOMEM;
	r=syscall_file_import_iov(mm,vector,count,stack,ARRAY_SIZE(stack),
		&imported,&total);
	if(r){result=-r;goto done;}
	for(size_t n=0;n<count;n++){
		iov[n].iov_base=(void*)imported[n].base;
		iov[n].iov_len=imported[n].length;
	}
	iov_iter_init(&iter,write?ITER_SOURCE:ITER_DEST,iov,count,total);
	fo=fd_get((int)fd);
	if(fo){
		for(size_t n=0;n<count;n++){
			r=direct_check(fo,imported[n].base,imported[n].length);
			if(r){result=-r;goto done;}
		}
	}
	if(write&&!pos&&total){
		if(fo&&has_bit(fo->flags,FILE_WRITE)&&fo->ops&&!fo->ops->write_iter&&
			fo->ops->writev_user&&total<MAX_RW_COUNT){
			size_t used=0;
			if(!(r=security_file_permission(fo,FILE_WRITE)))
				r=fo->ops->writev_user(fo,mm,imported,count,&used);
			result=used>total?-EIO:used?(intn_t)used:-r;
			goto done;
		}
	} else if (!pos && fo && has_bit(fo->flags, FILE_READ) && fo->ops &&
		   !fo->ops->read_iter && fo->ops->readv_user && total < MAX_RW_COUNT) {
		size_t used = 0;

		if (!(r = security_file_permission(fo, FILE_READ)))
			r = fo->ops->readv_user(fo, mm, imported, count, &used);
		result = used > total ? -EIO : used ? (intn_t)used : -r;
		goto done;
	}
	result=user_io(fo,&iter,pos);
done:
	if(fo)file_unref(fo);
	if(imported&&imported!=stack)free(imported);
	free(iov);
	return result;
}

static intn_t sys_readv(uintn_t fd,uintn_t vector,uintn_t count,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return vector_io(fd,vector,count,NULL,false);
}

static intn_t sys_writev(uintn_t fd,uintn_t vector,uintn_t count,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return vector_io(fd,vector,count,NULL,true);
}

static off_t syscall_offset(uintn_t offset,uintn_t low,uintn_t high){
#if WORD_SIZE==4
	(void)offset;return (off_t)(((uint64_t)high<<32)|low);
#else
	(void)low;(void)high;return (off_t)offset;
#endif
}

int syscall_file_import_iov(
	mm_struct*mm,uintn_t vec,size_t count,
	kernel_iovec*stack,size_t stack_count,kernel_iovec**out,size_t*total
){
	struct{uintn_t base,len;}user_iov;
	kernel_iovec*iovecs=stack;
	size_t i,requested=0,sum=0;
	int r=0;
	*out=NULL;
	*total=0;
	if(unlikely(count>1024))return EINVAL;
	if(!count){
		*out=stack;
		return 0;
	}
	if(count>stack_count&&!(iovecs=malloc(count*sizeof(*iovecs))))return ENOMEM;
	for(i=0;i<count;i++){
		size_t at=i*sizeof(user_iov),len;
		if(unlikely(vec>UINTN_MAX-at-sizeof(user_iov))||
			mm_copy_from_user(mm,&user_iov,vec+at,sizeof(user_iov))){
			r=EFAULT;
			break;
		}
		if(unlikely(user_iov.len>(uintn_t)INTN_MAX)){
			r=EINVAL;
			break;
		}
		len=(size_t)user_iov.len;
		if(len>(size_t)INTN_MAX-requested){
			r=EINVAL;
			break;
		}
		iovecs[i]=(kernel_iovec){.base=user_iov.base,.length=len};
		requested+=len;
	}
	if(!r)for(i=0;i<count;i++){
		size_t len=iovecs[i].length;
		if(!syscall_file_user_range(mm,iovecs[i].base,len)){
			r=EFAULT;
			break;
		}
		if(sum>=SYSCALL_IOV_MAX_BYTES)len=0;
		else if(len>SYSCALL_IOV_MAX_BYTES-sum)len=SYSCALL_IOV_MAX_BYTES-sum;
		iovecs[i].length=len;
		sum+=len;
	}
	if(r){
		if(iovecs!=stack)free(iovecs);
		return r;
	}
	*out=iovecs;
	*total=sum;
	return 0;
}

static intn_t sys_pread64(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t offset,uintn_t low,uintn_t high){
	off_t pos=syscall_offset(offset,low,high);
	return scalar_io(fd,buffer,length,&pos,false);
}

static intn_t sys_pwrite64(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t offset,uintn_t low,uintn_t high){
	off_t pos=syscall_offset(offset,low,high);
	return scalar_io(fd,buffer,length,&pos,true);
}

static intn_t sys_preadv(uintn_t fd,uintn_t vector,uintn_t count,uintn_t offset,uintn_t low,uintn_t high){
	off_t pos=syscall_offset(offset,low,high);
	return vector_io(fd,vector,count,&pos,false);
}

static intn_t sys_pwritev(uintn_t fd,uintn_t vector,uintn_t count,uintn_t offset,uintn_t low,uintn_t high){
	off_t pos=syscall_offset(offset,low,high);
	return vector_io(fd,vector,count,&pos,true);
}

REGISTER_SYSCALL(read,SYS_read,"read",sys_read);
REGISTER_SYSCALL(write,SYS_write,"write",syscall_file_write);
REGISTER_SYSCALL(readv,SYS_readv,"readv",sys_readv);
REGISTER_SYSCALL(writev,SYS_writev,"writev",sys_writev);
REGISTER_SYSCALL(preadv,SYS_preadv,"preadv",sys_preadv);
REGISTER_SYSCALL(pwritev,SYS_pwritev,"pwritev",sys_pwritev);
#if WORD_SIZE==4
REGISTER_SYSCALL(pread64,180,"pread64",sys_pread64);
REGISTER_SYSCALL(pwrite64,181,"pwrite64",sys_pwrite64);
#else
REGISTER_SYSCALL(pread64,67,"pread64",sys_pread64);
REGISTER_SYSCALL(pwrite64,68,"pwrite64",sys_pwrite64);
#endif
