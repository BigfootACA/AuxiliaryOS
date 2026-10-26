/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../execmem.h"
#include<errno.h>
#include<sched.h>
#include<signal.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/auxv.h>
#include<sys/wait.h>
#include<unistd.h>

#ifdef SCRIPT_HOST_TEST
static unsigned failures;
static void check(bool ok,const char*name){
	printf("execmem: %s: %s\n",ok?"ok":"FAIL",name);
	if(!ok)failures++;
}
#endif

static void exec_write(void*p,unsigned value){
#if defined(__aarch64__)
	uint32_t code[]={0x52800000|(value<<5),0xd65f03c0};
#elif defined(__x86_64__)
	unsigned char code[]={0xb8,(unsigned char)value,0,0,0,0xc3};
#else
#error unsupported executable test architecture
#endif
	memcpy(p,code,sizeof(code));
}

static bool exec_fault(void*p,bool write){
	pid_t child=fork();
	if(!child){
		if(write)*(volatile unsigned char*)p=0;
		else ((int(*)(void))p)();
		_exit(0);
	}
	int status=0;
	if(child<0)return false;
	while(waitpid(child,&status,0)<0)if(errno!=EINTR)return false;
	return WIFSIGNALED(status)&&(WTERMSIG(status)==SIGSEGV||WTERMSIG(status)==SIGBUS);
}

static void execmem_test(void){
	size_t page=getauxval(AT_PAGESZ);
	char*p=script_exec_alloc(page*3);
	if(!p){ check(false,"allocate executable buffer");return; }
	exec_write(p,17);
	check(exec_fault(p,false),"RW code cannot execute");
	check(script_exec_protect(p,page,PROT_READ|PROT_WRITE|PROT_EXEC)<0&&errno==EINVAL,
		"execmem rejects RWX");
	check(script_exec_protect(p+1,page,PROT_READ)<0&&
		script_exec_protect(p,page-1,PROT_READ)<0,"execmem rejects unaligned ranges");
	bool sealed=script_exec_protect(p,page,PROT_READ|PROT_EXEC)==0;
	check(sealed&&((int(*)(void))p)()==17,"publish and execute code");
	if(sealed)check(exec_fault(p,true),"RX code cannot be written");
	check(script_exec_protect(p+page,page,PROT_READ)==0&&exec_fault(p+page,true),
		"rodata cannot be written");
	p[page*2]=29;check(p[page*2]==29,"adjacent data stays writable");
#ifdef SCRIPT_HOST_TEST
	cpu_set_t saved,one;
	int first=-1,second=-1;
	if(sched_getaffinity(0,sizeof(saved),&saved)==0)for(int i=0;i<CPU_SETSIZE;i++)
		if(CPU_ISSET(i,&saved)){ if(first<0)first=i;else{ second=i;break; } }
	if(second>=0){
		bool ok=true;
		for(unsigned i=1;i<=32&&ok;i++){
			CPU_ZERO(&one);CPU_SET(first,&one);
			ok=sched_setaffinity(0,sizeof(one),&one)==0&&
				script_exec_protect(p,page,PROT_READ|PROT_WRITE)==0;
			if(!ok)break;
			exec_write(p,i);
			ok=script_exec_protect(p,page,PROT_READ|PROT_EXEC)==0;
			CPU_ZERO(&one);CPU_SET(second,&one);
			ok=ok&&sched_setaffinity(0,sizeof(one),&one)==0&&((unsigned(*)(void))p)()==i;
		}
		check(sched_setaffinity(0,sizeof(saved),&saved)==0&&ok,
			"SMP publication executes fresh code on another CPU");
	}else puts("execmem: skip: SMP publication needs two allowed CPUs");
#endif
	script_exec_free(p,page*3);
	check(script_exec_protect(p,page,PROT_READ|PROT_EXEC)<0,
		"failed publication reports unmapped memory");
	check(!script_exec_alloc(0)&&!script_exec_alloc(SIZE_MAX),"invalid allocation sizes fail");
}

#ifdef SCRIPT_HOST_TEST
int main(void){ execmem_test();return failures?1:0; }
#endif
