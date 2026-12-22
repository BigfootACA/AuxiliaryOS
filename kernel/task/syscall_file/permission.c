/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Owners, permissions and access control lists: chmod, chown, access,
 * umask and the extended attributes that hold a file's access lists.
 * The rules themselves are the filesystem core's, kernel/fs/core/perm.c.
 */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<sys/stat.h>
#include<sys/xattr.h>
#include<kernel/security/security.h>
#include<linux/posix_acl_xattr.h>
#include<context.h>
#include"../task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>
#include<kernel/fs/perm.h>
#include<kernel/ns/file-cap.h>
#include"syscall-file-private.h"

/*
 * What a path names, relative to dirfd, its final link followed unless
 * AT_SYMLINK_NOFOLLOW; an empty path with AT_EMPTY_PATH is dirfd itself.
 */
int syscall_file_path(uintn_t dirfd,uintn_t upath,uintn_t flags,file**out){
	char name[FILE_PATH_MAX];
	mm_struct*mm=syscall_file_mm();
	file*base=NULL;
	task*t;
	int r;
	*out=NULL;
	if(!mm||!upath)return EFAULT;
	if(mm_copy_str_from_user(mm,name,upath,sizeof(name))!=0)return EFAULT;
	if(!name[0]){
		if(!(flags&AT_EMPTY_PATH))return ENOENT;
		if((intn_t)dirfd!=AT_FDCWD)return (*out=fd_get((int)dirfd))?0:EBADF;
		t=task_current();
		return (*out=task_get_cwd(t))?0:ENOENT;
	}
	if((r=syscall_file_dirfd_base(dirfd,name,&base)))return r;
	r=syscall_file_open(base,out,name,FILE_PATH|((flags&AT_SYMLINK_NOFOLLOW)?FILE_NOFOLLOW:0));
	file_unref(base);
	return r;
}

static intn_t chmod_at(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t flags){
	file*fo;
	int r;
	if(flags&~(uintn_t)(AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH))return -EINVAL;
	if((r=syscall_file_path(dirfd,path,flags,&fo)))return -r;
	// a link has no mode of its own to change
	if(fo->type==FILE_SYMLINK)r=EOPNOTSUPP;
	else r=file_chmod(fo,(mode_t)mode&07777);
	file_unref(fo);
	return -r;
}

static intn_t sys_fchmodat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return chmod_at(dirfd,path,mode,0);
}

static intn_t sys_fchmodat2(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t flags,uintn_t a4,uintn_t a5){
	(void)a4;(void)a5;
	return chmod_at(dirfd,path,mode,flags);
}

static intn_t sys_fchmod(uintn_t fd,uintn_t mode,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	file*fo;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_chmod(fo,(mode_t)mode&07777);
	file_unref(fo);
	return -r;
}

static intn_t sys_fchownat(uintn_t dirfd,uintn_t path,uintn_t uid,uintn_t gid,uintn_t flags,uintn_t a5){
	file*fo;
	int r;
	(void)a5;
	if(flags&~(uintn_t)(AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH))return -EINVAL;
	if((r=syscall_file_path(dirfd,path,flags,&fo)))return -r;
	r=file_chown(fo,(uid_t)uid,(gid_t)gid);
	file_unref(fo);
	return -r;
}

static intn_t sys_fchown(uintn_t fd,uintn_t uid,uintn_t gid,uintn_t a3,uintn_t a4,uintn_t a5){
	file*fo;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	r=file_chown(fo,(uid_t)uid,(gid_t)gid);
	file_unref(fo);
	return -r;
}

/*
 * access(2): with the real ids unless AT_EACCESS, the path looked up with
 * them too, as Linux does by putting them in place for the call.
 */
