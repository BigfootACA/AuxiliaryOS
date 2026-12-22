/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<coro.h>
#include<coro-bus.h>
#include<coro-sync.h>
#include<coro-pool.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<pthread.h>

static coro_channel*channel;
static coro_mutex*mutex;
static unsigned total;
static unsigned events_seen;
static unsigned work_done;
static unsigned pool_accepted,pool_completed,pool_rejected;
static coro_condition*condition;
static unsigned waiting,woken,cancelled,timedout;
static unsigned fairness_done;

static int fairness_timer(void*arg){
	(void)arg;
	if(coro_sleep_until(coro_now()+1000000)<0)return -errno;
	fairness_done=1;
	return 0;
}

static int runtime_loop(void*arg){
	(void)arg;
	for(unsigned i=0;!fairness_done;i++){
		unsigned value=i,received;
		if(coro_channel_send(channel,&value,CORO_NEVER)<0||
			coro_channel_receive(channel,&received,CORO_NEVER)<0||received!=i)return -EIO;
	}
	return fairness_done?0:-EIO;
}

static int condition_waiter(void*arg){
	if(coro_mutex_lock(mutex,CORO_NEVER)<0)return -errno;
	waiting++;
	int r=coro_condition_wait(condition,mutex,CORO_NEVER),error=errno;
	if(!r&&arg){
		r=coro_condition_wait(condition,mutex,coro_now()+1000000);
		error=errno;
	}
	if(coro_mutex_unlock(mutex)<0)return -errno;
	if(r<0){
		if(error==ECANCELED)cancelled++;
		else if(error==ETIMEDOUT)timedout++;
		else return -error;
	}
	else woken++;
	return 0;
}

static int blocked_channel(void*arg){
	unsigned value=7;
	int r=arg?coro_channel_send(channel,&value,CORO_NEVER):
		coro_channel_receive(channel,&value,CORO_NEVER);
	if(r>=0||errno!=ECANCELED)return -EIO;
	cancelled++;
	return 0;
}

static int sync_cancellation(void){
	mutex=coro_mutex_create();
	condition=coro_condition_create();
	if(!mutex||!condition)return -errno;
	for(unsigned phase=0;phase<3;phase++){
		waiting=woken=cancelled=timedout=0;
		coro_scope*s=coro_scope_open(CORO_NEVER);
		void*timeout=(void*)(uintptr_t)(phase==2);
		if(!s||coro_spawn(s,NULL,condition_waiter,timeout,NULL)<0||
			coro_spawn(s,NULL,condition_waiter,timeout,NULL)<0)return -errno;
		while(waiting!=2)if(coro_yield()<0)return -errno;
		if(coro_mutex_destroy(mutex)>=0||errno!=EBUSY)return -EIO;
		if(coro_mutex_lock(mutex,CORO_NEVER)<0)return -errno;
		if(phase==1)coro_scope_cancel(s);
		else if(coro_condition_signal(condition,1)<0)return -errno;
		if(coro_yield()<0||coro_mutex_unlock(mutex)<0)return -errno;
		if(coro_scope_join(s)<0||woken!=(phase==0?2:0)||
			cancelled!=(phase==1?2:0)||timedout!=(phase==2?2:0))return -EIO;
		coro_scope_close(s);
	}
	if(coro_mutex_lock(mutex,CORO_NEVER)<0)return -errno;
	if(coro_condition_wait(condition,mutex,coro_now()+1000000)>=0||errno!=ETIMEDOUT)return -EIO;
	if(coro_mutex_unlock(mutex)<0||coro_condition_destroy(condition)<0||
		coro_mutex_destroy(mutex)<0)return -errno;
	for(unsigned phase=0;phase<2;phase++){
		channel=coro_channel_create(1,sizeof(unsigned));
		unsigned value=1;
		if(!channel)return -errno;
		if(phase&&coro_channel_send(channel,&value,CORO_NEVER)<0)return -errno;
		coro_scope*s=coro_scope_open(CORO_NEVER);
		cancelled=0;
		if(!s||coro_spawn(s,NULL,blocked_channel,(void*)(uintptr_t)phase,NULL)<0||coro_yield()<0)return -errno;
		coro_scope_cancel(s);
		if(coro_scope_join(s)<0||cancelled!=1)return -EIO;
		coro_scope_close(s);
		if(coro_channel_destroy(channel)<0)return -errno;
	}
	channel=coro_channel_create(1,sizeof(unsigned));
	coro_scope*s=coro_scope_open(CORO_NEVER);
	fairness_done=0;
	if(!channel||!s||coro_spawn(s,NULL,runtime_loop,NULL,NULL)<0||
		coro_spawn(s,NULL,fairness_timer,NULL,NULL)<0)return -errno;
	if(coro_scope_join(s)<0||coro_scope_close(s)<0||coro_channel_destroy(channel)<0)return -errno;
	return 0;
}

