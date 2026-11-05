/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include"../private.h"

static unsigned failed,finished,cleaned;
static coro_fd*input,*output;
static coro_scope*cleanup_scope;
static unsigned rejected;
static uint16_t accept_port;

static int deadline_child(void*arg){
	(void)arg;
	int r=coro_sleep_until(CORO_NEVER);
	return r<0&&(errno==ECANCELED||errno==ETIMEDOUT)?0:-EIO;
}

static void forbidden_waits(void*arg){
	(void)arg;
	unsigned events;
	if(coro_wait_fd(input,EPOLLIN,CORO_NEVER,&events)==-1&&errno==EINVAL)rejected++;
	if(coro_sleep_until(CORO_NEVER)==-1&&errno==EINVAL)rejected++;
	if(coro_scope_join(cleanup_scope)==-1&&errno==EINVAL)rejected++;
	coro_task*t=__coro_loop()->current;
	if(!t->unlink&&!t->wait_object&&t->heap_index==SIZE_MAX)rejected++;
}

static int cleanup_waiter(void*arg){
	(void)arg;
	cleanup_scope=coro_scope_open(CORO_NEVER);
	coro_cleanup*c;
	if(!cleanup_scope||coro_cleanup_push(forbidden_waits,NULL,&c)<0)return -errno;
	if(coro_cleanup_pop(c,1)<0||coro_scope_close(cleanup_scope)<0)return -errno;
	return 0;
}

static int cancelled_reader(void*arg){
	(void)arg;
	char byte;
	return coro_read(input,&byte,1,coro_now()+1000000)<0&&
		(errno==ECANCELED||errno==ETIMEDOUT)?0:-EIO;
}

static int expired_join(void*arg){
	(void)arg;
	coro_deadline deadline=coro_now()+10000000;
	coro_scope*s=coro_scope_open(deadline);
	if(!s||coro_spawn(s,NULL,deadline_child,NULL,NULL)<0)return -errno;
	if(coro_sleep_until(deadline)<0)return -errno;
	int joined=coro_scope_join(s),join_error=errno;
	int closed=coro_scope_close(s),close_error=errno;
	if(joined>=0||join_error!=ETIMEDOUT)return -EIO;
	if(closed>=0||close_error!=ETIMEDOUT)return -EIO;
	return 0;
}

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

static int interrupt_waiter(void*arg){
	(void)arg;
	char byte;
	int r=coro_read(input,&byte,1,CORO_NEVER);
	return r==-1&&errno==EINTR?0:-EIO;
}

static int connector(void*arg){
	(void)arg;
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=accept_port};
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	coro_fd*socket=NULL;
	if(fd<0||coro_fd_adopt(fd,&socket)<0)return -errno;
	int r=coro_connect(socket,(struct sockaddr*)&address,sizeof(address),CORO_NEVER);
	size_t committed=0;
	if(!r)r=coro_write_all(socket,"a",1,CORO_NEVER,&committed);
	if(r<0||committed!=1)return errno?:-EIO;
	coro_sleep_until(coro_now()+100000000);
	coro_fd_close(socket);
	return r<0?-errno:0;
}

static int accept_peer(void){
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(19079)};
	coro_fd*listener=NULL,*accepted=NULL;
	if(fd<0)return -1;
	if(bind(fd,(struct sockaddr*)&address,sizeof(address))<0)return -1;
	if(listen(fd,1)<0)return -1;
	if(coro_fd_adopt(fd,&listener)<0)return -1;
	accept_port=address.sin_port;
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s)return -1;
	if(coro_spawn(s,NULL,connector,NULL,NULL)<0)return -1;
	struct sockaddr_storage peer={0};
	socklen_t peer_length=sizeof(peer);
	if(coro_accept(listener,(struct sockaddr*)&peer,&peer_length,coro_now()+5000000000,
	   &accepted)<0)return -1;
	check(peer_length>=sizeof(struct sockaddr_in)&&peer.ss_family==AF_INET,
		"accept returns the connected peer");
	char byte;
	check(coro_read(accepted,&byte,1,coro_now()+100000000)==1&&byte=='a',
		"accepted descriptor carries peer data");
	check(coro_scope_join(s)==0&&coro_scope_close(s)==0,"accept connector joins");
	coro_fd_close(accepted);
	coro_fd_close(listener);
	return failed?-EIO:0;
}

