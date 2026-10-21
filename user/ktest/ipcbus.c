/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS from userspace, through <ipcbus.h> and the raw calls: a forked
 * child serves methods while this process calls them, sends events,
 * passes descriptors and checks the pool, and finally the child dies in
 * the middle of a call.
 */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<sys/epoll.h>
#include<sys/wait.h>
#include<syscall.h>
#include<ipcbus.h>

#define PATH "/ktest/ipcbus"
#define BIG 4096

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static uint64_t ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

// poll until *flag is set, for up to timeout_ms
static bool poll_until(int bus,volatile bool*flag,int timeout_ms){
	uint64_t end=ms()+(uint64_t)timeout_ms;
	while(!*flag){
		uint64_t now=ms();
		if(now>=end)return false;
		if(ipcbus_poll(bus,(int)(end-now))<0&&errno!=EINTR)return false;
	}
	return true;
}

static uint8_t big_byte(size_t i){
	return (uint8_t)(i*131U+7U);
}

/* ---------------------------------------------------------------- server */

static ipcbus_call*later;

static int32_t srv_echo(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)ud;
	ipcbus_reply(call,(int32_t)msg->len,&(ipcbus_data){.data=msg->data,.len=msg->len});
	return 0;
}

static int32_t srv_creds(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)ud;
	return msg->tgid==getppid()&&msg->pid>0;
}

static int32_t srv_big(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	static uint8_t big[BIG];
	(void)bus;(void)msg;(void)ud;
	for(size_t i=0;i<BIG;i++)big[i]=big_byte(i);
	ipcbus_reply(call,1,&(ipcbus_data){.data=big,.len=BIG});
	return 0;
}

static int32_t srv_silent(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	// kept and never answered
	(void)ipcbus_defer(call);
	return 0;
}

static int32_t srv_later(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	later=ipcbus_defer(call);
	return 0;
}

static int32_t srv_kick(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	if(!later)return 0;
	ipcbus_reply(later,77,&(ipcbus_data){.data="later",.len=5});
	later=NULL;
	return 1;
}

// reads a byte from the descriptor it gets, answers with it and a new one
static int32_t srv_fd(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	int p[2];
	char c=0;
	(void)bus;(void)ud;
	if(msg->nfds!=1||msg->fds[0]<0)return -1;
	if(read(msg->fds[0],&c,1)!=1)c='?';
	close(msg->fds[0]);
	if(pipe(p))return -2;
	(void)!write(p[1],"z",1);
	ipcbus_reply(call,0,&(ipcbus_data){.data=&c,.len=1,.fds=&p[0],.nfds=1});
	close(p[0]);
	close(p[1]);
	return 0;
}

static int32_t srv_die(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	_exit(0);
}

static int serve(void){
	static const struct{const char*name;ipcbus_method_cb cb;}methods[]={
		{"Echo",srv_echo},{"Creds",srv_creds},{"Big",srv_big},{"Silent",srv_silent},
		{"Later",srv_later},{"Kick",srv_kick},{"Fd",srv_fd},{"Die",srv_die},
	};
	int bus=ipcbus_create();
	if(bus<0)return 1;
	for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++)
		if(ipcbus_create_method(bus,PATH,methods[i].name,methods[i].cb,NULL)<0)return 2;
	// the parent waits for this to come up
	if(ipcbus_create_channel(bus,PATH,"Ready")<0)return 3;
	for(;;)if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)return 4;
}

/* ---------------------------------------------------------------- client */

static volatile bool ready,done,hangup;
static ipcbus_message last;
static char last_data[64];
static unsigned events,ups,lost;
static uint64_t first_seq,last_seq;

static void on_ready(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_UP)ready=true;
}

static void on_done(int bus,int async,const ipcbus_message*msg,void*ud){
	(void)bus;(void)async;(void)ud;
	last=*msg;
	memset(last_data,0,sizeof(last_data));
	if(msg->data&&msg->len<sizeof(last_data))memcpy(last_data,msg->data,msg->len);
	last.data=last_data;
	done=true;
}

