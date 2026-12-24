/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Filesystem calls added for Linux ABI coverage: path truncation and root
 * changes, timestamps, rename flags, statx, data movement between descriptors,
 * range closing, and the calls whose backing framework is not present.
 */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<fcntl.h>
#include<limits.h>
#include<stdio.h>
#include<sys/stat.h>
#include<sys/uio.h>
#include<time.h>
#include<context.h>
#include"../task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/task/perm.h>
#include<kernel/fs/metadata.h>
#include <kernel/fs/file-lock.h>
#include<kernel/fs/inode.h>
#include<kernel/ns/capable.h>
#include"syscall-file-private.h"
#include<kernel/security/security.h>

extern int syscall_time_read(timespec*result);

#define AT_STATX_SYNC_TYPE 0x6000
#define AT_STATX_FORCE_SYNC 0x2000
#define AT_STATX_DONT_SYNC 0x4000
#define AT_NO_AUTOMOUNT 0x800
#define CLOSE_RANGE_UNSHARE 2
#define CLOSE_RANGE_CLOEXEC 4
#define SYNC_FILE_RANGE_WAIT_BEFORE 1
#define SYNC_FILE_RANGE_WRITE 2
#define SYNC_FILE_RANGE_WAIT_AFTER 4
#define SPLICE_F_MOVE 1
#define SPLICE_F_NONBLOCK 2
#define SPLICE_F_MORE 4
#define SPLICE_F_GIFT 8
#define SPLICE_F_ALL (SPLICE_F_MOVE|SPLICE_F_NONBLOCK|SPLICE_F_MORE|SPLICE_F_GIFT)
#define UTIME_NOW 0x3fffffff
#define UTIME_OMIT 0x3ffffffe

#define STATX_BASIC_STATS 0x000007ffU

struct statx_timestamp{
	int64_t tv_sec;
	uint32_t tv_nsec;
	int32_t reserved;
};

struct statx{
	uint32_t stx_mask;
	uint32_t stx_blksize;
	uint64_t stx_attributes;
	uint32_t stx_nlink;
	uint32_t stx_uid;
	uint32_t stx_gid;
	uint16_t stx_mode;
	uint16_t spare0;
	uint64_t stx_ino;
	uint64_t stx_size;
	uint64_t stx_blocks;
	uint64_t stx_attributes_mask;
	struct statx_timestamp stx_atime;
	struct statx_timestamp stx_btime;
	struct statx_timestamp stx_ctime;
	struct statx_timestamp stx_mtime;
	uint32_t stx_rdev_major;
	uint32_t stx_rdev_minor;
	uint32_t stx_dev_major;
	uint32_t stx_dev_minor;
	uint64_t spare2[14];
};

static_assert(sizeof(struct statx)==256,"statx ABI size mismatch");

static intn_t sys_truncate(
	uintn_t path,uintn_t length,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	char name[FILE_PATH_MAX];
	file*base=NULL,*fo=NULL;
	mm_struct*mm=syscall_file_mm();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)length<0)return -EINVAL;
	if(!mm||mm_copy_str_from_user(mm,name,path,sizeof(name)))return -EFAULT;
	if((r=syscall_file_dirfd_base((uintn_t)(intn_t)AT_FDCWD,name,&base)))return -r;
	r=syscall_file_open(base,&fo,name,FILE_WRITE);
	file_unref(base);
	if(r)return -r;
	r=file_truncate(fo,(size_t)length);
	file_unref(fo);
	return r==0?0:-r;
}

static int utimens_permission(file*fo,bool current){
	file_perm perm;
	int r=file_get_perm(fo,&perm);
	if(r)return r;
	/* usersns: global; inode ownership remains a host capability boundary. */
	bool owner=task_current()->euid==perm.uid||ns_capable(NULL,NS_CAP_FOWNER);
	file_perm_fini(&perm);
	if(owner)return 0;
	return current?file_permission(fo,PERM_WRITE):EPERM;
}

