/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What a service manager needs of the kernel: eventfd, timerfd and
 * signalfd, prctl's subreaper, parent death signal, name and no new
 * privileges, resource limits, who may signal whom, init that cannot be
 * killed, orphans handed to their reaper, and peer credentials of AF_UNIX.
 */
#include<tests/wait.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<fcntl.h>
#include<poll.h>
#include<pthread.h>
#include<pty.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/eventfd.h>
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/signalfd.h>
#include<sys/socket.h>
#include<sys/syscall.h>
#include<sys/timerfd.h>
#include<sys/un.h>
#include<sys/wait.h>
#include<syscall.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static void sleep_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(int64_t)(ms%1000)*1000000};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

static bool readable(int fd,int timeout_ms){
	struct pollfd p={.fd=fd,.events=POLLIN};
	return poll(&p,1,timeout_ms)==1&&(p.revents&POLLIN);
}

// a child running fn: its exit status, or -1
static int in_child(int(*fn)(void)){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(fn());
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// as in_child, but one still running after ms is killed, and -2
static int in_child_within(int(*fn)(void),unsigned ms){
	int status=0;
	uint64_t end=now_ms()+ms;
	pid_t pid=fork(),got;
	if(!pid)_exit(fn());
	if(pid<0)return -1;
	while(!(got=waitpid(pid,&status,WNOHANG))){
		if(now_ms()>=end){
			printf("  still running after %u ms\n",ms);
			kill(pid,SIGKILL);
			waitpid(pid,&status,0);
			return -2;
		}
		sleep_ms(20);
	}
	if(got!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void test_eventfd(void){
	eventfd_t v=0;
	int fd=eventfd(3,EFD_CLOEXEC|EFD_NONBLOCK),sem;
	check(fd>=0&&readable(fd,0),"an eventfd made with a count is readable");
	check(!eventfd_write(fd,4)&&!eventfd_read(fd,&v)&&v==7,"a read takes all of the count");
	check(eventfd_read(fd,&v)<0&&errno==EAGAIN&&!readable(fd,0),"and then there is nothing to read");
	close(fd);
	sem=eventfd(2,EFD_SEMAPHORE|EFD_NONBLOCK);
	check(sem>=0&&!eventfd_read(sem,&v)&&v==1&&!eventfd_read(sem,&v)&&v==1&&eventfd_read(sem,&v)<0,
		"a semaphore one is taken one at a time");
	close(sem);
}

static void test_timerfd(void){
	struct itimerspec spec={.it_value={INT_MAX,0}},left;
	uint64_t start=now_ms(),count=0;
	int fd=timerfd_create(CLOCK_MONOTONIC,TFD_CLOEXEC);
	check(fd>=0&&!timerfd_settime(fd,0,&spec,NULL),"a timer is set");
	check(!timerfd_gettime(fd,&left)&&left.it_value.tv_sec>0&&
		left.it_value.tv_nsec>=0&&left.it_value.tv_nsec<1000000000,"and says what is left");
	spec=(struct itimerspec){.it_value={0,50000000}};
	start=now_ms();
	check(!timerfd_settime(fd,0,&spec,NULL)&&read(fd,&count,sizeof(count))==sizeof(count)&&count==1&&
		now_ms()-start>=45,"a read waits for it to expire");
	spec=(struct itimerspec){.it_interval={0,20000000},.it_value={0,20000000}};
	timerfd_settime(fd,0,&spec,NULL);
	sleep_ms(110);
	check(read(fd,&count,sizeof(count))==sizeof(count)&&count>=4,"a periodic one counts every expiry");
	check(readable(fd,-1),"and wakes a poll when it next expires");
	spec=(struct itimerspec){0};
	timerfd_settime(fd,0,&spec,NULL);
	check(!readable(fd,60),"a disarmed one never does, and forgets what had expired");
	close(fd);
}

static int child_exit(void){
	return 7;
}

// four pending, a read with room for eight: the four at once, rather than a wait for more after them
static int four_signals_read(void){
	static const int sigs[]={SIGUSR1,SIGUSR2,SIGHUP,SIGWINCH};
	struct signalfd_siginfo many[8];
	sigset_t mask;
	int fd;
	sigemptyset(&mask);
	for(size_t i=0;i<4;i++)sigaddset(&mask,sigs[i]);
	sigprocmask(SIG_BLOCK,&mask,NULL);
	if((fd=signalfd(-1,&mask,SFD_CLOEXEC))<0)return 1;
	for(size_t i=0;i<4;i++)kill(getpid(),sigs[i]);
	return read(fd,many,sizeof(many))==(ssize_t)(4*sizeof(many[0]))?0:2;
}

static void test_signalfd(void){
	struct signalfd_siginfo info;
	sigset_t mask,old;
	pid_t child;
	int fd;
	sigemptyset(&mask);
	sigaddset(&mask,SIGUSR1);
	sigaddset(&mask,SIGCHLD);
	sigprocmask(SIG_BLOCK,&mask,&old);
	fd=signalfd(-1,&mask,SFD_CLOEXEC);
	check(fd>=0&&!readable(fd,0),"a signalfd with nothing pending");
	kill(getpid(),SIGUSR1);
	check(readable(fd,-1)&&read(fd,&info,sizeof(info))==sizeof(info)&&info.ssi_signo==SIGUSR1&&info.ssi_pid==(uint32_t)getpid(),
		"reads a blocked signal and who sent it");
	child=fork();
	if(!child)_exit(child_exit());
	check(readable(fd,-1)&&read(fd,&info,sizeof(info))==sizeof(info)&&info.ssi_signo==SIGCHLD&&info.ssi_pid==(uint32_t)child,
		"and a child ending, which SIGCHLD left default would not have kept");
	waitpid(child,NULL,0);
	close(fd);
	check(in_child_within(four_signals_read,3000)==0,"a read with room for more takes the signals there are, and waits for none after");
	sigprocmask(SIG_SETMASK,&old,NULL);
}

/*
 * ktest itself, run again with mode to do one of these alone: a process
 * of its own, as small as a fresh one is, rather than a fork of this one,
 * which by now holds whatever earlier tests left it and would make every
 * fork of it cost that too.
 */
static int exec_mode(const char*mode){
	char*argv[]={"/bin/ktest",(char*)mode,NULL};
	char*envp[]={"PATH=/bin:/sbin",NULL};
	execve(argv[0],argv,envp);
	return 127;
}

static int exec_fork_large_mapping(void){
	return exec_mode("--fork-large-mapping");
}

static int exec_reaped_on_sigchld(void){
	return exec_mode("--reaped-on-sigchld");
}

static int exec_autoreap_many(void){
	return exec_mode("--autoreap-many");
}

static int exec_dumpable(void){
	if(prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL))return 1;
	return exec_mode("--dumpable-probe");
}

static int exec_dumpable_nnp(void){
	if(prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)||prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL))return 1;
	return exec_mode("--dumpable-probe");
}

