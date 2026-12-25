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
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus.h>
#include<sys/stat.h>
#include<sys/capability.h>
#include<sys/mman.h>
#include<sys/mount.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<sys/wait.h>
#include<ipcbus.h>

extern void ktest_check(bool ok,const char*what);
extern int ktest_failed_count(void);
extern char**environ;
extern void test_cgroup_fd_access(const char*procs,const char*threads,
	const char*parent,const char*rmdir_name,const char*mkdir_name,
	const char*chmod_name,const char*chown_name);
extern void test_cgroup_fd_dot_access(const char*parent,const char*child,
	const char*procs);
extern void test_cgroup_signal_access(const char*procs,const char*threads,
	const char*signal,pid_t target);
#define check ktest_check

#define CG "/sys/fs/cgroup"
#define GROUP CG "/ktest"
#define SYSTEM_GROUP CG "/system/ktest-cgroup-guard"
#define MEMORY_OOM_VICTIM_REAP_MS 30000
#define MEMORY_OOM_VICTIM_PAGES 1024
#define MEMORY_SCOPE_FAULT_PAGES 16
#define MEMORY_OWNER_RACE_PAGES 32U
#define MEMORY_SWAP_GROUP CG "/ktest-swap"
#define MEMORY_OWNER_GROUP CG "/ktest-owner"
#define MOVE_SOURCE_GROUP CG "/ktest-move-source"
#define MOVE_TARGET_GROUP CG "/ktest-move-target"
#define MLOCK_ONFAULT 1
#define MADV_POPULATE_READ 22

#define MPOL_BIND 2
#define MPOL_F_NODE (1U<<0)
#define MPOL_F_ADDR (1U<<1)
#define MPOL_F_MEMS_ALLOWED (1U<<2)
#define SYS_GET_MEMPOLICY SYS_get_mempolicy
#define SYS_SET_MEMPOLICY SYS_set_mempolicy

static void sleep_ms(unsigned ms);
static bool wait_child_for(pid_t pid,int*status,unsigned timeout_ms);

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

static unsigned cgroup_ipcbus_event_count;

static void cgroup_ipcbus_event(int bus,int sub,const ipcbus_message*message,void*data){
	(void)bus;(void)sub;(void)data;
	if(message&&message->type==IPCBUS_MSG_EVENT)cgroup_ipcbus_event_count++;
}

static uint64_t cgroup_now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static pid_t cgroup_event_member(const char*path,int ready){
	pid_t pid=fork();
	if(pid)return pid;
	if(write_file(path,"0"))_exit(1);
	if(write(ready,"r",1)!=1)_exit(2);
	for(;;)pause();
}

static void test_cgroup_move_event(void){
	char source_procs[96],target_procs[96],pid_text[32];
	char ready[3];
	int bus=-1,fds[2]={-1,-1};
	pid_t members[3]={0};
	unsigned before;
	bool setup;
	(void)rmdir(MOVE_SOURCE_GROUP);
	(void)rmdir(MOVE_TARGET_GROUP);
	setup=mkdir(MOVE_SOURCE_GROUP,0755)==0&&mkdir(MOVE_TARGET_GROUP,0755)==0&&
		pipe(fds)==0;
	if(setup){
		bus=ipcbus_create();
		setup=bus>=0&&ipcbus_subscribe(bus,"/kernel/cgroup","Events",
			cgroup_ipcbus_event,NULL)>=0;
	}
	check(setup,"subscribe to cgroup migration events");
	if(!setup)goto done;
	snprintf(source_procs,sizeof(source_procs),"%s/cgroup.procs",MOVE_SOURCE_GROUP);
	snprintf(target_procs,sizeof(target_procs),"%s/cgroup.procs",MOVE_TARGET_GROUP);
	members[0]=cgroup_event_member(source_procs,fds[1]);
	members[1]=cgroup_event_member(source_procs,fds[1]);
	members[2]=cgroup_event_member(target_procs,fds[1]);
	close(fds[1]);
	fds[1]=-1;
	setup=members[0]>0&&members[1]>0&&members[2]>0;
	for(size_t i=0;i<sizeof(ready)&&setup;i++){
		struct pollfd poller={.fd=fds[0],.events=POLLIN};
		setup=poll(&poller,1,1000)==1&&read(fds[0],&ready[i],1)==1;
	}
	check(setup,"keep both cgroups populated around a task migration");
	if(!setup)goto done;
	while(ipcbus_poll(bus,0)>0);
	before=cgroup_ipcbus_event_count;
	snprintf(pid_text,sizeof(pid_text),"%d",(int)members[1]);
	check(write_file(target_procs,pid_text)==0,
		"move a task while both cgroups remain populated");
	{
		uint64_t deadline=cgroup_now_ms()+1000;
		while(cgroup_ipcbus_event_count==before&&cgroup_now_ms()<deadline)
			(void)ipcbus_poll(bus,20);
	}
	check(cgroup_ipcbus_event_count>before,
		"a cgroup migration emits an event without a populated-state change");
done:
	if(fds[0]>=0)close(fds[0]);
	if(fds[1]>=0)close(fds[1]);
	for(size_t i=0;i<sizeof(members)/sizeof(*members);i++)if(members[i]>0){
		kill(members[i],SIGKILL);
		(void)wait_child_for(members[i],NULL,1000);
	}
	if(bus>=0)ipcbus_destroy(bus);
	(void)write_file(MOVE_SOURCE_GROUP "/cgroup.kill","1");
	(void)write_file(MOVE_TARGET_GROUP "/cgroup.kill","1");
	(void)rmdir(MOVE_SOURCE_GROUP);
	(void)rmdir(MOVE_TARGET_GROUP);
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

static bool wait_child_for(pid_t pid,int*status,unsigned timeout_ms){
	for(unsigned waited=0;waited<timeout_ms;waited+=10){
		pid_t got=waitpid(pid,status,WNOHANG);
		if(got==pid)return true;
		if(got<0){
			if(errno==EINTR)continue;
			if(errno==ECHILD){
				int probe=kill(pid,0),probe_errno=errno;
				return probe<0&&probe_errno==ESRCH;
			}
			return false;
		}
		sleep_ms(10);
	}
	return false;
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

static int root_without_caps(void){
	struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
	struct __user_cap_data_struct caps[2]={{0}};
	int procs,threads;
	if(capset(&header,caps)<0)return 1;
	procs=open(GROUP "/cgroup.procs",O_WRONLY);
	threads=open(GROUP "/cgroup.threads",O_WRONLY);
	if(procs<0||threads<0)return 1;
	if(write(procs,"0",1)>=0||errno!=EPERM)return 2;
	if(write(threads,"0",1)>=0||errno!=EPERM)return 3;
	close(procs);
	close(threads);
	return 0;
}

static int root_cannot_spoof_system(void){
	struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
	struct __user_cap_data_struct caps[2]={{0}};
	if(capset(&header,caps)<0)return 1;
	if(mkdir(SYSTEM_GROUP "/wm",0755)>=0||errno!=EPERM)return 2;
	if(chmod(SYSTEM_GROUP "/cgroup.procs",0666)>=0||errno!=EPERM)return 3;
	if(rmdir(SYSTEM_GROUP)>=0||errno!=EPERM)return 4;
	return 0;
}

static volatile int migration_events;
static volatile int64_t migration_generation;

static void migration_event(int bus,int sub,const ipcbus_message*msg,void*data){
	int64_t generation=0;
	(void)bus;(void)sub;(void)data;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"generation"),&generation))
		return;
	migration_generation=generation;
	migration_events++;
}

