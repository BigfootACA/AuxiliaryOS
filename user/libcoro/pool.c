/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-pool.h>
#include<pthread.h>
#include<fcntl.h>
#include<sys/eventfd.h>
#include"private.h"

typedef struct coro_worker coro_worker;
typedef struct coro_work coro_work;
enum work_state{WORK_QUEUED,WORK_CLAIMED,WORK_RUNNING,WORK_DONE};

struct coro_work{
	coro_work*next;
	coro_pool*pool;
	coro_fn fn;
	void*arg;
	coro_work_done done;
	size_t bytes;
	int status;
	enum work_state state;
};

struct coro_worker{
	coro_pool*pool;
	pthread_t thread;
	int event,result;
};

struct coro_pool{
	pthread_mutex_t lock;
	coro_config config;
	coro_worker*workers;
	coro_work*head,*tail;
	size_t jobs,bytes,max_jobs,max_bytes;
	unsigned threads,next;
	bool closing,cancelled,joined;
	pthread_t owner;
	int error;
};

static void completed(void*arg){
	coro_work*w=arg;
	coro_pool*p=w->pool;
	pthread_mutex_lock(&p->lock);
	if(w->state==WORK_DONE)abort();
	w->state=WORK_DONE;
	pthread_mutex_unlock(&p->lock);
	if(w->done)w->done(w->arg,w->status);
	pthread_mutex_lock(&p->lock);
	p->jobs--,p->bytes-=w->bytes;
	pthread_mutex_unlock(&p->lock);
	free(w);
}

static int execute(void*arg){
	coro_work*w=arg;
	pthread_mutex_lock(&w->pool->lock);
	w->state=WORK_RUNNING;
	pthread_mutex_unlock(&w->pool->lock);
	w->status=w->fn(w->arg);
	return 0;
}

static int worker_loop(void*arg){
	coro_worker*worker=arg;
	coro_pool*p=worker->pool;
	coro_fd*event;
	int copy=fcntl(worker->event,F_DUPFD_CLOEXEC,0);
	if(copy<0)return -errno;
	if(__coro_fd_adopt_event(copy,&event)<0){int error=errno;close(copy);return -error;}
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	for(;;){
		pthread_mutex_lock(&p->lock);
		coro_work*w=p->head;
		if(w){p->head=w->next;if(!p->head)p->tail=NULL;w->state=WORK_CLAIMED;}
		bool closing=p->closing;
		bool cancelled=p->cancelled;
		pthread_mutex_unlock(&p->lock);
		if(cancelled)coro_scope_cancel(s);
		if(w){
			w->status=-ECANCELED;
			if(cancelled){completed(w);continue;}
			coro_options options={.name="handoff",.cleanup_arg=completed};
			if(coro_spawn(s,&options,execute,w,NULL)<0){
				w->status=-errno;
				completed(w);
			}
			continue;
		}
		if(closing)break;
		eventfd_t count;
		if(coro_read(event,&count,sizeof(count),coro_now()+100000000)<0&&errno!=ETIMEDOUT)return -errno;
	}
	int r=coro_scope_join(s),error=errno;
	coro_scope_close(s);
	return r<0?-error:0;
}

static void*worker_start(void*arg){
	coro_worker*w=arg;
	int r=coro_run(&w->pool->config,worker_loop,w);
	w->result=r<0?errno:0;
	return NULL;
}

