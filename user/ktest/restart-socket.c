/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Whether waiting on a socket goes on after a signal, or fails with EINTR. */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<netinet/in.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<sys/un.h>
#include<sys/wait.h>
#include"restart.h"

extern void ktest_check(bool ok,const char*what);

#define DATA "data"
#define DATA_SIZE 4
// far more than a call here waits
#define LONG_SECONDS 60

enum socket_call{
	SOCKET_UNIX_READ,
	SOCKET_UNIX_WRITE,
	SOCKET_UNIX_RECVMSG,
	SOCKET_UNIX_SENDMSG,
	SOCKET_UNIX_ACCEPT,
	SOCKET_UNIX_CONNECT,
	SOCKET_TCP_RECV,
	SOCKET_TCP_SEND,
	SOCKET_TCP_ACCEPT,
	SOCKET_UDP_RECVFROM,
	SOCKET_RECVMMSG,
	SOCKET_RECVMMSG_TIMEOUT,
	SOCKET_COUNT,
	// waits for the peer to have room, and sends another SYN after a second at best
	SOCKET_TCP_CONNECT=SOCKET_COUNT,
};

static restart_shared*shared;

static bool is_tcp(int call){
	return call==SOCKET_TCP_RECV||call==SOCKET_TCP_SEND||call==SOCKET_TCP_ACCEPT||call==SOCKET_TCP_CONNECT;
}

// a listener with room for a single connection, which *client takes when given, and one more to connect
static bool listener_open(bool tcp,int*listener,int*client,int*next){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct sockaddr_un un={.sun_family=AF_UNIX,.sun_path="\0ktest-restart"};
	struct sockaddr*address=tcp?(struct sockaddr*)&in:(struct sockaddr*)&un;
	socklen_t size=tcp?sizeof(in):offsetof(struct sockaddr_un,sun_path)+14;
	int family=tcp?AF_INET:AF_UNIX;
	if((*listener=socket(family,SOCK_STREAM,0))<0||(*next=socket(family,SOCK_STREAM,0))<0)return false;
	if(bind(*listener,address,size)||listen(*listener,1))return false;
	return !client||((*client=socket(family,SOCK_STREAM,0))>=0&&
		!getsockname(*listener,address,&size)&&!connect(*client,address,size));
}

static int case_connect(int fd,int listener){
	struct sockaddr_storage address;
	socklen_t size=sizeof(address);
	if(getsockname(listener,(struct sockaddr*)&address,&size))return -errno;
	return connect(fd,(struct sockaddr*)&address,size)?-errno:0;
}

static bool pair_open(bool tcp,int type,int*first,int*second){
	int pair[2],listener=-1;
	bool good;
	if(!tcp){
		if(socketpair(AF_UNIX,type,0,pair))return false;
		*first=pair[0],*second=pair[1];
		return true;
	}
	good=listener_open(true,&listener,NULL,first)&&!case_connect(*first,listener)&&(*second=accept(listener,NULL,NULL))>=0;
	if(listener>=0)close(listener);
	return good;
}

static bool socket_fill(int fd){
	int flags=fcntl(fd,F_GETFL);
	if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK))return false;
	// what a peer takes on its own comes to an end
	for(unsigned calm=0;calm<20;){
		while(send(fd,shared->fill,1024,0)>0)calm=0;
		// a datagram that small may fit still
		while(send(fd,shared->fill,DATA_SIZE,0)>0)calm=0;
		if(errno!=EAGAIN)return false;
		usleep(1000);
		calm++;
	}
	return !fcntl(fd,F_SETFL,flags);
}

static bool case_open(restart_case*c){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	bool tcp=is_tcp(c->call);
	switch(c->call){
		case SOCKET_UNIX_ACCEPT:
		case SOCKET_TCP_ACCEPT:return listener_open(tcp,&c->fd,NULL,&c->other);
		case SOCKET_UNIX_CONNECT:
		case SOCKET_TCP_CONNECT:return listener_open(tcp,&c->other,&c->extra,&c->fd);
		case SOCKET_UDP_RECVFROM:
			return (c->fd=socket(AF_INET,SOCK_DGRAM,0))>=0&&(c->other=socket(AF_INET,SOCK_DGRAM,0))>=0&&
				!bind(c->fd,(struct sockaddr*)&in,sizeof(in))&&!case_connect(c->other,c->fd);
		case SOCKET_UNIX_WRITE:
		case SOCKET_TCP_SEND:return pair_open(tcp,SOCK_STREAM,&c->fd,&c->other)&&socket_fill(c->fd);
		case SOCKET_UNIX_SENDMSG:return pair_open(false,SOCK_DGRAM,&c->fd,&c->other)&&socket_fill(c->fd);
		case SOCKET_UNIX_READ:
		case SOCKET_TCP_RECV:return pair_open(tcp,SOCK_STREAM,&c->fd,&c->other);
		default:return pair_open(false,SOCK_DGRAM,&c->fd,&c->other);
	}
}