static intn_t sys_utimensat(
	uintn_t dirfd,uintn_t path,uintn_t times,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file_metadata metadata={0};
	timespec values[2],now={0};
	mm_struct*mm=syscall_file_mm();
	file*fo=NULL;
	int r=0;
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~((uintn_t)AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH))return -EINVAL;
	if(times){
		if(mm_copy_from_user(mm,values,times,sizeof(values)))r=EFAULT;
		else for(unsigned i=0;i<2;i++){
			if(values[i].tv_nsec==UTIME_NOW||values[i].tv_nsec==UTIME_OMIT)
				continue;
			if(values[i].tv_nsec<0||values[i].tv_nsec>=1000000000LL){
				r=EINVAL;
				break;
			}
		}
	}else{
		if(syscall_time_read(&now)!=0)r=EINVAL;
		else values[0]=values[1]=now;
	}
	if (r)
		return -r;
	if (times && values[0].tv_nsec == UTIME_OMIT &&
	    values[1].tv_nsec == UTIME_OMIT)
		return 0;
	if (path) {
		r = syscall_file_path(dirfd, path, flags, &fo);
		if (r)
			return -r;
	} else {
		fo = fd_get((int)dirfd);
		if (!fo)
			return -EBADF;
	}
	if(!r){
		metadata.fields=0;
		if(!times||values[0].tv_nsec!=UTIME_OMIT){
			metadata.fields|=FILE_METADATA_ACCESS;
			if(times&&values[0].tv_nsec==UTIME_NOW){
				if(syscall_time_read(&now)!=0)r=EINVAL;
				else metadata.times.access=now.tv_sec,
					metadata.times.access_nsec=(uint64_t)now.tv_nsec;
			}else{
				metadata.times.access=values[0].tv_sec;
				metadata.times.access_nsec=(uint64_t)values[0].tv_nsec;
			}
		}
		if(!r&&(!times||values[1].tv_nsec!=UTIME_OMIT)){
			metadata.fields|=FILE_METADATA_MODIFY;
			if(times&&values[1].tv_nsec==UTIME_NOW){
				if(syscall_time_read(&now)!=0)r=EINVAL;
				else metadata.times.modify=now.tv_sec,
					metadata.times.modify_nsec=(uint64_t)now.tv_nsec;
			}else{
				metadata.times.modify=values[1].tv_sec;
				metadata.times.modify_nsec=(uint64_t)values[1].tv_nsec;
			}
		}
		if(!r&&metadata.fields){
			bool current=!times||(values[0].tv_nsec==UTIME_NOW&&
				values[1].tv_nsec==UTIME_NOW);
			r=utimens_permission(fo,current);
			if(!r)r=file_set_metadata(fo,&metadata);
		}
	}
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_renameat2(
	uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,
	uintn_t flags,uintn_t a5
){
	(void)a5;
	if(flags&~((uintn_t)(RENAME_NOREPLACE|RENAME_EXCHANGE|RENAME_WHITEOUT)))
		return -EINVAL;
	if((flags&RENAME_EXCHANGE)&&(flags&(RENAME_NOREPLACE|RENAME_WHITEOUT)))return -EINVAL;
	if(flags&RENAME_WHITEOUT)return -EOPNOTSUPP;
	return syscall_file_renameat(olddir,oldpath,newdir,newpath,flags);
}

