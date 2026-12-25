/*
 * POSIX threads over the kernel's Linux clone/futex ABI.
 *
 * pthread_t is a userspace control block and is also the architecture thread
 * pointer. CLONE_CHILD_CLEARTID makes join race-free without a kernel-only
 * pthread handle or polling loop.
 */

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<errno.h>
#include<signal.h>
#include<pthread.h>
#include<syscall.h>
#include<time.h>
#include"libc.h"

#if defined(__arm__)
#define SYS_exit 93
#define SYS_getpid 172
#define SYS_gettid 224
#define SYS_futex 240
#define SYS_tgkill 131
#elif defined(__x86_64__)
#define SYS_exit 60
#define SYS_getpid 39
#define SYS_gettid 186
#define SYS_futex 202
#define SYS_tgkill 234
#else
#define SYS_exit 93
#define SYS_getpid 172
#define SYS_gettid 178
#define SYS_futex 98
#define SYS_tgkill 131
#endif

#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129

#define CLONE_VM             0x00000100UL
#define CLONE_FILES          0x00000400UL
#define CLONE_SIGHAND        0x00000800UL
#define CLONE_THREAD         0x00010000UL
#define CLONE_SETTLS         0x00080000UL
#define CLONE_PARENT_SETTID  0x00100000UL
#define CLONE_CHILD_CLEARTID 0x00200000UL
#define CLONE_CHILD_SETTID   0x01000000UL

#define PTHREAD_STACK_DEFAULT (256*1024)
#define SIGCANCEL 32

struct __pthread{
#if defined(__x86_64__)
	struct __pthread*self;
#endif
	volatile int tid;
	int tgid;
	volatile int lifecycle;
	int cancel_state;
	int cancel_type;
	volatile int cancel_pending;
	unsigned cancel_unsafe;
	int errno_value;
	int h_errno_value;
	void*coro_loop;
	char dlerror_buf[512];
	int dlerror_valid;
	void*result;
	void*stack;
	size_t stack_size;
	void*(*start)(void*);
	void*arg;
	struct __pthread*reap_next;
	int abort_entered;
};

#define THREAD_JOINABLE 0
#define THREAD_JOINING  1
#define THREAD_DETACHED 2
#define THREAD_QUEUED   3
#define THREAD_CLAIMED  4

extern int __clone(
	int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid
);
extern void __set_thread_pointer(void*pointer);
extern void*__get_thread_pointer(void);

static struct __pthread main_thread;
static int fallback_errno;
static int fallback_h_errno;
static char fallback_dlerror[512];
static int fallback_dlerror_valid;
static volatile int pthread_initialized;
static unsigned live_threads=1;
static pthread_t detached_reap_head;

static void detached_queue(pthread_t thread){
	pthread_t head;
	do{
		head=__atomic_load_n(&detached_reap_head,__ATOMIC_ACQUIRE);
		thread->reap_next=head;
	}while(!__atomic_compare_exchange_n(
		&detached_reap_head,&head,thread,false,
		__ATOMIC_RELEASE,__ATOMIC_ACQUIRE
	));
}

static void detached_reap(void){
	pthread_t thread=__atomic_exchange_n(
		&detached_reap_head,NULL,__ATOMIC_ACQ_REL
	);
	while(thread){
		pthread_t next=thread->reap_next;
		int expected=THREAD_QUEUED;
		thread->reap_next=NULL;
		if(__atomic_load_n(&thread->tid,__ATOMIC_ACQUIRE)==0&&
		   __atomic_compare_exchange_n(
			&thread->lifecycle,&expected,THREAD_CLAIMED,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		)){
			free(thread->stack);
			free(thread);
		}else detached_queue(thread);
		thread=next;
	}
}

static int raw_futex(
	volatile void*addr,int op,int value,const struct timespec*timeout
){
	#if WORD_SIZE==4
	struct{
		int32_t tv_sec;
		int32_t tv_nsec;
	}wire,*wire_ptr=NULL;
	if(timeout){
		if(timeout->tv_sec<0||timeout->tv_sec>INT_MAX)return EOVERFLOW;
		wire.tv_sec=(int32_t)timeout->tv_sec;
		wire.tv_nsec=(int32_t)timeout->tv_nsec;
		wire_ptr=&wire;
	}
	#define FUTEX_TIMEOUT_PTR wire_ptr
	#else
	#define FUTEX_TIMEOUT_PTR timeout
	#endif
	intn_t r=syscall(
		SYS_futex,(uintn_t)addr,(uintn_t)(intn_t)op,
		(uintn_t)(intn_t)value,(uintn_t)FUTEX_TIMEOUT_PTR,0,0
	);
	#undef FUTEX_TIMEOUT_PTR
	return r<0?(int)-r:(int)r;
}