static int exec_dumpable_ids(void){
	if(prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)||setresgid(1000,1000,1000)||setresuid(1000,1000,1000))return 1;
	return exec_mode("--dumpable-probe");
}

static int exec_dumpable_split_uid(void){
	if(setresuid(1000,0,0)||prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL))return 1;
	return exec_mode("--nondumpable-probe");
}

static int exec_dumpable_split_gid(void){
	if(setresgid(1000,0,0)||prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL))return 1;
	return exec_mode("--nondumpable-probe");
}

static int exec_name_status(void){
	static const char path[]="/tmp/ktest-name\nGroups:\t900";
	static const char expected[]="ktest-name\nGrou";
	char*argv[]={"sleep","60",NULL};
	char*envp[]={"PATH=/bin:/sbin",NULL};
	static char status[4096];
	char proc_path[64],comm_path[64],comm[64]={0};
	pid_t pid;
	ssize_t n,comm_n;
	int fd,comm_fd,ran[2];
	memset(status,0,sizeof(status));
	unlink(path);
	if(symlink("/bin/sleep",path))return 1;
	if(pipe2(ran,O_CLOEXEC)){
		unlink(path);
		return 2;
	}
	pid=fork();
	if(!pid){
		execve(path,argv,envp);
		_exit(127);
	}
	close(ran[1]);
	if(pid<0){
		close(ran[0]);
		unlink(path);
		return 2;
	}
	// exec closes the other end, with the name set by then
	while(read(ran[0],comm,1)<0&&errno==EINTR);
	close(ran[0]);
	snprintf(proc_path,sizeof(proc_path),"/proc/%d/status",(int)pid);
	fd=open(proc_path,O_RDONLY|O_CLOEXEC);
	n=fd>=0?read(fd,status,sizeof(status)-1):-1;
	if(fd>=0)close(fd);
	snprintf(comm_path,sizeof(comm_path),"/proc/%d/comm",(int)pid);
	comm_fd=open(comm_path,O_RDONLY|O_CLOEXEC);
	comm_n=comm_fd>=0?read(comm_fd,comm,sizeof(comm)-1):-1;
	if(comm_fd>=0)close(comm_fd);
	kill(pid,SIGKILL);
	waitpid(pid,NULL,0);
	unlink(path);
	if(n<=0||comm_n<=0)return 3;
	status[n]=0;
	comm[comm_n]=0;
	return !strstr(status,"Name:\tktest-name\\nGrou\n")||
		strstr(status,"Name:\tktest-name\nGrou")||
		comm_n!=(ssize_t)sizeof(expected)||
		memcmp(comm,expected,sizeof(expected)-1)||comm[sizeof(expected)-1]!='\n'?4:0;
}

#define LARGE_MAPPING ((size_t)1<<30)
#define LARGE_TOUCHED ((size_t)64<<20)
#define LARGE_FORKS 20

/*
 * fork costs what is mapped, not what is reserved, and little for each
 * page that is. The kernel sparse-clone test bounds the actual page-table
 * walk; this test repeats the userspace COW and exit path twenty times.
 */
