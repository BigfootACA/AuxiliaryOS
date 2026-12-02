/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<termios.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/fs/pipe.h>
#include"arm-stat.h"
#include"syscall-file-private.h"

#define MNT_UNIQUE_ID_OFFSET (ULL(1)<<31)
#define STATMOUNT_SUPPORTED_LOCAL ( \
	STATMOUNT_SB_BASIC|STATMOUNT_MNT_BASIC|STATMOUNT_MNT_ROOT| \
	STATMOUNT_MNT_POINT|STATMOUNT_FS_TYPE|STATMOUNT_MNT_OPTS| \
	STATMOUNT_SB_SOURCE| \
	STATMOUNT_SUPPORTED_MASK \
)
#define STATMOUNT_STRING_REQ_LOCAL ( \
	STATMOUNT_MNT_ROOT|STATMOUNT_MNT_POINT|STATMOUNT_FS_TYPE| \
	STATMOUNT_MNT_OPTS|STATMOUNT_FS_SUBTYPE|STATMOUNT_SB_SOURCE| \
	STATMOUNT_OPT_ARRAY|STATMOUNT_OPT_SEC_ARRAY|STATMOUNT_MNT_UIDMAP| \
	STATMOUNT_MNT_GIDMAP \
)

static int mount_req_copy(
	mm_struct*mm,uintn_t user,struct mnt_id_req*out
){
	uint32_t usize;
	size_t off,take,i;
	uint8_t extra[64];
	if(unlikely(!mm||!user||!out))RET(EFAULT);
	if(mm_copy_from_user(mm,&usize,user,sizeof(usize))!=0)RET(EFAULT);
	if(usize>MNT_ID_REQ_SIZE_VER1&&usize>PAGE_SIZE)RET(E2BIG);
	if(usize<MNT_ID_REQ_SIZE_VER0)RET(EINVAL);
	memzero(out,sizeof(*out));
	if(mm_copy_from_user(
		mm,out,user,MIN((size_t)usize,sizeof(*out))
	)!=0)RET(EFAULT);
	for(off=sizeof(*out);off<usize;off+=take){
		take=MIN((size_t)usize-off,sizeof(extra));
		if(mm_copy_from_user(mm,extra,user+off,take)!=0)RET(EFAULT);
		for(i=0;i<take;i++)if(extra[i])RET(E2BIG);
	}
	return 0;
}

static int mount_records_get(
	filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*records=NULL;
	size_t initial,written,total;
	int r;
	unsigned attempt;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		if(unlikely((r=filesystem_mount_snapshot(
			NULL,0,&written,&initial
		))!=0))RET(r);
		if(initial>SIZE_MAX/sizeof(*records))RET(EOVERFLOW);
		if(initial&&unlikely(!(records=zalloc(initial*sizeof(*records)))))
			RET(ENOMEM);
		r=filesystem_mount_snapshot(records,initial,&written,&total);
		if(unlikely(r!=0)){
			if(records)free(records);
			RET(r);
		}
		if(total<=initial){
			*out=records,*count=written;
			return 0;
		}
		if(records)free(records),records=NULL;
	}
	RET(EAGAIN);
}

static intn_t sys_sync(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	(void)filesystem_sync_all();
	/* Linux sync(2) does not report writeback errors to its caller. */
	return 0;
}

static intn_t sys_fsync(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_sync(fo);
	file_unref(fo);
	return r==0?0:-r;
}

static intn_t sys_fdatasync(
	uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	fo=fd_get((int)fd);
	if(!fo)return -EBADF;
	r=file_fsync(fo,0,INT64_MAX,true);
	file_unref(fo);
	return r?-r:0;
}

static bool mount_record_contains(
	const filesystem_mount_record*parent,
	const filesystem_mount_record*child
){
	size_t len;
	if(unlikely(!parent||!child))return false;
	len=strlen(parent->target);
	if(!len||strncmp(parent->target,child->target,len))return false;
	if(len==1&&parent->target[0]=='/')return child->target[0]=='/';
	return child->target[len]==0||child->target[len]=='/';
}

