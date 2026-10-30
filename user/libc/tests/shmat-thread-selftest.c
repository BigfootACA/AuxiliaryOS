/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<pthread.h>
#include<stdint.h>
#include<stdio.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/shm.h>
#include<sys/auxv.h>
#include<syscall.h>

enum{ROUNDS=1000};
static uintptr_t mappings[2];
static size_t page,length;
static int segment;
static unsigned arrived,generation,failed;

static void barrier(void){
	unsigned phase=__atomic_load_n(&generation,__ATOMIC_ACQUIRE);
	if(__atomic_add_fetch(&arrived,1,__ATOMIC_ACQ_REL)==2){
		__atomic_store_n(&arrived,0,__ATOMIC_RELAXED);
		__atomic_add_fetch(&generation,1,__ATOMIC_RELEASE);
	}else while(__atomic_load_n(&generation,__ATOMIC_ACQUIRE)==phase)
		syscall(124,0,0,0,0,0,0);
}

static void*worker(void*arg){
	unsigned index=(uintptr_t)arg;
	for(unsigned round=0;round<ROUNDS;round++){
		barrier();
		void*map=index?mmap(NULL,length,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0):shmat(segment,NULL,0);
		mappings[index]=map==MAP_FAILED?0:(uintptr_t)map;
		uint64_t tag=((uint64_t)round<<32)|(index+1);
		if(map==MAP_FAILED)__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
		else for(size_t off=0;off<length;off+=page){
			*(volatile uint64_t*)((char*)map+off)=tag;
			*(volatile uint64_t*)((char*)map+off+page-8)=tag;
		}
		barrier();
		if(map!=MAP_FAILED){
			if(mappings[1-index]&&mappings[index]<mappings[1-index]+length&&
				mappings[1-index]<mappings[index]+length)
				__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
			for(size_t off=0;off<length;off+=page)if(
				*(volatile uint64_t*)((char*)map+off)!=tag||
				*(volatile uint64_t*)((char*)map+off+page-8)!=tag)
				__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
		}
		barrier();
		if(map!=MAP_FAILED&&(index?munmap(map,length):shmdt(map))<0)
			__atomic_add_fetch(&failed,1,__ATOMIC_RELAXED);
	}
	return NULL;
}

int main(void){
	page=getauxval(AT_PAGESZ),length=4*page;
	if((segment=shmget(IPC_PRIVATE,length,IPC_CREAT|0600))<0)return 1;
	pthread_t threads[2];
	for(unsigned i=0;i<2;i++)if(pthread_create(&threads[i],NULL,worker,(void*)(uintptr_t)i))return 1;
	for(unsigned i=0;i<2;i++)pthread_join(threads[i],NULL);
	uint64_t*anchor=mmap(NULL,length,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anchor==MAP_FAILED)return 1;
	*anchor=0x12345678;
	if(shmat(segment,anchor,0)!=MAP_FAILED||errno!=EINVAL||*anchor!=0x12345678)failed++;
	if(shmat(segment,anchor,SHM_REMAP)!=anchor)failed++;
	else if(shmdt(anchor)<0)failed++;
	shmctl(segment,IPC_RMID,NULL);
	printf("shmat threads: %s (%u mappings, %u errors)\n",failed?"FAIL":"PASS",2*ROUNDS,failed);
	return failed!=0;
}