static intn_t access_at(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t flags){
	task*t=task_current();
	uint32_t want=0;
	uid_t euid;
	gid_t egid;
	uint64_t caps;
	perm_cred override;
	bool swapped=false;
	file*fo;
	int r;
	if(mode&~(uintn_t)(R_OK|W_OK|X_OK))return -EINVAL;
	if(flags&~(uintn_t)(AT_EACCESS|AT_SYMLINK_NOFOLLOW|AT_EMPTY_PATH))return -EINVAL;
	if(!t)return -ESRCH;
	euid=t->euid;
	egid=t->egid;
	caps=t->cap_effective;
	if(!(flags&AT_EACCESS)){
		perm_cred_current(&override);
		override.uid=t->uid;
		override.gid=t->gid;
		if(!(t->securebits&SECBIT_NO_SETUID_FIXUP))
			override.caps=t->uid?0:t->cap_permitted;
		sched_lock_acquire();
		t->euid=t->uid;
		t->egid=t->gid;
		/* The task's own set changes with the override, as in Linux: checks on the task must not see more. */
		if(!(t->securebits&SECBIT_NO_SETUID_FIXUP))t->cap_effective=t->uid?0:t->cap_permitted;
		t->perm_override=&override;
		t->generation++;
		swapped=true;
		sched_lock_release();
	}
	if(!(r=syscall_file_path(dirfd,path,flags&~(uintn_t)AT_EACCESS,&fo))){
		if(mode&R_OK)want|=PERM_READ;
		if(mode&W_OK)want|=PERM_WRITE;
		if(mode&X_OK)want|=PERM_EXEC|PERM_RUN;
		if((mode&W_OK)&&(file_mount_flags(fo)&MS_RDONLY)&&(fo->type==FILE_NORMAL||fo->type==FILE_FOLDER))r=EROFS;
		else if((mode&X_OK)&&fo->type==FILE_NORMAL&&(file_mount_flags(fo)&MS_NOEXEC))r=EACCES;
		else{
			r = file_permission(fo, want | PERM_ACCESS);
		}
		file_unref(fo);
	}
	if(swapped){
		sched_lock_acquire();
		t->perm_override=NULL;
		t->euid=euid;
		t->egid=egid;
		t->cap_effective=caps;
		t->generation++;
		sched_lock_release();
	}
	return -r;
}

static intn_t sys_faccessat(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a3;(void)a4;(void)a5;
	return access_at(dirfd,path,mode,0);
}

static intn_t sys_faccessat2(uintn_t dirfd,uintn_t path,uintn_t mode,uintn_t flags,uintn_t a4,uintn_t a5){
	(void)a4;(void)a5;
	return access_at(dirfd,path,mode,flags);
}

static intn_t sys_umask(uintn_t mask,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	mode_t old;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	old=task_set_umask(t,(mode_t)mask);
	return (intn_t)old;
}

// ------------------------------------------------------------- xattrs

// which list a name is, 0 for a name there is nothing under
static int xattr_name(mm_struct*mm,uintn_t uname,char*name,int*type){
	int r;
	if(!uname)return EFAULT;
	r=mm_copy_str_from_user(mm,name,uname,XATTR_NAME_MAX+1);
	if(r)return r==ENAMETOOLONG?ERANGE:r;
	if(!name[0])return ERANGE;
	*type=!strcmp(name,XATTR_NAME_POSIX_ACL_ACCESS)?ACL_TYPE_ACCESS:
		!strcmp(name,XATTR_NAME_POSIX_ACL_DEFAULT)?ACL_TYPE_DEFAULT:0;
	return 0;
}

static bool security_name(const char*name){
	return !strncmp(name,"security.",9)&&name[9];
}

static fs_driver*xattr_driver(file*fo){
	return fo&&fo->fs?fo->fs->drv:NULL;
}

static int security_write(file*fo,const char*name){
	file_perm perm;
	task*t;
	int r;
	if(!security_name(name))return EOPNOTSUPP;
	if(!strcmp(name,FILE_CAP_XATTR)){
		if(!ns_capable(NULL,NS_CAP_SETFCAP))return EPERM;
		if((r=file_get_perm(fo,&perm)))return r;
		t=task_current();
		r=t&&(t->euid==perm.uid||ns_capable(NULL,NS_CAP_FOWNER))?0:EPERM;
		file_perm_fini(&perm);
		if(r)return r;
	}else if(!ns_capable(NULL,NS_CAP_SYS_ADMIN))return EPERM;
	if (fo->url_view || (file_mount_flags(fo) & MS_RDONLY))
		return SETERR(EROFS);
	return 0;
}

static int acl_write(file*fo){
	file_perm perm;
	perm_cred cred;
	int r=file_get_perm(fo,&perm);
	if(r)return r;
	perm_cred_current(&cred);
	r=perm_is_owner(&cred,perm.uid)?0:EPERM;
	file_perm_fini(&perm);
	return r;
}

static bool xattr_namespace(const char*name,const char*prefix){
	size_t length=strlen(prefix);
	return !strncmp(name,prefix,length)&&name[length];
}

