/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<syscall.h>
#include<unistd.h>

#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE 2U
#endif

#define FILES 600U
#define SMALL 256U

extern void ktest_check(bool ok,const char*what);

struct dir_record{
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

typedef bool(*dir_visit)(int fd,unsigned id,int64_t off);

static uint8_t seen[FILES*2];
static unsigned visited;
static int64_t offsets[FILES];
static unsigned order[FILES];

static void entry_name(char*name,size_t size,unsigned id){
	snprintf(name,size,"entry-%04u",id);
}

static bool entry_make(int fd,unsigned id){
	char name[32];
	entry_name(name,sizeof(name),id);
	int fo=openat(fd,name,O_WRONLY|O_CREAT|O_EXCL,0600);
	return fo>=0&&!close(fo);
}

static bool entry_unlink(int fd,unsigned id){
	char name[32];
	entry_name(name,sizeof(name),id);
	return !unlinkat(fd,name,0);
}

static bool entry_rename(int fd,unsigned from,unsigned to,unsigned flags){
	char source[32],target[32];
	entry_name(source,sizeof(source),from);
	entry_name(target,sizeof(target),to);
	return !syscall(SYS_renameat2,fd,source,fd,target,flags);
}

/* Read one small batch, then hand its entries over, as a tool that empties a directory does. */
static ssize_t read_batch(int fd,dir_visit visit,bool*ok){
	uint64_t buffer[SMALL/sizeof(uint64_t)];
	unsigned ids[SMALL/sizeof(struct dir_record)],count=0;
	int64_t off[SMALL/sizeof(struct dir_record)];
	ssize_t length=getdents64(fd,buffer,sizeof(buffer));
	for(ssize_t at=0;at<length;){
		struct dir_record*record=(void*)((char*)buffer+at);
		unsigned id=FILES*2;
		if(sscanf(record->name,"entry-%u",&id)!=1||id>=FILES*2)*ok=false;
		else ids[count]=id,off[count++]=record->off;
		at+=record->reclen;
	}
	for(unsigned i=0;i<count;i++){
		seen[ids[i]]++,visited++;
		if(visit&&!visit(fd,ids[i],off[i]))*ok=false;
	}
	return length;
}

static bool read_all(int fd,dir_visit visit){
	bool ok=true;
	ssize_t length;
	while((length=read_batch(fd,visit,&ok))>0&&visited<FILES*8);
	return ok&&!length;
}

static bool seen_once(unsigned first,unsigned end){
	unsigned missing=0,repeated=0;
	for(unsigned i=first;i<end;i++)missing+=!seen[i],repeated+=seen[i]>1;
	if(missing||repeated)printf("  %u entries missing, %u repeated\n",missing,repeated);
	return !missing&&!repeated;
}

static void restart(int fd){
	memset(seen,0,sizeof(seen));
	visited=0;
	lseek(fd,0,SEEK_SET);
}

static int dir_open(int root,const char*name,unsigned files){
	bool ok=!mkdirat(root,name,0700);
	int fd=ok?openat(root,name,O_RDONLY|O_DIRECTORY):-1;
	if(fd<0)return -1;
	for(unsigned i=0;i<files&&ok;i++)ok=entry_make(fd,i);
	restart(fd);
	if(ok)return fd;
	close(fd);
	return -1;
}

static bool visit_unlink(int fd,unsigned id,int64_t off){
	(void)off;
	return entry_unlink(fd,id);
}

static bool visit_record(int fd,unsigned id,int64_t off){
	(void)fd;
	if(visited>FILES)return false;
	order[visited-1]=id,offsets[visited-1]=off;
	return true;
}

static bool visit_create(int fd,unsigned id,int64_t off){
	(void)off;
	return id>=FILES||entry_make(fd,FILES+id);
}

static bool visit_rename(int fd,unsigned id,int64_t off){
	(void)off;
	return id>=FILES||entry_rename(fd,id,FILES+id,0);
}

static void delete_while_reading(int root){
	int fd=dir_open(root,"delete",FILES);
	ktest_check(fd>=0,"directory of entries to delete");
	if(fd<0)return;
	ktest_check(read_all(fd,visit_unlink)&&seen_once(0,FILES),
		"deleting each batch of a directory neither skips nor repeats an entry");
	ktest_check(!unlinkat(root,"delete",AT_REMOVEDIR),"one pass empties the directory");
	close(fd);
}

static void seek_positions(int root){
	const unsigned middle=FILES/2;
	int fd=dir_open(root,"seek",FILES);
	bool ok=true;
	ktest_check(fd>=0,"directory of entries to seek in");
	if(fd<0)return;
	ktest_check(read_all(fd,visit_record)&&seen_once(0,FILES),"record the position of every entry");
	for(unsigned i=0;i<FILES&&ok;i++)
		ok=offsets[i]>(i?offsets[i-1]:0)&&offsets[i]<=INT32_MAX;
	ktest_check(ok,"directory positions grow and fit a 32-bit off_t");
	ktest_check(lseek(fd,0,SEEK_CUR)==offsets[FILES-1],"the descriptor reports its directory position");
	restart(fd);
	ktest_check(read_all(fd,NULL)&&seen_once(0,FILES),"seeking to zero reads the directory again");
	ok=true;
	for(unsigned i=0;i<=middle;i++)ok=entry_unlink(fd,order[i])&&ok;
	restart(fd);
	ktest_check(ok&&lseek(fd,offsets[middle],SEEK_SET)==offsets[middle]&&
		read_batch(fd,NULL,&ok)>0&&ok&&seen[order[middle+1]]==1,
		"a saved position survives deleting everything before it");
	ok=read_all(fd,NULL);
	for(unsigned i=0;i<FILES;i++)ok=ok&&seen[order[i]]==(i>middle);
	ktest_check(ok,"and continues with exactly the entries after it");
	ktest_check(lseek(fd,offsets[middle-1],SEEK_SET)==offsets[middle-1]&&
		lseek(fd,0,SEEK_CUR)==offsets[middle-1],"SEEK_CUR returns the position just set");
	for(unsigned i=middle+1;i<FILES;i++)entry_unlink(fd,order[i]);
	restart(fd);
	ktest_check(read_all(fd,NULL)&&!visited,"an emptied directory lists nothing");
	unlinkat(root,"seek",AT_REMOVEDIR);
	close(fd);
}

/* A position from the end of a directory means what the same one from its start does. */
static void seek_end(int root){
	int fd=dir_open(root,"end",FILES);
	bool ok=true;
	unsigned listed;
	ktest_check(fd>=0,"directory of entries to seek to the end of");
	if(fd<0)return;
	ktest_check(read_batch(fd,NULL,&ok)>0&&ok,"list a first batch");
	off_t end=lseek(fd,0,SEEK_END);
	ktest_check(end>=0&&lseek(fd,0,SEEK_CUR)==end,"SEEK_CUR returns the position SEEK_END set");
	memset(seen,0,sizeof(seen)),visited=0;
	ok=read_all(fd,NULL),listed=visited;
	memset(seen,0,sizeof(seen)),visited=0;
	ktest_check(ok&&lseek(fd,end,SEEK_SET)==end&&read_all(fd,NULL)&&visited==listed,
		"and the listing continues from it");
	restart(fd);
	ktest_check(read_all(fd,visit_unlink)&&seen_once(0,FILES)&&!unlinkat(root,"end",AT_REMOVEDIR),
		"a listing from the start is whole again");
	close(fd);
}

/* An entry that did not reach the reader is the next one it gets. */
static void fail_while_reading(int root){
	int fd=dir_open(root,"fail",FILES);
	bool ok=true;
	const size_t page=PAGE_SIZE;
	uint64_t small[2];
	char*pages=mmap(NULL,2*page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	ktest_check(fd>=0&&pages!=MAP_FAILED&&!mprotect(pages+page,page,PROT_NONE),"directory of entries to fail to read");
	if(fd<0||pages==MAP_FAILED)goto out;
	while(visited<FILES&&ok){
		off_t at=lseek(fd,0,SEEK_CUR);
		ok=getdents64(fd,small,sizeof(small))<0&&errno==EINVAL&&
			getdents64(fd,pages+page,page)<0&&errno==EFAULT&&
			// the first byte fits, the rest of the entry does not
			getdents64(fd,pages+page-8,page)<0&&errno==EFAULT&&
			lseek(fd,0,SEEK_CUR)==at&&read_batch(fd,NULL,&ok)>0&&ok;
	}
	ktest_check(ok&&seen_once(0,FILES),"a buffer too small or not writable loses no entry");
	restart(fd);
	/* One entry fits in front of the page that faults, the next one does not. */
	for(unsigned i=0;i<FILES&&ok;i++){
		struct dir_record*record=(void*)(pages+page-48);
		unsigned id=FILES;
		ssize_t length=getdents64(fd,record,page);
		ok=length>0&&length<48&&length==record->reclen&&sscanf(record->name,"entry-%u",&id)==1&&id<FILES;
		if(ok)seen[id]++;
	}
	ktest_check(ok&&seen_once(0,FILES)&&!getdents64(fd,small,sizeof(small)),
		"nor does one that ends after some of them");
out:
	if(pages!=MAP_FAILED)munmap(pages,2*page);
	if(fd<0)return;
	restart(fd);
	read_all(fd,visit_unlink);
	unlinkat(root,"fail",AT_REMOVEDIR);
	close(fd);
}

static void create_while_reading(int root){
	int fd=dir_open(root,"create",FILES);
	ktest_check(fd>=0,"directory of entries to add to");
	if(fd<0)return;
	ktest_check(read_all(fd,visit_create)&&seen_once(0,FILES),
		"adding entries leaves the existing ones listed once");
	restart(fd);
	ktest_check(read_all(fd,visit_unlink)&&seen_once(0,FILES*2),"and a new pass lists the added ones too");
	ktest_check(!unlinkat(root,"create",AT_REMOVEDIR),"the grown directory empties in one pass");
	close(fd);
}

static void rename_while_reading(int root){
	int fd=dir_open(root,"rename",FILES);
	bool ok=true;
	ktest_check(fd>=0,"directory of entries to rename");
	if(fd<0)return;
	ktest_check(read_all(fd,visit_rename),"rename each entry as it is read");
	for(unsigned i=0;i<FILES;i++)ok=ok&&seen[i]+seen[FILES+i]==1;
	ktest_check(ok,"an entry renamed in place is listed once");
	restart(fd);
	ktest_check(read_all(fd,visit_unlink)&&seen_once(FILES,FILES*2)&&visited==FILES,
		"every new name is listed afterwards");
	unlinkat(root,"rename",AT_REMOVEDIR);
	close(fd);
}

static void replace_while_reading(int root){
	int fd=dir_open(root,"replace",FILES);
	bool ok=true;
	unsigned listed;
	ktest_check(fd>=0,"directory of entries to replace");
	if(fd<0)return;
	read_all(fd,visit_record);
	restart(fd);
	while(visited<FILES/2&&read_batch(fd,NULL,&ok)>0);
	listed=visited;
	/* Listed names exchange with, and replace, names still to come. */
	for(unsigned i=0;i<listed;i+=2)
		ok=entry_rename(fd,order[i],order[FILES-1-i],i%4?0:RENAME_EXCHANGE)&&ok;
	ktest_check(ok,"exchange and replace entries across the position");
	ktest_check(read_all(fd,NULL)&&seen_once(0,FILES),
		"every name that stays is listed once across exchange and replace");
	restart(fd);
	read_all(fd,visit_unlink);
	ok=true;
	for(unsigned i=0;i<FILES;i++)ok=ok&&seen[order[i]]==!(i<listed&&i%4==2);
	ktest_check(ok,"a new pass lists what exchange and replace left");
	ktest_check(!unlinkat(root,"replace",AT_REMOVEDIR),"the exchanged directory empties in one pass");
	close(fd);
}

static void move_while_reading(int root){
	int fd=dir_open(root,"from",FILES),to=dir_open(root,"to",FILES/2);
	bool ok=true;
	ktest_check(fd>=0&&to>=0,"directories to move entries between");
	if(fd>=0&&to>=0){
		restart(fd);
		while(ok&&visited<FILES){
			unsigned before=visited;
			if(read_batch(fd,NULL,&ok)<=0||visited==before)break;
			for(unsigned i=0;i<FILES;i++){
				char name[32];
				if(seen[i]!=1)continue;
				entry_name(name,sizeof(name),i);
				ok=!renameat(fd,name,to,name)&&ok;
				seen[i]=2;
			}
		}
		for(unsigned i=0;i<FILES;i++)ok=ok&&seen[i]==2;
		ktest_check(ok&&visited==FILES&&!unlinkat(root,"from",AT_REMOVEDIR),
			"moving each batch away empties the directory in one pass");
		restart(to);
		ktest_check(read_all(to,visit_unlink)&&seen_once(0,FILES)&&!unlinkat(root,"to",AT_REMOVEDIR),
			"the target lists moved and replaced entries once");
	}
	if(fd>=0)close(fd);
	if(to>=0)close(to);
}

void test_dir_position(void){
	char path[64];
	snprintf(path,sizeof(path),"/tmp/ktest-dir-position-%d",(int)getpid());
	bool mounted=!mkdir(path,0755)&&!mount(NULL,path,"tmpfs",0,NULL);
	int root=mounted?open(path,O_RDONLY|O_DIRECTORY):-1;
	ktest_check(root>=0,"mount a tmpfs for directory positions");
	if(root>=0){
		delete_while_reading(root);
		seek_positions(root);
		seek_end(root);
		fail_while_reading(root);
		create_while_reading(root);
		rename_while_reading(root);
		replace_while_reading(root);
		move_while_reading(root);
		close(root);
	}
	if(mounted)umount2(path,MNT_DETACH);
	rmdir(path);
}