static intn_t sys_statx(
	uintn_t dirfd,uintn_t path,uintn_t flags,uintn_t mask,
	uintn_t statxbuf,uintn_t a5
){
	struct stat st;
	struct statx out;
	mm_struct*mm=syscall_file_mm();
	file*fo=NULL;
	int r;
	(void)mask;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~(uintn_t)(AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH|
		AT_NO_AUTOMOUNT|AT_STATX_SYNC_TYPE))return -EINVAL;
	if((r=syscall_file_path(dirfd,path,flags&(AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH),&fo)))
		return -r;
	r=syscall_file_stat(fo,&st);
	file_unref(fo);
	if(r)return -r;
	memzero(&out,sizeof(out));
	out.stx_mask=STATX_BASIC_STATS;
	out.stx_blksize=PAGE_SIZE;
	out.stx_nlink=st.st_nlink;
	out.stx_uid=st.st_uid;
	out.stx_gid=st.st_gid;
	out.stx_mode=(uint16_t)st.st_mode;
	out.stx_ino=st.st_ino;
	out.stx_size=(uint64_t)st.st_size;
	out.stx_blocks=(uint64_t)st.st_blocks;
	out.stx_atime=(struct statx_timestamp){st.st_atime,(uint32_t)st.st_atime_nsec,0};
	out.stx_mtime=(struct statx_timestamp){st.st_mtime,(uint32_t)st.st_mtime_nsec,0};
	out.stx_ctime=(struct statx_timestamp){st.st_ctime,(uint32_t)st.st_ctime_nsec,0};
	out.stx_rdev_major=major(st.st_rdev);
	out.stx_rdev_minor=minor(st.st_rdev);
	out.stx_dev_major=major(st.st_dev);
	out.stx_dev_minor=minor(st.st_dev);
	return mm_copy_to_user(mm,statxbuf,&out,sizeof(out))?-EFAULT:0;
}

static int file_offset(file*fo,off_t*out){
	return file_seek(fo,0,SEEK_CUR,out);
}

static intn_t sys_sendfile(
	uintn_t outfd,uintn_t infd,uintn_t offset_ptr,uintn_t count,
	uintn_t a4,uintn_t a5
){
	file*in=NULL,*out=NULL;
	off_t start=0;
	uint64_t uoff;
	char*buf=NULL;
	size_t done=0,got=0,wrote,want;
	int r=0;
	(void)a4;(void)a5;
	if(count>(uintn_t)SSIZE_MAX)count=SSIZE_MAX;
	if(!(in=fd_get((int)infd)))return -EBADF;
	if(!(out=fd_get((int)outfd))){file_unref(in);return -EBADF;}
	if(has_bit(out->flags,FILE_APPEND)){r=EINVAL;goto done;}
	if(offset_ptr){
		mm_struct*mm=syscall_file_mm();
		if(!mm||mm_copy_from_user(mm,&uoff,offset_ptr,sizeof(uoff))){
			r=EFAULT;goto done;
		}
		if((int64_t)uoff<0){r=EINVAL;goto done;}
		if(!in->positional_io){r=ESPIPE;goto done;}
		start=(off_t)uoff;
		if(uoff>INT64_MAX-(uint64_t)count){r=EOVERFLOW;goto done;}
	}
	if(!(buf=malloc(PAGE_SIZE))){r=ENOMEM;goto done;}
	while(done<(size_t)count){
		want=MIN((size_t)count-done,(size_t)PAGE_SIZE);
		if((r=offset_ptr?file_read_at(in,start+(off_t)done,buf,want,&got):
			file_read(in,buf,want,&got))!=0)break;
		if(!got)break;
		if((r=file_write(out,buf,got,&wrote))!=0)break;
		done+=wrote;
		if(wrote<got)break;
	}
	// what was read already would be read again
	if(done||got)syscall_restart_forget();
	if(!r&&offset_ptr){
		uoff=(uint64_t)start+done;
		if(mm_copy_to_user(syscall_file_mm(),offset_ptr,&uoff,sizeof(uoff)))
			r=EFAULT;
	}
done:
	free(buf);
	file_unref(in);
	file_unref(out);
	return r?-r:(intn_t)done;
}

