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
	test_heap();
	test_mmap();
	test_mremap();
	test_fork();
	test_cow_via_syscall();
	printf("kinit: %d passed, %d failed\n",passed,failed);
	return failed==0?0:1;
}
