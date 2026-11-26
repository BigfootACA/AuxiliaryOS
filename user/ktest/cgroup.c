/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * cgroup2 at /sys/fs/cgroup: making a group, moving a process into it,
 * its descendants staying in it however they detach, cgroup.events and
 * its POLLPRI, cgroup.kill, rmdir only of an empty group, and only root
 * changing any of it.
 */
#include<tests/wait.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/mman.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define CG "/sys/fs/cgroup"
#define GROUP CG "/ktest"

#define MPOL_BIND 2
#define MPOL_F_NODE (1U<<0)
#define MPOL_F_ADDR (1U<<1)
#define MPOL_F_MEMS_ALLOWED (1U<<2)
#define SYS_GET_MEMPOLICY SYS_get_mempolicy
#define SYS_SET_MEMPOLICY SYS_set_mempolicy

static ssize_t read_file(const char*path,char*buf,size_t len){
	int fd=open(path,O_RDONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=read(fd,buf,len-1);
	close(fd);
	if(n>=0)buf[n]=0;
	return n;
}

static int write_file(const char*path,const char*text){
	int fd=open(path,O_WRONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=write(fd,text,strlen(text));
	close(fd);
	return n==(ssize_t)strlen(text)?0:-1;
}

static int count_lines(const char*text){
	int n=0;
	for(;*text;text++)n+=*text=='\n';
	return n;
}

static uint64_t event_value(const char*text,const char*name){
	const char*p=strstr(text,name);
	if(!p)return UINT64_MAX;
	p+=strlen(name);
	while(*p==' '||*p=='\t')p++;
	return strtoull(p,NULL,10);
}

static void sleep_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

// a child that joins the group, and leaves three processes running in it, one detached by setsid
static int join_and_spread(int ready){
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	if(!fork()){
		setsid();
		if(!fork())for(;;)pause();
		for(;;)pause();
	}
	(void)write(ready,"r",1);
	for(;;)pause();
}

static int stranger(void){
	if(setuid(1000))return 1;
	if(mkdir(CG "/nope",0755)>=0||errno!=EACCES)return 2;
	if(write_file(GROUP "/cgroup.procs","0")>=0||errno!=EACCES)return 3;
	if(write_file(GROUP "/cgroup.signal","15")>=0||errno!=EACCES)return 4;
	return 0;
}

static int cpuset_member(unsigned node){
	uint64_t mask[4]={0};
	int mode=-1,resident=-1;
	void*page;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	if(syscall(SYS_GET_MEMPOLICY,(uintn_t)&mode,(uintn_t)mask,256,0,
		MPOL_F_MEMS_ALLOWED,0))return 2;
	if(mode!=0||mask[0]!=(UL(1)<<node)||mask[1]||mask[2]||mask[3]){
		printf("  cpuset member mask %llx mode %d expected %llx\n",
			(unsigned long long)mask[0],mode,(unsigned long long)(UL(1)<<node));
		return 3;
	}
	mask[0]=UL(1)<<node;
	if(syscall(SYS_SET_MEMPOLICY,MPOL_BIND,(uintn_t)mask,256,0,0,0))return 4;
	page=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(page==MAP_FAILED)return 5;
	*(volatile unsigned char*)page=0x5a;
	if(syscall(SYS_GET_MEMPOLICY,(uintn_t)&resident,0,0,(uintn_t)page,
		MPOL_F_ADDR|MPOL_F_NODE,0))return 6;
	if(resident!=(int)node)return 7;
	munmap(page,4096);
	return 0;
}

static void test_cpuset(void){
	char buf[512],cpus[512],mems[512];
	unsigned node=0;
	int status=0;
	pid_t pid;
	check(read_file(CG "/cgroup.controllers",buf,sizeof(buf))>0&&
		strstr(buf,"cpuset"),"cpuset is available");
	check(write_file(CG "/cgroup.subtree_control","+cpuset")==0,
		"cpuset is enabled for children");
	check(read_file(CG "/cgroup.subtree_control",buf,sizeof(buf))>0&&
		strstr(buf,"cpuset"),"and is reported as enabled");
	check(read_file(GROUP "/cpuset.cpus.effective",cpus,sizeof(cpus))>0&&
		read_file(GROUP "/cpuset.mems.effective",mems,sizeof(mems))>0,
		"a child inherits effective CPU and memory sets");
	check(read_file(GROUP "/cpuset.cpus",buf,sizeof(buf))==1&&buf[0]=='\n'&&
		read_file(GROUP "/cpuset.mems",buf,sizeof(buf))==1&&buf[0]=='\n',
		"configured sets start empty");
	while(mems[node]&&mems[node]!=','&&(mems[node]<'0'||mems[node]>'9'))node++;
	unsigned nid=(unsigned)(mems[node]-'0');
	snprintf(buf,sizeof(buf),"%u",nid);
	check(write_file(GROUP "/cpuset.mems",buf)==0,
		"one memory node can be configured");
	check(read_file(GROUP "/cpuset.mems.effective",mems,sizeof(mems))>0&&
		mems[0]==(char)('0'+nid),"and is effective");
	check(write_file(GROUP "/cpuset.mems","255")<0&&errno==EINVAL,
		"a node without memory is rejected");
	check(read_file(GROUP "/cpuset.cpus.effective",cpus,sizeof(cpus))>0,
		"the effective CPU set is readable");
	char*comma=strchr(cpus,',');
	if(comma)*comma=0;
	check(write_file(GROUP "/cpuset.cpus",cpus)==0,
		"one online CPU can be configured");
	pid=fork();
	if(!pid)_exit(cpuset_member(nid));
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"a member allocates only in its cpuset");
	if(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status))
		printf("  cpuset member failed at %d\n",WEXITSTATUS(status));
	check(write_file(GROUP "/cpuset.mems","")==0&&
		write_file(GROUP "/cpuset.cpus","")==0,
		"empty writes restore inheritance");
}

