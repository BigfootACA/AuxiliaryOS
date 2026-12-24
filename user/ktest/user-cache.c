/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What a program may do to the caches by itself. Each case runs in a child, as
 * an instruction that is not given to programs ends the one that executes it.
 */
#include<defines.h>
#if defined(__aarch64__)
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/syscall.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);

#define ROUNDS 64
#define PAGE 4096
#define CPUS 64
#define DCZID_DZP 16U
#define CODE_FILE "/tmp/ktest-user-cache"

static uint64_t ctr_read(void){
	uint64_t value;
	__asm__ volatile("mrs %0,ctr_el0":"=r"(value));
	return value;
}

static uint64_t dczid_read(void){
	uint64_t value;
	__asm__ volatile("mrs %0,dczid_el0":"=r"(value));
	return value;
}

// moves to a CPU, unless there is none of that number
static bool cpu_move(unsigned cpu){
	uint64_t mask=1ULL<<cpu;
	return !syscall(SYS_sched_setaffinity,0,sizeof(mask),&mask);
}

// a function that returns value, below 65536
static void code_write(void*to,unsigned value){
	const uint32_t code[]={0x52800000U|value<<5,0xd65f03c0U};
	memcpy(to,code,sizeof(code));
}

static unsigned code_run(void*at){
	return (unsigned)((int(*)(void))(uintptr_t)at)();
}

static int run_clear(void){
	char*p=mmap(NULL,PAGE,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(p==MAP_FAILED)return 1;
	for(unsigned i=1;i<ROUNDS;i++){
		code_write(p,i);
		__builtin___clear_cache(p,p+8);
		if(code_run(p)!=i)return 2;
	}
	return 0;
}

// written at one address, run at another that has not been touched since it was mapped
static int run_clear_alias(void){
	int fd=open(CODE_FILE,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0700);
	if(fd<0||ftruncate(fd,PAGE))return 1;
	char*w=mmap(NULL,PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(w==MAP_FAILED)return 2;
	for(unsigned i=1;i<ROUNDS;i++){
		char*x=mmap(NULL,PAGE,PROT_READ|PROT_EXEC,MAP_SHARED,fd,0);
		if(x==MAP_FAILED)return 3;
		code_write(w,i);
		__builtin___clear_cache(w,w+8);
		__builtin___clear_cache(x,x+8);
		if(code_run(x)!=i)return 4;
		munmap(x,PAGE);
	}
	return 0;
}

static int run_ctr(void){
	uint64_t first=ctr_read(),after=0;
	// RES1, and nothing of what the kernel keeps above it
	if(!(first&(1ULL<<31))||first>>38)return 1;
	for(unsigned cpu=0;cpu<CPUS;cpu++)if(cpu_move(cpu)&&ctr_read()!=first)return 2;
	__asm__ volatile("mov %0,#6\n\tmrs xzr,ctr_el0\n\tadd %0,%0,#1":"=r"(after));
	return after==7?0:3;
}

static int run_zva(void){
	static uint8_t data[3*2048] __attribute__((aligned(2048)));
	uint64_t first=dczid_read();
	size_t block=4U<<(first&15U);
	for(unsigned cpu=0;cpu<CPUS;cpu++){
		if(!cpu_move(cpu))continue;
		if(dczid_read()!=first)return 1;
		if(first&DCZID_DZP)continue;
		if(block>2048)return 2;
		memset(data,0xa5,sizeof(data));
		__asm__ volatile("dc zva,%0"::"r"(data+2048+block/2):"memory");
		for(size_t i=0;i<sizeof(data);i++)if(data[i]!=(i>=2048&&i<2048+block?0:0xa5))return 3;
	}
	return 0;
}

static int run_clean(void){
	static uint8_t data[PAGE];
	memset(data,0x5a,sizeof(data));
	for(size_t i=0;i<sizeof(data);i+=16)
		__asm__ volatile("dc cvac,%0\n\tdc cvau,%0\n\tdc civac,%0\n\tic ivau,%0"::"r"(data+i):"memory");
	__asm__ volatile("dsb ish\n\tisb":::"memory");
	for(size_t i=0;i<sizeof(data);i++)if(data[i]!=0x5a)return 1;
	return 0;
}

static int run_unmapped(void){
	char*p=mmap(NULL,PAGE,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(p==MAP_FAILED||munmap(p,PAGE))return 1;
	__asm__ volatile("dc civac,%0"::"r"(p):"memory");
	return 2;
}

static void run(int(*fn)(void),int sig,const char*what){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(fn());
	bool ok=pid>0&&waitpid(pid,&status,0)==pid&&
		(sig?WIFSIGNALED(status)&&WTERMSIG(status)==sig:WIFEXITED(status)&&!WEXITSTATUS(status));
	if(!ok)printf("  %s: status %#x\n",what,(unsigned)status);
	ktest_check(ok,what);
}

void test_user_cache(void){
	printf("ktest: caches of a program\n");
	run(run_clear,0,"a program runs the code it wrote after __builtin___clear_cache");
	run(run_clear_alias,0,"and after that of an address it can only read and run");
	unlink(CODE_FILE);
	run(run_ctr,0,"CTR_EL0 is the same on each CPU, and can be read into XZR");
	run(run_zva,0,"DC ZVA clears one block, of the same size on each CPU");
	run(run_clean,0,"cleaning the caches keeps what was written");
	run(run_unmapped,SIGSEGV,"cleaning an address that is not mapped is a fault of the address");
}
#endif
