/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<fcntl.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<netinet/in.h>
#include<signal.h>
#include<pthread.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<syscall.h>
#include<kernel/task/syscall.h>
#include"arm64-context.h"

extern void ktest_arm64_context_handler(int sig);
extern char**environ;
volatile sig_atomic_t ktest_arm64_context_seen,ktest_arm64_context_bad;
const char*ktest_arm64_context_executable="/bin/ktest";
bool ktest_arm64_context_tlb,ktest_arm64_context_external;
bool ktest_arm64_context_block;

typedef struct mapping_race{
	void*shared;
	unsigned stop,cycles;
	int error;
}mapping_race;

static void*mapping_thread(void*arg){
	mapping_race*race=arg;
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		void*p=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(p==MAP_FAILED){race->error=errno;break;}
		*(volatile uint64_t*)p=0x12345678;
		if(mprotect(race->shared,4096,PROT_READ)||
			mprotect(p,4096,PROT_READ)||
			mprotect(race->shared,4096,PROT_READ|PROT_WRITE))race->error=errno;
		if(munmap(p,4096))race->error=errno;
		if(race->error)break;
		__atomic_add_fetch(&race->cycles,1,__ATOMIC_RELEASE);
		syscall(SYS_sched_yield,0,0,0,0,0,0);
	}
	return NULL;
}

void ktest_arm64_context_dump(const arm64_context_failure*f){
	char buffer[3072];
	size_t size=(size_t)snprintf(buffer,sizeof(buffer),
		"arm64 snapshot: pid=%ld code=%lld actual=%#llx expected=%#llx\n",
		(long)getpid(),(long long)f->code,(unsigned long long)f->actual,(unsigned long long)f->expected);
	for(unsigned i=0;i<31;i++)size+=(size_t)snprintf(buffer+size,sizeof(buffer)-size,"x%u=%016llx%c",i,
		(unsigned long long)f->regs[i],i%3==2||i==30?'\n':' ');
	size+=(size_t)snprintf(buffer+size,sizeof(buffer)-size,
		"sp=%016llx pc=%016llx nzcv=%016llx tls=%016llx fpcr=%#llx fpsr=%#llx\n",
		(unsigned long long)f->sp,(unsigned long long)f->pc,(unsigned long long)f->pstate,
		(unsigned long long)f->tls,(unsigned long long)f->fpcr,(unsigned long long)f->fpsr);
	for(unsigned i=0;i<32;i++)size+=(size_t)snprintf(buffer+size,sizeof(buffer)-size,"q%u=%016llx%016llx\n",i,
		(unsigned long long)f->vectors[i*2+1],(unsigned long long)f->vectors[i*2]);
	for(size_t offset=0;offset<size;){
		long written=syscall(SYS_write,2,buffer+offset,size-offset,0,0,0);
		if(written==-EINTR)continue;
		if(written<=0)break;
		offset+=(size_t)written;
	}
}

/* AArch64 Linux signal ABI: mcontext starts at ucontext offset 0xb0. */
static void context_fault(int sig,void*info,void*context){
	arm64_context_failure frame={.code=-sig};
	const uint64_t*sc=(const void*)((const char*)context+0xb0);
	const uint32_t*fp=(const void*)((const char*)sc+288);
	memcpy(frame.regs,sc+1,sizeof(frame.regs));
	frame.sp=sc[32],frame.pc=sc[33],frame.pstate=sc[34];
	frame.actual=sc[0],frame.expected=(uint64_t)((const int*)info)[2];
	__asm__ volatile("mrs %0,tpidr_el0":"=r"(frame.tls));
	if(fp[0]==0x46508001&&fp[1]>=528){
		frame.fpsr=fp[2],frame.fpcr=fp[3];
		memcpy(frame.vectors,fp+4,sizeof(frame.vectors));
	}
	ktest_arm64_context_dump(&frame);
	if(signal(sig,SIG_DFL)==SIG_ERR)_exit(128+sig);
}