/* The thread's own record knows its id; every mutex lock and unlock asks, so a syscall here costs. */
static int current_tid(void){
	pthread_t self=__get_thread_pointer();
	intn_t r;
	if(self&&self->tid>0)return self->tid;
	r=syscall(SYS_gettid,0,0,0,0,0,0);
	return r>0?(int)r:0;
}

/* The process id the calling thread records, 0 before threads are set up. */
int __pthread_cached_pid(void){
	pthread_t self=__get_thread_pointer();
	return self?self->tgid:0;
}

/* A forked child is a new process whose one thread has new ids; what it recorded is its parent's. */
void __pthread_fork_child(void){
	pthread_t self=__get_thread_pointer();
	if(!self)return;
	self->tid=(int)syscall(SYS_gettid,0,0,0,0,0,0);
	self->tgid=(int)syscall(SYS_getpid,0,0,0,0,0,0);
	__atomic_store_n(&live_threads,1,__ATOMIC_RELEASE);
}

int __pthread_single_threaded(void){
	return __atomic_load_n(&live_threads,__ATOMIC_ACQUIRE)==1;
}

pthread_t pthread_self(void){
	return (pthread_t)__get_thread_pointer();
}

int*__pthread_abort_flag(void){
	pthread_t self=pthread_self();
	return self?&self->abort_entered:NULL;
}

void*__pthread_coro_get(void){
	pthread_t self=pthread_self();
	return self?self->coro_loop:NULL;
}

void __pthread_coro_set(void*loop){
	pthread_t self=pthread_self();
	if(self)self->coro_loop=loop;
}

int*__errno_location(void){
	pthread_t self=pthread_self();
	return self?&self->errno_value:&fallback_errno;
}

int*__h_errno_location(void){
	pthread_t self=pthread_self();
	return self?&self->h_errno_value:&fallback_h_errno;
}

void __dl_error_clear(void){
	pthread_t self=pthread_self();
	char*buf=self?self->dlerror_buf:fallback_dlerror;
	int*valid=self?&self->dlerror_valid:&fallback_dlerror_valid;
	*valid=0;
	buf[0]=0;
}

void __dl_error_set(const char*messages){
	pthread_t self=pthread_self();
	char*buf=self?self->dlerror_buf:fallback_dlerror;
	int*valid=self?&self->dlerror_valid:&fallback_dlerror_valid;
	strlcpy(buf,messages,self?sizeof(self->dlerror_buf):sizeof(fallback_dlerror));
	*valid=1;
}

char*__dl_error_get(void){
	pthread_t self=pthread_self();
	char*buf=self?self->dlerror_buf:fallback_dlerror;
	int*valid=self?&self->dlerror_valid:&fallback_dlerror_valid;
	if(!*valid)return NULL;
	*valid=0;
	return buf;
}

static noreturn void cancel_now(void){
	pthread_exit(PTHREAD_CANCELED);
}

static void cancellation_handler(int sig){
	pthread_t self=pthread_self();
	(void)sig;
	if(!self)return;
	__atomic_store_n(&self->cancel_pending,1,__ATOMIC_RELEASE);
	if(self->cancel_unsafe==0&&self->cancel_state==PTHREAD_CANCEL_ENABLE&&
	   self->cancel_type==PTHREAD_CANCEL_ASYNCHRONOUS)cancel_now();
}

void __pthread_cancel_unsafe_enter(void){
	pthread_t self=pthread_self();
	if(self)self->cancel_unsafe++;
}

void __pthread_cancel_unsafe_leave(void){
	pthread_t self=pthread_self();
	if(!self||self->cancel_unsafe==0)return;
	self->cancel_unsafe--;
	if(self->cancel_unsafe==0&&self->cancel_state==PTHREAD_CANCEL_ENABLE&&
	   self->cancel_type==PTHREAD_CANCEL_ASYNCHRONOUS&&
	   __atomic_load_n(&self->cancel_pending,__ATOMIC_ACQUIRE))cancel_now();
}

