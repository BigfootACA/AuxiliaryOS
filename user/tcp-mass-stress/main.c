/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Concurrent TCP fan-out stress: one listener plus N clients exchange payloads
 * on loopback so both ends send and receive at once.
 */

#include<errno.h>
#include<coro.h>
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

typedef struct mass_server{
	int listener;
	coro_fd*adopted;
	int accepted,failures,finished;
}mass_server;

typedef struct mass_connection{
	mass_server*server;
	coro_fd*socket;
	uint32_t id;
}mass_connection;

static int coro_exchange(coro_fd*socket,uint32_t id,int is_server){
	uint8_t send_buf[MASS_PAYLOAD],recv_buf[MASS_PAYLOAD],expect[MASS_PAYLOAD];
	uint32_t peer_id;
	memset(send_buf,0,sizeof(send_buf));
	memcpy(send_buf,&id,sizeof(id));
	send_buf[4]=is_server?'S':'C';
	for(size_t i=5;i<sizeof(send_buf);i++)send_buf[i]=(uint8_t)(id+i);
	size_t committed=0;
	if(coro_write_all(socket,send_buf,sizeof(send_buf),CORO_NEVER,
	   &committed)<0||committed!=sizeof(send_buf))return -1;
	size_t received=0;
	while(received<sizeof(recv_buf)){
		ssize_t n=coro_read(socket,recv_buf+received,
			sizeof(recv_buf)-received,CORO_NEVER);
		if(n<0)return -1;
		if(!n){errno=EPIPE;return -1;}
		received+=(size_t)n;
	}
	memcpy(&peer_id,recv_buf,sizeof(peer_id));
	memset(expect,0,sizeof(expect));
	memcpy(expect,&peer_id,sizeof(peer_id));
	expect[4]=is_server?'C':'S';
	for(size_t i=5;i<sizeof(expect);i++)expect[i]=(uint8_t)(peer_id+i);
	if(memcmp(recv_buf,expect,sizeof(expect))){errno=EBADMSG;return -1;}
	return 0;
}

static int serve_coroutine(void*arg){
	mass_connection*connection=arg;
	int result=coro_exchange(connection->socket,connection->id,1);
	coro_fd_close(connection->socket);
	if(result)connection->server->failures++;
	connection->server->finished++;
	free(connection);
	return result;
}

static int server_root(void*arg){
	mass_server*server=arg;
	if(coro_fd_adopt(server->listener,&server->adopted)<0){
		close(server->listener);return -1;
	}
	coro_scope*scope=coro_scope_open(CORO_NEVER);
	if(!scope)return -1;
	while(server->accepted<MASS_CONNECTIONS){
		coro_fd*client=NULL;
		mass_connection*connection;
		if(coro_accept(server->adopted,NULL,NULL,CORO_NEVER,&client)<0)
			break;
		if(!(connection=calloc(1,sizeof(*connection)))){
			coro_fd_close(client);server->failures++;break;
		}
		connection->server=server;
		connection->socket=client;
		connection->id=(uint32_t)server->accepted;
		coro_options options={.name="tcp fanout",.run_cancelled=1};
		if(coro_spawn(scope,&options,serve_coroutine,connection,NULL)<0){
			coro_fd_close(client);free(connection);
			server->failures++;break;
		}
		server->accepted++;
	}
	if(coro_scope_join(scope)<0)server->failures++;
	if(coro_scope_close(scope)<0)server->failures++;
	coro_fd_close(server->adopted);
	return server->failures?-1:0;
}

static int run_server(void){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		.sin_port=htons(MASS_PORT),
	};
	int listener;
	int status=1;

	listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
	if(listener<0){
		printf("tcp-mass-stress: server socket: %s\n",strerror(errno));
		return 1;
	}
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
	mass_server server={.listener=listener};
	coro_config config={
		.poller="epoll",.max_tasks=MASS_CONNECTIONS+1,
		.max_stack_bytes=(MASS_CONNECTIONS+1)*CORO_STACK_DEFAULT,
		.stack_size=CORO_STACK_DEFAULT,
	};
	if(coro_run(&config,server_root,&server)<0)server.failures++;
	if(server.accepted!=MASS_CONNECTIONS||server.finished!=MASS_CONNECTIONS||
	   server.failures){
		printf(
			"tcp-mass-stress: server failed (accepted=%d failures=%d)\n",
			server.accepted,server.failures
		);
		return 1;
	}
	printf("tcp-mass-stress: server finished %d connections\n",server.finished);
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
