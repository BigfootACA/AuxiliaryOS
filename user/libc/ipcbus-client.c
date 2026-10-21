/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS with callbacks, see <ipcbus.h>
 *
 * Each subscription, method and asynchronous call has a record here, and
 * the record's address is the cookie the kernel echoes back with every
 * message for it. A record whose handle is closed is marked dead and only
 * freed when no ipcbus_poll is dispatching, since a batch already taken
 * from the kernel may still name it.
 *
 * The space received messages take in the pool is given back with the
 * next receive, so a poll costs one system call however much it handles.
 */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/ipcbus.h>
#include<ipcbus.h>

#define RECV_BATCH 32
#define RELEASE_MAX 64
// an answer this small with no descriptors waits to go out with the next receive
#define REPLY_FOLD_MAX 512

typedef enum rec_kind{
	REC_CHANNEL,
	REC_SUB,
	REC_METHOD,
	REC_ASYNC,
}rec_kind;

typedef struct ipcbus_lib ipcbus_lib;

typedef struct ipcbus_rec{
	struct ipcbus_rec*next;
	rec_kind kind;
	int fd;
	union{
		ipcbus_event_cb event;
		ipcbus_method_cb method;
		ipcbus_done_cb done;
	}cb;
	void*userdata;
	bool dead;
	// asynchronous calls: when to give up, on the monotonic clock in ms
	uint64_t deadline;
	// methods: what a call to ourselves would name
	char*path;
	char*name;
}ipcbus_rec;

struct ipcbus_lib{
	ipcbus_lib*next;
	int fd;
	const uint8_t*pool;
	size_t pool_size;
	ipcbus_rec*recs;
	uint32_t release[RELEASE_MAX];
	unsigned nrelease;
	int timeout_ms;
	unsigned dispatching;
	// one answer made during dispatch, sent with the receive that follows
	bool reply_pending;
	struct ipcbus_reply_args reply;
	uint8_t reply_data[REPLY_FOLD_MAX];
};

struct ipcbus_call{
	int bus;
	uint64_t id;
	bool answered;
	bool deferred;
	bool heap;
};

static ipcbus_lib*buses;

static uint64_t now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static ipcbus_lib*find_bus(int fd){
	for(ipcbus_lib*lib=buses;lib;lib=lib->next)if(lib->fd==fd)return lib;
	errno=EBADF;
	return NULL;
}

static ipcbus_rec*find_rec(int fd,ipcbus_lib**owner){
	for(ipcbus_lib*lib=buses;lib;lib=lib->next)
		for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next)
			if(!rec->dead&&rec->fd==fd){
				if(owner)*owner=lib;
				return rec;
			}
	errno=EBADF;
	return NULL;
}

static void free_rec(ipcbus_rec*rec){
	free(rec->path);
	free(rec->name);
	free(rec);
}

// free dead records, once no batch can still name them
static void sweep(ipcbus_lib*lib){
	if(lib->dispatching)return;
	for(ipcbus_rec**at=&lib->recs;*at;){
		ipcbus_rec*rec=*at;
		if(!rec->dead){
			at=&rec->next;
			continue;
		}
		*at=rec->next;
		free_rec(rec);
	}
}

static ipcbus_rec*new_rec(ipcbus_lib*lib,rec_kind kind,void*userdata){
	ipcbus_rec*rec=calloc(1,sizeof(*rec));
	if(!rec)return NULL;
	rec->kind=kind;
	rec->fd=-1;
	rec->userdata=userdata;
	rec->next=lib->recs;
	lib->recs=rec;
	return rec;
}

static void flush_release(ipcbus_lib*lib){
	struct ipcbus_recv_args a={
		.release=(uintptr_t)lib->release,
		.nrelease=lib->nrelease,
	};
	if(!lib->nrelease)return;
	(void)ipcbus_sys_recv(lib->fd,&a);
	lib->nrelease=0;
}

