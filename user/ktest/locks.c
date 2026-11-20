/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Advisory file locks: flock(2), the traditional process owned record locks
 * and the open file description record locks. The cases run against tmpfs,
 * where an inode keeps one identity across opens.
 */

#include<tests/wait.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/file.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);
extern char**environ;

#define CHECK(_condition,_message) ktest_check((_condition),(_message))

struct lock_result{
	int rc;
	int error;
	struct flock fl;
};

static void make_path(char*path,size_t size,const char*name){
	snprintf(path,size,"/tmp/ktest-lock-%s-%d",name,(int)getpid());
	unlink(path);
}

static int open_lock_file(const char*path){
	return open(path,O_RDWR|O_CREAT|O_CLOEXEC,0600);
}

static void setup_lock(struct flock*fl,int type,off_t start,off_t length){
	memset(fl,0,sizeof(*fl));
	fl->l_type=(int16_t)type;
	fl->l_whence=SEEK_SET;
	fl->l_start=start;
	fl->l_len=length;
}

static bool write_all(int fd,const void*data,size_t size){
	const char*bytes=data;
	while(size){
		ssize_t written=write(fd,bytes,size);
		if(written<0&&errno==EINTR)continue;
		if(written<=0)return false;
		bytes+=written;
		size-=(size_t)written;
	}
	return true;
}

static bool read_all(int fd,void*data,size_t size){
	char*bytes=data;
	while(size){
		ssize_t got=read(fd,bytes,size);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)return false;
		bytes+=got;
		size-=(size_t)got;
	}
	return true;
}

/* Run one fcntl lock call in a process of its own, then report what it saw. */
static bool child_lock_call(
	const char*path,int command,const struct flock*request,
	struct lock_result*result
){
	int fds[2],status;
	pid_t child;
	ssize_t got;
	if(pipe(fds)<0)return false;
	fflush(stdout),fflush(stderr);
	if((child=fork())<0){
		close(fds[0]);close(fds[1]);
		return false;
	}
	if(child==0){
		struct lock_result report={0};
		int fd;
		close(fds[0]);
		fd=open(path,O_RDWR|O_CLOEXEC);
		report.fl=*request;
		errno=0;
		report.rc=fd<0?-1:fcntl(fd,command,&report.fl);
		report.error=errno;
		if(fd>=0)close(fd);
		if(!write_all(fds[1],&report,sizeof(report)))_exit(2);
		_exit(0);
	}
	close(fds[1]);
	got=read(fds[0],result,sizeof(*result));
	close(fds[0]);
	if(waitpid(child,&status,0)!=child)return false;
	return got==(ssize_t)sizeof(*result)&&WIFEXITED(status)&&
		WEXITSTATUS(status)==0;
}

static bool child_getlk(
	const char*path,int command,int type,off_t start,off_t length,
	struct lock_result*result
){
	struct flock request;
	setup_lock(&request,type,start,length);
	return child_lock_call(path,command,&request,result);
}

static bool wait_for_flock(int fd,int operation,unsigned attempts){
	for(unsigned i=0;i<attempts;i++){
		if(flock(fd,operation)==0)return true;
		if(errno!=EWOULDBLOCK&&errno!=EAGAIN)return false;
		struct timespec pause={.tv_nsec=20000000};
		nanosleep(&pause,NULL);
	}
	return false;
}

