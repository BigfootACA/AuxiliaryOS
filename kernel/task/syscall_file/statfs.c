/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/metadata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/security/security.h>
#include"syscall-file-private.h"

int syscall_file_stat(file*fo,struct stat*status){
	file_times times;
	file_metadata metadata;
	file_perm perm;
	uint64_t size=0;
	int r;
	if(unlikely(!fo||!status))RET(EINVAL);
	if((r=security_inode_getattr(fo)))return r;
	memzero(status,sizeof(*status));
	if((r=file_get_perm(fo,&perm)))return r;
	if((fo->type==FILE_NORMAL||fo->type==FILE_SYMLINK)&&file_get_size64(fo,&size)!=0)size=0;
	/* A filesystem that keeps no timestamps still reports zeroes. */
	if(file_get_times(fo,&times)==0){
		status->st_atime=times.access;
		status->st_atime_nsec=times.access_nsec;
		status->st_mtime=times.modify;
		status->st_mtime_nsec=times.modify_nsec;
		status->st_ctime=times.change;
		status->st_ctime_nsec=times.change_nsec;
	}
	status->st_dev=fo->fs?fo->fs->dev:0;
	status->st_ino=fo->ino;
	// the owner and mode as they are now, not as when fo was opened
	status->st_mode=(uint32_t)((file_get_mode(fo)&S_IFMT)|(perm.mode&07777));
	status->st_uid=perm.uid;
	status->st_gid=perm.gid;
	file_perm_fini(&perm);
	status->st_nlink=1;
	if(fo->fs&&fo->fs->drv&&fo->fs->drv->fs_get_nlink){
		unsigned links;
		if(!(r=fo->fs->drv->fs_get_nlink(fo,&links)))status->st_nlink=links;
		else return r;
	}
	status->st_rdev=fo->rdev;
	status->st_size=(int64_t)size;
	status->st_blksize=PAGE_SIZE;
	{
		uint64_t blocks=(uint64_t)size/512U+!!((uint64_t)size%512U);
		if(file_get_metadata_raw(fo,&metadata)==0&&
		   metadata.fields&FILE_METADATA_ALLOCATION)
			blocks=metadata.allocated_size/512U+
				!!(metadata.allocated_size%512U);
		status->st_blocks=blocks>INT64_MAX?INT64_MAX:(int64_t)blocks;
	}
	return 0;
}

intn_t syscall_file_statfs_copy(file*fo,uintn_t user){
	int r;
	struct statfs status;
	mm_struct*mm=syscall_file_mm();
	if(!mm||!user)return -EFAULT;
	if((r=file_statfs(fo,&status))!=0)return -r;
	return mm_copy_to_user(mm,user,&status,sizeof(status))==0?0:-EFAULT;
}

static intn_t sys_statfs(uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	uintn_t statbuf;
	char name[FILE_PATH_MAX];
	file*base=NULL,*fo=NULL;
	mm_struct*mm=syscall_file_mm();
	(void)a3;(void)a4;(void)a5;
#if WORD_SIZE==4
	if(a1!=sizeof(struct statfs)&&a1!=sizeof(struct statfs)+4)return -EINVAL;
	statbuf=a2;
#else
	statbuf=a1;
	(void)a2;
#endif
	if(!mm||!path)return -EFAULT;
	if((r=mm_copy_str_from_user(mm,name,path,sizeof(name)))!=0)return -r;
	if((r=syscall_file_dirfd_base(AT_FDCWD,name,&base))!=0)return -r;
	r=syscall_file_open(base,&fo,name,FILE_PATH);
	file_unref(base);
	if(r!=0)return -r;
	r=(int)syscall_file_statfs_copy(fo,statbuf);
	file_unref(fo);
	return r;
}

static intn_t sys_fstatfs(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	intn_t r;
	uintn_t statbuf;
	file*fo;
	(void)a3;(void)a4;(void)a5;
#if WORD_SIZE==4
	if(a1!=sizeof(struct statfs)&&a1!=sizeof(struct statfs)+4)return -EINVAL;
	statbuf=a2;
#else
	statbuf=a1;
	(void)a2;
#endif
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=syscall_file_statfs_copy(fo,statbuf);
	file_unref(fo);
	return r;
}

REGISTER_SYSCALL(statfs,SYS_statfs,"statfs",sys_statfs);
REGISTER_SYSCALL(fstatfs,SYS_fstatfs,"fstatfs",sys_fstatfs);
