/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-sync.h>
#include"private.h"

typedef struct coro_wait_queue{
	coro_loop*loop;
	coro_task*head,*tail;
}coro_wait_queue;

struct coro_channel{
	coro_wait_queue send,receive;
	size_t capacity,item_size,head,count;
	bool closed;
	unsigned active;
	coro_cleanup*cleanup;
	unsigned char data[];
};

struct coro_mutex{
	coro_wait_queue wait;
	coro_task*owner;
	coro_cleanup*cleanup;
	coro_mutex*held_next;
	unsigned active;
};

struct coro_condition{coro_wait_queue wait;coro_cleanup*cleanup;unsigned active;};

static void channel_cleanup(void*arg){
	coro_channel*c=arg;
	c->cleanup=NULL;
	coro_channel_destroy(c);
}

static void mutex_cleanup(void*arg){
	coro_mutex*m=arg;
	m->cleanup=NULL;
	m->owner=NULL;
	coro_mutex_destroy(m);
}

static void condition_cleanup(void*arg){
	coro_condition*c=arg;
	c->cleanup=NULL;
	coro_condition_destroy(c);
}

static void queue_remove(coro_task*t){
	coro_wait_queue*q=t->wait_object;
	coro_task**p=&q->head,*previous=NULL;
	while(*p&&*p!=t){previous=*p;p=&(*p)->wait_next;}
	if(*p)*p=t->wait_next;
	if(q->tail==t)q->tail=previous;
	t->wait_next=NULL;
}

static int queue_wait(coro_wait_queue*q,coro_deadline deadline){
	coro_loop*l=__coro_loop();
	if(!l||!l->current||q->loop!=l)return __coro_fail(EINVAL);
	coro_task*t=l->current;
	t->wait_next=NULL;
	if(q->tail)q->tail->wait_next=t;
	else q->head=t;
	q->tail=t;
	t->wait_object=q,t->unlink=queue_remove;
	int r=__coro_suspend(CORO_WAIT_QUEUE,__coro_deadline(deadline)),error=errno;
	if(t->unlink)__coro_unlink(t,r<0?error:0);
	errno=error;
	return r;
}

static void queue_wake(coro_wait_queue*q,int all,int error){
	do{
		if(!q->head)break;
		__coro_wake(q->head,error);
	}while(all);
}

coro_channel*coro_channel_create(size_t capacity,size_t item_size){
	coro_loop*l=__coro_loop();
	if(!l||!capacity||!item_size||capacity>65536||item_size>65536||
		capacity>(1024U*1024U)/item_size){errno=EINVAL;return NULL;}
	coro_channel*c=calloc(1,sizeof(*c)+capacity*item_size);
	if(!c)return NULL;
	c->send.loop=c->receive.loop=l;
	c->capacity=capacity,c->item_size=item_size;
	if(coro_cleanup_push(channel_cleanup,c,&c->cleanup)<0){free(c);return NULL;}
	return c;
}

