/* POSIX threads implemented over Linux-compatible clone and futex ABIs. */
#ifndef _PTHREAD_H
#define _PTHREAD_H

#include<stdint.h>
#include<stddef.h>
#include<signal.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct __pthread* pthread_t;
typedef unsigned pthread_key_t;

typedef struct pthread_attr_t{
	size_t stack_size;
	int detach_state;
}pthread_attr_t;

typedef struct pthread_mutexattr_t{
	int type;
}pthread_mutexattr_t;

typedef struct pthread_mutex_t{
	volatile int state;
	volatile int owner;
	unsigned recursion;
	int type;
}pthread_mutex_t;

typedef struct pthread_condattr_t{
	int clock_id;
}pthread_condattr_t;

typedef struct pthread_cond_t{
	volatile unsigned sequence;
	int clock_id;
}pthread_cond_t;

typedef volatile int pthread_once_t;

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_MUTEX_NORMAL 0
#define PTHREAD_MUTEX_RECURSIVE 1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT PTHREAD_MUTEX_NORMAL
#define PTHREAD_CANCEL_ENABLE 0
#define PTHREAD_CANCEL_DISABLE 1
#define PTHREAD_CANCEL_DEFERRED 0
#define PTHREAD_CANCEL_ASYNCHRONOUS 1
#define PTHREAD_CANCELED ((void*)-1)
#define PTHREAD_STACK_MIN 32768
#define PTHREAD_MUTEX_INITIALIZER {0,0,0,PTHREAD_MUTEX_DEFAULT}
#define PTHREAD_COND_INITIALIZER {0,0}
#define PTHREAD_ONCE_INIT 0

extern int pthread_attr_init(pthread_attr_t*attr);
extern int pthread_attr_destroy(pthread_attr_t*attr);
extern int pthread_attr_setstacksize(pthread_attr_t*attr,size_t size);
extern int pthread_attr_getstacksize(const pthread_attr_t*attr,size_t*size);
extern int pthread_attr_setdetachstate(pthread_attr_t*attr,int state);
extern int pthread_attr_getdetachstate(const pthread_attr_t*attr,int*state);

extern int pthread_create(
	pthread_t*thread,const pthread_attr_t*attr,
	void*(*start)(void*),void*arg
);
extern _Noreturn void pthread_exit(void*result);
extern int pthread_join(pthread_t thread,void**result);
extern int pthread_detach(pthread_t thread);
extern pthread_t pthread_self(void);
extern int pthread_equal(pthread_t a,pthread_t b);
extern int pthread_kill(pthread_t thread,int sig);
extern int pthread_sigmask(int how,const sigset_t*set,sigset_t*old);

extern int pthread_cancel(pthread_t thread);
extern int pthread_setcancelstate(int state,int*oldstate);
extern int pthread_setcanceltype(int type,int*oldtype);
extern void pthread_testcancel(void);

extern int pthread_mutexattr_init(pthread_mutexattr_t*attr);
extern int pthread_mutexattr_destroy(pthread_mutexattr_t*attr);
extern int pthread_mutexattr_settype(pthread_mutexattr_t*attr,int type);
extern int pthread_mutexattr_gettype(const pthread_mutexattr_t*attr,int*type);
extern int pthread_mutex_init(pthread_mutex_t*mutex,const pthread_mutexattr_t*attr);
extern int pthread_mutex_destroy(pthread_mutex_t*mutex);
extern int pthread_mutex_lock(pthread_mutex_t*mutex);
extern int pthread_mutex_trylock(pthread_mutex_t*mutex);
extern int pthread_mutex_unlock(pthread_mutex_t*mutex);

struct timespec;
extern int pthread_condattr_init(pthread_condattr_t*attr);
extern int pthread_condattr_destroy(pthread_condattr_t*attr);
extern int pthread_condattr_setclock(pthread_condattr_t*attr,int clock_id);
extern int pthread_cond_init(pthread_cond_t*cond,const pthread_condattr_t*attr);
extern int pthread_cond_destroy(pthread_cond_t*cond);
extern int pthread_cond_wait(pthread_cond_t*cond,pthread_mutex_t*mutex);
extern int pthread_cond_timedwait(
	pthread_cond_t*cond,pthread_mutex_t*mutex,const struct timespec*abstime
);
extern int pthread_cond_signal(pthread_cond_t*cond);
extern int pthread_cond_broadcast(pthread_cond_t*cond);
extern int pthread_once(pthread_once_t*once,void(*init)(void));
/* Handlers fork runs: prepare before it, last registered first; parent and child after, in order. */
extern int pthread_atfork(void(*prepare)(void),void(*parent)(void),void(*child)(void));

/* Called by the user CRT before main. */
extern void __pthread_initialize(void);
extern int __pthread_single_threaded(void);

#ifdef __cplusplus
}
#endif
#endif
