/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-http.h>
#include<errno.h>
#include<netinet/in.h>
#include<stdio.h>
#include<stdlib.h>
#include<unistd.h>
#include<fcntl.h>
#include<sys/resource.h>

static int exhausted[128];
static unsigned exhausted_count;

static int release_descriptors(void*arg){
	(void)arg;
	if(coro_sleep_until(coro_now()+50000000ULL)<0)return -errno;
	while(exhausted_count)close(exhausted[--exhausted_count]);
	return 0;
}

static int accept_exhaustion(coro_fd*listener){
	struct rlimit saved,limit;
	if(getrlimit(RLIMIT_NOFILE,&saved))return -1;
	limit=saved;limit.rlim_cur=64;
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(19082)};
	int peer=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	if(peer<0||connect(peer,(struct sockaddr*)&address,sizeof(address)))return -1;
	if(setrlimit(RLIMIT_NOFILE,&limit))return -1;
	for(;;){
		int fd=open("/dev/null",O_RDONLY|O_CLOEXEC);
		if(fd<0)break;
		if(exhausted_count==128){close(fd);return -1;}
		exhausted[exhausted_count++]=fd;
	}
	coro_scope*scope=coro_scope_open(CORO_NEVER);
	coro_fd*accepted=NULL;
	int result=-1;
	if(scope&&coro_spawn(scope,NULL,release_descriptors,NULL,NULL)==0){
		coro_deadline before=coro_now();
		result=coro_accept(listener,NULL,NULL,before+2000000000ULL,&accepted);
		if(coro_now()-before<10000000ULL)result=-1;
	}
	if(accepted)coro_fd_close(accepted);
	while(exhausted_count)close(exhausted[--exhausted_count]);
	close(peer);
	if(scope&&(coro_scope_join(scope)<0||coro_scope_close(scope)<0))result=-1;
	if(setrlimit(RLIMIT_NOFILE,&saved))result=-1;
	return result;
}

typedef struct http_test{
	unsigned entered,finished;
}http_test;

typedef struct serve_args{
	coro_fd*listener;
	const coro_http_config*settings;
}serve_args;

static uint16_t test_port;
static http_test test_state;

static int serve_task(void*data){
	serve_args*args=data;
	int r=coro_http_serve(args->listener,args->settings,CORO_NEVER);
	return r<0?-errno:0;
}

static int echo_handler(coro_fd*client,const struct sockaddr*peer,
	socklen_t peer_length,void*context
){
	http_test*state=context;
	if(!peer||peer_length<sizeof(struct sockaddr_in)||
	   peer->sa_family!=AF_INET)return EIO;
	state->entered++;
	char byte;
	ssize_t got=coro_read(client,&byte,1,CORO_NEVER);
	if(got!=1)return got<0?errno:EIO;
	if(coro_write_all(client,&byte,1,CORO_NEVER,NULL)<0)return errno;
	state->finished++;
	return 0;
}

static int client_task(void*arg){
	intptr_t send_byte=(intptr_t)arg;
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=test_port};
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	coro_fd*socket=NULL;
	if(fd<0||coro_fd_adopt(fd,&socket)<0)return -errno;
	int r=coro_connect(socket,(struct sockaddr*)&address,sizeof(address),CORO_NEVER);
	if(r<0)goto done;
	if(send_byte){
		char byte='x',reply;
		if(coro_write_all(socket,&byte,1,CORO_NEVER,NULL)<0||
		   coro_read(socket,&reply,1,CORO_NEVER)!=1||reply!=byte)r=-EIO;
		else r=0;
	}else{
		char byte;
		r=coro_read(socket,&byte,1,CORO_NEVER);
		if(r<0&&errno!=ECANCELED)r=-errno;
		else if(r>0)r=-EPROTO;
		else r=0;
	}
done:
	coro_fd_close(socket);
	return r;
}

static int listener_open(coro_fd**out,uint16_t port){
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(port)};
	if(fd<0||bind(fd,(struct sockaddr*)&address,sizeof(address))<0||
	   listen(fd,64)<0||coro_fd_adopt(fd,out)<0)return -1;
	test_port=address.sin_port;
	return 0;
}

static int run_clients(unsigned count){
	coro_scope*clients=coro_scope_open(coro_now()+10000000000ULL);
	if(!clients)return -1;
	for(unsigned i=0;i<count;i++)if(coro_spawn(clients,NULL,client_task,
	   (void*)(intptr_t)true,NULL)<0)return -1;
	if(coro_scope_join(clients)<0)return -1;
	if(coro_scope_close(clients)<0)return -1;
	return 0;
}

static int root(void*arg){
	(void)arg;
	coro_fd*listener=NULL;
	if(listener_open(&listener,19081)<0)return -errno;
	coro_http_config settings={
		.name="http test",.max_clients=8,.stack_size=48U*1024U,
		.context=&test_state,.handle=echo_handler,
	};
	serve_args serve={listener,&settings};
	coro_options options={.run_cancelled=1};
	coro_scope*server=coro_scope_open(CORO_NEVER);
	if(!server||coro_spawn(server,&options,serve_task,&serve,NULL)<0)return -1;
	for(unsigned i=0;i<256;i++)if(run_clients(1)<0)return -1;
	if(run_clients(64)<0)return -1;
	coro_scope_cancel(server);
	if(coro_scope_join(server)<0||coro_scope_close(server)<0)return -1;
	server=coro_scope_open(CORO_NEVER);
	if(!server||coro_spawn(server,&options,serve_task,&serve,NULL)<0)return -1;
	coro_scope*waiters=coro_scope_open(CORO_NEVER);
	if(!waiters)return -1;
	unsigned baseline=test_state.entered;
	for(unsigned i=0;i<8;i++)if(coro_spawn(waiters,NULL,client_task,
	   (void*)(intptr_t)false,NULL)<0)return -1;
	while(test_state.entered-baseline<8)if(coro_yield()<0)return -1;
	coro_scope_cancel(server);
	if(coro_scope_join(server)<0||coro_scope_close(server)<0)return -1;
	coro_scope_cancel(waiters);
	if(coro_scope_join(waiters)<0||coro_scope_close(waiters)<0)return -1;
	coro_fd_close(listener);
	return test_state.finished==320?0:-EIO;
}

static int pressure_root(void*arg){
	(void)arg;
	coro_fd*listener=NULL;
	if(listener_open(&listener,19082)<0)return -errno;
	int result=accept_exhaustion(listener);
	coro_fd_close(listener);
	return result;
}

int coro_http_test(void){
	coro_config config={.max_tasks=128,.max_stack_bytes=8U*1024U*1024U,
		.stack_size=48U*1024U};
	int pressure=coro_run(&config,pressure_root,NULL);
	if(pressure)printf("FAIL: listener did not recover after descriptor exhaustion\n");
	int result=coro_run(&config,root,NULL);
	if(result)printf("FAIL: sequential HTTP sessions exhausted the completion queue\n");
	result=result||pressure;
	printf("coro http adapter: %s (%u completed)\n",result?"FAIL":"PASS",
		test_state.finished);
	return result!=0;
}
