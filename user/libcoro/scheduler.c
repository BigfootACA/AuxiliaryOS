/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<limits.h>
#include<pthread.h>
#include"private.h"

int __coro_fail(int error){errno=error;return -1;}

coro_loop*__coro_loop(void){return __pthread_coro_get();}

coro_deadline coro_now(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+ts.tv_nsec;
}

coro_deadline __coro_deadline(coro_deadline requested){
	coro_loop*l=__coro_loop();
	if(l&&l->current){
		coro_task*t=l->current;
		if(t->shield)return requested;
		coro_deadline limit=t->scopes?t->scopes->deadline:t->scope->deadline;
		if(limit<requested)requested=limit;
	}
	return requested;
}

static void ready(coro_task*t){
	coro_loop*l=t->loop;
	t->state=CORO_READY;
	t->ready_next=NULL;
	if(l->ready_tail)l->ready_tail->ready_next=t;
	else l->ready=t;
	l->ready_tail=t;
}

static void heap_swap(coro_loop*l,size_t a,size_t b){
	coro_task*t=l->heap[a];
	l->heap[a]=l->heap[b];
	l->heap[b]=t;
	l->heap[a]->heap_index=a;
	l->heap[b]->heap_index=b;
}

static void heap_up(coro_loop*l,size_t i){
	while(i&&l->heap[i]->deadline<l->heap[(i-1)/2]->deadline){
		heap_swap(l,i,(i-1)/2);
		i=(i-1)/2;
	}
}

static void heap_remove(coro_task*t){
	coro_loop*l=t->loop;
	size_t i=t->heap_index;
	if(i==SIZE_MAX)return;
	t->heap_index=SIZE_MAX;
	if(i==--l->heap_count)return;
	l->heap[i]=l->heap[l->heap_count];
	l->heap[i]->heap_index=i;
	if(i&&l->heap[i]->deadline<l->heap[(i-1)/2]->deadline){heap_up(l,i);return;}
	for(;;){
		size_t child=i*2+1;
		if(child>=l->heap_count)break;
		if(child+1<l->heap_count&&l->heap[child+1]->deadline<l->heap[child]->deadline)child++;
		if(l->heap[i]->deadline<=l->heap[child]->deadline)break;
		heap_swap(l,i,child);
		i=child;
	}
}

void __coro_unlink(coro_task*t,int error){
	t->wake_error=error;
	void(*unlink)(coro_task*)=t->unlink;
	t->unlink=NULL;
	if(unlink)unlink(t);
	t->wait_object=NULL;
}

void __coro_wake(coro_task*t,int error){
	if(t->state!=CORO_WAITING)return;
	t->state=CORO_WAKING;
	heap_remove(t);
	__coro_unlink(t,error);
	ready(t);
}

int __coro_suspend(enum coro_wait wait,coro_deadline deadline){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	if(!t)return __coro_fail(EINVAL);
	int error=l->cleaning||t->state!=CORO_RUNNING?EINVAL:
		t->cancelled&&!t->shield?ECANCELED:
		wait!=CORO_WAIT_TIMER&&deadline!=CORO_NEVER&&
		deadline<=coro_now()?ETIMEDOUT:0;
	if(error){__coro_unlink(t,error);return __coro_fail(error);}
	if(deadline!=CORO_NEVER){
		t->deadline=deadline;
		t->heap_index=l->heap_count;
		l->heap[l->heap_count++]=t;
		heap_up(l,t->heap_index);
	}
	t->wait=wait;
	t->state=CORO_WAITING;
	__coro_switch(&t->frame,&l->scheduler);
	t->wait=CORO_WAIT_NONE;
	t->deadline=CORO_NEVER;
	return t->wake_error?__coro_fail(t->wake_error):0;
}

int coro_yield(void){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	if(!t||l->cleaning||t->state!=CORO_RUNNING)return __coro_fail(EINVAL);
	if(t->cancelled&&!t->shield)return __coro_fail(ECANCELED);
	ready(t);
	__coro_switch(&t->frame,&l->scheduler);
	return t->cancelled&&!t->shield?__coro_fail(ECANCELED):0;
}

int coro_checkpoint(void){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	if(!t||l->cleaning||t->state!=CORO_RUNNING)return __coro_fail(EINVAL);
	if(t->cancelled&&!t->shield)return __coro_fail(ECANCELED);
	if(!t->shield&&__coro_deadline(CORO_NEVER)<=coro_now())return __coro_fail(ETIMEDOUT);
	t->last_checkpoint=coro_now();
	if(++t->operations>=32||t->transferred>=65536||coro_now()-t->started>=1000000)return coro_yield();
	return 0;
}