static int general_xattr_permission(file*fo,const char*name,bool write){
	if(xattr_namespace(name,"security."))return write?security_write(fo,name):0;
	if(xattr_namespace(name,"trusted.")){
		if(!ns_capable(NULL,NS_CAP_SYS_ADMIN))return write?EPERM:ENODATA;
	}else if(xattr_namespace(name,"user.")){
		int result;
		if(fo->type!=FILE_NORMAL&&fo->type!=FILE_FOLDER)return EPERM;
		if(write&&fo->type==FILE_FOLDER){
			file_perm perm;
			perm_cred cred;
			result=file_get_perm(fo,&perm);
			if(result)return result;
			perm_cred_current(&cred);
			result=(perm.mode&S_ISVTX)&&!perm_is_owner(&cred,perm.uid)?EPERM:0;
			file_perm_fini(&perm);
			if(result)return result;
		}
		if((result=file_permission(fo,write?PERM_WRITE:PERM_READ)))return result;
	}else return EOPNOTSUPP;
	if(write&&(fo->url_view||(fo->fs&&fo->fs->mount_flags&MS_RDONLY)))return EROFS;
	return 0;
}

static int acl_presence(file*fo,int type){
	size_t len;
	return file_get_acl(fo,type,NULL,0,&len);
}

static bool has_acl(file*fo,int type){
	return !acl_presence(fo,type);
}

static intn_t set_xattr(file*fo,uintn_t uname,uintn_t value,uintn_t size,uintn_t flags){
	mm_struct*mm=syscall_file_mm();
	void*buf=NULL;
	char name[XATTR_NAME_MAX+1];
	fs_driver*drv=xattr_driver(fo);
	file_perm_change*change=NULL;
	file_read_guard*guard=NULL;
	file_capabilities caps;
	bool mount_write = false;
	int r,type;
	if(!mm)return -EFAULT;
	if(flags&~(uintn_t)(XATTR_CREATE|XATTR_REPLACE))return -EINVAL;
	r=xattr_name(mm,uname,name,&type);
	if(r)return -r;
	if(type){
		r=acl_write(fo);
	}else{
		r=file_mount_writer_get(fo);
		mount_write=!r;
	}
	if(!r&&!type)r=general_xattr_permission(fo,name,true);
	if(r)goto out;
	if(size>XATTR_SIZE_MAX){r=E2BIG;goto out;}
	if(size&&!(buf=malloc(size))){r=ENOMEM;goto out;}
	if(size&&mm_copy_from_user(mm,buf,value,size))r=EFAULT;
	else if(!(r=security_inode_setxattr(fo,name,buf,size,flags))){
		if(!type){
			if(!drv||!drv->fs_setxattr)r=EOPNOTSUPP;
			if(!r&&!strcmp(name,FILE_CAP_XATTR))r=file_read_guard_acquire(fo,&guard);
			if(!r&&!(change=file_perm_change_begin(fo)))r=ENOMEM;
			if(!r&&!strcmp(name,FILE_CAP_XATTR)){
				r=file_cap_decode(buf,size,&caps);
				if(!r&&fo->type!=FILE_NORMAL)r=EINVAL;
			}
			if(!r){
				r=drv->fs_setxattr(fo,name,buf,size,(int)flags);
				if(r)filesystem_write_failed(fo->fs,r);
			}
			if(change)file_perm_change_end(change);
			file_read_guard_release(guard);
		}else{
			int present=acl_presence(fo,type);
			if((flags&XATTR_CREATE)&&!present)r=EEXIST;
			else if((flags&XATTR_REPLACE)&&present==ENODATA)r=ENODATA;
			else if(present&&present!=ENODATA)r=present;
			else r=file_set_acl(fo,type,buf,size);
		}
		if(!r)security_inode_post_setxattr(fo,name);
	}
out:
	free(buf);
	if(mount_write)file_mount_writer_put(fo);
	return -r;
}

