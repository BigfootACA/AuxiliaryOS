/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<sched.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include<unistd.h>

#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE 2U
#endif
#ifndef AT_SYMLINK_FOLLOW
#define AT_SYMLINK_FOLLOW 0x400
#endif

#define NAMES 300U
#define WORKERS 4U
#define ROUNDS 400U
#define PIECE 65536U

extern void ktest_check(bool ok,const char*what);

struct link_record{
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

typedef bool(*link_visit)(int fd,const struct link_record*record,void*context);

// hand each entry over in small batches, and say how many there were
static int read_names(int fd,link_visit visit,void*context){
	uint64_t buffer[64];
	ssize_t length;
	int count=0;
	if(lseek(fd,0,SEEK_SET))return -1;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0&&count<4096)for(ssize_t at=0;at<length;){
		struct link_record*record=(void*)((char*)buffer+at);
		at+=record->reclen;
		if(record->name[0]=='.')continue;
		if(!visit(fd,record,context))return -1;
		count++;
	}
	return length?-1:count;
}

static bool make(int fd,const char*name,const char*text,mode_t mode){
	int fo=openat(fd,name,O_WRONLY|O_CREAT|O_EXCL,0600);
	if(fo<0)return false;
	bool ok=write(fo,text,strlen(text))==(ssize_t)strlen(text)&&!fchmod(fo,mode);
	return !close(fo)&&ok;
}

static bool holds(int fd,const char*name,const char*text){
	char buffer[16]={0};
	int fo=openat(fd,name,O_RDONLY);
	if(fo<0)return false;
	bool ok=read(fo,buffer,sizeof(buffer)-1)==(ssize_t)strlen(text)&&!strcmp(buffer,text);
	return !close(fo)&&ok;
}

static bool fails(int result,int expected){
	return result<0&&errno==expected;
}

static bool hard(int fd,const char*from,const char*to){
	return !linkat(fd,from,fd,to,0);
}

static bool absent(int fd,const char*name){
	return fails(faccessat(fd,name,F_OK,AT_SYMLINK_NOFOLLOW),ENOENT);
}

static unsigned links(int fd,const char*name){
	struct stat st;
	return fstatat(fd,name,&st,AT_SYMLINK_NOFOLLOW)?~0U:(unsigned)st.st_nlink;
}

static ino_t inode(int fd,const char*name){
	struct stat st;
	return fstatat(fd,name,&st,AT_SYMLINK_NOFOLLOW)?0:st.st_ino;
}

static bool later(int64_t sec,long nsec,int64_t before,long before_nsec){
	return sec>before||(sec==before&&nsec>before_nsec);
}