static pid_t spawn_cgroup_member(const char*group){
	char path[128],pid[32];
	pid_t child=fork();
	if(child<0)return -1;
	if(!child)for(;;)pause();
	snprintf(path,sizeof(path),"%s/cgroup.procs",group);
	snprintf(pid,sizeof(pid),"%d",(int)child);
	if(write_file(path,pid)<0){
		kill(child,SIGKILL);
		waitpid(child,NULL,0);
		return -1;
	}
	return child;
}

static void test_migration_events(void){
	static const char*a=CG "/ktest-move-a",*b=CG "/ktest-move-b";
	char events[128],path[128],pid[32];
	pid_t keep_a=-1,keep_b=-1,victim=-1;
	int bus=-1,sub=-1,seen=0;
	int64_t base_generation;
	bool populated_a=false,populated_b=false;
	bool created=false,members=false,wrote=false;
	rmdir(a);rmdir(b);
	created=mkdir(a,0755)==0&&mkdir(b,0755)==0;
	check(created,"create both cgroup migration fixture groups");
	if(!created)goto out;
	keep_a=spawn_cgroup_member(a);
	keep_b=spawn_cgroup_member(b);
	victim=spawn_cgroup_member(a);
	members=keep_a>0&&keep_b>0&&victim>0;
	check(members,"spawn members in both migration fixture groups");
	if(!members)goto out;
	for(int i=0;i<200&&(!populated_a||!populated_b);i++){
		snprintf(path,sizeof(path),"%s/cgroup.events",a);
		populated_a=read_file(path,events,sizeof(events))>0&&
			strstr(events,"populated 1");
		snprintf(path,sizeof(path),"%s/cgroup.events",b);
		populated_b=read_file(path,events,sizeof(events))>0&&
			strstr(events,"populated 1");
		if(!populated_a||!populated_b)sleep_ms(10);
	}
	check(populated_a&&populated_b,"both migration fixture groups are populated");
	if(!populated_a||!populated_b)goto out;
	bus=ipcbus_create();
	check(bus>=0,"create a bus for cgroup migration events");
	if(bus<0)goto out;
	if(bus>=0)sub=ipcbus_subscribe(bus,"/kernel/cgroup","Events",
		migration_event,NULL);
	check(sub>=0,"subscribe to cgroup migration events");
	if(sub<0)goto out;
	for(int i=0;i<200;i++){
		int polled=ipcbus_poll(bus,0);
		if(polled<=0)break;
	}
	seen=migration_events;
	base_generation=migration_generation;
	snprintf(path,sizeof(path),"%s/cgroup.procs",b);
	snprintf(pid,sizeof(pid),"%d",(int)victim);
	wrote=write_file(path,pid)==0;
	check(wrote,"move a task between populated cgroups");
	if(wrote){
		for(int i=0;i<200&&migration_events==seen;i++)
			if(ipcbus_poll(bus,10)<0&&errno!=EINTR)break;
		check(migration_events>seen&&migration_generation>base_generation,
			"moving a task between populated cgroups emits an event");
	}
out:
	if(sub>=0)ipcbus_close(sub);
	if(bus>=0)ipcbus_destroy(bus);
	if(victim>0){kill(victim,SIGKILL);waitpid(victim,NULL,0);}
	if(keep_a>0){kill(keep_a,SIGKILL);waitpid(keep_a,NULL,0);}
	if(keep_b>0){kill(keep_b,SIGKILL);waitpid(keep_b,NULL,0);}
	for(int i=0;i<100;i++){
		rmdir(a);rmdir(b);
		if(access(a,F_OK)<0&&access(b,F_OK)<0)break;
		sleep_ms(10);
	}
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
	const size_t file_size=16U*4096U;
	char text[128];
	int fd;
	void*anon,*file;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	anon=mmap(NULL,2*4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anon==MAP_FAILED)return 2;
	((volatile unsigned char*)anon)[0]=0x11;
	((volatile unsigned char*)anon)[4096]=0x22;
	fd=memfd_create("ktest-memory",0);
	if(fd<0||ftruncate(fd,(off_t)file_size))return 3;
	file=mmap(NULL,file_size,PROT_READ,MAP_SHARED,fd,0);
	if(file==MAP_FAILED)return 4;
	for(size_t offset=0;offset<file_size;offset+=4096)
		(void)((volatile unsigned char*)file)[offset];
	if(read_file(GROUP "/memory.current",text,sizeof(text))<=0)return 5;
	if(write(ready,text,strlen(text))!=(ssize_t)strlen(text))return 6;
	if(read(go,text,1)!=1)return 7;
	munmap(file,file_size);
	munmap(anon,2*4096);
	close(fd);
	return 0;
}

static int memory_file_member_at(const char*group,const char*path){
	int fd;
	static const unsigned char page[64]={
		[0]=0xa7,[1]=0x3c,[2]=0x5d,[63]=0xe1
	};
	if(write_file(group,"0"))return 1;
	fd=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	if(fd<0)return 2;
	if(write(fd,page,sizeof(page))!=(ssize_t)sizeof(page)){
		close(fd);
		return 3;
	}
	close(fd);
	return 0;
}

static int memory_file_member(void){
	return memory_file_member_at(GROUP "/cgroup.procs",
		"/tmp/ktest-memory-residual");
}

static int memory_existing_page_member(int ready,int go){
	unsigned char*map,*keep,*again;
	char token;
	int fd;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	fd=memfd_create("ktest-memory-existing",0);
	if(fd<0||ftruncate(fd,PAGE_SIZE))return 2;
	map=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(map==MAP_FAILED)return 3;
	map[0]=0x4d;
	keep=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(keep==MAP_FAILED){munmap(map,PAGE_SIZE);close(fd);return 4;}
	keep[0]=0x5e;
	if(write(ready,"r",1)!=1||read(go,&token,1)!=1)return 5;
	again=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(again==MAP_FAILED){munmap(keep,PAGE_SIZE);munmap(map,PAGE_SIZE);close(fd);return 6;}
	again[0]=0x6e;
	if(syscall(SYS_madvise,(uintn_t)map,PAGE_SIZE,
		MADV_POPULATE_READ,0,0,0))return 7;
	munmap(again,PAGE_SIZE);
	munmap(keep,PAGE_SIZE);
	munmap(map,PAGE_SIZE);
	close(fd);
	return 0;
}

static void test_memory_existing_page_at_limit(void){
	int ready[2],go[2],status=0;
	char current[64];
	pid_t child;
	check(pipe(ready)==0&&pipe(go)==0,
		"prepare a resident-page limit check");
	child=fork();
	if(!child)_exit(memory_existing_page_member(ready[1],go[0]));
	close(ready[1]);
	close(go[0]);
	check(child>0&&read(ready[0],current,1)==1&&
		read_file(GROUP "/memory.current",current,sizeof(current))>0&&
		write_file(GROUP "/memory.max",current)==0,
		"install a hard limit at the resident page charge");
	check(write(go[1],"x",1)==1&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"resident shared pages remain writable and populate without a new charge");
	check(write_file(GROUP "/memory.max","max")==0,
		"restore the limit after the resident-page check");
	close(ready[0]);
	close(go[1]);
}

