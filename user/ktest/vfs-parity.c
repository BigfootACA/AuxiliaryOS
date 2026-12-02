/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<unistd.h>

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

void test_vfs_parity(void){
	char path[64];
	snprintf(path,sizeof(path),"/tmp/ktest-vfs-parity-%d",(int)getpid());
	int fd=mkdir(path,0755)?-1:open(path,O_RDONLY|O_DIRECTORY);
	ktest_check(fd>=0,"create VFS parity fixture");
	if(fd<0)return;
	final_components(fd);
	exclusive_create(fd);
	close(fd);
	rmdir(path);
}
