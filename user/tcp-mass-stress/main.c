/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Concurrent TCP fan-out stress: one listener plus N clients exchange payloads
 * on loopback so both ends send and receive at once.
 */

#include<errno.h>
#include<netinet/in.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<unistd.h>

#define MASS_CONNECTIONS 512
#define MASS_PAYLOAD 256
#define MASS_PORT 19080

static int full_write(int fd,const void*buffer,size_t length){
	const uint8_t*bytes=buffer;
	size_t done=0;
	while(done<length){
		ssize_t got=write(fd,bytes+done,length-done);
		if(got<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(got==0){
			errno=EPIPE;
			return -1;
		}
		done+=(size_t)got;
	}
	return 0;
}

static int full_read(int fd,void*buffer,size_t length){
	uint8_t*bytes=buffer;
	size_t done=0;
	while(done<length){
		ssize_t got=read(fd,bytes+done,length-done);
		if(got<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(got==0){
			errno=EPIPE;
			return -1;
		}
		done+=(size_t)got;
	}
	return 0;
}

static int exchange(int fd,uint32_t id,int is_server){
	uint8_t send_buf[MASS_PAYLOAD];
	uint8_t recv_buf[MASS_PAYLOAD];
	uint8_t expect[MASS_PAYLOAD];
	uint32_t peer_id;
	size_t i;

	memset(send_buf,0,sizeof(send_buf));
	memcpy(send_buf,&id,sizeof(id));
	send_buf[4]=is_server?(uint8_t)'S':(uint8_t)'C';
	for(i=5;i<sizeof(send_buf);i++)send_buf[i]=(uint8_t)(id+i);

	if(full_write(fd,send_buf,sizeof(send_buf))<0)return -1;
	if(full_read(fd,recv_buf,sizeof(recv_buf))<0)return -1;

	memcpy(&peer_id,recv_buf,sizeof(peer_id));
	memset(expect,0,sizeof(expect));
	memcpy(expect,&peer_id,sizeof(peer_id));
	expect[4]=is_server?(uint8_t)'C':(uint8_t)'S';
	for(i=5;i<sizeof(expect);i++)expect[i]=(uint8_t)(peer_id+i);
	if(memcmp(recv_buf,expect,sizeof(expect))!=0){
		errno=EBADMSG;
		return -1;
	}
	return 0;
}

static int serve_one(int client,uint32_t id){
	int status=exchange(client,id,1);
	close(client);
	return status;
}

static int run_server(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		.sin_port=htons(MASS_PORT),
	};
	pid_t children[MASS_CONNECTIONS];
	int listener;
	int accepted=0;
	int failures=0;
	int pending=0;
	int status;
	int i;
	pid_t child;

	listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
	if(listener<0){
		printf("tcp-mass-stress: server socket: %s\n",strerror(errno));
		return 1;
	}
	status=1;
	if(setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&status,sizeof(status))<0){
		printf("tcp-mass-stress: SO_REUSEADDR: %s\n",strerror(errno));
		close(listener);
		return 1;
	}
	if(bind(listener,(struct sockaddr*)&address,sizeof(address))<0){
		printf("tcp-mass-stress: bind: %s\n",strerror(errno));
		close(listener);
		return 1;
	}
	if(listen(listener,MASS_CONNECTIONS)<0){
		printf("tcp-mass-stress: listen: %s\n",strerror(errno));
		close(listener);
		return 1;
	}
	printf("tcp-mass-stress: server ready on 127.0.0.1:%d\n",MASS_PORT);
	fflush(stdout);

	while(accepted<MASS_CONNECTIONS){
		int client=accept(listener,NULL,NULL);
		if(client<0){
			if(errno==EINTR)continue;
			printf("tcp-mass-stress: accept: %s\n",strerror(errno));
			failures++;
			break;
		}
		child=fork();
		if(child<0){
			printf("tcp-mass-stress: server fork: %s\n",strerror(errno));
			close(client);
			failures++;
			break;
		}
		if(child==0){
			close(listener);
			_exit(serve_one(client,(uint32_t)accepted)==0?0:1);
		}
		close(client);
		children[accepted++]=child;
		pending++;
		while(pending>64){
			child=-1;
			for(i=0;i<accepted;i++){
				if(children[i]<=0)continue;
				if(waitpid(children[i],&status,WNOHANG)>0){
					child=children[i];
					children[i]=-1;
					break;
				}
			}
			if(child<=0){
				usleep(1000);
				continue;
			}
			pending--;
			if(!WIFEXITED(status)||WEXITSTATUS(status)!=0)failures++;
		}
	}
	close(listener);
	for(i=0;i<accepted;i++){
		if(children[i]<=0)continue;
		do child=waitpid(children[i],&status,0);while(child<0&&errno==EINTR);
		if(child<0||!WIFEXITED(status)||WEXITSTATUS(status)!=0)failures++;
		pending--;
	}
	if(accepted!=MASS_CONNECTIONS||failures!=0){
		printf(
			"tcp-mass-stress: server failed (accepted=%d failures=%d)\n",
			accepted,failures
		);
		return 1;
	}
	printf("tcp-mass-stress: server finished %d connections\n",accepted);
	return 0;
}