void __pthread_initialize(void){
	struct sigaction action;
	int expected=0;
	if(!__atomic_compare_exchange_n(
		&pthread_initialized,&expected,1,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	)){
		while(__atomic_load_n(&pthread_initialized,__ATOMIC_ACQUIRE)!=2);
		return;
	}
#if defined(__x86_64__)
	main_thread.self=&main_thread;
#endif
	main_thread.tid=current_tid();
	main_thread.tgid=(int)syscall(SYS_getpid,0,0,0,0,0,0);
	main_thread.cancel_state=PTHREAD_CANCEL_ENABLE;
	main_thread.cancel_type=PTHREAD_CANCEL_DEFERRED;
	__set_thread_pointer(&main_thread);
	memzero(&action,sizeof(action));
	action.sa_handler=cancellation_handler;
	sigemptyset(&action.sa_mask);
	(void)sigaction(SIGCANCEL,&action,NULL);
	__atomic_store_n(&pthread_initialized,2,__ATOMIC_RELEASE);
}

static int thread_start(void*arg){
	pthread_t self=arg;
	void*result;
	if(unlikely(!self))pthread_exit(NULL);
	result=self->start(self->arg);
	pthread_exit(result);
}

int pthread_attr_init(pthread_attr_t*attr){
	if(!attr)return EINVAL;
	attr->stack_size=PTHREAD_STACK_DEFAULT;
	attr->detach_state=PTHREAD_CREATE_JOINABLE;
	return 0;
}

int pthread_attr_destroy(pthread_attr_t*attr){
	if(!attr)return EINVAL;
	memzero(attr,sizeof(*attr));
	return 0;
}

int pthread_attr_setstacksize(pthread_attr_t*attr,size_t size){
	if(!attr||size<PTHREAD_STACK_MIN)return EINVAL;
	attr->stack_size=(size+15)&~(size_t)15;
	return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t*attr,size_t*size){
	if(!attr||!size)return EINVAL;
	*size=attr->stack_size;
	return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t*attr,int state){
	if(!attr||(state!=PTHREAD_CREATE_JOINABLE&&state!=PTHREAD_CREATE_DETACHED))
		return EINVAL;
	attr->detach_state=state;
	return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t*attr,int*state){
	if(!attr||!state)return EINVAL;
	*state=attr->detach_state;
	return 0;
}

int pthread_create(
	pthread_t*out,const pthread_attr_t*attr,
	void*(*start)(void*),void*arg
){
	pthread_attr_t defaults;
	pthread_t thread;
	void*top;
	int tid;
	uintn_t flags=
		CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|CLONE_SETTLS|
		CLONE_PARENT_SETTID|CLONE_CHILD_SETTID|CLONE_CHILD_CLEARTID;
	if(unlikely(!out||!start))return EINVAL;
	detached_reap();
	if(__atomic_load_n(&pthread_initialized,__ATOMIC_ACQUIRE)!=2)
		__pthread_initialize();
	if(!attr){
		pthread_attr_init(&defaults);
		attr=&defaults;
	}
	if(unlikely(attr->stack_size<PTHREAD_STACK_MIN))return EINVAL;
	if(unlikely(!(thread=calloc(1,sizeof(*thread)))))return ENOMEM;
#if defined(__x86_64__)
	thread->self=thread;
#endif
	thread->stack_size=attr->stack_size;
	if(unlikely(!(thread->stack=malloc(thread->stack_size)))){
		free(thread);
		return ENOMEM;
	}
	thread->tgid=pthread_self()?pthread_self()->tgid:
		(int)syscall(SYS_getpid,0,0,0,0,0,0);
	thread->lifecycle=attr->detach_state==PTHREAD_CREATE_DETACHED?
		THREAD_DETACHED:THREAD_JOINABLE;
	thread->cancel_state=PTHREAD_CANCEL_ENABLE;
	thread->cancel_type=PTHREAD_CANCEL_DEFERRED;
	thread->start=start;
	thread->arg=arg;
	top=(void*)((uintptr_t)thread->stack+thread->stack_size);
	__atomic_add_fetch(&live_threads,1,__ATOMIC_ACQ_REL);
	tid=__clone(
		thread_start,top,flags,thread,
		(int*)&thread->tid,thread,(int*)&thread->tid
	);
	if(unlikely(tid<0)){
		__atomic_sub_fetch(&live_threads,1,__ATOMIC_ACQ_REL);
		int error=-tid;
		free(thread->stack);
		free(thread);
		return error;
	}
	*out=thread;
	return 0;
}