static void event(int bus,int sub,const ipcbus_message*message,void*arg){
	(void)bus;(void)sub;(void)message;(void)arg;
	events_seen++;
}

static int producer(void*arg){
	(void)arg;
	for(unsigned i=0;i<1000;i++)if(coro_channel_send(channel,&i,CORO_NEVER)<0)return -errno;
	return 0;
}

static int consumer(void*arg){
	(void)arg;
	for(unsigned i=0;i<1000;i++){
		unsigned value;
		if(coro_channel_receive(channel,&value,CORO_NEVER)<0||value!=i)return -EIO;
		if(coro_mutex_lock(mutex,CORO_NEVER)<0)return -errno;
		total+=value;
		if(coro_mutex_unlock(mutex)<0)return -errno;
	}
	return 0;
}

static int32_t echo(int bus,ipcbus_call*call,const ipcbus_message*msg,void*arg){
	(void)bus;(void)arg;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_view(&w,msg->value);
	int r=ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
	return r;
}

static int deferred(const coro_bus_result*request,ipcbus_writer*answer,void*arg){
	(void)arg;
	if(coro_sleep_until(coro_now()+1000000)<0)return -errno;
	return ipcbus_write_view(answer,coro_bus_result_value(request))?-EIO:0;
}

static int slow_reply(const coro_bus_result*request,ipcbus_writer*answer,void*arg){
	(void)request;(void)arg;
	if(coro_sleep_until(coro_now()+1000000)<0)return -errno;
	return ipcbus_write_string(answer,"late")?-EIO:0;
}

static int root(void*arg){
	(void)arg;
	coro_bus*bus;
	if(coro_bus_create(&bus)<0)return -errno;
	int fd=coro_bus_number(bus);
	mode_t mode=0;
	int event_fd=fcntl(fd,F_DUPFD_CLOEXEC,0);
	coro_fd*adopted;
	if(event_fd<0)return -errno;
	if(coro_fd_adopt(event_fd,&adopted)>=0||errno!=ENOTSUP)return -EIO;
	if(coro_fd_adopt_event(event_fd,&adopted)<0||coro_fd_close(adopted)<0)
		return -errno;
	if(ipcbus_create_method(fd,"/test/coroutine","Echo",echo,NULL)<0)return -errno;
	if(ipcbus_set_mode(fd,0700)<0)return -errno;
	if(coro_bus_diagnostics(bus,"/test/coroutine")<0)return -errno;
	coro_scope*methods=coro_scope_open(CORO_NEVER);
	if(!methods)return -ENOMEM;
	int deferred_fd=coro_bus_serve(bus,methods,"/test/coroutine","Deferred",deferred,NULL);
	int slow_fd=coro_bus_serve(bus,methods,"/test/coroutine","Slow",slow_reply,NULL);
	if(deferred_fd<0||slow_fd<0||
		ipcbus_get_perm(deferred_fd,NULL,NULL,&mode,NULL,NULL)<0||mode!=0700)
		return errno?:-EIO;
	int source=ipcbus_create_channel(fd,"/test/coroutine","Events");
	if(source<0||ipcbus_subscribe(fd,"/test/coroutine","Events",event,NULL)<0)return -errno;
	for(unsigned i=0;i<100;i++)if(ipcbus_send_channel(source,NULL)<0)return -errno;
	test_wait_while(events_seen<100){
		int count=ipcbus_poll(fd,0);
		if(count<0||count>32)return -EIO;
		if(!count)return -EIO;
	}
	ipcbus_value*value=ipcbus_value_string("retained reply");
	if(!value)return -ENOMEM;
	coro_bus_result*r;
	if(coro_bus_call(bus,"/test/coroutine","Echo",value,CORO_NEVER,&r)<0)return -errno;
	ipcbus_value_free(value);
	const char*text=ipcbus_view_string(coro_bus_result_value(r),NULL);
	if(!text||strcmp(text,"retained reply"))return -EIO;
	coro_bus_result_release(r);
	value=ipcbus_value_string("after yield");
	if(!value)return -ENOMEM;
	if(coro_bus_call(bus,"/test/coroutine","Deferred",value,CORO_NEVER,&r)<0)return -errno;
	ipcbus_value_free(value);
	text=ipcbus_view_string(coro_bus_result_value(r),NULL);
	if(!text||strcmp(text,"after yield"))return -EIO;
	coro_bus_result_release(r);
	int pipe[2];
	if(pipe2(pipe,0)<0)return -errno;
	value=ipcbus_value_fd(pipe[0]);
	if(!value)return -ENOMEM;
	if(coro_bus_call(bus,"/test/coroutine","Echo",value,CORO_NEVER,&r)<0)return -errno;
	ipcbus_value_free(value);
	int received=ipcbus_view_take_fd(coro_bus_result_value(r));
	if(received<0)return -EIO;
	coro_bus_result*retained=r;
	for(unsigned i=0;i<100;i++){
		coro_deadline deadline=coro_now()+(i%2?500000:2000000);
		int status=coro_bus_call(bus,"/test/coroutine","Slow",NULL,deadline,&r);
		if(status<0){if(errno!=ETIMEDOUT)return -errno;}
		else coro_bus_result_release(r);
	}
	if(coro_sleep_until(coro_now()+3000000)<0)return -errno;
	r=retained;
	coro_bus_result_release(r);
	close(received);close(pipe[0]);close(pipe[1]);
	if(coro_bus_call(bus,"/test/coroutine","DumpCoroutines",NULL,CORO_NEVER,&r)<0)return -errno;
	if(!ipcbus_view_count(coro_bus_result_value(r)))return -EIO;
	coro_bus_result_release(r);
	coro_scope_close(methods);
	if(coro_bus_close(bus)<0)return -errno;
	channel=coro_channel_create(4,sizeof(unsigned));
	mutex=coro_mutex_create();
	if(!channel||!mutex)return -errno;
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	if(coro_spawn(s,NULL,producer,NULL,NULL)<0||coro_spawn(s,NULL,consumer,NULL,NULL)<0)return -errno;
	if(coro_scope_join(s)<0||total!=499500)return -EIO;
	coro_scope_close(s);
	coro_channel_close(channel);
	coro_channel_destroy(channel);
	coro_mutex_destroy(mutex);
	return sync_cancellation();
}