static void queue_release(ipcbus_lib*lib,uint32_t handle){
	if(!handle)return;
	if(lib->nrelease>=RELEASE_MAX)flush_release(lib);
	lib->release[lib->nrelease++]=handle;
}

int ipcbus_create_ex(uint32_t flags,uint32_t pool_size){
	struct ipcbus_info info;
	ipcbus_lib*lib;
	void*pool;
	int fd,err;
	if((fd=ipcbus_sys_create(flags,pool_size))<0)return -1;
	if(ipcbus_sys_ctl(fd,IPCBUS_CTL_INFO,&info)<0)goto fail;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,fd,0);
	if(pool==MAP_FAILED)goto fail;
	if(!(lib=calloc(1,sizeof(*lib)))){
		munmap(pool,info.pool_size);
		errno=ENOMEM;
		goto fail;
	}
	lib->fd=fd;
	lib->pool=pool;
	lib->pool_size=info.pool_size;
	lib->timeout_ms=IPCBUS_DEFAULT_TIMEOUT_MS;
	lib->next=buses;
	buses=lib;
	return fd;
	fail:
	err=errno;
	close(fd);
	errno=err;
	return -1;
}

int ipcbus_create(void){
	return ipcbus_create_ex(IPCBUS_CLOEXEC,0);
}

int ipcbus_destroy(int bus){
	ipcbus_lib*lib=find_bus(bus);
	if(!lib)return -1;
	if(lib->dispatching){
		errno=EBUSY;
		return -1;
	}
	for(ipcbus_lib**at=&buses;*at;at=&(*at)->next)if(*at==lib){
		*at=lib->next;
		break;
	}
	while(lib->recs){
		ipcbus_rec*rec=lib->recs;
		lib->recs=rec->next;
		if(!rec->dead&&rec->fd>=0)close(rec->fd);
		free_rec(rec);
	}
	munmap((void*)lib->pool,lib->pool_size);
	close(lib->fd);
	free(lib);
	return 0;
}

int ipcbus_close(int handle){
	ipcbus_lib*lib;
	ipcbus_rec*rec=find_rec(handle,&lib);
	if(!rec)return -1;
	rec->dead=true;
	close(rec->fd);
	sweep(lib);
	return 0;
}

void ipcbus_set_timeout(int bus,int timeout_ms){
	ipcbus_lib*lib=find_bus(bus);
	if(lib)lib->timeout_ms=timeout_ms;
}

static int do_register(int bus,const char*path,const char*name,rec_kind kind,void*cb,void*userdata){
	struct ipcbus_reg_args a={.path=(uintptr_t)path,.name=(uintptr_t)name,.flags=IPCBUS_CLOEXEC};
	ipcbus_lib*lib=find_bus(bus);
	ipcbus_rec*rec;
	int fd;
	if(!lib)return -1;
	if(!(rec=new_rec(lib,kind,userdata))){
		errno=ENOMEM;
		return -1;
	}
	a.cookie=(uintptr_t)rec;
	switch(kind){
		case REC_CHANNEL:fd=ipcbus_sys_channel(bus,&a);break;
		case REC_SUB:
			rec->cb.event=(ipcbus_event_cb)cb;
			fd=ipcbus_sys_subscribe(bus,&a);
		break;
		default:
			rec->cb.method=(ipcbus_method_cb)cb;
			if(!(rec->path=strdup(path))||!(rec->name=strdup(name))){
				errno=ENOMEM;
				fd=-1;
				break;
			}
			fd=ipcbus_sys_method(bus,&a);
		break;
	}
	if(fd<0){
		int err=errno;
		rec->dead=true;
		sweep(lib);
		errno=err;
		return -1;
	}
	rec->fd=fd;
	return fd;
}

int ipcbus_create_channel(int bus,const char*path,const char*name){
	return do_register(bus,path,name,REC_CHANNEL,NULL,NULL);
}

int ipcbus_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata){
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_SUB,(void*)cb,userdata);
}

int ipcbus_create_method(int bus,const char*path,const char*name,ipcbus_method_cb cb,void*userdata){
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	return do_register(bus,path,name,REC_METHOD,(void*)cb,userdata);
}

