/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Pages taken away with PROT_NONE are still there, and only that. */
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/syscall.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<syscall.h>

#ifndef SYS_futex
#if WORD_SIZE==4
#define SYS_futex 240
#elif defined(__x86_64__)
#define SYS_futex 202
#else
#define SYS_futex 98
#endif
#endif

#define PAGE 4096U
#define PAGES 4U
#define FILE_PATH "/tmp/prot-none"
#define LEAK_PAGES 64U
#define LEAK_ROUNDS 60U
#define WORKERS 4U
#define TOGGLES 20000U

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

/* What a probe met, whose handler gives the page back for the access to go on. */
static unsigned char*volatile probed;
static volatile int probe_signal,probe_code,probe_prot=PROT_READ|PROT_WRITE;
static volatile unsigned toggle_faults,toggle_buses;

static void probe_handler(int sig,siginfo_t*info,void*context){
	(void)context;
	if(!probed){
		if(sig==SIGSEGV)toggle_faults++;
		else if(sig==SIGBUS)toggle_buses++;
		return;
	}
	probe_signal=sig;
	probe_code=info->si_code;
	(void)mprotect(probed,PAGE,probe_prot);
}

static void probe_limit(long seconds){
	const struct{long interval[2],value[2];}timer={{0,0},{seconds,0}};
	(void)syscall(SYS_setitimer,0,(uintn_t)&timer,0,0,0,0);
}

static void probe_begin(unsigned char*page){
	probe_signal=probe_code=0;
	probed=page;
	/* A fault that is taken over and over is cut short. */
	probe_limit(2);
}

static void probe_end(void){
	probe_limit(0);
	probed=NULL;
}

static bool refused(unsigned char*page,int prot,unsigned char value){
	unsigned char seen;
	bool ok;
	if(mprotect(page,PAGE,PROT_NONE))return false;
	probe_begin(page);
	seen=*(volatile unsigned char*)page;
	probe_end();
	ok=probe_signal==SIGSEGV&&probe_code==SEGV_ACCERR&&seen==value;
	if(!ok)printf("  read of a page with %02x: signal %d code %d, then %02x\n",value,probe_signal,probe_code,seen);
	if(prot&PROT_WRITE){
		if(mprotect(page,PAGE,PROT_NONE))return false;
		probe_begin(page);
		*(volatile unsigned char*)(page+1)=value;
		probe_end();
		ok=ok&&probe_signal==SIGSEGV&&page[0]==value&&page[1]==value;
	}
	return mprotect(page,PAGE,prot)==0&&ok;
}

/* What the kernel reads for the process is held to the same. */
static bool kernel_refused(unsigned char*page){
	unsigned char byte=0;
	int fds[2];
	struct iovec local={&byte,1},remote={page,1};
	unsigned char resident=0;
	bool ok;
	if(pipe(fds))return false;
	ok=write(fds[1],page,1)==-1&&errno==EFAULT;
	ok=syscall(SYS_process_vm_readv,getpid(),(uintn_t)&local,1,(uintn_t)&remote,1,0)==-EFAULT&&ok;
	local.iov_base=page;
	remote.iov_base=&byte;
	ok=syscall(SYS_process_vm_readv,getpid(),(uintn_t)&local,1,(uintn_t)&remote,1,0)==-EFAULT&&ok;
	ok=syscall(SYS_futex,(uintn_t)page,0,0,0,0,0)==-EFAULT&&ok;
	ok=syscall(SYS_mincore,(uintn_t)page,PAGE,(uintn_t)&resident,0,0,0)==0&&(resident&1)&&ok;
	close(fds[0]);
	close(fds[1]);
	return ok;
}

static bool filled(const unsigned char*map,size_t pages,unsigned char value){
	for(size_t i=0;i<pages;i++)if(map[i*PAGE]!=(unsigned char)(value+i)||map[i*PAGE+PAGE-1]!=(unsigned char)(value+i))return false;
	return true;
}