int coro_sleep_until(coro_deadline deadline){
	if(coro_checkpoint()<0)return -1;
	if(deadline<=coro_now())return 0;
	coro_deadline effective=__coro_deadline(deadline);
	int r=__coro_suspend(CORO_WAIT_TIMER,effective);
	if(!r&&effective<deadline)return __coro_fail(ETIMEDOUT);
	return r;
}

void __coro_cancel(coro_task*t){
	if(t->state==CORO_DONE||t->cancelled)return;
	t->cancelled=true;
	for(coro_scope*s=t->scopes;s;s=s->next)coro_scope_cancel(s);
	if(!t->shield)__coro_wake(t,ECANCELED);
}

void coro_scope_cancel(coro_scope*s){
	if(!s||s->loop!=__coro_loop())return;
	s->cancelled=s->closed=true;
	for(coro_task*t=s->children;t;t=t->next)__coro_cancel(t);
}

coro_scope*coro_scope_open(coro_deadline deadline){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	coro_scope*s;
	if(!t){errno=EINVAL;return NULL;}
	if(coro_checkpoint()<0)return NULL;
	if(t->scope_count>=64){errno=EAGAIN;return NULL;}
	unsigned depth=0;
	for(coro_scope*p=t->scope;p&&p->owner;p=p->owner->scope)if(++depth>=64){errno=ELOOP;return NULL;}
	if(!(s=calloc(1,sizeof(*s))))return NULL;
	s->loop=l,s->owner=t,s->deadline=__coro_deadline(deadline);
	s->next=t->scopes;
	t->scopes=s;
	t->scope_count++;
	return s;
}

static void scope_unlink(coro_task*t){
	coro_scope*s=t->wait_object;
	if(s->waiter==t)s->waiter=NULL;
}

int coro_scope_join(coro_scope*s){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	int error=0;
	if(!t||!s||s->owner!=t||l->cleaning)return __coro_fail(EINVAL);
	s->closed=true;
	if(t->cancelled&&!t->shield){error=ECANCELED;coro_scope_cancel(s);}
	while(s->live){
		t->shield++;
		s->waiter=t;
		t->wait_object=s,t->unlink=scope_unlink;
		int r=__coro_suspend(CORO_WAIT_SCOPE,error?CORO_NEVER:s->deadline);
		if(t->unlink)__coro_unlink(t,r<0?errno:0);
		t->shield--;
		if(r<0){error=errno;coro_scope_cancel(s);}
		if(t->cancelled&&!error){error=ECANCELED;coro_scope_cancel(s);}
	}
	if(!error&&s->deadline<=coro_now())error=ETIMEDOUT;
	if(!error)error=s->error;
	return error?__coro_fail(error):0;
}

int coro_scope_close(coro_scope*s){
	coro_loop*l=__coro_loop();
	if(!l||!l->current||!s||s->owner!=l->current||l->cleaning)return __coro_fail(EINVAL);
	coro_scope_cancel(s);
	int r=coro_scope_join(s),error=errno;
	if(s->live||s->children)return __coro_fail(EBUSY);
	__coro_bus_scope_close(s);
	coro_scope**p=&s->owner->scopes;
	while(*p!=s)p=&(*p)->next;
	*p=s->next;
	s->owner->scope_count--;
	free(s);
	errno=error;
	return r;
}

int coro_cleanup_push(void(*fn)(void*),void*arg,coro_cleanup**out){
	coro_loop*l=__coro_loop();
	coro_cleanup*c;
	if(!l||!l->current||!fn||!out||l->cleaning)return __coro_fail(EINVAL);
	if(l->current->cleanup_count>=256)return __coro_fail(EAGAIN);
	if(!(c=malloc(sizeof(*c))))return -1;
	c->fn=fn,c->arg=arg,c->next=l->current->cleanup;
	c->owner=l->current;
	l->current->cleanup=c;
	l->current->cleanup_count++;
	*out=c;
	return 0;
}

