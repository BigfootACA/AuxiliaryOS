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
#include<kernel/fs/pipe.h>
#include"syscall-file-private.h"

/*
 * User memory is reached through the kernel's own mapping of the page rather
 * than by dereferencing the user pointer, so a bad address is EFAULT instead
 * of a fault inside the kernel. That means one bounce buffer per chunk; 512
 * bytes keeps the frame well inside the 4 KiB stack budget the build enforces.
 */
#define IO_CHUNK 512
#define SYSCALL_IOV_MAX_BYTES ((size_t)INT32_MAX & ~(size_t)(PAGE_SIZE-1))

static int direct_buffer(file*fo,uintn_t address,size_t length,char**buffer,size_t*size){
	size_t alignment;
	if(fo->type!=FILE_BLOCK||!has_bit(fo->flags,FILE_DIRECT))return 0;
	if(!fo->ops||!fo->ops->direct_alignment||
		!(alignment=fo->ops->direct_alignment(fo)))return EINVAL;
	if(address%alignment||length%alignment)return EINVAL;
	if(alignment>*size){
		if(!(*buffer=malloc(alignment)))return ENOMEM;
		*size=alignment;
	}
	return 0;
}

static intn_t sys_read(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	int r=0;
	mm_struct*mm;
	file*fo;
	char chunk[IO_CHUNK];
	char*buffer=chunk;
	size_t chunk_size=sizeof(chunk);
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
	r=direct_buffer(fo,buf,len,&buffer,&chunk_size);
	while(!r&&done<len){
		want=MIN(len-done,chunk_size);
		got=0;
		if((r=file_read(fo,buffer,want,&got))!=0)break;
		/* A short read, including none at all, is end of file. */
		if(got==0)break;
		if(mm_copy_to_user(mm,buf+done,buffer,got)!=0){
			r=EFAULT;
			break;
		}
		done+=got;
		if(got<want)break;
	}
	if(buffer!=chunk)free(buffer);
	file_unref(fo);
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

intn_t syscall_file_write(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	int r=0;
	mm_struct*mm;
	file*fo;
	char chunk[IO_CHUNK];
	char*buffer=chunk;
	size_t chunk_size=sizeof(chunk);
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
	// A pipe must see an atomic-sized write as one request, not 512-byte chunks.
	if(!fo->ops&&file_is_pipe(fo)&&len<=PIPE_BUF_SIZE){
		char*buffer=malloc((size_t)len);
		if(unlikely(!buffer)){
			file_unref(fo);
			return -ENOMEM;
		}
		if(mm_copy_from_user(mm,buffer,buf,(size_t)len)!=0){
			free(buffer);
			file_unref(fo);
			return -EFAULT;
		}
		put=0;
		r=file_write(fo,buffer,(size_t)len,&put);
		free(buffer);
		file_unref(fo);
		if(unlikely(put>(size_t)len))return -EIO;
		return r==0?(intn_t)put:-r;
	}
	r=direct_buffer(fo,buf,len,&buffer,&chunk_size);
	while(!r&&done<len){
		want=MIN(len-done,chunk_size);
		put=0;
		if(mm_copy_from_user(mm,buffer,buf+done,want)!=0){
			r=EFAULT;
			break;
		}
		if((r=file_write(fo,buffer,want,&put))!=0)break;
		done+=put;
		if(put<want)break;
	}
	if(buffer!=chunk)free(buffer);
	file_unref(fo);
	if(done>0)return (intn_t)done;
	return r==0?0:-r;
}

struct user_iovec{
	uintn_t base;
	uintn_t len;
};

static intn_t positioned_io(uintn_t fd,uintn_t buffer,size_t length,off_t offset,bool write){
	mm_struct*mm=syscall_file_mm();
	file*fo;
	char chunk[IO_CHUNK];
	char*chunk_buffer=chunk;
	size_t chunk_size=sizeof(chunk);
	size_t done=0;
	int r=0;
	if(offset<0)return -EINVAL;
#if WORD_SIZE==8
	if(length>INT64_MAX)return -EINVAL;
#endif
	if(length>UINTN_MAX-buffer)return -EFAULT;
	if(!mm)return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!fo->positional_io)r=ESPIPE;
	else if(!has_bit(fo->flags,write?FILE_WRITE:FILE_READ))r=EBADF;
	else if(fo->ops){
		if(write&&!fo->ops->write)r=ENOTSUP;
		else if(!write&&!fo->ops->read)r=ENOTSUP;
	}else{
		fs_driver*drv=fo->fs?fo->fs->drv:NULL;
		if(fo->type!=FILE_NORMAL||!drv)r=EBADF;
		else if(write&&!drv->fs_write)r=ENOTSUP;
		else if(!write&&!drv->fs_read)r=ENOTSUP;
		else if(write&&(file_mount_flags(fo)&MS_RDONLY))r=EROFS;
	}
	if(!r)r=direct_buffer(fo,buffer,length,&chunk_buffer,&chunk_size);
	while(!r&&done<length){
		size_t amount=MIN(length-done,chunk_size),used=0;
		if(done>(uint64_t)INT64_MAX-offset||amount>(uint64_t)INT64_MAX-offset-done){r=EOVERFLOW;break;}
		if(write&&mm_copy_from_user(mm,chunk_buffer,buffer+done,amount)){r=EFAULT;break;}
		if(write)r=file_write_at(fo,offset+done,chunk_buffer,amount,&used);
		else r=file_read_at(fo,offset+done,chunk_buffer,amount,&used);
		if(r)break;
		if(used>amount){r=EIO;break;}
		if(!write&&used&&mm_copy_to_user(mm,buffer+done,chunk_buffer,used)){r=EFAULT;break;}
		done+=used;
		if(used<amount)break;
	}
	if(chunk_buffer!=chunk)free(chunk_buffer);
	file_unref(fo);
	return done?(intn_t)done:-r;
}