static void set(unsigned char*map,size_t pages,unsigned char value){
	for(size_t i=0;i<pages;i++)memset(map+i*PAGE,value+(int)i,PAGE);
}

static bool child_keeps(unsigned char*map,int prot,unsigned char value){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		if(syscall(SYS_mlock,(uintn_t)map,PAGES*PAGE)!=-ENOMEM)_exit(2);
		if(mprotect(map,PAGES*PAGE,prot))_exit(3);
		if(!filled(map,PAGES,value))_exit(4);
		if(prot&PROT_WRITE)map[0]++;
		_exit(0);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid)return false;
	if(status)printf("  the child ends with status %x\n",(unsigned)status);
	return status==0;
}

static void test_kind(const char*name,int flags,int prot,bool written){
	char what[96];
	unsigned char value=0x40;
	int fd=-1;
	unsigned char*map;
	#define CHECK(ok,text) (snprintf(what,sizeof(what),"%s: %s",name,text),check(ok,what))
	if(!(flags&MAP_ANONYMOUS)){
		static unsigned char data[PAGE];
		fd=open(FILE_PATH,O_RDWR|O_CREAT|O_TRUNC,0600);
		for(unsigned i=0;i<PAGES;i++){
			memset(data,value+(int)i,sizeof(data));
			if(write(fd,data,sizeof(data))!=(ssize_t)sizeof(data))check(false,"fill the file to map");
		}
	}
	map=mmap(NULL,PAGES*PAGE,prot,flags,fd,0);
	if(map==MAP_FAILED){
		CHECK(false,"map the pages");
		if(fd>=0)close(fd);
		return;
	}
	if(written)set(map,PAGES,value=0x60);
	CHECK(filled(map,PAGES,value),"touch every page");
	CHECK(refused(map+PAGE,prot,value+1),"an access is refused once and the page keeps what it held");
	CHECK(mprotect(map,PAGES*PAGE,PROT_NONE)==0&&kernel_refused(map),"the kernel does not reach the page for the process either");
	CHECK(syscall(SYS_mlock,(uintn_t)map,PAGES*PAGE)==-ENOMEM,"mlock reports what it cannot make resident");
	CHECK(child_keeps(map,prot,value),"fork hands the pages on");
	CHECK(mprotect(map,PAGES*PAGE,prot)==0,"give the pages back");
	/* The child wrote to the first of what is shared. */
	if((flags&MAP_SHARED)&&(prot&PROT_WRITE))map[0]--;
	CHECK(filled(map,PAGES,value),"everything the pages held is still there");
	if(flags&MAP_PRIVATE){
		unsigned char*moved=mprotect(map,PAGE,PROT_NONE)?MAP_FAILED:mremap(map,PAGE,2*PAGE,MREMAP_MAYMOVE);
		CHECK(moved!=MAP_FAILED&&refused(moved,prot,value)&&moved[PAGE-1]==value,"a page moved while it is taken away keeps what it held");
		if(moved!=MAP_FAILED)munmap(moved,2*PAGE);
	}
	CHECK(munmap(map+PAGE,(PAGES-1)*PAGE)==0,"unmap the pages");
	if(!(flags&MAP_PRIVATE))munmap(map,PAGE);
	if(fd>=0)close(fd);
	unlink(FILE_PATH);
	#undef CHECK
}

