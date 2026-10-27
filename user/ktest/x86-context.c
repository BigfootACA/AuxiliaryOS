/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<unistd.h>
#include<signal.h>
#include<sys/wait.h>
#include<syscall.h>
#include<tls.h>
#include<kernel/task/syscall.h>

static volatile sig_atomic_t seen;
static unsigned bad_field;

static uint32_t get_mxcsr(void){uint32_t v;asm volatile("stmxcsr %0":"=m"(v));return v;}
static void set_mxcsr(uint32_t v){asm volatile("ldmxcsr %0"::"m"(v));}

static void handler(int sig,void*info,void*context){
	(void)info;
	uint8_t*uc=context;
	seen=sig;
	if(!bad_field){
		set_mxcsr(0x5f80);
		for(unsigned i=0;i<8;i++)syscall(SYS_sched_yield,0,0,0,0,0,0);
		return;
	}
	/* Offsets in the native ucontext, independent of the interrupted stack. */
	switch(bad_field){
	case 1:*(uint64_t*)(uc+0xe0)=UINT64_MAX;break;
	case 2:*(uint64_t*)(uc+0xe0)+=8;break;
	case 3:*(uint64_t*)(uc+0xa0)=0;break;
	case 4:*(uint64_t*)(uc+0xa8)=UINT64_C(1)<<47;break;
	case 5:*(uint16_t*)(uc+0xb8)=8;break;
	case 6:*(uint64_t*)(uc+8)=UINT64_MAX;break;
	case 7:*(uint64_t*)(uc+16)=UINT64_MAX;break;
	}
}

static bool install_handler(void){
	struct sigaction action={.sa_flags=SA_SIGINFO};
	_Static_assert(sizeof(action.sa_handler)==sizeof(&handler),"signal handler pointer size");
	void(*entry)(int,void*,void*)=handler;
	memcpy(&action.sa_handler,&entry,sizeof(entry));
	return sigaction(SIGUSR1,&action,NULL)==0;
}

static bool wait_result(pid_t pid,int signal){
	int status=0;
	if(waitpid(pid,&status,0)!=pid)return false;
	return signal?WIFSIGNALED(status)&&WTERMSIG(status)==signal:
		WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

bool ktest_x86_fork_signal(void){
	uint64_t tls=0;
	uint32_t mxcsr=get_mxcsr();
	if(syscall(SYS_arch_prctl,ARCH_GET_FS,(uintn_t)&tls,0,0,0,0))return false;
	pid_t pid=fork();
	if(pid<0)return false;
	if(!pid){
		uint64_t child_tls=0;
		bad_field=0,seen=0;
		if(!install_handler())_exit(1);
		register uint64_t marker asm("r12")=UINT64_C(0x12345678abcdef01);
		set_mxcsr(0x3f80);
		asm volatile("":"+r"(marker));
		if(raise(SIGUSR1))_exit(2);
		asm volatile("":"+r"(marker));
		if(marker!=UINT64_C(0x12345678abcdef01)||seen!=SIGUSR1||get_mxcsr()!=0x3f80)_exit(3);
		if(syscall(SYS_arch_prctl,ARCH_GET_FS,(uintn_t)&child_tls,0,0,0,0)||child_tls!=tls)_exit(4);
		_exit(0);
	}
	return wait_result(pid,0)&&get_mxcsr()==mxcsr;
}

bool ktest_x86_tls_limits(void){
	uint64_t before=0,after=0;
	const uint64_t invalid[]={1,0xffff,UINT64_C(1)<<47,UINT64_MAX};
	if(syscall(SYS_arch_prctl,ARCH_GET_FS,(uintn_t)&before,0,0,0,0))return false;
	for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){
		if(syscall(SYS_arch_prctl,ARCH_SET_FS,invalid[i],0,0,0,0)!=-EPERM)return false;
		if(syscall(SYS_arch_prctl,ARCH_GET_FS,invalid[i],0,0,0,0)!=-EFAULT)return false;
		intn_t child=syscall(SYS_clone,0x80000,0,0,invalid[i],0,0);
		if(child==0)_exit(99);
		if(child>0){wait_result(child,0);return false;}
		if(child!=-EPERM)return false;
	}
	return !syscall(SYS_arch_prctl,ARCH_GET_FS,(uintn_t)&after,0,0,0,0)&&after==before;
}

bool ktest_x86_bad_signal_frames(void){
	for(unsigned field=1;field<=7;field++){
		pid_t pid=fork();
		if(pid<0)return false;
		if(!pid){
			bad_field=field;
			if(!install_handler())_exit(1);
			raise(SIGUSR1);
			_exit(2);
		}
		if(!wait_result(pid,SIGSEGV))return false;
	}
	return true;
}
