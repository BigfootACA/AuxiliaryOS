/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-file.h>
#include<pthread.h>
#include<fcntl.h>
#include<sys/eventfd.h>
#include"private.h"

typedef struct coro_job coro_job;
enum coro_job_kind{CORO_JOB_PREAD,CORO_JOB_RESOLVE,CORO_JOB_NAMEINFO};
struct coro_job{
	coro_job*next,*all_next,*done_next;
	coro_jobs*pool;
	coro_task*waiter;
	enum coro_job_kind kind;
	bool done,abandoned;
	int fd,error,resolver_error;
	void*buffer;
	size_t size;
	off_t offset;
	ssize_t result;
	char name[254],query_service[33];
	bool has_service,has_hints;
	struct addrinfo hints,*addresses;
	struct sockaddr_storage address;
	socklen_t address_length;
	int nameinfo_flags;
	char host[NI_MAXHOST],service[NI_MAXSERV];
	size_t host_size,service_size;
};

struct coro_jobs{
	coro_loop*loop;
	pthread_mutex_t lock;
	pthread_cond_t condition;
	pthread_t workers[2];
	unsigned threads,count;
	coro_job*head,*tail,*all,*done;
	int event;
	bool stopping;
};

static void*worker(void*arg){
	coro_jobs*p=arg;
	for(;;){
		pthread_mutex_lock(&p->lock);
		while(!p->head&&!p->stopping)pthread_cond_wait(&p->condition,&p->lock);
		coro_job*j=p->head;
		if(!j){pthread_mutex_unlock(&p->lock);return NULL;}
		p->head=j->next;
		if(!p->head)p->tail=NULL;
		pthread_mutex_unlock(&p->lock);
		if(j->kind==CORO_JOB_RESOLVE){
			j->resolver_error=getaddrinfo(j->name,j->has_service?j->query_service:NULL,
				j->has_hints?&j->hints:NULL,&j->addresses);
		}else if(j->kind==CORO_JOB_NAMEINFO){
			j->resolver_error=getnameinfo((struct sockaddr*)&j->address,
				j->address_length,j->host_size?j->host:NULL,j->host_size,
				j->service_size?j->service:NULL,j->service_size,
				j->nameinfo_flags);
		}else{
			do j->result=pread(j->fd,j->buffer,j->size,j->offset);while(j->result<0&&errno==EINTR);
			if(j->result<0)j->error=errno;
		}
		pthread_mutex_lock(&p->lock);
		j->done=true;
		j->done_next=p->done,p->done=j;
		int wake;
		do wake=eventfd_write(p->event,1);while(wake<0&&errno==EINTR);
		if(wake<0&&errno!=EAGAIN&&!j->error)j->error=errno;
		pthread_mutex_unlock(&p->lock);
	}
}

static void job_free(coro_job*j){
	coro_jobs*p=j->pool;
	coro_job**at=&p->all;
	while(*at!=j)at=&(*at)->all_next;
	*at=j->all_next;
	p->count--;
	if(j->fd>=0)close(j->fd);
	if(j->addresses)freeaddrinfo(j->addresses);
	if(j->buffer){explicit_bzero(j->buffer,j->size);free(j->buffer);}
	free(j);
}

static int pool_create(coro_loop*l){
	coro_jobs*p=calloc(1,sizeof(*p));
	if(!p)return -1;
	p->loop=l;
	pthread_mutex_init(&p->lock,NULL);
	pthread_cond_init(&p->condition,NULL);
	if((p->event=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC))<0)goto fail;
	if(__coro_poll_control(l,EPOLL_CTL_ADD,p->event,EPOLLIN,++l->next_id)<0){close(p->event);goto fail;}
	l->jobs=p;
	for(unsigned i=0;i<2;i++){
		int error=pthread_create(&p->workers[i],NULL,worker,p);
		if(error){__coro_jobs_destroy(l);return __coro_fail(error);}
		p->threads++;
	}
	return 0;
