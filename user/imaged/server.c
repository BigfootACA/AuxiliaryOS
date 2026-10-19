/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * imaged's socket loop. One poll() covers the listening socket and every
 * client still sending its request; a request is answered as soon as it is
 * complete and the connection is closed. Decoding happens inline, so the
 * cache never needs a lock.
 */

#include"imaged.h"
#include<errno.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/socket.h>
#include<sys/un.h>

typedef struct imaged_client{
	int fd;
	size_t received;
	uint64_t deadline_ms;
	struct imaged_request request;
}imaged_client;

static uint64_t imaged_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

int imaged_listen(const char*path){
	struct sockaddr_un address;
	int fd,probe,saved;
	if(!path||!path[0]||strlen(path)>=sizeof(address.sun_path)){errno=ENAMETOOLONG;return -1;}
	memset(&address,0,sizeof(address));
	address.sun_family=AF_UNIX;
	strlcpy(address.sun_path,path,sizeof(address.sun_path));
	/* A socket that still answers belongs to a running daemon; only a dead one is replaced. */
	if((probe=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0))>=0){
		if(connect(probe,(const struct sockaddr*)&address,sizeof(address))==0){
			(void)close(probe);
			errno=EADDRINUSE;
			return -1;
		}
		(void)close(probe);
	}
	(void)unlink(path);
	if((fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0))<0)return -1;
	if(bind(fd,(const struct sockaddr*)&address,sizeof(address))<0||listen(fd,IMAGED_CLIENTS_MAX)<0){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	return fd;
}

static void imaged_send(int fd,const void*data,size_t size){
	const uint8_t*bytes=data;
	size_t done=0;
	/* A fresh socket's buffer holds a reply; a peer that went away is just dropped. */
	while(done<size){
		ssize_t sent=send(fd,bytes+done,size-done,MSG_NOSIGNAL|MSG_DONTWAIT);
		if(sent<0&&errno==EINTR)continue;
		if(sent<=0)return;
		done+=(size_t)sent;
	}
}

static void imaged_answer(imaged_cache*cache,imaged_client*client){
	struct imaged_reply reply;
	if(client->request.version==IMAGED_PROTOCOL_VERSION&&client->request.type==IMAGED_REQUEST_STATS){
		struct imaged_stats stats;
		imaged_cache_stats(cache,&stats);
		reply=(struct imaged_reply){.version=IMAGED_PROTOCOL_VERSION,.segment=-1};
		imaged_send(client->fd,&reply,sizeof(reply));
		imaged_send(client->fd,&stats,sizeof(stats));
		return;
	}
	(void)imaged_cache_lookup(cache,&client->request,&reply);
	imaged_send(client->fd,&reply,sizeof(reply));
}

static void imaged_drop(imaged_client*clients,size_t*count,size_t index){
	(void)close(clients[index].fd);
	clients[index]=clients[--*count];
}

int imaged_serve_socket(int listen_fd,imaged_cache*cache,volatile sig_atomic_t*stop){
	struct pollfd fds[IMAGED_CLIENTS_MAX+1U];
	imaged_client*clients;
	size_t count=0;
	int saved=0;
	if(listen_fd<0||!cache||!stop){errno=EINVAL;return -1;}
	/* Each client carries a whole request, too much for the stack together. */
	if(!(clients=calloc(IMAGED_CLIENTS_MAX,sizeof(*clients))))return -1;
	while(!*stop){
		uint64_t now=imaged_now_ms(),next=UINT64_MAX;
		int timeout=-1,ready;
		fds[0]=(struct pollfd){.fd=listen_fd,.events=count<IMAGED_CLIENTS_MAX?POLLIN:0};
		for(size_t index=0;index<count;index++){
			fds[index+1U]=(struct pollfd){.fd=clients[index].fd,.events=POLLIN};
			if(clients[index].deadline_ms<next)next=clients[index].deadline_ms;
		}
		if(next!=UINT64_MAX)timeout=next>now?(int)(next-now):0;
		ready=poll(fds,count+1U,timeout);
		if(ready<0){
			if(errno==EINTR)continue;
			saved=errno;
			break;
		}
		now=imaged_now_ms();
		/* Walk backwards so dropping a client never skips the next one. */
		for(size_t index=count;index-->0;){
			imaged_client*client=&clients[index];
			short events=fds[index+1U].revents;
			if(events&POLLIN){
				ssize_t got=recv(
					client->fd,(uint8_t*)&client->request+client->received,
					sizeof(client->request)-client->received,MSG_DONTWAIT
				);
				if(got>0)client->received+=(size_t)got;
				else if(got==0||(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)){
					imaged_drop(clients,&count,index);
					continue;
				}
				if(client->received==sizeof(client->request)){
					imaged_answer(cache,client);
					imaged_drop(clients,&count,index);
					continue;
				}
			}else if(events&(POLLERR|POLLHUP|POLLNVAL)){
				imaged_drop(clients,&count,index);
				continue;
			}
			if(now>=client->deadline_ms)imaged_drop(clients,&count,index);
		}
		if(fds[0].revents&POLLIN)while(count<IMAGED_CLIENTS_MAX){
			int fd=accept4(listen_fd,NULL,NULL,SOCK_CLOEXEC|SOCK_NONBLOCK);
			if(fd<0)break;
			clients[count++]=(imaged_client){
				.fd=fd,
				.deadline_ms=now+IMAGED_CLIENT_TIMEOUT_MS,
			};
		}
	}
	while(count)imaged_drop(clients,&count,count-1U);
	free(clients);
	if(saved){errno=saved;return -1;}
	return 0;
}

int imaged_serve(const char*socket_path,imaged_cache*cache,volatile sig_atomic_t*stop){
	int listen_fd,result,saved;
	if((listen_fd=imaged_listen(socket_path))<0)return -1;
	result=imaged_serve_socket(listen_fd,cache,stop);
	saved=errno;
	(void)close(listen_fd);
	(void)unlink(socket_path);
	errno=saved;
	return result;
}
