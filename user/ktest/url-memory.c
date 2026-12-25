/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What opening archive URLs keeps in the kernel, as any user can: the content
 * of an entry opened many times, the mounts left behind by many archives and
 * the memory limit of the opener.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);

#define ROOT "/tmp/urlmem"
#define GROUP "/sys/fs/cgroup/urlmem"
#define USER_ID 1000
#define OPENS 1000
// a process has room for 512 descriptors
#define HOLDERS 4
#define ARCHIVES 200
#define SHARED_SIZE (128U<<10)

static void put16(uint8_t*at,unsigned value){
	at[0]=(uint8_t)value,at[1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*at,uint32_t value){
	put16(at,value),put16(at+2,value>>16);
}

static uint8_t content_at(uint8_t seed,size_t at){
	return (uint8_t)(seed+at/4096U+at);
}

static uint32_t content_crc(uint8_t seed,size_t size){
	static uint32_t table[256];
	uint32_t crc=UINT32_MAX;
	if(!table[1])for(unsigned i=0;i<256;i++){
		uint32_t value=i;
		for(unsigned bit=0;bit<8;bit++)value=(value>>1)^((value&1U)?0xedb88320U:0);
		table[i]=value;
	}
	for(size_t i=0;i<size;i++)crc=table[(crc^content_at(seed,i))&0xffU]^(crc>>8);
	return crc^UINT32_MAX;
}

static size_t put_local(uint8_t*at,const char*name,unsigned method,uint32_t crc,uint32_t stored,uint32_t size){
	size_t length=strlen(name);
	memset(at,0,30);
	put32(at,0x04034b50),put16(at+4,20),put16(at+8,method),put16(at+12,0x5c21);
	put32(at+14,crc),put32(at+18,stored),put32(at+22,size),put16(at+26,(unsigned)length);
	memcpy(at+30,name,length);
	return 30+length;
}

// bulk bytes of an extra field, which the archive library keeps and the path index does not see
static size_t put_central(
	uint8_t*at,const char*name,unsigned method,uint32_t crc,uint32_t stored,uint32_t size,uint32_t offset,unsigned bulk
){
	size_t length=strlen(name);
	memset(at,0,46);
	put32(at,0x02014b50),put16(at+4,0x0314),put16(at+6,20),put16(at+10,method),put16(at+14,0x5c21);
	put32(at+16,crc),put32(at+20,stored),put32(at+24,size),put16(at+28,(unsigned)length);
	put16(at+30,bulk),put32(at+38,(uint32_t)0100444<<16),put32(at+42,offset);
	memcpy(at+46,name,length);
	if(bulk){
		memset(at+46+length,0,bulk);
		put16(at+46+length,0xcafe),put16(at+48+length,bulk-4U);
	}
	return 46+length+bulk;
}

// "f" is size bytes in deflate stored blocks; extra empty entries make the index larger
static bool write_bulky(const char*path,uint8_t seed,size_t size,unsigned extras,unsigned bulk){
	size_t blocks=size?(size+65534U)/65535U:1U,stored=size+5U*blocks;
	size_t capacity=30+1+stored+46+1+22+(size_t)extras*(30+46+2*8+bulk);
	uint8_t*image=malloc(capacity),*central=malloc(46+1+(size_t)extras*(46+8+bulk));
	uint32_t crc=content_crc(seed,size);
	size_t at,used=0,done=0;
	char name[16];
	if(!image||!central){
		free(image),free(central);
		return false;
	}
	at=put_local(image,"f",8,crc,(uint32_t)stored,(uint32_t)size);
	for(size_t block=0;block<blocks;block++){
		size_t part=size-done<65535U?size-done:65535U;
		image[at]=block+1==blocks;
		put16(image+at+1,(unsigned)part),put16(image+at+3,~(unsigned)part);
		at+=5;
		for(size_t i=0;i<part;i++)image[at++]=content_at(seed,done+i);
		done+=part;
	}
	used=put_central(central,"f",8,crc,(uint32_t)stored,(uint32_t)size,0,0);
	for(unsigned i=0;i<extras;i++){
		snprintf(name,sizeof(name),"e%u",i);
		used+=put_central(central+used,name,0,0,0,0,(uint32_t)at,bulk);
		at+=put_local(image+at,name,0,0,0,0);
	}
	memcpy(image+at,central,used);
	uint8_t*end=image+at+used;
	memset(end,0,22);
	put32(end,0x06054b50),put16(end+8,extras+1U),put16(end+10,extras+1U);
	put32(end+12,(uint32_t)used),put32(end+16,(uint32_t)at);
	size_t total=at+used+22;
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
	bool written=fd>=0&&write(fd,image,total)==(ssize_t)total;
	if(fd>=0&&close(fd))written=false;
	free(image),free(central);
	return written;
}

static bool write_archive(const char*path,uint8_t seed,size_t size,unsigned extras){
	return write_bulky(path,seed,size,extras,0);
}

// some 24 MiB of central directory behind a small path index
static bool write_heavy(const char*path,uint8_t seed){
	return write_bulky(path,seed,4096,400,60000);
}

static int open_entry(const char*archive){
	char url[128];
	snprintf(url,sizeof(url),"pkgzip://[%s]/f",archive);
	return open(url,O_RDONLY);
}

static bool content_is(int fd,uint8_t seed,size_t size){
	uint8_t data[4096];
	size_t at=0;
	while(at<size){
		ssize_t got=pread(fd,data,sizeof(data),(off_t)at);
		if(got<=0)return false;
		for(ssize_t i=0;i<got;i++)if(data[i]!=content_at(seed,at+(size_t)i))return false;
		at+=(size_t)got;
	}
	return true;
}

static long free_kb(void){
	char text[512],*at;
	int fd=open("/proc/meminfo",O_RDONLY);
	ssize_t got=fd<0?-1:read(fd,text,sizeof(text)-1);
	if(fd>=0)close(fd);
	if(got<=0)return -1;
	text[got]=0;
	at=strstr(text,"MemFree:");
	return at?strtol(at+8,NULL,10):-1;
}

static bool as_user(void){
	return !setgid(USER_ID)&&!setuid(USER_ID);
}

static int exit_status(pid_t pid){
	int status=0;
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// hold one process's share of the opens until the gate closes
static int hold_opens(const char*path,int ready,int gate){
	int fd=-1;
	char byte=0;
	for(unsigned i=0;i<OPENS/HOLDERS;i++)if((fd=open_entry(path))<0){
		printf("  url-memory: open %u failed: %s\n",i,strerror(errno));
		return 1;
	}
	if(write(ready,&byte,1)!=1||read(gate,&byte,1)<0)return 2;
	return content_is(fd,'s',SHARED_SIZE)?0:3;
}

static int many_opens(void){
	static const char path[]=ROOT "/shared.zip";
	pid_t holders[HOLDERS];
	int ready[2],gate[2],result=0;
	char byte;
	if(!as_user()||!write_archive(path,'s',SHARED_SIZE,0)||pipe(ready)||pipe(gate))return 1;
	int first=open_entry(path);
	if(first<0||!content_is(first,'s',SHARED_SIZE))return 2;
	long before=free_kb();
	for(unsigned i=0;i<HOLDERS;i++)if(!(holders[i]=fork())){
		close(ready[0]),close(gate[1]);
		_exit(hold_opens(path,ready[1],gate[0]));
	}
	close(ready[1]),close(gate[0]);
	for(unsigned i=0;i<HOLDERS;i++)if(read(ready[0],&byte,1)!=1)result=3;
	long used=before-free_kb();
	printf("  url-memory: %u more opens took %ld KiB\n",OPENS,used);
	close(gate[1]);
	for(unsigned i=0;i<HOLDERS;i++)if(exit_status(holders[i]))result=4;
	if(!result&&(before<=0||used>=16L*1024))result=5;
	return result;
}

static int many_archives(void){
	char path[64];
	long before=0;
	if(!as_user())return 1;
	for(unsigned i=0;i<=ARCHIVES;i++){
		snprintf(path,sizeof(path),ROOT "/many-%u.zip",i);
		if(!write_archive(path,(uint8_t)i,4096,4000))return 2;
		int fd=open_entry(path);
		if(fd<0||!content_is(fd,(uint8_t)i,4096))return 3;
		close(fd);
		if(unlink(path))return 4;
		if(!i)before=free_kb();
	}
	long used=before-free_kb();
	printf("  url-memory: %u deleted archives left %ld KiB\n",ARCHIVES,used);
	return before>0&&used<48L*1024?0:5;
}

static int heavy_archives(void){
	char path[64];
	if(!as_user())return 1;
	long before=free_kb();
	for(unsigned i=0;i<8;i++){
		snprintf(path,sizeof(path),ROOT "/heavy-%u.zip",i);
		if(!write_heavy(path,(uint8_t)i))return 2;
		int fd=open_entry(path);
		if(fd<0||!content_is(fd,(uint8_t)i,4096))return 3;
		close(fd);
		if(unlink(path))return 4;
	}
	long used=before-free_kb();
	printf("  url-memory: 8 deleted heavy archives left %ld KiB\n",used);
	return before>0&&used<150L*1024?0:5;
}

static int held_entry(void){
	static const char path[]=ROOT "/held.zip";
	char other[64];
	if(!as_user()||!write_archive(path,'h',SHARED_SIZE,0))return 1;
	int fd=open_entry(path);
	if(fd<0)return 2;
	for(unsigned i=0;i<48;i++){
		snprintf(other,sizeof(other),ROOT "/other-%u.zip",i);
		if(!write_archive(other,(uint8_t)i,4096,100))return 3;
		int extra=open_entry(other);
		if(extra<0||!content_is(extra,(uint8_t)i,4096))return 4;
		close(extra);
		unlink(other);
	}
	int again=open_entry(path);
	return again>=0&&content_is(fd,'h',SHARED_SIZE)&&content_is(again,'h',SHARED_SIZE)?0:5;
}

static int racing_opens(unsigned worker){
	char path[64];
	if(!as_user())return 1;
	unsigned state=worker*7919U+1U;
	for(unsigned i=0;i<400;i++){
		state=state*1103515245U+12345U;
		unsigned which=(state>>16)%24U;
		snprintf(path,sizeof(path),ROOT "/race-%u.zip",which);
		int fd=open_entry(path);
		if(fd<0)return 2;
		if(!content_is(fd,(uint8_t)which,8192))return 3;
		close(fd);
	}
	return 0;
}

static bool write_text(const char*path,const char*text){
	int fd=open(path,O_WRONLY);
	bool written=fd>=0&&write(fd,text,strlen(text))==(ssize_t)strlen(text);
	if(fd>=0&&close(fd))written=false;
	return written;
}

static int limited_open(void){
	if(!write_text(GROUP "/cgroup.procs","0")||!as_user())return 1;
	int fd=open_entry(ROOT "/large.zip");
	if(fd>=0||errno!=ENOMEM)return 2;
	fd=open_entry(ROOT "/small.zip");
	return fd>=0&&content_is(fd,'l',4096)?0:3;
}

static int limited_heavy(void){
	if(!write_text(GROUP "/cgroup.procs","0")||!as_user())return 1;
	int fd=open_entry(ROOT "/limit-heavy.zip");
	if(fd>=0)return 2;
	return errno==ENOMEM?0:3;
}

static void test_limit(void){
	ktest_check(write_archive(ROOT "/large.zip",'L',8U<<20,0)&&write_archive(ROOT "/small.zip",'l',4096,0),
		"url-memory: create archives for a limited group");
	(void)write_text("/sys/fs/cgroup/cgroup.subtree_control","+memory");
	(void)mkdir(GROUP,0755);
	ktest_check(write_text(GROUP "/memory.max","4194304"),"url-memory: limit a group");
	pid_t child=fork();
	if(!child)_exit(limited_open());
	ktest_check(exit_status(child)==0,"url-memory: content beyond the opener's memory limit fails with ENOMEM");
	ktest_check(write_heavy(ROOT "/limit-heavy.zip",'H')&&write_text(GROUP "/memory.max","16777216"),
		"url-memory: an archive whose directory exceeds the group limit");
	if(!(child=fork()))_exit(limited_heavy());
	ktest_check(exit_status(child)==0,"url-memory: the archive directory counts against the opener's limit");
	(void)unlink(ROOT "/limit-heavy.zip");
	(void)rmdir(GROUP);
}

void test_url_memory(void){
	pid_t child,workers[4];
	bool raced=true;
	(void)mkdir(ROOT,0777);
	ktest_check(!chmod(ROOT,0777),"url-memory: a directory for any user");
	if(!(child=fork()))_exit(many_opens());
	ktest_check(exit_status(child)==0,"url-memory: opens of one entry share its content");
	if(!(child=fork()))_exit(many_archives());
	ktest_check(exit_status(child)==0,"url-memory: deleted archives do not stay mounted without bound");
	if(!(child=fork()))_exit(heavy_archives());
	ktest_check(exit_status(child)==0,"url-memory: unused archive directories stay within the bound");
	if(!(child=fork()))_exit(held_entry());
	ktest_check(exit_status(child)==0,"url-memory: an entry in use keeps its content while others come and go");
	for(unsigned i=0;i<24;i++){
		char path[64];
		snprintf(path,sizeof(path),ROOT "/race-%u.zip",i);
		if(!write_archive(path,(uint8_t)i,8192,200))raced=false;
	}
	for(unsigned i=0;i<4;i++)if(!(workers[i]=fork()))_exit(racing_opens(i));
	for(unsigned i=0;i<4;i++)if(exit_status(workers[i]))raced=false;
	ktest_check(raced,"url-memory: opens, closes and eviction run together");
	test_limit();
}
