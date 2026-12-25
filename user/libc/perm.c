/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Owners, permissions and access control lists: chmod, chown, access,
 * umask, and the extended attributes that hold access lists. Every call
 * is the *at form underneath, which needs no number of its own on ARM but
 * fchmod's, whose generic number is umount2 there.
 */

#include<stdint.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<syscall.h>
#include<sys/stat.h>
#include<sys/xattr.h>
#include<sys/capability.h>

extern void __ipcbus_credentials_changed(void) __attribute__((weak));

#if defined(__x86_64__)
#define SYS_setxattr     188
#define SYS_lsetxattr    189
#define SYS_fsetxattr    190
#define SYS_getxattr     191
#define SYS_lgetxattr    192
#define SYS_fgetxattr    193
#define SYS_listxattr    194
#define SYS_llistxattr   195
#define SYS_flistxattr   196
#define SYS_removexattr  197
#define SYS_lremovexattr 198
#define SYS_fremovexattr 199
#else
#define SYS_setxattr     5
#define SYS_lsetxattr    6
#define SYS_fsetxattr    7
#define SYS_getxattr     8
#define SYS_lgetxattr    9
#define SYS_fgetxattr    10
#if defined(__arm__)
#define SYS_listxattr    232
#else
#define SYS_listxattr    11
#endif
#define SYS_llistxattr   12
#define SYS_flistxattr   13
#define SYS_removexattr  14
#define SYS_lremovexattr 15
#define SYS_fremovexattr 16
#endif
#if defined(__x86_64__)
#define SYS_faccessat    269
#define SYS_fchmod       91
#define SYS_fchmodat     268
#define SYS_fchownat     260
#define SYS_fchown       93
#define SYS_umask        95
#else
#define SYS_faccessat    48
#if defined(__arm__)
#define SYS_fchmod       94
#else
#define SYS_fchmod       52
#endif
#define SYS_fchmodat     53
#define SYS_fchownat     54
#if defined(__arm__)
#define SYS_fchown       207
#else
#define SYS_fchown       55
#endif
#define SYS_umask        166
#endif
#if defined(__x86_64__)
#define SYS_capget       125
#define SYS_capset       126
#elif defined(__arm__)
#define SYS_capget       184
#define SYS_capset       185
#else
#define SYS_capget       90
#define SYS_capset       91
#endif
#define SYS_faccessat2   439
#define SYS_fchmodat2    452

static intn_t result(intn_t r){
	if(r<0){
		errno=(int)-r;
		return -1;
	}
	return r;
}

int capget(struct __user_cap_header_struct*header,
	struct __user_cap_data_struct*data){
	return (int)result(syscall(SYS_capget,(uintn_t)header,(uintn_t)data));
}

int capset(struct __user_cap_header_struct*header,
	const struct __user_cap_data_struct*data){
	int rc=(int)result(syscall(SYS_capset,(uintn_t)header,(uintn_t)data));
	if(!rc&&__ipcbus_credentials_changed)__ipcbus_credentials_changed();
	return rc;
}

int fchmodat(int dirfd,const char*path,mode_t mode,int flags){
	// only the newer call takes flags; with AT_SYMLINK_NOFOLLOW a link itself is EOPNOTSUPP, anything else changed
	if(flags&~AT_SYMLINK_NOFOLLOW){
		errno=EINVAL;
		return -1;
	}
	if(flags)return (int)result(syscall(
		SYS_fchmodat2,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)mode,(uintn_t)flags
	));
	return (int)result(syscall(SYS_fchmodat,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)mode));
}

int chmod(const char*path,mode_t mode){
	return fchmodat(AT_FDCWD,path,mode,0);
}

int fchmod(int fd,mode_t mode){
	return (int)result(syscall(SYS_fchmod,(uintn_t)(intn_t)fd,(uintn_t)mode));
}

int fchownat(int dirfd,const char*path,uid_t uid,gid_t gid,int flags){
	return (int)result(syscall(SYS_fchownat,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)uid,(uintn_t)gid,(uintn_t)flags));
}

int chown(const char*path,uid_t uid,gid_t gid){
	return fchownat(AT_FDCWD,path,uid,gid,0);
}

int lchown(const char*path,uid_t uid,gid_t gid){
	return fchownat(AT_FDCWD,path,uid,gid,AT_SYMLINK_NOFOLLOW);
}

int fchown(int fd,uid_t uid,gid_t gid){
	return (int)result(syscall(SYS_fchown,(uintn_t)(intn_t)fd,(uintn_t)uid,(uintn_t)gid));
}

int faccessat(int dirfd,const char*path,int mode,int flags){
	if(!flags)return (int)result(syscall(SYS_faccessat,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)mode));
	return (int)result(syscall(SYS_faccessat2,(uintn_t)(intn_t)dirfd,(uintn_t)path,(uintn_t)mode,(uintn_t)flags));
}

int access(const char*path,int mode){
	return faccessat(AT_FDCWD,path,mode,0);
}

mode_t umask(mode_t mask){
	return (mode_t)syscall(SYS_umask,(uintn_t)mask);
}

int setxattr(const char*path,const char*name,const void*value,size_t size,int flags){
	return (int)result(syscall(SYS_setxattr,(uintn_t)path,(uintn_t)name,(uintn_t)value,(uintn_t)size,(uintn_t)flags));
}

int lsetxattr(const char*path,const char*name,const void*value,size_t size,int flags){
	return (int)result(syscall(SYS_lsetxattr,(uintn_t)path,(uintn_t)name,(uintn_t)value,(uintn_t)size,(uintn_t)flags));
}

int fsetxattr(int fd,const char*name,const void*value,size_t size,int flags){
	return (int)result(syscall(SYS_fsetxattr,(uintn_t)(intn_t)fd,(uintn_t)name,(uintn_t)value,(uintn_t)size,(uintn_t)flags));
}

ssize_t getxattr(const char*path,const char*name,void*value,size_t size){
	return (ssize_t)result(syscall(SYS_getxattr,(uintn_t)path,(uintn_t)name,(uintn_t)value,(uintn_t)size));
}

ssize_t lgetxattr(const char*path,const char*name,void*value,size_t size){
	return (ssize_t)result(syscall(SYS_lgetxattr,(uintn_t)path,(uintn_t)name,(uintn_t)value,(uintn_t)size));
}

ssize_t fgetxattr(int fd,const char*name,void*value,size_t size){
	return (ssize_t)result(syscall(SYS_fgetxattr,(uintn_t)(intn_t)fd,(uintn_t)name,(uintn_t)value,(uintn_t)size));
}

ssize_t listxattr(const char*path,char*list,size_t size){
	return (ssize_t)result(syscall(SYS_listxattr,(uintn_t)path,(uintn_t)list,(uintn_t)size));
}

ssize_t llistxattr(const char*path,char*list,size_t size){
	return (ssize_t)result(syscall(SYS_llistxattr,(uintn_t)path,(uintn_t)list,(uintn_t)size));
}

ssize_t flistxattr(int fd,char*list,size_t size){
	return (ssize_t)result(syscall(SYS_flistxattr,(uintn_t)(intn_t)fd,(uintn_t)list,(uintn_t)size));
}

int removexattr(const char*path,const char*name){
	return (int)result(syscall(SYS_removexattr,(uintn_t)path,(uintn_t)name));
}

int lremovexattr(const char*path,const char*name){
	return (int)result(syscall(SYS_lremovexattr,(uintn_t)path,(uintn_t)name));
}

int fremovexattr(int fd,const char*name){
	return (int)result(syscall(SYS_fremovexattr,(uintn_t)(intn_t)fd,(uintn_t)name));
}