noreturn void pthread_exit(void*result){
	pthread_t self=pthread_self();
	if(self){
		int expected=THREAD_DETACHED;
		self->result=result;
		if(__atomic_compare_exchange_n(
			&self->lifecycle,&expected,THREAD_QUEUED,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		))detached_queue(self);
	}
	__atomic_sub_fetch(&live_threads,1,__ATOMIC_ACQ_REL);
	syscall(SYS_exit,0,0,0,0,0,0);
	while(1);
}

int pthread_join(pthread_t thread,void**result){
	int tid,r,expected=THREAD_JOINABLE;
	if(unlikely(!thread))return ESRCH;
	if(thread==pthread_self())return EDEADLK;
	detached_reap();
	if(!__atomic_compare_exchange_n(
		&thread->lifecycle,&expected,THREAD_JOINING,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))return EINVAL;
	while((tid=__atomic_load_n(&thread->tid,__ATOMIC_ACQUIRE))!=0){
		r=raw_futex(&thread->tid,FUTEX_WAIT_PRIVATE,tid,NULL);
		if(r!=0&&r!=EAGAIN&&r!=EINTR){
			__atomic_store_n(&thread->lifecycle,THREAD_JOINABLE,__ATOMIC_RELEASE);
			return r;
		}
	}
	if(result)*result=thread->result;
	free(thread->stack);
	free(thread);
	return 0;
}

int pthread_detach(pthread_t thread){
	int expected=THREAD_JOINABLE;
	if(unlikely(!thread))return ESRCH;
	detached_reap();
	if(!__atomic_compare_exchange_n(
		&thread->lifecycle,&expected,THREAD_DETACHED,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))return EINVAL;
	if(__atomic_load_n(&thread->tid,__ATOMIC_ACQUIRE)==0&&
	   __atomic_compare_exchange_n(
		&thread->lifecycle,&(int){THREAD_DETACHED},THREAD_CLAIMED,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	)){
		free(thread->stack);
		free(thread);
	}
	return 0;
}

int pthread_equal(pthread_t a,pthread_t b){ return a==b; }

int pthread_kill(pthread_t thread,int sig){
	int tid;
	intn_t r;
	if(unlikely(!thread||sig<0||sig>64))return EINVAL;
	if((tid=__atomic_load_n(&thread->tid,__ATOMIC_ACQUIRE))==0)return ESRCH;
	r=syscall(SYS_tgkill,(uintn_t)(intn_t)thread->tgid,
		(uintn_t)(intn_t)tid,(uintn_t)(intn_t)sig,0,0,0);
	return r<0?(int)-r:0;
}

int pthread_sigmask(int how,const sigset_t*set,sigset_t*old){
	if(sigprocmask(how,set,old)==0)return 0;
	return errno;
}

int pthread_cancel(pthread_t thread){
	if(unlikely(!thread))return ESRCH;
	__atomic_store_n(&thread->cancel_pending,1,__ATOMIC_RELEASE);
	return pthread_kill(thread,SIGCANCEL);
}

int pthread_setcancelstate(int state,int*oldstate){
	pthread_t self=pthread_self();
	if(!self||(state!=PTHREAD_CANCEL_ENABLE&&state!=PTHREAD_CANCEL_DISABLE))
		return EINVAL;
	if(oldstate)*oldstate=self->cancel_state;
	self->cancel_state=state;
	if(state==PTHREAD_CANCEL_ENABLE&&self->cancel_type==PTHREAD_CANCEL_ASYNCHRONOUS&&
	   __atomic_load_n(&self->cancel_pending,__ATOMIC_ACQUIRE))cancel_now();
	return 0;
}

