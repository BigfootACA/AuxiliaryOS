/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-bus.h>
#include<limits.h>
#include<fcntl.h>
#include"private.h"

typedef struct bus_method bus_method;
typedef struct bus_request bus_request;
struct coro_bus_result{
	ipcbus_view value;
	ipcbus_fdset fds;
	int32_t numbers[IPCBUS_MAX_FDS];
	int32_t status;
	uint32_t flags;
	void*data;
	size_t size;
};
struct bus_method{
	bus_method*next;
	coro_bus*bus;
	coro_scope*scope;
	coro_method_fn fn;
	void*arg;
	unsigned calls;
	int handle;
	bus_request*requests;
};

struct coro_bus{
	coro_bus*next;
	coro_loop*loop;
	uint64_t id;
	int fd;
	unsigned waiting;
	bus_method*methods;
};

enum bus_call_state{BUS_PENDING,BUS_DELIVERED,BUS_CANCELLED};
typedef struct bus_wait{
	coro_task*task;
	coro_bus*bus;
	coro_bus_result*result;
	int handle,error;
	enum bus_call_state state;
}bus_wait;

struct bus_request{
	bus_request*next;
	bus_method*method;
	ipcbus_call*call;
	coro_bus_result*request;
	ipcbus_writer reply;
	int status;
	uint64_t task_id;
};

void coro_bus_result_release(coro_bus_result*r){
	if(!r)return;
	for(unsigned i=0;i<r->fds.count;i++)if(!(r->fds.taken&(1U<<i)))close(r->numbers[i]);
	if(r->data){explicit_bzero(r->data,r->size);free(r->data);}
	free(r);
}

ipcbus_view coro_bus_result_value(const coro_bus_result*r){return r?r->value:(ipcbus_view){0};}
int32_t coro_bus_result_status(const coro_bus_result*r){return r?r->status:-EINVAL;}
uint32_t coro_bus_result_flags(const coro_bus_result*r){return r?r->flags:0;}

static int copy_message(coro_bus_result*r,const ipcbus_message*msg){
	int error=msg->error;
	r->status=msg->status,r->flags=msg->flags;
	if(!error){
		r->size=ipcbus_view_size(msg->value);
		if(r->size>65536)error=EMSGSIZE;
		else if(r->size&&!(r->data=malloc(r->size)))error=ENOMEM;
		else{
			if(r->size)memcpy(r->data,msg->value.at,r->size);
			ipcbus_fdset*fds=msg->value.fds;
			if(fds){
				if(fds->count>IPCBUS_MAX_FDS||(!fds->fds&&fds->count))return EBADMSG;
				for(unsigned i=0;i<fds->count;i++){
					if(fds->taken&(1U<<i))return EBADF;
					int fd=fcntl(fds->fds[i],F_DUPFD_CLOEXEC,3);
					if(fd<0)return errno;
					r->numbers[r->fds.count++]=fd;
				}
			}
			r->fds.fds=r->numbers;
			r->value=ipcbus_view_root(r->data,r->size,&r->fds);
		}
	}
	return error;
}

static void reply(int bus,int handle,const ipcbus_message*msg,void*arg){
	bus_wait*w=arg;
	(void)bus;(void)handle;
	if(w->state!=BUS_PENDING)return;
	w->state=BUS_DELIVERED;
	w->handle=-1;
	w->error=copy_message(w->result,msg);
	__coro_wake(w->task,w->error);
}

static void cancel_wait(coro_task*t){
	bus_wait*w=t->wait_object;
	if(w->state==BUS_PENDING){
		w->state=BUS_CANCELLED;
		/* ipcbus_close removes this generation before any further dispatch. */
		if(w->handle>=0)ipcbus_close(w->handle);
		w->handle=-1;
	}
}

int coro_bus_create(coro_bus**out){
	coro_loop*l=__coro_loop();
	coro_bus*b;
	if(!l||!out)return __coro_fail(EINVAL);
	unsigned count=0;
	for(b=l->buses;b;b=b->next)count++;
	if(count>=16)return __coro_fail(EAGAIN);
	if(!(b=calloc(1,sizeof(*b))))return -1;
	if((b->fd=ipcbus_create())<0){free(b);return -1;}
	b->loop=l,b->id=++l->next_id;
	if(__coro_poll_control(l,EPOLL_CTL_ADD,b->fd,EPOLLIN,b->id)<0){
		int error=errno;
		ipcbus_destroy(b->fd);free(b);return __coro_fail(error);
	}
	b->next=l->buses,l->buses=b;
	*out=b;
	return 0;
}

int coro_bus_number(coro_bus*b){
	if(!b||b->loop!=__coro_loop())return __coro_fail(EINVAL);
	return b->fd;
}

int coro_bus_close(coro_bus*b){
	coro_loop*l=__coro_loop();
	if(!b||b->loop!=l)return __coro_fail(EINVAL);
	if(b->waiting)return __coro_fail(EBUSY);
	for(bus_method*m=b->methods;m;m=m->next)if(m->calls)return __coro_fail(EBUSY);
	if(ipcbus_destroy(b->fd)<0)return -1;
	__coro_diag_bus_close(l,b->fd);
	__coro_poll_control(l,EPOLL_CTL_DEL,b->fd,0,b->id);
	coro_bus**p=&l->buses;
	while(*p!=b)p=&(*p)->next;
	*p=b->next;
	while(b->methods){bus_method*m=b->methods;b->methods=m->next;free(m);}
	free(b);
	return 0;
}