static intn_t sys_copy_file_range(
	uintn_t infd,uintn_t inoff,uintn_t outfd,uintn_t outoff,
	uintn_t len,uintn_t flags
){
	file*in=NULL,*out=NULL;
	off_t in_saved=0,out_saved=0,in_start=0,out_start=0;
	uint64_t uin=0,uout=0;
	char*buf=NULL;
	size_t done=0,got,wrote,want;
	mm_struct*mm=syscall_file_mm();
	int r=0;
	if(flags)return -EINVAL;
	if(len>(uintn_t)SSIZE_MAX)len=SSIZE_MAX;
	if(!len)return 0;
	if(!(in=fd_get((int)infd)))return -EBADF;
	if(!(out=fd_get((int)outfd))){file_unref(in);return -EBADF;}
	if(has_bit(out->flags,FILE_APPEND)){r=EBADF;goto done;}
	if((r=file_offset(in,&in_saved))!=0)goto done;
	if((r=file_offset(out,&out_saved))!=0)goto done;
	if(inoff){
		if(!mm||mm_copy_from_user(mm,&uin,inoff,sizeof(uin))){r=EFAULT;goto done;}
		if((int64_t)uin<0){r=EINVAL;goto done;}
		in_start=(off_t)uin;
	}else in_start=in_saved;
	if(outoff){
		if(!mm||mm_copy_from_user(mm,&uout,outoff,sizeof(uout))){r=EFAULT;goto done;}
		if((int64_t)uout<0){r=EINVAL;goto done;}
		out_start=(off_t)uout;
	}else out_start=out_saved;
	if((inoff&&!in->positional_io)||(outoff&&!out->positional_io)){
		r=ESPIPE;goto done;
	}
	if((uint64_t)in_start>INT64_MAX-(uint64_t)len||
		(uint64_t)out_start>INT64_MAX-(uint64_t)len){
		r=EOVERFLOW;goto done;
	}
	if(in->fs!=out->fs){r=EXDEV;goto done;}
	if(file_same_inode(in,out)&&in_start<out_start+(off_t)len&&
		out_start<in_start+(off_t)len){r=EINVAL;goto done;}
	if(!(buf=malloc(PAGE_SIZE))){r=ENOMEM;goto done;}
	while(done<(size_t)len){
		want=MIN((size_t)len-done,(size_t)PAGE_SIZE);
		if((r=inoff?file_read_at(in,in_start+(off_t)done,buf,want,&got):
			file_read(in,buf,want,&got))!=0)break;
		if(!got)break;
		if((r=outoff?file_write_at(out,out_start+(off_t)done,buf,got,&wrote):
			file_write(out,buf,got,&wrote))!=0)break;
		done+=wrote;
		if(wrote<got)break;
	}
	if(!r&&inoff){
		uin=(uint64_t)in_start+done;
		if(mm_copy_to_user(mm,inoff,&uin,sizeof(uin)))r=EFAULT;
	}
	if(!r&&outoff){
		uout=(uint64_t)out_start+done;
		if(mm_copy_to_user(mm,outoff,&uout,sizeof(uout)))r=EFAULT;
	}
done:
	free(buf);
	file_unref(in);
	file_unref(out);
	return r?-r:(intn_t)done;
}

static intn_t sys_copy_file_range_check(
	uintn_t infd,uintn_t inoff,uintn_t outfd,uintn_t outoff,
	uintn_t len,uintn_t flags
){
	return sys_copy_file_range(infd,inoff,outfd,outoff,len,flags);
}