static uint64_t mount_attr_from_flags(uint64_t flags){
	uint64_t attr=0;
	if(flags&MS_RDONLY)attr|=MOUNT_ATTR_RDONLY;
	if(flags&MS_NOSUID)attr|=MOUNT_ATTR_NOSUID;
	if(flags&MS_NODEV)attr|=MOUNT_ATTR_NODEV;
	if(flags&MS_NOEXEC)attr|=MOUNT_ATTR_NOEXEC;
	if(flags&MS_NOATIME)attr|=MOUNT_ATTR_NOATIME;
	else if(flags&MS_STRICTATIME)attr|=MOUNT_ATTR_STRICTATIME;
	if(flags&MS_NODIRATIME)attr|=MOUNT_ATTR_NODIRATIME;
	if(flags&MS_NOSYMFOLLOW)attr|=MOUNT_ATTR_NOSYMFOLLOW;
	return attr;
}

static int statmount_string_add(
	struct statmount*st,char*strings,size_t*used,size_t bufsize,
	uint64_t mask,const char*value,uint32_t*offset
){
	size_t len;
	if(unlikely(!st||!strings||!used||!value||!offset))RET(EINVAL);
	if(!*used)strings[(*used)++]=0;
	len=strlen(value)+1;
	if(sizeof(*st)+*used+len>bufsize)RET(EOVERFLOW);
	*offset=(uint32_t)*used;
	memcpy(strings+*used,value,len);
	*used+=len;
	st->mask|=mask;
	return 0;
}

static intn_t sys_statmount(
	uintn_t request,uintn_t buffer,uintn_t bufsize,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	struct mnt_id_req req;
	struct statmount st;
	filesystem_mount_record*records=NULL,*record=NULL;
	char*strings=NULL;
	size_t count=0,i,used=0,copy;
	uint64_t wanted;
	int r=0;
	mm_struct*mm=syscall_file_mm();
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~STATMOUNT_BY_FD)return -EINVAL;
	if(unlikely((r=mount_req_copy(mm,request,&req))!=0))return -r;
	if(flags&STATMOUNT_BY_FD){
		if(req.mnt_id||req.mnt_ns_id)return -EINVAL;
		return -EOPNOTSUPP;
	}
	if(req.mnt_ns_fd&&req.mnt_ns_id)return -EINVAL;
	if(req.mnt_id<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(req.mnt_ns_fd||req.mnt_ns_id)return -EOPNOTSUPP;
	if(bufsize&&!syscall_file_user_write_range(mm,buffer,(size_t)bufsize))return -EFAULT;
	if(unlikely((r=mount_records_get(&records,&count))!=0))return -r;
	for(i=0;i<count;i++)if(records[i].mount_id==req.mnt_id){
		record=&records[i];
		break;
	}
	if(!record){
		r=ENOENT;
		goto done;
	}
	memzero(&st,sizeof(st));
	wanted=req.param;
	if(wanted&STATMOUNT_STRING_REQ_LOCAL){
		if(bufsize<=sizeof(st)){
			r=EOVERFLOW;
			goto done;
		}
		if(unlikely(!(strings=zalloc(1+3*FILE_PATH_MAX+2*FILE_NAME_MAX)))){
			r=ENOMEM;goto done;
		}
		/* Offset zero always names an empty string, even if no field is emitted. */
		strings[0]=0,used=1;
	}
	if(wanted&STATMOUNT_SB_BASIC){
		st.mask|=STATMOUNT_SB_BASIC;
		st.sb_dev_major=major(record->dev);
		st.sb_dev_minor=minor(record->dev);
		st.sb_magic=record->magic;
		st.sb_flags=(uint32_t)(record->flags&(
			MS_RDONLY|MS_SYNCHRONOUS|MS_DIRSYNC|MS_LAZYTIME
		));
	}
	if(wanted&STATMOUNT_MNT_BASIC){
		st.mask|=STATMOUNT_MNT_BASIC;
		st.mnt_id=record->mount_id;
		st.mnt_parent_id=record->parent_id;
		st.mnt_id_old=(uint32_t)(record->mount_id-MNT_UNIQUE_ID_OFFSET);
		st.mnt_parent_id_old=(uint32_t)(record->parent_id-MNT_UNIQUE_ID_OFFSET);
		st.mnt_attr=mount_attr_from_flags(record->flags);
		st.mnt_propagation=MS_PRIVATE;
	}
	if(wanted&STATMOUNT_SUPPORTED_MASK){
		st.mask|=STATMOUNT_SUPPORTED_MASK;
		st.supported_mask=STATMOUNT_SUPPORTED_LOCAL;
	}
	if(wanted&(
		STATMOUNT_FS_TYPE|STATMOUNT_MNT_ROOT|
		STATMOUNT_MNT_POINT|STATMOUNT_MNT_OPTS|STATMOUNT_SB_SOURCE
	)){
		if((wanted&STATMOUNT_FS_TYPE)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_FS_TYPE,
			record->type,&st.fs_type
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_ROOT)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_MNT_ROOT,
			"/",&st.mnt_root
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_POINT)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_MNT_POINT,
			record->target,&st.mnt_point
		))!=0))goto done;
		if((wanted&STATMOUNT_MNT_OPTS)&&record->options[0]){
			r=statmount_string_add(
				&st,strings,&used,bufsize,STATMOUNT_MNT_OPTS,
				record->options,&st.mnt_opts
			);
			if(unlikely(r!=0))goto done;
		}
		if((wanted&STATMOUNT_SB_SOURCE)&&unlikely((r=statmount_string_add(
			&st,strings,&used,bufsize,STATMOUNT_SB_SOURCE,
			record->source,&st.sb_source
		))!=0))goto done;
	}
	copy=MIN((size_t)bufsize,sizeof(st));
	if(copy>UINT32_MAX-used){
		r=EOVERFLOW;
		goto done;
	}
	st.size=(uint32_t)(copy+used);
	if(used&&mm_copy_to_user(mm,buffer+sizeof(st),strings,used)!=0){
		r=EFAULT;goto done;
	}
	if(copy&&mm_copy_to_user(mm,buffer,&st,copy)!=0)r=EFAULT;