int __coro_cleanup_remove(coro_cleanup*c){
	coro_loop*l=__coro_loop();
	if(!c||!l||c->owner->loop!=l)return __coro_fail(EINVAL);
	coro_cleanup**p=&c->owner->cleanup;
	while(*p&&*p!=c)p=&(*p)->next;
	if(!*p)return __coro_fail(EINVAL);
	*p=c->next;
	c->owner->cleanup_count--;
	free(c);
	return 0;
}

int coro_cleanup_pop(coro_cleanup*c,int run){
	coro_loop*l=__coro_loop();
	if(!l||!l->current||l->cleaning||l->current->cleanup!=c)return __coro_fail(EINVAL);
	l->current->cleanup=c->next;
	l->current->cleanup_count--;
	if(run){l->cleaning=true;c->fn(c->arg);l->cleaning=false;}
	free(c);
	return 0;
}

static void task_entry(void*arg){
	coro_task*t=arg;
	coro_loop*l=t->loop;
	t->result=t->cancelled&&!t->run_cancelled?-ECANCELED:t->fn(t->arg);
	__coro_unlink(t,ECANCELED);
	t->shield++;
	while(t->scopes)coro_scope_close(t->scopes);
	__coro_mutex_release_all(t);
	while(t->cleanup)coro_cleanup_pop(t->cleanup,1);
	if(t->cleanup_arg){l->cleaning=true;t->cleanup_arg(t->arg);l->cleaning=false;}
	for(coro_fd*f=l->fds;f;){
		coro_fd*next=f->next;
		if(f->owner==t)coro_fd_close(f);
		f=next;
	}
	t->state=CORO_DONE;
	if(t->result&&t->result!=-ECANCELED&&!t->scope->error){
		t->scope->error=t->result<0?-t->result:EIO;
		coro_scope_cancel(t->scope);
	}
	if(t->scope->live==1&&t->scope->waiter)__coro_wake(t->scope->waiter,0);
	__coro_switch(&t->frame,&l->scheduler);
	abort();
}

int __coro_spawn(coro_scope*s,const coro_options*opts,coro_fn fn,void*arg,uint64_t*out){
	coro_loop*l=s->loop;
	coro_task*t;
	size_t size=opts&&opts->stack_size?opts->stack_size:l->config.stack_size;
	if(s->closed||s->cancelled)return __coro_fail(ECANCELED);
	if(size<CORO_STACK_MIN||size>CORO_STACK_MAX)return __coro_fail(EINVAL);
	if(l->tasks>=l->config.max_tasks||size>l->config.max_stack_bytes-l->stack_bytes){l->rejected_tasks++;return __coro_fail(EAGAIN);}
	if(l->tasks==l->heap_capacity){
		size_t cap=l->heap_capacity?l->heap_capacity*2:16;
		if(cap>l->config.max_tasks)cap=l->config.max_tasks;
		coro_task**heap=realloc(l->heap,cap*sizeof(*heap));
		if(!heap)return -1;
		l->heap=heap,l->heap_capacity=cap;
	}
	if(!(t=calloc(1,sizeof(*t))))return -1;
	if(__coro_stack_create(&t->stack,size)<0){free(t);return -1;}
	if(t->stack.size>l->config.max_stack_bytes-l->stack_bytes){
		__coro_stack_destroy(&t->stack);free(t);return __coro_fail(EAGAIN);
	}
	t->loop=l,t->scope=s,t->fn=fn,t->arg=arg,t->id=++l->next_id;
	t->cleanup_arg=opts?opts->cleanup_arg:NULL;
	t->run_cancelled=opts&&opts->run_cancelled;
	t->heap_index=SIZE_MAX;
	t->deadline=CORO_NEVER;
	strlcpy(t->name,opts&&opts->name?opts->name:"coroutine",sizeof(t->name));
	__coro_context_init(&t->frame.context,&t->stack,task_entry,t);
	t->next=s->children;
	t->all_next=l->all,l->all=t;
	s->children=t,s->live++;
	l->tasks++,l->stack_bytes+=t->stack.size;
	ready(t);
	if(out)*out=t->id;
	return 0;
}

int coro_spawn(coro_scope*s,const coro_options*opts,coro_fn fn,void*arg,uint64_t*out){
	coro_loop*l=__coro_loop();
	if(!s||!l||s->loop!=l||s->owner!=l->current||!fn)return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	return __coro_spawn(s,opts,fn,arg,out);
}

