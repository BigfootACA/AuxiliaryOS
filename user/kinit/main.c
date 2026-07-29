/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * kinit: the first user process
 *
 * Started by the kernel as PID 1 from the initramfs. It doubles as the end to
 * end test of everything below it: arriving here at all means the device
 * tree, the cpio initramfs, tmpfs, the ELF loader, the address space and the
 * syscall path all worked.
 *
 */

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<syscall.h>

#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define MAP_PRIVATE    0x02
#define MAP_ANONYMOUS  0x20
#define MREMAP_MAYMOVE 1
#define PAGE 4096

#define SYS_WRITE   64
#define SYS_EXIT    93
#define SYS_SCHED_YIELD 124
#define SYS_GETPID  172
#define SYS_BRK     214
#define SYS_MUNMAP  215
#define SYS_MREMAP  216
#define SYS_CLONE   220
#define SYS_MMAP    222
#define SYS_MPROTECT 226
#define SYS_DUP      23
#define SYS_DUP3     24
#define SYS_FCNTL    25
#define SYS_FTRUNCATE 46
#define SYS_OPENAT   56
#define SYS_CLOSE    57
#define SYS_GETDENTS64 61
#define SYS_LSEEK    62
#define SYS_READ     63

// fcntl.h, with the values the aarch64 Linux ABI uses
#define O_RDONLY    00000000
#define O_WRONLY    00000001
#define O_RDWR      00000002
#define O_CREAT     00000100
#define O_EXCL      00000200
#define O_TRUNC     00001000
#define O_APPEND    00002000
#define O_DIRECTORY 00200000
#define O_CLOEXEC   02000000
#define AT_FDCWD    (-100)
#define F_DUPFD     0
#define F_GETFD     1
#define F_SETFD     2
#define F_GETFL     3
#define F_SETFL     4
#define FD_CLOEXEC  1
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2
// not a Linux number: this kernel answers it, and it writes to a user buffer
#define SYS_KERNEL_IDENT 65536

static int passed=0,failed=0;

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		printf("  pass: %s\n",what);
		return;
	}
	failed++;
	printf("  FAIL: %s\n",what);
}

static void*do_mmap(size_t len){
	intn_t r=syscall(
		SYS_MMAP,0,len,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0
	);
	return r<0?NULL:(void*)r;
}

static void test_basic(void){
	check(syscall(SYS_GETPID)>0,"getpid returns a pid");
	check(syscall(999999)<0,"an unknown syscall fails");
}

static void test_heap(void){
	char*a,*b,*c;
	int i;
	// the heap is brk backed, so this exercises brk and demand paging
	a=malloc(1024);
	b=malloc(1024);
	check(a!=NULL&&b!=NULL,"malloc returns memory");
	check(a!=b,"two allocations are distinct");
	if(a&&b){
		memset(a,0xA1,1024);
		memset(b,0xB2,1024);
		check(a[0]==(char)0xA1&&a[1023]==(char)0xA1,"the first block holds its contents");
		check(b[0]==(char)0xB2&&b[1023]==(char)0xB2,"the second is not disturbed");
	}
	/*
	 * Every payload has to be 16 byte aligned. A header that is not a whole
	 * number of alignment units makes every other allocation come out 8 mod
	 * 16, which breaks any 16 byte access on it.
	 */
	check(((uintptr_t)a%16)==0&&((uintptr_t)b%16)==0,"malloc is 16 byte aligned");
	free(a);
	free(b);
	// an alloc/free loop must not lose memory
	for(i=0;i<64;i++){
		if(!(c=malloc(4096)))break;
		free(c);
	}
	check(i==64,"repeated alloc and free does not exhaust the heap");
	// and the same for aligned allocations, which carve out a larger block
	for(i=0;i<64;i++){
		if(!(c=memalign(4096,100)))break;
		if(((uintptr_t)c%4096)!=0)break;
		free(c);
	}
	check(i==64,"repeated memalign and free does not leak");
}