static void test_flock_modes(void){
	char path[128];
	int first,second;
	make_path(path,sizeof(path),"flock-modes");
	first=open_lock_file(path);
	second=open_lock_file(path);
	CHECK(first>=0&&second>=0,"flock opens two descriptions");
	if(first<0||second<0)goto done;
	CHECK(flock(first,LOCK_SH)==0,"flock takes a shared lock");
	CHECK(flock(second,LOCK_SH|LOCK_NB)==0,
		"a second shared flock is compatible");
	CHECK(flock(second,LOCK_UN)==0,"flock unlocks without a lock held");
	CHECK(flock(second,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"an exclusive flock conflicts with a shared one");
	CHECK(flock(second,LOCK_SH|LOCK_NB)==0,
		"a shared flock joins a shared one");
	CHECK(flock(second,LOCK_UN)==0,"flock releases the second shared lock");
	CHECK(flock(first,LOCK_EX|LOCK_NB)==0,"flock upgrades to exclusive");
	CHECK(flock(first,LOCK_EX|LOCK_NB)==0,
		"a repeated flock on one description is a no-op");
	CHECK(flock(second,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"an exclusive lock blocks another description");
	CHECK(flock(second,LOCK_SH|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"a shared lock blocks on an exclusive one");
	CHECK(flock(first,LOCK_SH)==0,"flock downgrades to shared");
	CHECK(flock(second,LOCK_SH|LOCK_NB)==0,
		"the downgrade lets another shared flock in");
	CHECK(flock(second,LOCK_UN)==0&&flock(first,LOCK_UN)==0,
		"flock releases both shared locks");
done:
	if(first>=0)close(first);
	if(second>=0)close(second);
	unlink(path);
}

static void test_flock_errors(void){
	char path[128];
	int fd;
	make_path(path,sizeof(path),"flock-errors");
	fd=open_lock_file(path);
	CHECK(fd>=0,"the flock error fixture opens");
	if(fd>=0){
		CHECK(flock(fd,LOCK_SH|LOCK_EX)<0&&errno==EINVAL,
			"flock rejects two modes at once");
		CHECK(flock(fd,0x100)<0&&errno==EINVAL,
			"flock rejects unknown operation bits");
		CHECK(flock(-1,LOCK_EX)<0&&errno==EBADF,
			"flock rejects a closed descriptor");
		CHECK(flock(fd,LOCK_UN|LOCK_NB)==0,
			"flock accepts LOCK_NB with LOCK_UN");
		close(fd);
	}
	unlink(path);
}

static void test_flock_dup(void){
	char path[128];
	int fd,duplicate,other,status;
	pid_t child;
	make_path(path,sizeof(path),"flock-dup");
	fd=open_lock_file(path);
	other=open_lock_file(path);
	duplicate=fd>=0?dup(fd):-1;
	CHECK(fd>=0&&other>=0&&duplicate>=0,
		"the flock dup fixture opens");
	if(fd<0||other<0||duplicate<0)goto done;
	CHECK(flock(fd,LOCK_EX)==0,"the flock dup fixture locks");
	CHECK(flock(other,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"an independent description sees the lock");
	close(fd),fd=-1;
	CHECK(flock(other,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"a dup keeps the lock after the original close");
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the flock dup holder");
	if(child==0){
		int ok=flock(duplicate,LOCK_EX|LOCK_NB)==0;
		close(duplicate);
		_exit(ok?0:1);
	}
	if(child>0){
		CHECK(waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"a forked child shares the description lock");
	}
	CHECK(flock(other,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
		"the parent still holds the shared description lock");
	close(duplicate),duplicate=-1;
	CHECK(wait_for_flock(other,LOCK_EX|LOCK_NB,100),
		"the last descriptor close releases a dup lock");
done:
	if(fd>=0)close(fd);
	if(duplicate>=0)close(duplicate);
	if(other>=0)close(other);
	unlink(path);
}

static void test_flock_kill(void){
	char path[128],token;
	int fd,pipefd[2]={-1,-1},status;
	pid_t child;
	make_path(path,sizeof(path),"flock-kill");
	fd=open_lock_file(path);
	CHECK(fd>=0&&pipe(pipefd)==0,"the flock kill fixture opens");
	if(fd<0||pipefd[0]<0)goto done;
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the flock holder to kill");
	if(child==0){
		int held;
		close(pipefd[0]);
		held=open(path,O_RDWR|O_CLOEXEC);
		if(held<0||flock(held,LOCK_EX)<0)_exit(2);
		if(write(pipefd[1],"R",1)!=1)_exit(3);
		for(;;)pause();
	}
	if(child>0){
		close(pipefd[1]),pipefd[1]=-1;
		CHECK(read(pipefd[0],&token,1)==1,
			"the flock holder reports readiness");
		CHECK(flock(fd,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK,
			"the killed child's lock is still held");
		CHECK(kill(child,SIGKILL)==0,"kill the flock holder");
		CHECK(waitpid(child,&status,0)==child,
			"reap the killed flock holder");
		CHECK(wait_for_flock(fd,LOCK_EX|LOCK_NB,100),
			"killing a flock holder releases its lock");
		CHECK(flock(fd,LOCK_UN)==0,"release the reacquired flock");
	}
done:
	if(fd>=0)close(fd);
	if(pipefd[0]>=0)close(pipefd[0]);
	if(pipefd[1]>=0)close(pipefd[1]);
	unlink(path);
}

static void silent_signal(int signal){
	(void)signal;
}

static void test_flock_eintr(void){
	char path[128];
	struct sigaction action={0},previous={0};
	int fd,ready[2]={-1,-1},result[2]={-1,-1},status;
	pid_t child;
	bool handler_set=false;
	make_path(path,sizeof(path),"flock-eintr");
	fd=open_lock_file(path);
	action.sa_handler=silent_signal;
	CHECK(fd>=0&&pipe(ready)==0&&pipe(result)==0&&
		sigaction(SIGUSR1,&action,&previous)==0,
		"the flock interrupt fixture opens");
	handler_set=true;
	if(fd<0||ready[0]<0||result[0]<0)goto done;
	CHECK(flock(fd,LOCK_EX)==0,"hold the flock for the interrupt test");
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the interrupted flock waiter");
	if(child==0){
		struct lock_result report={0};
		int held;
		close(ready[0]);close(result[0]);
		held=open(path,O_RDWR|O_CLOEXEC);
		if(held<0)_exit(2);
		if(write(ready[1],"R",1)!=1)_exit(3);
		errno=0;
		report.rc=flock(held,LOCK_EX);
		report.error=errno;
		close(held);
		if(!write_all(result[1],&report,sizeof(report)))_exit(4);
		_exit(0);
	}
	if(child>0){
		struct lock_result report={0};
		char token;
		struct timespec pause={.tv_nsec=100000000};
		close(ready[1]),ready[1]=-1;
		close(result[1]),result[1]=-1;
		CHECK(read(ready[0],&token,1)==1,
			"the interrupted waiter reports readiness");
		nanosleep(&pause,NULL);
		CHECK(kill(child,SIGUSR1)==0,"signal the blocked flock waiter");
		CHECK(read_all(result[0],&report,sizeof(report))&&
			report.rc<0&&report.error==EINTR,
			"a signal interrupts a blocked flock with EINTR");
		CHECK(waitpid(child,&status,0)==child,
			"reap the interrupted flock waiter");
		CHECK(flock(fd,LOCK_UN)==0,"release the interrupt test lock");
	}
done:
	if(handler_set)(void)sigaction(SIGUSR1,&previous,NULL);
	if(fd>=0)close(fd);
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(result[0]>=0)close(result[0]);
	if(result[1]>=0)close(result[1]);
	unlink(path);
}

static void test_posix_ranges(void){
	char path[128];
	struct flock request;
	struct lock_result result;
	int fd,extra;
	make_path(path,sizeof(path),"posix-ranges");
	fd=open_lock_file(path);
	CHECK(fd>=0,"the POSIX range fixture opens");
	if(fd<0)goto done;
	setup_lock(&request,F_WRLCK,0,10);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"POSIX locks a write range");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,5,1,&result)&&
		result.rc==0&&result.fl.l_type==F_WRLCK&&
		result.fl.l_start==0&&result.fl.l_len==10&&
		result.fl.l_pid==getpid(),
		"F_GETLK reports the blocking write range and its owner");
	CHECK(fcntl(fd,F_GETLK,&request)==0&&request.l_type==F_UNLCK,
		"F_GETLK ignores the caller's own lock");
	setup_lock(&request,F_WRLCK,5,1);
	CHECK(child_lock_call(path,F_SETLK,&request,&result)&&
		result.rc<0&&result.error==EAGAIN,
		"a conflicting non-blocking POSIX lock fails with EAGAIN");
	setup_lock(&request,F_UNLCK,3,4);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"POSIX unlocks the middle range");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,0,3,&result)&&
		result.fl.l_type==F_WRLCK&&result.fl.l_start==0&&
		result.fl.l_len==3,
		"unlocking the middle keeps the left fragment");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,3,4,&result)&&
		result.fl.l_type==F_UNLCK,
		"the unlocked middle is visible as a hole");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,7,3,&result)&&
		result.fl.l_type==F_WRLCK&&result.fl.l_start==7&&
		result.fl.l_len==3,
		"unlocking the middle keeps the right fragment");
	setup_lock(&request,F_RDLCK,0,10);
	CHECK(fcntl(fd,F_SETLK,&request)==0,
		"a read lock replaces the caller's split write locks");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,0,10,&result)&&
		result.fl.l_type==F_RDLCK&&result.fl.l_start==0&&
		result.fl.l_len==10,
		"the replacement covers the whole range as a read lock");
	setup_lock(&request,F_WRLCK,0,10);
	CHECK(child_lock_call(path,F_SETLK,&request,&result)&&
		result.rc<0&&result.error==EAGAIN,
		"a write lock conflicts with the shared read lock");
	setup_lock(&request,F_RDLCK,0,10);
	CHECK(child_lock_call(path,F_SETLK,&request,&result)&&result.rc==0,
		"a second reader joins the shared range");
	setup_lock(&request,F_WRLCK,50,0);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"POSIX locks from an offset to EOF");
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,1000,1,&result)&&
		result.fl.l_type==F_WRLCK&&result.fl.l_start==50&&
		result.fl.l_len==0,
		"a zero length lock reports its extent to EOF");
	setup_lock(&request,F_UNLCK,0,0);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"POSIX unlocks the read range");
	setup_lock(&request,F_UNLCK,50,0);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"POSIX unlocks the EOF range");
	setup_lock(&request,F_WRLCK,40,10);
	CHECK(fcntl(fd,F_SETLK,&request)==0,
		"POSIX locks a range before the any-close test");
	extra=open(path,O_RDWR|O_CLOEXEC);
	CHECK(extra>=0,"open a second descriptor to the same inode");
	if(extra>=0)close(extra);
	CHECK(child_getlk(path,F_GETLK,F_WRLCK,40,10,&result)&&
		result.fl.l_type==F_UNLCK,
		"closing any descriptor releases every POSIX lock on the inode");