int ktest_arm64_context_fault_setup(void){
	struct sigaction action={.sa_flags=SA_SIGINFO};
	/* libc exposes the one-argument member for both native handler ABIs. */
	union{void(*full)(int,void*,void*);void(*simple)(int);}handler={.full=context_fault};
	action.sa_handler=handler.simple;
	return sigaction(SIGSEGV,&action,NULL)||sigaction(SIGBUS,&action,NULL)||
		sigaction(SIGILL,&action,NULL)||sigaction(SIGFPE,&action,NULL);
}

static bool network_setup(void){
	int fd=socket(AF_INET,SOCK_DGRAM,0);
	struct ifreq request={0};
	struct sockaddr_in*address=(void*)&request.ifr_addr;
	if(fd<0)return false;
	strcpy(request.ifr_name,"eth0");
	address->sin_family=AF_INET;
	address->sin_addr.s_addr=inet_addr("10.0.2.15");
	bool good=ioctl(fd,SIOCSIFADDR,&request)==0;
	address->sin_addr.s_addr=inet_addr("255.255.255.0");
	good=good&&ioctl(fd,SIOCSIFNETMASK,&request)==0;
	request.ifr_flags=IFF_UP;
	good=good&&ioctl(fd,SIOCSIFFLAGS,&request)==0;
	close(fd);
	return good;
}

static bool wait_ok(pid_t pid){
	int status;
	pid_t result;
	do result=waitpid(pid,&status,0);while(result<0&&errno==EINTR);
	return result==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

static void cpu_sample(const char*phase){
	char line[1024];
	FILE*f=fopen("/proc/interrupts","r");
	if(!f)return;
	if(fgets(line,sizeof(line),f)&&!strncmp(line,"TICK:",5))
		printf("arm64 placement: pid=%ld phase=%s stat39=unavailable global_%s",
			(long)getpid(),phase,line);
	fclose(f);
	fflush(stdout);
}

static int context_socket(void){
	int fd=socket(AF_INET,SOCK_DGRAM,0);
	struct sockaddr_in peer={.sin_family=AF_INET,.sin_port=htons(24444),
		.sin_addr={.s_addr=inet_addr("10.0.2.2")}};
	struct timeval timeout={2,0};
	if(fd<0)return -1;
	if(connect(fd,(void*)&peer,sizeof(peer))||
		setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))){
		close(fd);
		return -1;
	}
	return fd;
}