static int memory_member(int ready,int go){
	char text[128];
	int fd;
	void*anon,*file;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	anon=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anon==MAP_FAILED)return 2;
	((volatile unsigned char*)anon)[0]=0x11;
	((volatile unsigned char*)anon)[4096]=0x22;
	fd=memfd_create("ktest-memory",0);
	if(fd<0||ftruncate(fd,2*4096))return 3;
	file=mmap(NULL,2*4096,PROT_READ,MAP_SHARED,fd,0);
	if(file==MAP_FAILED)return 4;
	(void)((volatile unsigned char*)file)[0];
	(void)((volatile unsigned char*)file)[4096];
	if(read_file(GROUP "/memory.current",text,sizeof(text))<=0)return 5;
	if(write(ready,text,strlen(text))!=(ssize_t)strlen(text))return 6;
	if(read(go,text,1)!=1)return 7;
	munmap(file,2*4096);
	munmap(anon,2*4096);
	close(fd);
	return 0;
}

static int memory_file_member(void){
	int fd;
	static const char page[64];
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	fd=open("/tmp/ktest-memory-residual",O_CREAT|O_RDWR,0600);
	if(fd<0)return 2;
	if(write(fd,page,sizeof(page))!=(ssize_t)sizeof(page)){
		close(fd);
		return 3;
	}
	close(fd);
	return 0;
}

static int memory_swap_member(int ready,int go){
	char value=0x5a,text[128];
	void*anon;
	ssize_t n;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	anon=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anon==MAP_FAILED)return 2;
	*(volatile char*)anon=value;
	if(write(ready,"r",1)!=1)return 3;
	if(read(go,text,1)!=1)return 4;
	if(write_file(CG "/cgroup.procs","0"))return 5;
	if(*(volatile char*)anon!=value)return 6;
	n=read_file(GROUP "/memory.current",text,sizeof(text));
	if(n<=0||write(ready,text,(size_t)n)!=n)return 7;
	munmap(anon,4096);
	return 0;
}