static void test_memory_owner_release(void){
	static const char dir[]="/tmp/ktest-memory-owner";
	static const char path[]="/tmp/ktest-memory-owner/data";
	char current[64];
	int status=0;
	pid_t child;
	(void)umount2(dir,MNT_DETACH);
	(void)rmdir(dir);
	(void)rmdir(MEMORY_OWNER_GROUP);
	check(mkdir(MEMORY_OWNER_GROUP,0755)==0&&
		mkdir(dir,0755)==0&&mount("tmpfs",dir,"tmpfs",0,NULL)==0,
		"prepare an unlinked tmpfs owner lifetime check");
	// once outside the group, or it is charged for the pages of ktest this is the first to touch
	child=fork();
	if(!child)_exit(memory_file_member_at("/dev/null",path));
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"write the page once outside the group");
	child=fork();
	if(!child)_exit(memory_file_member_at(
		MEMORY_OWNER_GROUP "/cgroup.procs",path));
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"charge a page before its last tmpfs close");
	check(umount2(dir,MNT_DETACH)==0&&rmdir(dir)==0,
		"unmount tmpfs after its last charged handle closes");
	bool released=read_file(MEMORY_OWNER_GROUP "/memory.current",current,sizeof(current))>0&&
		strtoull(current,NULL,10)==0;
	if(!released&&read_file(MEMORY_OWNER_GROUP "/memory.stat",current,sizeof(current))>0)
		printf("ktest: still charged: %s",current);
	check(released,"last tmpfs close releases its page charge without reclaim");
	check(rmdir(MEMORY_OWNER_GROUP)==0,
		"remove the empty owner lifetime cgroup");
	(void)unlink(path);
}

static bool memory_owner_reclaim_close_race(int fd){
	static const char script[]=
		"for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 "
		"17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32; "
		"do echo 131072 >&3 || :; "
		"done";
	int status=0;
	int reclaim_fd=open(MEMORY_OWNER_GROUP "/memory.reclaim",O_WRONLY);
	if(reclaim_fd<0){
		close(fd);
		return false;
	}
	pid_t worker=fork();
	if(!worker){
		char*const args[]={"/bin/sh","-c",(char*)script,NULL};
		if(dup2(reclaim_fd,3)<0)_exit(126);
		execve(args[0],args,environ);
		_exit(127);
	}
	if(worker<0){
		close(reclaim_fd);
		close(fd);
		return false;
	}
	bool closed=close(fd)==0;
	bool worker_ok=waitpid(worker,&status,0)==worker&&WIFEXITED(status);
	close(reclaim_fd);
	return closed&&worker_ok;
}

static bool memory_owner_tmpfs_race_round(const char*dir,const char*path){
	int status=0,fd=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	char current[64];
	pid_t child;
	if(fd<0)return false;
	child=fork();
	if(!child){
		static const char script[]=
			"dd if=/dev/zero of=/tmp/ktest-memory-owner-race/data "
			"bs=4096 count=32 >/dev/null 2>&1";
			char*const args[]={"/bin/sh","-c",(char*)script,NULL};
		if(write_file(MEMORY_OWNER_GROUP "/cgroup.procs","0"))_exit(1);
		execve(args[0],args,environ);
		_exit(127);
	}
	if(child<0){
		close(fd);
		return false;
	}
	bool child_ok=waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status);
	bool unmounted=umount2(dir,MNT_DETACH)==0;
	bool closed=memory_owner_reclaim_close_race(fd);
	bool released=read_file(MEMORY_OWNER_GROUP "/memory.current",
		current,sizeof(current))>0&&strtoull(current,NULL,10)==0;
	bool mounted=unmounted&&rmdir(dir)==0&&mkdir(dir,0755)==0&&
		mount("tmpfs",dir,"tmpfs",0,NULL)==0;
	return child_ok&&unmounted&&closed&&released&&mounted;
}

static bool memory_owner_tmpfs_truncate_round(const char*dir,const char*path){
	static const char script[]=
		"dd if=/dev/zero of=/tmp/ktest-memory-owner-race/data "
		"bs=4096 count=32 >/dev/null 2>&1; "
		"echo r >&3; "
		"for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; "
			"do : > /tmp/ktest-memory-owner-race/data; done";
	int ready[2],status=0,fd=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	char current[64];
	pid_t child;
	if(fd<0||pipe(ready)){
		if(fd>=0)close(fd);
		return false;
	}
	child=fork();
	if(!child){
		char*const args[]={"/bin/sh","-c",(char*)script,NULL};
		close(ready[0]);
		if(write_file(MEMORY_OWNER_GROUP "/cgroup.procs","0")||
			dup2(ready[1],3)<0)_exit(1);
		close(ready[1]);
		execve(args[0],args,environ);
		_exit(127);
	}
	close(ready[1]);
	if(child<0){
		close(ready[0]);
		close(fd);
		return false;
	}
	bool started=read(ready[0],current,1)==1;
	close(ready[0]);
	bool reclaimed=started&&memory_owner_reclaim_close_race(fd);
	if(!started)close(fd);
	bool child_ok=waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status);
	if(child_ok){
		int reclaim_fd=open(MEMORY_OWNER_GROUP "/memory.reclaim",O_WRONLY);
		if(reclaim_fd>=0){
			(void)write(reclaim_fd,"131072",6);
			close(reclaim_fd);
		}
	}
	bool unmounted=umount2(dir,MNT_DETACH)==0;
	bool released=read_file(MEMORY_OWNER_GROUP "/memory.current",
		current,sizeof(current))>0&&strtoull(current,NULL,10)==0;
	bool mounted=unmounted&&rmdir(dir)==0&&mkdir(dir,0755)==0&&
		mount("tmpfs",dir,"tmpfs",0,NULL)==0;
	return started&&reclaimed&&child_ok&&unmounted&&released&&mounted;
}

static bool memory_owner_shmem_race_round(void){
	int fd=memfd_create("ktest-memory-owner-race",0),status=0;
	char current[64];
	pid_t child;
	if(fd<0||ftruncate(fd,MEMORY_OWNER_RACE_PAGES*PAGE_SIZE)){
		if(fd>=0)close(fd);
		return false;
	}
	child=fork();
	if(!child){
		int result=0;
		void*map=mmap(NULL,MEMORY_OWNER_RACE_PAGES*PAGE_SIZE,
			PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
		if(map==MAP_FAILED||write_file(MEMORY_OWNER_GROUP "/cgroup.procs","0"))
			result=1;
		if(!result){
			for(unsigned i=0;i<MEMORY_OWNER_RACE_PAGES;i++)
				((volatile unsigned char*)map)[i*PAGE_SIZE]=0x8d+i;
			if(munmap(map,MEMORY_OWNER_RACE_PAGES*PAGE_SIZE))result=1;
			if(write_file(CG "/cgroup.procs","0"))result=1;
		}
		close(fd);
		_exit(result);
	}
	if(child<0){
		close(fd);
		return false;
	}
	bool child_ok=waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status);
	bool closed=memory_owner_reclaim_close_race(fd);
	bool released=read_file(MEMORY_OWNER_GROUP "/memory.current",
		current,sizeof(current))>0&&strtoull(current,NULL,10)==0;
	return child_ok&&closed&&released;
}