static int channel_send(coro_channel*c,const void*item,coro_deadline deadline){
	if(!c||!item||c->send.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	while(c->count==c->capacity&&!c->closed)if(queue_wait(&c->send,deadline)<0)return -1;
	if(c->closed)return __coro_fail(EPIPE);
	memcpy(c->data+((c->head+c->count)%c->capacity)*c->item_size,item,c->item_size);
	c->count++;
	queue_wake(&c->receive,0,0);
	return 0;
}

static int channel_receive(coro_channel*c,void*item,coro_deadline deadline){
	if(!c||!item||c->receive.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	while(!c->count&&!c->closed)if(queue_wait(&c->receive,deadline)<0)return -1;
	if(!c->count)return __coro_fail(EPIPE);
	memcpy(item,c->data+c->head*c->item_size,c->item_size);
	c->head=(c->head+1)%c->capacity,c->count--;
	queue_wake(&c->send,0,0);
	return 0;
}

int coro_channel_send(coro_channel*c,const void*item,coro_deadline deadline){
	if(!c||c->send.loop!=__coro_loop())return __coro_fail(EINVAL);
	c->active++;
	int r=channel_send(c,item,deadline),error=errno;
	c->active--;
	errno=error;
	return r;
}

int coro_channel_receive(coro_channel*c,void*item,coro_deadline deadline){
	if(!c||c->receive.loop!=__coro_loop())return __coro_fail(EINVAL);
	c->active++;
	int r=channel_receive(c,item,deadline),error=errno;
	c->active--;
	errno=error;
	return r;
}

int coro_channel_close(coro_channel*c){
	if(!c||c->send.loop!=__coro_loop())return __coro_fail(EINVAL);
	c->closed=true;
	queue_wake(&c->send,1,EPIPE);
	queue_wake(&c->receive,1,0);
	return 0;
}

int coro_channel_destroy(coro_channel*c){
	if(!c||c->send.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(c->active||c->send.head||c->receive.head)return __coro_fail(EBUSY);
	if(c->cleanup)__coro_cleanup_remove(c->cleanup);
	free(c);
	return 0;
}

coro_mutex*coro_mutex_create(void){
	if(!__coro_loop()){errno=EINVAL;return NULL;}
	coro_mutex*m=calloc(1,sizeof(*m));
	if(m)m->wait.loop=__coro_loop();
	if(m&&coro_cleanup_push(mutex_cleanup,m,&m->cleanup)<0){free(m);return NULL;}
	return m;
}

static int mutex_lock(coro_mutex*m,coro_deadline deadline){
	coro_loop*l=__coro_loop();
	if(!m||!l||!l->current||m->wait.loop!=l)return __coro_fail(EINVAL);
	if(m->owner==l->current)return __coro_fail(EDEADLK);
	if(coro_checkpoint()<0)return -1;
	if(m->owner){
		if(queue_wait(&m->wait,deadline)<0){
			int error=errno;
			if(m->owner==l->current)coro_mutex_unlock(m);
			return __coro_fail(error);
		}
		if(coro_checkpoint()<0){
			int error=errno;
			coro_mutex_unlock(m);
			return __coro_fail(error);
		}
	}else{
		m->owner=l->current;
		m->held_next=l->current->held_mutexes;
		l->current->held_mutexes=m;
	}
	return 0;
}

int coro_mutex_lock(coro_mutex*m,coro_deadline deadline){
	if(!m||m->wait.loop!=__coro_loop())return __coro_fail(EINVAL);
	m->active++;
	int r=mutex_lock(m,deadline),error=errno;
	m->active--;
	errno=error;
	return r;
}

int coro_mutex_unlock(coro_mutex*m){
	coro_loop*l=__coro_loop();
	if(!m||!l||!l->current||m->wait.loop!=l||m->owner!=l->current)return __coro_fail(EPERM);
	coro_mutex**p=&l->current->held_mutexes;
	while(*p&&*p!=m)p=&(*p)->held_next;
	if(!*p)return __coro_fail(EINVAL);
	*p=m->held_next;
	m->owner=m->wait.head;
	m->held_next=NULL;
	if(m->owner){
		m->held_next=m->owner->held_mutexes;
		m->owner->held_mutexes=m;
	}
	queue_wake(&m->wait,0,0);
	return 0;
}

void __coro_mutex_release_all(coro_task*t){
	while(t->held_mutexes)coro_mutex_unlock(t->held_mutexes);
}

int coro_mutex_destroy(coro_mutex*m){
	if(!m||m->wait.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(m->active||m->owner||m->wait.head)return __coro_fail(EBUSY);
	if(m->cleanup)__coro_cleanup_remove(m->cleanup);
	free(m);
	return 0;
}

coro_condition*coro_condition_create(void){
	if(!__coro_loop()){errno=EINVAL;return NULL;}
	coro_condition*c=calloc(1,sizeof(*c));
	if(c)c->wait.loop=__coro_loop();
	if(c&&coro_cleanup_push(condition_cleanup,c,&c->cleanup)<0){free(c);return NULL;}
	return c;
}

int coro_condition_wait(coro_condition*c,coro_mutex*m,coro_deadline deadline){
	if(!c||!m||c->wait.loop!=__coro_loop()||m->wait.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	c->active++,m->active++;
	if(coro_mutex_unlock(m)<0){c->active--;m->active--;return -1;}
	int r=queue_wait(&c->wait,deadline),error=errno;
	coro_task*t=__coro_loop()->current;
	t->shield++;
	if(coro_mutex_lock(m,CORO_NEVER)<0){r=-1;error=errno;}
	t->shield--;
	c->active--,m->active--;
	return r<0?__coro_fail(error):0;
}

int coro_condition_signal(coro_condition*c,int all){
	if(!c||c->wait.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	queue_wake(&c->wait,all,0);
	return 0;
}

int coro_condition_destroy(coro_condition*c){
	if(!c||c->wait.loop!=__coro_loop())return __coro_fail(EINVAL);
	if(c->active||c->wait.head)return __coro_fail(EBUSY);
	if(c->cleanup)__coro_cleanup_remove(c->cleanup);
	free(c);
	return 0;
}
