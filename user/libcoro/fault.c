/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<pthread.h>
#include<syscall.h>
#include"private.h"

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned users;
static struct sigaction previous;

static void fatal(int sig,siginfo_t*info,void*context){
	char message[160];
	size_t count=0;
	const char*prefix="coro fatal stack fault: ";
	(void)context;
	(void)info;
	while(*prefix)message[count++]=*prefix++;
	coro_loop*l=__coro_loop();
	const char*name=l&&l->current?l->current->name:"scheduler";
	for(unsigned i=0;name[i]&&i<48;i++)message[count++]=name[i];
	message[count++]='\n';
	write(2,message,count);
	struct sigaction action={.sa_handler=SIG_DFL};
	sigaction(sig,&action,NULL);
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask,sig);
	long pid=syscall(172,0,0,0,0,0,0),tid=syscall(178,0,0,0,0,0,0);
	syscall(131,pid,tid,sig,0,0,0);
	sigprocmask(SIG_UNBLOCK,&mask,NULL);
	_exit(128+sig);
}

int __coro_fault_init(coro_loop*l){
	struct sigaction action={.sa_sigaction=fatal,.sa_flags=SA_SIGINFO|SA_ONSTACK};
	if(__coro_stack_create(&l->alternate,SIGSTKSZ)<0)return -1;
	stack_t stack={.ss_sp=l->alternate.base,.ss_size=l->alternate.size};
	if(sigaltstack(&stack,&l->old_alternate)<0)goto fail;
	pthread_mutex_lock(&lock);
	if(!users&&sigaction(SIGSEGV,&action,&previous)<0){
		pthread_mutex_unlock(&lock);
		sigaltstack(&l->old_alternate,NULL);
		goto fail;
	}
	users++;
	pthread_mutex_unlock(&lock);
	return 0;
fail:{
	int error=errno;
	__coro_stack_destroy(&l->alternate);
	return __coro_fail(error);
}
}

void __coro_fault_destroy(coro_loop*l){
	pthread_mutex_lock(&lock);
	if(!--users)sigaction(SIGSEGV,&previous,NULL);
	pthread_mutex_unlock(&lock);
	sigaltstack(&l->old_alternate,NULL);
	__coro_stack_destroy(&l->alternate);
}
