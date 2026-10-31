/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<fcntl.h>
#include<netinet/in.h>
#include<poll.h>
#include<signal.h>
#include<stdlib.h>
#include<sys/wait.h>
#include<unistd.h>
#include"tests.h"

#define TELNET_TEST_CLIENTS 64
#define TELNET_RECONNECT_ATTEMPTS 1000

static int master_cleanup_root(void*arg){
	struct test_result*r=arg;
	coro_fd*owned[4]={0};
	int pair[2],master=-1,replacement=-1,remaining=-1,result=-1,error=0;
	if(pipe2(pair,O_CLOEXEC)<0)return -errno;
	for(unsigned i=0;i<sizeof(owned)/sizeof(owned[0]);i++){
		int fd=fcntl(pair[0],F_DUPFD_CLOEXEC,0);
		if(fd<0){error=errno;goto done;}
		if(coro_fd_adopt(fd,&owned[i])<0){error=errno;close(fd);goto done;}
	}
	if((master=fcntl(pair[0],F_DUPFD_CLOEXEC,0))<0){error=errno;goto done;}
	result=telnetd_test_master_cleanup(master,pair[1],&replacement,&remaining);
	error=errno;
	bool alive=replacement>=0&&fcntl(replacement,F_GETFD)>=0;
	test_check(r,result<0&&error==EAGAIN&&remaining==-1&&
		replacement==master&&alive,
		"failed pty adoption leaves a reused descriptor open during cleanup");
	if(alive)close(replacement);
	error=0;
done:
	for(unsigned i=0;i<sizeof(owned)/sizeof(owned[0]);i++)
		if(owned[i])coro_fd_close(owned[i]);
	close(pair[0]);close(pair[1]);
	return error?-error:0;
}

static int connect_client(uint16_t port){
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(port)};
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	if(fd<0)return -1;
	if(connect(fd,(struct sockaddr*)&address,sizeof(address))<0){
		close(fd);return -1;
	}
	return fd;
}

static int await_text(int fd,const char*text){
	size_t matched=0,length=strlen(text);
	for(unsigned attempts=0;attempts<200;attempts++){
		struct pollfd event={.fd=fd,.events=POLLIN};
		int r=poll(&event,1,10);
		if(r<0&&errno==EINTR)continue;
		if(r<=0)continue;
		char bytes[128];
		ssize_t got=recv(fd,bytes,sizeof(bytes),0);
		if(got<=0){return -1;}
		for(ssize_t i=0;i<got;i++){
			if(bytes[i]==text[matched]){
				if(++matched==length)return 0;
			}else matched=bytes[i]==text[0]?1:0;
		}
	}
	return -1;
}

static int client_ready(int fd){
	if(send(fd,"TELNET-READY",12,MSG_NOSIGNAL)!=12)return -1;
	return await_text(fd,"TELNET-READY");
}

int test_telnetd(void){
	struct test_result r={0};
	coro_config master_config={.max_tasks=1};
	test_check(&r,coro_run(&master_config,master_cleanup_root,&r)==0,
		"run pty adoption failure ownership test");
	test_check(&r,telnetd_test_listener_cloexec()==1,
		"telnet listener is close-on-exec before launcher startup");
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(29999)};
	int clients[TELNET_TEST_CLIENTS],status=0,connected=0,ready=0,listening=0;
	if(fd<0||bind(fd,(struct sockaddr*)&address,sizeof(address))<0){
		if(fd>=0)close(fd);
		return 1;
	}
	close(fd);
	pid_t child=fork();
	if(child<0)return 1;
	if(!child){
		setenv("CORO_TELNET_LOGIN","1",1);
		char*argv[]={"/bin/nettools","telnetd","-F","-b","127.0.0.1:29999",
			"-l","/bin/coro-selftest-child",NULL};
		execv(argv[0],argv);
		_exit(127);
	}
	for(unsigned i=0;i<200;i++){
		pid_t exited=waitpid(child,&status,WNOHANG);
		if(exited==child)break;
		int socket=connect_client(ntohs(address.sin_port));
		if(socket>=0){close(socket);listening=1;break;}
		usleep(10000);
	}
	test_check(&r,listening,"start the test telnetd instance");
	for(unsigned i=0;i<TELNET_TEST_CLIENTS;i++){
		clients[connected]=connect_client(ntohs(address.sin_port));
		if(clients[connected]<0)break;
		connected++;
	}
	test_check(&r,connected==TELNET_TEST_CLIENTS,
		"telnetd accepts many simultaneous clients");
	for(int i=0;i<connected;i++){
		if(client_ready(clients[i])==0)ready++;
	}
	test_check(&r,ready==TELNET_TEST_CLIENTS,
		"each accepted client reaches an isolated login session");
	for(int i=0;i<connected;i++)close(clients[i]);
	fd=-1;
	int replacement_ready=0;
	for(unsigned i=0;i<TELNET_RECONNECT_ATTEMPTS&&fd<0;i++){
		usleep(10000);
		fd=connect_client(ntohs(address.sin_port));
		if(fd>=0){
			replacement_ready=client_ready(fd)==0;
			if(!replacement_ready)close(fd),fd=-1;
		}
	}
	test_check(&r,fd>=0&&replacement_ready,
		"abrupt disconnects leave telnetd accepting clients");
	if(fd>=0)close(fd);
	kill(child,SIGTERM);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	test_check(&r,WIFSIGNALED(status)&&WTERMSIG(status)==SIGTERM,
		"stop the test telnetd instance");
	printf("nettools telnetd test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
