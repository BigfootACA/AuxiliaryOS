// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * Guest half of the F2FS directory tests: each case changes names, then checks
 * them again before and after a remount.
 */

#define _GNU_SOURCE
#include<dirent.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/reboot.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<unistd.h>

static unsigned failures;

static void stop_guest(void){
	sync();
	syscall(SYS_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_POWER_OFF,NULL);
	_exit(1);
}

static void fail(const char*what,const char*path){
	dprintf(2,"F2FS-NS-FAIL: %s %s errno=%d\n",what,path,errno);
	/* a few names tell the story; more only slows the console */
	if(++failures>=12)stop_guest();
}

static void fatal(const char*what,const char*path){
	fail(what,path);
	stop_guest();
}

static void put(const char*path){
	const char*name=strrchr(path,'/')+1;
	int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0644);
	if(fd<0)fatal("create",path);
	if(write(fd,name,strlen(name))!=(ssize_t)strlen(name))fatal("write",path);
	if(close(fd))fatal("close",path);
}

static void expect_file(const char*path,const char*content,unsigned links){
	char data[96]={0};
	struct stat st;
	int fd=open(path,O_RDONLY);
	if(fd<0){fail("open",path);return;}
	if(fstat(fd,&st)||st.st_nlink!=links)fail("link count",path);
	if(read(fd,data,sizeof(data)-1)!=(ssize_t)strlen(content)||strcmp(data,content))fail("content",path);
	close(fd);
}

static void expect_absent(const char*path){
	struct stat st;
	errno=0;
	if(!stat(path,&st)||errno!=ENOENT)fail("absent name",path);
}

static void expect_entries(const char*path,unsigned expected){
	DIR*d=opendir(path);
	struct dirent*entry;
	unsigned n=0;
	if(!d){fail("opendir",path);return;}
	errno=0;
	while((entry=readdir(d)))if(strcmp(entry->d_name,".")&&strcmp(entry->d_name,".."))n++;
	if(errno||n!=expected){
		dprintf(2,"F2FS-NS-FAIL: %s lists %u of %u names errno=%d\n",path,n,expected,errno);
		failures++;
	}
	closedir(d);
}

static void rename_to(const char*from,const char*to){
	if(rename(from,to))fatal("rename",from);
}

/* A directory whose entries stay inside its inode, renamed in place. */
static void inline_change(void){
	if(mkdir("/mnt/d",0755))fatal("mkdir","/mnt/d");
	put("/mnt/d/a");put("/mnt/d/b");put("/mnt/d/c");
	rename_to("/mnt/d/a","/mnt/d/z");
	if(unlink("/mnt/d/b"))fatal("unlink","/mnt/d/b");
	put("/mnt/d/e");
	rename_to("/mnt/d/c","/mnt/d/f");
}

static void inline_check(void){
	expect_file("/mnt/d/z","a",1);
	expect_file("/mnt/d/f","c",1);
	expect_file("/mnt/d/e","e",1);
	expect_absent("/mnt/d/a");expect_absent("/mnt/d/b");expect_absent("/mnt/d/c");
	expect_entries("/mnt/d",3);
}

/* a few names past the two full hash levels, so most buckets of the third have no block */
#define DEEP 1286U

/* A block directory the host filled: a name it lacks may hash past its last block. */
static void lookup_change(void){}

static void lookup_check(void){
	char path[64];
	for(unsigned i=0;i<DEEP;i++){
		snprintf(path,sizeof(path),"/mnt/deep/f%04u",i);
		expect_file(path,path+10,1);
		snprintf(path,sizeof(path),"/mnt/deep/n%04u",i);
		expect_absent(path);
	}
}

static void expect_dir(const char*path,unsigned links){
	struct stat st;
	errno=0;
	if(stat(path,&st)||!S_ISDIR(st.st_mode)||st.st_nlink!=links)fail("directory link count",path);
}

/* A directory renamed over an empty one beside it. */
static void replace_change(void){
	if(mkdir("/mnt/p",0755)||mkdir("/mnt/p/a",0755)||mkdir("/mnt/p/b",0755))fatal("mkdir","/mnt/p");
	rename_to("/mnt/p/a","/mnt/p/b");
}

static void replace_check(void){
	expect_dir("/mnt/p",3);
	expect_dir("/mnt/p/b",2);
	expect_absent("/mnt/p/a");
	expect_entries("/mnt/p",1);
}

static const struct test_case{
	const char*name;
	void(*change)(void);
	void(*check)(void);
}cases[]={
	{"inline",inline_change,inline_check},
	{"lookup",lookup_change,lookup_check},
	{"replace",replace_change,replace_check},
};

int main(void){
	char cmdline[2048]={0};
	const struct test_case*test=NULL;
	bool write_phase;
	mount("devtmpfs","/dev","devtmpfs",0,NULL);
	mount("proc","/proc","proc",0,NULL);
	int fd=open("/proc/cmdline",O_RDONLY);
	if(fd<0||read(fd,cmdline,sizeof(cmdline)-1)<0)fatal("read","/proc/cmdline");
	close(fd);
	write_phase=strstr(cmdline,"f2fsns_mode=write")!=NULL;
	const char*found=strstr(cmdline,"f2fsns_case=");
	for(unsigned i=0;found&&i<sizeof(cases)/sizeof(*cases);i++)
		if(!strncmp(found+12,cases[i].name,strlen(cases[i].name)))test=&cases[i];
	if(!test){errno=EINVAL;fatal("case",cmdline);}
	if(mount("/dev/vda","/mnt","f2fs",0,"rw,inline_dentry,inline_data,inline_xattr"))fatal("mount","/dev/vda");
	if(write_phase)test->change();
	test->check();
	if(umount("/mnt"))fatal("unmount","/mnt");
	if(failures)stop_guest();
	dprintf(1,"F2FS-NS-PASS: %s %s\n",test->name,write_phase?"write":"verify");
	stop_guest();
}