static intn_t get_xattr(file*fo,uintn_t uname,uintn_t value,uintn_t size){
	mm_struct*mm=syscall_file_mm();
	size_t len=0,cap=MIN((size_t)size,(size_t)XATTR_SIZE_MAX);
	void*buf=NULL;
	char name[XATTR_NAME_MAX+1];
	fs_driver*drv=xattr_driver(fo);
	int r,type;
	if(!mm)return -EFAULT;
	r=xattr_name(mm,uname,name,&type);
	if(r)return -r;
	if(!type){
		if((r=general_xattr_permission(fo,name,false)))return -r;
		if(!security_name(name)&&(!drv||!drv->fs_getxattr))return -EOPNOTSUPP;
	}
	if((r=security_inode_getxattr(fo,name)))return -r;
	if(cap&&!(buf=malloc(cap)))return -ENOMEM;
	if(type)r=file_get_acl(fo,type,buf,cap,&len);
	else {
		r=security_inode_getsecurity(fo,name,buf,cap,&len);
		if(r==EOPNOTSUPP)r=drv&&drv->fs_getxattr?drv->fs_getxattr(fo,name,buf,cap,&len):EOPNOTSUPP;
	}
	if(!r&&cap&&mm_copy_to_user(mm,value,buf,len))r=EFAULT;
	free(buf);
	return r?-r:(intn_t)len;
}

static intn_t list_xattr(file*fo,uintn_t list,uintn_t size){
	static const char*const names[]={XATTR_NAME_POSIX_ACL_ACCESS,XATTR_NAME_POSIX_ACL_DEFAULT};
	static const int types[]={ACL_TYPE_ACCESS,ACL_TYPE_DEFAULT};
	mm_struct*mm=syscall_file_mm();
	char*buf;
	fs_driver*drv=xattr_driver(fo);
	size_t len=0,extra=0;
	int r=0;
	if(!mm)return -EFAULT;
	if((r=security_inode_listxattr(fo)))return -r;
	buf=malloc(XATTR_SIZE_MAX);
	if(!buf)return -ENOMEM;
	for(size_t i=0;i<ARRAY_SIZE(names);i++)if(has_acl(fo,types[i])){
		size_t one=strlen(names[i])+1;
		memcpy(buf+len,names[i],one);
		len+=one;
	}
	if(drv&&drv->fs_listxattr)r=drv->fs_listxattr(fo,buf+len,XATTR_SIZE_MAX-len,&extra);
	if(!r&&!ns_capable(NULL,NS_CAP_SYS_ADMIN)){
		size_t pos=len,end=len+extra,dst=len,count;
		if(end>XATTR_SIZE_MAX)r=EIO;
		while(!r&&pos<end){
			char*terminator=memchr(buf+pos,0,end-pos);
			if(!terminator){r=EIO;break;}
			count=(size_t)(terminator-(buf+pos))+1;
			if(!xattr_namespace(buf+pos,"trusted.")){
				memmove(buf+dst,buf+pos,count);
				dst+=count;
			}
			pos+=count;
		}
		extra=dst-len;
	}
	len+=extra;
	if(!r&&size&&len>size)r=ERANGE;
	if(!r&&size&&len&&mm_copy_to_user(mm,list,buf,len))r=EFAULT;
	free(buf);
	return r?-r:(intn_t)len;
}

static intn_t remove_xattr(file*fo,uintn_t uname){
	mm_struct*mm=syscall_file_mm();
	char name[XATTR_NAME_MAX+1];
	fs_driver*drv=xattr_driver(fo);
	bool mount_write = false;
	int r,type;
	if(!mm)return -EFAULT;
	if((r=xattr_name(mm,uname,name,&type)))return -r;
	if(type)r=acl_write(fo);
	else{
		r=file_mount_writer_get(fo);
		mount_write=!r;
		if(!r)r=general_xattr_permission(fo,name,true);
	}
	if (r)
		goto out;
	r = security_inode_removexattr(fo, name);
	if (r)
		goto out;
	if(!type){
		file_perm_change*change=NULL;
		if(!drv||!drv->fs_removexattr)r=EOPNOTSUPP;
		else if(!(change=file_perm_change_begin(fo)))r=ENOMEM;
		else{
			r=drv->fs_removexattr(fo,name);
			if(r)filesystem_write_failed(fo->fs,r);
		}
		if(change)file_perm_change_end(change);
	}
	else{
		r=acl_presence(fo,type);
		if(!r)r=file_set_acl(fo,type,NULL,0);
	}
	if(!r)security_inode_post_removexattr(fo,name);
out:
	if (mount_write)
		file_mount_writer_put(fo);
	return -r;
}