static void task_destroy(coro_task*t){
	coro_loop*l=t->loop;
	if(t->state!=CORO_DONE||t->unlink||t->cleanup||t->scopes)abort();
	l->stack_bytes-=t->stack.size;
	__coro_stack_destroy(&t->stack);
	t->scope->live--;
	coro_task**p=&t->scope->children;
	while(*p!=t)p=&(*p)->next;
	*p=t->next;
	p=&l->all;
	while(*p!=t)p=&(*p)->all_next;
	*p=t->all_next;
	l->tasks--;
	free(t);
}

int coro_run(const coro_config*config,coro_fn main,void*arg){
	coro_loop*l;
	int old_cancel,error=0;
	if(!main||__coro_loop())return __coro_fail(EINVAL);
	if(coro_supported()<0)return -1;
	if(!(l=calloc(1,sizeof(*l))))return -1;
	if(config)l->config=*config;
	if(!l->config.max_tasks)l->config.max_tasks=1024;
	if(!l->config.max_stack_bytes)l->config.max_stack_bytes=64U*1024U*1024U;
	if(!l->config.stack_size)l->config.stack_size=CORO_STACK_DEFAULT;
	if(l->config.max_tasks>1000000||
		l->config.stack_size<CORO_STACK_MIN||l->config.stack_size>CORO_STACK_MAX){free(l);return __coro_fail(EINVAL);}
	if(__coro_poll_init(l)<0){free(l);return -1;}
	if(__coro_fault_init(l)<0){error=errno;l->poller->destroy(l);free(l);return __coro_fail(error);}
	if(l->config.processes&&__coro_process_launcher_start(l)<0){
		error=errno;__coro_fault_destroy(l);l->poller->destroy(l);free(l);
		return __coro_fail(error);
	}
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE,&old_cancel);
	__pthread_coro_set(l);
	l->root.loop=l,l->root.deadline=CORO_NEVER;
	if(__coro_spawn(&l->root,NULL,main,arg,NULL)<0)error=errno;
	while(l->root.live||__coro_jobs_busy(l)){
		__coro_jobs_poll(l);
		int bus_ready=__coro_bus_poll(l);
		__coro_diag_poll(l);
		coro_deadline now=coro_now(),turn=now;
		while(l->heap_count&&l->heap[0]->deadline<=now){
			coro_task*t=l->heap[0];
			if(t->wait!=CORO_WAIT_TIMER)l->timeouts++;
			__coro_wake(t,t->wait==CORO_WAIT_TIMER?0:ETIMEDOUT);
		}
		for(unsigned n=0;l->ready&&n<64&&coro_now()-turn<1000000;n++){
			coro_task*t=l->ready;
			l->ready=t->ready_next;
			if(!l->ready)l->ready_tail=NULL;
			l->current=t,t->state=CORO_RUNNING,t->operations=0,t->started=coro_now();
			t->transferred=0;
			__coro_switch(&l->scheduler,&t->frame);
			if(coro_now()-t->started>1000000)l->slow_slices++;
			l->current=NULL;
			if(t->state==CORO_DONE)task_destroy(t);
		}
		if(!l->root.live&&!__coro_jobs_busy(l))break;
		int timeout=l->ready?0:-1;
		if(!l->ready&&l->heap_count){
			now=coro_now();
			uint64_t ns=l->heap[0]->deadline>now?l->heap[0]->deadline-now:0;
			timeout=ns/1000000>=INT_MAX?INT_MAX:(int)((ns+999999)/1000000);
		}
		struct epoll_event events[64];
		timeout=__coro_bus_timeout(l,timeout);
		if(__coro_jobs_busy(l)&&(timeout<0||timeout>10))timeout=10;
		if(bus_ready)timeout=0;
		int n=l->poller->wait(l,events,64,timeout);
		if(n<0&&errno!=EINTR){error=errno;coro_scope_cancel(&l->root);}
		for(int i=0;i<n;i++)__coro_fd_event(l,events[i].data.u64,events[i].events);
	}
	if(!error)error=l->root.error;
	__coro_jobs_destroy(l);
	__coro_bus_destroy(l);
	__coro_process_launcher_stop(l);
	while(l->fds)coro_fd_close(l->fds);
	if(l->root.children||l->all||l->stack_bytes||l->tasks)abort();
	l->poller->destroy(l);
	free(l->heap);
	__coro_fault_destroy(l);
	__pthread_coro_set(NULL);
	free(l);
	pthread_setcancelstate(old_cancel,NULL);
	return error?__coro_fail(error):0;
}