int ktest_fork_large_mapping(void){
	/* Fit the same sparse gigabyte around ILP32's interpreter and libraries. */
	const size_t parts=sizeof(void*)==4?4:1,length=LARGE_MAPPING/parts;
	char*map[4];
	uint64_t start;
	for(size_t i=0;i<parts;i++){
		map[i]=mmap(parts==4?(void*)(uintptr_t)(0x02000000+i*0x20000000):NULL,
			length,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(map[i]==MAP_FAILED)return 1;
	}
	for(size_t at=0;at<LARGE_MAPPING;at+=LARGE_MAPPING/4)map[at/length][at%length]=1;
	// and a part of it all touched, its pages shared copy-on-write each fork
	for(size_t at=LARGE_MAPPING/8;at<LARGE_MAPPING/8+LARGE_TOUCHED;at+=4096)map[at/length][at%length]=1;
	uint64_t forking=0,waiting=0;
	start=now_ms();
	for(int i=0;i<LARGE_FORKS;i++){
		int status;
		uint64_t before=now_ms();
		pid_t pid=fork();
		if(pid<0)return 2;
		// the child sees what was written before, and its own write is its own
		if(!pid){
			char*middle=&map[(LARGE_MAPPING/2)/length][(LARGE_MAPPING/2)%length];
			_exit(map[0][0]==1&&(*middle=2,*middle==2)?0:1);
		}
		forking+=now_ms()-before;
		before=now_ms();
		if(waitpid(pid,&status,0)!=pid||!WIFEXITED(status)||WEXITSTATUS(status))return 3;
		waiting+=now_ms()-before;
	}
	printf("  %d forks of a process mapping a gigabyte took %llu ms: %llu forking, %llu for the child to end\n",
		LARGE_FORKS,(unsigned long long)(now_ms()-start),(unsigned long long)forking,(unsigned long long)waiting);
	{
		// what else the process holds, which a fork carries over too
		static char text[65536];
		int fd=open("/proc/self/status",O_RDONLY|O_CLOEXEC);
		ssize_t n=fd>=0?read(fd,text,sizeof(text)-1):-1;
		size_t maps=0;
		if(fd>=0)close(fd);
		text[n>0?n:0]=0;
		for(char*line=strtok(text,"\n");line;line=strtok(NULL,"\n"))
			if(!strncmp(line,"VmSize",6)||!strncmp(line,"VmRSS",5)||!strncmp(line,"VmSwap",6))printf("  %s\n",line);
		if((fd=open("/proc/self/maps",O_RDONLY|O_CLOEXEC))>=0){
			while((n=read(fd,text,sizeof(text)))>0)for(ssize_t i=0;i<n;i++)maps+=text[i]=='\n';
			close(fd);
		}
		printf("  %zu mappings\n",maps);
	}
	if(map[(LARGE_MAPPING/2)/length][(LARGE_MAPPING/2)%length]!=1)return 4;
	return 0;
}

#define SIGCHLD_CHILDREN 200

/*
 * Children reaped only as SIGCHLD says, with waitpid WNOHANG, as a service
 * manager does: each one that ends is reaped by the SIGCHLD after it, and
 * none is left behind for want of one. A fork of a process as large as
 * ktest has grown by now takes its time, which is no failure of this.
 */
int ktest_reaped_on_sigchld(void){
	struct signalfd_siginfo info[8];
	sigset_t mask;
	int fd,alive=0,started=0,reaped=0;
	uint64_t start=now_ms();
	sigemptyset(&mask);
	sigaddset(&mask,SIGCHLD);
	sigprocmask(SIG_BLOCK,&mask,NULL);
	if((fd=signalfd(-1,&mask,SFD_CLOEXEC|SFD_NONBLOCK))<0)return 1;
	while(reaped<SIGCHLD_CHILDREN){
		pid_t pid;
		for(;started<SIGCHLD_CHILDREN&&alive<8;started++,alive++){
			if((pid=fork())<0)return 2;
			if(!pid)_exit(0);
		}
		// one ended with nothing said of it, or said of and not there to reap: lost
		if(!readable(fd,-1)){
			printf("  %d of %d reaped, %d not, and no SIGCHLD for them; a read now gets %zd\n",
				reaped,started,alive,read(fd,info,sizeof(info)));
			return 3;
		}
		while(read(fd,info,sizeof(info))>0);
		while((pid=waitpid(-1,NULL,WNOHANG))>0){
			reaped++;
			alive--;
		}
	}
	printf("  %d children forked and reaped in %llu ms\n",SIGCHLD_CHILDREN,(unsigned long long)(now_ms()-start));
	return 0;
}

// a subreaper's grandchild, orphaned: whose it is, told through a pipe
static int subreaper(void){
	int fds[2],status;
	pid_t mid,orphan=0,ppid=0;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds))return 1;
	{
		int on=0;
		if(prctl(PR_GET_CHILD_SUBREAPER,&on)||on!=1)return 2;
	}
	mid=fork();
	if(!mid){
		// mid is 0 in here: the parent the leaf waits to lose is this one
		pid_t me=getpid(),leaf=fork();
		if(!leaf){
			// until its parent is gone, then say who it has instead
			while(getppid()==me)sleep_ms(5);
			ppid=getppid();
			(void)write(fds[1],&ppid,sizeof(ppid));
			_exit(3);
		}
		_exit(0);
	}
	if(waitpid(mid,&status,0)!=mid)return 3;
	if(read(fds[0],&ppid,sizeof(ppid))!=sizeof(ppid)||ppid!=getpid())return 4;
	orphan=waitpid(-1,&status,0);
	if(orphan<=0||!WIFEXITED(status)||WEXITSTATUS(status)!=3)return 5;
	return 0;
}

// a grandchild that asked for SIGKILL when its parent ends gets it, as the reaper sees
static int pdeath(void){
	int status,fds[2];
	pid_t mid;
	char c;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds))return 1;
	mid=fork();
	if(!mid){
		if(!fork()){
			if(prctl(PR_SET_PDEATHSIG,SIGKILL))_exit(9);
			(void)write(fds[1],"r",1);
			for(;;)sleep_ms(100);
		}
		if(read(fds[0],&c,1)!=1)_exit(8);
		_exit(0);
	}
	if(waitpid(mid,&status,0)!=mid||!WIFEXITED(status)||WEXITSTATUS(status))return 2;
	if(waitpid(-1,&status,0)<=0||!WIFSIGNALED(status)||WTERMSIG(status)!=SIGKILL)return 3;
	return 0;
}

// A child that already exited keeps its ordinary status after reparenting
static int pdeath_zombie_status(void)
{
	int fds[2], mid_status, status;
	pid_t mid, child;

	if (prctl(PR_SET_CHILD_SUBREAPER, 1) || pipe(fds))
		return 1;
	mid = fork();
	if (mid < 0)
		return 2;
	if (!mid) {
		siginfo_t info = {0};
		uint64_t end;

		child = fork();
		if (child < 0)
			_exit(3);
		if (!child) {
			if (prctl(PR_SET_PDEATHSIG, SIGKILL))
				_exit(4);
			(void)syscall(SYS_exit, 7, 0, 0, 0, 0, 0);
			_exit(7);
		}
		end = now_ms() + 3000;
		for (;;) {
			if (waitid(P_PID, child, &info,
				WEXITED | WNOHANG | WNOWAIT) == 0 &&
				info.si_pid == child)
				break;
			if (now_ms() >= end)
				_exit(5);
			sleep_ms(1);
		}
		if (write(fds[1], &child, sizeof(child)) != sizeof(child))
			_exit(6);
		_exit(0);
	}
	if (read(fds[0], &child, sizeof(child)) != sizeof(child))
		return 7;
	if (waitpid(mid, &mid_status, 0) != mid ||
		!WIFEXITED(mid_status) || WEXITSTATUS(mid_status))
		return 8;
	if (waitpid(child, &status, 0) != child)
		return 9;
	return WIFEXITED(status) && WEXITSTATUS(status) == 7 ? 0 : 10;
}

// without a subreaper an orphan goes to init
static int orphan_to_init(void){
	int fds[2];
	pid_t ppid=0;
	if(pipe(fds))return 1;
	if(!fork()){
		pid_t mid=getpid();
		if(!fork()){
			while(getppid()==mid)sleep_ms(5);
			ppid=getppid();
			(void)write(fds[1],&ppid,sizeof(ppid));
			_exit(0);
		}
		_exit(0);
	}
	if(read(fds[0],&ppid,sizeof(ppid))!=sizeof(ppid))return 2;
	return ppid==1?0:3;
}

static int no_new_privs_inherited(void){
	return prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)==1?0:3;
}

static int no_new_privs(void){
	if(prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=0)return 1;
	if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)||prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)!=1)return 2;
	return in_child(no_new_privs_inherited);
}

