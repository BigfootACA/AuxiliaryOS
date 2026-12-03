/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<sched.h>
#include<stdint.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/syscall.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<sys/xattr.h>
#include<syscall.h>
#include<linux/posix_acl_xattr.h>
#include<string.h>
#include<unistd.h>

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1U
#define RENAME_EXCHANGE 2U
#endif

extern void ktest_check(bool ok,const char*what);

static bool denied(int ret,int error){
	return ret==-1&&errno==error;
}

static bool open_denied(int dir,const char*path,int flags,int error){
	int fd=openat(dir,path,flags,0600);
	if(fd<0)return denied(fd,error);
	close(fd);
	return false;
}

static bool make_file(int dir,const char*path){
	int fd=openat(dir,path,O_WRONLY|O_CREAT|O_EXCL,0600);
	return fd>=0&&!close(fd);
}

static bool acl_deny_file(int dir,const char*path){
	static const struct posix_acl_xattr_entry ent[]={
		{ACL_USER_OBJ,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
		{ACL_USER,0,1000},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,0,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	struct posix_acl_xattr_header h={POSIX_ACL_XATTR_VERSION};
	uint8_t buf[sizeof(h)+sizeof(ent)];
	int fd=openat(dir,path,O_RDONLY);
	int r;
	if(fd<0)return false;
	memcpy(buf,&h,sizeof(h));
	memcpy(buf+sizeof(h),ent,sizeof(ent));
	r=fsetxattr(fd,XATTR_NAME_POSIX_ACL_ACCESS,buf,
		posix_acl_xattr_size(sizeof(ent)/sizeof(ent[0])),0);
	close(fd);
	return !r;
}

static bool can_open(int fd,const char*path,int flags);
static bool child_ok(pid_t pid);

static void final_components(int fd){
	ktest_check(!mkdirat(fd,"dir",0700)&&make_file(fd,"file")&&
		!symlinkat("dir",fd,"link"),"final component fixtures");
	ktest_check(denied(unlinkat(fd,"dir/.",AT_REMOVEDIR),EINVAL)&&
		denied(unlinkat(fd,"dir/..",AT_REMOVEDIR),ENOTEMPTY)&&
		denied(unlinkat(fd,"dir/.",0),EISDIR),"rmdir and unlink reject dot components");
	ktest_check(denied(renameat(fd,"dir/.",fd,"moved"),EBUSY)&&
		denied(renameat(fd,"file",fd,"dir/.."),EBUSY),"rename rejects dot components");
	ktest_check(open_denied(fd,"file/",O_RDONLY,ENOTDIR)&&
		open_denied(fd,"missing/",O_CREAT|O_WRONLY,EISDIR)&&
		denied(unlinkat(fd,"file/",0),ENOTDIR)&&
		denied(unlinkat(fd,"link/",AT_REMOVEDIR),ENOTDIR),"trailing slash requires a directory");
	int link=openat(fd,"link/",O_NOFOLLOW|O_RDONLY);
	ktest_check(link>=0,"open with a trailing slash follows a symlink to a directory");
	if(link>=0)close(link);
	ktest_check(denied(renameat(fd,"file",fd,"dir/"),ENOTDIR)&&
		denied(renameat(fd,"dir",fd,"link/"),ENOTDIR)&&
		!renameat(fd,"dir/",fd,"moved/"),"rename preserves trailing slash requirements");
	unlinkat(fd,"dir",AT_REMOVEDIR);
	unlinkat(fd,"moved",AT_REMOVEDIR);
	unlinkat(fd,"file",0);
	unlinkat(fd,"link",0);
	unlinkat(fd,"missing",0);
}

static void exclusive_create(int fd){
	ktest_check(!symlinkat("target",fd,"dangling"),"exclusive create symlink fixture");
	ktest_check(open_denied(fd,"dangling",O_CREAT|O_EXCL|O_WRONLY,EEXIST)&&
		denied(faccessat(fd,"target",F_OK,0),ENOENT),"exclusive create does not follow a dangling symlink");
	ktest_check(open_denied(fd,".",O_CREAT|O_EXCL|O_RDONLY,EEXIST)&&
		open_denied(fd,"../",O_CREAT|O_EXCL|O_RDONLY,EEXIST),"exclusive create rejects existing special components");
	unlinkat(fd,"dangling",0);
	unlinkat(fd,"target",0);
}

static void bind_mounts(int fd,const char*path){
	char src[128],alias[128],other[128];
	struct statfs st;
	int pinned=-1;
	const unsigned restrictions=ST_RDONLY|ST_NOSUID|ST_NODEV|ST_NOEXEC;
	snprintf(src,sizeof(src),"%s/src",path);
	snprintf(alias,sizeof(alias),"%s/alias",path);
	snprintf(other,sizeof(other),"%s/other",path);
	bool ready=!mkdirat(fd,"src",0700)&&!mkdirat(fd,"alias",0700)&&!mkdirat(fd,"other",0700)&&
		!mount(NULL,src,"tmpfs",0,NULL)&&make_file(fd,"src/file")&&make_file(fd,"src/probe")&&
		!mount(src,alias,NULL,MS_BIND,NULL)&&!mount(src,other,NULL,MS_BIND,NULL);
	ktest_check(ready,"bind mount fixtures share a filesystem");
	if(!ready)goto out;
	ktest_check(denied(renameat(fd,"src/probe",fd,"alias/new"),EXDEV),"rename across bind mounts returns EXDEV");
	int writer=openat(fd,"alias/file",O_WRONLY);
	ktest_check(writer>=0&&denied(mount(NULL,alias,NULL,MS_BIND|MS_REMOUNT|MS_RDONLY,NULL),EBUSY),
		"a bind mount with an open writer cannot become read-only");
	if(writer>=0)close(writer);
	writer=openat(fd,"src/file",O_WRONLY);
	pinned=openat(fd,"alias/file",O_RDONLY);
	bool restricted=!mount(NULL,alias,NULL,MS_BIND|MS_REMOUNT|MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL);
	ktest_check(restricted&&pinned>=0&&!fstatfs(pinned,&st)&&
		(st.f_flags&restrictions)==restrictions,"bind remount applies flags to an already open file");
	ktest_check(restricted&&writer>=0&&open_denied(fd,"alias/file",O_WRONLY,EROFS)&&
		denied(fchmod(pinned,0644),EROFS)&&make_file(fd,"other/file2")&&
		!statfs(src,&st)&&!(st.f_flags&restrictions),"bind remount leaves the source and other aliases writable");
	ktest_check(restricted&&!umount2(alias,MNT_DETACH)&&pinned>=0&&
		!fstatfs(pinned,&st)&&(st.f_flags&restrictions)==restrictions,"open descriptors retain detached mount flags");
	if(writer>=0)close(writer);
out:
	if(pinned>=0)close(pinned);
	umount2(other,MNT_DETACH);
	umount2(alias,MNT_DETACH);
	umount2(src,MNT_DETACH);
	unlinkat(fd,"src",AT_REMOVEDIR);
	unlinkat(fd,"alias",AT_REMOVEDIR);
	unlinkat(fd,"other",AT_REMOVEDIR);
}

static bool namespace_root_ro(const char*path){
	struct statfs st;
	int fd;
	if(unshare(CLONE_NEWNS))return false;
	if(mount(NULL,"/",NULL,MS_BIND|MS_REMOUNT|MS_RDONLY,NULL))return false;
	if(statfs("/",&st)||!(st.f_flags&ST_RDONLY))return false;
	fd=open(path,O_WRONLY);
	if(fd>=0){close(fd);return false;}
	return errno==EROFS;
}

static bool cwd_rename_after_unshare(const char*mount,const char*to){
	if(chdir(mount))return false;
	if(unshare(CLONE_NEWNS))return false;
	return !renameat(AT_FDCWD,"a",AT_FDCWD,to);
}

static void mount_namespaces(int fd,const char*path){
	char rootfile[256],cwd[256],cwd_to[256],src[256],alias[256];
	struct statfs st;
	pid_t pid;
	int writer;
	bool ready;
	snprintf(rootfile,sizeof(rootfile),"%s/root-ro",path);
	ready=!mkdirat(fd,"cwd-mount",0700)&&
		!mkdirat(fd,"plain",0700)&&!mkdirat(fd,"plain-alias",0700);
	snprintf(cwd,sizeof(cwd),"%s/cwd-mount",path);
	snprintf(cwd_to,sizeof(cwd_to),"%s/cwd-mount/b",path);
	snprintf(src,sizeof(src),"%s/plain",path);
	snprintf(alias,sizeof(alias),"%s/plain-alias",path);
	ready=ready&&!mount(NULL,cwd,"tmpfs",0,NULL)&&make_file(fd,"cwd-mount/a")&&
		!mount(NULL,src,"tmpfs",0,NULL)&&make_file(fd,"plain/file")&&
		!mount(src,alias,NULL,MS_BIND,NULL);
	int probe=open(rootfile,O_WRONLY|O_CREAT|O_EXCL,0600);
	ready=ready&&probe>=0;
	if(probe>=0)close(probe);
	ktest_check(ready,"mount namespace fixtures");
	if(!ready)goto out;
	pid=fork();
	if(!pid)_exit(namespace_root_ro(rootfile)?0:1);
	writer=open(rootfile,O_WRONLY);
	ktest_check(child_ok(pid)&&writer>=0&&!close(writer)&&
		!statfs("/",&st)&&!(st.f_flags&ST_RDONLY),
		"a bind read-only remount of / stays in its mount namespace");
	pid=fork();
	if(!pid)_exit(cwd_rename_after_unshare(cwd,cwd_to)?0:1);
	ktest_check(child_ok(pid)&&!faccessat(fd,"cwd-mount/b",F_OK,0)&&
		denied(faccessat(fd,"cwd-mount/a",F_OK,0),ENOENT),
		"rename through a mount-point cwd survives unshare");
	writer=openat(fd,"plain-alias/file",O_WRONLY);
	ktest_check(writer>=0&&mount(NULL,src,NULL,MS_REMOUNT|MS_RDONLY,NULL)==-1&&
		errno==EBUSY,"a plain read-only remount waits for every writer");
	if(writer>=0)close(writer);
	ready=!mount(NULL,src,NULL,MS_REMOUNT|MS_RDONLY,NULL)&&
		!statfs(src,&st)&&(st.f_flags&ST_RDONLY)&&
		!statfs(alias,&st)&&(st.f_flags&ST_RDONLY)&&
		open_denied(fd,"plain-alias/file",O_WRONLY,EROFS)&&
		!mount(NULL,src,NULL,MS_REMOUNT,NULL)&&can_open(fd,"plain-alias/file",O_WRONLY);
	ktest_check(ready,"a plain read-only remount covers every bind mount");
out:
	umount2(alias,MNT_DETACH);
	umount2(src,MNT_DETACH);
	umount2(cwd,MNT_DETACH);
	unlinkat(fd,"plain-alias",AT_REMOVEDIR);
	unlinkat(fd,"plain",AT_REMOVEDIR);
	unlinkat(fd,"cwd-mount",AT_REMOVEDIR);
	unlink(rootfile);
}

static bool can_open(int fd,const char*path,int flags){
	int opened=openat(fd,path,flags);
	return opened>=0&&!close(opened);
}

static bool child_ok(pid_t pid){
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool with_caps(int fd,uid_t uid,unsigned mask,bool(*test)(int)){
	pid_t pid=fork();
	int status;
	if(!pid){
		struct __user_cap_header_struct h={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct caps[2]={{.effective=mask,.permitted=mask},{0}};
		if(uid&&(prctl(PR_SET_KEEPCAPS,1UL,0UL,0UL,0UL)||setgroups(0,NULL)||
			setresgid(uid,uid,uid)||setresuid(uid,uid,uid)))_exit(120);
		if(capset(&h,caps))_exit(121);
		_exit(test(fd)?0:1);
	}
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool no_caps(int fd){
	return open_denied(fd,"closed/secret",O_RDONLY,EACCES)&&
		denied(fchmodat(fd,"foreign",0644,0),EPERM)&&
		denied(fchownat(fd,"foreign",1000,-1,0),EPERM)&&
		denied(unlinkat(fd,"sticky/victim",0),EPERM);
}

static bool dac_override(int fd){
	return can_open(fd,"closed/secret",O_WRONLY)&&
		!faccessat(fd,"execute",X_OK,AT_EACCESS)&&
		denied(faccessat(fd,"closed/secret",X_OK,AT_EACCESS),EACCES);
}

static bool dac_read_search(int fd){
	return can_open(fd,"closed/secret",O_RDONLY)&&
		open_denied(fd,"closed/secret",O_WRONLY,EACCES)&&
		denied(faccessat(fd,"execute",X_OK,AT_EACCESS),EACCES);
}

static bool acl_override(int fd){
	return can_open(fd,"acl-denied",O_RDWR)&&
		denied(faccessat(fd,"acl-denied",X_OK,AT_EACCESS),EACCES)&&
		!faccessat(fd,"acl-exec",X_OK,AT_EACCESS);
}

static bool acl_read_search(int fd){
	return can_open(fd,"acl-denied",O_RDONLY)&&
		open_denied(fd,"acl-denied",O_WRONLY,EACCES)&&
		can_open(fd,"acl-dir",O_RDONLY|O_DIRECTORY)&&
		!faccessat(fd,"acl-dir",X_OK,AT_EACCESS)&&
		open_denied(fd,"acl-dir/new",O_CREAT|O_WRONLY,EACCES);
}

static bool fowner(int fd){
	return !fchmodat(fd,"foreign",0644,0)&&!unlinkat(fd,"sticky/victim",0);
}

static bool chown_cap(int fd){
	return !fchownat(fd,"foreign",1000,1000,0);
}

static void capabilities(int fd){
	bool ready=!mkdirat(fd,"closed",0700)&&make_file(fd,"closed/secret")&&
		!fchmodat(fd,"closed/secret",0,0)&&!fchmodat(fd,"closed",0,0)&&
		make_file(fd,"execute")&&!fchmodat(fd,"execute",0100,0)&&
		make_file(fd,"foreign")&&!fchownat(fd,"foreign",1001,1001,0)&&
		!mkdirat(fd,"sticky",0700)&&make_file(fd,"sticky/victim")&&
		!fchownat(fd,"sticky/victim",1002,1002,0)&&
		!fchownat(fd,"sticky",1001,1001,0)&&!fchmodat(fd,"sticky",01777,0)&&
		make_file(fd,"acl-denied")&&acl_deny_file(fd,"acl-denied")&&
		make_file(fd,"acl-exec")&&acl_deny_file(fd,"acl-exec")&&
		!fchmodat(fd,"acl-exec",0700,0)&&!mkdirat(fd,"acl-dir",0700)&&
		acl_deny_file(fd,"acl-dir")&&!fchmodat(fd,"acl-dir",0700,0);
	ktest_check(ready,"capability fixtures");
	if(ready){
		ktest_check(with_caps(fd,0,0,no_caps),"root without capabilities obeys DAC, owner and sticky permissions");
		ktest_check(with_caps(fd,1000,1U<<CAP_DAC_OVERRIDE,dac_override),"CAP_DAC_OVERRIDE still needs a file execute bit");
		ktest_check(with_caps(fd,1000,1U<<CAP_DAC_READ_SEARCH,dac_read_search),"CAP_DAC_READ_SEARCH grants read and directory search");
		ktest_check(with_caps(fd,1000,1U<<CAP_FOWNER,fowner),"CAP_FOWNER permits chmod and sticky deletion");
		ktest_check(with_caps(fd,1000,1U<<CAP_CHOWN,chown_cap),"CAP_CHOWN permits changing ownership");
		ktest_check(with_caps(fd,1000,1U<<CAP_DAC_OVERRIDE,acl_override),
			"CAP_DAC_OVERRIDE grants ACL-denied access but needs an execute bit");
		ktest_check(with_caps(fd,1000,1U<<CAP_DAC_READ_SEARCH,acl_read_search),
			"CAP_DAC_READ_SEARCH grants ACL-denied reads and search but never writes");
	}
	unlinkat(fd,"sticky/victim",0);
	unlinkat(fd,"sticky",AT_REMOVEDIR);
	unlinkat(fd,"closed/secret",0);
	unlinkat(fd,"closed",AT_REMOVEDIR);
	unlinkat(fd,"foreign",0);
	unlinkat(fd,"execute",0);
	unlinkat(fd,"acl-denied",0);
	unlinkat(fd,"acl-exec",0);
	unlinkat(fd,"acl-dir",AT_REMOVEDIR);
}

static int rename2(int fd,const char*from,const char*to,unsigned flags){
	return (int)syscall(SYS_renameat2,fd,from,fd,to,flags);
}

static bool rename_self(int fd){
	return !renameat(fd,"locked/same",fd,"locked/same");
}

static void rename_flags(int fd){
	struct stat before,after;
	bool ready=make_file(fd,"left")&&!mkdirat(fd,"right",0700)&&
		make_file(fd,"right/inside")&&!fstatat(fd,"left",&before,0)&&
		!mkdirat(fd,"locked",0755)&&make_file(fd,"locked/same");
	ktest_check(ready,"rename flag fixtures");
	if(!ready)goto out;
	ktest_check(rename2(fd,"left","right",RENAME_NOREPLACE|RENAME_EXCHANGE)==-EINVAL,
		"rename rejects NOREPLACE combined with EXCHANGE");
	ktest_check(rename2(fd,"left","right",RENAME_NOREPLACE)==-EEXIST&&
		!fstatat(fd,"left",&after,0)&&before.st_ino==after.st_ino,
		"NOREPLACE leaves both existing names intact");
	ktest_check(rename2(fd,"left","absent",RENAME_EXCHANGE)==-ENOENT,"EXCHANGE requires both names");
	ktest_check(!rename2(fd,"left","right/",RENAME_EXCHANGE)&&
		!fstatat(fd,"right",&after,0)&&before.st_ino==after.st_ino&&
		!fstatat(fd,"left/inside",&after,0),"EXCHANGE swaps a file and a nonempty directory");
	ktest_check(with_caps(fd,1000,0,rename_self),"renaming an inode onto itself does not need directory write permission");
out:
	unlinkat(fd,"left/inside",0);
	unlinkat(fd,"left",AT_REMOVEDIR);
	unlinkat(fd,"left",0);
	unlinkat(fd,"right/inside",0);
	unlinkat(fd,"right",AT_REMOVEDIR);
	unlinkat(fd,"right",0);
	unlinkat(fd,"locked/same",0);
	unlinkat(fd,"locked",AT_REMOVEDIR);
}

static void noexec_mapping(int fd,const char*path){
	char target[128];
	int fo=-1;
	snprintf(target,sizeof(target),"%s/noexec",path);
	bool ready=!mkdirat(fd,"noexec",0700)&&!mount(NULL,target,"tmpfs",MS_NOEXEC,NULL)&&
		make_file(fd,"noexec/file")&&(fo=openat(fd,"noexec/file",O_RDONLY))>=0;
	ktest_check(ready,"noexec mapping fixture");
	if(ready){
		void*map=mmap(NULL,4096,PROT_READ|PROT_EXEC,MAP_PRIVATE,fo,0);
		ktest_check(map==MAP_FAILED&&errno==EPERM,"mmap rejects executable mappings from a noexec mount");
		if(map!=MAP_FAILED)munmap(map,4096);
		map=mmap(NULL,4096,PROT_READ,MAP_PRIVATE,fo,0);
		ktest_check(map!=MAP_FAILED&&denied(mprotect(map,4096,PROT_READ|PROT_EXEC),EACCES),
			"mprotect cannot make a noexec mapping executable");
		if(map!=MAP_FAILED)munmap(map,4096);
	}
	if(fo>=0)close(fo);
	umount2(target,MNT_DETACH);
	unlinkat(fd,"noexec",AT_REMOVEDIR);
}

static bool open_own_link(int fd){
	return can_open(fd,"protected/foreign",O_RDONLY);
}

static void protected_links(int fd){
	bool ready=!mkdirat(fd,"protected",0700)&&make_file(fd,"outside")&&
		!fchmodat(fd,"outside",0644,0)&&!fchownat(fd,"protected",1001,1001,0)&&
		!fchmodat(fd,"protected",01777,0)&&!symlinkat("../outside",fd,"protected/foreign")&&
		!fchownat(fd,"protected/foreign",1000,1000,AT_SYMLINK_NOFOLLOW)&&
		!symlinkat("../outside",fd,"protected/dir-owner")&&
		!fchownat(fd,"protected/dir-owner",1001,1001,AT_SYMLINK_NOFOLLOW)&&
		!symlinkat("..",fd,"protected/intermediate")&&
		!fchownat(fd,"protected/intermediate",1000,1000,AT_SYMLINK_NOFOLLOW);
	ktest_check(ready,"protected symlink fixtures");
	if(ready){
		ktest_check(open_denied(fd,"protected/foreign",O_RDONLY,EACCES)&&
			can_open(fd,"protected/foreign",O_PATH|O_NOFOLLOW),"protected links deny following even with DAC override");
		ktest_check(with_caps(fd,1000,0,open_own_link)&&can_open(fd,"protected/dir-owner",O_RDONLY),
			"the link owner and links owned by the directory owner are allowed");
		ktest_check(can_open(fd,"protected/intermediate/outside",O_RDONLY),"intermediate links retain Linux traversal behavior");
	}
	unlinkat(fd,"protected/foreign",0);
	unlinkat(fd,"protected/dir-owner",0);
	unlinkat(fd,"protected/intermediate",0);
	unlinkat(fd,"protected",AT_REMOVEDIR);
	unlinkat(fd,"outside",0);
}

static void open_directories(int fd){
	ktest_check(!mkdirat(fd,"directory",0700),"directory open fixture");
	ktest_check(open_denied(fd,"directory",O_WRONLY,EISDIR)&&
		open_denied(fd,"directory",O_RDWR,EISDIR)&&open_denied(fd,"directory",O_CREAT|O_RDONLY,EISDIR),
		"opening a directory for writing or creation returns EISDIR");
	ktest_check(open_denied(fd,"newdir",O_DIRECTORY|O_CREAT|O_RDONLY,EINVAL)&&
		denied(faccessat(fd,"newdir",F_OK,0),ENOENT),"O_DIRECTORY with O_CREAT is rejected before creation");
	unlinkat(fd,"directory",AT_REMOVEDIR);
	unlinkat(fd,"newdir",AT_REMOVEDIR);
}

static bool write_setid(int fd){
	int fo=openat(fd,"setid",O_WRONLY);
	if(fo<0)return false;
	bool ok=write(fo,"x",1)==1;
	return !close(fo)&&ok;
}

static bool writev_setid(int fd){
	char first='x',second='y';
	struct iovec vec[]={{.iov_base=&first,.iov_len=1},{.iov_base=&second,.iov_len=1}};
	int fo=openat(fd,"setid",O_WRONLY);
	if(fo<0)return false;
	bool ok=writev(fo,vec,2)==2;
	return !close(fo)&&ok;
}

static bool truncate_setid(int fd){
	int fo=openat(fd,"setid",O_WRONLY);
	if(fo<0)return false;
	bool ok=!ftruncate(fo,0);
	return !close(fo)&&ok;
}

static bool chown_setid(int fd){
	return !fchownat(fd,"setid",-1,1000,0);
}

static bool chmod_setid(int fd){
	return !fchmodat(fd,"setdir",02755,0);
}

static unsigned setid_mode(int fd,const char*name){
	struct stat st;
	return fstatat(fd,name,&st,0)?~0U:st.st_mode&(S_ISUID|S_ISGID);
}

static void setid(int fd){
	bool ready=make_file(fd,"setid")&&!fchownat(fd,"setid",1000,2000,0)&&
		!mkdirat(fd,"setdir",0755)&&!fchownat(fd,"setdir",1000,2000,0);
	ktest_check(ready,"set-id fixtures");
	if(ready){
		ktest_check(!fchmodat(fd,"setid",06666,0)&&with_caps(fd,1000,0,write_setid)&&
			!setid_mode(fd,"setid"),"write clears setuid and non-executable setgid for a nonmember");
		ktest_check(!fchmodat(fd,"setid",06666,0)&&with_caps(fd,1000,0,writev_setid)&&
			!setid_mode(fd,"setid"),"writev clears setuid and setgid bits for a nonmember");
		ktest_check(!fchmodat(fd,"setid",06666,0)&&with_caps(fd,1000,0,truncate_setid)&&
			!setid_mode(fd,"setid"),"truncate clears setuid and non-executable setgid for a nonmember");
		ktest_check(!fchmodat(fd,"setid",06666,0)&&with_caps(fd,1000,1U<<CAP_FSETID,write_setid)&&
			setid_mode(fd,"setid")==06000,"CAP_FSETID preserves set-id bits on write");
		ktest_check(!fchmodat(fd,"setid",06666,0)&&with_caps(fd,1000,1U<<CAP_FSETID,writev_setid)&&
			setid_mode(fd,"setid")==06000,"CAP_FSETID preserves set-id bits on tmpfs writev");
		ktest_check(with_caps(fd,1000,0,chown_setid)&&!setid_mode(fd,"setid"),
			"chown clears setgid without group membership or CAP_FSETID");
		ktest_check(with_caps(fd,1000,0,chmod_setid)&&!setid_mode(fd,"setdir")&&
			with_caps(fd,1000,1U<<CAP_FSETID,chmod_setid)&&setid_mode(fd,"setdir")==02000,
			"chmod on a directory requires group membership or CAP_FSETID to set setgid");
	}
	unlinkat(fd,"setid",0);
	unlinkat(fd,"setdir",AT_REMOVEDIR);
}

void test_vfs_parity(void){
	char path[64];
	snprintf(path,sizeof(path),"/tmp/ktest-vfs-parity-%d",(int)getpid());
	int fd=mkdir(path,0755)?-1:open(path,O_RDONLY|O_DIRECTORY);
	ktest_check(fd>=0,"create VFS parity fixture");
	if(fd<0)return;
	final_components(fd);
	exclusive_create(fd);
	bind_mounts(fd,path);
	mount_namespaces(fd,path);
	capabilities(fd);
	rename_flags(fd);
	noexec_mapping(fd,path);
	protected_links(fd);
	open_directories(fd);
	setid(fd);
	close(fd);
	rmdir(path);
}
