/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<initdata.h>
#include"private.h"

int __coro_poll_init(coro_loop*l){
	const char*name=l->config.poller;
	const coro_poller*selected=NULL;
	USER_INITDATA_FOREACH(USER_INITDATA_CORO_POLLER,item){
		const coro_poller*p=item->value;
		if(name?strcmp(p->name,name):selected&&selected->priority>=p->priority)continue;
		selected=p;
	}
	if(!selected)return __coro_fail(ENOTSUP);
	l->poller=selected;
	return selected->create(l);
}

int __coro_poll_control(coro_loop*l,int op,int fd,unsigned events,uint64_t id){
	return l->poller->control(l,op,fd,events,id);
}