static int limits(void){
	struct rlimit l;
	int fd,count=0;
	if(getrlimit(RLIMIT_NOFILE,&l)||l.rlim_cur!=512||l.rlim_max!=512)return 1;
	l.rlim_cur=8;
	if(setrlimit(RLIMIT_NOFILE,&l))return 2;
	while((fd=open("/dev/null",O_RDONLY))>=0)count++;
	if(errno!=EMFILE||count>8)return 3;
	if(getrlimit(RLIMIT_CORE,&l)||l.rlim_cur!=RLIM_INFINITY)return 4;
	l.rlim_cur=l.rlim_max=0;
	if(setrlimit(RLIMIT_CORE,&l)||setuid(1000))return 5;
	// a user other than root lowers a hard limit but cannot raise it again
	l.rlim_cur=l.rlim_max=10;
	if(setrlimit(RLIMIT_CORE,&l)>=0||errno!=EPERM)return 6;
	return 0;
}

static pid_t root_pid;

// a user other than root may not signal root's processes
static int stranger_kill(void){
	if(setuid(1000))return 1;
	if(kill(root_pid,0)>=0||errno!=EPERM)return 2;
	if(kill(root_pid,SIGTERM)>=0||errno!=EPERM)return 3;
	if(kill(-1,0)>=0||errno!=EPERM)return 4;
	return kill(getpid(),0)?5:0;
}

static int peer_uid(void){
	struct sockaddr_un addr={.sun_family=AF_UNIX};
	socklen_t len=sizeof(struct ucred);
	struct ucred cred={0};
	int srv,conn,status;
	pid_t child;
	memcpy(addr.sun_path,"\0ktest-peercred",15);
	if((srv=socket(AF_UNIX,SOCK_STREAM,0))<0)return 1;
	if(bind(srv,(struct sockaddr*)&addr,offsetof(struct sockaddr_un,sun_path)+15)||listen(srv,1))return 2;
	child=fork();
	if(!child){
		int c;
		if(setgid(1001)||setuid(1000))_exit(1);
		c=socket(AF_UNIX,SOCK_STREAM,0);
		if(connect(c,(struct sockaddr*)&addr,offsetof(struct sockaddr_un,sun_path)+15))_exit(2);
		sleep_ms(200);
		_exit(0);
	}
	if((conn=accept(srv,NULL,NULL))<0)return 3;
	if(getsockopt(conn,SOL_SOCKET,SO_PEERCRED,&cred,&len))return 4;
	waitpid(child,&status,0);
	return cred.uid==1000&&cred.gid==1001&&cred.pid==child?0:5;
}

// a blocking signalfd read sleeps until the signal comes, and sees who sent it
static int signalfd_blocking(void){
	struct signalfd_siginfo info;
	sigset_t mask;
	pid_t me=getpid(),child;
	int fd;
	sigemptyset(&mask);
	sigaddset(&mask,SIGUSR2);
	sigprocmask(SIG_BLOCK,&mask,NULL);
	if((fd=signalfd(-1,&mask,SFD_CLOEXEC))<0)return 1;
	if(!(child=fork())){
		sleep_ms(100);
		_exit(kill(me,SIGUSR2)?1:0);
	}
	if(read(fd,&info,sizeof(info))!=sizeof(info)||info.ssi_signo!=SIGUSR2)return 2;
	if(info.ssi_pid!=(uint32_t)child||info.ssi_uid!=(uint32_t)getuid())return 3;
	waitpid(child,NULL,0);
	return 0;
}

// a timer set as far off as can be is far off, not due at once
static int timerfd_far(void){
	struct itimerspec spec={.it_value={10000000000LL,0}},left;
	uint64_t count;
	int fd=timerfd_create(CLOCK_MONOTONIC,TFD_NONBLOCK);
	if(fd<0||timerfd_settime(fd,0,&spec,NULL))return 1;
	if(read(fd,&count,sizeof(count))>=0||errno!=EAGAIN)return 2;
	if(timerfd_gettime(fd,&left)||left.it_value.tv_sec<1000000000LL)return 3;
	return 0;
}

// changing who it is drops the parent death signal, so who set it cannot have it sent there
static int pdeath_dropped(void){
	int sig=-1;
	if(prctl(PR_SET_PDEATHSIG,SIGUSR1))return 1;
	if(prctl(PR_GET_PDEATHSIG,&sig)||sig!=SIGUSR1)return 2;
	if(setuid(1000))return 3;
	if(prctl(PR_GET_PDEATHSIG,&sig)||sig)return 4;
	return 0;
}

#define DEATHS 40
#define PDEATH_INJECTED_EXIT 12

// more children than one batch hear of their parent ending, every one of them
static int pdeath_many_run(unsigned fail_after){
	pid_t mid,parent=getpid();
	int fds[2],status=0,gone=0,reaped=0;
	unsigned expected=MIN(fail_after,DEATHS);
	bool exhausted=false;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds))return 1;
	mid=fork();
	if(mid<0)return 1;
	if(!mid){
		bool injected=false;
		if(prctl(PR_SET_PDEATHSIG,SIGKILL)||getppid()!=parent)_exit(11);
		for(int i=0;i<DEATHS;i++){
			pid_t supervisor=getpid(),k;
			if((unsigned)i==fail_after){
				injected=true;
				printf("  pdeath-many: injected fork %d/%d: %s\n",
					i+1,DEATHS,strerror(EAGAIN));
				fflush(stdout);
				break;
			}
			k=fork();
			if(k<0){
				printf("  pdeath-many: real fork %d/%d: %s\n",i+1,DEATHS,
					strerror(errno));
				fflush(stdout);
				_exit(10);
			}
			if(!k){
				if(prctl(PR_SET_PDEATHSIG,SIGKILL)||getppid()!=supervisor)
					_exit(9);
				if(write(fds[1],"r",1)!=1)_exit(8);
				for(;;)pause();
			}
		}
		uint64_t end=now_ms()+5000;
		for(unsigned i=0;i<expected;i++){
			char c;
			uint64_t now=now_ms();
			if(now>=end||!readable(fds[0],(int)(end-now))||
				read(fds[0],&c,1)!=1)_exit(8);
		}
		_exit(injected?PDEATH_INJECTED_EXIT:0);
	}
	pid_t waited;
	do waited=waitpid(mid,&status,0);while(waited<0&&errno==EINTR);
	int expected_exit=fail_after<DEATHS?PDEATH_INJECTED_EXIT:0;
	bool supervisor_ok=waited==mid&&WIFEXITED(status)&&
		WEXITSTATUS(status)==expected_exit;
	if(!supervisor_ok)
		printf("  pdeath-many: supervisor status %#x, expected exit %d\n",
			status,expected_exit);
	uint64_t end=now_ms()+3000;
	test_wait_while(now_ms()<end){
		pid_t child=waitpid(-1,&status,WNOHANG);
		if(child>0){
			reaped++;
			if(WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL)gone++;
		}else if(!child)sleep_ms(10);
		else if(errno!=EINTR){
			exhausted=errno==ECHILD;
			break;
		}
	}
	if(!supervisor_ok)return 2;
	if (!(exhausted && reaped == (int)expected && gone == reaped))
		printf("  pdeath-many: exhausted=%d reaped=%d gone=%d expected=%u\n",
			exhausted, reaped, gone, expected);
	return exhausted&&reaped==(int)expected&&gone==reaped?0:3;
}