static void test_memory_owner_race(void){
	static const char dir[]="/tmp/ktest-memory-owner-race";
	static const char path[]="/tmp/ktest-memory-owner-race/data";
	static const unsigned rounds=32;
	bool tmpfs_ok=true,shmem_ok=true,truncate_ok=false;
	(void)umount2(dir,MNT_DETACH);
	(void)rmdir(dir);
	(void)rmdir(MEMORY_OWNER_GROUP);
	check(mkdir(MEMORY_OWNER_GROUP,0755)==0&&mkdir(dir,0755)==0&&
		mount("tmpfs",dir,"tmpfs",0,NULL)==0,
		"prepare concurrent tmpfs reclaim and last close");
	for(unsigned attempt=0;attempt<3&&!truncate_ok;attempt++)
		truncate_ok=memory_owner_tmpfs_truncate_round(dir,path);
	check(truncate_ok,
		"truncate and reclaim release every tmpfs page safely");
	for(unsigned round=0;round<rounds;round++)
		tmpfs_ok=memory_owner_tmpfs_race_round(dir,path)&&tmpfs_ok;
	check(tmpfs_ok,"concurrent tmpfs reclaim and last close releases every page safely");
	for(unsigned round=0;round<rounds;round++)
		shmem_ok=memory_owner_shmem_race_round()&&shmem_ok;
	check(shmem_ok,"concurrent shmem reclaim and last close releases every page safely");
	(void)umount2(dir,MNT_DETACH);
	(void)rmdir(dir);
	check(rmdir(MEMORY_OWNER_GROUP)==0,
		"remove the empty concurrent owner cgroup");
	(void)unlink(path);
}

static int memory_tmpfs_member(int fd,int ready){
	static const unsigned char page[64]={
		[0]=0xb2,[1]=0x48,[2]=0x91,[63]=0x7e
	};
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	if(write(fd,page,sizeof(page))!=(ssize_t)sizeof(page))return 2;
	return write(ready,"r",1)==1?0:3;
}

static void test_memory_cached_restore_error(void){
	static const char dir[]="/tmp/ktest-memory-tmpfs";
	static const char path[]="/tmp/ktest-memory-tmpfs/data";
	int fd,ready[2],status=0;
	char data[64];
	pid_t child;
	(void)umount2(dir,MNT_DETACH);
	(void)rmdir(dir);
	check(mkdir(dir,0755)==0&&mount("tmpfs",dir,"tmpfs",0,NULL)==0,
		"mount a tmpfs for cached restore checks");
	fd=open(path,O_CREAT|O_RDWR,0600);
	check(fd>=0&&pipe(ready)==0,"open a tmpfs file for cached restore");
	child=fork();
	if(!child)_exit(memory_tmpfs_member(fd,ready[1]));
	close(ready[1]);
	check(child>0&&read(ready[0],data,1)==1&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"charge a tmpfs page in the memory cgroup");
	check(umount2(dir,MNT_DETACH)==0,
		"unmount tmpfs before reclaiming its charged page");
	check(write_file(GROUP "/memory.reclaim","4096")==0,
		"reclaim the unmounted tmpfs page into the file cache");
	check(write_file(GROUP "/memory.max","0")==0,
		"deny the cache origin cgroup before restore");
	lseek(fd,0,SEEK_SET);
	check(read(fd,data,sizeof(data))<0&&errno==ENOMEM,
		"cached tmpfs restore reports a charge failure instead of zero data");
	check(write_file(GROUP "/memory.max","max")==0,
		"restore the cache origin limit after the denied read");
	close(fd);
	check(rmdir(dir)==0,
		"remove the tmpfs mountpoint after its cached page is retired");
	close(ready[0]);
}

/* Leaves fd with one page that a member of the group wrote, and that reclaim has put away. */
static bool memory_put_away(int fd){
	static unsigned char data[PAGE_SIZE];
	int status=0;
	pid_t child;
	memset(data,0x5a,sizeof(data));
	if(fd<0||!(child=fork()))
		_exit(fd<0||write_file(GROUP "/cgroup.procs","0")||pwrite(fd,data,sizeof(data),0)!=(ssize_t)sizeof(data));
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status)&&
		write_file(GROUP "/memory.reclaim","4096")==0;
}

static bool memory_mapping_reads(int fd,int flags){
	const unsigned char*map=mmap(NULL,PAGE_SIZE,PROT_READ,flags,fd,0);
	if(map==MAP_FAILED)return false;
	bool same=map[0]==0x5a&&map[PAGE_SIZE-1]==0x5a;
	munmap((void*)map,PAGE_SIZE);
	return same;
}

/* A page reclaim has put away is still the file's, whatever looks at it first. */
static void test_memory_put_away(void){
	static const char dir[]="/tmp/ktest-memory-away";
	static const char path[]="/tmp/ktest-memory-away/data";
	(void)umount2(dir,MNT_DETACH);
	(void)rmdir(dir);
	check(mkdir(dir,0755)==0&&mount("tmpfs",dir,"tmpfs",0,NULL)==0,"mount a tmpfs for pages put away");
	for(unsigned shmem=0;shmem<2;shmem++){
		const char*kind=shmem?"memfd":"tmpfs";
		for(unsigned round=0;round<3;round++){
			char what[96];
			unsigned char last=0xff;
			int fd=shmem?memfd_create("ktest-memory-away",0):open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
			bool away=fd>=0&&memory_put_away(fd),good=false;
			if(round==0)good=away&&memory_mapping_reads(fd,MAP_PRIVATE);
			else if(round==1)good=away&&memory_mapping_reads(fd,MAP_SHARED);
			else good=away&&!ftruncate(fd,100)&&!ftruncate(fd,PAGE_SIZE)&&
				pread(fd,&last,1,PAGE_SIZE-1)==1&&!last&&pread(fd,&last,1,99)==1&&last==0x5a;
			snprintf(what,sizeof(what),"a %s page put away %s",kind,
				round==0?"is in a private mapping":round==1?"is in a shared mapping":"reads as zeroes past a truncation");
			check(good,what);
			if(fd>=0)close(fd);
			(void)unlink(path);
		}
	}
	check(umount2(dir,0)==0&&rmdir(dir)==0,"remove the tmpfs for pages put away");
}

static bool memory_file_contents(void){
	unsigned char page[64]={0};
	int fd=open("/tmp/ktest-memory-residual",O_RDONLY);
	ssize_t n;
	if(fd<0)return false;
	n=read(fd,page,sizeof(page));
	close(fd);
	return n==(ssize_t)sizeof(page)&&page[0]==0xa7&&page[1]==0x3c&&
		page[2]==0x5d&&page[63]==0xe1;
}

static int memory_shmem_member(int ready,int go){
	unsigned char value=0x6b,*map;
	int fd;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	fd=memfd_create("ktest-memory-cache",0);
	if(fd<0||ftruncate(fd,PAGE_SIZE))return 2;
	map=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(map==MAP_FAILED)return 3;
	map[0]=value;
	map[PAGE_SIZE-1]=0xd4;
	munmap(map,PAGE_SIZE);
	if(write(ready,"r",1)!=1)return 4;
	if(read(go,&value,1)!=1)return 5;
	map=mmap(NULL,PAGE_SIZE,PROT_READ,MAP_SHARED,fd,0);
	if(map==MAP_FAILED)return 6;
	if(map[0]!=0x6b||map[PAGE_SIZE-1]!=0xd4){
		munmap(map,PAGE_SIZE);
		close(fd);
		return 7;
	}
	munmap(map,PAGE_SIZE);
	if(write(ready,"s",1)!=1||read(go,&value,1)!=1){
		close(fd);
		return 8;
	}
	map=mmap(NULL,PAGE_SIZE,PROT_READ,MAP_SHARED,fd,0);
	if(map==MAP_FAILED){
		close(fd);
		return 9;
	}
	if(map[0]!=0x6b||map[PAGE_SIZE-1]!=0xd4){
		munmap(map,PAGE_SIZE);
		close(fd);
		return 10;
	}
	munmap(map,PAGE_SIZE);
	close(fd);
	return 0;
}

