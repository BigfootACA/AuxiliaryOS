/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include<sys/mman.h>
#include"arm64-context.h"

extern char**environ;

static unsigned cpu_count(void){
	char line[256];
	unsigned count=0;
	FILE*f=fopen("/proc/cpuinfo","r");
	if(!f)return 0;
	while(fgets(line,sizeof(line),f))if(!strncmp(line,"processor",9))count++;
	fclose(f);
	return count;
}

static bool wait_good(pid_t child){
	int status;
	pid_t result;
	do result=waitpid(child,&status,0);while(result<0&&errno==EINTR);
	if(result!=child||!WIFEXITED(status)||WEXITSTATUS(status)){
		fprintf(stderr,"arm64 standalone: child=%ld wait=%ld status=%#x\n",
			(long)child,(long)result,result==child?status:0);
		return false;
	}
	return true;
}

static int snapshot_selftest(void){
	arm64_context_failure frame={0};
	void*pages=mmap(NULL,32*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	uint64_t wrong=0;
	pid_t original=getpid();
	if(pages==MAP_FAILED)return 1;
	long result=ktest_arm64_context_probe(1,-1,pages,&frame,-1,&wrong,false);
	bool good=result==-305&&frame.code==-305&&frame.actual==0&&frame.expected==0x55a;
	for(unsigned i=19;i<31;i++)if(frame.regs[i]!=0x1000+i)good=false;
	if(frame.sp!=frame.anchor||frame.fpcr!=0x400000||frame.fpsr!=8)good=false;
	for(unsigned i=0;i<64;i++)if(frame.vectors[i]!=0x0101010101010101ULL*(i/2+1))good=false;
	if(original!=getpid())return good?0:1;
	ktest_arm64_context_dump(&frame);
	int status;
	pid_t child;
	do child=waitpid(-1,&status,0);while(child<0&&errno==EINTR);
	good=good&&child>0&&WIFEXITED(status)&&!WEXITSTATUS(status);
	printf("arm64 snapshot selftest: %s\n",good?"PASS":"FAIL");
	return good?0:1;
}

int main(int argc,char**argv){
	ktest_arm64_context_executable=argv[0];
	ktest_arm64_context_external=true;
	if(argc==2&&!strcmp(argv[1],"--test")){
		char*args[]={argv[0],"--qemu",NULL};
		execve(args[0],args,environ);
		return 111;
	}
	if(argc==3&&!strcmp(argv[1],"--test")){
		if(!strcmp(argv[2],"snapshot"))return snapshot_selftest();
		if(!strcmp(argv[2],"block")){
			pid_t children[8];
			unsigned failed=0;
			for(unsigned i=0;i<8;i++){
				children[i]=fork();
				if(!children[i]){
					ktest_arm64_context_block=true;
					return ktest_arm64_context_worker();
				}
			}
			for(unsigned i=0;i<8;i++)if(children[i]<0||!wait_good(children[i]))failed++;
			printf("arm64 block reproduction: failed=%u\n",failed);
			return failed?1:0;
		}
		if(strcmp(argv[2],"smoke"))return 2;
		char*args[]={argv[0],"--seconds","3","--shootdown",NULL};
		execve(args[0],args,environ);
		return 111;
	}
	if(argc==2&&!strcmp(argv[1],"--snapshot-selftest"))return snapshot_selftest();
	if(argc==6&&!strcmp(argv[1],"--worker")){
		ktest_arm64_context_tlb=atoi(argv[3])!=0;
		ktest_arm64_context_external=atoi(argv[4])!=0;
		ktest_arm64_context_block=atoi(argv[5])!=0;
		return ktest_arm64_context_worker();
	}
	unsigned seconds=600,workers=cpu_count()*2,completed=0,failed=0;
	bool shootdown=false,qemu=false,block=false;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--seconds")&&i+1<argc)seconds=(unsigned)strtoul(argv[++i],NULL,10);
		else if(!strcmp(argv[i],"--workers")&&i+1<argc)workers=(unsigned)strtoul(argv[++i],NULL,10);
		else if(!strcmp(argv[i],"--shootdown"))shootdown=true;
		else if(!strcmp(argv[i],"--qemu"))qemu=true;
		else if(!strcmp(argv[i],"--block"))block=true;
		else{
			fprintf(stderr,"usage: %s [--seconds N] [--workers N] [--shootdown] [--qemu] [--block]\n",argv[0]);
			return 2;
		}
	}
	if(!seconds||seconds>3600||!workers||workers>128)return 2;
	struct timespec start,now;
	if(clock_gettime(CLOCK_MONOTONIC,&start))return 1;
	printf("arm64 standalone: seconds=%u workers=%u shootdown=%d external_irq=%d placement=scheduler\n",
		seconds,workers,shootdown,!qemu);
	fflush(stdout);
	do{
		pid_t children[128];
		for(unsigned i=0;i<workers;i++){
			children[i]=fork();
			if(!children[i]){
				char*args[]={argv[0],"--worker","v1",shootdown?"1":"0",qemu?"0":"1",block?"1":"0",NULL};
				execve(args[0],args,environ);
				_exit(111);
			}
		}
		for(unsigned i=0;i<workers;i++){
			if(children[i]>0&&wait_good(children[i]))completed++;
			else failed++;
		}
		if(clock_gettime(CLOCK_MONOTONIC,&now))return 1;
	}while(now.tv_sec-start.tv_sec<(time_t)seconds||
		(now.tv_sec-start.tv_sec==(time_t)seconds&&now.tv_nsec<start.tv_nsec));
	printf("arm64 standalone: elapsed=%lld workers=%u failed=%u GOT_before_after=1\n",
		(long long)(now.tv_sec-start.tv_sec),completed,failed);
	return failed||!completed?1:0;
}
