/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define _GNU_SOURCE
#include<sys/mman.h>
#include<unistd.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<stdbool.h>

extern int __memcmp_fallback(const void*left,const void*right,size_t size);

static unsigned passed,failed;

static int oracle(const void*left,const void*right,size_t size){
	const unsigned char*l=left,*r=right;
	for(size_t i=0;i<size;i++)if(l[i]!=r[i])return (int)l[i]-(int)r[i];
	return 0;
}

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		fprintf(stderr,"FAIL: %s\n",description);
	}
}

static void alignment_tests(void){
	unsigned char left[256] __attribute__((aligned(16))),right[256] __attribute__((aligned(16)));
	for(unsigned l=0;l<16;l++)for(unsigned r=0;r<16;r++)for(unsigned size=0;size<=128;size++){
		for(unsigned i=0;i<size;i++)left[l+i]=right[r+i]=(unsigned char)(i*37+0x80);
		check(!__memcmp_fallback(left+l,right+r,size),"equal data at each alignment and length");
		for(unsigned i=0;i<size;i++){
			unsigned char saved=right[r+i];
			right[r+i]^=0x91;
			check(__memcmp_fallback(left+l,right+r,size)==oracle(left+l,right+r,size),"first unsigned-byte difference at every position");
			check(__memcmp_fallback(right+r,left+l,size)==oracle(right+r,left+l,size),"reversed comparison preserves unsigned-byte ordering");
			right[r+i]=saved;
		}
	}
	for(unsigned start=0;start<32;start++)for(unsigned distance=1;distance<16;distance++){
		for(unsigned i=0;i<sizeof(left);i++)left[i]=(unsigned char)(i*29);
		check(
			__memcmp_fallback(left+start,left+start+distance,128)==oracle(left+start,left+start+distance,128),
			"overlapping comparison remains read-only and lexicographic"
		);
	}
}

static void boundary_tests(void){
	long page_size=sysconf(_SC_PAGESIZE);
	if(page_size<=0){
		check(false,"obtain native page size");
		return;
	}
	size_t page=(size_t)page_size;
	unsigned char*left=mmap(NULL,page*3,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	unsigned char*right=mmap(NULL,page*3,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(left==MAP_FAILED||right==MAP_FAILED){
		check(false,"create genuinely protected guard pages");
		if(left!=MAP_FAILED)munmap(left,page*3);
		if(right!=MAP_FAILED)munmap(right,page*3);
		return;
	}
	if(mprotect(left+page,page,PROT_READ|PROT_WRITE)||mprotect(right+page,page,PROT_READ|PROT_WRITE)){
		check(false,"make only the centre pages accessible");
		goto done;
	}
	memset(left+page,0xa5,page);
	memset(right+page,0xa5,page);
	for(size_t size=0;size<=128;size++){
		check(!__memcmp_fallback(left+2*page-size,right+2*page-size,size),"no full-word or byte read beyond the final page boundary");
		check(!__memcmp_fallback(left+page,right+page,size),"no alignment-prefix read before the first accessible byte");
		if(size){
			right[2*page-1]=0x7f;
			check(__memcmp_fallback(left+2*page-size,right+2*page-size,size)==0xa5-0x7f,"last-byte mismatch stays inside protected boundaries");
			right[2*page-1]=0xa5;
		}
	}
done:
	munmap(left,page*3);
	munmap(right,page*3);
}

static uint64_t ticks(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now))exit(2);
	return (uint64_t)now.tv_sec*UINT64_C(1000000000)+(uint64_t)now.tv_nsec;
}

static void benchmark(void){
	const size_t size=3U*1024U*1024U;
	const unsigned iterations=256;
	void*left=malloc(size),*right=malloc(size);
	if(!left||!right)exit(2);
	memset(left,0x5a,size);
	memset(right,0x5a,size);
	volatile int observed=0;
	uint64_t start=ticks();
	for(unsigned i=0;i<iterations;i++)observed|=__memcmp_fallback(left,right,size);
	uint64_t elapsed=ticks()-start;
	printf("memcmp3MiB: %u iterations, %.3f ms, result %d\n",iterations,(double)elapsed/1000000.0,observed);
	free(left);
	free(right);
}

int main(void){
	alignment_tests();
	boundary_tests();
	benchmark();
	printf("memcmp: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