int pthread_setcanceltype(int type,int*oldtype){
	pthread_t self=pthread_self();
	if(!self||(type!=PTHREAD_CANCEL_DEFERRED&&type!=PTHREAD_CANCEL_ASYNCHRONOUS))
		return EINVAL;
	if(oldtype)*oldtype=self->cancel_type;
	self->cancel_type=type;
	if(type==PTHREAD_CANCEL_ASYNCHRONOUS&&self->cancel_state==PTHREAD_CANCEL_ENABLE&&
	   __atomic_load_n(&self->cancel_pending,__ATOMIC_ACQUIRE))cancel_now();
	return 0;
}

void pthread_testcancel(void){
	pthread_t self=pthread_self();
	if(self&&self->cancel_state==PTHREAD_CANCEL_ENABLE&&
	   __atomic_load_n(&self->cancel_pending,__ATOMIC_ACQUIRE))cancel_now();
}

int pthread_mutexattr_init(pthread_mutexattr_t*attr){
	if(!attr)return EINVAL;
	attr->type=PTHREAD_MUTEX_DEFAULT;
	return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t*attr){
	if(!attr)return EINVAL;
	attr->type=0;
	return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t*attr,int type){
	if(!attr||(type!=PTHREAD_MUTEX_NORMAL&&type!=PTHREAD_MUTEX_RECURSIVE&&
	   type!=PTHREAD_MUTEX_ERRORCHECK))return EINVAL;
	attr->type=type;
	return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t*attr,int*type){
	if(!attr||!type)return EINVAL;
	*type=attr->type;
	return 0;
}

int pthread_mutex_init(pthread_mutex_t*mutex,const pthread_mutexattr_t*attr){
	if(!mutex)return EINVAL;
	memzero(mutex,sizeof(*mutex));
	mutex->type=attr?attr->type:PTHREAD_MUTEX_DEFAULT;
	return 0;
}

int pthread_mutex_destroy(pthread_mutex_t*mutex){
	if(!mutex)return EINVAL;
	if(__atomic_load_n(&mutex->state,__ATOMIC_ACQUIRE)!=0)return EBUSY;
	memzero(mutex,sizeof(*mutex));
	return 0;
}