fail:;
	int error=errno;
	pthread_cond_destroy(&p->condition);
	pthread_mutex_destroy(&p->lock);
	free(p);
	return __coro_fail(error);
}

static coro_job*job_create(void){
	coro_loop*l=__coro_loop();
	if(!l||!l->current){errno=EINVAL;return NULL;}
#if defined(__riscv)
	errno=ENOTSUP;
	return NULL;
#endif
	if(!l->jobs&&pool_create(l)<0)return NULL;
	coro_jobs*p=l->jobs;
	if(p->count>=16){errno=EAGAIN;return NULL;}
	coro_job*j=calloc(1,sizeof(*j));
	if(!j)return NULL;
	j->pool=p,j->fd=-1;
	j->all_next=p->all,p->all=j,p->count++;
	return j;
}

static void unlink_job(coro_task*t){
	coro_job*j=t->wait_object;
	coro_jobs*p=j->pool;
	pthread_mutex_lock(&p->lock);
	j->waiter=NULL;
	if(t->wake_error)j->abandoned=true;
	pthread_mutex_unlock(&p->lock);
}

static int job_wait(coro_job*j,coro_deadline deadline){
	coro_task*t=__coro_loop()->current;
	coro_jobs*p=j->pool;
	j->waiter=t;
	t->wait_object=j,t->unlink=unlink_job;
	pthread_mutex_lock(&p->lock);
	if(p->tail)p->tail->next=j;
	else p->head=j;
	p->tail=j;
	pthread_cond_signal(&p->condition);
	pthread_mutex_unlock(&p->lock);
	int r=__coro_suspend(CORO_WAIT_QUEUE,__coro_deadline(deadline)),error=errno;
	if(t->unlink)__coro_unlink(t,r<0?error:0);
	return r<0?__coro_fail(error):0;
}

void __coro_jobs_poll(coro_loop*l){
	coro_jobs*p=l->jobs;
	if(!p)return;
	eventfd_t value;
	while(eventfd_read(p->event,&value)==0);
	pthread_mutex_lock(&p->lock);
	coro_job*done=p->done;
	p->done=NULL;
	pthread_mutex_unlock(&p->lock);
	while(done){
		coro_job*j=done;
		done=j->done_next;
		if(j->waiter)__coro_wake(j->waiter,0);
		if(j->abandoned)job_free(j);
	}
}

int __coro_jobs_busy(coro_loop*l){return l->jobs&&l->jobs->count;}

void __coro_jobs_destroy(coro_loop*l){
	coro_jobs*p=l->jobs;
	if(!p)return;
	pthread_mutex_lock(&p->lock);
	p->stopping=true;
	pthread_cond_broadcast(&p->condition);
	pthread_mutex_unlock(&p->lock);
	for(unsigned i=0;i<p->threads;i++)pthread_join(p->workers[i],NULL);
	__coro_poll_control(l,EPOLL_CTL_DEL,p->event,0,0);
	close(p->event);
	pthread_cond_destroy(&p->condition);
	pthread_mutex_destroy(&p->lock);
	free(p);
	l->jobs=NULL;
}

ssize_t coro_pread(int fd,void*buffer,size_t size,off_t offset,coro_deadline deadline){
	if(!buffer||size>65536||offset<0)return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	if(__coro_deadline(deadline)<=coro_now())return __coro_fail(ETIMEDOUT);
	coro_job*j=job_create();
	if(!j)return -1;
	j->size=size,j->offset=offset;
	if((j->fd=fcntl(fd,F_DUPFD_CLOEXEC,3))<0||!(j->buffer=malloc(size?size:1))){int error=errno;job_free(j);return __coro_fail(error);}
	if(job_wait(j,deadline)<0)return -1;
	ssize_t result=j->result;
	int error=j->error;
	if(result>0)memcpy(buffer,j->buffer,(size_t)result);
	job_free(j);
	return error?__coro_fail(error):result;
}