static bool succeeds(pid_t pid){
	int status;
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static void link_names(int fd){
	struct stat before,dir,after,parent;
	char buffer[8]={0};
	ktest_check(make(fd,"a","one",0600)&&links(fd,"a")==1&&!mkdirat(fd,"sub",0755),"create a file to link");
	ktest_check(!fstatat(fd,"a",&before,0)&&!fstatat(fd,"sub",&dir,0)&&!usleep(20000)&&hard(fd,"a","sub/b"),
		"link a file into another directory");
	ktest_check(links(fd,"a")==2&&links(fd,"sub/b")==2&&inode(fd,"a")==inode(fd,"sub/b"),
		"both names are one inode with two links");
	ktest_check(!fstatat(fd,"a",&after,0)&&!fstatat(fd,"sub",&parent,0)&&
		later(after.st_ctime,after.st_ctime_nsec,before.st_ctime,before.st_ctime_nsec)&&
		after.st_mtime==before.st_mtime&&after.st_mtime_nsec==before.st_mtime_nsec&&
		later(parent.st_mtime,parent.st_mtime_nsec,dir.st_mtime,dir.st_mtime_nsec),
		"a link changes the inode and modifies the directory");
	int fo=openat(fd,"sub/b",O_WRONLY|O_TRUNC);
	ktest_check(fo>=0&&write(fo,"two",3)==3&&!close(fo)&&holds(fd,"a","two"),
		"what is written through one name is read through the other");
	ktest_check(!fchmodat(fd,"a",0640,0)&&!fstatat(fd,"sub/b",&after,0)&&(after.st_mode&07777)==0640,
		"the mode belongs to the inode");
	ktest_check(fails(linkat(fd,"a",fd,"sub/b",0),EEXIST)&&fails(linkat(fd,"a",fd,"a",0),EEXIST)&&links(fd,"a")==2,
		"a name in use is not linked over");
	ktest_check(fails(linkat(fd,"sub",fd,"dir",0),EPERM)&&absent(fd,"dir"),"a directory is not linked");
	ktest_check(fails(linkat(fd,"missing",fd,"c",0),ENOENT)&&fails(linkat(fd,"a",fd,"a/c",0),ENOTDIR),
		"a missing source and a parent that is no directory are refused");
	fo=openat(fd,"a",O_RDONLY);
	usleep(20000);
	ktest_check(!fstatat(fd,"a",&before,0)&&!unlinkat(fd,"a",0)&&absent(fd,"a")&&links(fd,"sub/b")==1&&
		holds(fd,"sub/b","two"),"the first name goes and the file stays");
	ktest_check(!fstatat(fd,"sub/b",&after,0)&&
		later(after.st_ctime,after.st_ctime_nsec,before.st_ctime,before.st_ctime_nsec),
		"an unlink changes the inode that stays");
	ktest_check(!unlinkat(fd,"sub/b",0)&&!fstat(fo,&after)&&!after.st_nlink&&
		read(fo,buffer,sizeof(buffer))==3&&!strcmp(buffer,"two"),
		"an open file without a name keeps its contents");
	if(fo>=0)close(fo);
	ktest_check(!symlinkat("nowhere",fd,"soft")&&hard(fd,"soft","soft2")&&links(fd,"soft")==2&&
		readlinkat(fd,"soft2",buffer,sizeof(buffer))==7&&!memcmp(buffer,"nowhere",7),
		"a symbolic link is linked itself");
	ktest_check(fails(linkat(fd,"soft",fd,"soft3",AT_SYMLINK_FOLLOW),ENOENT),"unless it is to be followed");
	ktest_check(!mknodat(fd,"pipe",S_IFIFO|0600,0)&&hard(fd,"pipe","pipe2")&&links(fd,"pipe2")==2,"a named pipe is linked");
	unlinkat(fd,"soft",0),unlinkat(fd,"soft2",0),unlinkat(fd,"pipe",0),unlinkat(fd,"pipe2",0);
	unlinkat(fd,"sub",AT_REMOVEDIR);
}

static void link_directories(int fd){
	bool ok=!mkdirat(fd,"d1",0755)&&!mkdirat(fd,"d2",0755)&&links(fd,"d1")==2&&
		!mkdirat(fd,"d1/x",0755)&&!mkdirat(fd,"d1/y",0755)&&make(fd,"d1/file","f",0600);
	ktest_check(ok&&links(fd,"d1")==4,"a directory counts itself and its directories");
	ktest_check(!renameat(fd,"d1/x",fd,"d2/x")&&links(fd,"d1")==3&&links(fd,"d2")==3,
		"a directory that moves takes its link along");
	ktest_check(!syscall(SYS_renameat2,fd,"d1/file",fd,"d2/x",RENAME_EXCHANGE)&&links(fd,"d1")==4&&links(fd,"d2")==2,
		"and so does one that is exchanged with a file");
	ktest_check(!renameat(fd,"d1/file",fd,"d1/y")&&links(fd,"d1")==3,"a directory replaced by another gives its link up");
	ktest_check(!unlinkat(fd,"d1/y",AT_REMOVEDIR)&&links(fd,"d1")==2,"and so does one that is removed");
	unlinkat(fd,"d2/x",0),unlinkat(fd,"d1",AT_REMOVEDIR),unlinkat(fd,"d2",AT_REMOVEDIR);
}

static void link_rename(int fd){
	bool ok=make(fd,"a","one",0600)&&hard(fd,"a","b")&&make(fd,"c","two",0600)&&hard(fd,"c","d");
	ktest_check(ok,"two files with two names each");
	ktest_check(!renameat(fd,"a",fd,"b")&&links(fd,"a")==2&&links(fd,"b")==2,
		"renaming one name of a file to another does nothing");
	ktest_check(!syscall(SYS_renameat2,fd,"a",fd,"b",RENAME_EXCHANGE)&&links(fd,"a")==2,
		"and neither does exchanging them");
	ktest_check(!syscall(SYS_renameat2,fd,"a",fd,"c",RENAME_EXCHANGE)&&holds(fd,"a","two")&&holds(fd,"c","one")&&
		holds(fd,"b","one")&&holds(fd,"d","two")&&links(fd,"a")==2&&links(fd,"b")==2,
		"an exchange swaps two names and leaves the others");
	ktest_check(!renameat(fd,"a",fd,"c")&&absent(fd,"a")&&holds(fd,"c","two")&&links(fd,"c")==2&&
		holds(fd,"b","one")&&links(fd,"b")==1,"a replaced name takes one link from its file");
	ktest_check(!renameat(fd,"d",fd,"e")&&links(fd,"e")==2&&absent(fd,"d")&&holds(fd,"c","two"),
		"a new name for one link leaves the other");
	unlinkat(fd,"b",0),unlinkat(fd,"c",0),unlinkat(fd,"e",0);
}

static bool link_as_user(int fd){
	return !setgroups(0,NULL)&&!setresgid(1000,1000,1000)&&!setresuid(1000,1000,1000)&&
		fails(linkat(fd,"secret",fd,"open/1",0),EPERM)&&fails(linkat(fd,"readable",fd,"open/2",0),EPERM)&&
		fails(linkat(fd,"setuid",fd,"open/3",0),EPERM)&&fails(linkat(fd,"pipe",fd,"open/4",0),EPERM)&&
		!linkat(fd,"shared",fd,"open/5",0)&&!linkat(fd,"own",fd,"open/6",0)&&
		fails(linkat(fd,"own",fd,"closed/7",0),EACCES);
}

static void link_protected(int fd){
	bool ok=!mkdirat(fd,"open",0755)&&!fchmodat(fd,"open",0777,0)&&!mkdirat(fd,"closed",0755)&&
		make(fd,"secret","s",0600)&&make(fd,"readable","r",0644)&&make(fd,"setuid","u",04777)&&
		make(fd,"shared","w",0666)&&make(fd,"own","o",0400)&&!fchownat(fd,"own",1000,1000,0)&&
		!mknodat(fd,"pipe",S_IFIFO|0666,0)&&!fchmodat(fd,"pipe",0666,0);
	pid_t pid=ok?fork():-1;
	if(!pid)_exit(link_as_user(fd)?0:1);
	ktest_check(succeeds(pid),"a user links own files and those it may write, but no setuid or special file");
	ktest_check(links(fd,"secret")==1&&links(fd,"setuid")==1&&links(fd,"shared")==2&&links(fd,"own")==2,
		"and what was refused left no link");
	unlinkat(fd,"open/5",0),unlinkat(fd,"open/6",0);
	unlinkat(fd,"open",AT_REMOVEDIR),unlinkat(fd,"closed",AT_REMOVEDIR);
	unlinkat(fd,"secret",0),unlinkat(fd,"readable",0),unlinkat(fd,"setuid",0);
	unlinkat(fd,"shared",0),unlinkat(fd,"own",0),unlinkat(fd,"pipe",0);
}

static void link_mounts(int fd,const char*path){
	char here[96],there[96];
	snprintf(here,sizeof(here),"%s/here",path);
	snprintf(there,sizeof(there),"%s/there",path);
	bool ok=make(fd,"a","one",0600)&&!mkdirat(fd,"here",0755)&&!mkdirat(fd,"there",0755)&&
		!mount(NULL,there,"tmpfs",0,NULL)&&!mount(path,here,NULL,MS_BIND,NULL);
	ktest_check(ok,"mount another tmpfs and the same one again");
	ktest_check(fails(linkat(fd,"a",fd,"there/a",0),EXDEV),"a link does not reach another filesystem");
	ktest_check(fails(linkat(fd,"a",fd,"here/b",0),EXDEV)&&absent(fd,"b"),"nor another mount of the same one");
	ktest_check(fails(linkat(fd,"there",fd,"b",0),EXDEV),"and that counts before it being a directory");
	ktest_check(hard(fd,"here/a","here/b")&&links(fd,"b")==2,"a link within the other mount is one of the filesystem");
	umount2(here,MNT_DETACH),umount2(there,MNT_DETACH);
	unlinkat(fd,"here",AT_REMOVEDIR),unlinkat(fd,"there",AT_REMOVEDIR);
	unlinkat(fd,"a",0),unlinkat(fd,"b",0);
}

/* How much a file can still grow, in pieces. */
static unsigned room(int fd){
	static char piece[PIECE];
	unsigned count=0;
	int fo=openat(fd,"room",O_WRONLY|O_CREAT|O_EXCL,0600);
	if(fo<0)return ~0U;
	while(count<64&&write(fo,piece,PIECE)==(ssize_t)PIECE)count++;
	close(fo);
	unlinkat(fd,"room",0);
	return count;
}

static void link_quota(void){
	char path[64],name[32];
	static char piece[PIECE];
	snprintf(path,sizeof(path),"/tmp/ktest-hardlink-quota-%d",(int)getpid());
	bool ok=!mkdir(path,0755)&&!mount(NULL,path,"tmpfs",0,"size=1m");
	int fd=ok?open(path,O_RDONLY|O_DIRECTORY):-1;
	ktest_check(fd>=0&&room(fd)==16,"mount a tmpfs of one megabyte");
	if(fd>=0){
		int fo=openat(fd,"data",O_RDWR|O_CREAT|O_EXCL,0600);
		ok=fo>=0;
		for(unsigned i=0;i<10;i++)ok=ok&&write(fo,piece,PIECE)==(ssize_t)PIECE;
		for(unsigned i=0;i<20;i++){
			snprintf(name,sizeof(name),"link-%u",i);
			ok=ok&&hard(fd,"data",name);
		}
		ktest_check(ok&&links(fd,"data")==21&&room(fd)==6,"twenty links take the space of one file");
		ok=!unlinkat(fd,"data",0);
		for(unsigned i=0;i<19;i++){
			snprintf(name,sizeof(name),"link-%u",i);
			ok=ok&&!unlinkat(fd,name,0);
		}
		ktest_check(ok&&links(fd,"link-19")==1&&room(fd)==6,"which it keeps until the last name");
		ktest_check(!unlinkat(fd,"link-19",0)&&room(fd)==6,"and then until it is closed");
		if(fo>=0)close(fo);
		ktest_check(room(fd)==16,"which gives all of it back once");
		close(fd);
	}
	umount2(path,MNT_DETACH);
	rmdir(path);
}

static bool visit_unlink(int fd,const struct link_record*record,void*context){
	static unsigned char seen[NAMES];
	unsigned id=(unsigned)strtoul(record->name,NULL,10);
	return id<NAMES&&!seen[id]++&&record->ino==*(ino_t*)context&&!unlinkat(fd,record->name,0);
}

/* Unlink every entry as it is listed; each name turns up once, all with one inode. */
static void link_listing(int fd){
	char name[32];
	bool ok=!mkdirat(fd,"many",0755)&&make(fd,"base","one",0600);
	for(unsigned i=0;i<NAMES&&ok;i++){
		snprintf(name,sizeof(name),"many/%u",i);
		ok=hard(fd,"base",name);
	}
	ktest_check(ok&&links(fd,"base")==NAMES+1,"give a file many names in one directory");
	int many=openat(fd,"many",O_RDONLY|O_DIRECTORY);
	ino_t base=inode(fd,"base");
	ktest_check(read_names(many,visit_unlink,&base)==NAMES&&links(fd,"base")==1,
		"unlinking each name as it is read meets every one once");
	if(many>=0)close(many);
	ktest_check(!unlinkat(fd,"many",AT_REMOVEDIR)&&holds(fd,"base","one"),"and empties the directory in one pass");
	unlinkat(fd,"base",0);
}

static bool race_failed(unsigned worker,unsigned round,const char*step){
	int error=errno;
	printf("  worker %u round %u: %s: %s (%d)\n",worker,round,step,strerror(error),error);
	fflush(stdout);
	return false;
}

static bool race_names(int fd,unsigned worker){
	char own[32],moved[32],file[32];
	snprintf(own,sizeof(own),"race/own-%u",worker);
	snprintf(moved,sizeof(moved),"race/moved-%u",worker);
	snprintf(file,sizeof(file),"race/file-%u",worker);
	for(unsigned i=0;i<ROUNDS;i++){
		errno=0;
		if(!hard(fd,"base",own))return race_failed(worker,i,"link own name");
		if(links(fd,own)<2)return race_failed(worker,i,"count links of own name");
		if(!holds(fd,own,"one"))return race_failed(worker,i,"read own name");
		// every worker wants this name, and whoever has it loses it to any other
		if(linkat(fd,"base",fd,"race/shared",0)&&errno!=EEXIST)return race_failed(worker,i,"link shared name");
		if(renameat(fd,own,fd,moved))return race_failed(worker,i,"rename own name");
		if(links(fd,moved)<2)return race_failed(worker,i,"count links of renamed name");
		if(unlinkat(fd,"race/shared",0)&&errno!=ENOENT)return race_failed(worker,i,"unlink shared name");
		if(unlinkat(fd,moved,0))return race_failed(worker,i,"unlink renamed name");
		// a file with this name only, which others replace and unlink meanwhile
		if(!make(fd,file,"own",0600))return race_failed(worker,i,"create own file");
		if(renameat(fd,file,fd,"race/taken"))return race_failed(worker,i,"rename own file over another");
		if(unlinkat(fd,"race/taken",0)&&errno!=ENOENT)return race_failed(worker,i,"unlink replaced file");
	}
	return true;
}

static bool visit_standing(int fd,const struct link_record*record,void*context){
	(void)fd;
	*(unsigned*)context+=!strncmp(record->name,"stay-",5);
	return true;
}

static bool race_listing(int fd,int done){
	char byte;
	bool ok=true;
	int race=openat(fd,"race",O_RDONLY|O_DIRECTORY);
	while(ok&&read(done,&byte,1)<0&&errno==EAGAIN){
		unsigned standing=0;
		ok=read_names(race,visit_standing,&standing)>=16&&standing==16;
	}
	return !close(race)&&ok;
}

static void link_race(int fd){
	char name[32];
	pid_t pid[WORKERS],reader;
	int done[2]={-1,-1};
	bool ok=!mkdirat(fd,"race",0755)&&make(fd,"base","one",0600)&&!pipe2(done,O_NONBLOCK|O_CLOEXEC);
	for(unsigned i=0;i<16&&ok;i++){
		snprintf(name,sizeof(name),"race/stay-%u",i);
		ok=hard(fd,"base",name);
	}
	ktest_check(ok,"names for several processes to change");
	if(!ok)return;
	reader=fork();
	if(!reader){
		close(done[1]);
		_exit(race_listing(fd,done[0])?0:1);
	}
	close(done[0]);
	for(unsigned i=0;i<WORKERS;i++){
		pid[i]=fork();
		if(!pid[i])_exit(race_names(fd,i)?0:1);
	}
	for(unsigned i=0;i<WORKERS;i++)ok=succeeds(pid[i])&&ok;
	close(done[1]);
	ktest_check(ok,"processes link, rename and unlink names of one file together");
	ktest_check(succeeds(reader),"while a listing always has the names that stay");
	ktest_check(absent(fd,"race/shared")&&links(fd,"base")==17&&holds(fd,"base","one"),
		"and the link count is exact afterwards");
	for(unsigned i=0;i<16;i++){
		snprintf(name,sizeof(name),"race/stay-%u",i);
		unlinkat(fd,name,0);
	}
	ktest_check(links(fd,"base")==1&&!unlinkat(fd,"race",AT_REMOVEDIR)&&!unlinkat(fd,"base",0),
		"and nothing is left behind");
}

static bool take_names(int fd,unsigned*taken){
	char name[32];
	for(unsigned i=0;i<NAMES;i++){
		snprintf(name,sizeof(name),"names/%u",i);
		if(!unlinkat(fd,name,0))__atomic_add_fetch(taken,1,__ATOMIC_RELAXED);
		else if(errno!=ENOENT)return race_failed(getpid(),i,"unlink a name everyone wants");
	}
	return true;
}

static bool empty_directories(int fd,bool children){
	char name[32];
	unsigned waits=0;
	for(unsigned i=0;i<NAMES;i++){
		snprintf(name,sizeof(name),children?"names/%u/child":"names/%u",i);
		if(children){
			if(unlinkat(fd,name,0))return race_failed(0,i,"unlink a child of a directory being removed");
		}else while(unlinkat(fd,name,AT_REMOVEDIR)){
			// the other one may have given up on the child
			if(errno!=ENOTEMPTY||++waits>1000000)return race_failed(1,i,"remove a directory whose child goes");
			sched_yield();
		}
	}
	return true;
}

static bool swing_directory(int fd,int done){
	bool ok=true;
	for(unsigned i=0;i<ROUNDS&&ok;i++)if(renameat(fd,i%2?"names/b":"names/a",fd,i%2?"names/a":"names/b"))
		ok=race_failed(0,i,"rename a directory whose child goes");
	close(done);
	return ok;
}

static bool change_child(int fd,int done){
	char byte;
	int dir=openat(fd,"names/a",O_RDONLY|O_DIRECTORY);
	unsigned round=0;
	bool ok=dir>=0;
	while(ok&&read(done,&byte,1)<0&&errno==EAGAIN){
		if(!make(dir,"child","x",0600))ok=race_failed(1,round,"create in a directory being renamed");
		else if(unlinkat(dir,"child",0))ok=race_failed(1,round,"unlink in a directory being renamed");
		round++;
	}
	return !close(dir)&&ok;
}

/* Whoever meets a removal waits for it and then sees what it left, never EBUSY. */
static void unlink_race(int fd){
	char name[32];
	pid_t pid[WORKERS];
	int done[2]={-1,-1};
	unsigned*taken=mmap(NULL,sizeof(*taken),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	bool ok=taken!=MAP_FAILED&&!mkdirat(fd,"names",0755);
	for(unsigned i=0;i<NAMES&&ok;i++){
		snprintf(name,sizeof(name),"names/%u",i);
		ok=make(fd,name,"x",0600);
	}
	ktest_check(ok,"names for several processes to remove");
	if(!ok)return;
	for(unsigned i=0;i<WORKERS;i++){
		pid[i]=fork();
		if(!pid[i])_exit(take_names(fd,taken)?0:1);
	}
	for(unsigned i=0;i<WORKERS;i++)ok=succeeds(pid[i])&&ok;
	ktest_check(ok&&*taken==NAMES,"each name goes once, and the others find nothing");
	munmap(taken,sizeof(*taken));
	// each part starts afresh, whatever the one before it left
	ok=true;
	for(unsigned i=0;i<NAMES&&ok;i++){
		snprintf(name,sizeof(name),"names/%u",i);
		unlinkat(fd,name,0);
		ok=!mkdirat(fd,name,0755);
		snprintf(name,sizeof(name),"names/%u/child",i);
		ok=ok&&make(fd,name,"x",0600);
	}
	for(unsigned i=0;i<2;i++){
		pid[i]=fork();
		if(!pid[i])_exit(ok&&empty_directories(fd,i)?0:1);
	}
	for(unsigned i=0;i<2;i++)ok=succeeds(pid[i])&&ok;
	ktest_check(ok,"a directory goes as soon as its last child has");
	for(unsigned i=0;i<NAMES&&!ok;i++){
		snprintf(name,sizeof(name),"names/%u/child",i);
		unlinkat(fd,name,0);
		snprintf(name,sizeof(name),"names/%u",i);
		unlinkat(fd,name,AT_REMOVEDIR);
	}
	ok=!mkdirat(fd,"names/a",0755)&&!pipe2(done,O_NONBLOCK|O_CLOEXEC);
	pid[0]=fork();
	if(!pid[0]){
		close(done[1]);
		_exit(ok&&change_child(fd,done[0])?0:1);
	}
	close(done[0]);
	pid[1]=fork();
	if(!pid[1])_exit(ok&&swing_directory(fd,done[1])?0:1);
	close(done[1]);
	for(unsigned i=0;i<2;i++)ok=succeeds(pid[i])&&ok;
	ktest_check(ok,"a directory is renamed while files in it come and go");
	if(!ok){
		unlinkat(fd,"names/a/child",0);
		unlinkat(fd,"names/b/child",0);
		unlinkat(fd,"names/b",AT_REMOVEDIR);
	}
	ktest_check(!unlinkat(fd,"names/a",AT_REMOVEDIR)&&!unlinkat(fd,"names",AT_REMOVEDIR),"and it is empty in the end");
}

void test_hardlink(void){
	char path[64];
	snprintf(path,sizeof(path),"/tmp/ktest-hardlink-%d",(int)getpid());
	bool mounted=!mkdir(path,0755)&&!mount(NULL,path,"tmpfs",0,NULL);
	int fd=mounted?open(path,O_RDONLY|O_DIRECTORY):-1;
	ktest_check(fd>=0,"mount a tmpfs for hard links");
	if(fd>=0){
		link_names(fd);
		link_directories(fd);
		link_rename(fd);
		link_protected(fd);
		link_mounts(fd,path);
		link_quota();
		link_listing(fd);
		link_race(fd);
		unlink_race(fd);
		close(fd);
	}
	if(mounted)umount2(path,MNT_DETACH);
	rmdir(path);
}