done:
	if(fd>=0)close(fd);
	unlink(path);
}

static void test_posix_blocking(void){
	char path[128],token;
	struct flock request;
	struct lock_result report={0};
	int fd,ready[2]={-1,-1},done_pipe[2]={-1,-1},status;
	pid_t child;
	make_path(path,sizeof(path),"posix-blocking");
	fd=open_lock_file(path);
	CHECK(fd>=0&&pipe(ready)==0&&pipe(done_pipe)==0,
		"the blocking POSIX fixture opens");
	if(fd<0||ready[0]<0||done_pipe[0]<0)goto done;
	setup_lock(&request,F_WRLCK,60,10);
	CHECK(fcntl(fd,F_SETLK,&request)==0,"hold the blocking POSIX range");
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the blocking POSIX waiter");
	if(child==0){
		int held;
		close(ready[0]);close(done_pipe[0]);
		held=open(path,O_RDWR|O_CLOEXEC);
		if(held<0)_exit(2);
		if(write(ready[1],"R",1)!=1)_exit(3);
		setup_lock(&request,F_WRLCK,60,10);
		report.fl=request;
		errno=0;
		report.rc=fcntl(held,F_SETLKW,&report.fl);
		report.error=errno;
		close(held);
		if(!write_all(done_pipe[1],&report,sizeof(report)))_exit(4);
		_exit(0);
	}
	if(child>0){
		struct pollfd ready_poll;
		close(ready[1]),ready[1]=-1;
		close(done_pipe[1]),done_pipe[1]=-1;
		CHECK(read(ready[0],&token,1)==1,
			"the blocking POSIX waiter reports readiness");
		ready_poll=(struct pollfd){.fd=done_pipe[0],.events=POLLIN};
		CHECK(test_wait_poll(&ready_poll,1,200)==0,
			"the blocking POSIX waiter does not take a held range");
		setup_lock(&request,F_UNLCK,60,10);
		CHECK(fcntl(fd,F_SETLK,&request)==0,
			"release the range the waiter wants");
		CHECK(test_wait_poll(&ready_poll,1,5000)==1&&
			(read_all(done_pipe[0],&report,sizeof(report)))&&
			report.rc==0,
			"unlocking wakes the blocking POSIX waiter");
		CHECK(waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"the blocking POSIX waiter exits cleanly");
	}
done:
	if(fd>=0)close(fd);
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(done_pipe[0]>=0)close(done_pipe[0]);
	if(done_pipe[1]>=0)close(done_pipe[1]);
	unlink(path);
}

