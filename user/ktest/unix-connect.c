/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<poll.h>
#include<pthread.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdio.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<unistd.h>

#define ROUNDS 20000U
#define CLOSERS 3U

extern void ktest_check(bool ok,const char*what);

struct acceptors{
	int listener;
	bool stop;
};

static void*accept_and_close(void*context){
	struct acceptors*acceptors=context;
	for(;;){
		int fd=accept(acceptors->listener,NULL,NULL);
		if(fd<0){
			if(errno==EINTR)continue;
			return NULL;
		}
		close(fd);
		if(__atomic_load_n(&acceptors->stop,__ATOMIC_ACQUIRE))return NULL;
	}
}

/* The other end is closed, and freed, as soon as it can be: often before connect() is back. */
static void connect_to_closers(void){
	struct sockaddr_un name={.sun_family=AF_UNIX};
	struct acceptors acceptors={.listener=socket(AF_UNIX,SOCK_STREAM,0)};
	pthread_t threads[CLOSERS];
	unsigned started=0,round=0,quiet=0,failed=0;
	int length=snprintf(name.sun_path+1,sizeof(name.sun_path)-1,"ktest-unix-connect-%d",(int)getpid());
	socklen_t size=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+1U+(unsigned)length);
	bool ready=acceptors.listener>=0&&!bind(acceptors.listener,(struct sockaddr*)&name,size)&&!listen(acceptors.listener,16);
	ktest_check(ready,"listen for connections to close at once");
	if(!ready){
		if(acceptors.listener>=0)close(acceptors.listener);
		return;
	}
	while(started<CLOSERS&&!pthread_create(&threads[started],NULL,accept_and_close,&acceptors))started++;
	for(;started&&round<ROUNDS&&quiet<3;round++){
		int fd=socket(AF_UNIX,SOCK_STREAM,0);
		if(fd<0||connect(fd,(struct sockaddr*)&name,size)){
			failed++;
			if(fd>=0)close(fd);
			break;
		}
		struct pollfd ended={.fd=fd,.events=POLLIN};
		/* Lost, it leaves a reader waiting for data for good. */
		if(poll(&ended,1,2000)!=1||!(ended.revents&POLLIN))quiet++;
		close(fd);
	}
	ktest_check(started==CLOSERS&&!failed&&round==ROUNDS,"connect to one that closes at once, again and again");
	ktest_check(!quiet,"each connection says that the other end closed it");
	/* One more each, to have them look. */
	__atomic_store_n(&acceptors.stop,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<started;i++){
		int fd=socket(AF_UNIX,SOCK_STREAM,0);
		if(fd<0)continue;
		(void)connect(fd,(struct sockaddr*)&name,size);
		close(fd);
	}
	for(unsigned i=0;i<started;i++)pthread_join(threads[i],NULL);
	close(acceptors.listener);
}

void test_unix_connect(void){
	connect_to_closers();
}
