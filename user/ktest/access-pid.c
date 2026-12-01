/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdbool.h>
#include<stdint.h>
#include<sched.h>
#include<unistd.h>
#include<sys/capability.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<syscall.h>
#include"access.h"
#include"access-clone.h"

extern void ktest_check(bool ok,const char*what);

static bool child_pidfd_matches(bool cloning){
	int gate[2],pidfd=-1,status;
	char byte;
	if(pipe(gate))return false;
	intn_t child=cloning?access_clone3(0x1000,&pidfd):fork();
	if(!child){
		close(gate[1]);
		(void)read(gate[0],&byte,1);
		_exit(7);
	}
	close(gate[0]);
	if(child>0&&!cloning)pidfd=(int)syscall(SYS_pidfd_open,(uintn_t)child,0,0,0,0,0);
	struct pollfd watch={.fd=pidfd,.events=POLLIN};
	bool good=child>0&&pidfd>=0&&poll(&watch,1,0)==0;
	if(child>0)(void)write(gate[1],"x",1);
	close(gate[1]);
	if(child>0)good=waitpid((pid_t)child,&status,0)==child&&
		WIFEXITED(status)&&WEXITSTATUS(status)==7&&good;
	good=pidfd>=0&&test_wait_poll(&watch,1,-1)==1&&(watch.revents&POLLIN)&&good;
	if(pidfd>=0)close(pidfd);
	return good;
}

static unsigned int pid_checks(pid_t hidden){
	unsigned int failed=0;
	uint64_t value=UINT64_C(0x157cbda083e9642f),copy=0,mask[16],limits[2];
	struct iovec local={.iov_base=&copy,.iov_len=sizeof(copy)};
	struct iovec remote={.iov_base=&value,.iov_len=sizeof(value)};
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,.pid=hidden,
	};
	struct __user_cap_data_struct caps[2];
	if(getpid()!=1)return 255;
	intn_t fd=syscall(SYS_pidfd_open,(uintn_t)hidden,0,0,0,0,0);
	if(fd!=-ESRCH)failed|=1U;
	if(fd>=0)close((int)fd);
	if (syscall(SYS_process_vm_readv, (uintn_t)hidden, (uintn_t)&local, 1,
		(uintn_t)&remote, 1, (uintn_t)0) != -ESRCH)
		failed |= 2U;
	if (syscall(SYS_process_vm_readv, 1, (uintn_t)&local, 1,
		(uintn_t)&remote, 1, (uintn_t)0) != sizeof(value) ||
		copy != value)
		failed |= 4U;
	if(syscall(SYS_sched_getaffinity,(uintn_t)hidden,sizeof(mask),(uintn_t)mask,0,0,0)!=-ESRCH)
		failed|=8U;
	if(syscall(SYS_prlimit64,(uintn_t)hidden,7,0,(uintn_t)limits,0,0)!=-ESRCH)
		failed|=16U;
	if(syscall(SYS_capget,(uintn_t)&header,(uintn_t)caps,0,0,0,0)!=-ESRCH)
		failed|=32U;
	if(syscall(SYS_ptrace,16,(uintn_t)hidden,0,0,0,0)!=-ESRCH)failed|=64U;
	if(!child_pidfd_matches(false))failed|=128U;
	if(!child_pidfd_matches(true))failed|=128U;
	return failed;
}

static void test_access_pid(void){
	access_clone_args invalid={.flags=0x1000,.pidfd=1,.exit_signal=SIGCHLD};
	int before=0,after=0;
	for(int fd=0;fd<512;fd++)if(fcntl(fd,F_GETFD)>=0)before++;
	intn_t result=syscall(SYS_clone3,(uintn_t)&invalid,sizeof(invalid),0,0,0,0);
	if(!result)_exit(1);
	for(int fd=0;fd<512;fd++)if(fcntl(fd,F_GETFD)>=0)after++;
	ktest_check(result==-EFAULT&&before==after,
		"clone3 cancels an unpublished pidfd after a result-copy fault");
	pid_t hidden=getpid(),outer=fork();
	int status;
	if(!outer){
		if(unshare(CLONE_NEWPID))_exit(255);
		pid_t child=fork();
		if(!child)_exit((int)pid_checks(hidden));
		if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))_exit(255);
		_exit(WEXITSTATUS(status));
	}
	bool ended=outer>0&&waitpid(outer,&status,0)==outer&&WIFEXITED(status);
	unsigned int failures=ended?(unsigned int)WEXITSTATUS(status):255;
	ktest_check(!(failures&1U),"pidfd_open cannot name a PID outside the caller namespace");
	ktest_check(!(failures&2U),"process_vm_readv cannot name a hidden PID");
	ktest_check(!(failures&4U),"process_vm_readv resolves the caller's namespace PID 1");
	ktest_check(!(failures&8U),"sched_getaffinity cannot name a hidden PID");
	ktest_check(!(failures&16U),"prlimit64 cannot name a hidden PID");
	ktest_check(!(failures&32U),"capget cannot name a hidden PID");
	ktest_check(!(failures&64U),"ptrace cannot name a hidden PID");
	ktest_check(!(failures&128U),"pidfd_open and clone3 track the visible child's exit");
}
KTEST_ACCESS(pid_access,"access-pid",test_access_pid);
