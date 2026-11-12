// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/auxv.h>
#include<sys/mman.h>
#include<time.h>

struct load_worker{
	pthread_t thread;
	uint64_t cycles;
};

static bool started,stopped;

static uint64_t milliseconds(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now))return 0;
	return (uint64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static void*cpu_worker(void*argument){
	struct load_worker*worker=argument;
	volatile uint64_t state=1;
	while(!__atomic_load_n(&started,__ATOMIC_ACQUIRE));
	while(!__atomic_load_n(&stopped,__ATOMIC_ACQUIRE)){
		for(unsigned int i=0;i<16384;i++)state=state*6364136223846793005ULL+1;
		worker->cycles++;
	}
	return NULL;
}

int main(int argc,char**argv){
	unsigned int seconds=150,workers=16,created=0;
	bool shootdown=false;
	struct load_worker state[128]={0};
	uint64_t start,now,deadline,cycles=0,protects=0,mappings=0;
	size_t size;
	unsigned char*page=NULL;
	int failed=0;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--shootdown"))shootdown=true;
		else if(i+1<argc&&(!strcmp(argv[i],"--seconds")||!strcmp(argv[i],"--workers"))){
			bool duration=!strcmp(argv[i],"--seconds");
			char*end;
			unsigned long value=strtoul(argv[++i],&end,10);
			if(!*argv[i]||*end||!value||value>(duration?3600UL:128UL))return 2;
			if(duration)seconds=(unsigned int)value;
			else workers=(unsigned int)value;
		}else return 2;
	}
	unsigned long page_size=getauxval(AT_PAGESZ);
	if(!page_size||page_size>SIZE_MAX/32)return 1;
	size=(size_t)page_size*32;
	if(shootdown){
		page=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(page==MAP_FAILED)return 1;
	}
	for(unsigned int i=0;i<workers;i++){
		int r=pthread_create(&state[i].thread,NULL,cpu_worker,&state[i]);
		if(r){fprintf(stderr,"pthread_create: %s\n",strerror(r));failed=1;break;}
		created++;
	}
	start=milliseconds();
	deadline=start+(uint64_t)seconds*1000;
	printf("adb-load: workers=%u seconds=%u shootdown=%u\n",created,seconds,shootdown);
	fflush(stdout);
	__atomic_store_n(&started,true,__ATOMIC_RELEASE);
	while(!failed&&(now=milliseconds())&&now<deadline){
		if(!shootdown){
			struct timespec delay={.tv_nsec=1000000};
			nanosleep(&delay,NULL);
			continue;
		}
		page[0]=0x5a;
		if(mprotect(page,size,PROT_READ)||page[0]!=0x5a||
			mprotect(page,size,PROT_READ|PROT_WRITE)){
			fprintf(stderr,"mprotect/check: %s\n",strerror(errno));
			failed=1;
			break;
		}
		protects+=2;
		if(!(protects%64)){
			if(munmap(page,size)){failed=1;break;}
			page=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
			if(page==MAP_FAILED){page=NULL;failed=1;break;}
			mappings++;
		}
	}
	__atomic_store_n(&stopped,true,__ATOMIC_RELEASE);
	for(unsigned int i=0;i<created;i++){
		if(pthread_join(state[i].thread,NULL)||!state[i].cycles)failed=1;
		cycles+=state[i].cycles;
	}
	if(page&&munmap(page,size))failed=1;
	now=milliseconds();
	if(!start||now<deadline||created!=workers||!cycles||(shootdown&&!protects))failed=1;
	printf("adb-load: elapsed_ms=%llu cycles=%llu protects=%llu mappings=%llu failed=%d\n",
		(unsigned long long)(now>=start?now-start:0),(unsigned long long)cycles,
		(unsigned long long)protects,(unsigned long long)mappings,failed);
	return failed;
}