static int memory_oom_victim(int ready,int done){
	void*map;
	(void)done;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	map=mmap(NULL,MEMORY_OOM_VICTIM_PAGES*PAGE_SIZE,
		PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 2;
	for(unsigned i=0;i<MEMORY_OOM_VICTIM_PAGES;i++)
		((volatile unsigned char*)map)[i*PAGE_SIZE]=0x91+i;
	if(syscall(228,(uintn_t)map,MEMORY_OOM_VICTIM_PAGES*PAGE_SIZE,0,0,0,0))return 3;
	if(write(ready,"v",1)!=1)return 4;
	for(int fd=3;fd<256;fd++)if(fd!=ready)close(fd);
	for(;;)sched_yield();
}

static int memory_scope_victim(const char*group,int ready){
	void*map;
	char procs[128];
	snprintf(procs,sizeof(procs),"%s/cgroup.procs",group);
	if(write_file(procs,"0"))return 1;
	map=mmap(NULL,MEMORY_OOM_VICTIM_PAGES*PAGE_SIZE,
		PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 2;
	for(unsigned i=0;i<MEMORY_OOM_VICTIM_PAGES;i++)
		((volatile unsigned char*)map)[i*PAGE_SIZE]=0x61+i;
	if(syscall(228,(uintn_t)map,MEMORY_OOM_VICTIM_PAGES*PAGE_SIZE,0,0,0,0))return 3;
	if(write(ready,"v",1)!=1)return 4;
	for(;;)sched_yield();
}

static int memory_scope_fault(const char*group,int ready,int go,int done){
	void*map;
	char procs[128];
	snprintf(procs,sizeof(procs),"%s/cgroup.procs",group);
	if(write_file(procs,"0"))return 1;
	if(write(ready,"f",1)!=1)return 2;
	if(read(go,&map,1)!=1)return 3;
	map=mmap(NULL,MEMORY_SCOPE_FAULT_PAGES*PAGE_SIZE,
		PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 4;
	if(syscall(SYS_mlock2,(uintn_t)map,
		MEMORY_SCOPE_FAULT_PAGES*PAGE_SIZE,MLOCK_ONFAULT,0,0,0))return 5;
	for(unsigned i=0;i<MEMORY_SCOPE_FAULT_PAGES;i++)
		((volatile unsigned char*)map)[i*PAGE_SIZE]=0x53+i;
	if(write(done,"f",1)!=1)return 6;
	return 0;
}

static int memory_parent_scope_body(void){
	static const char parent[]="/sys/fs/cgroup/ktest-scope";
	static const char child_a[]="/sys/fs/cgroup/ktest-scope/a";
	static const char child_b[]="/sys/fs/cgroup/ktest-scope/b";
	static const char control[]="/sys/fs/cgroup/ktest-scope/cgroup.subtree_control";
	static const char parent_current[]="/sys/fs/cgroup/ktest-scope/memory.current";
	static const char parent_max[]="/sys/fs/cgroup/ktest-scope/memory.max";
	int vr[2],fr[2],go[2],done[2],status=0,status_f=0;
	int before=ktest_failed_count();
	char limit[64];
	pid_t victim,fault;
	(void)rmdir(child_a);
	(void)rmdir(child_b);
	(void)rmdir(parent);
	check(write_file(CG "/cgroup.subtree_control","+memory")==0&&
		mkdir(parent,0755)==0&&write_file(control,"+memory")==0&&
		mkdir(child_a,0755)==0&&mkdir(child_b,0755)==0,
		"prepare a parent-scoped memory OOM hierarchy");
	check(pipe(vr)==0&&pipe(fr)==0&&pipe(go)==0&&pipe(done)==0,
		"prepare parent-scoped OOM synchronization");
	victim=fork();
	if(!victim)_exit(memory_scope_victim(child_b,vr[1]));
	close(vr[1]);
	check(victim>0&&read(vr[0],limit,1)==1,
		"parent-scoped OOM victim is resident before the child fault");
	fault=fork();
	if(!fault)_exit(memory_scope_fault(child_a,fr[1],go[0],done[1]));
	close(fr[1]);
	close(go[0]);
	close(done[1]);
	check(fault>0&&read(fr[0],limit,1)==1,
		"child fault waits in its sibling before the parent limit");
	check(read_file(parent_current,limit,sizeof(limit))>0&&
		write_file(parent_max,limit)==0,
		"parent limit includes a resident sibling before the child fault");
	check(write(go[1],"f",1)==1,
		"release a child fault below the limited parent");
	bool fault_done=wait_child_for(fault,&status_f,10000);
	bool victim_done=wait_child_for(victim,&status,MEMORY_OOM_VICTIM_REAP_MS);
	check(fault_done&&WIFEXITED(status_f)&&!WEXITSTATUS(status_f),
		"parent-scoped OOM retries a child fault after selecting its sibling");
	bool victim_gone=!victim_done&&kill(victim,0)<0&&errno==ESRCH;
	check((victim_done&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL)||
		victim_gone,
		"parent-scoped OOM kills only a victim in the limited subtree");
	if(!fault_done){(void)kill(fault,SIGKILL);(void)waitpid(fault,&status_f,0);}
	if(victim_done||kill(victim,0)==0){
		(void)kill(victim,SIGKILL);
		(void)waitpid(victim,&status,0);
	}
	close(vr[0]);
	close(fr[0]);
	close(go[1]);
	close(done[0]);
	(void)write_file(parent_max,"max");
	(void)rmdir(child_a);
	(void)rmdir(child_b);
	(void)rmdir(parent);
	return ktest_failed_count()!=before;
}

static void test_memory_parent_scope(void){
	int status=0;
	pid_t child=fork();
	bool done;
	if(!child){
		_exit(memory_parent_scope_body()?1:0);
	}
	done=child>0&&wait_child_for(child,&status,240000);
	check(done&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"parent-scoped OOM test worker exits without a hang");
	if(!done){
		(void)kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
	}
}

static void test_memory_swap_kind(void){
	int fd=-1,ready[2],go[2],restored[2],release[2],status=0;
	char stat_before[256],stat_after[256],value=0x27;
	uint64_t anon_before,file_before,anon_after,file_after;
	void*map;
	pid_t child;
	(void)rmdir(MEMORY_SWAP_GROUP);
	check(mkdir(MEMORY_SWAP_GROUP,0755)==0&&pipe(ready)==0&&pipe(go)==0&&
		pipe(restored)==0&&pipe(release)==0&&
		(fd=memfd_create("ktest-memory-private",0))>=0&&
		ftruncate(fd,PAGE_SIZE)==0&&write(fd,&value,1)==1,
		"prepare a private file COW swap charge");
	map=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE,fd,0);
	check(map!=MAP_FAILED&&*(volatile unsigned char*)map==value,
		"populate a private file mapping before COW");
	child=fork();
	if(!child){
		if(write_file(MEMORY_SWAP_GROUP "/cgroup.procs","0"))_exit(2);
		*(volatile unsigned char*)map=0x72;
		if(write(ready[1],"c",1)!=1)_exit(3);
		if(read(go[0],&value,1)!=1)_exit(4);
		if(*(volatile unsigned char*)map!=0x72)_exit(5);
		if(write(restored[1],"r",1)!=1)_exit(6);
		if(read(release[0],&value,1)!=1)_exit(7);
		_exit(0);
	}
	close(ready[1]);
	close(go[0]);
	close(restored[1]);
	close(release[0]);
	check(child>0&&read(ready[0],&value,1)==1&&
		read_file(MEMORY_SWAP_GROUP "/memory.stat",stat_before,sizeof(stat_before))>0,
		"create an anonymous COW page from the private file mapping");
	anon_before=event_value(stat_before,"anon ");
	file_before=event_value(stat_before,"file ");
	munmap(map,PAGE_SIZE);
	map=NULL;
	check(write_file(MEMORY_SWAP_GROUP "/memory.reclaim","4096")==0&&
		write(go[1],"s",1)==1&&read(restored[0],&value,1)==1,
		"swap a private COW page and restore its data");
	check(read_file(MEMORY_SWAP_GROUP "/memory.stat",stat_after,sizeof(stat_after))>0,
		"read memory statistics after private COW swap-in");
	anon_after=event_value(stat_after,"anon ");
	file_after=event_value(stat_after,"file ");
	check(anon_after>=anon_before&&file_after<=file_before+PAGE_SIZE,
		"swap-in preserves the anonymous charge kind");
	check(write(release[1],"r",1)==1&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"private COW child exits after its restored read");
	close(ready[0]);
	close(go[1]);
	close(restored[0]);
	close(release[1]);
	if(map)munmap(map,PAGE_SIZE);
	close(fd);
	(void)rmdir(MEMORY_SWAP_GROUP);
}

static int memory_oom_contender(int ready,int go,int done){
	void*map;
	if(write(ready,"c",1)!=1)return 1;
	if(read(go,&map,1)!=1)return 2;
	map=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 3;
	*(volatile unsigned char*)map=0x37;
	if(write(done,"c",1)!=1)return 4;
	return 0;
}

static int memory_limit_member(int ready,unsigned pages){
	static unsigned char page[PAGE_SIZE];
	void*anon;
	int fd;
	if(write_file(GROUP "/cgroup.procs","0"))return 1;
	fd=open("/tmp/ktest-memory-limit-race",O_CREAT|O_RDWR|O_TRUNC,0600);
	if(fd<0)return 2;
	for(unsigned i=0;i<pages;i++)
		if(write(fd,page,sizeof(page))!=(ssize_t)sizeof(page)){
			close(fd);
			return 3;
		}
	close(fd);
	anon=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(anon==MAP_FAILED)return 4;
	*(volatile unsigned char*)anon=0x4a;
	if(write(ready,"r",1)!=1)return 5;
	sleep_ms(2000);
	munmap(anon,PAGE_SIZE);
	return 0;
}

static void test_memory_large_reclaim(void){
	int ready[2],status=0;
	char text[8];
	pid_t child;
	check(pipe(ready)==0,"prepare a reclaim scan over 256 file pages");
	child=fork();
	if(!child)_exit(memory_limit_member(ready[1],320));
	close(ready[1]);
	check(child>0&&read(ready[0],text,1)==1&&
		write_file(GROUP "/memory.reclaim","1310720")==0,
		"reclaim more than 256 file pages in one request");
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"large reclaim worker exits cleanly");
	(void)unlink("/tmp/ktest-memory-limit-race");
	close(ready[0]);
}

static int memory_limit_lower(void){
	return write_file(GROUP "/memory.max","0");
}

static int memory_limit_raise(void){
	char text[64];
	for(unsigned i=0;i<2000;i++){
		if(read_file(GROUP "/memory.max",text,sizeof(text))>0&&
			!strncmp(text,"0",1))break;
		sleep_ms(1);
	}
	return write_file(GROUP "/memory.max","max");
}

static void test_memory_limit_race(void){
	int ready[2],status=0;
	char text[128];
	pid_t child;
	pid_t lower,raise;
	uint64_t before,after;
	check(pipe(ready)==0,"prepare a concurrent memory.max update");
	child=fork();
	if(!child)_exit(memory_limit_member(ready[1],64));
	close(ready[1]);
	check(child>0&&read(ready[0],text,1)==1,
		"a file and anonymous charge is ready for a limit race");
	check(read_file(GROUP "/memory.events",text,sizeof(text))>0,
		"read memory events before a concurrent limit update");
	before=event_value(text,"oom ");
	raise=fork();
	if(!raise)_exit(memory_limit_raise());
	lower=fork();
	if(!lower)_exit(memory_limit_lower());
	bool lower_done=wait_child_for(lower,&status,5000);
	bool raise_done=wait_child_for(raise,&status,5000);
	check(lower_done&&raise_done,
		"raise memory.max while a lower-limit reclaim is active");
	if(!lower_done){(void)kill(lower,SIGKILL);(void)waitpid(lower,&status,0);}
	if(!raise_done){(void)kill(raise,SIGKILL);(void)waitpid(raise,&status,0);}
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status)&&
		read_file(GROUP "/memory.events",text,sizeof(text))>0&&
		(after=event_value(text,"oom "))==before,
		"a concurrent memory.max increase avoids stale-limit OOM");
	(void)unlink("/tmp/ktest-memory-limit-race");
	close(ready[0]);
}