/* A page no one has touched stays that way. */
static void test_untouched(void){
	unsigned char resident=1;
	unsigned char*map=mmap(NULL,PAGE,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(map!=MAP_FAILED&&syscall(SYS_mlock,(uintn_t)map,PAGE)==-ENOMEM&&
		syscall(SYS_mincore,(uintn_t)map,PAGE,(uintn_t)&resident,0,0,0)==0&&!(resident&1),
		"mlock brings nothing in where nothing may be accessed");
	check(syscall(SYS_madvise,(uintn_t)map,PAGE,22)==-EINVAL,"nor does MADV_POPULATE_READ");
	munmap(map,PAGE);
}

static long memory_free(void){
	char text[512]={0};
	const char*at;
	int fd=open("/proc/meminfo",O_RDONLY);
	ssize_t length=fd<0?-1:read(fd,text,sizeof(text)-1);
	if(fd>=0)close(fd);
	return length>0&&(at=strstr(text,"MemFree:"))?strtol(at+8,NULL,10):-1;
}

/* Take pages away, ask for them and give them back, over and over. */
static int leak_worker(int fd){
	size_t size=LEAK_PAGES*PAGE;
	unsigned char*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|(fd<0?MAP_ANONYMOUS:0),fd,0);
	bool lost=false;
	if(map==MAP_FAILED)return 1;
	set(map,LEAK_PAGES,1);
	for(unsigned i=0;i<LEAK_ROUNDS;i++){
		if(mprotect(map,size,PROT_NONE))return 2;
		(void)syscall(SYS_mlock,(uintn_t)map,size);
		(void)syscall(SYS_munlock,(uintn_t)map,size);
		if(mprotect(map,size,PROT_READ|PROT_WRITE))return 3;
		/* Goes on all the same, for what is lost to add up. */
		if(!filled(map,LEAK_PAGES,1))lost=true;
		set(map,LEAK_PAGES,1);
	}
	return lost?4:0;
}

static void test_leak(bool file,unsigned workers){
	static unsigned char zero[PAGE];
	char what[96];
	int fd=-1,bad=0;
	long before,after;
	pid_t pids[WORKERS];
	if(file){
		fd=open(FILE_PATH,O_RDWR|O_CREAT|O_TRUNC,0600);
		for(unsigned i=0;i<LEAK_PAGES;i++)(void)write(fd,zero,sizeof(zero));
	}
	for(int warm=1;warm>=0;warm--){
		before=memory_free();
		for(unsigned i=0;i<workers;i++)if(!(pids[i]=fork()))_exit(warm?0:leak_worker(fd));
		for(unsigned i=0;i<workers;i++){
			int status=0;
			if(pids[i]<0||waitpid(pids[i],&status,0)!=pids[i]||status){
				if(!bad++)printf("  a worker ends with status %x\n",(unsigned)status);
			}
		}
	}
	after=memory_free();
	printf("  %s, %u at once: %ld kB free before, %ld kB after\n",file?"file":"anonymous",workers,before,after);
	snprintf(what,sizeof(what),"%s pages taken away over and over keep what they held, %u at once",file?"file":"anonymous",workers);
	check(!bad,what);
	snprintf(what,sizeof(what),"and none of the %s memory is lost, %u at once",file?"file":"anonymous",workers);
	/* One round of one worker is 256 kB, all of one worker's are 15360. */
	check(before>0&&after>0&&before-after<4096,what);
	if(fd>=0)close(fd);
	unlink(FILE_PATH);
}

static volatile bool toggle_stop;
static unsigned char*toggle_page;

static void*toggle_thread(void*arg){
	(void)arg;
	for(unsigned i=0;i<TOGGLES;i++){
		if(mprotect(toggle_page,PAGE,PROT_NONE)||mprotect(toggle_page,PAGE,PROT_READ|PROT_WRITE))break;
	}
	toggle_stop=true;
	return NULL;
}