static intn_t sys_pread64(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t offset,uintn_t low,uintn_t high){
#if WORD_SIZE==4
	(void)offset;off_t position=(off_t)(((uint64_t)high<<32)|low);
#else
	(void)low;(void)high;off_t position=(off_t)offset;
#endif
	return positioned_io(fd,buffer,length,position,false);
}

static intn_t sys_pwrite64(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t offset,uintn_t low,uintn_t high){
#if WORD_SIZE==4
	(void)offset;off_t position=(off_t)(((uint64_t)high<<32)|low);
#else
	(void)low;(void)high;off_t position=(off_t)offset;
#endif
	return positioned_io(fd,buffer,length,position,true);
}

static intn_t sys_preadv(
	uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t offset,
	uintn_t low,uintn_t high
){
	mm_struct*mm;
	struct user_iovec iov;
	size_t i;
	intn_t r,done=0;
#if WORD_SIZE==4
	(void)offset;off_t position=(off_t)(((uint64_t)high<<32)|low);
#else
	(void)low;(void)high;off_t position=(off_t)offset;
#endif
	if(position<0)return -EINVAL;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov)))
			return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((uint64_t)done>(uint64_t)INT64_MAX-(uint64_t)position)
			return done>0?done:-EOVERFLOW;
		r=positioned_io(fd,iov.base,iov.len,position+done,false);
		if(r<0)return done>0?done:r;
		done+=r;
		if((uintn_t)r<iov.len)break;
	}
	return done;
}

static intn_t sys_pwritev(
	uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t offset,
	uintn_t low,uintn_t high
){
	mm_struct*mm;
	struct user_iovec iov;
	size_t i;
	intn_t r,done=0;
#if WORD_SIZE==4
	(void)offset;off_t position=(off_t)(((uint64_t)high<<32)|low);
#else
	(void)low;(void)high;off_t position=(off_t)offset;
#endif
	if(position<0)return -EINVAL;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	for(i=0;i<cnt;i++){
		if(mm_copy_from_user(mm,&iov,vec+i*sizeof(iov),sizeof(iov)))
			return done>0?done:-EFAULT;
		if(iov.len==0)continue;
		if((uint64_t)done>(uint64_t)INT64_MAX-(uint64_t)position)
			return done>0?done:-EOVERFLOW;
		r=positioned_io(fd,iov.base,iov.len,position+done,true);
		if(r<0)return done>0?done:r;
		done+=r;
		if((uintn_t)r<iov.len)break;
	}
	return done;
}

