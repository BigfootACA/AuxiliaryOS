/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE
#include<sys/mman.h>
#include<unistd.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<signal.h>
#include<setjmp.h>

extern void*__memcpy_fallback(void*dst,const void*src,size_t size);
#ifdef MEMCPY_ORIGINAL
extern void*__memcpy_original(void*dst,const void*src,size_t size);
#endif

static unsigned failed;
static sigjmp_buf recovery;
static volatile uintptr_t fault_address;
static volatile sig_atomic_t fault_signal;

static void fault_handler(int signal,siginfo_t*info,void*context){
	(void)context;
	fault_address=(uintptr_t)info->si_addr;
	fault_signal=signal;
	siglongjmp(recovery,1);
}

static int fault_copy(
	void*(*copy)(void*,const void*,size_t),void*dst,const void*src,size_t size
){
	fault_signal=0;
	fault_address=0;
	if(!sigsetjmp(recovery,1))copy(dst,src,size);
	return fault_signal;
}

static void check(int condition,const char*message){
	if(condition)return;
	failed++;
	fprintf(stderr,"FAIL: %s\n",message);
}

static void alignment_tests(void){
	unsigned char src[512],dst[512],expected[512];
	for(size_t i=0;i<sizeof(src);i++)src[i]=(unsigned char)(i*37U+0x81U);
	for(unsigned s=0;s<32;s++)for(unsigned d=0;d<32;d++){
		for(size_t size=0;size<=256;size++){
			memset(dst,0x5a,sizeof(dst));
			memset(expected,0x5a,sizeof(expected));
			memcpy(expected+d,src+s,size);
			check(__memcpy_fallback(dst+d,src+s,size)==dst+d,
				"copy returns the destination");
			check(!memcmp(dst,expected,sizeof(dst)),
				"all alignment pairs preserve data and surrounding bytes");
		}
	}
}

