/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS self test, through the kernel interface: names, events and their
 * limits, pool reuse, kernel methods, and calls answered by a kernel task
 * through a bus queue, including timeouts, signals and a server that goes
 * away. Every name it takes is gone again at the end.
 */
#define TAG "ipcbus-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>

#define PATH "/kernel/test/ipcbus"

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

static const uint8_t*payload(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ent){
	const struct ipcbus_msg_hdr*hdr=ipcbus_kconn_msg(conn,ent->off);
	return hdr?(const uint8_t*)hdr+hdr->payload_off:NULL;
}

static void release_all(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ents,size_t n){
	uint32_t handles[IPCBUS_RECV_BATCH];
	size_t count=0,got;
	for(size_t i=0;i<n;i++)if(ents[i].off!=IPCBUS_OFF_NONE)handles[count++]=ents[i].handle;
	if(count)check(!ipcbus_kconn_recv(conn,handles,count,NULL,0,0,&got),"release received messages");
}

static int echo(ipcbus_kcall*call,void*priv){
	uint8_t buf[64];
	size_t len=ipcbus_kcall_length(call);
	pid_t pid=-1;
	if(len>sizeof(buf))return -E2BIG;
	if(ipcbus_kcall_read(call,0,buf,len))return -EFAULT;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	if(pid)return -EPERM;
	(*(unsigned*)priv)++;
	if(ipcbus_kcall_reply(call,buf,len))return -EMSGSIZE;
	return 7;
}

static void test_names(void){
	ipcbus_kchannel*a,*b;
	ipcbus_kmethod*m;
	unsigned calls=0;
	check(ipcbus_kchannel_create("relative","X",&a)==EINVAL,"a path must be absolute");
	check(ipcbus_kchannel_create("/a//b","X",&a)==EINVAL,"a path has no empty component");
	check(ipcbus_kchannel_create("/a/","X",&a)==EINVAL,"a path has no trailing slash");
	check(ipcbus_kchannel_create("/a/../b","X",&a)==EINVAL,"a path has no dot-dot component");
	check(ipcbus_kchannel_create("/a","bad name",&a)==EINVAL,"a name has no spaces");
	if(!check(!ipcbus_kchannel_create(PATH,"Names",&a),"create a channel"))return;
	check(ipcbus_kchannel_create(PATH,"Names",&b)==EEXIST,"a second channel of one name is refused");
	if(check(!ipcbus_kmethod_create(PATH,"Names",echo,&calls,&m),"a method may share a channel's name"))
		ipcbus_kmethod_destroy(m);
	ipcbus_kchannel_destroy(a);
	if(check(!ipcbus_kchannel_create(PATH,"Names",&b),"the name is free once its channel is gone"))
		ipcbus_kchannel_destroy(b);
}