int ktest_pdeath_many(void){
	return pdeath_many_run(DEATHS);
}

int ktest_pdeath_many_fork_failure(void){
	return pdeath_many_run(2);
}

static int exec_pdeath_many(void){
	return exec_mode("--pdeath-many-probe");
}

static int exec_pdeath_many_fork_failure(void){
	return exec_mode("--pdeath-many-fork-failure");
}

#define ENDING_CHILDREN 64
#define ENDING_ROUNDS 16

/*
 * Children that end just as their parent does, more than one batch of them:
 * the parent's end is what ends them, as it closes the pipe they read. None
 * is reaped until the parent can be, so it cannot be waiting for that.
 */
int ktest_pdeath_ending(void){
	if(prctl(PR_SET_CHILD_SUBREAPER,1))return 1;
	for(int round=0;round<ENDING_ROUNDS;round++){
		int ready[2],hold[2],status=0;
		uint64_t end;
		pid_t mid,got;
		if(pipe(ready)||pipe(hold))return 2;
		mid=fork();
		if(mid<0)return 3;
		if(!mid){
			char c;
			for(int i=0;i<ENDING_CHILDREN;i++){
				pid_t k=fork();
				if(k<0)_exit(4);
				if(k)continue;
				close(hold[1]);
				if(prctl(PR_SET_PDEATHSIG,SIGKILL)||write(ready[1],"r",1)!=1)_exit(5);
				(void)read(hold[0],&c,1);
				_exit(0);
			}
			for(int i=0;i<ENDING_CHILDREN;i++)if(read(ready[0],&c,1)!=1)_exit(6);
			_exit(0);
		}
		close(ready[0]);
		close(ready[1]);
		close(hold[0]);
		close(hold[1]);
		end=now_ms()+5000;
		while(!(got=waitpid(mid,&status,WNOHANG))){
			if(now_ms()>=end){
				printf("  pdeath-ending: the parent of round %d has not ended\n",round);
				return 7;
			}
			sleep_ms(1);
		}
		if(got!=mid||!WIFEXITED(status)||WEXITSTATUS(status))return 8;
		while(waitpid(-1,&status,0)>0);
		if(errno!=ECHILD)return 9;
	}
	return 0;
}

static int exec_pdeath_ending(void){
	return exec_mode("--pdeath-ending");
}

// says over the pipe, once the first thread has had time to end, that it is alone
static void*left_running(void*arg){
	sleep_ms(200);
	if(write(*(int*)arg,"r",1)!=1)_exit(9);
	for(;;)pause();
	return NULL;
}

// what the first thread asked for before it ended still ends the threads after it
static int pdeath_leader_first(void){
	static int ready[2];
	int ids[2],status=0;
	uint64_t end;
	pid_t mid,child=0,got;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(ready)||pipe(ids))return 1;
	mid=fork();
	if(mid<0)return 2;
	if(!mid){
		char c;
		child=fork();
		if(child<0)_exit(3);
		if(!child){
			pthread_t t;
			if(prctl(PR_SET_PDEATHSIG,SIGKILL)||
				pthread_create(&t,NULL,left_running,&ready[1]))_exit(4);
			pthread_exit(NULL);
		}
		if(write(ids[1],&child,sizeof(child))!=sizeof(child))_exit(5);
		_exit(readable(ready[0],5000)&&read(ready[0],&c,1)==1?0:6);
	}
	if(read(ids[0],&child,sizeof(child))!=sizeof(child))return 7;
	if(waitpid(mid,&status,0)!=mid)return 8;
	if(!WIFEXITED(status)||WEXITSTATUS(status)){
		kill(child,SIGKILL);
		return 9;
	}
	end=now_ms()+3000;
	while(!(got=waitpid(child,&status,WNOHANG))){
		if(now_ms()>=end){
			kill(child,SIGKILL);
			waitpid(child,&status,0);
			return 10;
		}
		sleep_ms(10);
	}
	return got==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL?0:11;
}

#define GROUP_MEMBERS 300

/*
 * A group of many processes, sent SIGINT once: by a Ctrl-C at its terminal,
 * or by kill. The first of them ignores it and counts how the others end.
 */
static int group_signal(bool terminal){
	int ready[2],started[2],master=-1,slave=-1,status=0;
	pid_t leader;
	char c;
	if(pipe(ready)||pipe(started))return 1;
	if(terminal&&openpty(&master,&slave,NULL,NULL,NULL))return 2;
	leader=fork();
	if(leader<0)return 3;
	if(!leader){
		static pid_t members[GROUP_MEMBERS];
		int made=0,hit=0;
		uint64_t end;
		if(setsid()<0)_exit(4);
		if(terminal&&(ioctl(slave,TIOCSCTTY,0)||tcsetpgrp(slave,getpid())))_exit(5);
		for(;made<GROUP_MEMBERS;made++){
			if((members[made]=fork())<0)break;
			if(members[made])continue;
			if(write(ready[1],"r",1)!=1)_exit(6);
			for(;;)pause();
		}
		signal(SIGINT,SIG_IGN);
		for(int i=0;i<made;i++)if(read(ready[0],&c,1)!=1)break;
		if(made==GROUP_MEMBERS&&write(started[1],"s",1)==1){
			end=now_ms()+10000;
			while(hit<made&&now_ms()<end){
				pid_t got=waitpid(-1,&status,WNOHANG);
				if(got<0)break;
				if(!got)sleep_ms(5);
				else if(WIFSIGNALED(status)&&WTERMSIG(status)==SIGINT)hit++;
			}
		}
		if(hit!=GROUP_MEMBERS)printf("  group-signal: %d made, %d hit\n",made,hit);
		for(int i=0;i<made;i++)if(hit!=GROUP_MEMBERS)kill(members[i],SIGKILL);
		_exit(hit==GROUP_MEMBERS?0:7);
	}
	close(started[1]);
	if(read(started[0],&c,1)==1){
		if(terminal)(void)write(master,"\x03",1);
		else kill(-leader,SIGINT);
	}
	if(waitpid(leader,&status,0)!=leader||!WIFEXITED(status))return 8;
	return WEXITSTATUS(status);
}

