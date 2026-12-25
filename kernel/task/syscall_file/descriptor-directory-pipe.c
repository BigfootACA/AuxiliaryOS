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
#include <kernel/fs/record-lock.h>
#include <kernel/ns/pid.h>
#include<kernel/mm/shmem.h>
#include"syscall-file-private.h"

// ---------------------------------------------------------------- position

// a directory position is the descriptor's, not the one in the file
static int seek_from_dir_pos(int fd,off_t*offset){
	struct fd_snapshot snapshot;
	int r=0;
	if(fd_snapshot_get(fd,&snapshot))return EBADF;
	if(snapshot.dir_pos>INT64_MAX||__builtin_add_overflow(*offset,(off_t)snapshot.dir_pos,offset))r=EOVERFLOW;
	fd_snapshot_put(&snapshot);
	return r;
}

static int seek_file(uintn_t fd,off_t offset,uintn_t whence,off_t*pos){
	int r;
	file*fo;
	if(!(fo=fd_get((int)fd)))return EBADF;
	if(fo->type==FILE_FOLDER&&whence==SEEK_CUR){
		if((r=seek_from_dir_pos((int)fd,&offset))){
			file_unref(fo);
			return r;
		}
		whence=SEEK_SET;
	}
	r=file_seek(fo,offset,(int)whence,pos);
	if(!r&&fo->type==FILE_FOLDER&&whence==SEEK_SET){
		if((uint64_t)*pos>SIZE_MAX)r=EOVERFLOW;
		else r=fd_dir_pos_set((int)fd,fo,(size_t)*pos);
	}
	file_unref(fo);
	return r;
}

static intn_t sys_lseek(uintn_t fd,uintn_t off,uintn_t whence,uintn_t a3,uintn_t a4,uintn_t a5){
	off_t pos=0;
	(void)a3;(void)a4;(void)a5;
	int r=seek_file(fd,(off_t)off,whence,&pos);
	return r==0?(intn_t)pos:-r;
}

static int truncate_file(uintn_t fd,uint64_t len){
	int r;
	file*fo;
	if(!(fo=fd_get((int)fd)))return EBADF;
	if(!has_bit(fo->flags,FILE_WRITE)){
		file_unref(fo);
		return EBADF;
	}
	r=file_truncate(fo,len);
	file_unref(fo);
	return r;
}

static intn_t sys_ftruncate(uintn_t fd,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)len<0)return -EINVAL;
	int r=truncate_file(fd,(uint64_t)len);
	return r==0?0:-r;
}

#if WORD_SIZE==4
static intn_t sys_llseek(uintn_t fd,uintn_t high,uintn_t low,uintn_t result,uintn_t whence,uintn_t a5){
	off_t pos;
	int r;
	(void)a5;
	if(!result)return -EFAULT;
	pos=(off_t)(((uint64_t)high<<32)|low);
	if((r=seek_file(fd,pos,whence,&pos))!=0)return -r;
	if(!syscall_file_mm()||mm_copy_to_user(syscall_file_mm(),result,&pos,sizeof(pos)))return -EFAULT;
	return 0;
}

static intn_t sys_ftruncate64(
	uintn_t fd,uintn_t pad,uintn_t low,uintn_t high,uintn_t a4,uintn_t a5
){
	uint64_t length=((uint64_t)high<<32)|low;
	int r;
	(void)pad;(void)a4;(void)a5;
	if(length>INT64_MAX)return -EINVAL;
	r=truncate_file(fd,length);
	return r==0?0:-r;
}
#endif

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

struct flock32 {
	int16_t type, whence;
	int32_t start, length, pid;
};

