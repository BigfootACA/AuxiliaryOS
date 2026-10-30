/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<pthread.h>
#include<stdint.h>
#include<stdio.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/auxv.h>
#include<syscall.h>
#include<ipcbus.h>

enum{THREADS=4,ROUNDS=1000};
static uintptr_t mappings[THREADS];
static size_t page,length;
static void*anchor;
static unsigned arrived,generation,failed;

static void barrier(void){
	unsigned phase=__atomic_load_n(&generation,__ATOMIC_ACQUIRE);
	if(__atomic_add_fetch(&arrived,1,__ATOMIC_ACQ_REL)==THREADS){
		__atomic_store_n(&arrived,0,__ATOMIC_RELAXED);
		__atomic_add_fetch(&generation,1,__ATOMIC_RELEASE);
	}else while(__atomic_load_n(&generation,__ATOMIC_ACQUIRE)==phase)
		syscall(124,0,0,0,0,0,0);
}

static void*worker(void*arg){
	unsigned index=(uintptr_t)arg;
	int fd=memfd_create("mmap-stress",MFD_CLOEXEC);
	if(fd<0||ftruncate(fd,length)<0)__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
	for(unsigned round=0;round<ROUNDS;round++){
		barrier();
		bool file=(round&1)&&fd>=0;
		void*map=mmap(anchor,length,PROT_READ|PROT_WRITE,
			file?MAP_SHARED:MAP_PRIVATE|MAP_ANONYMOUS,file?fd:-1,0);
		mappings[index]=map==MAP_FAILED?0:(uintptr_t)map;
		uint64_t tag=((uint64_t)round<<32)|(index+1);
		if(map==MAP_FAILED)__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
		else for(size_t off=0;off<length;off+=page){
			*(volatile uint64_t*)((char*)map+off)=tag;
			*(volatile uint64_t*)((char*)map+off+page-8)=tag;
		}
		barrier();
		if(map!=MAP_FAILED){
			for(unsigned i=0;i<THREADS;i++)if(i!=index&&mappings[i]&&
				mappings[index]<mappings[i]+length&&mappings[i]<mappings[index]+length)
				__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
			for(size_t off=0;off<length;off+=page)if(
				*(volatile uint64_t*)((char*)map+off)!=tag||
				*(volatile uint64_t*)((char*)map+off+page-8)!=tag)
				__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
		}
		if(*(volatile uint64_t*)anchor!=0x12345678)__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
		barrier();
		if(map!=MAP_FAILED&&munmap(map,length)<0)__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
	}
	if(fd>=0)close(fd);
	return NULL;
}

int main(void){
	int bus=ipcbus_create();
	if(bus<0){printf("mmap threads: FAIL (bus mmap errno %d)\n",errno);return 1;}
	ipcbus_destroy(bus);
	page=getauxval(AT_PAGESZ),length=4*page;
	anchor=mmap(NULL,length,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anchor==MAP_FAILED)return 1;
	*(uint64_t*)anchor=0x12345678;
	pthread_t threads[THREADS];
	for(unsigned i=0;i<THREADS;i++)if(pthread_create(&threads[i],NULL,worker,(void*)(uintptr_t)i))return 1;
	for(unsigned i=0;i<THREADS;i++)pthread_join(threads[i],NULL);
	void*fixed=mmap(anchor,page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);
	if(fixed!=anchor||*(uint64_t*)anchor!=0)failed++;
	munmap(anchor,length);
	printf("mmap threads: %s (%u mappings, %u errors)\n",failed?"FAIL":"PASS",THREADS*ROUNDS,failed);
	return failed!=0;
}