static intn_t sys_splice(
	uintn_t infd,uintn_t inoff,uintn_t outfd,uintn_t outoff,
	uintn_t len,uintn_t flags
){
	file*in=NULL,*out=NULL;
	off_t in_saved=0,out_saved=0,in_start=0,out_start=0;
	uint64_t uin,out_value;
	mm_struct*mm=syscall_file_mm();
	char*buf=NULL;
	size_t done=0,got=0,wrote,want;
	int r=0;
	if(flags&~((uintn_t)SPLICE_F_ALL))return -EINVAL;
	if(len>(uintn_t)SSIZE_MAX)len=SSIZE_MAX;
	if(!(in=fd_get((int)infd)))return -EBADF;
	if(!(out=fd_get((int)outfd))){r=EBADF;goto done;}
	if(out->type!=FILE_PIPE&&has_bit(out->flags,FILE_APPEND)){
		r=EINVAL;goto done;
	}
	if(inoff){
		if(!mm||mm_copy_from_user(mm,&uin,inoff,sizeof(uin))){r=EFAULT;goto done;}
		if((int64_t)uin<0){r=EINVAL;goto done;}
		if((r=file_offset(in,&in_saved))!=0){r=EINVAL;goto done;}
		if(!in->positional_io){r=ESPIPE;goto done;}
		in_start=(off_t)uin;
		if(uin>INT64_MAX-(uint64_t)len){r=EOVERFLOW;goto done;}
	}
	if(outoff){
		if(!mm||mm_copy_from_user(mm,&out_value,outoff,sizeof(out_value))){
			r=EFAULT;goto done;
		}
		if((int64_t)out_value<0){r=EINVAL;goto done;}
		if((r=file_offset(out,&out_saved))!=0){r=EINVAL;goto done;}
		if(!out->positional_io){r=ESPIPE;goto done;}
		out_start=(off_t)out_value;
		if(out_value>INT64_MAX-(uint64_t)len){r=EOVERFLOW;goto done;}
	}
	if(!(buf=malloc(PAGE_SIZE))){r=ENOMEM;goto done;}
	while(done<(size_t)len){
		want=MIN((size_t)len-done,(size_t)PAGE_SIZE);
		if((r=inoff?file_read_at(in,in_start+(off_t)done,buf,want,&got):
			file_read(in,buf,want,&got))!=0)break;
		if(!got)break;
		if((r=outoff?file_write_at(out,out_start+(off_t)done,buf,got,&wrote):
			file_write(out,buf,got,&wrote))!=0)break;
		done+=wrote;
		if(wrote<got)break;
	}
	// what was read already would be read again
	if(done||got)syscall_restart_forget();
	if(!r&&inoff){
		uin=(uint64_t)in_start+done;
		if(mm_copy_to_user(mm,inoff,&uin,sizeof(uin)))r=EFAULT;
	}
	if(!r&&outoff){
		out_value=(uint64_t)out_start+done;
		if(mm_copy_to_user(mm,outoff,&out_value,sizeof(out_value)))r=EFAULT;
	}
done:
	free(buf);
	if(in)file_unref(in);
	if(out)file_unref(out);
	return r?-r:(intn_t)done;
}

static intn_t sys_tee(
	uintn_t infd,uintn_t outfd,uintn_t len,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file*in=NULL,*out=NULL;
	size_t copied=0;
	int r;
	(void)a4;(void)a5;
	if(flags&~((uintn_t)SPLICE_F_ALL))return -EINVAL;
	if(len>(uintn_t)SSIZE_MAX)len=SSIZE_MAX;
	if(!(in=fd_get((int)infd)))return -EBADF;
	if(!(out=fd_get((int)outfd))){file_unref(in);return -EBADF;}
	r=file_tee(in,out,len,&copied);
	file_unref(in);
	file_unref(out);
	return r?-r:(intn_t)copied;
}

static intn_t sys_vmsplice(
	uintn_t fd,uintn_t iov,uintn_t nr_segs,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	struct iovec vec;
	mm_struct*mm=syscall_file_mm();
	file*fo;
	size_t done=0;
	intn_t r;
	(void)a4;(void)a5;
	if(flags&~((uintn_t)SPLICE_F_ALL))return -EINVAL;
	if(nr_segs>1024)return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!file_is_pipe(fo)||!has_bit(fo->flags,FILE_WRITE)){
		file_unref(fo);
		return -EINVAL;
	}
	file_unref(fo);
	if(!mm)return -EFAULT;
	for(uintn_t i=0;i<nr_segs;i++){
		if(mm_copy_from_user(mm,&vec,iov+i*sizeof(vec),sizeof(vec)))
			return done? (intn_t)done:-EFAULT;
		if(!vec.iov_len)continue;
		if(vec.iov_len>(size_t)SSIZE_MAX||done>(size_t)SSIZE_MAX-vec.iov_len)
			return -EINVAL;
		r=syscall_file_write(fd,(uintn_t)vec.iov_base,vec.iov_len,0,0,0);
		if(r<0)return done? (intn_t)done:r;
		done+=(size_t)r;
		if((size_t)r<vec.iov_len)break;
	}
	return (intn_t)done;
}