static pid_t watch_dog(unsigned seconds){
	pid_t child=fork();
	if(child==0){
		struct timespec wait={.tv_sec=seconds};
		nanosleep(&wait,NULL);
		kill(getppid(),SIGALRM);
		_exit(0);
	}
	return child;
}

static void test_posix_deadlock(void){
	char first[128],second[128],token;
	struct sigaction action={0},previous={0};
	struct flock request;
	struct lock_result report={0};
	struct pollfd pollfd;
	int first_fd,second_fd,to_child[2]={-1,-1},to_parent[2]={-1,-1},status;
	pid_t child,watch=0;
	bool handler_set=false;
	make_path(first,sizeof(first),"deadlock-a");
	make_path(second,sizeof(second),"deadlock-b");
	first_fd=open_lock_file(first);
	second_fd=open_lock_file(second);
	action.sa_handler=silent_signal;
	CHECK(first_fd>=0&&second_fd>=0&&pipe(to_child)==0&&
		pipe(to_parent)==0&&sigaction(SIGALRM,&action,&previous)==0,
		"the deadlock fixture opens");
	handler_set=true;
	if(first_fd<0||second_fd<0||to_child[0]<0||to_parent[0]<0)goto done;
	setup_lock(&request,F_WRLCK,0,1);
	CHECK(fcntl(first_fd,F_SETLK,&request)==0,
		"the parent holds the first deadlock range");
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the deadlock peer");
	if(child==0){
		int held;
		close(to_child[1]);close(to_parent[0]);
		held=open(second,O_RDWR|O_CLOEXEC);
		if(held<0)_exit(2);
		setup_lock(&request,F_WRLCK,0,1);
		if(fcntl(held,F_SETLK,&request)<0)_exit(3);
		if(write(to_parent[1],"B",1)!=1)_exit(4);
		if(read(to_child[0],&token,1)!=1)_exit(5);
		setup_lock(&request,F_WRLCK,0,1);
		report.fl=request;
		errno=0;
		report.rc=fcntl(first_fd,F_SETLKW,&report.fl);
		report.error=errno;
		if(!write_all(to_parent[1],&report,sizeof(report)))_exit(6);
		setup_lock(&request,F_UNLCK,0,1);
		(void)fcntl(held,F_SETLK,&request);
		_exit(0);
	}
	if(child>0){
		bool signalled;
		close(to_child[0]),to_child[0]=-1;
		close(to_parent[1]),to_parent[1]=-1;
		CHECK(read(to_parent[0],&token,1)==1&&token=='B',
			"the deadlock peer holds the second range");
		signalled=write_all(to_child[1],"A",1);
		CHECK(signalled,"tell the deadlock peer to request the first range");
		if(!signalled){
			kill(child,SIGKILL);
			waitpid(child,&status,0);
			goto done;
		}
		struct timespec settle={.tv_nsec=100000000};
		nanosleep(&settle,NULL);
		watch=watch_dog(10);
		setup_lock(&request,F_WRLCK,0,1);
		errno=0;
		int parent_rc=fcntl(second_fd,F_SETLKW,&request);
		int parent_error=errno;
		if(watch>0){
			kill(watch,SIGKILL);
			waitpid(watch,&status,0);
			watch=0;
		}
		if(parent_rc<0&&parent_error==EDEADLK){
			setup_lock(&request,F_UNLCK,0,1);
			(void)fcntl(first_fd,F_SETLK,&request);
		}
		pollfd=(struct pollfd){.fd=to_parent[0],.events=POLLIN};
		bool reported=test_wait_poll(&pollfd,1,5000)==1&&
			read_all(to_parent[0],&report,sizeof(report));
		CHECK(reported,
			"the deadlock peer reports its result");
		CHECK(reported&&((parent_rc<0&&parent_error==EDEADLK&&report.rc==0)||
			(parent_rc==0&&report.rc<0&&report.error==EDEADLK)),
			"exactly one POSIX waiter gets EDEADLK");
		setup_lock(&request,F_UNLCK,0,1);
		(void)fcntl(first_fd,F_SETLK,&request);
		(void)fcntl(second_fd,F_SETLK,&request);
		if(!reported)kill(child,SIGKILL);
		CHECK(waitpid(child,&status,0)==child,
			"reap the deadlock peer");
	}
done:
	if(handler_set)(void)sigaction(SIGALRM,&previous,NULL);
	if(watch>0){kill(watch,SIGKILL);waitpid(watch,&status,0);}
	if(first_fd>=0)close(first_fd);
	if(second_fd>=0)close(second_fd);
	if(to_child[0]>=0)close(to_child[0]);
	if(to_child[1]>=0)close(to_child[1]);
	if(to_parent[0]>=0)close(to_parent[0]);
	if(to_parent[1]>=0)close(to_parent[1]);
	unlink(first),unlink(second);
}

