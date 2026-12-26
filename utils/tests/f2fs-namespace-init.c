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
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/statvfs.h>
#include<sys/syscall.h>
#include<time.h>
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
	/* a sample: every lookup reads the directory again */
	for(unsigned i=0;i<DEEP;i+=4){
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

/*
 * An inline directory holds about 180 slots and one hash level 428. Every name
 * takes seven, so the first fill stays inline and the second reaches level two.
 */
#define SMALL 20U
#define MOVED 8U
#define TARGET_MAX 4000U
#define PAD "-a-name-long-enough-to-fill-several-slots"
#define PAD_UPPER "-A-NAME-LONG-ENOUGH-TO-FILL-SEVERAL-SLOTS"
#define LONG_NAME "r%04u"

/* Names a set, and whether the image folds case. */
static unsigned count=5000;
static bool casefold;

static void progress(const char*what,unsigned names){
	struct timespec now={0};
	clock_gettime(CLOCK_MONOTONIC,&now);
	dprintf(1,"f2fs-ns: %ld s: %s %u\n",(long)now.tv_sec,what,names);
}

static char*at(const char*dir,const char*format,unsigned i){
	static char paths[4][192];
	static unsigned next;
	char*path=paths[next++%4];
	int n=snprintf(path,sizeof(paths[0]),"/mnt/%s/",dir);
	n+=snprintf(path+n,sizeof(paths[0])-(size_t)n,format,i);
	snprintf(path+n,sizeof(paths[0])-(size_t)n,"%s",PAD);
	return path;
}

static const char*word(const char*format,unsigned i){
	static char words[4][96];
	static unsigned next;
	char*w=words[next++%4];
	int n=snprintf(w,sizeof(words[0]),format,i);
	snprintf(w+n,sizeof(words[0])-(size_t)n,"%s",PAD);
	return w;
}

static const char*target_of(const char*format,unsigned i){
	static const unsigned lengths[]={100,3000,TARGET_MAX};
	static char target[TARGET_MAX+1];
	unsigned length=lengths[i%3];
	memset(target,'x',length);
	target[length]=0;
	int n=snprintf(target,length,format,i);
	target[n]='x';
	return target;
}

static void expect_link(const char*path,const char*target){
	static char data[TARGET_MAX+2];
	ssize_t length=readlink(path,data,sizeof(data));
	if(length!=(ssize_t)strlen(target)||memcmp(data,target,(size_t)length))fail("symlink target",path);
}

static void make_dir(const char*path){
	if(mkdir(path,0755))fatal("mkdir",path);
}

/* The names [from, to) of every set, each added the set's own way. */
static void fill(unsigned from,unsigned to){
	for(unsigned i=from;i<to;i++)put(at("create","f%04u",i));
	progress("created",to);
	for(unsigned i=from;i<to;i++)
		if(link(at("create","f%04u",i),at("link","l%04u",i)))fatal("link",at("link","l%04u",i));
	progress("linked",to);
	for(unsigned i=from;i<to;i++)put(at("grow","s%04u",i));
	for(unsigned i=from;i<to;i++)rename_to(at("grow","s%04u",i),at("grow",LONG_NAME,i));
	progress("renamed in place",to);
	for(unsigned i=from;i<to;i++){
		put(at("src","m%04u",i));
		rename_to(at("src","m%04u",i),at("dst","m%04u",i));
	}
	progress("renamed across",to);
	for(unsigned i=from;i<to;i++)make_dir(at("dirs","d%04u",i));
	progress("directories",to);
}

/* Apart from the rest, so a broken long target does not hide a lost directory. */
static void fill_links(void){
	for(unsigned i=0;i<count;i++)
		if(symlink(target_of("t%04u",i),at("sym","y%04u",i)))fatal("symlink",at("sym","y%04u",i));
	for(unsigned i=0;i<count;i++)expect_link(at("sym","y%04u",i),target_of("t%04u",i));
	expect_entries("/mnt/sym",count);
	progress("symlinks",count);
}

/* What fill() left, for the first names. */
static void verify_filled(unsigned names){
	for(unsigned i=0;i<names;i++){
		expect_file(at("create","f%04u",i),word("f%04u",i),2);
		expect_file(at("link","l%04u",i),word("f%04u",i),2);
		expect_file(at("grow",LONG_NAME,i),word("s%04u",i),1);
		expect_file(at("dst","m%04u",i),word("m%04u",i),1);
		expect_dir(at("dirs","d%04u",i),2);
	}
	expect_entries("/mnt/create",names);expect_entries("/mnt/link",names);
	expect_entries("/mnt/grow",names);expect_entries("/mnt/src",0);expect_entries("/mnt/dst",names);
	expect_entries("/mnt/dirs",names);
	expect_dir("/mnt/dirs",names+2);
	progress("verified",names);
}

/* Remove every even name and refill, after some directories have moved away. */
static void churn(void){
	for(unsigned i=0;i<MOVED;i++)rename_to(at("dirs","d%04u",i),at("moved","d%04u",i));
	for(unsigned i=0;i<count;i+=2){
		if(unlink(at("create","f%04u",i))||unlink(at("link","l%04u",i)))fatal("unlink",at("create","f%04u",i));
		put(at("create","g%04u",i));
		if(link(at("create","g%04u",i),at("link","h%04u",i)))fatal("relink",at("link","h%04u",i));
		if(unlink(at("grow",LONG_NAME,i))||unlink(at("dst","m%04u",i)))fatal("unlink",at("dst","m%04u",i));
		put(at("grow","g%04u",i));
		put(at("dst","g%04u",i));
		const char*dir=i<MOVED?"moved":"dirs";
		if(rmdir(at(dir,"d%04u",i))||mkdir(at(dir,"g%04u",i),0755))fatal("replace directory",at(dir,"d%04u",i));
		if(unlink(at("sym","y%04u",i))||symlink(target_of("u%04u",i),at("sym","z%04u",i)))
			fatal("replace symlink",at("sym","z%04u",i));
	}
	progress("half removed and refilled",count);
}

static void grow_change(void){
	static const char*const sets[]={"create","link","grow","src","dst","dirs","sym","moved"};
	char path[32];
	for(unsigned i=0;i<sizeof(sets)/sizeof(*sets);i++){
		snprintf(path,sizeof(path),"/mnt/%s",sets[i]);
		make_dir(path);
	}
	fill(0,SMALL);
	verify_filled(SMALL);
	if(failures)stop_guest();
	fill(SMALL,count);
	verify_filled(count);
	if(failures)stop_guest();
	fill_links();
	if(failures)stop_guest();
	churn();
}

static void grow_check(void){
	for(unsigned i=0;i<count;i++){
		const char*dir=i<MOVED?"moved":"dirs";
		if(i&1){
			expect_file(at("create","f%04u",i),word("f%04u",i),2);
			expect_file(at("link","l%04u",i),word("f%04u",i),2);
			expect_file(at("grow",LONG_NAME,i),word("s%04u",i),1);
			expect_file(at("dst","m%04u",i),word("m%04u",i),1);
			expect_dir(at(dir,"d%04u",i),2);
			expect_link(at("sym","y%04u",i),target_of("t%04u",i));
		}else{
			expect_file(at("create","g%04u",i),word("g%04u",i),2);
			expect_file(at("link","h%04u",i),word("g%04u",i),2);
			expect_file(at("grow","g%04u",i),word("g%04u",i),1);
			expect_file(at("dst","g%04u",i),word("g%04u",i),1);
			expect_dir(at(dir,"g%04u",i),2);
			expect_link(at("sym","z%04u",i),target_of("u%04u",i));
		}
	}
	expect_entries("/mnt/create",count);expect_entries("/mnt/link",count);expect_entries("/mnt/grow",count);
	expect_entries("/mnt/dst",count);expect_entries("/mnt/sym",count);
	expect_entries("/mnt/dirs",count-MOVED);expect_entries("/mnt/moved",MOVED);
	expect_dir("/mnt/dirs",count-MOVED+2);
	expect_dir("/mnt/moved",MOVED+2);
	if(casefold)expect_file("/mnt/CREATE/F0001" PAD_UPPER,"f0001" PAD,2);
	progress("checked",count);
}

/* One directory deep into the hash levels, by creation alone. */
static void many_change(void){
	make_dir("/mnt/many");
	for(unsigned i=0;i<count;i++){
		put(at("many","f%04u",i));
		if(!(i%500))progress("created",i);
	}
}

static void many_check(void){
	for(unsigned i=0;i<count;i++)expect_file(at("many","f%04u",i),word("f%04u",i),1);
	progress("read back",count);
	expect_entries("/mnt/many",count);
	progress("listed",count);
}

#define BIG_BLOCKS 1024U
/* More of the big files than the small volume of this case holds at once. */
#define ROUNDS 12U
/* What a few directory blocks may take while the big files come and go. */
#define SLACK 64U

static void space(unsigned long*blocks,unsigned long*files){
	struct statvfs st;
	sync();
	if(statvfs("/mnt",&st))fatal("statvfs","/mnt");
	*blocks=st.f_bfree;
	if(files)*files=st.f_ffree;
}

/* A megabyte a write: every write is a transaction of its own. */
static int put_big(const char*path){
	static char chunk[1<<20];
	int fd=open(path,O_RDWR|O_CREAT|O_EXCL,0644);
	if(fd<0){fail("create",path);return -1;}
	for(unsigned i=0;i<BIG_BLOCKS;){
		for(unsigned n=0;n<256;n++,i++)memset(chunk+n*4096,(int)(i*7+1),4096);
		if(write(fd,chunk,sizeof(chunk))!=(ssize_t)sizeof(chunk)){fail("write",path);break;}
	}
	return fd;
}

static void expect_space(const char*what,unsigned long free_before){
	unsigned long now;
	space(&now,NULL);
	if(now+SLACK<free_before){
		dprintf(2,"F2FS-NS-FAIL: %s keeps %lu blocks\n",what,free_before-now);
		failures++;
	}
}

/* Unlinked inodes give their space back at the last close, and not before. */
static void orphan_change(void){
	unsigned long empty,held,files,files_after;
	char byte=0;
	put("/mnt/keep");
	space(&empty,&files);
	int fd=put_big("/mnt/big");
	if(unlink("/mnt/big"))fatal("unlink","/mnt/big");
	space(&held,NULL);
	if(held+BIG_BLOCKS>empty+SLACK)fail("an open unlinked file lost its blocks","/mnt/big");
	if(pread(fd,&byte,1,(off_t)(BIG_BLOCKS-1)*4096)!=1||byte!=(char)((BIG_BLOCKS-1)*7+1))
		fail("read after unlink","/mnt/big");
	if(close(fd))fatal("close","/mnt/big");
	expect_space("the last close",empty);

	close(put_big("/mnt/target"));
	put("/mnt/small");
	rename_to("/mnt/small","/mnt/target");
	expect_space("a replaced file",empty);

	for(unsigned i=0;i<100;i++)make_dir(at("","e%u",i));
	for(unsigned i=0;i<100;i++)if(rmdir(at("","e%u",i)))fatal("rmdir",at("","e%u",i));
	space(&held,&files_after);
	if(files_after+2<files)fail("removed directories keep their inodes","/mnt");

	/* the volume over, in turn */
	for(unsigned i=0;i<ROUNDS&&!failures;i++){
		int big=put_big("/mnt/again");
		if(big<0)return;
		close(big);
		if(unlink("/mnt/again"))fatal("unlink","/mnt/again");
	}
	expect_space("repeated removal",empty);
}

static void orphan_check(void){
	expect_file("/mnt/keep","keep",1);
	expect_file("/mnt/target","small",1);
}

/*
 * The host left 6000 bytes of 'p' in two files, and junk after them in their
 * last block. Growing a file over that junk must read zeros.
 */
#define OLD_SIZE 6000U

static void expect_grown(const char*path,unsigned size,unsigned mark){
	static uint8_t data[20000];
	int fd=open(path,O_RDONLY);
	if(fd<0||read(fd,data,size)!=(ssize_t)size){fail("read",path);return;}
	close(fd);
	for(unsigned i=0;i<size;i++){
		uint8_t want=i<OLD_SIZE?'p':i==mark?'x':0;
		if(data[i]!=want){
			dprintf(2,"F2FS-NS-FAIL: %s byte %u is %#x, not %#x\n",path,i,data[i],want);
			failures++;
			return;
		}
	}
}

static void tail_change(void){
	int fd=open("/mnt/partial",O_WRONLY);
	if(fd<0||pwrite(fd,"x",1,16384)!=1||close(fd))fatal("write past the end","/mnt/partial");
	if(truncate("/mnt/grown",10000))fatal("truncate","/mnt/grown");
}

static void tail_check(void){
	expect_grown("/mnt/partial",16385,16384);
	expect_grown("/mnt/grown",10000,~0U);
}

/*
 * The host loaded one compressed file that reaches past the first indirect
 * node; compressed inodes use fewer addresses in every node.
 */
#define PACKED_BLOCKS 4096U

static void packed_change(void){}

static void packed_check(void){
	static uint8_t data[4096];
	int fd=open("/mnt/packed",O_RDONLY);
	if(fd<0)fatal("open","/mnt/packed");
	for(unsigned block=0;block<PACKED_BLOCKS;block++){
		ssize_t done=read(fd,data,sizeof(data));
		unsigned i=0;
		while(done==(ssize_t)sizeof(data)&&i<sizeof(data)&&data[i]==(uint8_t)(block*7U+i/256U))i++;
		if(i<sizeof(data)){
			dprintf(2,"F2FS-NS-FAIL: block %u reads %zd, differs at %u errno=%d\n",block,done,i,errno);
			failures++;
			break;
		}
	}
	close(fd);
}

/*
 * The host left junk without the magic in one file's inline xattr area: that
 * file never had xattrs. A list that has the magic is read, and refused.
 */
static void xattr_change(void){}

static void xattr_check(void){
	struct stat st;
	expect_file("/mnt/junk","junk",1);
	if(!stat("/mnt/broken",&st)||errno!=EIO)fail("broken list accepted","/mnt/broken");
	/* a context could follow the bad entry, so this is not a plaintext file */
	if(!stat("/mnt/hidden",&st)||errno!=EIO)fail("unreadable list taken as plaintext","/mnt/hidden");
}

static const struct test_case{
	const char*name;
	void(*change)(void);
	void(*check)(void);
}cases[]={
	{"inline",inline_change,inline_check},
	{"lookup",lookup_change,lookup_check},
	{"replace",replace_change,replace_check},
	{"grow",grow_change,grow_check},
	{"many",many_change,many_check},
	{"orphan",orphan_change,orphan_check},
	{"tail",tail_change,tail_check},
	{"compressed",packed_change,packed_check},
	{"xattr",xattr_change,xattr_check},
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
	casefold=strstr(cmdline,"f2fsns_casefold")!=NULL;
	const char*names=strstr(cmdline,"f2fsns_count=");
	if(names)count=(unsigned)strtoul(names+13,NULL,10);
	const char*found=strstr(cmdline,"f2fsns_case=");
	for(unsigned i=0;found&&i<sizeof(cases)/sizeof(*cases);i++)
		if(!strncmp(found+12,cases[i].name,strlen(cases[i].name)))test=&cases[i];
	if(!test){errno=EINVAL;fatal("case",cmdline);}
	/* compressed volumes mount read-only */
	bool readonly=strstr(cmdline,"f2fsns_case=compressed")!=NULL;
	if(mount("/dev/vda","/mnt","f2fs",readonly?MS_RDONLY:0,
		readonly?"ro":"rw,inline_dentry,inline_data,inline_xattr"))fatal("mount","/dev/vda");
	if(write_phase)test->change();
	test->check();
	if(umount("/mnt"))fatal("unmount","/mnt");
	if(failures)stop_guest();
	dprintf(1,"F2FS-NS-PASS: %s %s\n",test->name,write_phase?"write":"verify");
	stop_guest();
}