static void test_events(void){
	struct ipcbus_recv_ent e[8];
	ipcbus_kconn*c1=NULL,*c2=NULL;
	ipcbus_ksub*s1=NULL,*s2=NULL;
	ipcbus_kchannel*ch=NULL;
	size_t n=0;
	bool good;
	int r;
	if(!check(!ipcbus_kconn_create(0,&c1)&&!ipcbus_kconn_create(0,&c2),"create two kernel connections"))goto out;
	check(!ipcbus_kconn_subscribe(c1,PATH,"Events",11,&s1),"subscribe before the channel exists");
	check(ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n)==EAGAIN,"nothing is queued before the channel exists");
	if(!check(!ipcbus_kchannel_create(PATH,"Events",&ch),"create the channel"))goto out;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP&&e[0].cookie==11,"an early subscriber hears the channel come up");
	check(!ipcbus_kconn_subscribe(c2,PATH,"Events",22,&s2),"subscribe to a channel that exists");
	r=ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP&&e[0].cookie==22,"a late subscriber hears it is up");
	for(uint32_t i=0;i<3;i++)check(!ipcbus_kchannel_send(ch,&i,sizeof(i)),"send an event");
	for(int k=0;k<2;k++){
		ipcbus_kconn*c=k?c2:c1;
		r=ipcbus_kconn_recv(c,NULL,0,e,8,100,&n);
		good=!r&&n==3;
		for(size_t i=0;good&&i<n;i++){
			const struct ipcbus_msg_hdr*hdr=ipcbus_kconn_msg(c,e[i].off);
			uint32_t value;
			memcpy(&value,payload(c,&e[i]),sizeof(value));
			good=e[i].type==IPCBUS_MSG_EVENT&&e[i].cookie==(k?22U:11U)&&value==i&&
				hdr->payload_len==sizeof(value)&&!hdr->pid&&
				(!i||hdr->seq==ipcbus_kconn_msg(c,e[i-1].off)->seq+1);
		}
		check(good,"every subscriber gets each event once, in order, from pid 0");
		release_all(c,e,n);
	}
	ipcbus_kchannel_destroy(ch);
	ch=NULL;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_HANGUP,"a subscriber hears its channel go");
	if(!check(!ipcbus_kchannel_create(PATH,"Events",&ch),"create the channel again"))goto out;
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==1&&e[0].type==IPCBUS_MSG_UP,"and hears it come back");
	r=ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n);
	check(!r&&n==2&&e[0].type==IPCBUS_MSG_HANGUP&&e[1].type==IPCBUS_MSG_UP,"unread changes are reported in order");
	ipcbus_kchannel_send(ch,"x",1);
	ipcbus_kchannel_send(ch,"y",1);
	ipcbus_ksub_destroy(s2);
	s2=NULL;
	check(ipcbus_kconn_recv(c2,NULL,0,e,8,0,&n)==EAGAIN,"ending a subscription drops what it had queued");
	r=ipcbus_kconn_recv(c1,NULL,0,e,8,0,&n);
	check(!r&&n==2,"the other subscriber still has its events");
	release_all(c1,e,n);
	out:
	ipcbus_ksub_destroy(s1);
	ipcbus_ksub_destroy(s2);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c1);
	ipcbus_kconn_destroy(c2);
}

static void test_overflow(void){
	struct ipcbus_recv_ent e[IPCBUS_RECV_BATCH];
	ipcbus_kchannel*ch=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*s=NULL;
	size_t n,events=0;
	uint64_t lost=0;
	int r;
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_DEFAULT,&c),"create a connection"))return;
	if(!check(!ipcbus_kchannel_create(PATH,"Flood",&ch),"create a channel to flood"))goto out;
	check(!ipcbus_kconn_subscribe(c,PATH,"Flood",1,&s),"subscribe without reading");
	ipcbus_kconn_recv(c,NULL,0,e,1,0,&n);
	// the sender never waits, however far behind the subscriber is
	for(uint32_t i=0;i<IPCBUS_SUB_QUEUE_MAX+44;i++)
		if(ipcbus_kchannel_send(ch,&i,sizeof(i)))break;
	while(!(r=ipcbus_kconn_recv(c,NULL,0,e,IPCBUS_RECV_BATCH,0,&n))){
		for(size_t i=0;i<n;i++){
			if(e[i].type==IPCBUS_MSG_EVENT)events++;
			else if(e[i].type==IPCBUS_MSG_LOST)lost+=(uint64_t)e[i].arg;
		}
		release_all(c,e,n);
	}
	check(r==EAGAIN&&events==IPCBUS_SUB_QUEUE_MAX&&lost==44,"a full queue drops events and counts every one");
	out:
	ipcbus_ksub_destroy(s);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c);
}

// recv one record, expecting a type
static bool recv_one(ipcbus_kconn*c,uint32_t type,struct ipcbus_recv_ent*e){
	size_t n=0;
	return !ipcbus_kconn_recv(c,NULL,0,e,1,0,&n)&&n==1&&e->type==type;
}