int syscall_file_import_iov(
	mm_struct*mm,uintn_t vec,size_t count,
	kernel_iovec*stack,size_t stack_count,kernel_iovec**out,size_t*total
){
	struct{uintn_t base,len;}user_iov;
	kernel_iovec*iovecs=stack;
	size_t i,sum=0;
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
		if(unlikely(vec>UINTN_MAX-at-sizeof(user_iov))||mm_copy_from_user(mm,&user_iov,vec+at,sizeof(user_iov))){
			r=EFAULT;
			break;
		}
		if(unlikely(user_iov.len>(uintn_t)INTN_MAX)){
			r=EINVAL;
			break;
		}
		len=(size_t)user_iov.len;
		if(!syscall_file_user_range(mm,user_iov.base,len)){
			r=EFAULT;
			break;
		}
		if(sum>=SYSCALL_IOV_MAX_BYTES)len=0;
		else if(len>SYSCALL_IOV_MAX_BYTES-sum)len=SYSCALL_IOV_MAX_BYTES-sum;
		iovecs[i]=(kernel_iovec){.base=user_iov.base,.length=len};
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

static intn_t sys_readv(uintn_t fd,uintn_t vec,uintn_t cnt,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	kernel_iovec stack[8],*iovecs=NULL,iov;
	file*fo;
	size_t i,total=0;
	intn_t r,done=0;
	if(cnt==0)return 0;
	if(cnt>1024)return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!has_bit(fo->flags,FILE_READ)){
		file_unref(fo);
		return -EBADF;
	}
	if((r=syscall_file_import_iov(mm,vec,cnt,stack,ARRAY_SIZE(stack),&iovecs,&total))){
		file_unref(fo);
		return -r;
	}
	if(!total){
		if(iovecs!=stack)free(iovecs);
		file_unref(fo);
		return 0;
	}
	if(fo->ops&&fo->ops->readv_user){
		size_t read=0;
		int result=fo->ops->readv_user(fo,mm,iovecs,cnt,&read);
		if(iovecs!=stack)free(iovecs);
		file_unref(fo);
		if(unlikely(read>(size_t)INTN_MAX))return -EIO;
		return result?-result:(intn_t)read;
	}
	file_unref(fo);
	for(i=0;i<cnt;i++){
		iov=iovecs[i];
		if(iov.length==0)continue;
		if((r=sys_read(fd,iov.base,iov.length,a3,a4,a5))<0){
			done=done>0?done:r;
			goto out;
		}
		done+=r;
		if((size_t)r<iov.length)break;
	}
out:
	if(iovecs!=stack)free(iovecs);
	return done;
}

REGISTER_SYSCALL(read,SYS_read,"read",sys_read);
REGISTER_SYSCALL(write,SYS_write,"write",syscall_file_write);
REGISTER_SYSCALL(readv,SYS_readv,"readv",sys_readv);
REGISTER_SYSCALL(preadv,SYS_preadv,"preadv",sys_preadv);
REGISTER_SYSCALL(pwritev,SYS_pwritev,"pwritev",sys_pwritev);
#if WORD_SIZE==4
REGISTER_SYSCALL(pread64,180,"pread64",sys_pread64);
REGISTER_SYSCALL(pwrite64,181,"pwrite64",sys_pwrite64);
#else
REGISTER_SYSCALL(pread64,67,"pread64",sys_pread64);
REGISTER_SYSCALL(pwrite64,68,"pwrite64",sys_pwrite64);
#endif
