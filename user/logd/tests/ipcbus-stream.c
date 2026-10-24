/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<string.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<sys/socket.h>

extern void logd_test_bus_stream(void(*check)(bool,const char*));

static int take(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	int*fd=opaque;
	(void)bus;
	*fd=ipcbus_view_take_fd(m->value);
	ipcbus_reply(call,0,NULL);
	return 0;
}

static int queue(int bus,int fd){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_fd(&w,fd);
	int r=ipcbus_call_method_oneway_writer(bus,"/tests/logd/socket","Take",&w);
	ipcbus_writer_fini(&w);
	return r;
}

static bool read_cred(int fd){
	union{
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(struct ucred))];
	}control;
	char data[16];
	struct iovec iov={.iov_base=data,.iov_len=sizeof(data)};
	struct msghdr m={.msg_iov=&iov,.msg_iovlen=1,.msg_control=&control,.msg_controllen=sizeof(control)};
	if(recvmsg(fd,&m,MSG_DONTWAIT)!=6||memcmp(data,"queued",6)||m.msg_flags&MSG_CTRUNC)return false;
	struct cmsghdr*c=CMSG_FIRSTHDR(&m);
	struct ucred who;
	if(!c||c->cmsg_level!=SOL_SOCKET||c->cmsg_type!=SCM_CREDENTIALS||c->cmsg_len!=CMSG_LEN(sizeof(who)))return false;
	memcpy(&who,CMSG_DATA(c),sizeof(who));
	return who.pid==getpid()&&who.uid==getuid()&&who.gid==getgid();
}

static bool reject_right(int fd,int right){
	union{
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(int))];
	}control={0};
	char data='x';
	struct iovec iov={.iov_base=&data,.iov_len=1};
	struct msghdr m={.msg_iov=&iov,.msg_iovlen=1,.msg_control=&control,.msg_controllen=sizeof(control)};
	struct cmsghdr*c=CMSG_FIRSTHDR(&m);
	c->cmsg_level=SOL_SOCKET,c->cmsg_type=SCM_RIGHTS,c->cmsg_len=CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c),&right,sizeof(right));
	return sendmsg(fd,&m,MSG_DONTWAIT)<0&&errno==EBADF&&fcntl(right,F_GETFD)>=0;
}

void logd_test_bus_stream(void(*check)(bool,const char*)){
	int received=-1,method=-1;
	int server=ipcbus_create(),client=ipcbus_create(),pair[2]={-1,-1},one=1;
	if(server<0||client<0||(method=ipcbus_create_method(server,"/tests/logd/socket","Take",take,&received))<0){
		check(false,"create socket descriptor transfer method");goto out;
	}
	for(unsigned end=0;end<2;end++){
		bool ok=socketpair(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair)==0;
		if(ok)ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0&&queue(client,pair[end])==0;
		if(ok){
			close(pair[end]),pair[end]=-1;
			if(!end)ok=write(pair[1],"queued",6)==6;
			if(ipcbus_poll(server,0)<0||received<0)ok=false;
			if(ok)ok=end?write(received,"queued",6)==6&&read_cred(pair[0]):read_cred(received);
		}
		check(ok,end?"IPCBUS transfers a Unix writer after its original fd closes":
			"IPCBUS retains a queued Unix reader, data and SO_PASSCRED across handover");
		if(received>=0)close(received),received=-1;
		for(unsigned i=0;i<2;i++)if(pair[i]>=0)close(pair[i]),pair[i]=-1;
	}
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair)==0){
		int epoll=epoll_create1(EPOLL_CLOEXEC);
		bool ok=epoll>=0&&reject_right(pair[1],server)&&reject_right(pair[1],method)&&reject_right(pair[1],epoll);
		check(ok,"SCM_RIGHTS rejects bus and epoll handles to prevent cycles across collectors");
		check(queue(client,server)<0&&errno==EBADF&&queue(client,epoll)<0&&errno==EBADF,
			"IPCBUS still rejects bus and epoll handles");
		if(epoll>=0)close(epoll);
		ok=queue(client,pair[1])==0;
		close(pair[1]),pair[1]=-1;
		ipcbus_destroy(server),server=-1;
		char byte;
		check(ok&&read(pair[0],&byte,1)==0,"destroying a bus releases queued Unix endpoints and delivers EOF");
	}else check(false,"create socket cycle prevention test");
out:
	for(unsigned i=0;i<2;i++)if(pair[i]>=0)close(pair[i]);
	if(received>=0)close(received);
	if(server>=0)ipcbus_destroy(server);
	if(client>=0)ipcbus_destroy(client);
}