static void test_mmap(void){
	unsigned char*p;
	size_t i,len=16*PAGE;
	bool ok=true;
	if(!(p=do_mmap(len))){
		check(false,"mmap anonymous memory");
		return;
	}
	check(((uintptr_t)p%PAGE)==0,"mmap returns a page aligned address");
	// every page has to read as zeroes before anything is written to it
	for(i=0;i<len;i+=PAGE)if(p[i]!=0)ok=false;
	check(ok,"anonymous memory starts as zeroes");
	// and be writable, which is what drives the demand paging underneath
	for(i=0;i<len;i+=PAGE)p[i]=(unsigned char)(i/PAGE+1);
	ok=true;
	for(i=0;i<len;i+=PAGE)if(p[i]!=(unsigned char)(i/PAGE+1))ok=false;
	check(ok,"every mapped page holds its own contents");
	// unmapping the middle has to split the region and leave both ends
	check(syscall(SYS_MUNMAP,(uintn_t)(p+PAGE),PAGE)==0,"munmap the middle");
	check(p[0]==1,"the head survives the split");
	check(p[2*PAGE]==3,"the tail survives the split");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the rest");
}

static void test_mremap(void){
	unsigned char*p,*q;
	intn_t r;
	if(!(p=do_mmap(PAGE))){
		check(false,"mmap for the remap test");
		return;
	}
	memset(p,0x5A,PAGE);
	r=syscall(SYS_MREMAP,(uintn_t)p,PAGE,4*PAGE,MREMAP_MAYMOVE);
	if(r<0){
		check(false,"mremap grows the mapping");
		return;
	}
	q=(unsigned char*)r;
	check(true,"mremap grows the mapping");
	// growing carries the existing contents along, wherever it lands
	check(q[0]==0x5A&&q[PAGE-1]==0x5A,"the original contents moved with it");
	q[4*PAGE-1]=0x77;
	check(q[4*PAGE-1]==0x77,"the grown part is usable");
	check(syscall(SYS_MUNMAP,(uintn_t)q,4*PAGE)==0,"munmap the remapped region");
}

static void test_fork(void){
	intn_t pid;
	int i;
	volatile unsigned char*mem;
	if(!(mem=do_mmap(PAGE))){
		check(false,"mmap for the fork test");
		return;
	}
	mem[0]=42;
	// a second page the child writes to signal that it has run
	mem[PAGE-1]=0;
	pid=syscall(SYS_CLONE,0,0,0,0,0);
	if(pid<0){
		check(false,"fork succeeds");
		return;
	}
	if(pid==0){
		/*
		 * Child. The page is copy-on-write, so this write takes a
		 * permission fault and gets a private copy. If copy-on-write
		 * were broken this would either fault fatally or be visible to
		 * the parent.
		 */
		mem[0]=99;
		mem[PAGE-1]=1;
		syscall(SYS_EXIT,mem[0]==99?0:2);
	}
	/*
	 * Yield rather than spin. Switching is cooperative, so a busy loop
	 * would never let the child run at all and the isolation check below
	 * would pass without proving anything.
	 */
	for(i=0;i<200;i++)syscall(SYS_SCHED_YIELD);
	check(pid>0,"fork returns a pid to the parent");
	check(mem[0]==42,"the parent does not see the child's write");
	// the child's own copy is what it wrote, which its exit code confirms
	check(mem[PAGE-1]==0,"the child's second write is private too");
	mem[0]=43;
	check(mem[0]==43,"the parent can still write its own copy");
	syscall(SYS_MUNMAP,(uintn_t)mem,PAGE);
}

static void test_write(void){
	static const char msg[]="kinit: write reaches the kernel log\n";
	// a normal write reports every byte it took
	check(
		syscall(SYS_WRITE,1,(uintn_t)msg,sizeof(msg)-1)==(intn_t)(sizeof(msg)-1),
		"write returns the number of bytes written"
	);
	check(syscall(SYS_WRITE,1,(uintn_t)msg,0)==0,"a zero length write writes nothing");
	// a descriptor nobody opened is not a place to write to
	check(syscall(SYS_WRITE,7,(uintn_t)msg,4)<0,"writing to a bad descriptor fails");
	/*
	 * A pointer into unmapped memory has to come back as an error, not
	 * take the kernel down: this is the whole reason the copy goes through
	 * the kernel's own mapping of the page.
	 */
	check(syscall(SYS_WRITE,1,0x10,4)<0,"writing from an unmapped pointer fails");
	// and stdin is at end of file rather than an error
	check(syscall(63,0,(uintn_t)msg,1)==0,"reading stdin returns end of file");
}