static void test_memory_nested_offline(void){
	static const char parent[]="/sys/fs/cgroup/ktest-parent";
	static const char child_group[]="/sys/fs/cgroup/ktest-parent/child";
	static const char path[]="/tmp/ktest-memory-nested";
	int status=0,parent_fd;
	pid_t child,remove_child,remove_parent;
	char text[64],parent_control[128],child_procs[128],parent_current[128];
	snprintf(parent_control,sizeof(parent_control),"%s/cgroup.subtree_control",parent);
	snprintf(child_procs,sizeof(child_procs),"%s/cgroup.procs",child_group);
	snprintf(parent_current,sizeof(parent_current),"%s/memory.current",parent);
	check(write_file(GROUP "/cgroup.subtree_control","+memory")==0&&
		mkdir(parent,0755)==0&&
		write_file(parent_control,"+memory")==0&&
		mkdir(child_group,0755)==0,
		"prepare nested memory cgroups for removal");
	child=fork();
	if(!child)_exit(memory_file_member_at(child_procs,path));
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"leave a residual charge in a nested cgroup");
	parent_fd=open(parent_current,O_RDONLY);
	remove_child=fork();
	if(!remove_child)_exit(rmdir(child_group)==0?0:1);
	remove_parent=fork();
	if(!remove_parent){
		for(unsigned i=0;i<1000;i++){
			if(rmdir(parent)==0)_exit(0);
			if(errno!=EBUSY)_exit(2);
			sleep_ms(1);
		}
		_exit(3);
	}
	check(remove_child>0&&remove_parent>0&&
		waitpid(remove_child,&status,0)==remove_child&&WIFEXITED(status)&&
		!WEXITSTATUS(status)&&waitpid(remove_parent,&status,0)==remove_parent&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"nested cgroup removal reparents residual charges to a live target");
	if(parent_fd>=0){
		lseek(parent_fd,0,SEEK_SET);
		check(read(parent_fd,text,sizeof(text))>0&&strtoull(text,NULL,10)==0,
			"an offline parent has no residual memory charge");
		close(parent_fd);
	}
	(void)unlink(path);
}