static int run_client(uint32_t id){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		.sin_port=htons(MASS_PORT),
	};
	int fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
	int status;

	if(fd<0)return 1;
	for(;;){
		status=connect(fd,(struct sockaddr*)&address,sizeof(address));
		if(status==0)break;
		if(errno==EINTR)continue;
		if(errno==ECONNREFUSED||errno==EAGAIN||errno==EWOULDBLOCK){
			usleep(1000);
			continue;
		}
		close(fd);
		return 1;
	}
	status=exchange(fd,id,0);
	close(fd);
	return status==0?0:1;
}

static int run_clients(void){
	pid_t children[MASS_CONNECTIONS];
	int launched=0;
	int pending=0;
	int failures=0;
	int status;
	int i;
	pid_t child;

	while(launched<MASS_CONNECTIONS){
		child=fork();
		if(child<0){
			printf("tcp-mass-stress: client fork: %s\n",strerror(errno));
			failures++;
			break;
		}
		if(child==0)_exit(run_client((uint32_t)launched));
		children[launched++]=child;
		pending++;
		while(pending>64){
			child=-1;
			for(i=0;i<launched;i++){
				if(children[i]<=0)continue;
				if(waitpid(children[i],&status,WNOHANG)>0){
					child=children[i];
					children[i]=-1;
					break;
				}
			}
			if(child<=0){
				usleep(1000);
				continue;
			}
			pending--;
			if(!WIFEXITED(status)||WEXITSTATUS(status)!=0)failures++;
		}
	}
	for(i=0;i<launched;i++){
		if(children[i]<=0)continue;
		do child=waitpid(children[i],&status,0);while(child<0&&errno==EINTR);
		if(child<0||!WIFEXITED(status)||WEXITSTATUS(status)!=0)failures++;
		pending--;
	}
	if(launched!=MASS_CONNECTIONS||failures!=0){
		printf(
			"tcp-mass-stress: clients failed (launched=%d failures=%d)\n",
			launched,failures
		);
		return 1;
	}
	printf("tcp-mass-stress: clients finished %d connections\n",launched);
	return 0;
}

int tcp_mass_stress_main(int argc,char**argv){
	pid_t server;
	int status=0;
	int server_status;
	int client_status;
	pid_t waited;

	(void)argc;
	(void)argv;
	printf(
		"tcp-mass-stress: starting %d mutual TCP exchanges on loopback\n",
		MASS_CONNECTIONS
	);
	fflush(stdout);
	server=fork();
	if(server<0){
		printf("tcp-mass-stress: fork: %s\n",strerror(errno));
		return 1;
	}
	if(server==0)_exit(run_server());

	usleep(50000);
	client_status=run_clients();
	do waited=waitpid(server,&status,0);while(waited<0&&errno==EINTR);
	if(waited!=server){
		printf("tcp-mass-stress: waitpid server: %s\n",strerror(errno));
		server_status=1;
	}else server_status=(!WIFEXITED(status)||WEXITSTATUS(status)!=0)?1:0;
	if(client_status!=0||server_status!=0){
		printf(
			"tcp-mass-stress: failed (client=%d server=%d)\n",
			client_status,server_status
		);
		return 1;
	}
	printf("tcp-mass-stress: %d mutual TCP streams passed\n",MASS_CONNECTIONS);
	return 0;
}