int pthread_mutex_trylock(pthread_mutex_t*mutex){
	int expected=0,tid=current_tid();
	if(!mutex)return EINVAL;
	if(mutex->owner==tid){
		if(mutex->type==PTHREAD_MUTEX_RECURSIVE){
			mutex->recursion++;
			return 0;
		}
		return mutex->type==PTHREAD_MUTEX_ERRORCHECK?EDEADLK:EBUSY;
	}
	if(!__atomic_compare_exchange_n(&mutex->state,&expected,1,false,
	   __ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return EBUSY;
	mutex->owner=tid;
	mutex->recursion=1;
	return 0;
}

int pthread_mutex_lock(pthread_mutex_t*mutex){
	int expected=0,tid=current_tid();
	if(!mutex)return EINVAL;
	if(mutex->owner==tid){
		if(mutex->type==PTHREAD_MUTEX_RECURSIVE){
			mutex->recursion++;
			return 0;
		}
		if(mutex->type==PTHREAD_MUTEX_ERRORCHECK)return EDEADLK;
	}
	if(__atomic_compare_exchange_n(&mutex->state,&expected,1,false,
	   __ATOMIC_ACQUIRE,__ATOMIC_RELAXED))goto acquired;
	for(;;){
		if(__atomic_exchange_n(&mutex->state,2,__ATOMIC_ACQUIRE)==0)break;
		(void)raw_futex(&mutex->state,FUTEX_WAIT_PRIVATE,2,NULL);
	}
	acquired:
	mutex->owner=tid;
	mutex->recursion=1;
	return 0;
}

int pthread_mutex_unlock(pthread_mutex_t*mutex){
	int state,tid=current_tid();
	if(!mutex||mutex->owner!=tid)return EPERM;
	if(mutex->type==PTHREAD_MUTEX_RECURSIVE&&mutex->recursion>1){
		mutex->recursion--;
		return 0;
	}
	mutex->owner=0;
	mutex->recursion=0;
	state=__atomic_exchange_n(&mutex->state,0,__ATOMIC_RELEASE);
	if(state==2)(void)raw_futex(&mutex->state,FUTEX_WAKE_PRIVATE,1,NULL);
	return 0;
}

int pthread_condattr_init(pthread_condattr_t*attr){
	if(!attr)return EINVAL;
	attr->clock_id=CLOCK_REALTIME;
	return 0;
}

int pthread_condattr_destroy(pthread_condattr_t*attr){
	if(!attr)return EINVAL;
	attr->clock_id=0;
	return 0;
}

int pthread_condattr_setclock(pthread_condattr_t*attr,int clock_id){
	if(!attr||(clock_id!=CLOCK_REALTIME&&clock_id!=CLOCK_MONOTONIC))return EINVAL;
	attr->clock_id=clock_id;
	return 0;
}

int pthread_cond_init(pthread_cond_t*cond,const pthread_condattr_t*attr){
	if(!cond)return EINVAL;
	cond->sequence=0;
	cond->clock_id=attr?attr->clock_id:CLOCK_REALTIME;
	return 0;
}

int pthread_cond_destroy(pthread_cond_t*cond){
	if(!cond)return EINVAL;
	cond->sequence=0;
	return 0;
}

int pthread_cond_wait(pthread_cond_t*cond,pthread_mutex_t*mutex){
	unsigned sequence;
	int r;
	if(!cond||!mutex)return EINVAL;
	sequence=__atomic_load_n(&cond->sequence,__ATOMIC_ACQUIRE);
	if((r=pthread_mutex_unlock(mutex))!=0)return r;
	r=raw_futex(&cond->sequence,FUTEX_WAIT_PRIVATE,(int)sequence,NULL);
	{
		int lock_result=pthread_mutex_lock(mutex);
		if(lock_result)return lock_result;
	}
	return r==0||r==EAGAIN||r==EINTR?0:r;
}

int pthread_cond_timedwait(
	pthread_cond_t*cond,pthread_mutex_t*mutex,const struct timespec*abstime
){
	struct timespec now,relative;
	unsigned sequence;
	int r;
	if(!cond||!mutex||!abstime)return EINVAL;
	if(clock_gettime(cond->clock_id,&now)!=0)return errno;
	if(abstime->tv_sec<now.tv_sec||
	   (abstime->tv_sec==now.tv_sec&&abstime->tv_nsec<=now.tv_nsec))
		return ETIMEDOUT;
	relative.tv_sec=abstime->tv_sec-now.tv_sec;
	relative.tv_nsec=abstime->tv_nsec-now.tv_nsec;
	if(relative.tv_nsec<0){
		relative.tv_sec--;
		relative.tv_nsec+=1000000000L;
	}
	sequence=__atomic_load_n(&cond->sequence,__ATOMIC_ACQUIRE);
	if((r=pthread_mutex_unlock(mutex))!=0)return r;
	r=raw_futex(&cond->sequence,FUTEX_WAIT_PRIVATE,(int)sequence,&relative);
	{
		int lock_result=pthread_mutex_lock(mutex);
		if(lock_result)return lock_result;
	}
	if(r==0||r==EAGAIN||r==EINTR)return 0;
	return r;
}

int pthread_cond_signal(pthread_cond_t*cond){
	if(!cond)return EINVAL;
	__atomic_add_fetch(&cond->sequence,1,__ATOMIC_RELEASE);
	(void)raw_futex(&cond->sequence,FUTEX_WAKE_PRIVATE,1,NULL);
	return 0;
}

int pthread_cond_broadcast(pthread_cond_t*cond){
	if(!cond)return EINVAL;
	__atomic_add_fetch(&cond->sequence,1,__ATOMIC_RELEASE);
	(void)raw_futex(&cond->sequence,FUTEX_WAKE_PRIVATE,INT_MAX,NULL);
	return 0;
}

int pthread_once(pthread_once_t*once,void(*init)(void)){
	int expected=0;
	if(!once||!init)return EINVAL;
	if(__atomic_load_n(once,__ATOMIC_ACQUIRE)==2)return 0;
	if(__atomic_compare_exchange_n(once,&expected,1,false,
	   __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
		init();
		__atomic_store_n(once,2,__ATOMIC_RELEASE);
		(void)raw_futex(once,FUTEX_WAKE_PRIVATE,INT_MAX,NULL);
		return 0;
	}
	while(__atomic_load_n(once,__ATOMIC_ACQUIRE)!=2)
		(void)raw_futex(once,FUTEX_WAIT_PRIVATE,1,NULL);
	return 0;
}
