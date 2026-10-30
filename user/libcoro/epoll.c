/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<initdata.h>
#include"private.h"

static int create(coro_loop*l){
	int*fd=malloc(sizeof(*fd));
	if(!fd)return -1;
	if((*fd=epoll_create1(EPOLL_CLOEXEC))<0){free(fd);return -1;}
	l->poll_state=fd;
	return 0;
}

static void destroy(coro_loop*l){close(*(int*)l->poll_state);free(l->poll_state);}

static int control(coro_loop*l,int op,int fd,unsigned events,uint64_t id){
	struct epoll_event event={.events=events,.data.u64=id};
	return epoll_ctl(*(int*)l->poll_state,op,fd,&event);
}

static int wait(coro_loop*l,struct epoll_event*events,int count,int timeout){
	return epoll_wait(*(int*)l->poll_state,events,count,timeout);
}

static const coro_poller poller={.name="epoll",.priority=100,.create=create,.destroy=destroy,.control=control,.wait=wait};
USER_INITDATA(coro_epoll,USER_INITDATA_CORO_POLLER,&poller);