static void test_pool(void){
	enum{SIZE=10000,FIT=6};
	struct ipcbus_recv_ent e[FIT],more;
	struct ipcbus_info info;
	ipcbus_kchannel*ch=NULL;
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*s=NULL;
	uint8_t*buf;
	size_t got;
	bool good=true;
	if(!(buf=malloc(SIZE)))return;
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_MIN,&c),"create a smallest pool"))goto out;
	if(!check(!ipcbus_kchannel_create(PATH,"Pool",&ch),"create a channel for big events"))goto out;
	ipcbus_kconn_subscribe(c,PATH,"Pool",5,&s);
	recv_one(c,IPCBUS_MSG_UP,&more);
	for(int i=0;i<FIT;i++){
		memset(buf,i+1,SIZE);
		ipcbus_kchannel_send(ch,buf,SIZE);
		good=good&&recv_one(c,IPCBUS_MSG_EVENT,&e[i]);
	}
	check(good,"six big events fill a 64 KiB pool");
	ipcbus_kchannel_send(ch,buf,SIZE);
	check(recv_one(c,IPCBUS_MSG_LOST,&more)&&more.arg==1,"one more does not fit and is counted lost");
	// released out of order, the space cannot be reused yet
	uint32_t middle[2]={e[1].handle,e[2].handle};
	ipcbus_kconn_recv(c,middle,2,NULL,0,0,&got);
	ipcbus_kchannel_send(ch,buf,SIZE);
	check(recv_one(c,IPCBUS_MSG_LOST,&more),"space after the oldest held message stays taken");
	ipcbus_kconn_recv(c,&e[0].handle,1,NULL,0,0,&got);
	memset(buf,0x5A,SIZE);
	ipcbus_kchannel_send(ch,buf,SIZE);
	good=recv_one(c,IPCBUS_MSG_EVENT,&more);
	check(good&&more.off==0,"releasing the oldest frees all three and the ring wraps to the start");
	if(good){
		const uint8_t*data=payload(c,&more);
		bool same=true;
		for(size_t i=0;i<SIZE;i++)same=same&&data[i]==0x5A;
		check(same,"a wrapped message arrives whole");
	}
	uint32_t rest[4]={e[3].handle,e[4].handle,e[5].handle,more.handle};
	check(!ipcbus_kconn_recv(c,rest,4,NULL,0,0,&got),"release the rest");
	check(ipcbus_kconn_recv(c,rest,1,NULL,0,0,&got)==EINVAL,"a handle cannot be released twice");
	ipcbus_conn_info(c,&info);
	check(!info.pool_used&&!info.slots_used,"the pool is empty again");
	out:
	free(buf);
	ipcbus_ksub_destroy(s);
	ipcbus_kchannel_destroy(ch);
	ipcbus_kconn_destroy(c);
}

static void test_kmethod(void){
	ipcbus_kmethod*m=NULL;
	unsigned calls=0;
	char reply[64];
	size_t len=0;
	int status=0;
	if(!check(!ipcbus_kmethod_create(PATH,"Echo",echo,&calls,&m),"create a kernel method"))return;
	check(!ipcbus_kconn_call(NULL,PATH,"Echo","hello",5,reply,sizeof(reply),&len,&status,0)&&
		status==7&&len==5&&!memcmp(reply,"hello",5)&&calls==1,"a kernel method answers in the caller's context");
	check(ipcbus_kconn_call(NULL,PATH,"Echo","hello",5,reply,2,&len,&status,0)==EMSGSIZE&&len==5,
		"a short buffer gets EMSGSIZE and the size needed");
	check(ipcbus_kconn_call(NULL,PATH,"Nobody","",0,NULL,0,&len,&status,0)==ENOENT,"calling a missing method fails");
	ipcbus_kmethod_destroy(m);
	check(ipcbus_kconn_call(NULL,PATH,"Echo","x",1,reply,sizeof(reply),&len,&status,0)==ENOENT,
		"a destroyed method is gone");
}

// a kernel task answering a method through a bus queue
struct server{
	ipcbus_conn*conn;
	task*thread;
	volatile bool stop;
	volatile bool silent;
	volatile uint64_t last_call;
	volatile unsigned answered;
};

static int server_main(void*arg){
	struct server*s=arg;
	struct ipcbus_recv_ent e[4];
	uint32_t release[4];
	size_t n,nrel=0;
	while(!s->stop){
		int r=ipcbus_conn_recv(s->conn,release,nrel,e,4,20,0,&n);
		nrel=0;
		if(r==EPIPE)break;
		if(r)continue;
		for(size_t i=0;i<n;i++){
			if(e[i].type!=IPCBUS_MSG_CALL)continue;
			const struct ipcbus_msg_hdr*hdr=(const void*)(s->conn->pool.base+e[i].off);
			s->last_call=hdr->call_id;
			if(!s->silent){
				ipcbus_msg msg={.data={.kptr=(const uint8_t*)hdr+hdr->payload_off,.len=hdr->payload_len}};
				if(!ipcbus_reply(s->conn,hdr->call_id,42,&msg))s->answered++;
			}
			release[nrel++]=e[i].handle;
		}
	}
	return 0;
}