int ktest_arm64_context_worker(void){
	if(ktest_arm64_context_tlb||ktest_arm64_context_external)cpu_sample("start");
	int got=ktest_arm64_got_check();
	if(got<32){fprintf(stderr,"arm64 context: initial GOT check failed\n");return 1;}
	struct sigaction action={.sa_handler=ktest_arm64_context_handler};
	pid_t self=getpid(),sender;
	int fd=-1,child_fd=-1;
	if(ktest_arm64_context_block)fd=child_fd=open("/dev/vda",O_RDONLY);
	else if(!ktest_arm64_context_external){fd=context_socket();child_fd=context_socket();}
	void*pages=mmap(NULL,32*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	void*shared=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(((!ktest_arm64_context_external||ktest_arm64_context_block)&&(fd<0||child_fd<0))||pages==MAP_FAILED||
		shared==MAP_FAILED||sigaction(SIGUSR1,&action,NULL)||ktest_arm64_context_fault_setup()){
		fprintf(stderr,"arm64 context: setup failed: %s\n",strerror(errno));
		return 1;
	}
	*(uint64_t*)shared=0x55a;
	ktest_arm64_context_seen=ktest_arm64_context_bad=0;
	sender=fork();
	if(sender<0){close(fd);return 1;}
	if(!sender){
		struct timespec nap={0,1000000};
		for(unsigned i=0;i<64;i++){
			nanosleep(&nap,NULL);
			if(kill(self,SIGUSR1))break;
		}
		_exit(0);
	}
	mapping_race race={.shared=shared};
	pthread_t thread=NULL;
	if(ktest_arm64_context_tlb&&pthread_create(&thread,NULL,mapping_thread,&race)){
		wait_ok(sender);
		return 1;
	}
	for(unsigned i=0;thread&&i<10000&&!__atomic_load_n(&race.cycles,__ATOMIC_ACQUIRE);i++)
		syscall(SYS_sched_yield,0,0,0,0,0,0);
	arm64_context_failure failure={0};
	long child=ktest_arm64_context_probe(32,fd,pages,&failure,child_fd,shared,ktest_arm64_context_block);
	if(child&&thread){
		__atomic_store_n(&race.stop,1,__ATOMIC_RELEASE);
		if(pthread_join(thread,NULL)||race.error||!race.cycles){
			fprintf(stderr,"arm64 context: mapping racer error=%d cycles=%u\n",race.error,race.cycles);
			if(child>0)wait_ok((pid_t)child);
			wait_ok(sender);
			return 1;
		}
		printf("arm64 shootdown: pid=%ld mapping_cycles=%u placement=scheduler\n",(long)getpid(),race.cycles);
	}
	munmap(pages,32*4096);
	munmap(shared,4096);
	close(fd);
	if(child_fd!=fd)close(child_fd);
	if(!child)return 0;
	bool good=child>0&&wait_ok((pid_t)child);
	if(child<0){
		int status;
		while(waitpid(-1,&status,0)>0);
		ktest_arm64_context_dump(&failure);
		return 1;
	}
	bool sender_good=wait_ok(sender);
	if(ktest_arm64_context_tlb||ktest_arm64_context_external)cpu_sample("end");
	if(!sender_good||!good||!ktest_arm64_context_seen||ktest_arm64_context_bad)
		fprintf(stderr,"arm64 context: child=%d sender=%d signals=%d handler_bad=%d\n",
			good,sender_good,ktest_arm64_context_seen,ktest_arm64_context_bad);
	return sender_good&&good&&ktest_arm64_context_seen>0&&!ktest_arm64_context_bad&&
		ktest_arm64_got_check()==got?0:1;
}

static bool irq_counts(unsigned long long*out){
	char line[512];
	FILE*f=fopen("/proc/interrupts","r");
	if(!f)return false;
	out[0]=out[1]=0;
	while(fgets(line,sizeof(line),f)){
		char*colon=strchr(line,':');
		if(!colon)continue;
		unsigned long long count=strtoull(colon+1,NULL,10);
		if(strstr(line,"timer"))out[0]+=count;
		if(strstr(line,"virtio"))out[1]+=count;
	}
	fclose(f);
	return true;
}

bool ktest_arm64_context_stress(void){
	unsigned long long before[2],after[2];
	unsigned completed=0,failed=0;
	if(!network_setup()||!irq_counts(before))return false;
	printf("arm64 context: starting 128 exec workers with clone and signal probes\n");
	fflush(stdout);
	for(unsigned batch=0;batch<16;batch++){
		pid_t children[8];
		for(unsigned i=0;i<8;i++){
			children[i]=fork();
			if(!children[i]){
				char*args[]={(char*)ktest_arm64_context_executable,
					ktest_arm64_context_tlb?"--arm64-context-tlb-worker":"--arm64-context-worker",NULL};
				execve(args[0],args,environ);
				_exit(111);
			}
		}
		for(unsigned i=0;i<8;i++){
			if(children[i]>0&&wait_ok(children[i]))completed++;
			else failed++;
		}
		printf("arm64 context: batch %u completed, %u failed\n",batch+1,failed);
		fflush(stdout);
	}
	if(!irq_counts(after))return false;
	printf("arm64 context: %u workers, %u failed; timer IRQs %llu, virtio IRQs %llu\n",
		completed,failed,after[0]-before[0],after[1]-before[1]);
	return !failed&&completed==128&&after[0]-before[0]>=128&&after[1]-before[1]>=128;
}