static intn_t sys_close_range(
	uintn_t first,uintn_t last,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t=task_current();
	fd_table*fresh;
	bool shared;
	unsigned i,end;
	int r=0;
	(void)a3;(void)a4;(void)a5;
	if(flags&~((uintn_t)(CLOSE_RANGE_UNSHARE|CLOSE_RANGE_CLOEXEC)))return -EINVAL;
	if(first>(uint32_t)-1||last>(uint32_t)-1)return -EINVAL;
	if(first>last)return 0;
	if(!t||!t->files)return -EBADF;
	spinlock_lock(&t->files->lock);
	shared=t->files->owners>1;
	spinlock_unlock(&t->files->lock);
	if((flags&CLOSE_RANGE_UNSHARE)&&shared){
		if(!(fresh=fdtable_clone(t->files)))return -ENOMEM;
		fdtable_unref(t->files);
		t->files=fresh;
	}
	end=(unsigned)MIN(last,(uintn_t)(FD_MAX-1));
	if(first>=FD_MAX)return 0;
	for(i=(unsigned)first;i<=end;i++){
		if(flags&CLOSE_RANGE_CLOEXEC){
			r=fd_update_flags((int)i,0,FD_CLOEXEC);
			if(r&&r!=EBADF)break;
			r=0;
		}else{
			r=fd_close((int)i);
			if(r&&r!=EBADF)break;
			r=0;
		}
	}
	return r? -r:0;
}