static void test_memory(void){
	char buf[512],stat[256];
	int ready[2],go[2],status=0;
	pid_t child;
	uint64_t current;
	check(write_file(CG "/cgroup.subtree_control","+memory")==0,
		"the memory controller can be enabled for children");
	check(read_file(CG "/cgroup.controllers",buf,sizeof(buf))>0&&strstr(buf,"memory"),
		"memory is listed as a cgroup controller");
	check(read_file(GROUP "/memory.current",buf,sizeof(buf))>0&&
		strtoull(buf,NULL,10)==0,
		"a memory cgroup starts with an empty charge");
	check(read_file(GROUP "/memory.max",buf,sizeof(buf))>0&&!strncmp(buf,"max",3),
		"memory.max starts unlimited");
	check(write_file(GROUP "/memory.max","not-a-limit")<0&&errno==EINVAL,
		"memory.max rejects malformed limits");
	check(write_file(GROUP "/memory.max","-1")<0&&errno==EINVAL,
		"memory.max rejects negative limits");
	check(write_file(GROUP "/memory.max","-2M")<0&&errno==EINVAL,
		"memory.max rejects signed suffix limits");
	check(write_file(GROUP "/memory.max","18446744073709551616")<0&&errno==EOVERFLOW,
		"memory.max rejects overflowing limits");
	check(write_file(GROUP "/memory.reclaim","0")<0&&errno==EINVAL,
		"memory.reclaim rejects a zero request");
	check(write_file(GROUP "/memory.reclaim","-1")<0&&errno==EINVAL,
		"memory.reclaim rejects negative requests");
	check(write_file(GROUP "/memory.reclaim","18446744073709551615")<0&&errno==EINVAL,
		"memory.reclaim rejects the unlimited sentinel");
	check(pipe(ready)==0&&pipe(go)==0,"synchronize a memory charge target");
	child=fork();
	if(!child)_exit(memory_member(ready[1],go[0]));
	close(ready[1]);
	close(go[0]);
	ssize_t ready_bytes=child>0?read(ready[0],buf,sizeof(buf)-1):-1;
	if(ready_bytes>0)buf[ready_bytes]=0;
	check(ready_bytes>0,
		"anonymous and file pages charge a memory cgroup");
	current=ready_bytes>0?strtoull(buf,NULL,10):0;
	check(current>=4*4096,"memory.current includes both page kinds");
	check(read_file(GROUP "/memory.stat",stat,sizeof(stat))>0&&
		strstr(stat,"anon ")&&strstr(stat,"file "),
		"memory.stat reports anonymous and file charges");
	check(write_file(GROUP "/memory.max","8192")==0,
		"a lower memory.max is accepted");
	check(read_file(GROUP "/memory.current",buf,sizeof(buf))>0&&
		strtoull(buf,NULL,10)<=8192,
		"lowering memory.max reclaims clean file pages");
	check(read_file(GROUP "/memory.events",stat,sizeof(stat))>0&&
		strstr(stat,"max ")&&strstr(stat,"oom ")&&strstr(stat,"oom_kill "),
		"memory.events exposes limit and OOM counters");
	write(go[1],"x",1);
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a charged child releases its memory on exit");
	close(ready[0]);
	close(go[1]);
	check(pipe(ready)==0&&pipe(go)==0,"synchronize a swap charge owner");
	child=fork();
	if(!child)_exit(memory_swap_member(ready[1],go[0]));
	close(ready[1]);
	close(go[0]);
	check(child>0&&read(ready[0],buf,1)==1&&
		write_file(GROUP "/memory.reclaim","4096")==0,
		"memory.reclaim swaps an anonymous cgroup page");
	write(go[1],"x",1);
	ssize_t owner_bytes=child>0?read(ready[0],buf,sizeof(buf)-1):-1;
	if(owner_bytes>0)buf[owner_bytes]=0;
	check(owner_bytes>0&&strtoull(buf,NULL,10)>=4096,
		"swap-in restores the original charge cgroup after a move");
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"swap owner cleanup releases the restored page");
	close(ready[0]);
	close(go[1]);
	check(write_file(GROUP "/memory.max","max")==0,
		"the residual-cache removal test restores an unlimited limit");
	child=fork();
	if(!child)_exit(memory_file_member());
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"a file-only charge survives its writer");
	check(write_file(GROUP "/memory.reclaim","4096")==0,
		"memory.reclaim drops an unmapped file page");
	child=fork();
	if(!child)_exit(memory_file_member());
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"a second file-only charge can be re-created");
	check(rmdir(GROUP)==0,"a cgroup reparents residual file charges on removal");
	(void)unlink("/tmp/ktest-memory-residual");
	check(mkdir(GROUP,0755)==0,"a removed memory cgroup can be recreated");
	check(write_file(GROUP "/memory.max","0")==0,
		"a zero memory.max is accepted");
	child=fork();
	if(!child){
		if(write_file(GROUP "/cgroup.procs","0"))_exit(2);
		void*blocked=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(blocked!=MAP_FAILED)*(volatile unsigned char*)blocked=1;
		_exit(blocked==MAP_FAILED?0:1);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGKILL,
		"a hard-limit fault enters the memory OOM kill path");
	check(read_file(GROUP "/memory.events",stat,sizeof(stat))>0&&
		event_value(stat,"max ")>0&&event_value(stat,"oom ")>0&&
		event_value(stat,"oom_kill ")>0,
		"memory.events records max, OOM, and OOM kill events");
	check(write_file(GROUP "/memory.max","max")==0,
		"memory.max can be restored to unlimited");
}