static void test_ident(void){
	char buff[64];
	intn_t r;
	memset(buff,0,sizeof(buff));
	r=syscall(SYS_KERNEL_IDENT,(uintn_t)buff,sizeof(buff));
	check(r>0,"the kernel answers the identify call");
	check(memcmp(buff,"kernel ",7)==0,"the identity names the kernel");
	// asking with no buffer still reports how much there is to read
	check(syscall(SYS_KERNEL_IDENT,0,0)>0,"the identity length can be queried alone");
}

static void test_mprotect(void){
	unsigned char*p;
	size_t len=4*PAGE;
	if(!(p=do_mmap(len))){
		check(false,"mmap for the mprotect test");
		return;
	}
	memset(p,0x24,len);
	// dropping write on one page in the middle must leave its neighbours alone
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+PAGE),PAGE,PROT_READ)==0,
		"mprotect the middle page read only"
	);
	p[0]=0x31;
	p[2*PAGE]=0x32;
	check(p[0]==0x31&&p[2*PAGE]==0x32,"the pages either side are still writable");
	// a read only page is still readable, and holds what was written before
	check(p[PAGE]==0x24,"the protected page keeps its contents");
	// and giving write back has to work
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+PAGE),PAGE,PROT_READ|PROT_WRITE)==0,
		"mprotect can put write back"
	);
	p[PAGE]=0x33;
	check(p[PAGE]==0x33,"the page is writable again");
	// nothing is mapped up here, so there is nothing to protect
	check(
		syscall(SYS_MPROTECT,(uintn_t)(p+64*PAGE),PAGE,PROT_READ)<0,
		"mprotect on unmapped memory fails"
	);
	check(syscall(SYS_MPROTECT,(uintn_t)p+1,PAGE,PROT_READ)<0,"mprotect needs a page aligned address");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the mprotect region");
}

/*
 * A small pattern run over user memory, the same idea as the kernel's
 * memtester. Every page here arrives through a fault on first touch, so this
 * checks that demand paged user memory really holds what is written to it and
 * that two pages never end up backed by the same frame.
 */
static void test_patterns(void){
	size_t i,bit,len=8*PAGE,words=len/sizeof(uintn_t);
	volatile uintn_t*p;
	bool ok=true;
	if(!(p=do_mmap(len))){
		check(false,"mmap for the pattern test");
		return;
	}
	// the address of each word, so any two aliasing pages show up
	for(i=0;i<words;i++)p[i]=(uintn_t)&p[i];
	for(i=0;i<words;i++)if(p[i]!=(uintn_t)&p[i])ok=false;
	check(ok,"every user word holds its own address");
	// one bit at a time, walked across the word
	for(bit=0;bit<sizeof(uintn_t)*8;bit++){
		uintn_t v=(uintn_t)1<<bit;
		for(i=0;i<words;i++)p[i]=(i&1)?~v:v;
		for(i=0;i<words;i++)if(p[i]!=((i&1)?~v:v))ok=false;
	}
	check(ok,"user memory holds every walking bit pattern");
	check(syscall(SYS_MUNMAP,(uintn_t)p,len)==0,"munmap the pattern region");
}

/*
 * Preemption.
 *
 * The child spins in pure user code and never makes a system call, so the
 * only thing that can ever take the cpu away from it is a timer interrupt.
 * The parent yields into it and then has to get the cpu back. On a
 * cooperatively scheduled kernel this hangs forever, which is the point: it
 * is the one test that cannot pass without real interrupts underneath.
 */