int ipcbus_send_channel(int channel,const ipcbus_data*event){
	struct ipcbus_send_args a={0};
	if(event){
		a.data=(uintptr_t)event->data;
		a.len=(uint32_t)event->len;
		a.fds=(uintptr_t)event->fds;
		a.nfds=event->nfds;
		if(event->len>UINT32_MAX){
			errno=EMSGSIZE;
			return -1;
		}
	}
	return ipcbus_sys_send(channel,&a)<0?-1:0;
}

/*
 * During dispatch a small answer with no descriptors is copied aside and
 * sent by the receive ipcbus_poll makes next, saving a system call. One
 * with descriptors goes at once: the callback may close them on return.
 */
static bool fold_reply(const struct ipcbus_reply_args*a,int bus){
	ipcbus_lib*lib;
	if(a->nfds||a->len>REPLY_FOLD_MAX)return false;
	for(lib=buses;lib&&lib->fd!=bus;lib=lib->next);
	if(!lib||!lib->dispatching||lib->reply_pending)return false;
	lib->reply=*a;
	if(a->len){
		memcpy(lib->reply_data,(const void*)(uintptr_t)a->data,a->len);
		lib->reply.data=(uintptr_t)lib->reply_data;
	}
	lib->reply_pending=true;
	return true;
}

int ipcbus_reply(ipcbus_call*call,int32_t status,const ipcbus_data*answer){
	struct ipcbus_reply_args a={.status=status};
	int r=0;
	if(!call||call->answered){
		errno=EINVAL;
		return -1;
	}
	a.call_id=call->id;
	if(answer){
		a.data=(uintptr_t)answer->data;
		a.len=(uint32_t)answer->len;
		a.fds=(uintptr_t)answer->fds;
		a.nfds=answer->nfds;
	}
	if(call->heap||!fold_reply(&a,call->bus))r=ipcbus_sys_reply(call->bus,&a);
	call->answered=true;
	if(call->heap)free(call);
	return r<0?-1:0;
}

ipcbus_call*ipcbus_defer(ipcbus_call*call){
	ipcbus_call*kept;
	if(!call||call->answered||call->heap){
		errno=EINVAL;
		return NULL;
	}
	if(!(kept=malloc(sizeof(*kept)))){
		errno=ENOMEM;
		return NULL;
	}
	*kept=*call;
	kept->heap=true;
	call->deferred=true;
	return kept;
}

uint64_t ipcbus_call_id(const ipcbus_call*call){
	return call?call->id:0;
}

// a sync call from inside our own dispatch to our own method never returns
static bool calls_itself(ipcbus_lib*lib,const char*path,const char*name){
	if(!lib->dispatching)return false;
	for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next)
		if(rec->kind==REC_METHOD&&!rec->dead&&!strcmp(rec->path,path)&&!strcmp(rec->name,name))return true;
	return false;
}

static void fill_call(struct ipcbus_call_args*a,const char*path,const char*name,const ipcbus_data*data){
	a->path=(uintptr_t)path;
	a->name=(uintptr_t)name;
	a->flags=IPCBUS_CLOEXEC;
	if(!data)return;
	a->data=(uintptr_t)data->data;
	a->len=(uint32_t)data->len;
	a->fds=(uintptr_t)data->fds;
	a->nfds=data->nfds;
}