void test_cgroup(void){
	char buf[512];
	struct pollfd p;
	int fds[2],status,events;
	pid_t child,stray;
	char c;
	printf("ktest: cgroup\n");
	// the root group under a bare init, its unit's group under esysmgr
	check(read_file("/proc/self/cgroup",buf,sizeof(buf))>4&&!strncmp(buf,"0::/",4)&&buf[strlen(buf)-1]=='\n',
		"a process starts in one cgroup2 group");
	check(read_file(CG "/cgroup.controllers",buf,sizeof(buf))>0&&
		read_file(CG "/cgroup.type",buf,sizeof(buf))>0,
		"cgroup2 is mounted");
	rmdir(GROUP);
	check(mkdir(GROUP,0755)==0&&read_file(GROUP "/cgroup.procs",buf,sizeof(buf))==0,"a new group is empty");
	test_cpuset();
	test_memory();
	check(read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&strstr(buf,"populated 0"),"and not populated");
	events=open(GROUP "/cgroup.events",O_RDONLY);
	if(pipe(fds))return;
	child=fork();
	if(!child)_exit(join_and_spread(fds[1]));
	check(read(fds[0],&c,1)==1,"a child joins it and spreads");
	// the setsid child's own child may still be on its way into the world
	test_wait_while(read_file(GROUP "/cgroup.procs",buf,sizeof(buf))>0&&count_lines(buf)<3)sleep_ms(10);
	check(count_lines(buf)==3,"all three of its processes are in it, the detached ones too");
	snprintf(buf,sizeof(buf),"/proc/%d/cgroup",(int)child);
	{
		char text[64];
		check(read_file(buf,text,sizeof(text))>0&&!strcmp(text,"0::/ktest\n"),"and /proc says so");
	}
	p=(struct pollfd){.fd=events,.events=POLLPRI};
	check(test_wait_poll(&p,1,-1)==1&&(p.revents&POLLPRI),"a change of populated wakes a poller");
	check(read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&strstr(buf,"populated 1"),"which now says populated");
	(void)read(events,buf,sizeof(buf));
	lseek(events,0,SEEK_SET);
	check(rmdir(GROUP)<0&&errno==EBUSY,"a populated group cannot be removed");
	check(mkdir(GROUP "/sub",0755)==0&&rmdir(GROUP "/sub")==0,"one below is made and removed");
	{
		int r;
		pid_t pid=fork();
		if(!pid)_exit(stranger());
		r=waitpid(pid,&status,0)==pid&&WIFEXITED(status)?WEXITSTATUS(status):-1;
		if(r)printf("  stranger failed at %d\n",r);
		check(!r,"only root makes groups and moves processes");
	}
	check(write_file(GROUP "/cgroup.signal","0")<0&&errno==EINVAL,"cgroup.signal rejects invalid signals");
	check(write_file(GROUP "/cgroup.signal","19")==0&&waitpid(child,&status,WUNTRACED)==child&&
		WIFSTOPPED(status)&&WSTOPSIG(status)==SIGSTOP,"cgroup.signal stops members across process groups");
	check(write_file(GROUP "/cgroup.signal","18")==0,"cgroup.signal continues members");
	check(write_file(GROUP "/cgroup.kill","1")==0,"cgroup.kill");
	p=(struct pollfd){.fd=events,.events=POLLPRI};
	check(test_wait_poll(&p,1,-1)==1&&(p.revents&POLLPRI),"ends everything in it, which the poller hears of");
	check(waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL,"the child among them");
	// the orphans went to init, which reaps them
	test_wait_while(read_file(GROUP "/cgroup.procs",buf,sizeof(buf))!=0)sleep_ms(10);
	check(read_file(GROUP "/cgroup.procs",buf,sizeof(buf))==0&&read_file(GROUP "/cgroup.events",buf,sizeof(buf))>0&&
		strstr(buf,"populated 0"),"and it is empty again");
	close(events);
	stray=fork();
	if(!stray){
		write_file(GROUP "/cgroup.procs","0");
		_exit(0);
	}
	waitpid(stray,&status,0);
	check(rmdir(GROUP)==0&&access(GROUP,F_OK)<0,"an empty group is removed, even with a process that ended in it");
}