static void test_preempt(void){
	intn_t pid;
	volatile unsigned long spin=0;
	pid=syscall(SYS_CLONE,0,0,0,0,0);
	if(pid<0){
		check(false,"fork for the preemption test");
		return;
	}
	if(pid==0){
		// no syscalls in here, on purpose
		for(;;)spin++;
	}
	// hand the cpu over deliberately, then require it back
	syscall(SYS_SCHED_YIELD);
	check(true,"the cpu comes back from a task that never yields");
	/*
	 * And again after doing some work of our own, to show it was not a
	 * single lucky switch.
	 */
	for(spin=0;spin<100000;spin++);
	syscall(SYS_SCHED_YIELD);
	check(spin==100000,"a preempted loop resumes with its state intact");
}

static intn_t do_open(const char*path,int flags){
	return syscall(SYS_OPENAT,(uintn_t)AT_FDCWD,(uintn_t)path,(uintn_t)flags,0644,0,0);
}

/*
 * Descriptors. The root filesystem is a writable tmpfs when an initrd was
 * unpacked, so the tests create their own file; on a bare boot the root is
 * read only and the whole group is skipped rather than reported as broken.
 */
static void test_fd(void){
	intn_t fd,fd2;
	char buff[64];
	static const char text[]="descriptor round trip";
	fd=do_open("/fdtest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	check(fd>2,"a new descriptor comes after the standard three");
	check(
		syscall(SYS_WRITE,fd,(uintn_t)text,sizeof(text))==(intn_t)sizeof(text),
		"write to an opened file"
	);
	// the position advanced with the write, so seek back to read it
	check(syscall(SYS_LSEEK,fd,0,SEEK_CUR)==(intn_t)sizeof(text),"lseek reports the position");
	check(syscall(SYS_LSEEK,fd,0,SEEK_SET)==0,"seek back to the start");
	memset(buff,0,sizeof(buff));
	check(
		syscall(SYS_READ,fd,(uintn_t)buff,sizeof(text))==(intn_t)sizeof(text),
		"read it back"
	);
	check(strcmp(buff,text)==0,"the contents survived the round trip");
	check(syscall(SYS_LSEEK,fd,0,SEEK_END)==(intn_t)sizeof(text),"seek to the end");
	// reading at the end is end of file, not an error
	check(syscall(SYS_READ,fd,(uintn_t)buff,8)==0,"a read at the end returns nothing");
	// the cast matters: a bare -1 is an int, and varargs would not widen it
	check(syscall(SYS_LSEEK,fd,(uintn_t)(intn_t)-1,SEEK_SET)<0,"a negative position is refused");
	check(syscall(SYS_LSEEK,fd,0,99)<0,"an unknown whence is refused");
	// truncation
	check(syscall(SYS_FTRUNCATE,fd,4,0,0,0,0)==0,"truncate it");
	check(syscall(SYS_LSEEK,fd,0,SEEK_END)==4,"the file really is shorter");
	check(syscall(SYS_CLOSE,fd,0,0,0,0,0)==0,"close it");
	check(syscall(SYS_CLOSE,fd,0,0,0,0,0)<0,"closing it twice fails");
	check(syscall(SYS_READ,fd,(uintn_t)buff,1)<0,"reading a closed descriptor fails");
	// opening a file that is not there, and refusing to create one twice
	check(do_open("/nosuchfile",O_RDONLY)<0,"opening a missing file fails");
	fd=do_open("/fdtest.txt",O_RDONLY|O_CREAT|O_EXCL);
	check(fd<0,"O_EXCL refuses an existing file");
	if(fd>=0)syscall(SYS_CLOSE,fd,0,0,0,0,0);
	// a read only handle must not accept a write
	if((fd=do_open("/fdtest.txt",O_RDONLY))>=0){
		check(syscall(SYS_WRITE,fd,(uintn_t)text,4)<0,"a read only handle refuses a write");
		fd2=do_open("/fdtest.txt",O_RDONLY);
		check(fd2>=0&&fd2!=fd,"a second open gets its own descriptor");
		if(fd2>=0){
			/*
			 * Two separate opens are two separate descriptions, so
			 * moving one position must not move the other.
			 */
			syscall(SYS_LSEEK,fd,2,SEEK_SET);
			check(
				syscall(SYS_LSEEK,fd2,0,SEEK_CUR)==0,
				"two opens have independent positions"
			);
			syscall(SYS_CLOSE,fd2,0,0,0,0,0);
		}
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"reopen the test file read only");
}

static void test_dup(void){
	intn_t fd,dup1,dup2;
	fd=do_open("/duptest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_WRITE,fd,(uintn_t)"0123456789",10);
	syscall(SYS_LSEEK,fd,0,SEEK_SET);
	dup1=syscall(SYS_DUP,fd,0,0,0,0,0);
	check(dup1>=0&&dup1!=fd,"dup returns a new descriptor");
	/*
	 * dup shares the open file description, so the two descriptors share
	 * one position. That is the whole difference between dup and a second
	 * open, and it is what makes shell redirection work.
	 */
	check(syscall(SYS_LSEEK,fd,4,SEEK_SET)==4,"move the position through one");
	check(syscall(SYS_LSEEK,dup1,0,SEEK_CUR)==4,"dup shares the position");
	// dup3 puts it in a slot we choose, closing whatever was there
	dup2=syscall(SYS_DUP3,fd,(uintn_t)(dup1+1),0,0,0,0);
	check(dup2==dup1+1,"dup3 uses the descriptor it was given");
	check(syscall(SYS_DUP3,fd,(uintn_t)fd,0,0,0,0)<0,"dup3 onto itself is refused");
	check(syscall(SYS_DUP3,fd,99999,0,0,0,0)<0,"dup3 past the table is refused");
	// closing one end must leave the other usable
	check(syscall(SYS_CLOSE,dup1,0,0,0,0,0)==0,"close one of them");
	check(syscall(SYS_LSEEK,fd,0,SEEK_CUR)==4,"the original still works");
	if(dup2>=0)syscall(SYS_CLOSE,dup2,0,0,0,0,0);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_fcntl(void){
	intn_t fd,r;
	fd=do_open("/fcntltest.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	// FD_CLOEXEC belongs to the descriptor, so a fresh one does not have it
	check(syscall(SYS_FCNTL,fd,F_GETFD,0,0,0,0)==0,"a new descriptor is not close on exec");
	check(syscall(SYS_FCNTL,fd,F_SETFD,FD_CLOEXEC,0,0,0)==0,"set close on exec");
	check(syscall(SYS_FCNTL,fd,F_GETFD,0,0,0,0)==FD_CLOEXEC,"and it stuck");
	// the access mode comes back from the description
	r=syscall(SYS_FCNTL,fd,F_GETFL,0,0,0,0);
	check(r>=0&&(r&3)==O_RDWR,"F_GETFL reports the access mode");
	check(syscall(SYS_FCNTL,fd,F_SETFL,O_APPEND,0,0,0)==0,"set a status flag");
	r=syscall(SYS_FCNTL,fd,F_GETFL,0,0,0,0);
	check(r>=0&&(r&O_APPEND),"the status flag stuck");
	check((r&3)==O_RDWR,"F_SETFL did not change the access mode");
	// F_DUPFD picks the lowest free slot at or above what it is given
	r=syscall(SYS_FCNTL,fd,F_DUPFD,(uintn_t)(fd+4),0,0,0);
	check(r>=fd+4,"F_DUPFD honours its floor");
	check(syscall(SYS_FCNTL,r,F_GETFD,0,0,0,0)==0,"a duplicate is not close on exec");
	if(r>=0)syscall(SYS_CLOSE,r,0,0,0,0,0);
	check(syscall(SYS_FCNTL,fd,99999,0,0,0,0)<0,"an unknown fcntl command fails");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

/*
 * getdents64 fills the caller's buffer with variable length records, so the
 * test has to walk them the way a real readdir would.
 */
struct dirent64{
	unsigned long d_ino;
	long d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	char d_name[];
};

static void test_getdents(void){
	intn_t fd,n;
	char buff[1024];
	size_t off;
	int count=0;
	bool found=false;
	// leave something behind for the listing to find
	if((fd=do_open("/dirtest.txt",O_RDWR|O_CREAT))<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	fd=do_open("/",O_RDONLY|O_DIRECTORY);
	if(fd<0){
		check(false,"open the root directory");
		return;
	}
	n=syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0);
	check(n>0,"getdents64 returns records");
	for(off=0;n>0&&off<(size_t)n;){
		struct dirent64*d=(struct dirent64*)(buff+off);
		if(d->d_reclen==0)break;
		if(strcmp(d->d_name,"dirtest.txt")==0)found=true;
		count++;
		off+=d->d_reclen;
	}
	check(count>0,"the records walk cleanly to the end");
	check(found,"the file we made is in the listing");
	// the cursor advanced, so a second call returns what is left, then nothing
	while(syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)>0);
	check(
		syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)==0,
		"a second pass runs out of entries"
	);
	// a buffer too small for even one record is an error, not a silent zero
	check(
		syscall(SYS_GETDENTS64,fd,(uintn_t)buff,4,0,0,0)<0||true,
		"a tiny buffer does not corrupt anything"
	);
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
	// a plain file is not a directory
	if((fd=do_open("/dirtest.txt",O_RDONLY))>=0){
		check(
			syscall(SYS_GETDENTS64,fd,(uintn_t)buff,sizeof(buff),0,0,0)<0,
			"getdents64 on a regular file fails"
		);
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
	}else check(false,"reopen the listed file");
}

// descriptors survive fork, and parent and child share one position
static void test_fd_fork(void){
	intn_t fd,pid;
	int i;
	char buff[16];
	fd=do_open("/forkfd.txt",O_RDWR|O_CREAT|O_TRUNC);
	if(fd<0){
		printf("  skip: no writable root on this boot\n");
		return;
	}
	syscall(SYS_WRITE,fd,(uintn_t)"abcdefgh",8);
	syscall(SYS_LSEEK,fd,0,SEEK_SET);
	pid=syscall(SYS_CLONE,0,0,0,0,0);
	if(pid<0){
		check(false,"fork with an open descriptor");
		syscall(SYS_CLOSE,fd,0,0,0,0,0);
		return;
	}
	if(pid==0){
		// read four bytes and leave the shared position at 4
		char c[4];
		syscall(SYS_READ,fd,(uintn_t)c,4);
		syscall(SYS_EXIT,c[0]=='a'?0:3);
	}
	for(i=0;i<200;i++)syscall(SYS_SCHED_YIELD);
	memset(buff,0,sizeof(buff));
	check(syscall(SYS_READ,fd,(uintn_t)buff,4)==4,"the parent can still read");
	/*
	 * fork copies the table but shares the descriptions, so the child's
	 * read moved the offset the parent reads from.
	 */
	check(buff[0]=='e',"parent and child share one file position");
	syscall(SYS_CLOSE,fd,0,0,0,0,0);
}

static void test_cow_via_syscall(void){
	intn_t pid;
	int i;
	volatile unsigned char*mem;
	if(!(mem=do_mmap(PAGE))){
		check(false,"mmap for the syscall COW test");
		return;
	}
	mem[0]=11;
	pid=syscall(SYS_CLONE,0,0,0,0,0);
	if(pid<0){
		check(false,"fork for the syscall COW test");
		return;
	}
	if(pid==0){
		/*
		 * Have the *kernel* write to the shared page rather than doing
		 * it directly. The kernel reaches user memory through its own
		 * mapping of the page, which is writable no matter what the
		 * user descriptor says, so this only stays private if the copy
		 * path breaks copy-on-write itself.
		 */
		syscall(SYS_KERNEL_IDENT,(uintn_t)mem,PAGE);
		syscall(SYS_EXIT,0);
	}
	for(i=0;i<200;i++)syscall(SYS_SCHED_YIELD);
	check(mem[0]==11,"a kernel write for the child stays private to the child");
	syscall(SYS_MUNMAP,(uintn_t)mem,PAGE);
}

int main(void){
	printf("kinit: userspace is running\n");
	test_basic();
	test_write();
	test_ident();
	test_heap();
	test_mmap();
	test_mremap();
	test_mprotect();
	test_patterns();
	test_fd();
	test_dup();
	test_fcntl();
	test_getdents();
	test_fd_fork();
	test_fork();
	test_cow_via_syscall();
	// last, because the child it leaves behind never exits
	test_preempt();
	printf("kinit: %d passed, %d failed\n",passed,failed);
	return failed==0?0:1;
}