static void test_memory_oom_contenders(void){
	int victim_ready[2],victim_done[2],ready[2],contender_go[2];
	int a_done[2],b_done[2],status=0,status_a=0,status_b=0;
	pid_t victim,a,b;
	char c,limit[64],installed[64];
	check(pipe(victim_ready)==0&&pipe(victim_done)==0&&pipe(ready)==0&&
		pipe(contender_go)==0&&pipe(a_done)==0&&pipe(b_done)==0,
		"prepare concurrent memory OOM contenders");
	victim=fork();
	if(!victim)_exit(memory_oom_victim(victim_ready[1],victim_done[1]));
	close(victim_ready[1]);
	close(victim_done[1]);
	check(victim>0&&read(victim_ready[0],&c,1)==1,
		"a large resident cgroup victim is ready");
	ssize_t current_bytes=read_file(GROUP "/memory.current",limit,sizeof(limit));
	printf("  cgroup OOM setup current=%s",current_bytes>0?limit:"read-error\n");
	check(current_bytes>0&&strtoull(limit,NULL,10)>=4*PAGE_SIZE&&
		write_file(GROUP "/memory.max",limit)==0,
		"the contender cgroup limit is installed");
	check(read_file(GROUP "/memory.max",installed,sizeof(installed))>0&&
		strtoull(installed,NULL,10)==strtoull(limit,NULL,10),
		"the contender cgroup limit remains installed");
	a=fork();
	if(!a)_exit(memory_oom_contender(ready[1],contender_go[0],a_done[1]));
	b=fork();
	if(!b)_exit(memory_oom_contender(ready[1],contender_go[0],b_done[1]));
	close(ready[1]);
	close(contender_go[0]);
	close(a_done[1]);
	close(b_done[1]);
	check(a>0&&b>0&&read(ready[0],&c,1)==1&&read(ready[0],&c,1)==1,
		"both cgroup OOM contenders are waiting");
	check(write(contender_go[1],"xx",2)==2,
		"release both contenders for the hard-limit fault");
	struct pollfd ap={.fd=a_done[0],.events=POLLIN|POLLHUP};
	struct pollfd bp={.fd=b_done[0],.events=POLLIN|POLLHUP};
	bool contender_a=poll(&ap,1,5000)>0&&wait_child_for(a,&status_a,5000);
	bool contender_b=poll(&bp,1,5000)>0&&wait_child_for(b,&status_b,5000);
	check(contender_a&&contender_b&&WIFEXITED(status_a)&&!WEXITSTATUS(status_a)&&
		WIFEXITED(status_b)&&!WEXITSTATUS(status_b),
		"non-victim OOM contenders retry their faults successfully");
	if(!contender_a){
		(void)kill(a,SIGKILL);
		(void)waitpid(a,&status,WNOHANG);
	}
	if(!contender_b){
		(void)kill(b,SIGKILL);
		(void)waitpid(b,&status,WNOHANG);
	}
	/* A forked victim clones the full ktest address space; reap can take time. */
	bool victim_dead=wait_child_for(victim,&status,MEMORY_OOM_VICTIM_REAP_MS);
	int victim_probe=kill(victim,0),victim_probe_errno=errno;
	bool victim_gone=!victim_dead&&victim_probe<0&&victim_probe_errno==ESRCH;
	if(!victim_dead&&!victim_gone){
		(void)kill(victim,SIGKILL);
		(void)waitpid(victim,&status,WNOHANG);
	}
	close(victim_ready[0]);
	close(victim_done[0]);
	close(ready[0]);
	close(contender_go[1]);
	close(a_done[0]);
	close(b_done[0]);
}

static void test_memory_invalid_fault(void){
	char text[128];
	int status=0;
	pid_t child=fork();
	if(!child){
		sleep_ms(50);
		if(write_file(GROUP "/cgroup.procs","0"))_exit(2);
		*(volatile unsigned char*)(uintptr_t)0x12345000=1;
		_exit(1);
	}
	check(child>0&&write_file(GROUP "/memory.max","0")==0,
		"a zero memory.max is accepted");
	check(read_file(GROUP "/memory.events",text,sizeof(text))>0,
		"memory.events is readable before an invalid fault");
	uint64_t oom=event_value(text,"oom ");
	uint64_t kill=event_value(text,"oom_kill ");
	check(child>0&&waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGSEGV,
		"an unmapped fault at memory.max=0 remains an ordinary SIGSEGV");
	check(read_file(GROUP "/memory.events",text,sizeof(text))>0&&
		event_value(text,"oom ")==oom&&event_value(text,"oom_kill ")==kill,
		"an invalid fault does not create OOM or OOM-kill events");
	check(write_file(GROUP "/memory.max","max")==0,
		"memory.max is restored after an invalid fault");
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
	uint64_t current,limit;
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
	test_memory_invalid_fault();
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
	limit=current>4096?current-4096:0;
	snprintf(buf,sizeof(buf),"%llu",(unsigned long long)limit);
	check(limit&&write_file(GROUP "/memory.max",buf)==0,
		"a lower memory.max is accepted");
	check(read_file(GROUP "/memory.current",buf,sizeof(buf))>0&&
		strtoull(buf,NULL,10)<=limit,
		"lowering memory.max reclaims clean file pages");
	check(read_file(GROUP "/memory.events",stat,sizeof(stat))>0&&
		strstr(stat,"max ")&&strstr(stat,"oom ")&&strstr(stat,"oom_kill "),
		"memory.events exposes limit and OOM counters");
	check(write_file(GROUP "/memory.max","max")==0,
		"restore memory.max before releasing the charged child");
	write(go[1],"x",1);
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a charged child releases its memory on exit");
	close(ready[0]);
	close(go[1]);
	test_memory_existing_page_at_limit();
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
	check(memory_file_contents(),
		"tmpfs file data survives an unmapped page reclaim");
	test_memory_cached_restore_error();
	test_memory_put_away();
	test_memory_owner_release();
	test_memory_owner_race();
	check(pipe(ready)==0&&pipe(go)==0,
		"synchronize a shmem cache reclaim");
	child=fork();
	if(!child)_exit(memory_shmem_member(ready[1],go[0]));
	close(ready[1]);
	close(go[0]);
	check(child>0&&read(ready[0],buf,1)==1&&
		write_file(GROUP "/memory.reclaim","4096")==0&&
		write(go[1],"x",1)==1,
		"shmem data and owner lifetime survive file reclaim");
	check(read(ready[0],buf,1)==1&&
		write_file(GROUP "/memory.reclaim","4096")==0&&
		write(go[1],"x",1)==1&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status),
		"shmem cache references retire across a second reclaim cycle");
	close(ready[0]);
	close(go[1]);
	child=fork();
	if(!child)_exit(memory_file_member());
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"a second file-only charge can be re-created");
	check(rmdir(GROUP)==0,"a cgroup reparents residual file charges on removal");
	(void)unlink("/tmp/ktest-memory-residual");
	check(mkdir(GROUP,0755)==0,"a removed memory cgroup can be recreated");
	test_memory_nested_offline();
	test_memory_large_reclaim();
	test_memory_limit_race();
	test_memory_oom_contenders();
	test_memory_parent_scope();
	test_memory_swap_kind();
	check(write_file(GROUP "/memory.max","0")==0,
		"install a zero hard limit for the final OOM fault");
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