static void on_event(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	switch(msg->type){
		case IPCBUS_MSG_UP:ups++;break;
		case IPCBUS_MSG_HANGUP:hangup=true;break;
		case IPCBUS_MSG_LOST:lost+=(unsigned)msg->lost;break;
		case IPCBUS_MSG_EVENT:
			if(!events)first_seq=msg->seq;
			last_seq=msg->seq;
			// sent by this very process
			if(msg->tgid==getpid()&&msg->len==sizeof(unsigned)&&*(const unsigned*)msg->data==events)events++;
		break;
	}
}

static int self_bus;
static int self_result,self_errno;

static int32_t self_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)call;(void)msg;(void)ud;
	self_result=ipcbus_call_method(bus,PATH,"Self",NULL,NULL);
	self_errno=errno;
	return 5;
}

static void test_pool_mapping(void){
	struct ipcbus_info info;
	int fd=ipcbus_sys_create(IPCBUS_CLOEXEC,0);
	void*map;
	check(fd>=0,"ipcbus_create gives a bus descriptor");
	if(fd<0)return;
	check(ipcbus_sys_ctl(fd,IPCBUS_CTL_INFO,&info)==0&&info.pool_size==IPCBUS_POOL_DEFAULT&&!info.pool_used,
		"a new bus has an empty pool of the default size");
	errno=0;
	check(mmap(NULL,info.pool_size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0)==MAP_FAILED&&errno==EACCES,
		"the pool cannot be mapped writable");
	check(mmap(NULL,info.pool_size,PROT_READ,MAP_PRIVATE,fd,0)==MAP_FAILED,"the pool cannot be mapped private");
	map=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,fd,0);
	check(map!=MAP_FAILED,"the pool maps read only");
	if(map!=MAP_FAILED){
		errno=0;
		check(mprotect(map,info.pool_size,PROT_READ|PROT_WRITE)<0&&errno==EACCES,
			"mprotect cannot make the pool writable");
		munmap(map,info.pool_size);
	}
	{
		struct ipcbus_recv_ent ent;
		struct ipcbus_recv_args a={
			.ents=(uintptr_t)&ent,
			.ents_cap=1,
			.flags=IPCBUS_RECV_REPLY,
			.reply={.call_id=12345},
		};
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EAGAIN,
			"an answer nobody waits for is dropped and the receive goes on");
		a.flags=0;
		a.nrelease_inline=IPCBUS_RELEASE_INLINE+1;
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EINVAL,"no more handles than fit inline are taken from there");
	}
	close(fd);
	errno=0;
	check(ipcbus_sys_create(0,12345)<0&&errno==EINVAL,"a pool size that is not a power of two is refused");
	errno=0;
	check(syscall(65600)==-ENOSYS,"a number past the bus calls is still unknown");
}

