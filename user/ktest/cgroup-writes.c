/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Writes of one cgroup2 control file by several processes at once: each
 * takes effect without waiting for the others, and none leaves a group
 * half changed. On one CPU a write is over before the next one starts, so
 * what depends on overlap is only checked with more.
 */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
extern void cgroup_touch_own_pages(void);
#define check ktest_check

#define CG "/sys/fs/cgroup"
#define GROUP CG "/ktest-writes"
#define OTHER CG "/ktest-writes-other"
#define CACHE_FILE "/tmp/ktest-cgroup-writes"
#define CACHE_PAGES 1024U
#define VICTIM_BYTES (4U<<20)
#define STRESS_ROUNDS 200U

static ssize_t read_text(const char*path,char*buf,size_t len){
	int fd=open(path,O_RDONLY);
	ssize_t n;
	if(fd<0)return -1;
	n=read(fd,buf,len-1);
	close(fd);
	if(n>=0)buf[n]=0;
	return n;
}

static int write_text(const char*path,const char*text){
	int fd=open(path,O_WRONLY),error=0;
	if(fd<0)return errno;
	if(write(fd,text,strlen(text))!=(ssize_t)strlen(text))error=errno?:EIO;
	close(fd);
	return error;
}

static uint64_t read_number(const char*path){
	char text[64];
	return read_text(path,text,sizeof(text))>0?strtoull(text,NULL,10):0;
}

static uint64_t event_count(const char*name){
	char text[256],*at;
	if(read_text(GROUP "/memory.events",text,sizeof(text))<=0)return UINT64_MAX;
	for(at=text;at;at=strchr(at,'\n')){
		if(*at=='\n')at++;
		if(!strncmp(at,name,strlen(name)))return strtoull(at+strlen(name),NULL,10);
	}
	return UINT64_MAX;
}

static void pause_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

static bool exits_cleanly(pid_t pid,unsigned timeout_ms){
	int status=0;
	for(unsigned waited=0;waited<timeout_ms;waited+=10){
		if(pid<=0)return false;
		if(waitpid(pid,&status,WNOHANG)==pid)return WIFEXITED(status)&&!WEXITSTATUS(status);
		pause_ms(10);
	}
	(void)kill(pid,SIGKILL);
	(void)waitpid(pid,&status,0);
	return false;
}

static void end_member(pid_t pid){
	if(pid<=0)return;
	(void)kill(pid,SIGKILL);
	(void)waitpid(pid,NULL,0);
}

// stays in the group with cached file pages, and one of them mapped, which reclaim leaves behind
static int cache_member(int ready){
	static unsigned char page[PAGE_SIZE];
	int fd;
	if(write_text(GROUP "/cgroup.procs","0"))return 1;
	if((fd=open(CACHE_FILE,O_CREAT|O_RDWR|O_TRUNC,0600))<0)return 2;
	for(unsigned i=0;i<CACHE_PAGES;i++)
		if(write(fd,page,sizeof(page))!=(ssize_t)sizeof(page))return 3;
	volatile char*map=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	volatile char*own=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED||own==MAP_FAILED)return 4;
	map[0]=own[0]=1;
	if(write(ready,"r",1)!=1)return 5;
	for(;;)pause();
}

static int raise_limit(void){
	char text[32];
	for(unsigned i=0;i<200000;i++){
		if(read_text(GROUP "/memory.max",text,sizeof(text))<=0)return 1;
		if(!strcmp(text,"0\n"))return write_text(GROUP "/memory.max","max");
	}
	return 2;
}

static void test_raise_during_reclaim(void){
	int ready[2];
	char c;
	pid_t member,lower,raise;
	uint64_t before;
	bool charged;
	if(pipe(ready)){
		check(false,"prepare a limit change during reclaim");
		return;
	}
	if(!(member=fork()))_exit(cache_member(ready[1]));
	close(ready[1]);
	charged=read(ready[0],&c,1)==1;
	check(charged&&read_number(GROUP "/memory.current")>=(uint64_t)CACHE_PAGES*PAGE_SIZE,
		"file pages and an anonymous page are charged to the group");
	before=event_count("oom ");
	if(!(raise=fork()))_exit(raise_limit());
	if(!(lower=fork()))_exit(write_text(GROUP "/memory.max","0"));
	bool lowered=exits_cleanly(lower,20000),raised=exits_cleanly(raise,20000);
	check(lowered&&raised,"memory.max is lowered and raised by two processes");
	check(before!=UINT64_MAX&&event_count("oom ")==before&&waitpid(member,NULL,WNOHANG)==0,
		"a limit raised while a lower one reclaims takes effect before any OOM");
	(void)write_text(GROUP "/memory.max","max");
	end_member(member);
	close(ready[0]);
	(void)unlink(CACHE_FILE);
}

