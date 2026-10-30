/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>

static unsigned failed,finished,cleaned;
static coro_fd*input,*output;

static void check(int value,const char*name){
	if(value)return;
	printf("FAIL: coro %s (errno %d)\n",name,errno);
	failed++;
}

static void cleanup(void*arg){
	(*(unsigned*)arg)++;
}

static int sleeper(void*arg){
	(void)arg;
	coro_cleanup*c;
	if(coro_cleanup_push(cleanup,&cleaned,&c)<0)return -errno;
	if(coro_sleep_until(CORO_NEVER)!=-1||errno!=ECANCELED)return -EIO;
	finished++;
	return 0;
}

static int writer(void*arg){
	(void)arg;
	if(coro_sleep_until(coro_now()+1000000)<0)return -errno;
	size_t committed;
	return coro_write_all(output,"hello",5,coro_now()+100000000,&committed)<0?-errno:0;
}

static int close_waiter(void*arg){
	(void)arg;
	char byte;
	int r=coro_read(input,&byte,1,CORO_NEVER);
	return r==-1&&errno==EBADF?0:-EIO;
}

static int failing(void*arg){(void)arg;return -EPROTO;}
static int quick(void*arg){(*(unsigned*)arg)++;return 0;}

static int root(void*arg){
	(void)arg;
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	for(unsigned i=0;i<10000;i++){
		if(coro_spawn(s,NULL,sleeper,NULL,NULL)<0)return -errno;
	}
	coro_yield();
	coro_scope_cancel(s);
	check(coro_scope_join(s)==0,"cancel storm drains");
	check(finished==10000&&cleaned==10000,"all cancellation cleanup runs");
	check(coro_scope_close(s)==0,"scope releases task records");
	s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	unsigned reused=0;
	for(unsigned i=0;i<20000;i++){
		if(coro_spawn(s,NULL,quick,&reused,NULL)<0)return -errno;
	}
	check(coro_scope_join(s)==0&&reused==20000,"completed tasks release admission credits");
	check(coro_scope_close(s)==0,"release long lived scope");
	s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	unsigned arguments=0;
	coro_options options={.name="cancel before entry",.cleanup_arg=cleanup};
	check(coro_spawn(s,&options,quick,&arguments,NULL)==0,"spawn owned argument");
	coro_scope_cancel(s);
	check(coro_scope_join(s)==0&&arguments==1,"cancel before entry releases argument once");
	coro_scope_close(s);
	int pair[2];
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK,0,pair)<0)return -errno;
	if(coro_fd_adopt(pair[0],&input)<0||coro_fd_adopt(pair[1],&output)<0)return -errno;
	s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	check(coro_spawn(s,NULL,writer,NULL,NULL)==0,"spawn socket writer");
	char bytes[5];
	check(coro_read(input,bytes,sizeof(bytes),coro_now()+100000000)==5&&
		!memcmp(bytes,"hello",5),"socket wait wakes reader");
	check(coro_scope_join(s)==0&&coro_scope_close(s)==0,"join socket writer");
	coro_deadline before=coro_now();
	check(coro_read(input,bytes,1,before+2000000)==-1&&errno==ETIMEDOUT,
		"absolute read deadline");
	check(coro_now()>=before+2000000,"deadline does not fire early");
	s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	check(coro_spawn(s,NULL,close_waiter,NULL,NULL)==0,"spawn close waiter");
	coro_yield();
	check(coro_fd_close(input)==0,"close blocked descriptor");
	check(coro_scope_join(s)==0&&coro_scope_close(s)==0,"close wakes once without stale fd");
	coro_fd_close(output);
	s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	check(coro_spawn(s,NULL,failing,NULL,NULL)==0,"spawn failure");
	check(coro_scope_join(s)==-1&&errno==EPROTO,"child error reaches parent");
	coro_scope_close(s);
	return failed?-EIO:0;
}

int coro_scheduler_test(void){
	coro_config config={.max_tasks=10032,.max_stack_bytes=700U*1024U*1024U};
	int r=coro_run(&config,root,NULL);
	check(r==0,"root completes");
	printf("coro scheduler: %s (%u cancelled, %u cleaned)\n",failed?"FAIL":"PASS",finished,cleaned);
	return failed!=0;
}