#define FORK_CHAINS 8
#define FORK_ROUNDS 20

/*
 * Processes that each fork the next and end, all in one group: a signal to
 * the group reaches whichever there are and those being made, so that one is
 * enough to end them all. With ignoring they ignore the first signal and go
 * on, and kill is to return all the same.
 */
static int group_signal_forking(bool ignoring){
	if(prctl(PR_SET_CHILD_SUBREAPER,1))return 1;
	for(int round=0;round<FORK_ROUNDS;round++){
		uint64_t end;
		pid_t got;
		int late=0;
		pid_t leader=fork();
		if(leader<0)return 2;
		if(!leader){
			if(setpgid(0,0))_exit(3);
			if(ignoring)signal(SIGTERM,SIG_IGN);
			for(int i=0;i<FORK_CHAINS;i++)if(!fork())for(;;)if(fork())_exit(0);
			for(;;)pause();
		}
		(void)setpgid(leader,leader);
		sleep_ms(20+round);
		if(ignoring){
			int status=0;
			pid_t killer=fork();
			if(!killer)_exit(kill(-leader,SIGTERM)?1:0);
			end=now_ms()+5000;
			while(!(got=waitpid(killer,&status,WNOHANG))&&now_ms()<end)sleep_ms(1);
			if(kill(-leader,SIGKILL))return 6;
			if(killer<0||got!=killer||!WIFEXITED(status)||WEXITSTATUS(status)){
				printf("  group-signal: kill did not return in round %d\n",round);
				return 7;
			}
		}else if(kill(-leader,SIGTERM))return 4;
		end=now_ms()+3000;
		while((got=waitpid(-1,NULL,WNOHANG))>=0){
			if(!got&&now_ms()>=end){
				late++;
				kill(-leader,SIGKILL);
			}
			if(!got)sleep_ms(1);
			if(late>1000)break;
		}
		if(late){
			printf("  group-signal: some forked in round %d were missed\n",round);
			return 5;
		}
	}
	return 0;
}

int ktest_group_signal(const char*mode){
	if(!strcmp(mode,"fork"))return group_signal_forking(false);
	if(!strcmp(mode,"ignore"))return group_signal_forking(true);
	return group_signal(!strcmp(mode,"terminal"));
}

static int exec_group_signal(const char*mode){
	char*argv[]={"/bin/ktest","--group-signal",(char*)mode,NULL};
	char*envp[]={"PATH=/bin:/sbin",NULL};
	execve(argv[0],argv,envp);
	return 127;
}

static int exec_group_kill(void){
	return exec_group_signal("kill");
}

static int exec_group_terminal(void){
	return exec_group_signal("terminal");
}

static int exec_group_fork(void){
	return exec_group_signal("fork");
}

static int exec_group_ignore(void){
	return exec_group_signal("ignore");
}

static void*reads_sigchld(void*arg){
	struct signalfd_siginfo info;
	int fd;
	pid_t child;
	sleep_ms(200);
	if((fd=signalfd(-1,arg,SFD_CLOEXEC))<0)_exit(3);
	if(!(child=fork()))_exit(0);
	if(child<0)_exit(4);
	if(!readable(fd,3000))_exit(5);
	_exit(read(fd,&info,sizeof(info))==sizeof(info)&&info.ssi_signo==SIGCHLD&&
		info.ssi_pid==(uint32_t)child?0:6);
}

// a process whose first thread ended is still told of its children
static int sigchld_leader_first(void){
	static sigset_t mask;
	pthread_t t;
	sigemptyset(&mask);
	sigaddset(&mask,SIGCHLD);
	if(sigprocmask(SIG_BLOCK,&mask,NULL)||pthread_create(&t,NULL,reads_sigchld,&mask))return 2;
	pthread_exit(NULL);
}

// one whose saved id is still root is not another user's to set limits for
static int prlimit_privileged(void){
	struct rlimit l={64,64};
	int sync[2],status;
	pid_t victim;
	char c;
	if(pipe(sync))return 1;
	if(!(victim=fork())){
		// as a set-user-ID root program run by uid 1000 is
		if(setresuid(1000,0,0))_exit(1);
		(void)write(sync[1],"r",1);
		for(;;)pause();
	}
	if(read(sync[0],&c,1)!=1)return 2;
	if(!fork()){
		if(setuid(1000))_exit(1);
		_exit(prlimit(victim,RLIMIT_NOFILE,&l,NULL)>=0||errno!=EPERM?2:0);
	}
	wait(&status);
	kill(victim,SIGKILL);
	waitpid(victim,NULL,0);
	return WIFEXITED(status)&&!WEXITSTATUS(status)?0:3;
}

// root setting its effective ids aside keeps its saved ones, and takes root back
static int effective_aside(void){
	uid_t r,e,s;
	gid_t rg,eg,sg;
	if(setegid(1000)||seteuid(1000))return 1;
	if(getresuid(&r,&e,&s)||r!=0||e!=1000||s!=0)return 2;
	if(getresgid(&rg,&eg,&sg)||rg!=0||eg!=1000||sg!=0)return 3;
	if(seteuid(0)||setegid(0)||geteuid()||getegid())return 4;
	return 0;
}

// whether pid is gone altogether, not a zombie, which kill still finds
static bool vanishes(pid_t pid){
	uint64_t end=now_ms()+3000;
	while(!kill(pid,0)){
		if(now_ms()>=end)return false;
		sleep_ms(5);
	}
	return errno==ESRCH;
}

static volatile sig_atomic_t children_told;

static void child_told(int sig){
	(void)sig;
	children_told++;
}