/*
 * A page of a program file is charged to the group that first touches it, and
 * not reclaimed from there while other processes map it. Touched here first,
 * none of ktest's own is charged to the groups made below.
 */
void cgroup_touch_own_pages(void){
	static char maps[65536];
	size_t used=0;
	ssize_t n;
	int fd=open("/proc/self/maps",O_RDONLY);
	if(fd<0)return;
	while(used<sizeof(maps)-1&&(n=read(fd,maps+used,sizeof(maps)-1-used))>0)used+=(size_t)n;
	close(fd);
	maps[used]=0;
	for(char*line=maps,*next;line&&*line;line=next){
		char*end;
		if((next=strchr(line,'\n')))*next++=0;
		uintptr_t at=strtoull(line,&end,16),stop=*end=='-'?strtoull(end+1,&end,16):0;
		if(strncmp(end," r-",3)||!strchr(end,'/'))continue;
		for(;at<stop;at+=PAGE_SIZE)(void)*(volatile const char*)at;
	}
}

void test_cgroup(void){
	char buf[512];
	char fd_procs[256],fd_threads[256],fd_parent[256];
	char fd_rmdir[256],fd_mkdir[256],fd_chmod[256],fd_chown[256];
	char fd_dot_child[256];
	char signal_target[256];
	char signal_procs[256],signal_threads[256],signal_file[256];
	struct pollfd p;
	int fds[2],status,events;
	pid_t child,stray,signal_child;
	char c;
	printf("ktest: cgroup\n");
	cgroup_touch_own_pages();
	// the root group under a bare init, its unit's group under esysmgr
	check(read_file("/proc/self/cgroup",buf,sizeof(buf))>4&&!strncmp(buf,"0::/",4)&&buf[strlen(buf)-1]=='\n',
		"a process starts in one cgroup2 group");
	check(read_file(CG "/cgroup.controllers",buf,sizeof(buf))>0&&
		read_file(CG "/cgroup.type",buf,sizeof(buf))>0,
		"cgroup2 is mounted");
	rmdir(GROUP);
	check(mkdir(GROUP,0755)==0&&read_file(GROUP "/cgroup.procs",buf,sizeof(buf))==0,"a new group is empty");
	snprintf(fd_procs,sizeof(fd_procs),"%s/cgroup.procs",GROUP);
	snprintf(fd_threads,sizeof(fd_threads),"%s/cgroup.threads",GROUP);
	snprintf(fd_parent,sizeof(fd_parent),"%s",GROUP);
	snprintf(fd_rmdir,sizeof(fd_rmdir),"%s/fd-transfer-rmdir",GROUP);
	snprintf(fd_mkdir,sizeof(fd_mkdir),"%s/fd-transfer-mkdir",GROUP);
	snprintf(fd_chmod,sizeof(fd_chmod),"%s/fd-transfer-chmod",GROUP);
	snprintf(fd_chown,sizeof(fd_chown),"%s/fd-transfer-chown",GROUP);
	rmdir(fd_rmdir),rmdir(fd_mkdir),rmdir(fd_chmod),rmdir(fd_chown);
	check(mkdir(fd_rmdir,0755)==0&&mkdir(fd_chmod,0755)==0&&
		mkdir(fd_chown,0755)==0,"prepare cgroup descriptor transfer targets");
	check(chmod(fd_procs,0666)==0&&chmod(fd_threads,0666)==0,
		"prepare writable cgroup descriptor transfer targets");
	test_cgroup_fd_access(fd_procs,fd_threads,fd_parent,"fd-transfer-rmdir",
		"fd-transfer-mkdir",fd_chmod,fd_chown);
	snprintf(fd_dot_child,sizeof(fd_dot_child),"%s/fd-dot-child",CG);
	rmdir(fd_dot_child);
	check(mkdir(fd_dot_child,0755)==0,"prepare cgroup dot lookup target");
	test_cgroup_fd_dot_access(CG,"fd-dot-child","cgroup.procs");
	check(rmdir(fd_dot_child)==0,"remove cgroup dot lookup target");
	snprintf(signal_target,sizeof(signal_target),"%s/signal-target",GROUP);
	snprintf(signal_procs,sizeof(signal_procs),"%s/cgroup.procs",signal_target);
	snprintf(signal_threads,sizeof(signal_threads),"%s/cgroup.threads",signal_target);
	snprintf(signal_file,sizeof(signal_file),"%s/cgroup.signal",signal_target);
	rmdir(signal_target);
	check(mkdir(signal_target,0755)==0,
		"prepare delegated signal cgroups");
	check(chown(GROUP,1000,1000)==0&&chmod(GROUP,0775)==0&&
		chown(signal_target,1000,1000)==0&&chmod(signal_target,0775)==0,
		"delegate signal cgroup ownership");
	check(chown(signal_procs,1000,1000)==0&&chmod(signal_procs,0666)==0&&
		chown(signal_threads,1000,1000)==0&&chmod(signal_threads,0666)==0&&
		chown(signal_file,1000,1000)==0&&chmod(signal_file,0666)==0,
		"delegate signal control files");
	signal_child=fork();
	if(!signal_child)for(;;)pause();
	char signal_pid[32];
	snprintf(signal_pid,sizeof(signal_pid),"%d",(int)signal_child);
	check(signal_child>0&&write_file(signal_procs,signal_pid)==0,
		"place a root task in the delegated signal cgroup");
	test_cgroup_signal_access(signal_procs,signal_threads,signal_file,signal_child);
	if(signal_child>0){
		(void)kill(signal_child,SIGKILL);
		(void)waitpid(signal_child,&status,0);
	}
	check(chown(GROUP,0,0)==0&&chmod(GROUP,0755)==0&&
		rmdir(signal_target)==0,
		"remove delegated signal cgroups");
	check(chmod(fd_procs,0644)==0&&chmod(fd_threads,0644)==0,
		"restore cgroup descriptor transfer modes");
	int cleanup_rmdir=rmdir(fd_rmdir),errno_rmdir=errno;
	int cleanup_mkdir=rmdir(fd_mkdir),errno_mkdir=errno;
	int cleanup_chmod=rmdir(fd_chmod),errno_chmod=errno;
	int cleanup_chown=rmdir(fd_chown),errno_chown=errno;
	check((!cleanup_rmdir||errno_rmdir==ENOENT)&&
		(!cleanup_mkdir||errno_mkdir==ENOENT)&&
		(!cleanup_chmod||errno_chmod==ENOENT)&&
		(!cleanup_chown||errno_chown==ENOENT),
		"remove cgroup descriptor transfer targets");
	child=fork();
	if(!child)_exit(root_without_caps());
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"root without CAP_SYS_ADMIN cannot migrate through open cgroup descriptors");
	bool system_created=mkdir(CG "/system",0755)==0;
	check((system_created||errno==EEXIST)&&mkdir(SYSTEM_GROUP,0755)==0,
		"a protected system control group can be created");
	child=fork();
	if(!child)_exit(root_cannot_spoof_system());
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"root without CAP_SYS_ADMIN cannot create or change system groups");
	check(rmdir(SYSTEM_GROUP)==0,"the protected test group can be removed");
	if(system_created)check(rmdir(CG "/system")==0,"the test system group can be removed");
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
	test_cgroup_move_event();
	test_migration_events();
}