static int work(void*arg){
	(void)arg;
	return coro_sleep_until(coro_now()+1000000)<0?-errno:0;
}

static void done(void*arg,int status){
	(void)arg;
	if(!status)__atomic_add_fetch(&work_done,1,__ATOMIC_RELAXED);
}

static void race_done(void*arg,int status){
	(void)arg;(void)status;
	__atomic_add_fetch(&pool_completed,1,__ATOMIC_RELAXED);
}

static void*submitter(void*arg){
	coro_pool*p=arg;
	for(unsigned i=0;i<1000;i++){
		if(coro_pool_submit(p,work,NULL,0,race_done)==0)
			__atomic_add_fetch(&pool_accepted,1,__ATOMIC_RELAXED);
		else if(errno==ECANCELED){__atomic_add_fetch(&pool_rejected,1,__ATOMIC_RELAXED);break;}
		else if(errno!=EAGAIN)return (void*)1;
	}
	return NULL;
}

int coro_bus_sync_test(void){
	int r=coro_run(NULL,root,NULL);
	if(r)printf("coro epoll stage error %d\n",errno);
	if(!r){
		total=events_seen=0;
		coro_config config={.poller="poll"};
		r=coro_run(&config,root,NULL);
		if(r)printf("coro poll stage error %d\n",errno);
	}
#if !defined(__riscv)
	if(!r){
		coro_pool*p=coro_pool_create(NULL,2,128,65536);
		if(!p)r=-1;
		else{
			for(unsigned i=0;i<100;i++)if(coro_pool_submit(p,work,NULL,0,done)<0){r=-1;break;}
			if(coro_pool_close(p)<0||work_done!=100)r=-1;
			if(coro_pool_destroy(p)<0)r=-1;
		}
	}
	for(unsigned i=0;!r&&i<20;i++){
		coro_pool*p=coro_pool_create(NULL,2,128,65536);
		pthread_t thread;
		pool_accepted=pool_completed=pool_rejected=0;
		if(!p||pthread_create(&thread,NULL,submitter,p))return 1;
		while(!__atomic_load_n(&pool_accepted,__ATOMIC_ACQUIRE))usleep(100);
		if(i&1)coro_pool_cancel(p);
		if(coro_pool_close(p)<0)r=-1;
		void*status=NULL;
		if(pthread_join(thread,&status)||status||pool_completed!=pool_accepted)r=-1;
		if(coro_pool_submit(p,work,NULL,0,race_done)>=0||errno!=ECANCELED)r=-1;
		if(coro_pool_destroy(p)<0)r=-1;
	}
#else
	(void)work;(void)done;(void)submitter;
#endif
	printf("coro bus/sync: %s (%d)\n",r?"FAIL":"PASS",r?errno:0);
	return r!=0;
}