int ipcbus_call_method(int bus,const char*path,const char*name,const ipcbus_data*data,ipcbus_result*result){
	struct ipcbus_call_args a={0};
	ipcbus_result none={0},*res=result?:&none;
	ipcbus_lib*lib=find_bus(bus);
	int r;
	if(!lib)return -1;
	if(path&&name&&calls_itself(lib,path,name)){
		errno=EDEADLK;
		return -1;
	}
	fill_call(&a,path,name,data);
	a.reply=(uintptr_t)res->buf;
	a.reply_cap=res->buf?(uint32_t)MIN(res->cap,(size_t)UINT32_MAX):0;
	a.reply_fds=(uintptr_t)res->fds;
	a.reply_fds_cap=IPCBUS_MAX_FDS;
	a.timeout_ms=res->timeout_ms?(res->timeout_ms<0?0:res->timeout_ms):lib->timeout_ms;
	r=ipcbus_sys_call(bus,&a);
	res->len=a.reply_len;
	res->status=a.status;
	res->nfds=a.reply_nfds;
	res->handle=0;
	res->data=res->buf;
	if(r<0){
		res->data=NULL;
		return -1;
	}
	if(a.reply_off!=IPCBUS_OFF_NONE){
		const struct ipcbus_msg_hdr*h=(const void*)(lib->pool+a.reply_off);
		res->data=(const uint8_t*)h+h->payload_off;
		res->handle=a.reply_handle;
		if(res==&none)ipcbus_result_release(bus,res);
	}
	return 0;
}

void ipcbus_result_release(int bus,ipcbus_result*result){
	ipcbus_lib*lib=find_bus(bus);
	if(!lib||!result||!result->handle)return;
	queue_release(lib,result->handle);
	result->handle=0;
	result->data=NULL;
}

int ipcbus_call_method_async(int bus,const char*path,const char*name,const ipcbus_data*data,ipcbus_done_cb cb,void*userdata){
	struct ipcbus_call_args a={0};
	ipcbus_lib*lib=find_bus(bus);
	ipcbus_rec*rec;
	int fd;
	if(!lib)return -1;
	if(!cb){
		errno=EINVAL;
		return -1;
	}
	if(!(rec=new_rec(lib,REC_ASYNC,userdata))){
		errno=ENOMEM;
		return -1;
	}
	rec->cb.done=cb;
	if(lib->timeout_ms>0)rec->deadline=now_ms()+(uint64_t)lib->timeout_ms;
	fill_call(&a,path,name,data);
	a.cookie=(uintptr_t)rec;
	if((fd=ipcbus_sys_call_async(bus,&a))<0){
		int err=errno;
		rec->dead=true;
		sweep(lib);
		errno=err;
		return -1;
	}
	rec->fd=fd;
	return fd;
}

static void message_of(ipcbus_lib*lib,const struct ipcbus_recv_ent*ent,ipcbus_message*msg){
	const struct ipcbus_msg_hdr*h;
	memset(msg,0,sizeof(*msg));
	msg->type=ent->type;
	if(ent->type==IPCBUS_MSG_LOST)msg->lost=(uint64_t)ent->arg;
	if(ent->off==IPCBUS_OFF_NONE){
		if(ent->type==IPCBUS_MSG_REPLY)msg->error=(int)-ent->arg;
		return;
	}
	h=(const void*)(lib->pool+ent->off);
	msg->data=(const uint8_t*)h+h->payload_off;
	msg->len=h->payload_len;
	msg->fds=(const int*)((const uint8_t*)h+h->fds_off);
	msg->nfds=h->nfds;
	msg->pid=h->pid;
	msg->tgid=h->tgid;
	msg->sid=h->sid;
	msg->seq=h->seq;
	msg->status=h->status;
}

// nobody is left to take the descriptors that came with it
static void close_fds(const ipcbus_message*msg){
	for(unsigned i=0;i<msg->nfds;i++)if(msg->fds[i]>=0)close(msg->fds[i]);
}