static void test_events(void){
	int bus=ipcbus_create(),bus2=ipcbus_create(),ch,ep;
	struct epoll_event ev={.events=EPOLLIN};
	struct ipcbus_info info;
	check(bus>=0&&bus2>=0,"create two buses in one process");
	errno=0;
	check(ipcbus_create_channel(bus,"no/slash","X")<0&&errno==EINVAL,"a relative path is refused");
	check(ipcbus_subscribe(bus2,PATH,"Events",on_event,NULL)>=0,"subscribe before the channel exists");
	ch=ipcbus_create_channel(bus,PATH,"Events");
	check(ch>=0,"create a channel");
	errno=0;
	check(ipcbus_create_channel(bus,PATH,"Events")<0&&errno==EEXIST,"a taken name is refused");
	for(unsigned i=0;i<3;i++)ipcbus_send_channel(ch,&(ipcbus_data){.data=&i,.len=sizeof(i)});
	while(ipcbus_poll(bus2,0)>0);
	check(ups==1&&events==3&&last_seq==first_seq+2,"the subscriber hears UP and three events in order from us");
	// many more than its queue holds, all sent without waiting
	ups=events=lost=0;
	for(unsigned i=0;i<300;i++)ipcbus_send_channel(ch,&(ipcbus_data){.data=&i,.len=sizeof(i)});
	while(ipcbus_poll(bus2,0)>0);
	check(events==256&&lost==44,"a subscriber that falls behind loses events and is told how many");
	ep=epoll_create1(0);
	check(ep>=0,"create an epoll instance");
	if(ep>=0){
		epoll_ctl(ep,EPOLL_CTL_ADD,bus2,&ev);
		check(epoll_wait(ep,&ev,1,0)==0,"an empty bus is not readable");
		ipcbus_send_channel(ch,&(ipcbus_data){.data="",.len=0});
		check(epoll_wait(ep,&ev,1,1000)==1,"epoll sees a bus with a message waiting");
		close(ep);
	}
	while(ipcbus_poll(bus2,0)>0);
	ipcbus_close(ch);
	check(poll_until(bus2,&hangup,1000),"closing the channel is a HANGUP for its subscriber");
	// what was received is back in the pool by the next receive
	ipcbus_poll(bus2,0);
	check(ipcbus_sys_ctl(bus2,IPCBUS_CTL_INFO,&info)==0&&!info.pool_used&&!info.queued,"the pool is empty again");
	ipcbus_destroy(bus);
	ipcbus_destroy(bus2);
}

static void test_kernel_method(int bus){
	char buf[16];
	ipcbus_result res={.buf=buf,.cap=sizeof(buf)};
	check(!ipcbus_call_method(bus,"/kernel/ipcbus","Ping",&(ipcbus_data){.data="ping",.len=4},&res)&&
		res.len==4&&!memcmp(res.data,"ping",4)&&!res.handle,"the kernel's Ping answers in the caller's buffer");
	res=(ipcbus_result){.buf=buf,.cap=2};
	check(!ipcbus_call_method(bus,"/kernel/ipcbus","Ping",&(ipcbus_data){.data="longer",.len=6},&res)&&
		res.len==6&&res.handle&&res.data!=buf&&!memcmp(res.data,"longer",6),
		"an answer longer than the buffer comes in the pool");
	ipcbus_result_release(bus,&res);
	done=false;
	check(ipcbus_call_method_async(bus,"/kernel/ipcbus","Ping",&(ipcbus_data){.data="async",.len=5},on_done,NULL)>=0&&
		poll_until(bus,&done,1000)&&!last.error&&last.len==5&&!strcmp(last_data,"async"),
		"an asynchronous call to a kernel method is answered at once");
}