static void test_ofd_locks(void){
	char path[128];
	struct flock request;
	struct lock_result result;
	int first,second;
	make_path(path,sizeof(path),"ofd");
	first=open_lock_file(path);
	second=open_lock_file(path);
	CHECK(first>=0&&second>=0,"the OFD fixture opens");
	if(first<0||second<0)goto done;
	setup_lock(&request,F_WRLCK,0,10);
	CHECK(fcntl(first,F_OFD_SETLK,&request)==0,
		"an OFD lock is taken on the first description");
	setup_lock(&request,F_WRLCK,5,1);
	CHECK(fcntl(second,F_OFD_SETLK,&request)<0&&errno==EAGAIN,
		"a second description conflicts with an OFD lock");
	setup_lock(&request,F_WRLCK,5,1);
	CHECK(fcntl(second,F_OFD_GETLK,&request)==0&&
		request.l_type==F_WRLCK&&request.l_start==0&&
		request.l_len==10&&request.l_pid==-1,
		"F_OFD_GETLK reports the range without a process owner");
	setup_lock(&request,F_WRLCK,5,1);
	CHECK(fcntl(first,F_OFD_GETLK,&request)==0&&
		request.l_type==F_UNLCK,
		"F_OFD_GETLK ignores the same description");
	setup_lock(&request,F_UNLCK,3,4);
	CHECK(fcntl(first,F_OFD_SETLK,&request)==0,
		"an OFD unlock splits the locked range");
	CHECK(child_getlk(path,F_OFD_GETLK,F_WRLCK,0,3,&result)&&
		result.fl.l_type==F_WRLCK&&result.fl.l_start==0&&
		result.fl.l_len==3,
		"the OFD left fragment survives the split");
	CHECK(child_getlk(path,F_OFD_GETLK,F_WRLCK,3,4,&result)&&
		result.fl.l_type==F_UNLCK,
		"the OFD hole is visible");
	CHECK(child_getlk(path,F_OFD_GETLK,F_WRLCK,7,3,&result)&&
		result.fl.l_type==F_WRLCK&&result.fl.l_start==7&&
		result.fl.l_len==3,
		"the OFD right fragment survives the split");
	setup_lock(&request,F_UNLCK,0,10);
	CHECK(fcntl(first,F_OFD_SETLK,&request)==0,
		"release the remaining OFD ranges");
done:
	if(first>=0)close(first);
	if(second>=0)close(second);
	unlink(path);
}