static intn_t sys_syncfs(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo=fd_get((int)fd);
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!fo)return -EBADF;
	r=file_sync(fo);
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_sync_file_range(
	uintn_t fd,uintn_t offset,uintn_t nbytes,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file*fo;
	int r;
	off_t end;
	(void)a4;(void)a5;
	if(flags&~((uintn_t)(SYNC_FILE_RANGE_WAIT_BEFORE|
		SYNC_FILE_RANGE_WRITE|SYNC_FILE_RANGE_WAIT_AFTER)))return -EINVAL;
	if((intn_t)offset<0||(intn_t)nbytes<0||
		(nbytes&&nbytes>(uintn_t)INT64_MAX-offset))return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(fo->type!=FILE_NORMAL&&fo->type!=FILE_BLOCK&&fo->type!=FILE_FOLDER){
		file_unref(fo);
		return -ESPIPE;
	}
	end=nbytes?(off_t)(offset+nbytes-1):INT64_MAX;
	r=file_writeback(fo,(off_t)offset,end,(unsigned int)flags);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_fallocate(
	uintn_t fd,uintn_t mode,uintn_t offset,uintn_t len,uintn_t a4,uintn_t a5
){
	(void)fd;(void)mode;(void)offset;(void)len;(void)a4;(void)a5;
	return -EOPNOTSUPP;
}

static intn_t sys_flock(
	uintn_t fd,uintn_t operation,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int error;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((unsigned int)operation&FILE_LOCK_MAND)return 0;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	error=security_file_lock(fo,operation);
	if(!error)error=file_flock(fo,(unsigned int)operation);
	file_unref(fo);
	return -error;
}

static intn_t sys_linkat(
	uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,
	uintn_t flags,uintn_t a5
){
	enum{AT_SYMLINK_FOLLOW=0x400};
	char oldname[FILE_PATH_MAX],newname[FILE_PATH_MAX],*leaf;
	file*base=NULL,*source=NULL,*parent=NULL;
	mm_struct*mm=syscall_file_mm();
	int r;
	(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~(uintn_t)AT_SYMLINK_FOLLOW)return -EINVAL;
	if(mm_copy_str_from_user(mm,oldname,oldpath,sizeof(oldname))||
		mm_copy_str_from_user(mm,newname,newpath,sizeof(newname)))return -EFAULT;
	if((r=syscall_file_dirfd_base(olddir,oldname,&base)))return -r;
	r=syscall_file_open(base,&source,oldname,FILE_PATH|((flags&AT_SYMLINK_FOLLOW)?0:FILE_NOFOLLOW));
	file_unref(base);
	if(r)return -r;
	r=syscall_file_path_parent(newdir,newname,&parent,&leaf);
	if(!r)r=file_link(source,parent,leaf);
	if(parent)file_unref(parent);
	file_unref(source);
	return r?-r:0;
}

static intn_t sys_inotify_init1(
	uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)flags;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_inotify_add_watch(
	uintn_t fd,uintn_t path,uintn_t mask,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)fd;(void)path;(void)mask;(void)a3;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_inotify_rm_watch(
	uintn_t fd,uintn_t wd,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)fd;(void)wd;(void)a2;(void)a3;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_name_to_handle_at(
	uintn_t dirfd,uintn_t path,uintn_t handle,uintn_t mount_id,
	uintn_t flags,uintn_t a5
){
	(void)dirfd;(void)path;(void)handle;(void)mount_id;(void)flags;(void)a5;
	return -EOPNOTSUPP;
}

static intn_t sys_open_by_handle_at(
	uintn_t mount_fd,uintn_t handle,uintn_t flags,uintn_t a3,
	uintn_t a4,uintn_t a5
){
	(void)mount_fd;(void)handle;(void)flags;(void)a3;(void)a4;(void)a5;
	return -EOPNOTSUPP;
}

REGISTER_SYSCALL(truncate,SYS_truncate,"truncate",sys_truncate);
REGISTER_SYSCALL(utimensat,SYS_utimensat,"utimensat",sys_utimensat);
REGISTER_SYSCALL(utimensat_time64,SYS_utimensat_time64,"utimensat_time64",sys_utimensat);
REGISTER_SYSCALL(renameat2,SYS_renameat2,"renameat2",sys_renameat2);
REGISTER_SYSCALL(statx,SYS_statx,"statx",sys_statx);
REGISTER_SYSCALL(sendfile,SYS_sendfile,"sendfile",sys_sendfile);
REGISTER_SYSCALL(splice,SYS_splice,"splice",sys_splice);
REGISTER_SYSCALL(tee,SYS_tee,"tee",sys_tee);
REGISTER_SYSCALL(vmsplice,SYS_vmsplice,"vmsplice",sys_vmsplice);
REGISTER_SYSCALL(copy_file_range,SYS_copy_file_range,"copy_file_range",sys_copy_file_range_check);
REGISTER_SYSCALL(close_range,SYS_close_range,"close_range",sys_close_range);
REGISTER_SYSCALL(syncfs,SYS_syncfs,"syncfs",sys_syncfs);
REGISTER_SYSCALL(sync_file_range,SYS_sync_file_range,"sync_file_range",sys_sync_file_range);
REGISTER_SYSCALL(fallocate,SYS_fallocate,"fallocate",sys_fallocate);
REGISTER_SYSCALL(flock,SYS_flock,"flock",sys_flock);
REGISTER_SYSCALL(linkat,SYS_linkat,"linkat",sys_linkat);
REGISTER_SYSCALL(inotify_init1,SYS_inotify_init1,"inotify_init1",sys_inotify_init1);
REGISTER_SYSCALL(inotify_add_watch,SYS_inotify_add_watch,"inotify_add_watch",sys_inotify_add_watch);
REGISTER_SYSCALL(inotify_rm_watch,SYS_inotify_rm_watch,"inotify_rm_watch",sys_inotify_rm_watch);
REGISTER_SYSCALL(name_to_handle_at,SYS_name_to_handle_at,"name_to_handle_at",sys_name_to_handle_at);
REGISTER_SYSCALL(open_by_handle_at,SYS_open_by_handle_at,"open_by_handle_at",sys_open_by_handle_at);