coro_pool*coro_pool_create(const coro_config*config,unsigned threads,size_t max_jobs,size_t max_bytes){
	if(__coro_loop()||!threads||threads>16||!max_jobs||max_jobs>128||!max_bytes){errno=EINVAL;return NULL;}
#if defined(__riscv)
	errno=ENOTSUP;
	return NULL;
#endif
	coro_pool*p=calloc(1,sizeof(*p));
	if(!p)return NULL;
	if(config)p->config=*config;
	p->workers=calloc(threads,sizeof(*p->workers));
	if(!p->workers){free(p);return NULL;}
	pthread_mutex_init(&p->lock,NULL);
	p->owner=pthread_self();
	p->max_jobs=max_jobs,p->max_bytes=max_bytes;
	int error=0;
	for(unsigned i=0;i<threads;i++){
		coro_worker*w=&p->workers[i];
		w->pool=p;
		if((w->event=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC))<0){error=errno;break;}
		int r=pthread_create(&w->thread,NULL,worker_start,w);
		if(r){error=r;close(w->event);break;}
		p->threads++;
	}
	if(error){coro_pool_close(p);coro_pool_destroy(p);errno=error;return NULL;}
	return p;
}

static int notify(int fd){
	int r;
	do r=eventfd_write(fd,1);while(r<0&&errno==EINTR);
	return r<0&&errno!=EAGAIN?errno:0;
}

int coro_pool_submit(coro_pool*p,coro_fn fn,void*arg,size_t bytes,coro_work_done done){
	if(!p||!fn)return __coro_fail(EINVAL);
	coro_work*w=calloc(1,sizeof(*w));
	if(!w)return -1;
	w->pool=p,w->fn=fn,w->arg=arg,w->bytes=bytes,w->done=done;
	pthread_mutex_lock(&p->lock);
	int error=p->closing?ECANCELED:
		p->jobs>=p->max_jobs||bytes>p->max_bytes-p->bytes?EAGAIN:0;
	if(!error)error=notify(p->workers[p->next++%p->threads].event);
	if(error){
		pthread_mutex_unlock(&p->lock);free(w);return __coro_fail(error);
	}
	if(p->tail)p->tail->next=w;
	else p->head=w;
	p->tail=w,p->jobs++,p->bytes+=bytes;
	pthread_mutex_unlock(&p->lock);
	return 0;
}

void coro_pool_cancel(coro_pool*p){
	if(!p)return;
	pthread_mutex_lock(&p->lock);
	if(p->joined){pthread_mutex_unlock(&p->lock);return;}
	p->cancelled=p->closing=true;
	for(unsigned i=0;i<p->threads;i++){
		int error=notify(p->workers[i].event);
		if(error&&!p->error)p->error=error;
	}
	pthread_mutex_unlock(&p->lock);
}

int coro_pool_close(coro_pool*p){
	if(!p||__coro_loop()||!pthread_equal(p->owner,pthread_self()))return __coro_fail(EINVAL);
	pthread_mutex_lock(&p->lock);
	if(p->joined){int error=p->error;pthread_mutex_unlock(&p->lock);return error?__coro_fail(error):0;}
	p->closing=true;
	for(unsigned i=0;i<p->threads;i++){
		int error=notify(p->workers[i].event);
		if(error&&!p->error)p->error=error;
	}
	pthread_mutex_unlock(&p->lock);
	int error=p->error;
	for(unsigned i=0;i<p->threads;i++){
		pthread_join(p->workers[i].thread,NULL);
		if(p->workers[i].result)error=p->workers[i].result;
	}
	pthread_mutex_lock(&p->lock);
	for(unsigned i=0;i<p->threads;i++)close(p->workers[i].event);
	coro_work*remaining=p->head;
	p->head=p->tail=NULL;
	pthread_mutex_unlock(&p->lock);
	while(remaining){
		coro_work*w=remaining;
		remaining=w->next;
		w->status=-ECANCELED;
		completed(w);
	}
	pthread_mutex_lock(&p->lock);
	p->joined=true;
	if(!p->error)p->error=error;
	error=p->error;
	pthread_mutex_unlock(&p->lock);
	return error?__coro_fail(error):0;
}

int coro_pool_destroy(coro_pool*p){
	if(!p||__coro_loop()||!pthread_equal(p->owner,pthread_self()))return __coro_fail(EINVAL);
	if(!p->joined||p->jobs)return __coro_fail(EBUSY);
	pthread_mutex_destroy(&p->lock);
	free(p->workers);free(p);
	return 0;
}
