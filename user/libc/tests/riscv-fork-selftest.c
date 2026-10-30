/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<sys/mman.h>
#include<sys/wait.h>
#include<signal.h>
#include<stdint.h>
#include<stdio.h>
#include<syscall.h>
#include<unistd.h>

static int exited(pid_t child,int code){
	int status;
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==code;
}

static int faulted(pid_t child){
	int status;
	return child>0&&waitpid(child,&status,0)==child&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGSEGV;
}

int main(void){
#if defined(__riscv)
	uintptr_t inherited[]={0x100000,0x10000000};
	for(unsigned i=0;i<2;i++){
		volatile char*p=mmap((void*)inherited[i],4096,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);
		if(p==MAP_FAILED)return 1;
		p[0]=0x35,p[4095]=0x57;
		if(p[0]!=0x35||p[4095]!=0x57)return 1;
		if(munmap((void*)p,4096)<0)return 1;
	}
	puts("riscv fork: inherited supervisor leaves replaced privately");
#endif
	size_t size=16U*1024U*1024U;
	char*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(map==MAP_FAILED)return 1;
	map[0]=0x21,map[size-1]=0x43;
	pid_t child=fork();
	if(!child){
		if(map[0]!=0x21||map[size-1]!=0x43)_exit(3);
		map[size-1]=0x65;
		_exit(7);
	}
	if(!exited(child,7)||map[size-1]!=0x43)return 1;
	puts("riscv fork: sparse pages and child stack preserved");
	child=fork();
	if(!child){
		volatile uintptr_t pc=0;
		((void(*)(void))pc)();
		_exit(2);
	}
	if(!faulted(child))return 1;
	puts("riscv fork: PC zero terminated with SIGSEGV");
	if(munmap(map,size)<0)return 1;
	char*again=mmap(map,size,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);
	if(again!=map||again[0]||again[size-1])return 1;
	puts("riscv fork: sparse unmap removes the final page");
	if(mprotect(map,size,PROT_NONE)<0)return 1;
	child=fork();
	if(!child){*(volatile char*)map=1;_exit(2);}
	if(!faulted(child))return 1;
	puts("riscv fork: protected write terminated with SIGSEGV");
#if defined(__riscv)
	child=syscall(220,SIGCHLD,1,0,0,0,0);
	if(!child)_exit(2);
	if(!faulted(child))return 1;
	puts("riscv fork: invalid child stack terminated with SIGSEGV");
#endif
	munmap(map,size);
	puts("riscv fork: PASS");
	return 0;
}