// 0 once what it waited for came
static long case_call(const restart_case*c){
	bool sends=c->call==SOCKET_UNIX_WRITE||c->call==SOCKET_UNIX_SENDMSG||c->call==SOCKET_TCP_SEND;
	char data[DATA_SIZE]={0};
	struct iovec iov={.iov_base=data,.iov_len=sizeof(data)};
	struct mmsghdr message={.msg_hdr={.msg_iov=&iov,.msg_iovlen=1}};
	struct timespec whole={.tv_sec=LONG_SECONDS};
	long r;
	if(sends)memcpy(data,DATA,DATA_SIZE);
	shared->ready=1;
	switch(c->call){
		case SOCKET_UNIX_ACCEPT:
		case SOCKET_TCP_ACCEPT:return accept(c->fd,NULL,NULL)<0?-errno:0;
		case SOCKET_UNIX_CONNECT:
		case SOCKET_TCP_CONNECT:return case_connect(c->fd,c->other);
		case SOCKET_UNIX_WRITE:r=write(c->fd,data,sizeof(data));break;
		case SOCKET_UNIX_SENDMSG:r=sendmsg(c->fd,&message.msg_hdr,0);break;
		case SOCKET_TCP_SEND:r=send(c->fd,data,sizeof(data),0);break;
		case SOCKET_UNIX_READ:r=read(c->fd,data,sizeof(data));break;
		case SOCKET_UNIX_RECVMSG:r=recvmsg(c->fd,&message.msg_hdr,0);break;
		case SOCKET_TCP_RECV:r=recv(c->fd,data,sizeof(data),0);break;
		case SOCKET_UDP_RECVFROM:r=recvfrom(c->fd,data,sizeof(data),0,NULL,NULL);break;
		default:
			r=recvmmsg(c->fd,&message,1,0,c->call==SOCKET_RECVMMSG?NULL:&whole);
			if(r==1)r=message.msg_len;
			break;
	}
	return r<0?-errno:r==DATA_SIZE&&!memcmp(data,DATA,DATA_SIZE)?0:-EIO;
}

static bool case_release(const restart_case*c){
	int accepted;
	switch(c->call){
		case SOCKET_UNIX_ACCEPT:
		case SOCKET_TCP_ACCEPT:return !case_connect(c->other,c->fd);
		case SOCKET_UNIX_CONNECT:
		case SOCKET_TCP_CONNECT:
			if((accepted=accept(c->other,NULL,NULL))<0)return false;
			close(accepted);
			return true;
		case SOCKET_UNIX_WRITE:
		case SOCKET_UNIX_SENDMSG:return recv(c->other,shared->fill,RESTART_FILL_SIZE,0)>0;
		case SOCKET_TCP_SEND:
			for(unsigned i=0;i<1000&&restart_state(c->pid)!='Z';i++){
				while(recv(c->other,shared->fill,RESTART_FILL_SIZE,MSG_DONTWAIT)>0);
				usleep(1000);
			}
			return true;
		default:return send(c->other,DATA,DATA_SIZE,0)==DATA_SIZE;
	}
}

static bool case_open_bounded(restart_case*c){
	struct timeval whole={.tv_sec=LONG_SECONDS};
	return case_open(c)&&!setsockopt(c->fd,SOL_SOCKET,SO_RCVTIMEO,&whole,sizeof(whole))&&
		!setsockopt(c->fd,SOL_SOCKET,SO_SNDTIMEO,&whole,sizeof(whole));
}