// a wait of a parent that ignores SIGCHLD lasts until its last child ends, and gets none
static int autoreap_ignored(void){
	int hold[2];
	pid_t kids[8];
	char c;
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR||pipe(hold))return 1;
	for(unsigned i=0;i<ARRAY_SIZE(kids);i++){
		if((kids[i]=fork())<0)return 2;
		if(!kids[i]){
			sleep_ms(i*20);
			_exit(3);
		}
	}
	close(hold[1]);
	if(waitpid(-1,NULL,0)!=-1||errno!=ECHILD)return 3;
	// the last writer has gone, so this does not block
	struct pollfd ended={.fd=hold[0],.events=POLLIN};
	if(poll(&ended,1,0)!=1||read(hold[0],&c,1)!=0)return 4;
	for(unsigned i=0;i<ARRAY_SIZE(kids);i++)if(!vanishes(kids[i]))return 5;
	return 0;
}

// SA_NOCLDWAIT does the same, and the handler still hears of it
static int autoreap_nocldwait(void){
	struct sigaction action={.sa_handler=child_told,.sa_flags=SA_NOCLDWAIT|SA_RESTART};
	siginfo_t info;
	pid_t pid;
	int r;
	if(sigaction(SIGCHLD,&action,NULL))return 1;
	if((pid=fork())<0)return 2;
	if(!pid)_exit(3);
	do r=waitid(P_PID,(id_t)pid,&info,WEXITED);while(r<0&&errno==EINTR);
	if(r!=-1||errno!=ECHILD)return 3;
	if(!vanishes(pid))return 4;
	return children_told?0:5;
}

static void*outlives_leader(void*arg){
	(void)arg;
	sleep_ms(100);
	return NULL;
}

// a process whose first thread ended first is reaped with its last one
static int autoreap_leader_first(void){
	pid_t pid;
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR)return 1;
	if((pid=fork())<0)return 2;
	if(!pid){
		pthread_t t;
		if(pthread_create(&t,NULL,outlives_leader,NULL))_exit(4);
		pthread_exit(NULL);
	}
	if(waitpid(pid,NULL,0)!=-1||errno!=ECHILD)return 3;
	return vanishes(pid)?0:4;
}

static void*exec_from_thread(void*arg){
	char*args[]={"/bin/ktest","--exit-only",NULL};
	execv(args[0],args);
	// closed by an exec that worked
	(void)write(*(int*)arg,"x",1);
	return NULL;
}

// a process another thread than its first took over by exec
static int autoreap_thread_exec(void){
	static int fds[2];
	pid_t pid;
	char c;
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR||pipe2(fds,O_CLOEXEC))return 1;
	if((pid=fork())<0)return 2;
	if(!pid){
		pthread_t t;
		if(pthread_create(&t,NULL,exec_from_thread,&fds[1]))_exit(4);
		for(;;)pause();
	}
	close(fds[1]);
	if(read(fds[0],&c,1)!=0){
		kill(pid,SIGKILL);
		return 3;
	}
	if(waitpid(pid,NULL,0)!=-1||errno!=ECHILD)return 4;
	return vanishes(pid)?0:5;
}

// a zombie left by its parent to a reaper that ignores SIGCHLD
static int autoreap_orphan(void){
	int fds[2];
	pid_t mid,leaf=0;
	if(prctl(PR_SET_CHILD_SUBREAPER,1)||pipe(fds)||signal(SIGCHLD,SIG_IGN)==SIG_ERR)return 1;
	if((mid=fork())<0)return 2;
	if(!mid){
		siginfo_t info;
		if(signal(SIGCHLD,SIG_DFL)==SIG_ERR||(leaf=fork())<0)_exit(4);
		if(!leaf)_exit(3);
		if(waitid(P_PID,(id_t)leaf,&info,WEXITED|WNOWAIT)||kill(leaf,0))_exit(5);
		(void)write(fds[1],&leaf,sizeof(leaf));
		_exit(0);
	}
	close(fds[1]);
	if(read(fds[0],&leaf,sizeof(leaf))!=sizeof(leaf))return 3;
	return vanishes(mid)&&vanishes(leaf)?0:4;
}

// a parent that does not ask keeps them, and one that asks too late the ones already ended
static int autoreap_not_asked(void){
	siginfo_t info;
	int status=0;
	pid_t pid;
	if(signal(SIGCHLD,SIG_DFL)==SIG_ERR)return 1;
	if((pid=fork())<0)return 2;
	if(!pid)_exit(3);
	if(waitid(P_PID,(id_t)pid,&info,WEXITED|WNOWAIT))return 3;
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR)return 4;
	sleep_ms(50);
	if(waitpid(pid,&status,0)!=pid||!WIFEXITED(status)||WEXITSTATUS(status)!=3)return 5;
	if(signal(SIGCHLD,SIG_DFL)==SIG_ERR||(pid=fork())<0)return 6;
	if(!pid)_exit(7);
	return waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==7?0:7;
}

// many that end at once leave none behind
int ktest_autoreap_many(void){
	static pid_t kids[SIGCHLD_CHILDREN];
	if(signal(SIGCHLD,SIG_IGN)==SIG_ERR)return 1;
	for(unsigned i=0;i<ARRAY_SIZE(kids);i++){
		if((kids[i]=fork())<0)return 2;
		if(!kids[i])_exit(0);
	}
	if(waitpid(-1,NULL,0)!=-1||errno!=ECHILD)return 3;
	for(unsigned i=0;i<ARRAY_SIZE(kids);i++)if(!vanishes(kids[i]))return 4;
	return 0;
}

/*
 * A child that is stopped and continued twice, waited for with waitid and
 * with waitpid. With SA_NOCLDSTOP its parent gets no SIGCHLD that would end
 * those waits early, and still gets one when the child ends.
 */