static task*spawn(const char*name,runnable_t*fn,void*arg){
	task*thread=task_create_kernel_ex(name,fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(!thread)return NULL;
	if(!(thread->signals=signal_state_new())||task_start(thread)){
		task_free(thread);
		return NULL;
	}
	return thread;
}

// wait for a task to finish and collect its exit code
static bool reap(task*thread,int*code){
	uint64_t deadline=timer_read_milliseconds()+5000;
	for(;;){
		bool done;
		sched_lock_acquire();
		done=thread->state==TASK_ZOMBIE&&!thread->oncpu;
		sched_lock_release();
		if(done)break;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
	return !task_join(thread,code);
}

struct caller{
	int result;
	volatile bool done;
};

static int caller_main(void*arg){
	struct caller*c=arg;
	char reply[16];
	size_t len;
	int status;
	c->result=ipcbus_kconn_call(NULL,PATH,"Queued","wait",4,reply,sizeof(reply),&len,&status,5000);
	c->done=true;
	return 0;
}

static bool wait_call(struct server*s,uint64_t after){
	uint64_t deadline=timer_read_milliseconds()+2000;
	while(s->last_call==after){
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
	return true;
}

static void test_queued(void){
	struct server s={0};
	struct caller c={0};
	ipcbus_msg late={0};
	ipcbus_method*m=NULL;
	task*caller=NULL;
	char reply[64];
	size_t len=0;
	uint64_t seen;
	int status=0,r=0,code;
	if(!check((s.conn=ipcbus_conn_new(0,true,&r))!=NULL,"create the server's connection"))return;
	if(!check(!ipcbus_method_create(s.conn,NULL,PATH,"Queued",99,NULL,NULL,&m),"serve a method from a queue"))goto out;
	if(!check((s.thread=spawn("ipcbus-server",server_main,&s))!=NULL,"start the server task"))goto out;
	check(!ipcbus_kconn_call(NULL,PATH,"Queued","ping",4,reply,sizeof(reply),&len,&status,2000)&&
		status==42&&len==4&&!memcmp(reply,"ping",4),"a queued call is answered by another task");
	// an answer that comes too late finds nobody
	s.silent=true;
	seen=s.last_call;
	check(ipcbus_kconn_call(NULL,PATH,"Queued","late",4,reply,sizeof(reply),&len,&status,50)==ETIMEDOUT,
		"a call nobody answers times out");
	wait_call(&s,seen);
	check(ipcbus_reply(s.conn,s.last_call,0,&late)==ENOENT,"the late answer is refused");
	// a signal ends a waiting call
	seen=s.last_call;
	if(check((caller=spawn("ipcbus-caller",caller_main,&c))!=NULL,"start a caller to interrupt")){
		check(wait_call(&s,seen),"the server has the call");
		signal_send(caller,SIGUSR1,SI_KERNEL,0);
		check(reap(caller,&code)&&c.result==EINTR,"a signal interrupts a waiting call");
	}
	// the server going away fails what it holds
	c=(struct caller){0};
	seen=s.last_call;
	if(check((caller=spawn("ipcbus-caller",caller_main,&c))!=NULL,"start a caller the server abandons")){
		check(wait_call(&s,seen),"the server has the call");
		s.stop=true;
		reap(s.thread,&code);
		s.thread=NULL;
		ipcbus_method_destroy(m);
		m=NULL;
		ipcbus_conn_shutdown(s.conn);
		check(reap(caller,&code)&&c.result==ECONNRESET,"a call the server never answers fails when it goes");
	}
	out:
	s.stop=true;
	if(s.thread)reap(s.thread,&code);
	if(m)ipcbus_method_destroy(m);
	ipcbus_conn_shutdown(s.conn);
	ipcbus_conn_put(s.conn);
}

static int ipcbus_selftest(void){
	size_t names=ipcbus_entry_count();
	passed=failed=0;
	test_names();
	test_events();
	test_overflow();
	test_pool();
	test_kmethod();
	test_queued();
	check(ipcbus_entry_count()==names,"every name taken is released");
	log_info("ipcbus self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus,"ipcbus","IPCBUS message bus self test",ipcbus_selftest,SELFTEST_DEFAULT);