static void test_ofd_shared_description(void){
	char path[128];
	struct flock request;
	int fd,other,status;
	pid_t child;
	make_path(path,sizeof(path),"ofd-fork");
	fd=open_lock_file(path);
	other=open_lock_file(path);
	CHECK(fd>=0&&other>=0,"the OFD fork fixture opens");
	if(fd<0||other<0)goto done;
	setup_lock(&request,F_WRLCK,0,10);
	CHECK(fcntl(fd,F_OFD_SETLK,&request)==0,"the OFD fork fixture locks");
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork an OFD description holder");
	if(child==0){
		int ok=fcntl(fd,F_OFD_SETLK,&request)==0;
		close(fd);
		_exit(ok?0:1);
	}
	if(child>0){
		CHECK(waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			WEXITSTATUS(status)==0,
			"an OFD lock belongs to the shared description across fork");
		setup_lock(&request,F_WRLCK,0,10);
		CHECK(fcntl(other,F_OFD_SETLK,&request)<0&&errno==EAGAIN,
			"the parent descriptor still holds the OFD lock");
		close(fd),fd=-1;
	}
done:
	if(fd>=0)close(fd);
	if(other>=0)close(other);
	unlink(path);
}

static void test_lock_independence(void){
	char path[128];
	struct flock request;
	int fd,other,third;
	make_path(path,sizeof(path),"independent");
	fd=open_lock_file(path);
	other=open_lock_file(path);
	third=open_lock_file(path);
	CHECK(fd>=0&&other>=0&&third>=0,"the lock independence fixture opens");
	if(fd<0||other<0||third<0)goto done;
	CHECK(flock(fd,LOCK_EX)==0,"hold a flock for the independence test");
	setup_lock(&request,F_WRLCK,0,1);
	CHECK(fcntl(other,F_SETLK,&request)==0,
		"a POSIX lock does not conflict with flock");
	setup_lock(&request,F_UNLCK,0,1);
	CHECK(fcntl(other,F_SETLK,&request)==0,
		"release the independent POSIX lock");
	setup_lock(&request,F_WRLCK,0,1);
	CHECK(fcntl(third,F_OFD_SETLK,&request)==0,
		"an OFD lock does not conflict with flock");
	setup_lock(&request,F_UNLCK,0,1);
	CHECK(fcntl(third,F_OFD_SETLK,&request)==0,
		"release the independent OFD lock");
	setup_lock(&request,F_WRLCK,0,1);
	CHECK(fcntl(other,F_SETLK,&request)==0,
		"hold a POSIX lock for the OFD conflict test");
	setup_lock(&request,F_WRLCK,0,1);
	CHECK(fcntl(third,F_OFD_SETLK,&request)<0&&errno==EAGAIN,
		"POSIX and OFD locks conflict for setting");
	setup_lock(&request,F_UNLCK,0,1);
	CHECK(fcntl(other,F_SETLK,&request)==0,
		"release the POSIX lock after the OFD conflict test");
	CHECK(flock(fd,LOCK_UN)==0,"release the independence flock");
done:
	if(fd>=0)close(fd);
	if(other>=0)close(other);
	if(third>=0)close(third);
	unlink(path);
}