/* One thread reads a page while another takes it away: SIGSEGV is all it may meet. */
static void test_threads_race(bool file){
	pthread_t thread;
	unsigned wrong=0,reads=0;
	int fd=-1;
	if(file){
		fd=open(FILE_PATH,O_RDWR|O_CREAT|O_TRUNC,0600);
		(void)ftruncate(fd,PAGE);
	}
	toggle_page=mmap(NULL,PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|(file?0:MAP_ANONYMOUS),fd,0);
	if(toggle_page==MAP_FAILED){
		check(false,"map a page for two threads");
		if(fd>=0)close(fd);
		return;
	}
	toggle_buses=0;
	memset(toggle_page,0x5a,PAGE);
	toggle_stop=false;
	toggle_faults=0;
	probed=NULL;
	if(pthread_create(&thread,NULL,toggle_thread,NULL)){
		check(false,"start the thread that takes the page away");
	}else{
		while(!toggle_stop){
			if(*(volatile unsigned char*)toggle_page!=0x5a)wrong++;
			reads++;
		}
		pthread_join(thread,NULL);
		printf("  %s: %u reads, %u refused, %u with SIGBUS, %u wrong\n",file?"file":"anonymous",reads,toggle_faults,toggle_buses,wrong);
		check(!wrong&&toggle_page[0]==0x5a&&toggle_page[PAGE-1]==0x5a,
			file?"a reader never sees another file page while one is taken away":"a reader never sees another anonymous page while one is taken away");
		check(!toggle_buses,file?"nor SIGBUS for a file page given back meanwhile":"nor SIGBUS for an anonymous page given back meanwhile");
	}
	munmap(toggle_page,PAGE);
	if(fd>=0)close(fd);
	unlink(FILE_PATH);
}

#if defined(__aarch64__)
/* Code that may be run and not read. */
static void test_exec_only(bool file){
	static const uint32_t code[2]={0x52800540,0xd65f03c0};	/* mov w0,#42; ret */
	int fd=-1,status=0;
	pid_t pid;
	if(file){
		fd=open(FILE_PATH,O_RDWR|O_CREAT|O_TRUNC,0600);
		(void)ftruncate(fd,PAGE);
	}
	pid=fork();
	if(!pid){
		unsigned char*map=mmap(NULL,PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|(file?0:MAP_ANONYMOUS),fd,0);
		int result;
		if(map==MAP_FAILED)_exit(1);
		memcpy(map,code,sizeof(code));
		if(mprotect(map,PAGE,PROT_EXEC))_exit(1);
		probe_prot=PROT_READ|PROT_EXEC;
		probe_begin(map);
		result=((int(*)(void))(uintptr_t)map)();
		probe_end();
		_exit(result==42&&!probe_signal?0:1);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&!status,file?"a private file page with only PROT_EXEC runs":"an anonymous page with only PROT_EXEC runs");
	if(fd>=0)close(fd);
	unlink(FILE_PATH);
}
#endif

void test_prot_none(void){
	struct sigaction action={.sa_sigaction=probe_handler,.sa_flags=SA_SIGINFO},old_segv,old_bus,old_alarm;
	check(!sigaction(SIGSEGV,&action,&old_segv)&&!sigaction(SIGBUS,&action,&old_bus)&&
		!sigaction(SIGALRM,&action,&old_alarm),"catch refused accesses");
	test_kind("anonymous",MAP_PRIVATE|MAP_ANONYMOUS,PROT_READ|PROT_WRITE,true);
	test_kind("shared anonymous",MAP_SHARED|MAP_ANONYMOUS,PROT_READ|PROT_WRITE,true);
	test_kind("private file, only read",MAP_PRIVATE,PROT_READ|PROT_WRITE,false);
	test_kind("private file, written",MAP_PRIVATE,PROT_READ|PROT_WRITE,true);
	test_kind("shared file",MAP_SHARED,PROT_READ|PROT_WRITE,true);
	test_untouched();
	test_threads_race(false);
	test_threads_race(true);
#if defined(__aarch64__)
	test_exec_only(false);
	test_exec_only(true);
#endif
	test_leak(false,1);
	test_leak(true,1);
	test_leak(false,WORKERS);
	test_leak(true,WORKERS);
	sigaction(SIGSEGV,&old_segv,NULL);
	sigaction(SIGBUS,&old_bus,NULL);
	sigaction(SIGALRM,&old_alarm,NULL);
}