// one of the path calls, its link followed unless nofollow
#define XATTR_PATH_CALL(_name,_nofollow,_call) \
	static intn_t sys_##_name(uintn_t path,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){ \
		file*fo; \
		intn_t ret; \
		int r; \
		(void)a1;(void)a2;(void)a3;(void)a4;(void)a5; \
		if((r=syscall_file_path((uintn_t)(intn_t)AT_FDCWD,path,(_nofollow)?AT_SYMLINK_NOFOLLOW:0,&fo)))return -r; \
		ret=_call; \
		file_unref(fo); \
		return ret; \
	}

// and the descriptor one
#define XATTR_FD_CALL(_name,_call) \
	static intn_t sys_##_name(uintn_t fd,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){ \
		file*fo; \
		intn_t ret; \
		(void)a1;(void)a2;(void)a3;(void)a4;(void)a5; \
		if(!(fo=fd_get((int)fd)))return -EBADF; \
		ret=_call; \
		file_unref(fo); \
		return ret; \
	}

XATTR_PATH_CALL(setxattr,false,set_xattr(fo,a1,a2,a3,a4))
XATTR_PATH_CALL(lsetxattr,true,set_xattr(fo,a1,a2,a3,a4))
XATTR_FD_CALL(fsetxattr,set_xattr(fo,a1,a2,a3,a4))
XATTR_PATH_CALL(getxattr,false,get_xattr(fo,a1,a2,a3))
XATTR_PATH_CALL(lgetxattr,true,get_xattr(fo,a1,a2,a3))
XATTR_FD_CALL(fgetxattr,get_xattr(fo,a1,a2,a3))
XATTR_PATH_CALL(listxattr,false,list_xattr(fo,a1,a2))
XATTR_PATH_CALL(llistxattr,true,list_xattr(fo,a1,a2))
XATTR_FD_CALL(flistxattr,list_xattr(fo,a1,a2))
XATTR_PATH_CALL(removexattr,false,remove_xattr(fo,a1))
XATTR_PATH_CALL(lremovexattr,true,remove_xattr(fo,a1))
XATTR_FD_CALL(fremovexattr,remove_xattr(fo,a1))

REGISTER_SYSCALL(fchmodat,SYS_fchmodat,"fchmodat",sys_fchmodat);
REGISTER_SYSCALL(fchmodat2,SYS_fchmodat2,"fchmodat2",sys_fchmodat2);
REGISTER_SYSCALL(fchmod,SYS_fchmod,"fchmod",sys_fchmod);
REGISTER_SYSCALL(fchownat,SYS_fchownat,"fchownat",sys_fchownat);
REGISTER_SYSCALL(fchown,SYS_fchown,"fchown",sys_fchown);
REGISTER_SYSCALL(faccessat,SYS_faccessat,"faccessat",sys_faccessat);
REGISTER_SYSCALL(faccessat2,SYS_faccessat2,"faccessat2",sys_faccessat2);
REGISTER_SYSCALL(umask,SYS_umask,"umask",sys_umask);
REGISTER_SYSCALL(setxattr,SYS_setxattr,"setxattr",sys_setxattr);
REGISTER_SYSCALL(lsetxattr,SYS_lsetxattr,"lsetxattr",sys_lsetxattr);
REGISTER_SYSCALL(fsetxattr,SYS_fsetxattr,"fsetxattr",sys_fsetxattr);
REGISTER_SYSCALL(getxattr,SYS_getxattr,"getxattr",sys_getxattr);
REGISTER_SYSCALL(lgetxattr,SYS_lgetxattr,"lgetxattr",sys_lgetxattr);
REGISTER_SYSCALL(fgetxattr,SYS_fgetxattr,"fgetxattr",sys_fgetxattr);
REGISTER_SYSCALL(listxattr,SYS_listxattr,"listxattr",sys_listxattr);
REGISTER_SYSCALL(llistxattr,SYS_llistxattr,"llistxattr",sys_llistxattr);
REGISTER_SYSCALL(flistxattr,SYS_flistxattr,"flistxattr",sys_flistxattr);
REGISTER_SYSCALL(removexattr,SYS_removexattr,"removexattr",sys_removexattr);
REGISTER_SYSCALL(lremovexattr,SYS_lremovexattr,"lremovexattr",sys_lremovexattr);
REGISTER_SYSCALL(fremovexattr,SYS_fremovexattr,"fremovexattr",sys_fremovexattr);