static int child_stops(bool untold){
	struct sigaction action={.sa_handler=child_told,.sa_flags=untold?SA_NOCLDSTOP:0};
	uint64_t end;
	pid_t pid,got;
	int status=0,stops,r;
	children_told=0;
	if(sigaction(SIGCHLD,&action,NULL))return 1;
	if((pid=fork())<0)return 2;
	if(!pid)for(;;)pause();
	for(unsigned i=0;i<2;i++){
		siginfo_t info={0};
		if(kill(pid,SIGSTOP))return 3;
		if(i)while((got=waitpid(pid,&status,WUNTRACED))<0&&errno==EINTR&&!untold);
		else while((r=waitid(P_PID,(id_t)pid,&info,WSTOPPED))<0&&errno==EINTR&&!untold);
		if(i?got!=pid||!WIFSTOPPED(status):r||info.si_code!=CLD_STOPPED)return 4;
		if(kill(pid,SIGCONT))return 5;
		if(i)while((got=waitpid(pid,&status,WCONTINUED))<0&&errno==EINTR&&!untold);
		else while((r=waitid(P_PID,(id_t)pid,&info,WCONTINUED))<0&&errno==EINTR&&!untold);
		if(i?got!=pid||!WIFCONTINUED(status):r||info.si_code!=CLD_CONTINUED)return 6;
	}
	// one sent just after a wait saw the child comes within this
	sleep_ms(50);
	stops=children_told;
	if(untold?stops:!stops)return 7;
	if(kill(pid,SIGKILL))return 8;
	while((got=waitpid(pid,&status,0))<0&&errno==EINTR);
	if(got!=pid||!WIFSIGNALED(status))return 9;
	end=now_ms()+3000;
	while(children_told==stops&&now_ms()<end)sleep_ms(5);
	return children_told>stops?0:10;
}

static int child_stops_told(void){
	return child_stops(false);
}

static int child_stops_untold(void){
	return child_stops(true);
}

static void report(int r,const char*what){
	if(r)printf("  %s: failed at %d\n",what,r);
	check(!r,what);
}

void test_pdeath_many(void){
	report(in_child_within(exec_pdeath_many,30000),"every child of many hears of its parent ending");
	report(in_child_within(exec_pdeath_many_fork_failure,3000),
		"parent-death stress exits when a child fork fails");
	report(in_child_within(exec_pdeath_ending,120000),"a process ends though its many children end with it");
	report(in_child(pdeath_leader_first),"a process whose first thread ended hears of its parent ending");
	report(in_child(sigchld_leader_first),"and is sent SIGCHLD for its own children");
}

void test_pdeath_zombie(void){
	report(in_child(pdeath_zombie_status),
		"an orphaned zombie keeps its normal exit status");
}

void test_child_autoreap(void){
	report(in_child_within(autoreap_ignored,10000),"the children of a process that ignores SIGCHLD are not left for it");
	report(in_child_within(autoreap_nocldwait,10000),"nor those of one with SA_NOCLDWAIT, which still gets SIGCHLD");
	report(in_child_within(autoreap_leader_first,10000),"nor one whose first thread ended before the others");
	report(in_child_within(autoreap_thread_exec,10000),"nor one that another of its threads took over by exec");
	report(in_child_within(autoreap_orphan,10000),"nor a zombie handed to a reaper that ignores SIGCHLD");
	report(in_child_within(autoreap_not_asked,10000),"a child that ended before SIGCHLD was ignored is still waited for");
	report(in_child_within(exec_autoreap_many,60000),"hundreds that end at once leave no zombie");
	report(in_child_within(child_stops_told,20000),"a parent is sent SIGCHLD when a child stops");
	report(in_child_within(child_stops_untold,20000),"not with SA_NOCLDSTOP, which leaves waits for it as they are");
}

void test_procctl(void){
	char name[16]={0};
	printf("ktest: process control\n");
	test_eventfd();
	test_timerfd();
	test_signalfd();
	check(!prctl(PR_SET_NAME,"ktest-renamed")&&!prctl(PR_GET_NAME,name)&&!strcmp(name,"ktest-renamed"),"a process renames itself");
	check(!prctl(PR_SET_NAME,"bad\nname")&&!prctl(PR_GET_NAME,name)&&!strcmp(name,"bad\nname"),
		"a process name accepts control characters like Linux");
	{
		static char status[4096];
		memset(status,0,sizeof(status));
		int fd=open("/proc/self/status",O_RDONLY);
		ssize_t n=fd>=0?read(fd,status,sizeof(status)-1):-1;
		if(fd>=0)close(fd);
		if(n>0)status[n]=0;
		check(n>0&&strstr(status,"Name:\tbad\\nname\n")&&
			!strstr(status,"Name:\tbad\nname\n"),
			"a prctl control name stays one escaped status line");
	}
	check(!exec_name_status(),"an exec-derived control name stays one escaped status line");
	prctl(PR_SET_NAME,"ktest");
	report(in_child(subreaper),"a subreaper takes in the orphans below it");
	report(in_child(pdeath),"a process hears of its parent ending");
	report(in_child(orphan_to_init),"an orphan goes to init otherwise");
	report(in_child(no_new_privs),"no new privileges is set for good, and inherited");
	report(in_child(limits),"resource limits are kept, and the descriptor one holds");
	root_pid=getpid();
	report(in_child(stranger_kill),"a user may not signal another's processes");
	check(!kill(1,SIGKILL)&&!kill(1,SIGSTOP)&&!kill(1,0),"init takes no SIGKILL or SIGSTOP, and lives on");
	report(in_child(peer_uid),"AF_UNIX peers are who they are");
	report(in_child(signalfd_blocking),"a blocking signalfd read waits for the signal, and says who sent it");
	report(in_child_within(exec_fork_large_mapping,60000),"fork costs what is mapped, not what is reserved");
	report(in_child_within(exec_reaped_on_sigchld,150000),"every child that ends can be reaped when its SIGCHLD comes");
	test_child_autoreap();
	report(in_child(exec_dumpable),"an ordinary exec resets dumpability");
	report(in_child(exec_dumpable_nnp),"an exec resets dumpability under no new privileges too");
	report(in_child(exec_dumpable_ids),"an exec after a change of ids leaves a dumpable process");
	report(in_child(exec_dumpable_split_uid),"an exec with a real user id unlike the effective one leaves a nondumpable process");
	report(in_child(exec_dumpable_split_gid),"an exec with a real group id unlike the effective one leaves a nondumpable process");
	report(in_child(timerfd_far),"a timer set very far off stays far off");
	report(in_child(pdeath_dropped),"a process that changes who it is forgets its parent death signal");
	test_pdeath_many();
	report(in_child_within(exec_group_kill,60000),"kill reaches every process of a group of hundreds");
	report(in_child_within(exec_group_terminal,60000),"and so does a Ctrl-C at its terminal");
	report(in_child_within(exec_group_fork,120000),"a signal to a group reaches those it is forking");
	report(in_child_within(exec_group_ignore,180000),"kill returns from a group that ignores it and forks on");
	report(in_child(prlimit_privileged),"a process made root by its saved id is not another user's to limit");
	report(in_child(effective_aside),"seteuid and setegid leave the saved ids, so root comes back");
}