static void request_done(void*arg){
	bus_request*r=arg;
	bus_request**p=&r->method->requests;
	while(*p!=r)p=&(*p)->next;
	*p=r->next;
	if(r->status<0)ipcbus_reply(r->call,r->status,NULL);
	else if(r->reply.error)ipcbus_reply(r->call,-r->reply.error,NULL);
	else ipcbus_reply_writer(r->call,r->status,&r->reply);
	ipcbus_writer_fini(&r->reply);
	coro_bus_result_release(r->request);
	r->method->calls--;
	free(r);
}

static int request_entry(void*arg){
	bus_request*r=arg;
	r->status=r->method->fn(r->request,&r->reply,r->method->arg);
	return 0;
}

static int32_t incoming(int bus,ipcbus_call*call,const ipcbus_message*msg,void*arg){
	bus_method*m=arg;
	(void)bus;
	if(!call)return 0;
	if(m->scope->closed||m->scope->cancelled||m->calls>=64)return -EAGAIN;
	bus_request*r=calloc(1,sizeof(*r));
	if(!r)return -ENOMEM;
	r->request=calloc(1,sizeof(*r->request));
	if(!r->request){free(r);return -ENOMEM;}
	int error=copy_message(r->request,msg);
	if(error){coro_bus_result_release(r->request);free(r);return -error;}
	r->call=ipcbus_defer(call);
	if(!r->call){error=errno;coro_bus_result_release(r->request);free(r);return -error;}
	r->method=m,r->status=-ECANCELED;
	ipcbus_writer_init(&r->reply,NULL,0);
	m->calls++;
	r->next=m->requests,m->requests=r;
	coro_options options={.name="ipcbus method",.cleanup_arg=request_done};
	if(__coro_spawn(m->scope,&options,request_entry,r,&r->task_id)<0){
		r->status=-errno;request_done(r);
	}
	return 0;
}

static void remote_cancel(int bus,int method,const ipcbus_message*msg,void*arg){
	bus_method*m=arg;
	(void)bus;(void)method;
	for(bus_request*r=m->requests;r;r=r->next){
		if(ipcbus_call_id(r->call)!=msg->call_id)continue;
		for(coro_task*t=m->bus->loop->all;t;t=t->all_next)
			if(t->id==r->task_id){__coro_cancel(t);break;}
		break;
	}
}

int coro_bus_serve(coro_bus*b,coro_scope*s,const char*path,const char*method,coro_method_fn fn,void*arg){
	coro_loop*l=__coro_loop();
	if(!b||!s||!fn||!l||b->loop!=l||s->owner!=l->current)return __coro_fail(EINVAL);
	bus_method*m=calloc(1,sizeof(*m));
	if(!m)return -1;
	m->bus=b,m->scope=s,m->fn=fn,m->arg=arg;
	int fd=ipcbus_create_method(b->fd,path,method,incoming,m);
	if(fd<0){free(m);return -1;}
	if(ipcbus_method_on_cancel(fd,remote_cancel)<0){
		int error=errno;ipcbus_close(fd);free(m);return __coro_fail(error);
	}
	m->handle=fd;
	m->next=b->methods,b->methods=m;
	return fd;
}

void __coro_bus_scope_close(coro_scope*s){
	for(coro_bus*b=s->loop->buses;b;b=b->next){
		bus_method**p=&b->methods;
		while(*p){
			bus_method*m=*p;
			if(m->scope!=s){p=&m->next;continue;}
			ipcbus_close(m->handle);
			*p=m->next;
			free(m);
		}
	}
}

int coro_bus_call(coro_bus*b,const char*path,const char*method,const ipcbus_value*args,
	coro_deadline deadline,coro_bus_result**out
){
	coro_loop*l=__coro_loop();
	if(!b||b->loop!=l||!l->current||!out)return __coro_fail(EINVAL);
	b->waiting++;
	if(coro_checkpoint()<0){b->waiting--;return -1;}
	deadline=__coro_deadline(deadline);
	if(deadline<=coro_now()){b->waiting--;return __coro_fail(ETIMEDOUT);}
	bus_wait*wait=calloc(1,sizeof(*wait));
	if(!wait){b->waiting--;return -1;}
	wait->task=l->current,wait->bus=b,wait->handle=-1;
	if(!(wait->result=calloc(1,sizeof(*wait->result)))){b->waiting--;free(wait);return -1;}
	/* The scheduler owns the deadline; this call has no bus-global timer. */
	wait->handle=ipcbus_call_method_async(b->fd,path,method,args,-1,reply,wait);
	if(wait->handle<0){b->waiting--;free(wait->result);free(wait);return -1;}
	l->current->wait_object=wait,l->current->unlink=cancel_wait;
	int r=__coro_suspend(CORO_WAIT_QUEUE,deadline),error=errno;
	if(l->current->unlink)__coro_unlink(l->current,r<0?error:0);
	b->waiting--;
	if(r<0)coro_bus_result_release(wait->result);
	else *out=wait->result;
	free(wait);
	if(r<0)return __coro_fail(error);
	return 0;
}

int __coro_bus_poll(coro_loop*l){
	int more=0;
	for(coro_bus*b=l->buses;b;b=b->next){
		int r=ipcbus_poll(b->fd,0);
		if(r==32)more=1;
	}
	return more;
}

int __coro_bus_timeout(coro_loop*l,int timeout){
	for(coro_bus*b=l->buses;b;b=b->next){
		int next=ipcbus_timeout(b->fd);
		if(next>=0&&(timeout<0||next<timeout))timeout=next;
	}
	return timeout;
}

void __coro_bus_destroy(coro_loop*l){
	while(l->buses)coro_bus_close(l->buses);
}
