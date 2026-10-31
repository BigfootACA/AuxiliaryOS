/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<sys/epoll.h>
#include<unistd.h>
#include"dhcpd.h"

static void worker_cleanup(void*arg){
	dhcp_client*c=arg;
	if(c->packet)coro_fd_close(c->packet);
	else if(c->socket>=0)close(c->socket);
	c->packet=NULL;c->socket=-1;
	c->worker_running=false;
}

static int client_worker(void*arg){
	dhcp_client*c=arg;
	if(c->worker_stop){worker_cleanup(c);return 0;}
	if(coro_fd_adopt(c->socket,&c->packet)<0){
		worker_cleanup(c);
		return -errno;
	}
	coro_cleanup*cleanup;
	if(coro_cleanup_push(worker_cleanup,c,&cleanup)<0){
		worker_cleanup(c);
		return -errno;
	}
	while(!c->worker_stop){
		uint64_t next=dhcp_client_next_deadline(c);
		coro_deadline deadline=CORO_NEVER;
		uint64_t now=net_now_ms();
		if(next!=UINT64_MAX){
			uint64_t delay=next<=now?0:next-now;
			deadline=coro_now()+delay*1000000ULL;
		}
		int r=coro_wait_fd(c->packet,EPOLLIN,deadline,NULL);
		if(r<0){
			if(errno==ECANCELED||c->worker_stop)break;
			if(errno==EINTR||errno==ETIMEDOUT)r=0;
			else{
				dhcp_client_publish(c->owner,c,"error");
				break;
			}
		}
		if(r>=0&&dhcp_client_poll(c->owner,c,net_now_ms()))
			dhcp_client_publish(c->owner,c,"error");
		if(coro_checkpoint()<0)break;
	}
	return 0;
}

int dhcp_client_worker_start(dhcpd*d,dhcp_client*c){
	coro_options options={
		.name="dhcp client",.stack_size=CORO_STACK_DEFAULT,.run_cancelled=1,
	};
	if(c->worker)return 0;
	if(!d->workers)d->workers=coro_scope_open(CORO_NEVER);
	if(!d->workers)return errno;
	c->worker_stop=false;c->worker_running=true;
	if(coro_spawn(d->workers,&options,client_worker,c,NULL)<0){
		int error=errno;
		c->worker_running=false;
		return error;
	}
	c->worker=true;
	return 0;
}

int dhcp_client_worker_kick(dhcp_client*c){
	if(!c->worker||!c->packet)return 0;
	return coro_fd_interrupt(c->packet);
}

int dhcp_client_worker_stop(dhcpd*d,dhcp_client*c,bool release){
	if(!c->worker)return dhcp_client_stop(d,c,release);
	if(release)dhcp_client_release(d,c);
	c->worker_stop=true;
	if(c->packet){
		coro_fd_close(c->packet);
		c->packet=NULL;c->socket=-1;
	}
	while(c->worker_running)if(coro_yield()<0)return errno;
	c->worker=false;
	return dhcp_client_stop(d,c,false);
}

int dhcp_client_workers_close(dhcpd*d){
	if(!d->workers)return 0;
	int error=coro_scope_close(d->workers)<0?errno:0;
	d->workers=NULL;
	for(size_t i=0;i<d->nclients;i++)d->clients[i].worker=false;
	return error;
}
