/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What runs after a fork is what was last written. A clone does no work on the
 * I-cache for the code it shares with its parent, so each way the bytes of a
 * page at one address change is followed by a fork that runs them: what the
 * I-cache still had of it would give the number of the round before.
 */
#include<defines.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);

#define ROUNDS 64
#define PAGE 4096
#define CODE_FILE "/tmp/ktest-fork-code"

// a function that returns value, below 256
static size_t code_make(uint8_t out[16],unsigned value){
#if defined(__aarch64__)
	const uint32_t code[]={0x52800000U|value<<5,0xd65f03c0U};
#elif defined(__arm__)
	const uint32_t code[]={0xe3a00000U|value,0xe12fff1eU};
#elif defined(__riscv)
	const uint32_t code[]={value<<20|0x513U,0x00008067U};
#elif defined(__x86_64__)
	const uint8_t code[]={0xb8,(uint8_t)value,0,0,0,0xc3};
#else
#error "no code for this architecture"
#endif
	memcpy(out,code,sizeof(code));
	return sizeof(code);
}

static void code_write(void*to,unsigned value){
	uint8_t code[16];
	memcpy(to,code,code_make(code,value));
}

static unsigned code_run(void*at){
	return (unsigned)((int(*)(void))(uintptr_t)at)();
}

static bool code_set(void*at,unsigned value){
	if(mprotect(at,PAGE,PROT_READ|PROT_WRITE))return false;
	code_write(at,value);
	return !mprotect(at,PAGE,PROT_READ|PROT_EXEC);
}

static void*code_page(int prot,int flags,int fd){
	void*p=mmap(NULL,PAGE,prot,flags,fd,0);
	return p==MAP_FAILED?NULL:p;
}

// whether a child runs the code there as value
static bool child_runs(void*at,unsigned value){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(code_run(at)==value?0:1);
	return pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int run_shared(void){
	for(unsigned i=1;i<ROUNDS;i++){
		void*p=code_page(PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1);
		if(!p||!code_set(p,i))return 1;
		// whether or not the parent ran it before
		if((i&1)&&code_run(p)!=i)return 2;
		if(!child_runs(p,i)||code_run(p)!=i)return 3;
		// the next one has the frame again, and the address
		munmap(p,PAGE);
	}
	return 0;
}

static int run_rewritten(void){
	void*p=code_page(PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1);
	int status=0;
	if(!p||!code_set(p,1))return 1;
	for(unsigned i=1;i<ROUNDS;i++){
		if(code_run(p)!=i)return 2;
		pid_t pid=fork();
		if(!pid){
			if(code_run(p)!=i)_exit(3);
			if(!code_set(p,i+100)||code_run(p)!=i+100)_exit(4);
			// and what it wrote, in a child of its own
			_exit(child_runs(p,i+100)?0:5);
		}
		if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return 6;
		if(WEXITSTATUS(status))return WEXITSTATUS(status);
		if(code_run(p)!=i)return 7;
		if(!code_set(p,i+1))return 8;
		if((i&1)&&!child_runs(p,i+1))return 9;
	}
	munmap(p,PAGE);
	return 0;
}

// written where it can be run, with nothing but the clone between that and the child
static int run_writable(void){
	void*p=code_page(PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1);
	if(!p)return 1;
	for(unsigned i=1;i<ROUNDS;i++){
		if(!code_set(p,i+100)||mprotect(p,PAGE,PROT_READ|PROT_WRITE|PROT_EXEC))return 2;
		// the same bytes again, for the fault of a first write to be over
		code_write(p,i+100);
		if(code_run(p)!=i+100)return 3;
		// nothing but the clone sees this one
		code_write(p,i);
		if(!child_runs(p,i))return 4;
	}
	munmap(p,PAGE);
	return 0;
}

static bool file_write(int fd,unsigned value){
	uint8_t code[16];
	size_t n=code_make(code,value);
	return pwrite(fd,code,n,0)==(ssize_t)n;
}

// a file written while it is mapped, by write and by another mapping of it
static int run_file(int flags){
	int fd=open(CODE_FILE,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0700),r=0;
	void*p=NULL;
	if(fd<0||!file_write(fd,1)||ftruncate(fd,PAGE))return 1;
	if(!(p=code_page(PROT_READ|PROT_EXEC,flags,fd)))return 2;
	for(unsigned i=1;i<ROUNDS&&!r;i++){
		if(code_run(p)!=i)r=3;
		else if(!file_write(fd,i+1))r=4;
		// the parent has not touched it since
		else if(!child_runs(p,i+1))r=5;
	}
	munmap(p,PAGE);
	close(fd);
	unlink(CODE_FILE);
	return r;
}

static int run_file_private(void){return run_file(MAP_PRIVATE);}

static int run_file_shared(void){return run_file(MAP_SHARED);}

// the pages of a file that is gone are those of the next one
static int run_file_reused(void){
	for(unsigned i=1;i<ROUNDS;i++){
		int fd=open(CODE_FILE,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0700);
		void*p;
		if(fd<0||!file_write(fd,i)||ftruncate(fd,PAGE))return 1;
		if(!(p=code_page(PROT_READ|PROT_EXEC,MAP_PRIVATE,fd)))return 2;
		if((i&1)&&code_run(p)!=i)return 3;
		if(!child_runs(p,i))return 4;
		munmap(p,PAGE);
		close(fd);
		unlink(CODE_FILE);
	}
	return 0;
}

static void run(int(*fn)(void),const char*what){
	int r=fn();
	if(r)printf("  %s: failed at %d\n",what,r);
	ktest_check(!r,what);
}

void test_fork_code(void){
	printf("ktest: code after a fork\n");
	run(run_shared,"a child runs the code its parent wrote");
	run(run_rewritten,"a child that writes other code runs it, and its parent the old");
	run(run_writable,"a child runs code its parent can still write");
	run(run_file_private,"a child runs what was written to a file its parent has mapped");
	run(run_file_shared,"and the same of a shared mapping");
	run(run_file_reused,"a child runs the code of a file on the pages of another");
}
