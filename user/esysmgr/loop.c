/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The one loop: an epoll over a signalfd, a timerfd armed for the first
 * deadline, and every descriptor anyone watches. Children are reaped as
 * SIGCHLD comes, each told to whoever started it; orphans handed to init
 * are reaped as well and forgotten.
 */
#include<errno.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<sys/signalfd.h>
#include<sys/timerfd.h>
#include<sys/wait.h>
#include"esysmgr.h"

struct watch{
	int fd;
	watch_fn fn;
	void*ctx;
	// unwatched while its event was being handled: freed after
	bool dead;
	watch*next_dead;
};

typedef struct child{
	list node;
	pid_t pid;
	child_fn fn;
	void*ctx;
}child;

static int epfd=-1,sigfd=-1,tfd=-1;
static list_queue timers=list_queue_initiator;
static list_queue children=list_queue_initiator;
static watch*dead_watches;
static void(*signal_handler)(int sig);
// counted up each time timers are fired
static uint64_t timer_round;

watch*watch_fd(int fd,uint32_t events,watch_fn fn,void*ctx){
	struct epoll_event ev={.events=events};
	watch*w=calloc(1,sizeof(*w));
	if(!w)return NULL;
	w->fd=fd;
	w->fn=fn;
	w->ctx=ctx;
	ev.data.ptr=w;
	if(epoll_ctl(epfd,EPOLL_CTL_ADD,fd,&ev)<0){
		mgr_log(LOG_ERR,"cannot watch descriptor %d: %s",fd,strerror(errno));
		free(w);
		return NULL;
	}
	return w;
}

void unwatch(watch*w){
	if(!w||w->dead)return;
	(void)epoll_ctl(epfd,EPOLL_CTL_DEL,w->fd,NULL);
	// an event for it may still be in the batch being handled
	w->dead=true;
	w->next_dead=dead_watches;
	dead_watches=w;
}

void timer_arm(mgr_timer*t,uint64_t due){
	list*l;
	timer_cancel(t);
	t->due=due;
	for(l=timers.head;l;l=list_next(l))if(container_of(l,mgr_timer,node)->due>due)break;
	list_queue_insert_before(&timers,l,&t->node);
	t->armed=true;
	t->round=timer_round;
}

void timer_arm_in(mgr_timer*t,uint64_t ms){
	uint64_t now=now_ms();
	// never, rather than a deadline wrapped round to the past
	timer_arm(t,ms>UINT64_MAX-now?UINT64_MAX:now+ms);
}

void timer_cancel(mgr_timer*t){
	if(!t->armed)return;
	list_queue_remove(&timers,&t->node);
	t->armed=false;
}

void child_watch(pid_t pid,child_fn fn,void*ctx){
	child*c=calloc(1,sizeof(*c));
	if(!c)return;
	c->pid=pid;
	c->fn=fn;
	c->ctx=ctx;
	list_queue_push(&children,&c->node);
}

void child_unwatch(pid_t pid){
	for(list*l=children.head;l;l=list_next(l)){
		child*c=container_of(l,child,node);
		if(c->pid!=pid)continue;
		list_queue_remove(&children,&c->node);
		free(c);
		return;
	}
}

void loop_on_signal(void(*fn)(int sig)){
	signal_handler=fn;
}

static void reap(void){
	int status;
	pid_t pid;
	while((pid=waitpid(-1,&status,WNOHANG))>0){
		for(list*l=children.head;l;l=list_next(l)){
			child*c=container_of(l,child,node);
			if(c->pid!=pid)continue;
			list_queue_remove(&children,&c->node);
			c->fn(c->ctx,pid,status);
			free(c);
			break;
		}
	}
}

static void on_signals(void*ctx,uint32_t events){
	struct signalfd_siginfo info[8];
	ssize_t n;
	bool chld=false;
	(void)ctx;(void)events;
	while((n=read(sigfd,info,sizeof(info)))>0){
		for(size_t i=0;i<(size_t)n/sizeof(info[0]);i++){
			if(info[i].ssi_signo==SIGCHLD)chld=true;
			else if(signal_handler)signal_handler((int)info[i].ssi_signo);
		}
	}
	// one SIGCHLD may stand for several children, and none may be lost
	if(chld)reap();
}

// the timerfd, armed for the first deadline
static void rearm(void){
	struct itimerspec spec={0};
	if(timers.head){
		uint64_t due=container_of(timers.head,mgr_timer,node)->due,now=now_ms();
		uint64_t left=due>now?due-now:1;
		spec.it_value.tv_sec=(time_t)(left/1000);
		spec.it_value.tv_nsec=(int64_t)(left%1000)*1000000;
	}
	(void)timerfd_settime(tfd,0,&spec,NULL);
}

/*
 * Every timer due by now that was armed before this round: one armed again
 * as it fires, due at once as a restart that failed straight away is,
 * waits for the next round, after the loop looked at everything else.
 * Otherwise it would fire again and again here, and nothing else would.
 */
static void on_timer(void*ctx,uint32_t events){
	uint64_t count,now=now_ms(),round=++timer_round;
	(void)ctx;(void)events;
	(void)read(tfd,&count,sizeof(count));
	for(;;){
		mgr_timer*t=NULL;
		for(list*l=timers.head;l;l=list_next(l)){
			mgr_timer*c=container_of(l,mgr_timer,node);
			if(c->due>now)break;
			if(c->round<round){
				t=c;
				break;
			}
		}
		if(!t)break;
		timer_cancel(t);
		t->fn(t);
	}
}

int loop_init(void){
	sigset_t mask;
	if((epfd=epoll_create1(EPOLL_CLOEXEC))<0)return errno;
	sigemptyset(&mask);
	sigaddset(&mask,SIGCHLD);
	sigaddset(&mask,SIGTERM);
	sigaddset(&mask,SIGINT);
	sigaddset(&mask,SIGHUP);
	sigaddset(&mask,SIGPWR);
	sigaddset(&mask,SIGUSR1);
	sigaddset(&mask,SIGUSR2);
	sigprocmask(SIG_BLOCK,&mask,NULL);
	if((sigfd=signalfd(-1,&mask,SFD_NONBLOCK|SFD_CLOEXEC))<0)return errno;
	if((tfd=timerfd_create(CLOCK_MONOTONIC,TFD_NONBLOCK|TFD_CLOEXEC))<0)return errno;
	if(!watch_fd(sigfd,EPOLLIN,on_signals,NULL)||!watch_fd(tfd,EPOLLIN,on_timer,NULL))return ENOMEM;
	// whatever ended before the signalfd was there
	reap();
	return 0;
}

void loop_run_once(int timeout_ms){
	struct epoll_event ev[16];
	int n;
	rearm();
	n=epoll_wait(epfd,ev,16,timeout_ms);
	for(int i=0;i<n;i++){
		watch*w=ev[i].data.ptr;
		if(!w->dead)w->fn(w->ctx,ev[i].events);
	}
	while(dead_watches){
		watch*w=dead_watches;
		dead_watches=w->next_dead;
		free(w);
	}
}
