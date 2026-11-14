/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<kernel/task/perm.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/fs/pipe.h>
#include<kernel/mm/shmem.h>
#include"syscall-file-private.h"

// ---------------------------------------------------------------- position

static intn_t sys_lseek(uintn_t fd,uintn_t off,uintn_t whence,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	off_t pos=0;
	(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_seek(fo,(off_t)off,(int)whence,&pos);
	if(!r&&fo->type==FILE_FOLDER&&whence==SEEK_SET){
		if((uint64_t)pos>SIZE_MAX)r=EOVERFLOW;
		else r=fd_dir_pos_set((int)fd,fo,(size_t)pos);
	}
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
	if(!(fo=fd_get_inflight((int)(uint32_t)fd)))return -EBADF;
	// the new descriptor shares the description, so it shares the position
	r=fd_install(fo,0,0);
	file_fd_unref(fo);
	if(r<0)file_unref(fo);
	return r;
}

static intn_t sys_dup3(uintn_t old,uintn_t new,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	int oldfd=(int)(uint32_t)old,newfd=(int)(uint32_t)new;
	unsigned int iflags=(unsigned int)(uint32_t)flags;
	file*fo;
	(void)a3;(void)a4;(void)a5;
	if(unlikely(iflags&~O_CLOEXEC))return -EINVAL;
	// unlike dup2, dup3 refuses the no-op rather than silently succeeding
	if(oldfd==newfd)return -EINVAL;
	// no further than RLIMIT_NOFILE, as a descriptor opened any other way
	if(newfd<0||newfd>=fd_limit())return -EBADF;
	if(!(fo=fd_get_inflight(oldfd)))return -EBADF;
	r=fd_install_at(
		newfd,fo,has_bit(iflags,O_CLOEXEC)?FD_CLOEXEC:0
	);
	file_fd_unref(fo);
	if(r<0)file_unref(fo);
	return r;
}

static intn_t sys_fcntl(uintn_t fd,uintn_t cmd,uintn_t arg,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	int command=(int)(uint32_t)cmd;
	int descriptor=(int)(uint32_t)fd;
	file*fo=NULL;
	uint32_t flags;
	(void)a3;(void)a4;(void)a5;
	if(command==F_DUPFD||command==F_DUPFD_CLOEXEC){
		int minimum=(int)(uint32_t)arg;
		if(!(fo=fd_get_inflight(descriptor)))return -EBADF;
		if(minimum<0||minimum>=FD_MAX)r=-EINVAL;
		else r=fd_install(
			fo,minimum,command==F_DUPFD_CLOEXEC?FD_CLOEXEC:0
		);
		file_fd_unref(fo);
		if(r<0)file_unref(fo);
		return r;
	}
	if(command!=F_GETFD&&command!=F_SETFD&&!(fo=fd_get(descriptor)))return -EBADF;
	switch(command){
		case F_GETFD:
			r=fd_get_flags(descriptor,&flags);
			return r?-r:(intn_t)(flags&FD_CLOEXEC);
		case F_SETFD:
			r=fd_update_flags(descriptor,FD_CLOEXEC,arg&FD_CLOEXEC);
			return r?-r:0;
		case F_GETFL:
			r=(int)syscall_file_to_oflags(fo->flags);
			file_unref(fo);
			return r;
		case F_SETFL:
			if((arg&O_DIRECT)&&!file_can_direct(fo)){
				file_unref(fo);
				return -EINVAL;
			}
			if((arg&O_NOATIME)&&!has_bit(fo->flags,FILE_NOATIME)){
				r=file_noatime_permission(fo);
				if(r){file_unref(fo);return -r;}
			}
			/*
			 * Only the status flags can be changed after the fact.
			 * The access mode is fixed at open time, and letting
			 * fcntl widen it would be a way around the mode check.
			 */
			fo->flags&=~FILE_SETFL;
			fo->flags|=syscall_file_oflags_to_file(arg)&FILE_SETFL;
			file_unref(fo);
			return 0;
		// a memfd's seals; any other file has none to take, as on Linux
		case F_ADD_SEALS:
			r=shmem_add_seals(fo,(unsigned)arg);
			file_unref(fo);
			return -r;
		case F_GET_SEALS:{
			unsigned seals=0;
			r=shmem_get_seals(fo,&seals);
			file_unref(fo);
			return r?-r:(intn_t)seals;
		}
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
#define DT_FIFO    1
#define DT_REG     8
#define DT_LNK     10

#ifdef CONFIG_MM_SELFTEST
static void(*getdents_test_hook)(int fd);

void mm_getdents_test_set_hook(void(*hook)(int fd)){
	getdents_test_hook=hook;
}
#endif

static uint8_t file_dtype(file_type type){
	switch(type){
		case FILE_PIPE:return DT_FIFO;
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
	struct fd_snapshot snapshot={0};
	size_t done=0,reclen,pos;
	char name[FILE_NAME_MAX];
	char rec[sizeof(struct linux_dirent64)+FILE_NAME_MAX+8];
	struct linux_dirent64*d=(struct linux_dirent64*)rec;
	intn_t result;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(fd_snapshot_get((int)fd,&snapshot))return -EBADF;
	fo=snapshot.file;
	if(fo->type!=FILE_FOLDER){
		result=-ENOTDIR;
		goto out;
	}
#ifdef CONFIG_MM_SELFTEST
	if(getdents_test_hook)getdents_test_hook((int)fd);
#endif
	/*
	 * The cursor lives in the descriptor rather than the description. "/"
	 * and any path ending in "." or ".." resolve to an object other
	 * processes are also holding, so a cursor kept there would be shared
	 * between unrelated readers.
	 */
	/*
	 * Read permission, checked when it was opened for reading, as Linux
	 * checks it; one named with O_PATH, or that came some other way, is
	 * asked of whoever lists. The flags of the object say nothing of this
	 * open: "." and "/" resolve to one others hold too.
	 */
	if(!(snapshot.flags&FD_LISTABLE)&&(r=file_permission(fo,PERM_READ))){
		result=-r;
		goto out;
	}
	pos=snapshot.dir_pos;
	for(;;){
		size_t nlen;
		r=file_readdir(fo,pos,name,sizeof(name));
		if(r==ENOENT)break;
		if(r){
			result=done?(intn_t)done:-r;
			goto out;
		}
		nlen=strlen(name);
		reclen=round_up(sizeof(struct linux_dirent64)+nlen+1,8);
		if(done+reclen>len){
			// nothing fitted at all, so the buffer is simply too small
			if(done==0){
				result=-EINVAL;
				goto out;
			}
			break;
		}
		memzero(rec,reclen);
		d->d_ino=pos+1;
		d->d_off=(int64_t)(pos+1);
		d->d_reclen=(uint16_t)reclen;
		d->d_type=DT_UNKNOWN;
		// the only way to learn the type is to open it, so do that
		if(file_open_retry(fo,&child,name,FILE_PATH|FILE_NOFOLLOW)==0){
			d->d_type=file_dtype(child->type);
			d->d_ino=child->ino;
			file_unref(child),child=NULL;
		}
		memcpy(d->d_name,name,nlen);
		if(mm_copy_to_user(mm,buf+done,rec,reclen)!=0){
			result=done>0?(intn_t)done:-EFAULT;
			goto out;
		}
		done+=reclen;
		pos++;
		if(fd_snapshot_set_dir_pos(&snapshot,pos)!=0)break;
	}
	result=(intn_t)done;
out:
	fd_snapshot_put(&snapshot);
	return result;
}

// ---------------------------------------------------------------- pipes

static intn_t sys_pipe2(uintn_t fds,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r,out[2];
	unsigned int pipe_flags=(unsigned int)(uint32_t)flags;
	mm_struct*mm;
	file*rd=NULL,*wr=NULL;
	uint32_t fdflags=has_bit(pipe_flags,O_CLOEXEC)?FD_CLOEXEC:0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(unlikely(pipe_flags&~(O_CLOEXEC|O_NONBLOCK)))return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if((r=pipe_create(
		&rd,&wr,has_bit(pipe_flags,O_NONBLOCK)?FILE_NONBLOCK:0
	))!=0)
		return -r;
	if((out[0]=fd_reserve(0))<0){
		file_unref(rd);
		file_unref(wr);
		return out[0];
	}
	if((out[1]=fd_reserve(0))<0){
		fd_unreserve(out[0]);
		file_unref(wr);
		file_unref(rd);
		return out[1];
	}
	if(mm_copy_to_user(mm,fds,out,sizeof(out))!=0){
		fd_unreserve(out[0]);
		fd_unreserve(out[1]);
		file_unref(rd);
		file_unref(wr);
		return -EFAULT;
	}
	if(unlikely((r=fd_install_reserved_pair(
		out[0],rd,fdflags,out[1],wr,fdflags
	))<0)){
		fd_unreserve(out[0]);
		fd_unreserve(out[1]);
		file_unref(rd);
		file_unref(wr);
		return r;
	}
	return 0;
}

// ---------------------------------------------------------------- table

REGISTER_SYSCALL(lseek,SYS_lseek,"lseek",sys_lseek);
REGISTER_SYSCALL(ftruncate,SYS_ftruncate,"ftruncate",sys_ftruncate);
REGISTER_SYSCALL(dup,SYS_dup,"dup",sys_dup);
REGISTER_SYSCALL(dup3,SYS_dup3,"dup3",sys_dup3);
REGISTER_SYSCALL(fcntl,SYS_fcntl,"fcntl",sys_fcntl);
REGISTER_SYSCALL_NORESTART(getdents64,SYS_getdents64,"getdents64",sys_getdents64);
REGISTER_SYSCALL(pipe2,SYS_pipe2,"pipe2",sys_pipe2);
