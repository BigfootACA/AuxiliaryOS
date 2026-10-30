/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<poll.h>
#include<initdata.h>
#include"private.h"

typedef struct poll_state{
	struct pollfd*fds;
	uint64_t*ids;
	size_t count,capacity;
}poll_state;

static int create(coro_loop*l){
	l->poll_state=calloc(1,sizeof(poll_state));
	return l->poll_state?0:-1;
}

static void destroy(coro_loop*l){
	poll_state*p=l->poll_state;
	free(p->fds);free(p->ids);free(p);
}

static int control(coro_loop*l,int op,int fd,unsigned events,uint64_t id){
	poll_state*p=l->poll_state;
	size_t i;
	for(i=0;i<p->count&&p->fds[i].fd!=fd;i++);
	if(i<p->count){
		if(op==EPOLL_CTL_ADD)return __coro_fail(EEXIST);
		if(op==EPOLL_CTL_DEL){p->count--;p->fds[i]=p->fds[p->count];p->ids[i]=p->ids[p->count];return 0;}
		if(op!=EPOLL_CTL_MOD)return __coro_fail(EINVAL);
	}else{
		if(op!=EPOLL_CTL_ADD)return __coro_fail(ENOENT);
		if(p->count==p->capacity){
			size_t cap=p->capacity?p->capacity*2:16;
			if(cap>l->config.max_tasks*4+32)cap=l->config.max_tasks*4+32;
			if(cap<=p->count)return __coro_fail(EAGAIN);
			struct pollfd*fds=malloc(cap*sizeof(*fds));
			uint64_t*ids=malloc(cap*sizeof(*ids));
			if(!fds||!ids){free(fds);free(ids);return __coro_fail(ENOMEM);}
			if(p->count){memcpy(fds,p->fds,p->count*sizeof(*fds));memcpy(ids,p->ids,p->count*sizeof(*ids));}
			free(p->fds);free(p->ids);
			p->fds=fds,p->ids=ids,p->capacity=cap;
		}
		p->count++;
	}
	p->fds[i]=(struct pollfd){.fd=fd,.events=(short)events};
	p->ids[i]=id;
	return 0;
}

static int wait(coro_loop*l,struct epoll_event*events,int count,int timeout){
	poll_state*p=l->poll_state;
	int result=poll(p->fds,p->count,timeout);
	if(result<=0)return result;
	int done=0;
	for(size_t i=0;i<p->count&&done<count;i++)if(p->fds[i].revents){
		events[done++]=(struct epoll_event){.events=p->fds[i].revents,.data.u64=p->ids[i]};
	}
	return done;
}

static const coro_poller poller={.name="poll",.priority=10,.create=create,.destroy=destroy,.control=control,.wait=wait};
USER_INITDATA(coro_poll,USER_INITDATA_CORO_POLLER,&poller);