static intn_t sys_fcntl_lock(file*fo,int descriptor,int command,uintn_t arg,bool compat32){
	{
		struct flock lock;
		struct fd_snapshot snapshot={0};
		record_request request={0};
		bool get=command==F_GETLK||command==F_OFD_GETLK;
		bool wait=command==F_SETLKW||command==F_OFD_SETLKW;
		bool ofd=command==F_OFD_GETLK||command==F_OFD_SETLK||command==F_OFD_SETLKW;
		if(compat32){
			struct flock32 old;
			if(mm_copy_from_user(syscall_file_mm(),&old,arg,sizeof(old))){
				file_unref(fo);
				return -EFAULT;
			}
			lock=(struct flock){
				.l_type=old.type,.l_whence=old.whence,.l_start=old.start,
				.l_len=old.length,.l_pid=old.pid,
			};
		}else if(mm_copy_from_user(syscall_file_mm(),&lock,arg,sizeof(lock))){
			file_unref(fo);
			return -EFAULT;
		}
		if(lock.l_type!=F_RDLCK&&lock.l_type!=F_WRLCK&&lock.l_type!=F_UNLCK){
			file_unref(fo);
			return -EINVAL;
		}
		if(get&&!ofd&&lock.l_type==F_UNLCK){
			file_unref(fo);
			return -EINVAL;
		}
		if(ofd&&lock.l_pid){
			file_unref(fo);
			return -EINVAL;
		}
		if((fo->flags&FILE_PATH)||(!get&&lock.l_type==F_RDLCK&&!(fo->flags&FILE_READ))){
			file_unref(fo);
			return -EBADF;
		}
		if(!get&&lock.l_type==F_WRLCK&&!(fo->flags&FILE_WRITE)){
			file_unref(fo);
			return -EBADF;
		}
		int64_t start=0;
		if(lock.l_whence==SEEK_SET)
			start=lock.l_start;
		else if(lock.l_whence==SEEK_CUR){
			int err=file_get_pos_snapshot(fo,(off_t*)&start);
			if(err){
				file_unref(fo);
				return -err;
			}
			if(__builtin_add_overflow(start,lock.l_start,&start)){
				file_unref(fo);
				return -EOVERFLOW;
			}
		}else if(lock.l_whence==SEEK_END){
			size_t size;
			int err=file_get_size(fo,&size);
			if(err){
				file_unref(fo);
				return -err;
			}
#if WORD_SIZE == 8
			if(size>INT64_MAX){
				file_unref(fo);
				return -EOVERFLOW;
			}
#endif
			start=(int64_t)size;
			if(__builtin_add_overflow(start,lock.l_start,&start)){
				file_unref(fo);
				return -EOVERFLOW;
			}
		}else{
			file_unref(fo);
			return -EINVAL;
		}
		if(start<0){
			file_unref(fo);
			return -EINVAL;
		}
		int64_t end;
		if(lock.l_len==0)
			end=INT64_MAX;
		else if(lock.l_len>0){
			if(lock.l_len-1>INT64_MAX-start){
				file_unref(fo);
				return -EOVERFLOW;
			}
			end=start+lock.l_len-1;
		}else{
			int64_t old=start;
			if(__builtin_add_overflow(start,lock.l_len,&start)||start<0){
				file_unref(fo);
				return -EINVAL;
			}
			end=old-1;
		}
		request=(record_request){
			.type=lock.l_type,.start=start,.end=end,.ofd=ofd,
		};
		if(get){
			pid_namespace*ns=pid_ns_active_get(task_current());
			request.query_namespace=ns?ns->ns.instance:0;
			pid_ns_put(ns);
		}else if(!ofd){
			for(unsigned index=0;index<PID_NS_MAX;index++){
				struct task_pid_number*number=&task_current()->tgid_numbers[index];
				if(!number->ns)
					continue;
				request.pid_numbers[index].instance=number->ns->instance;
				request.pid_numbers[index].pid=number->nr;
			}
		}
		if(get){
			request.type=lock.l_type;
			int error=file_record_test(fo,task_current()->files,&request);
			if(error){
				file_unref(fo);
				return -error;
			}
			lock.l_type=request.type;
			if(request.type!=F_UNLCK){
				lock.l_whence=SEEK_SET;
				lock.l_start=request.start;
				lock.l_len=request.end==INT64_MAX?0:request.end-request.start+1;
				lock.l_pid=request.pid;
			}
			int result;
			if(compat32){
				if(lock.l_start>INT32_MAX||lock.l_start<INT32_MIN){
					file_unref(fo);
					return -EOVERFLOW;
				}
				if(lock.l_len>INT32_MAX)lock.l_len=INT32_MAX;
				struct flock32 old={
					.type=lock.l_type,.whence=lock.l_whence,.start=lock.l_start,
					.length=lock.l_len,.pid=lock.l_pid,
				};
				result=mm_copy_to_user(syscall_file_mm(),arg,&old,sizeof(old))?-EFAULT:0;
			}else
				result=mm_copy_to_user(syscall_file_mm(),arg,&lock,sizeof(lock))?-EFAULT:0;
			file_unref(fo);
			return result;
		}
		if(fd_snapshot_get(descriptor,&snapshot)){
			file_unref(fo);
			return -EBADF;
		}
		if(snapshot.file!=fo){
			fd_snapshot_put(&snapshot);
			file_unref(fo);
			return -EBADF;
		}
		int result=file_record_set(&snapshot,&request,wait);
		fd_snapshot_put(&snapshot);
		file_unref(fo);
		return result?-result:0;
	}
}