static int failing(void*arg){(void)arg;return -EPROTO;}
static int quick(void*arg){(*(unsigned*)arg)++;return 0;}

static int root(void*arg){
	(void)arg;
	check(__coro_suspend(CORO_WAIT_TIMER,coro_now()-1)==0,
		"elapsed timer completes without a timeout error");
	coro_scope*s=coro_scope_open(CORO_NEVER);
	unsigned boundary=0;
	if(!s)return -errno;
	coro_options too_small={.name="small stack",
		.stack_size=CORO_STACK_MIN-1};
	check(coro_spawn(s,&too_small,quick,NULL,NULL)<0&&errno==EINVAL,
		"spawn rejects a stack below the minimum");
	coro_options minimum={.name="minimum stack",.stack_size=CORO_STACK_MIN};
	check(coro_spawn(s,&minimum,quick,&boundary,NULL)==0,
		"spawn accepts the minimum stack");
	coro_options too_large={.name="large stack",
		.stack_size=CORO_STACK_MAX+1};
	check(coro_spawn(s,&too_large,quick,NULL,NULL)<0&&errno==EINVAL,
		"spawn rejects a stack above the maximum");
	coro_options maximum={.name="maximum stack",.stack_size=CORO_STACK_MAX};
	check(coro_spawn(s,&maximum,quick,&boundary,NULL)==0,
		"spawn accepts the maximum stack");
	for(unsigned i=0;i<100&&boundary<2;i++)
		if(coro_yield()<0)return -errno;
	coro_scope_cancel(s);
	check(coro_scope_join(s)==0&&boundary==2&&coro_scope_close(s)==0,
		"stack boundary tasks drain");
	s=coro_scope_open(CORO_NEVER);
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
	unsigned ready=0;
	char marker='x',consumed=0;
	size_t committed=0;
	if(coro_write_all(output,&marker,1,CORO_NEVER,&committed)<0||
	   committed!=1)return -errno;
	check(coro_wait_fd(input,EPOLLIN,CORO_NEVER,&ready)==0&&
		(ready&EPOLLIN),"fd wait returns readiness on success");
	if(coro_read(input,&consumed,1,CORO_NEVER)!=1||consumed!=marker)
		return -EIO;
	int cleanup_result=cleanup_waiter(NULL);
	check(cleanup_result==0,"cleanup wait rejection completes");
	check(rejected==4,"cleanup waits leave no registration");
	if(cleanup_result<0||rejected!=4)return -EIO;
	size_t baseline=__coro_loop()->stack_bytes;
	for(unsigned i=0;i<100;i++){
		s=coro_scope_open(CORO_NEVER);
		if(!s||coro_spawn(s,NULL,cancelled_reader,NULL,NULL)<0||coro_yield()<0)return -errno;
		coro_scope_cancel(s);
		if(coro_scope_join(s)<0||coro_scope_close(s)<0)return -errno;
	}
	int expired_result=expired_join(NULL);
	check(expired_result==0,"expired join reports its deadline");
	check(accept_peer()==0,"accept peer metadata test");
	check(__coro_loop()->stack_bytes==baseline,"expired join releases stacks");
	check(!input->reader,"cancelled reads release their waiter");
	if(expired_result<0||__coro_loop()->stack_bytes!=baseline||input->reader)return -EIO;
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
	check(coro_spawn(s,NULL,interrupt_waiter,NULL,NULL)==0,
		"spawn interrupt waiter");
	coro_yield();
	check(coro_fd_interrupt(input)==0,"interrupt a blocked descriptor");
	check(coro_scope_join(s)==0&&coro_scope_close(s)==0,
		"interrupt wakes its waiter once");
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