static void test_posix_exec(void){
	char path[128],token;
	struct flock request;
	int fd,status_pipe[2]={-1,-1},ack[2]={-1,-1},status;
	pid_t child;
	make_path(path,sizeof(path),"posix-exec");
	fd=open_lock_file(path);
	CHECK(fd>=0&&pipe(status_pipe)==0&&pipe(ack)==0,
		"the POSIX exec fixture opens");
	if(fd<0||status_pipe[0]<0||ack[0]<0)goto done;
	fflush(stdout),fflush(stderr);
	child=fork();
	CHECK(child>=0,"fork the POSIX exec holder");
	if(child==0){
		int held;
		close(status_pipe[0]);
		close(ack[1]);
		close(fd); /* a CLOEXEC close would drop the POSIX lock at exec */
		held=open(path,O_RDWR); /* deliberately inherited across exec */
		if(held<0)_exit(2);
		if(fcntl(held,F_SETFD,0)<0)_exit(3);
		setup_lock(&request,F_WRLCK,0,10);
		if(fcntl(held,F_SETLK,&request)<0)_exit(4);
		if(fcntl(status_pipe[1],F_SETFD,FD_CLOEXEC)<0)_exit(5);
		if(write(status_pipe[1],"X",1)!=1)_exit(5);
		if(read(ack[0],&token,1)!=1)_exit(6);
		char*const argv[]={"ktest","--lock-exec-probe",NULL};
		execve("/bin/ktest",argv,environ);
		if(write(status_pipe[1],"F",1)!=1)_exit(6);
		_exit(7);
	}
	if(child>0){
		close(status_pipe[1]),status_pipe[1]=-1;
		close(ack[0]),ack[0]=-1;
		CHECK(read(status_pipe[0],&token,1)==1&&token=='X',
			"the exec holder sets its lock before exec");
		setup_lock(&request,F_WRLCK,5,1);
		int before_rc=fcntl(fd,F_SETLK,&request);
		int before_error=errno;
		CHECK(before_rc<0&&before_error==EAGAIN,
			"the exec holder's POSIX lock blocks before exec");
		CHECK(write_all(ack[1],"A",1),"release the exec holder");
		CHECK(read(status_pipe[0],&token,1)==0,
			"the exec holder replaced its image");
		setup_lock(&request,F_WRLCK,5,1);
		CHECK(fcntl(fd,F_SETLK,&request)<0&&errno==EAGAIN,
			"a POSIX lock survives execve");
		CHECK(kill(child,SIGKILL)==0,"kill the exec lock holder");
		CHECK(waitpid(child,&status,0)==child,
			"reap the exec lock holder");
		setup_lock(&request,F_WRLCK,5,1);
		CHECK(fcntl(fd,F_SETLK,&request)==0,
			"killing the exec holder releases its POSIX lock");
		setup_lock(&request,F_UNLCK,0,10);
		CHECK(fcntl(fd,F_SETLK,&request)==0,
			"release the exec test POSIX range");
	}
done:
	if(fd>=0)close(fd);
	if(status_pipe[0]>=0)close(status_pipe[0]);
	if(status_pipe[1]>=0)close(status_pipe[1]);
	if(ack[0]>=0)close(ack[0]);
	if(ack[1]>=0)close(ack[1]);
	unlink(path);
}

void test_file_locks(void){
	struct sigaction ignore={0},previous={0};
	ignore.sa_handler=SIG_IGN;
	(void)sigaction(SIGPIPE,&ignore,&previous);
	test_flock_modes();
	test_flock_errors();
	test_flock_dup();
	test_flock_kill();
	test_flock_eintr();
	test_posix_ranges();
	test_posix_blocking();
	test_posix_deadlock();
	test_ofd_locks();
	test_ofd_shared_description();
	test_lock_independence();
	test_posix_exec();
	(void)sigaction(SIGPIPE,&previous,NULL);
}