static intn_t sys_fcntl_common(uintn_t fd,uintn_t cmd,uintn_t arg,bool compat32){
	int r;
	int command=(int)(uint32_t)cmd;
	int descriptor=(int)(uint32_t)fd;
	file*fo=NULL;
	uint32_t flags;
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
		case F_GETLK:
		case F_OFD_GETLK:
		case F_SETLK:
		case F_SETLKW:
		case F_OFD_SETLK:
		case F_OFD_SETLKW:
			return sys_fcntl_lock(fo,descriptor,command,arg,compat32);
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

static intn_t sys_fcntl(uintn_t fd, uintn_t cmd, uintn_t arg, uintn_t a3, uintn_t a4, uintn_t a5)
{
	(void)a3;
	(void)a4;
	(void)a5;
	return sys_fcntl_common(fd, cmd, arg, false);
}

static intn_t sys_fcntl32(uintn_t fd, uintn_t cmd, uintn_t arg, uintn_t a3, uintn_t a4, uintn_t a5)
{
	(void)a3;
	(void)a4;
	(void)a5;
	if (cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW) {
		file *fo = fd_get((int)(uint32_t)fd);
		if (!fo)
			return -EBADF;
		file_unref(fo);
		return -EINVAL;
	}
	return sys_fcntl_common(fd, cmd, arg, true);
}

static intn_t sys_fcntl64(uintn_t fd, uintn_t cmd, uintn_t arg, uintn_t a3, uintn_t a4, uintn_t a5)
{
	(void)a3;
	(void)a4;
	(void)a5;
	if (cmd >= 12 && cmd <= 14)
		return sys_fcntl_common(fd, cmd - 7, arg, false);
	if (cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW)
		return sys_fcntl_common(fd, cmd, arg, false);
	return sys_fcntl_common(fd, cmd, arg, true);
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

#ifdef CONFIG_MM_SELFTEST
static void(*getdents_test_hook)(int fd);

void mm_getdents_test_set_hook(void(*hook)(int fd)){
	getdents_test_hook=hook;
}
#endif

static intn_t sys_getdents64(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	file*fo;
	file_dirent_info info;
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
		r=file_readdir_info(fo,pos,name,sizeof(name),&info);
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
		d->d_ino=info.ino;
		d->d_off=(int64_t)info.next;
		d->d_reclen=(uint16_t)reclen;
		d->d_type=info.type;
		memcpy(d->d_name,name,nlen);
		if(mm_copy_to_user(mm,buf+done,rec,reclen)!=0){
			result=done>0?(intn_t)done:-EFAULT;
			goto out;
		}
		done+=reclen;
		pos=info.next;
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
#if WORD_SIZE==4
REGISTER_SYSCALL_INTERNAL(llseek,SYS_compat_llseek,"llseek",sys_llseek);
REGISTER_SYSCALL_INTERNAL(ftruncate64,SYS_compat_ftruncate64,"ftruncate64",sys_ftruncate64);
#endif
REGISTER_SYSCALL(dup,SYS_dup,"dup",sys_dup);
REGISTER_SYSCALL(dup3,SYS_dup3,"dup3",sys_dup3);
REGISTER_SYSCALL(fcntl,SYS_fcntl,"fcntl",sys_fcntl);
REGISTER_SYSCALL_INTERNAL(fcntl32, SYS_compat_fcntl32, "fcntl32", sys_fcntl32);
REGISTER_SYSCALL_INTERNAL(fcntl64, SYS_compat_fcntl64, "fcntl64", sys_fcntl64);
REGISTER_SYSCALL_NORESTART(getdents64,SYS_getdents64,"getdents64",sys_getdents64);
REGISTER_SYSCALL(pipe2,SYS_pipe2,"pipe2",sys_pipe2);