static bool connect_nonblock(int fd,int listener,int want){
	int flags=fcntl(fd,F_GETFL),r;
	fcntl(fd,F_SETFL,flags|O_NONBLOCK);
	r=case_connect(fd,listener);
	fcntl(fd,F_SETFL,flags);
	return r==want;
}

// what happens to a connection while nobody waits for it is told by the next connect()
static void connect_again(void){
	struct timeval brief={.tv_usec=50000};
	restart_case c={.call=SOCKET_TCP_CONNECT,.fd=-1,.other=-1,.extra=-1};
	int accepted=-1,status=0;
	bool good=case_open(&c);
	ktest_check(good&&connect_nonblock(c.fd,c.other,-EINPROGRESS)&&connect_nonblock(c.fd,c.other,-EALREADY),
		"a nonblocking connect() is under way until the peer answers");
	ktest_check(good&&!setsockopt(c.fd,SOL_SOCKET,SO_SNDTIMEO,&brief,sizeof(brief))&&case_connect(c.fd,c.other)==-EALREADY,
		"connect() waits for the connection under way no longer than SO_SNDTIMEO");
	brief=(struct timeval){0};
	ktest_check(good&&!setsockopt(c.fd,SOL_SOCKET,SO_SNDTIMEO,&brief,sizeof(brief))&&
		(accepted=accept(c.other,NULL,NULL))>=0&&!case_connect(c.fd,c.other),"connect() waits for the connection under way");
	ktest_check(good&&case_connect(c.fd,c.other)==-EISCONN,"connect() tells once that the connection was made");
	if(accepted>=0)close(accepted);
	if(c.fd>=0)close(c.fd);
	if(c.other>=0)close(c.other);
	if(c.extra>=0)close(c.extra);

	c=(restart_case){.call=SOCKET_TCP_CONNECT,.fd=-1,.other=-1,.extra=-1};
	accepted=-1;
	memset(shared,0,offsetof(restart_shared,fill));
	good=case_open(&c);
	if(!(c.pid=fork())){
		shared->result=case_call(&c);
		_exit(0);
	}
	good=good&&c.pid>0&&restart_reaches(&shared->ready,1)&&restart_settles(c.pid)&&
		!kill(c.pid,SIGSTOP)&&waitpid(c.pid,&status,WUNTRACED)==c.pid&&WIFSTOPPED(status);
	// the second one to be accepted is that of the stopped process, which the peer closes at once
	for(unsigned i=0;good&&i<2;i++){
		good=(accepted=accept(c.other,NULL,NULL))>=0;
		if(good)close(accepted);
	}
	if(c.pid>0){
		if(!good||kill(c.pid,SIGCONT)||!restart_settles(c.pid)||restart_state(c.pid)!='Z')good=false,kill(c.pid,SIGKILL);
		while(waitpid(c.pid,&status,0)<0&&errno==EINTR);
	}
	ktest_check(good&&WIFEXITED(status)&&!shared->result,"connect() succeeds if the connection was made while the process was stopped");
	if(c.fd>=0)close(c.fd);
	if(c.other>=0)close(c.other);
	if(c.extra>=0)close(c.extra);
}

void test_restart_socket(void){
	static const restart_ops ops={.open=case_open,.call=case_call,.release=case_release};
	static const restart_ops bounded={.open=case_open_bounded,.call=case_call,.release=case_release};
	static const char*const names[SOCKET_COUNT]={
		"unix read","unix write","unix recvmsg","unix sendmsg","unix accept","unix connect","TCP recv","TCP send","TCP accept",
		"UDP recvfrom","recvmmsg","recvmmsg with a timeout",
	};
	char what[128];
	if(!(shared=restart_shared_new())){
		ktest_check(false,"map the memory shared with the interrupted process");
		return;
	}
	for(int call=0;call<SOCKET_COUNT;call++){
		restart_check(shared,&ops,call,names[call]);
		snprintf(what,sizeof(what),"%s on a socket with timeouts fails with EINTR even with SA_RESTART",names[call]);
		// this one waits for a message before it is to receive it
		if(call!=SOCKET_RECVMMSG_TIMEOUT)ktest_check(restart_interrupt(shared,&bounded,call,true,SA_RESTART)==-EINTR,what);
	}
	restart_check(shared,&ops,SOCKET_TCP_CONNECT,"TCP connect");
	connect_again();
	munmap(shared,sizeof(*shared));
}