static void dispatch(ipcbus_lib*lib,const struct ipcbus_recv_ent*ent){
	ipcbus_rec*rec=(ipcbus_rec*)(uintptr_t)ent->cookie;
	ipcbus_message msg;
	message_of(lib,ent,&msg);
	switch(ent->type){
		case IPCBUS_MSG_CALL:{
			const struct ipcbus_msg_hdr*h=(const void*)(lib->pool+ent->off);
			ipcbus_call call={.bus=lib->fd,.id=h->call_id};
			int32_t status;
			if(!rec||rec->dead||rec->kind!=REC_METHOD){
				close_fds(&msg);
				(void)ipcbus_reply(&call,-ENOENT,NULL);
				break;
			}
			status=rec->cb.method(lib->fd,&call,&msg,rec->userdata);
			if(!call.answered&&!call.deferred)(void)ipcbus_reply(&call,status,NULL);
		}break;
		case IPCBUS_MSG_REPLY:
			if(!rec||rec->dead||rec->kind!=REC_ASYNC){
				close_fds(&msg);
				break;
			}
			// done before the callback, which may want its descriptor number back
			rec->dead=true;
			close(rec->fd);
			rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
		break;
		default:
			if(!rec||rec->dead||rec->kind!=REC_SUB){
				close_fds(&msg);
				break;
			}
			rec->cb.event(lib->fd,rec->fd,&msg,rec->userdata);
		break;
	}
	if(ent->off!=IPCBUS_OFF_NONE)queue_release(lib,ent->handle);
}

// asynchronous calls past their time fail here, the kernel keeps no timers
static int expire(ipcbus_lib*lib){
	uint64_t now=now_ms();
	int count=0;
	for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next){
		ipcbus_message msg={.type=IPCBUS_MSG_REPLY,.error=ETIMEDOUT};
		if(rec->dead||rec->kind!=REC_ASYNC||!rec->deadline||rec->deadline>now)continue;
		rec->dead=true;
		close(rec->fd);
		rec->cb.done(lib->fd,rec->fd,&msg,rec->userdata);
		count++;
	}
	return count;
}

/*
 * One receive, carrying the pool space given back since the last one and
 * the answer dispatch left waiting. The answer goes before anything is
 * received; it is not tried again if the call fails.
 */
static int recv_batch(ipcbus_lib*lib,struct ipcbus_recv_ent*ents,int timeout_ms){
	struct ipcbus_recv_args a={
		.ents=(uintptr_t)ents,
		.ents_cap=RECV_BATCH,
		.timeout_ms=timeout_ms,
		.flags=IPCBUS_CLOEXEC,
	};
	int n,err;
	if(lib->nrelease<=IPCBUS_RELEASE_INLINE){
		memcpy(a.release_inline,lib->release,lib->nrelease*sizeof(lib->release[0]));
		a.nrelease_inline=lib->nrelease;
	}else{
		a.release=(uintptr_t)lib->release;
		a.nrelease=lib->nrelease;
	}
	if(lib->reply_pending){
		a.flags|=IPCBUS_RECV_REPLY;
		a.reply=lib->reply;
	}
	n=ipcbus_sys_recv(lib->fd,&a);
	err=errno;
	// the kernel takes the releases back before anything that can fail late
	if(n>=0||err==EAGAIN||err==EINTR)lib->nrelease=0;
	lib->reply_pending=false;
	errno=err;
	return n;
}

int ipcbus_poll(int bus,int timeout_ms){
	struct ipcbus_recv_ent ents[RECV_BATCH];
	ipcbus_lib*lib=find_bus(bus);
	uint64_t now;
	int n,count=0;
	if(!lib)return -1;
	// wake for the next asynchronous call to run out of time
	now=now_ms();
	for(ipcbus_rec*rec=lib->recs;rec;rec=rec->next){
		int64_t left;
		if(rec->dead||rec->kind!=REC_ASYNC||!rec->deadline)continue;
		left=rec->deadline>now?(int64_t)(rec->deadline-now):0;
		if(timeout_ms<0||left<timeout_ms)timeout_ms=(int)left;
	}
	if((n=recv_batch(lib,ents,timeout_ms))<0&&errno!=EAGAIN)return -1;
	lib->dispatching++;
	for(;;){
		for(int i=0;i<n;i++,count++)dispatch(lib,&ents[i]);
		// an answer made while dispatching goes now, with whatever came meanwhile
		if(!lib->reply_pending||(n=recv_batch(lib,ents,0))<=0)break;
	}
	count+=expire(lib);
	lib->dispatching--;
	sweep(lib);
	return count;
}