static void boundary_tests(void){
	size_t page=(size_t)sysconf(_SC_PAGESIZE);
	unsigned char*src=mmap(NULL,page*3,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	unsigned char*dst=mmap(NULL,page*3,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(src==MAP_FAILED||dst==MAP_FAILED)exit(2);
	if(mprotect(src+page,page,PROT_READ|PROT_WRITE)||
		mprotect(dst+page,page,PROT_READ|PROT_WRITE))exit(2);
	memset(src+page,0x93,page);
	if(mprotect(src+page,page,PROT_READ))exit(2);
	for(size_t size=0;size<=page;size++){
		unsigned char*end=dst+page*2-size;
		memset(dst+page,0x5a,page);
		__memcpy_fallback(end,src+page*2-size,size);
		check(!memcmp(end,src+page*2-size,size),"copy stops at trailing guard pages");
		check(!size||end[0]==0x93,"the first copied byte is retained");
		__memcpy_fallback(dst+page,src+page,size);
		check(!memcmp(dst+page,src+page,size),"copy starts at leading guard pages");
		if(size<=page-8){
			__memcpy_fallback(end,src+page*2-size-8,size);
			check(!memcmp(end,src+page*2-size-8,size),
				"different word alignments stop at the destination guard");
			__memcpy_fallback(dst+page*2-size-8,src+page*2-size,size);
			check(!memcmp(dst+page*2-size-8,src+page*2-size,size),
				"different word alignments stop at the source guard");
		}
	}
	munmap(src,page*3);
	munmap(dst,page*3);
}

static void legacy_overlap_tests(void){
#ifdef MEMCPY_ORIGINAL
	unsigned char actual[512],expected[512];
	/* Overlap has no memcpy guarantee; preserve the fallback's legacy result. */
	for(size_t src=0;src<32;src++)for(size_t dst=0;dst<32;dst++)
	for(size_t size=0;size<=256;size++){
		for(size_t i=0;i<sizeof(actual);i++)actual[i]=expected[i]=(unsigned char)(i*37U);
		__memcpy_original(expected+dst,expected+src,size);
		__memcpy_fallback(actual+dst,actual+src,size);
		check(!memcmp(actual,expected,sizeof(actual)),
			"legacy same-address and overlap results match the original fallback");
	}
#endif
}

static void fault_tests(void){
	size_t page=(size_t)sysconf(_SC_PAGESIZE);
	unsigned char*src=mmap(NULL,page*2,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	unsigned char*dst=mmap(NULL,page*2,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	struct sigaction action={.sa_sigaction=fault_handler,.sa_flags=SA_SIGINFO},old;
#ifdef MEMCPY_ORIGINAL
	unsigned char expected[256];
#endif
	if(src==MAP_FAILED||dst==MAP_FAILED||
		mprotect(src,page,PROT_READ|PROT_WRITE)||
		mprotect(dst,page,PROT_READ|PROT_WRITE))exit(2);
	memset(src,0x93,page);
	if(sigemptyset(&action.sa_mask)||sigaction(SIGSEGV,&action,&old))exit(2);
	for(size_t available=0;available<=96;available++)
	for(size_t offset=0;offset<32;offset++){
		size_t size=available+1;
		memset(dst,0x5a,page);
		check(fault_copy(__memcpy_fallback,dst+offset,src+page-available,size)==SIGSEGV&&
			fault_address>=(uintptr_t)(src+page)&&fault_address<(uintptr_t)(src+page*2),
			"bad source faults only in its guard and recovers through sigaction");
#ifdef MEMCPY_ORIGINAL
		memcpy(expected,dst+offset,sizeof(expected));
		memset(dst,0x5a,page);
		check(fault_copy(__memcpy_original,dst+offset,src+page-available,size)==SIGSEGV&&
			!memcmp(expected,dst+offset,sizeof(expected)),
			"source-fault partial copies match the original fallback");
#endif
		memset(dst,0x5a,page);
		check(fault_copy(__memcpy_fallback,dst+page-available,src+offset,size)==SIGSEGV&&
			fault_address>=(uintptr_t)(dst+page)&&fault_address<(uintptr_t)(dst+page*2),
			"bad destination faults only in its guard and recovers through sigaction");
#ifdef MEMCPY_ORIGINAL
		memcpy(expected,dst+page-sizeof(expected),sizeof(expected));
		memset(dst,0x5a,page);
		check(fault_copy(__memcpy_original,dst+page-available,src+offset,size)==SIGSEGV&&
			!memcmp(expected,dst+page-sizeof(expected),sizeof(expected)),
			"destination-fault partial copies match the original fallback");
#endif
	}
	if(mprotect(src,page,PROT_READ))exit(2);
	check(fault_copy(__memcpy_fallback,src,dst,32)==SIGSEGV&&
		fault_address>=(uintptr_t)src&&fault_address<(uintptr_t)(src+page),
		"a read-only destination faults without writing");
	if(sigaction(SIGSEGV,&old,NULL))exit(2);
	munmap(src,page*2);
	munmap(dst,page*2);
}

static uint64_t ticks(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now))exit(2);
	return (uint64_t)now.tv_sec*UINT64_C(1000000000)+(uint64_t)now.tv_nsec;
}

static void benchmark(void){
	static const size_t sizes[]={64,512,4096,65536};
	static const unsigned offsets[][2]={{0,0},{8,8},{0,8},{3,3},{1,2}};
	unsigned char*src=malloc(65536+32),*dst=malloc(65536+32);
	if(!src||!dst)exit(2);
	memset(src,0x81,65536+32);
	for(unsigned align=0;align<sizeof(offsets)/sizeof(offsets[0]);align++)
	for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++){
		size_t size=sizes[i],count=64U*1024U*1024U/size;
		uint64_t start=ticks();
		for(size_t n=0;n<count;n++)
			__memcpy_fallback(dst+offsets[align][1],src+offsets[align][0],size);
		printf("memcpy offsets %u/%u %zu bytes: %.2f ns/op\n",
			offsets[align][0],offsets[align][1],size,
			(double)(ticks()-start)/(double)count);
	}
	free(src);
	free(dst);
}

int main(void){
	alignment_tests();
	boundary_tests();
	legacy_overlap_tests();
	fault_tests();
	benchmark();
	printf("memcpy: %u failed\n",failed);
	return failed?1:0;
}