static int anon_member(int ready){
	if(write_text(GROUP "/cgroup.procs","0"))return 1;
	char*map=mmap(NULL,VICTIM_BYTES,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 2;
	memset(map,0x5a,VICTIM_BYTES);
	if(write(ready,"r",1)!=1)return 3;
	for(;;)pause();
}

static int gated_write(int go,const char*path,const char*text){
	char c;
	if(read(go,&c,1)!=1)return 1;
	return write_text(path,text);
}

static void test_one_victim(void){
	pid_t member[3],writer[4];
	int ready[2],go[2];
	unsigned alive=0,charged=0;
	uint64_t before;
	char limit[32],c;
	bool written=true;
	if(pipe(ready)||pipe(go)){
		check(false,"prepare concurrent lower limits");
		return;
	}
	for(unsigned i=0;i<ARRAYLEN(member);i++)
		if(!(member[i]=fork()))_exit(anon_member(ready[1]));
	close(ready[1]);
	while(charged<ARRAYLEN(member)&&read(ready[0],&c,1)==1)charged++;
	check(charged==ARRAYLEN(member),"three processes hold anonymous memory in the group");
	before=event_count("oom_kill ");
	snprintf(limit,sizeof(limit),"%llu",
		(unsigned long long)read_number(GROUP "/memory.current")-VICTIM_BYTES/2);
	for(unsigned i=0;i<ARRAYLEN(writer);i++)
		if(!(writer[i]=fork()))_exit(gated_write(go[0],GROUP "/memory.max",limit));
	check(write(go[1],"gggg",ARRAYLEN(writer))==(ssize_t)ARRAYLEN(writer),"let four writers lower the limit");
	for(unsigned i=0;i<ARRAYLEN(writer);i++)written&=exits_cleanly(writer[i],20000);
	check(written,"every write of the same lower limit succeeds");
	(void)write_text(GROUP "/memory.max","max");
	for(unsigned i=0;i<ARRAYLEN(member);i++)alive+=waitpid(member[i],NULL,WNOHANG)==0;
	printf("  %u of %u members left, %llu OOM kills\n",alive,(unsigned)ARRAYLEN(member),
		(unsigned long long)(event_count("oom_kill ")-before));
	check(alive==ARRAYLEN(member)-1&&event_count("oom_kill ")==before+1,
		"writers of one limit kill a single process between them");
	for(unsigned i=0;i<ARRAYLEN(member);i++)end_member(member[i]);
	close(ready[0]);
	close(go[0]);
	close(go[1]);
}

// four writers of a limit the cached file pages exceed: those pages go once, not once for each writer
static void test_one_reclaim(void){
	pid_t member,writer[4];
	int ready[2],go[2];
	uint64_t limit,left;
	char text[32],c;
	bool written=true;
	if(pipe(ready)||pipe(go)){
		check(false,"prepare concurrent limits below the file cache");
		return;
	}
	if(!(member=fork()))_exit(cache_member(ready[1]));
	close(ready[1]);
	check(read(ready[0],&c,1)==1,"a process caches file pages in the group");
	limit=read_number(GROUP "/memory.current")-CACHE_PAGES/4*PAGE_SIZE;
	snprintf(text,sizeof(text),"%llu",(unsigned long long)limit);
	for(unsigned i=0;i<ARRAYLEN(writer);i++)
		if(!(writer[i]=fork()))_exit(gated_write(go[0],GROUP "/memory.max",text));
	written&=write(go[1],"gggg",ARRAYLEN(writer))==(ssize_t)ARRAYLEN(writer);
	for(unsigned i=0;i<ARRAYLEN(writer);i++)written&=exits_cleanly(writer[i],20000);
	left=read_number(GROUP "/memory.current");
	printf("  %llu bytes left of a limit of %llu\n",(unsigned long long)left,(unsigned long long)limit);
	check(written&&left<=limit&&left+CACHE_PAGES/8*PAGE_SIZE>limit,
		"writers of one limit reclaim what exceeds it once between them");
	(void)write_text(GROUP "/memory.max","max");
	end_member(member);
	close(ready[0]);
	close(go[0]);
	close(go[1]);
	(void)unlink(CACHE_FILE);
}

static uint64_t stat_count(const char*name){
	char text[1024],*at;
	if(read_text(GROUP "/memory.stat",text,sizeof(text))<=0)return UINT64_MAX;
	for(at=text;at;at=strchr(at,'\n')){
		if(*at=='\n')at++;
		if(!strncmp(at,name,strlen(name)))return strtoull(at+strlen(name),NULL,10);
	}
	return UINT64_MAX;
}

#define TAIL_KEPT 100U

// cuts a file in the middle of its first page once told to, and lets it grow again
static int tail_member(int ready,int go,bool memory){
	static unsigned char data[2*PAGE_SIZE];
	char c;
	int fd;
	if(write_text(GROUP "/cgroup.procs","0"))return 1;
	fd=memory?memfd_create("ktest-tail",0):open(CACHE_FILE,O_CREAT|O_RDWR|O_TRUNC,0600);
	memset(data,0x5a,sizeof(data));
	if(fd<0||write(fd,data,sizeof(data))!=(ssize_t)sizeof(data))return 2;
	if(write(ready,"r",1)!=1||read(go,&c,1)!=1)return 3;
	if(ftruncate(fd,TAIL_KEPT)||ftruncate(fd,sizeof(data)))return 4;
	memset(data,0xff,sizeof(data));
	if(pread(fd,data,sizeof(data),0)!=(ssize_t)sizeof(data))return 5;
	for(unsigned i=0;i<TAIL_KEPT;i++)if(data[i]!=0x5a)return 6;
	for(unsigned i=TAIL_KEPT;i<sizeof(data);i++)if(data[i])return 7;
	return 0;
}

// what a file was cut off stays gone, also when reclaim had put its last page away
static void test_reclaimed_tail(bool memory){
	int ready[2],go[2],status=0;
	uint64_t before,after;
	pid_t member;
	char c;
	if(pipe(ready)||pipe(go)){
		check(false,"prepare a file to cut off");
		return;
	}
	if(!(member=fork()))_exit(tail_member(ready[1],go[0],memory));
	close(ready[1]);
	check(read(ready[0],&c,1)==1,memory?"a process fills a memfd in the group":"a process fills a tmpfs file in the group");
	before=after=stat_count("file ");
	for(unsigned i=0;i<16&&after+2*PAGE_SIZE>before;i++){
		(void)write_text(GROUP "/memory.reclaim","64K");
		after=stat_count("file ");
	}
	printf("  %llu bytes of file pages, %llu after reclaim\n",(unsigned long long)before,(unsigned long long)after);
	check(before!=UINT64_MAX&&after!=UINT64_MAX&&after+2*PAGE_SIZE<=before,
		memory?"reclaim puts the memfd away":"reclaim puts the tmpfs file away");
	(void)write(go[1],"g",1);
	bool ended=member>0&&waitpid(member,&status,0)==member&&WIFEXITED(status);
	if(ended&&WEXITSTATUS(status))printf("  the process ends with %d\n",WEXITSTATUS(status));
	check(ended&&!WEXITSTATUS(status),memory?"a memfd cut off and grown again reads as zeroes there":
		"a tmpfs file cut off and grown again reads as zeroes there");
	close(ready[0]);
	close(go[0]);
	close(go[1]);
	(void)unlink(CACHE_FILE);
}

static void*idle_thread(void*unused){
	(void)unused;
	for(;;)pause();
	return NULL;
}

// its other thread's address space is its own, which reclaim must leave as it found it
static int threaded_reclaim(void){
	pthread_t thread;
	unsigned char*data=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(data==MAP_FAILED||pthread_create(&thread,NULL,idle_thread,NULL))return 1;
	memset(data,0x3c,PAGE_SIZE);
	for(unsigned i=0;i<16;i++)(void)write_text(GROUP "/memory.reclaim","4096");
	for(unsigned i=0;i<PAGE_SIZE;i++)if(data[i]!=0x3c)return 2;
	return 0;
}

static void test_reclaim_from_thread(void){
	pid_t writer=fork();
	if(!writer)_exit(threaded_reclaim());
	check(exits_cleanly(writer,20000),"a process with two threads writes memory.reclaim and lives on");
}

// starts one in the group, and returns once its memory is there
static pid_t start_member(int(*run)(int ready)){
	int ready[2];
	char c;
	pid_t member;
	if(pipe(ready))return -1;
	if(!(member=fork()))_exit(run(ready[1]));
	close(ready[1]);
	if(member>0&&read(ready[0],&c,1)!=1){
		end_member(member);
		member=-1;
	}
	close(ready[0]);
	return member;
}

static int reclaim_times(int go,unsigned times,const char*bytes){
	char c;
	if(go>=0&&read(go,&c,1)!=1)return 1;
	for(unsigned i=0;i<times;i++){
		int error=write_text(GROUP "/memory.reclaim",bytes);
		if(error)return 10+(error&63);
	}
	return 0;
}

// there is enough for all of them, so none may fail for what another is taking
static void test_reclaim_writers(void){
	pid_t member=start_member(anon_member),writer[4];
	int go[2];
	unsigned done=0;
	if(member<=0||pipe(go)){
		check(false,"prepare concurrent reclaim");
		end_member(member);
		return;
	}
	for(unsigned i=0;i<ARRAYLEN(writer);i++)
		if(!(writer[i]=fork()))_exit(reclaim_times(go[0],8,"16384"));
	check(write(go[1],"gggg",ARRAYLEN(writer))==(ssize_t)ARRAYLEN(writer),"let four writers reclaim");
	for(unsigned i=0;i<ARRAYLEN(writer);i++)done+=exits_cleanly(writer[i],20000);
	printf("  %u of %u writers reclaimed all they asked for\n",done,(unsigned)ARRAYLEN(writer));
	check(done==ARRAYLEN(writer),"writers of memory.reclaim do not fail for each other");
	end_member(member);
	close(go[0]);
	close(go[1]);
}

// on a CPU for most of the time, in stretches of no fixed length
static int busy_member(int ready){
	struct timespec now,end;
	if(write_text(GROUP "/cgroup.procs","0"))return 1;
	char*map=mmap(NULL,VICTIM_BYTES,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 2;
	memset(map,0x5a,VICTIM_BYTES);
	if(write(ready,"r",1)!=1)return 3;
	for(unsigned i=0;;i++){
		clock_gettime(CLOCK_MONOTONIC,&end);
		end.tv_nsec+=(int64_t)(1+i*7%5)*1000000;
		if(end.tv_nsec>=1000000000)end.tv_sec++,end.tv_nsec-=1000000000;
		do clock_gettime(CLOCK_MONOTONIC,&now);
		while(now.tv_sec<end.tv_sec||(now.tv_sec==end.tv_sec&&now.tv_nsec<end.tv_nsec));
		pause_ms(1);
	}
}

static void test_reclaim_busy_member(void){
	pid_t member=start_member(busy_member),writer;
	if(!(writer=fork()))_exit(reclaim_times(-1,32,"4096"));
	check(member>0&&exits_cleanly(writer,20000),
		"memory.reclaim waits for a member to leave its CPU");
	end_member(member);
}

// the member is started after more tasks than reclaim looks at in one go
static void test_reclaim_many_tasks(void){
	pid_t others[160],member;
	unsigned n=0;
	while(n<ARRAYLEN(others)&&(others[n]=fork())>=0)
		if(!others[n++])for(;;)pause();
	member=start_member(anon_member);
	check(n==ARRAYLEN(others)&&member>0,"start a member after many other tasks");
	check(!reclaim_times(-1,4,"16384"),"memory.reclaim finds a member among many tasks");
	check(write_text(GROUP "/memory.reclaim","1G")==EAGAIN,
		"memory.reclaim asks to try again for more than the group has");
	end_member(member);
	while(n)end_member(others[--n]);
}

// writes the two texts in turn, errors other than the allowed one end it
static int alternate(const char*path,const char*first,const char*second,int allowed){
	for(unsigned i=0;i<STRESS_ROUNDS;i++){
		int r=write_text(path,i&1?second:first);
		if(r&&r!=allowed)return 10+(r&63);
	}
	return 0;
}

static int alternate_shared(int fd,const char*first,const char*second){
	for(unsigned i=0;i<STRESS_ROUNDS;i++){
		const char*text=i&1?second:first;
		if(pwrite(fd,text,strlen(text),0)!=(ssize_t)strlen(text))return 10+(errno&63);
	}
	return 0;
}

static int change_mode(const char*path){
	for(unsigned i=0;i<STRESS_ROUNDS;i++)
		if(chmod(path,i&1?0644:0600))return 10+(errno&63);
	return 0;
}

// both controllers are switched by one write, so no reader may see one of them alone
static int watch_controllers(void){
	char text[64];
	for(unsigned i=0;i<STRESS_ROUNDS*20;i++){
		if(read_text(OTHER "/cgroup.subtree_control",text,sizeof(text))<0)return 1;
		if(!strstr(text,"cpuset")!=!strstr(text,"memory"))return 2;
	}
	return 0;
}

// a group whose parent has no memory controller for it can switch cpuset on, not memory
static void test_all_or_none(void){
	char text[64]="?";
	int error;
	check(!mkdir(OTHER "/child",0755),"make a group below one without controllers");
	error=write_text(OTHER "/child/cgroup.subtree_control","+cpuset +memory");
	check(error==ENODEV&&read_text(OTHER "/child/cgroup.subtree_control",text,sizeof(text))>=0&&
		!strstr(text,"cpuset"),"a write that cannot switch every controller switches none");
	check(!rmdir(OTHER "/child"),"remove the group below");
}

static void test_many_writers(unsigned cpus){
	pid_t mover,writer[18];
	unsigned n=0;
	int shared,status;
	char id[24],all[24],text[64];
	bool clean=true,watched;
	snprintf(all,sizeof(all),"0-%u",cpus-1);
	if(!(mover=fork()))for(;;)pause();
	snprintf(id,sizeof(id),"%d",(int)mover);
	shared=open(GROUP "/cpuset.cpus",O_WRONLY);
	check(mover>0&&shared>=0&&!write_text(GROUP "/cgroup.procs",id),
		"prepare concurrent control file writers");
#define WRITER(call) do{if(!(writer[n]=fork()))_exit(call);n++;}while(0)
	for(unsigned i=0;i<2;i++){
		WRITER(alternate(GROUP "/memory.max","64M","max",0));
		WRITER(alternate(GROUP "/memory.reclaim","64K","1M",EAGAIN));
		WRITER(alternate(OTHER "/cgroup.subtree_control","+cpuset +memory","-cpuset -memory",0));
		WRITER(alternate(GROUP "/cpuset.cpus","0",all,0));
		WRITER(alternate_shared(shared,"0",all));
		WRITER(alternate(GROUP "/cpuset.mems","0","\n",0));
		WRITER(alternate(GROUP "/cgroup.procs",id,id,0));
		WRITER(alternate(OTHER "/cgroup.procs",id,id,0));
	}
	WRITER(change_mode(GROUP "/memory.max"));
	WRITER(watch_controllers());
#undef WRITER
	watched=exits_cleanly(writer[n-1],60000);
	for(unsigned i=0;i<n-1;i++)if(!exits_cleanly(writer[i],60000)){
		printf("  control file writer %u failed\n",i);
		clean=false;
	}
	check(watched,"one write switches both controllers together");
	check(clean,"eight control files take writes from several processes at once");
	check(waitpid(mover,&status,WNOHANG)==0,"the process moved between the groups lives on");
	check(!write_text(GROUP "/memory.max","128M")&&
		read_number(GROUP "/memory.max")==128U<<20&&
		!write_text(GROUP "/memory.max","max"),"memory.max still takes a limit afterwards");
	check(!write_text(GROUP "/cpuset.cpus","0")&&
		read_text(GROUP "/cpuset.cpus.effective",text,sizeof(text))>0&&!strcmp(text,"0\n")&&
		!write_text(GROUP "/cpuset.cpus",all),"cpuset.cpus still takes effect afterwards");
	end_member(mover);
	if(shared>=0)close(shared);
}

void test_cgroup_writes(void){
	char online[64]="",*last;
	unsigned cpus;
	printf("ktest: cgroup writes\n");
	cgroup_touch_own_pages();
	check(read_text(CG "/cpuset.cpus.effective",online,sizeof(online))>0,"read which CPUs are online");
	last=strrchr(online,'-');
	cpus=last?(unsigned)strtoul(last+1,NULL,10)+1:1;
	check(!write_text(CG "/cgroup.subtree_control","+memory +cpuset")&&
		!mkdir(GROUP,0755)&&!mkdir(OTHER,0755),"make the groups several processes write to");
	if(cpus>1)test_raise_during_reclaim();
	test_one_reclaim();
	test_reclaimed_tail(false);
	test_reclaimed_tail(true);
	test_one_victim();
	test_reclaim_from_thread();
	if(cpus>1){
		test_reclaim_writers();
		test_reclaim_busy_member();
	}
	test_reclaim_many_tasks();
	test_all_or_none();
	test_many_writers(cpus);
	check(!rmdir(GROUP)&&!rmdir(OTHER),"the groups are empty and can be removed");
}