done:
	if(strings)free(strings);
	if(records)free(records);
	return r==0?0:-r;
}

static intn_t sys_listmount(
	uintn_t request,uintn_t buffer,uintn_t nr_ids,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	struct mnt_id_req req;
	filesystem_mount_record*records=NULL,*parent=NULL;
	uint64_t*ids=NULL;
	size_t count=0,cap,used=0,i;
	bool reverse=has_bit(flags,LISTMOUNT_REVERSE);
	int r;
	mm_struct*mm=syscall_file_mm();
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~LISTMOUNT_REVERSE)return -EINVAL;
	if(nr_ids>1000000)return -EOVERFLOW;
	if(nr_ids>SIZE_MAX/sizeof(*ids))return -EOVERFLOW;
	if(nr_ids&&!syscall_file_user_write_range(
		mm,buffer,(size_t)nr_ids*sizeof(*ids)
	))return -EFAULT;
	if(unlikely((r=mount_req_copy(mm,request,&req))!=0))return -r;
	if(req.mnt_ns_fd&&req.mnt_ns_id)return -EINVAL;
	if(req.mnt_id!=LSMT_ROOT&&req.mnt_id<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(req.mnt_ns_fd||req.mnt_ns_id)return -EOPNOTSUPP;
	if(req.param&&req.param<=MNT_UNIQUE_ID_OFFSET)return -EINVAL;
	if(unlikely((r=mount_records_get(&records,&count))!=0))return -r;
	if(req.mnt_id!=LSMT_ROOT){
		for(i=0;i<count;i++)if(records[i].mount_id==req.mnt_id){
			parent=&records[i];
			break;
		}
		if(!parent){
			r=ENOENT;
			goto done;
		}
	}
	cap=MIN((size_t)nr_ids,count);
	if(cap&&unlikely(!(ids=malloc(cap*sizeof(*ids))))){
		r=ENOMEM;
		goto done;
	}
	if(reverse){
		for(i=count;i-->0&&used<cap;){
			filesystem_mount_record*entry=&records[i];
			if(req.param&&entry->mount_id>=req.param)continue;
			if(parent&&(entry==parent||!mount_record_contains(parent,entry)))continue;
			ids[used++]=entry->mount_id;
		}
	}else for(i=0;i<count&&used<cap;i++){
		filesystem_mount_record*entry=&records[i];
		if(req.param&&entry->mount_id<=req.param)continue;
		if(parent&&(entry==parent||!mount_record_contains(parent,entry)))continue;
		ids[used++]=entry->mount_id;
	}
	if(used&&mm_copy_to_user(mm,buffer,ids,used*sizeof(*ids))!=0){
		r=EFAULT;
		goto done;
	}
	r=0;
done:
	if(ids)free(ids);
	if(records)free(records);
	return r==0?(intn_t)used:-r;
}

