/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Built against Linux libc, executed by the unmodified Linux guest. */
#define _GNU_SOURCE
#include<pthread.h>
#include<sched.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/mount.h>
#include<sys/utsname.h>
#include<sys/wait.h>
#include<sys/reboot.h>
#include<fcntl.h>
#include<unistd.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>
#include<errno.h>
#include<termios.h>

#define MAX_CPUS 8
#define ROUNDS 16
#define ITERATIONS 1000
#define TEST_PAGE 4096
#define PATTERN UINT64_C(0x1234000000000000)

typedef struct worker{
	unsigned id;
	pthread_t thread;
}worker;

static pthread_barrier_t begin,end;
static volatile uint64_t*alias;
static uint64_t counter;
static unsigned failures;
static _Thread_local uint64_t tls_cookie;

static void*run_worker(void*argument){
	worker*current=argument;
	cpu_set_t affinity;
	CPU_ZERO(&affinity);
	CPU_SET(current->id,&affinity);
	if(sched_setaffinity(0,sizeof(affinity),&affinity))__atomic_add_fetch(&failures,1,__ATOMIC_RELAXED);
	tls_cookie=PATTERN|current->id;
	for(unsigned round=0;round<ROUNDS;round++){
		pthread_barrier_wait(&begin);
		if(*alias!=(PATTERN|round)||sched_getcpu()!=(int)current->id||tls_cookie!=(PATTERN|current->id))
			__atomic_add_fetch(&failures,1,__ATOMIC_RELAXED);
		for(unsigned index=0;index<ITERATIONS;index++)__atomic_add_fetch(&counter,1,__ATOMIC_RELAXED);
		pthread_barrier_wait(&end);
	}
	return NULL;
}

static int write_all(const void*data,size_t size){
	const char*cursor=data;
	while(size){
		ssize_t written=write(STDOUT_FILENO,cursor,size);
		if(written<0&&errno==EINTR)continue;
		if(written<=0)return -1;
		cursor+=written;
		size-=written;
	}
	return 0;
}

static int init_environment(void){
	if(mount("devtmpfs","/dev","devtmpfs",0,NULL)||mount("proc","/proc","proc",0,NULL)||mount("sysfs","/sys","sysfs",0,NULL))return -1;
	int console=open("/dev/console",O_RDWR);
	if(console<0)return -1;
	for(int fd=0;fd<3;fd++)if(dup2(console,fd)<0)return -1;
	if(console>2)close(console);
	setvbuf(stdout,NULL,_IOLBF,0);
	puts("KVM_LINUX_USERSPACE_READY");
	struct utsname name;
	if(uname(&name))return -1;
	printf("%s %s %s %s %s\n",name.sysname,name.nodename,name.release,name.version,name.machine);
	pid_t shell=fork();
	if(shell<0)return -1;
	if(!shell){
		execl("/bin/sh","sh","-c","test -r /proc/cpuinfo && test -d /sys/devices && echo KVM_LINUX_SHELL_PASS",NULL);
		_exit(127);
	}
	int status;
	pid_t waited;
	do{
		waited=waitpid(shell,&status,0);
	}while(waited<0&&errno==EINTR);
	return waited==shell&&WIFEXITED(status)&&!WEXITSTATUS(status)?0:-1;
}

int main(int argc,char**argv){
	bool initial=getpid()==1;
	char*tail=NULL;
	const char*text=initial?getenv("vmm_test_cpus"):(argc==2?argv[1]:NULL);
	unsigned long count=text?strtoul(text,&tail,10):0;
	if(!count||count>MAX_CPUS||!tail||*tail)return 2;
	if(initial&&init_environment())return 1;
	if(sysconf(_SC_NPROCESSORS_ONLN)!=(long)count)return 1;
	alarm(90);
	int fd=open("/tlb-backing",O_RDWR|O_CREAT|O_TRUNC,0600);
	if(fd<0||ftruncate(fd,ROUNDS*TEST_PAGE))return 1;
	uint64_t*backing=mmap(NULL,ROUNDS*TEST_PAGE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(backing==MAP_FAILED)return 1;
	/* Keep every physical page alive in a second mapping so replacing the
	 * tested VA cannot accidentally reuse its previous backing frame. */
	for(unsigned round=0;round<ROUNDS;round++)backing[round*TEST_PAGE/8]=PATTERN|round;
	alias=mmap(NULL,TEST_PAGE,PROT_READ,MAP_SHARED,fd,0);
	if(alias==MAP_FAILED)return 1;
	if(pthread_barrier_init(&begin,NULL,count+1)||pthread_barrier_init(&end,NULL,count+1))return 1;
	worker workers[MAX_CPUS]={0};
	for(unsigned id=0;id<count;id++){
		workers[id].id=id;
		if(pthread_create(&workers[id].thread,NULL,run_worker,&workers[id]))return 1;
	}
	for(unsigned round=0;round<ROUNDS;round++){
		void*mapped=mmap((void*)alias,TEST_PAGE,PROT_READ,MAP_SHARED|MAP_FIXED,fd,round*TEST_PAGE);
		if(mapped==MAP_FAILED)return 1;
		pthread_barrier_wait(&begin);
		pthread_barrier_wait(&end);
	}
	for(unsigned id=0;id<count;id++)if(pthread_join(workers[id].thread,NULL))failures++;
	pthread_barrier_destroy(&begin);
	pthread_barrier_destroy(&end);
	munmap((void*)alias,TEST_PAGE);
	munmap(backing,ROUNDS*TEST_PAGE);
	close(fd);
	unlink("/tlb-backing");
	if(failures||counter!=count*ROUNDS*ITERATIONS){
		fprintf(stderr,"FAIL: Linux SMP failures%u counter%llu\n",failures,(unsigned long long)counter);
		return 1;
	}
	printf("KVM_LINUX_SMP_PASS: cpus%lu atomics%llu remaps%u TLS and affinity verified\n",count,(unsigned long long)counter,ROUNDS);
	fflush(stdout);
	/* Force a finite FIFO to fill despite VM-exit overhead, then require
	 * the real PL011 driver/IRQ to drain its pending console queue. */
	struct termios saved,slow;
	if(tcgetattr(STDOUT_FILENO,&saved))return 1;
	slow=saved;
	if(cfsetispeed(&slow,B300)||cfsetospeed(&slow,B300)||tcsetattr(STDOUT_FILENO,TCSADRAIN,&slow))return 1;
	char output[128];
	memset(output,'x',sizeof(output));
	output[sizeof(output)-1]='\n';
	if(write_all(output,sizeof(output)))return 1;
	if(tcdrain(STDOUT_FILENO)||tcsetattr(STDOUT_FILENO,TCSADRAIN,&saved))return 1;
	puts("KVM_LINUX_CONSOLE_PASS: queued 128 bytes at 300 baud");
	if(initial){
		sleep(1);
		puts("KVM_LINUX_TIMER_PASS");
		fflush(stdout);
		reboot(RB_POWER_OFF);
		return 1;
	}
	return 0;
}