static void test_calls(int bus){
	static uint8_t large[2*BIG];
	char buf[100];
	ipcbus_result res={.buf=buf,.cap=sizeof(buf)};
	bool same=true;
	int p[2],sp[2],ep,async;
	char c=0;
	check(!ipcbus_call_method(bus,PATH,"Echo",&(ipcbus_data){.data="hello",.len=5},&res)&&
		res.status==5&&res.len==5&&!memcmp(buf,"hello",5),"a method in another process answers");
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Creds",NULL,&res)&&res.status==1,"the server sees who called");
	res=(ipcbus_result){.buf=buf,.cap=sizeof(buf)};
	check(!ipcbus_call_method(bus,PATH,"Big",NULL,&res)&&res.len==BIG&&res.handle&&res.data!=buf,
		"a long answer to a short buffer goes into the pool");
	for(size_t i=0;res.data&&i<BIG;i++)same=same&&((const uint8_t*)res.data)[i]==big_byte(i);
	check(same,"and arrives whole");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){.buf=large,.cap=sizeof(large)};
	same=true;
	check(!ipcbus_call_method(bus,PATH,"Big",NULL,&res)&&res.len==BIG&&!res.handle&&res.data==large,
		"a long answer is written straight into a big enough buffer");
	for(size_t i=0;i<BIG;i++)same=same&&large[i]==big_byte(i);
	check(same,"through the pinned pages, whole");
	res=(ipcbus_result){.timeout_ms=100};
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Silent",NULL,&res)<0&&errno==ETIMEDOUT,"a call nobody answers times out");
	done=false;
	check(ipcbus_call_method_async(bus,PATH,"Echo",&(ipcbus_data){.data="async",.len=5},on_done,NULL)>=0&&
		poll_until(bus,&done,2000)&&!last.error&&last.status==5&&!strcmp(last_data,"async"),
		"an asynchronous call is answered through the bus");
	done=false;
	async=ipcbus_call_method_async(bus,PATH,"Silent",NULL,on_done,NULL);
	check(async>=0&&!ipcbus_close(async),"an asynchronous call can be withdrawn");
	ipcbus_poll(bus,100);
	check(!done,"a withdrawn call is never answered");
	done=false;
	ipcbus_call_method_async(bus,PATH,"Later",NULL,on_done,NULL);
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Kick",NULL,&res)&&res.status==1,"another call releases a deferred one");
	check(poll_until(bus,&done,2000)&&last.status==77&&!strcmp(last_data,"later"),"a deferred call is answered later");
	// descriptors both ways
	if(!pipe(p)){
		(void)!write(p[1],"q",1);
		res=(ipcbus_result){.buf=buf,.cap=sizeof(buf)};
		check(!ipcbus_call_method(bus,PATH,"Fd",&(ipcbus_data){.fds=&p[0],.nfds=1},&res)&&
			res.status==0&&res.len==1&&buf[0]=='q'&&res.nfds==1,"a descriptor goes with a call and another comes back");
		check(res.nfds==1&&read(res.fds[0],&c,1)==1&&c=='z',"the returned descriptor works");
		if(res.nfds)close(res.fds[0]);
		close(p[0]);
		close(p[1]);
	}
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Fd",&(ipcbus_data){.fds=&bus,.nfds=1},NULL)<0&&errno==EBADF,
		"a bus descriptor cannot be passed");
	ep=epoll_create1(0);
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Fd",&(ipcbus_data){.fds=&ep,.nfds=1},NULL)<0&&errno==EBADF,
		"an epoll descriptor cannot be passed");
	close(ep);
	if(!socketpair(AF_UNIX,SOCK_STREAM,0,sp)){
		errno=0;
		check(ipcbus_call_method(bus,PATH,"Fd",&(ipcbus_data){.fds=&sp[0],.nfds=1},NULL)<0&&errno==EBADF,
			"a unix socket cannot be passed");
		close(sp[0]);
		close(sp[1]);
	}
}

static void test_self_call(void){
	self_bus=ipcbus_create();
	ipcbus_create_method(self_bus,PATH,"Self",self_method,NULL);
	done=false;
	ipcbus_call_method_async(self_bus,PATH,"Self",NULL,on_done,NULL);
	check(poll_until(self_bus,&done,2000)&&last.status==5,"a bus can call its own method asynchronously");
	check(self_result<0&&self_errno==EDEADLK,"but a synchronous call to itself from its dispatch is refused");
	ipcbus_destroy(self_bus);
}

void test_ipcbus(void){
	int bus,status=0,sub;
	ipcbus_result res={0};
	pid_t child;
	printf("ktest: ipcbus\n");
	test_pool_mapping();
	test_events();
	test_self_call();
	child=fork();
	if(!child)_exit(serve());
	bus=ipcbus_create();
	check(bus>=0,"create the client bus");
	sub=ipcbus_subscribe(bus,PATH,"Ready",on_ready,NULL);
	check(sub>=0&&poll_until(bus,&ready,5000),"the server's Ready channel comes up");
	test_kernel_method(bus);
	if(ready)test_calls(bus);
	errno=0;
	if(ipcbus_call_method(bus,PATH,"Die",NULL,&res)>=0)errno=0;
	if(errno!=ECONNRESET)printf("  the call to a dying server ended with: %s\n",strerror(errno));
	check(errno==ECONNRESET,"a server that dies fails the call it held");
	waitpid(child,&status,0);
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Echo",NULL,&res)<0&&errno==ENOENT,"its methods are gone with it");
	ipcbus_destroy(bus);
}