int coro_resolve(const char*name,const char*service,const struct addrinfo*hints,
	struct addrinfo**out,int*resolver_error,coro_deadline deadline
){
	if(!name||!out||!resolver_error||strnlen(name,254)>253||
		(service&&strnlen(service,33)>32))return __coro_fail(EINVAL);
	if(hints&&(hints->ai_addr||hints->ai_next||hints->ai_canonname))return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	if(__coro_deadline(deadline)<=coro_now())return __coro_fail(ETIMEDOUT);
	*out=NULL,*resolver_error=0;
	coro_job*j=job_create();
	if(!j)return -1;
	j->kind=CORO_JOB_RESOLVE;
	strlcpy(j->name,name,sizeof(j->name));
	if(service){strlcpy(j->query_service,service,sizeof(j->query_service));j->has_service=true;}
	if(hints){j->hints=*hints;j->has_hints=true;}
	if(job_wait(j,deadline)<0)return -1;
	int error=j->error;
	*resolver_error=j->resolver_error;
	*out=j->addresses,j->addresses=NULL;
	job_free(j);
	return error?__coro_fail(error):0;
}

int coro_nameinfo(const struct sockaddr*address,socklen_t length,
	char*host,size_t host_size,char*service,size_t service_size,int flags,
	int*resolver_error,coro_deadline deadline
){
	if(!address||length>sizeof(struct sockaddr_storage)||
		(!host&&host_size)||host_size>NI_MAXHOST||
		(!service&&service_size)||service_size>NI_MAXSERV||!resolver_error)
		return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	if(__coro_deadline(deadline)<=coro_now())return __coro_fail(ETIMEDOUT);
	*resolver_error=0;
	coro_job*j=job_create();
	if(!j)return -1;
	j->kind=CORO_JOB_NAMEINFO;
	memcpy(&j->address,address,(size_t)length);
	j->address_length=length,j->nameinfo_flags=flags;
	j->host_size=host?host_size:0,j->service_size=service?service_size:0;
	if(job_wait(j,deadline)<0)return -1;
	int error=j->error;
	*resolver_error=j->resolver_error;
	if(host)memcpy(host,j->host,host_size);
	if(service)memcpy(service,j->service,service_size);
	job_free(j);
	return error?__coro_fail(error):0;
}

static void free_buffer(void*arg){free(arg);}

int coro_sendfile(coro_fd*out,int input,off_t*offset,size_t size,
	coro_deadline deadline,size_t*committed
){
	if(!out||out->loop!=__coro_loop()||!offset||!committed||*offset<0||
		size>(uint64_t)INT64_MAX-(uint64_t)*offset)return __coro_fail(EINVAL);
	*committed=0;
	out->references++;
	int copy=fcntl(input,F_DUPFD_CLOEXEC,3);
	if(copy<0){int error=errno;__coro_fd_put(out);return __coro_fail(error);}
	void*buffer=malloc(65536);
	if(!buffer){int error=errno;close(copy);__coro_fd_put(out);return __coro_fail(error);}
	coro_cleanup*cleanup;
	if(coro_cleanup_push(free_buffer,buffer,&cleanup)<0){
		int error=errno;free(buffer);close(copy);__coro_fd_put(out);return __coro_fail(error);
	}
	int error=0;
	while(*committed<size){
		size_t part=size-*committed;
		if(part>65536)part=65536;
		ssize_t n=coro_pread(copy,buffer,part,*offset,deadline);
		if(n<0){error=errno;break;}
		if(!n)break;
		size_t wrote=0;
		int r=coro_write_all(out,buffer,(size_t)n,deadline,&wrote);
		*committed+=wrote,*offset+=(off_t)wrote;
		if(r<0){error=errno;break;}
	}
	coro_cleanup_pop(cleanup,1);
	close(copy);
	__coro_fd_put(out);
	return error?__coro_fail(error):0;
}