static intn_t sys_fstat(uintn_t fd,uintn_t statbuf,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	file*fo;
	struct stat st;
	mm_struct*mm;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=syscall_file_stat(fo,&st);
	file_unref(fo);
	if(r!=0)return -r;
	return mm_copy_to_user(mm,statbuf,&st,sizeof(st))==0?0:-EFAULT;
}

static int fstatat_path(uintn_t dirfd,uintn_t path,uintn_t flags,struct stat*st){
	int r;
	file*fo;
	if((r=syscall_file_path(dirfd,path,flags,&fo))!=0)return r;
	r=syscall_file_stat(fo,st);
	file_unref(fo);
	return r;
}

static bool fstatat_flags_allowed(uintn_t flags){
	return !(flags&~(uintn_t)(AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH|
		AT_NO_AUTOMOUNT));
}

static intn_t sys_newfstatat(uintn_t dirfd,uintn_t path,uintn_t statbuf,uintn_t flags,uintn_t a4,uintn_t a5){
	int r;
	struct stat st;
	mm_struct*mm;
	(void)a4;(void)a5;
	if(!fstatat_flags_allowed(flags))return -EINVAL;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if((r=fstatat_path(dirfd,path,flags,&st))!=0)return -r;
	return mm_copy_to_user(mm,statbuf,&st,sizeof(st))==0?0:-EFAULT;
}

static intn_t sys_arm_fstatat64(uintn_t dirfd,uintn_t path,uintn_t statbuf,uintn_t flags,uintn_t a4,uintn_t a5){
	struct stat st;
	struct arm_stat64 compat;
	mm_struct*mm=syscall_file_mm();
	int r;
	(void)a4;(void)a5;
	if(!fstatat_flags_allowed(flags))return -EINVAL;
	if(!mm)return -EFAULT;
	if((r=fstatat_path(dirfd,path,flags,&st))!=0)return -r;
	compat=(struct arm_stat64){
		.dev=st.st_dev,.ino32=st.st_ino,.mode=st.st_mode,.nlink=st.st_nlink,
		.uid=st.st_uid,.gid=st.st_gid,.rdev=st.st_rdev,.size=st.st_size,
		.blksize=st.st_blksize,.blocks=st.st_blocks,.atime=st.st_atime,
		.atime_nsec=st.st_atime_nsec,.mtime=st.st_mtime,.mtime_nsec=st.st_mtime_nsec,
		.ctime=st.st_ctime,.ctime_nsec=st.st_ctime_nsec,.ino=st.st_ino,
	};
	return mm_copy_to_user(mm,statbuf,&compat,sizeof(compat))==0?0:-EFAULT;
}

REGISTER_SYSCALL_INTERNAL(arm_fstatat64,SYS_compat_arm_fstatat64,"fstatat64",sys_arm_fstatat64);

static intn_t sys_ioctl(uintn_t fd,uintn_t action,uintn_t value,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	intn_t result=0;
	file*fo;
	mm_struct*mm;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_file_mm()))return -EFAULT;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_ioctl(fo,action,value,mm,&result);
	file_unref(fo);
	return r==0?result:-r;
}

static intn_t sys_close(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	r=fd_close((int)fd);
	return r==0?0:-r;
}

REGISTER_SYSCALL(sync,SYS_sync,"sync",sys_sync);
REGISTER_SYSCALL(fsync,SYS_fsync,"fsync",sys_fsync);
REGISTER_SYSCALL(fdatasync,SYS_fdatasync,"fdatasync",sys_fdatasync);
REGISTER_SYSCALL(statmount,SYS_statmount,"statmount",sys_statmount);
REGISTER_SYSCALL(listmount,SYS_listmount,"listmount",sys_listmount);
REGISTER_SYSCALL(fstat,SYS_fstat,"fstat",sys_fstat);
REGISTER_SYSCALL(newfstatat,SYS_newfstatat,"newfstatat",sys_newfstatat);
REGISTER_SYSCALL(ioctl,SYS_ioctl,"ioctl",sys_ioctl);
REGISTER_SYSCALL(close,SYS_close,"close",sys_close);
