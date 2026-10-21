/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * ipcbus-stress [SECONDS[,SCALE]]: many processes and threads on IPCBUS at
 * once, for as long as asked (30 s unless given), while a controller kills
 * and restarts them at random. SCALE multiplies the clients, subscribers
 * and namers:
 *
 *   server      <ipcbus.h> methods Echo, Slow, Defer, Fd and Shm
 *   mtserver    four threads answering Echo on one bus with the raw calls
 *   client      <ipcbus.h> calls of every kind, sync and async, some
 *               cancelled, some timing out, now and then on a new bus
 *   mtclient    four threads calling on one bus with the raw calls
 *   publisher   channels sending bursts of events, some with a descriptor,
 *               closed and created again
 *   subscriber  subscriptions churned, events checked for content and order
 *   namer       four threads creating and closing names, and calling
 *               methods nobody answers
 *   propowner   properties made and closed again, their flags and
 *               permission bits changed, written by their owner, writes by
 *               others reviewed
 *   propclient  properties read, written and watched, half of them as a
 *               user other than root, whom the permissions refuse; values
 *               checked, a watcher's versions only going up, and reads
 *               never going back while a watch keeps the name
 *   watcher     names watched, events and changes taken by prefix, and
 *               everything monitored, all opened and closed again; each
 *               message checked for the name it is about
 *   sharer      one method name wanted by several, replacing each other
 *               and waiting in line for it, which clients call
 *   activator   starts methods under /stress/act when they are called,
 *               closes them again, and cannot start one of them
 *
 * Every answer and event is checked. What may fail is only what a server
 * dying or being slow explains, ENOENT, ECONNRESET, ETIMEDOUT and the like,
 * which are counted. A process that does not finish, or does not die when
 * killed, is reported as hung; and once all have exited the kernel's
 * /kernel/ipcbus Stats must be back where it started.
 */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<pthread.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<sys/ipcbus.h>
#include<ipcbus.h>

#define SERVERS 3
#define CLIENTS 6
#define MTCLIENTS 2
#define PUBLISHERS 2
#define SUBSCRIBERS 4
#define NAMERS 2
#define PROP_OWNERS 2
#define PROP_CLIENTS 4
#define THREADS 4
#define MAX_SIZE 65536
#define BATCH 32
#define ASYNC_MAX 16
#define DEFER_MAX 64
#define HELD_MAX 16
#define PIDS_KEPT 8
#define CALL_TIMEOUT 2000
#define FD_PROBE 1024
#define SRV_PATH "/stress/srv"
#define MT_PATH "/stress/mt"
#define CH_PATH "/stress/ch"
#define NAMES_PATH "/stress/names"
#define PROP_PATH "/stress/prop"

typedef enum role{R_SERVER,R_MTSERVER,R_CLIENT,R_MTCLIENT,R_PUBLISHER,R_SUBSCRIBER,R_NAMER,R_PROPOWNER,R_PROPCLIENT,R_WATCHER,R_SHARER,R_ACTIVATOR,ROLES}role;
static const char*const role_names[ROLES]={"server","mtserver","client","mtclient","publisher","subscriber","namer","propowner","propclient","watcher","sharer","activator"};
// how many of each, the ones that only use names the others made times the scale given
static const unsigned role_count[ROLES]={SERVERS,1,CLIENTS,MTCLIENTS,PUBLISHERS,SUBSCRIBERS,NAMERS,PROP_OWNERS,PROP_CLIENTS,2,3,1};
static const bool role_scales[ROLES]={false,false,true,true,false,true,true,false,true,false,false,false};

/*
 * Errors that servers dying and coming back, or being slow, explain, and
 * those property owners give: read only, and refused on review.
 */
enum{E_NOENT,E_CONNRESET,E_TIMEDOUT,E_NOBUFS,E_EXIST,E_TOOMANYREFS,E_ACCES,E_DOM,E_AGAIN,E_COUNT};
static const int expected_errnos[E_COUNT]={ENOENT,ECONNRESET,ETIMEDOUT,ENOBUFS,EEXIST,ETOOMANYREFS,EACCES,EDOM,EAGAIN};
static const char*const expected_names[E_COUNT]={"ENOENT","ECONNRESET","ETIMEDOUT","ENOBUFS","EEXIST","ETOOMANYREFS","EACCES","EDOM","EAGAIN"};

// counted by every process, in memory they all share
typedef struct counters{
	uint64_t calls,async,cancelled,kernel,fdpass,shm,deferred,oneway;
	uint64_t sends,events,lost,hangups;
	uint64_t names,resubscribed,rebuilt;
	uint64_t prop_reads,prop_writes,prop_owner_writes,prop_changes,prop_reviews,prop_remade;
	uint64_t prop_batches,prop_pairs_read;
	uint64_t watched_names,watched_events,watched_changes,monitored;
	uint64_t shared_calls,name_changes;
	uint64_t activations,activated_calls;
	uint64_t errors[E_COUNT];
	uint64_t fails;
}counters;

// what /kernel/ipcbus Stats tells, in the order it is printed
#define STATS 8
static const char*const stat_names[STATS]={"entries","conns","calls","subs","files","windows","properties","values"};

static counters*shared;
static uint64_t deadline;
static role my_role;
static unsigned my_index;
static uint64_t rng;
static int ctl_bus=-1;

#define count(field,n) ((void)__atomic_add_fetch(&shared->field,(uint64_t)(n),__ATOMIC_RELAXED))

/* -------------------------------------------------------------- helpers */

static uint64_t now_us(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000U+(uint64_t)ts.tv_nsec/1000U;
}

static uint64_t now_ms(void){
	return now_us()/1000U;
}

static bool over(void){
	return now_ms()>=deadline;
}

// the controller's pace between kills
static void pace(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(long)(ms%1000)*1000000L};
	while(nanosleep(&ts,&ts)<0&&errno==EINTR);
}

// a server being slow without giving up the CPU
static void spin_us(unsigned us){
	uint64_t end=now_us()+us;
	while(now_us()<end);
}

static uint64_t next(uint64_t*s){
	uint64_t x=*s;
	x^=x<<13;
	x^=x>>7;
	x^=x<<17;
	return *s=x;
}

static uint32_t below(uint64_t*s,uint32_t n){
	return n?(uint32_t)(next(s)%n):0;
}

static uint64_t seed_for(uint64_t salt){
	uint64_t s=now_us()^((uint64_t)getpid()<<32)^(salt*0x9E3779B97F4A7C15ULL);
	return s?s:1;
}

static noreturn void fail(const char*what,int err,long detail){
	printf("ipcbus stress: FAIL %s %u (pid %d): %s: %s (%ld)\n",
		role_names[my_role],my_index,getpid(),what,err?strerror(err):"-",detail);
	fflush(stdout);
	count(fails,1);
	_exit(1);
}

// an error the churn explains is counted, anything else fails
static void expect_error(const char*what,int err){
	for(int i=0;i<E_COUNT;i++)if(expected_errnos[i]==err){
		count(errors[i],1);
		return;
	}
	fail(what,err,0);
}

static uint8_t pattern_byte(uint64_t seed,size_t i){
	return (uint8_t)((seed>>((i&7)*8))^(i*131U+7U)^(i>>8));
}

static void fill(uint8_t*buf,size_t len,uint64_t seed){
	for(size_t i=0;i<len;i++)buf[i]=pattern_byte(seed,i);
}

static bool matches(const uint8_t*buf,size_t len,uint64_t seed){
	for(size_t i=0;i<len;i++)if(buf[i]!=pattern_byte(seed,i))return false;
	return true;
}

static bool same_blob(ipcbus_view v,size_t size,uint64_t seed){
	size_t len;
	const uint8_t*b=ipcbus_view_blob(v,&len);
	return b&&len==size&&matches(b,len,seed);
}

// what a client puts in its shared memory, by position in the memfd
static uint8_t shm_byte(uint64_t at){
	return (uint8_t)(at*131U+7U);
}

static uint64_t event_seed(uint64_t pid,uint64_t n){
	return pid*1000003U+n*0x9E3779B97F4A7C15ULL;
}

// mostly small, now and then up to MAX_SIZE
static size_t random_size(uint64_t*s){
	uint32_t r=below(s,100);
	if(r<40)return below(s,65);
	if(r<70)return 65+below(s,448);
	if(r<90)return 513+below(s,3584);
	if(r<98)return 4097+below(s,12288);
	return 16385+below(s,MAX_SIZE-16384+1);
}

static unsigned open_fds(void){
	unsigned n=0;
	for(int fd=0;fd<FD_PROBE;fd++)if(fcntl(fd,F_GETFD)>=0)n++;
	return n;
}

static void server_path(char*buf,size_t size,uint32_t server){
	if(server>=SERVERS)snprintf(buf,size,MT_PATH);
	else snprintf(buf,size,SRV_PATH "%u",server);
}

// a raw bus with its pool mapped
typedef struct raw_bus{
	int fd;
	const uint8_t*pool;
	uint32_t size;
}raw_bus;

static void raw_open(raw_bus*b,uint32_t pool){
	struct ipcbus_info info;
	void*map;
	if((b->fd=ipcbus_sys_create(IPCBUS_CLOEXEC,pool))<0)fail("ipcbus_create",errno,pool);
	if(ipcbus_sys_ctl(b->fd,IPCBUS_CTL_INFO,&info)<0)fail("ipcbus_ctl",errno,0);
	if((map=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,b->fd,0))==MAP_FAILED)fail("mmap pool",errno,0);
	b->pool=map;
	b->size=info.pool_size;
}

static const struct ipcbus_msg_hdr*raw_msg(const raw_bus*b,uint32_t off){
	return (const struct ipcbus_msg_hdr*)(b->pool+off);
}

static int raw_reg(int bus,int(*fn)(int,const struct ipcbus_reg_args*),const char*path,const char*name){
	struct ipcbus_reg_args a={.path=(uintptr_t)path,.name=(uintptr_t)name,.flags=IPCBUS_CLOEXEC};
	return fn(bus,&a);
}

// one thread of a process that runs several on one bus
typedef struct worker{
	pthread_t thread;
	unsigned index;
	uint64_t rng;
	raw_bus*bus;
	uint8_t*req;
	uint64_t*reqv;
	uint8_t*rep;
}worker;

static void run_workers(raw_bus*b,void*(*fn)(void*)){
	static worker workers[THREADS];
	for(unsigned i=0;i<THREADS;i++){
		worker*w=&workers[i];
		w->index=i;
		w->rng=seed_for(i+1);
		w->bus=b;
		// the request, its encoding and the answer each fit the largest call
		if(!(w->req=malloc(MAX_SIZE))||!(w->reqv=malloc(MAX_SIZE+64))||!(w->rep=malloc(MAX_SIZE+64)))fail("malloc",ENOMEM,0);
		if((errno=pthread_create(&w->thread,NULL,fn,w)))fail("pthread_create",errno,i);
	}
	for(unsigned i=0;i<THREADS;i++)pthread_join(workers[i].thread,NULL);
}

/* ------------------------------------------------------------- servers */

static ipcbus_call*deferred[DEFER_MAX];
static int64_t deferred_token[DEFER_MAX];
static unsigned ndeferred;

// Echo answers with what it was sent, its size as the status; Slow is busy a while first
static int32_t srv_echo(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_writer w;
	(void)bus;
	if(ud)spin_us(below(&rng,3000));
	if(!msg->value.at)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_view(&w,msg->value);
	ipcbus_reply_writer(call,(int32_t)ipcbus_view_size(msg->value),&w);
	ipcbus_writer_fini(&w);
	return 0;
}

static void answer_deferred(void){
	for(unsigned i=0;i<ndeferred;i++){
		ipcbus_value*v=ipcbus_value_int(deferred_token[i]+1);
		ipcbus_reply(deferred[i],1,v);
		ipcbus_value_free(v);
	}
	ndeferred=0;
}

// an INTEGER answered with one more, after this round of the poll loop
static int32_t srv_defer(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	int64_t token;
	(void)bus;(void)ud;
	if(!ipcbus_view_int(msg->value,&token))return -1;
	if(ndeferred==DEFER_MAX)answer_deferred();
	if(!(deferred[ndeferred]=ipcbus_defer(call)))return -2;
	deferred_token[ndeferred++]=token;
	return 0;
}

// {"pipe": FD} with a byte in it: answers {"byte": it, "back": FD} with 'z' to read
static int32_t srv_fd(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*answer;
	int p[2],fd;
	char c=0;
	(void)bus;(void)ud;
	if((fd=ipcbus_view_fd(ipcbus_view_get(msg->value,"pipe")))<0)return -1;
	if(read(fd,&c,1)!=1)return -2;
	if(pipe(p))return -3;
	(void)!write(p[1],"z",1);
	answer=ipcbus_value_map();
	ipcbus_value_set(answer,"byte",ipcbus_value_int(c));
	ipcbus_value_set(answer,"back",ipcbus_value_fd(p[0]));
	ipcbus_reply(call,0,answer);
	ipcbus_value_free(answer);
	close(p[0]);
	close(p[1]);
	return 0;
}

// {"shm": SHM, "base": where it starts in the memfd}: 1 when it shows what it should
static int32_t srv_shm(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_shm_ref ref;
	const uint8_t*at;
	int32_t ok=1;
	int64_t base;
	(void)bus;(void)call;(void)ud;
	if(!ipcbus_view_shm(ipcbus_view_get(msg->value,"shm"),&ref)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"base"),&base))return -1;
	if(ipcbus_shm_map(&ref,false,(void**)&at))return -2;
	for(uint64_t i=0;i<ref.size;i++)if(at[i]!=shm_byte((uint64_t)base+i)){
		ok=0;
		break;
	}
	ipcbus_shm_unmap(&ref,(void*)at);
	return ok;
}

static void run_server(void){
	static const struct{const char*name;ipcbus_method_cb cb;void*ud;}methods[]={
		{"Echo",srv_echo,NULL},{"Slow",srv_echo,(void*)1},{"Defer",srv_defer,NULL},
		{"Fd",srv_fd,NULL},{"Shm",srv_shm,NULL},
	};
	char path[32];
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX);
	if(bus<0)fail("ipcbus_create",errno,0);
	server_path(path,sizeof(path),my_index);
	// the one killed before this was reaped, its methods must be gone
	for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++)
		if(ipcbus_create_method(bus,path,methods[i].name,methods[i].cb,methods[i].ud)<0)
			fail("ipcbus_create_method",errno,(long)i);
	while(!over()){
		if(ipcbus_poll(bus,20)<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		answer_deferred();
	}
	ipcbus_destroy(bus);
}

// held back answers go with the next receive, as ipcbus-bench's echo server does
static void*mtserver_thread(void*arg){
	worker*t=arg;
	struct ipcbus_recv_ent ents[BATCH];
	struct ipcbus_recv_args a={.ents=(uintptr_t)ents,.ents_cap=BATCH,.timeout_ms=50};
	for(;;){
		int n=ipcbus_sys_recv(t->bus->fd,&a);
		if(n<0){
			if(errno==EINTR)continue;
			// the answer could not be given, its caller hears of that
			if(!(a.flags&IPCBUS_RECV_REPLY))fail("mtserver recv",errno,0);
			expect_error("mtserver reply",errno);
			a.flags=0;
			continue;
		}
		a.flags=0;
		a.nrelease_inline=0;
		if(!n&&over())break;
		for(int i=0;i<n;i++){
			if(ents[i].type==IPCBUS_MSG_CALL){
				const struct ipcbus_msg_hdr*h=raw_msg(t->bus,ents[i].off);
				struct ipcbus_reply_args r={
					.call_id=h->call_id,
					.data=(uintptr_t)((const uint8_t*)h+h->payload_off),
					.len=h->payload_len,
				};
				if(a.flags&IPCBUS_RECV_REPLY)ipcbus_sys_reply(t->bus->fd,&a.reply);
				a.reply=r;
				a.flags|=IPCBUS_RECV_REPLY;
			}
			if(ents[i].off==IPCBUS_OFF_NONE)continue;
			if(a.nrelease_inline<IPCBUS_RELEASE_INLINE)a.release_inline[a.nrelease_inline++]=ents[i].handle;
			else{
				struct ipcbus_recv_args rel={.release=(uintptr_t)&ents[i].handle,.nrelease=1};
				// a held back answer still needs its request in the pool
				if(a.flags&IPCBUS_RECV_REPLY){
					ipcbus_sys_reply(t->bus->fd,&a.reply);
					a.flags&=~IPCBUS_RECV_REPLY;
				}
				ipcbus_sys_recv(t->bus->fd,&rel);
			}
		}
	}
	return NULL;
}

static void run_mtserver(void){
	raw_bus b;
	raw_open(&b,IPCBUS_POOL_MAX);
	if(raw_reg(b.fd,ipcbus_sys_method,MT_PATH,"Echo")<0)fail("ipcbus_sys_method",errno,0);
	run_workers(&b,mtserver_thread);
	close(b.fd);
}

/* ------------------------------------------------------------- clients */

static int cl_bus=-1;
// the largest BLOB an answer in the client's pool can be: half the pool, less the headers
static size_t cl_max;
static int shm_fd=-1;
static uint8_t*shm_mem;
static uint8_t req[MAX_SIZE];
static ipcbus_writer cw;

typedef struct async_call{
	bool used;
	int fd;
	uint64_t seed;
	size_t size;
}async_call;

static async_call asyncs[ASYNC_MAX];
static unsigned outstanding;

static size_t client_size(void){
	size_t size=random_size(&rng);
	return size<cl_max?size:cl_max;
}

static uint64_t encode_blob(size_t size){
	uint64_t seed=next(&rng);
	fill(req,size,seed);
	ipcbus_writer_reset(&cw);
	ipcbus_write_blob(&cw,req,size);
	return seed;
}

static int sync_call(const char*path,const char*name,ipcbus_result*res){
	if(ipcbus_call_method_writer(cl_bus,path,name,&cw,res)<0){
		if(errno==EBADMSG||errno==EINVAL)fail(name,errno,0);
		expect_error(name,errno);
		return -1;
	}
	return 0;
}

static void client_echo(bool slow){
	uint32_t server=below(&rng,slow?SERVERS:SERVERS+1);
	size_t size=client_size();
	ipcbus_result res={.timeout_ms=slow?1+(int)below(&rng,4):CALL_TIMEOUT};
	uint64_t seed=encode_blob(size);
	char path[32];
	server_path(path,sizeof(path),server);
	if(sync_call(path,slow?"Slow":"Echo",&res))return;
	if(!same_blob(res.value,size,seed))fail("echo answer differs",0,(long)size);
	// the threaded server answers with status 0
	if(server<SERVERS&&res.status!=(int32_t)ipcbus_view_size(res.value))fail("echo status",0,res.status);
	ipcbus_result_release(cl_bus,&res);
	count(calls,1);
}

static void client_kernel(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	if(!below(&rng,8)){
		int64_t conns=0;
		ipcbus_writer_reset(&cw);
		ipcbus_write_null(&cw);
		if(sync_call("/kernel/ipcbus","Stats",&res))return;
		if(!ipcbus_view_int(ipcbus_view_get(res.value,"conns"),&conns)||conns<1)fail("Stats answer",0,(long)conns);
	}else{
		size_t size=below(&rng,4097);
		uint64_t seed=encode_blob(size);
		if(sync_call("/kernel/ipcbus","Ping",&res))return;
		if(!same_blob(res.value,size,seed))fail("Ping answer differs",0,(long)size);
	}
	ipcbus_result_release(cl_bus,&res);
	count(kernel,1);
}

static void client_defer(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	int64_t token=(int64_t)(next(&rng)>>2),got=0;
	char path[32];
	server_path(path,sizeof(path),below(&rng,SERVERS));
	ipcbus_writer_reset(&cw);
	ipcbus_write_int(&cw,token);
	if(sync_call(path,"Defer",&res))return;
	if(res.status!=1||!ipcbus_view_int(res.value,&got)||got!=token+1)fail("deferred answer",0,res.status);
	ipcbus_result_release(cl_bus,&res);
	count(deferred,1);
}

static void client_fd(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	char c='a'+(char)below(&rng,26),z=0,path[32];
	int p[2],back;
	int64_t byte=0;
	server_path(path,sizeof(path),below(&rng,SERVERS));
	if(pipe(p))fail("pipe",errno,0);
	(void)!write(p[1],&c,1);
	ipcbus_writer_reset(&cw);
	ipcbus_write_map_begin(&cw);
	ipcbus_write_key(&cw,"pipe");
	ipcbus_write_fd(&cw,p[0]);
	ipcbus_write_map_end(&cw);
	if(!sync_call(path,"Fd",&res)){
		if(res.status||!ipcbus_view_int(ipcbus_view_get(res.value,"byte"),&byte)||byte!=c)
			fail("descriptor answer",0,res.status);
		if((back=ipcbus_view_take_fd(ipcbus_view_get(res.value,"back")))<0)fail("no descriptor back",0,0);
		if(read(back,&z,1)!=1||z!='z')fail("descriptor back reads",errno,z);
		close(back);
		ipcbus_result_release(cl_bus,&res);
		count(fdpass,1);
	}
	close(p[0]);
	close(p[1]);
}

static void client_shm(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	uint64_t off=below(&rng,MAX_SIZE),size=1+below(&rng,(uint32_t)(MAX_SIZE-off));
	char path[32];
	server_path(path,sizeof(path),below(&rng,SERVERS));
	ipcbus_writer_reset(&cw);
	ipcbus_write_map_begin(&cw);
	ipcbus_write_key(&cw,"shm");
	ipcbus_write_shm(&cw,shm_fd,off,size,below(&rng,2));
	ipcbus_write_key(&cw,"base");
	ipcbus_write_int(&cw,(int64_t)off);
	ipcbus_write_map_end(&cw);
	if(sync_call(path,"Shm",&res))return;
	if(res.status!=1)fail("shared memory seen differs",0,res.status);
	ipcbus_result_release(cl_bus,&res);
	count(shm,1);
}

// whoever has the shared name answers, as an echo
static void client_shared(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	size_t size=client_size();
	uint64_t seed=encode_blob(size);
	if(sync_call("/stress/shared","Svc",&res))return;
	if(!same_blob(res.value,size,seed))fail("shared name's answer differs",0,(long)size);
	ipcbus_result_release(cl_bus,&res);
	count(shared_calls,1);
}

// a method that may have to be started first, or cannot be
static void client_activated(void){
	ipcbus_result res={.timeout_ms=CALL_TIMEOUT};
	size_t size=client_size();
	uint64_t seed=encode_blob(size);
	char name[16];
	snprintf(name,sizeof(name),"Svc%u",below(&rng,5));
	if(sync_call("/stress/act",name,&res))return;
	if(!same_blob(res.value,size,seed))fail("a started method's answer differs",0,(long)size);
	ipcbus_result_release(cl_bus,&res);
	count(activated_calls,1);
}

// to a server that may be dying, or to the kernel
static void client_oneway(void){
	uint32_t server=below(&rng,SERVERS+2);
	char path[32];
	encode_blob(client_size());
	if(server<=SERVERS)server_path(path,sizeof(path),server);
	else snprintf(path,sizeof(path),"/kernel/ipcbus");
	if(ipcbus_call_method_oneway_writer(cl_bus,path,server<=SERVERS?"Echo":"Ping",&cw)<0)expect_error("oneway",errno);
	else count(oneway,1);
}

static void on_async_done(int bus,int async,const ipcbus_message*msg,void*ud){
	async_call*c=ud;
	(void)bus;
	if(!c->used||c->fd!=async)fail("answer for a call not made",0,async);
	c->used=false;
	outstanding--;
	if(msg->type!=IPCBUS_MSG_REPLY)fail("async message type",0,msg->type);
	if(msg->error){
		expect_error("async call",msg->error);
		return;
	}
	if(!same_blob(msg->value,c->size,c->seed))fail("async answer differs",0,(long)c->size);
	count(async,1);
}

// up to ASYNC_MAX at once, some cancelled, all answered or timed out in the end
static void client_async(void){
	unsigned k=1+below(&rng,ASYNC_MAX);
	uint64_t until;
	ipcbus_set_timeout(cl_bus,below(&rng,4)?CALL_TIMEOUT:1+(int)below(&rng,5));
	for(unsigned i=0;i<k;i++){
		async_call*c=&asyncs[i];
		bool slow=!below(&rng,4);
		char path[32];
		server_path(path,sizeof(path),below(&rng,slow?SERVERS:SERVERS+1));
		c->size=client_size();
		c->seed=encode_blob(c->size);
		if((c->fd=ipcbus_call_method_async_writer(cl_bus,path,slow?"Slow":"Echo",&cw,on_async_done,c))<0){
			expect_error("call_async",errno);
			continue;
		}
		c->used=true;
		outstanding++;
	}
	for(unsigned i=0;i<k;i++)if(asyncs[i].used&&!below(&rng,4)){
		ipcbus_close(asyncs[i].fd);
		asyncs[i].used=false;
		outstanding--;
		count(cancelled,1);
	}
	until=now_ms()+CALL_TIMEOUT+3000;
	while(outstanding){
		if(now_ms()>=until)fail("async calls never finished",0,outstanding);
		if(ipcbus_poll(cl_bus,100)<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
	}
}

static int new_bus(void){
	static const uint32_t pools[]={IPCBUS_POOL_MIN,IPCBUS_POOL_DEFAULT,IPCBUS_POOL_MAX};
	uint32_t pool=pools[below(&rng,3)];
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,pool);
	if(bus<0)fail("ipcbus_create",errno,0);
	cl_max=pool/2-sizeof(struct ipcbus_msg_hdr)-IPCBUS_ALIGN;
	return bus;
}

static void run_client(void){
	unsigned fds=open_fds();
	ipcbus_writer_init(&cw,NULL,0);
	if((shm_fd=ipcbus_shm_create("stress",MAX_SIZE,(void**)&shm_mem))<0)fail("ipcbus_shm_create",errno,0);
	for(uint64_t i=0;i<MAX_SIZE;i++)shm_mem[i]=shm_byte(i);
	cl_bus=new_bus();
	while(!over()){
		uint32_t r=below(&rng,100);
		if(r<40)client_echo(false);
		else if(r<48)client_echo(true);
		else if(r<58)client_async();
		else if(r<66)client_kernel();
		else if(r<74)client_defer();
		else if(r<84)client_fd();
		else if(r<94)client_shm();
		else if(r<96)client_oneway();
		else if(r<98)client_shared();
		else if(r<99)client_activated();
		else{
			ipcbus_destroy(cl_bus);
			cl_bus=new_bus();
			count(rebuilt,1);
		}
	}
	ipcbus_destroy(cl_bus);
	ipcbus_writer_fini(&cw);
	munmap(shm_mem,MAX_SIZE);
	close(shm_fd);
	if(open_fds()!=fds)fail("descriptors left open",0,(long)open_fds()-(long)fds);
}

/*
 * Calls from four threads on one bus. Half take answers only up to
 * IPCBUS_REPLY_INLINE, so larger ones come in the pool and are given back
 * with the next call; one call in eight has a timeout of a few ms.
 */
static void*mtclient_thread(void*arg){
	worker*t=arg;
	uint32_t release=0;
	while(!over()){
		uint32_t target=below(&t->rng,6);
		size_t size=random_size(&t->rng);
		uint64_t seed=next(&t->rng);
		const char*name="Echo";
		char path[32];
		ipcbus_writer w;
		const void*data;
		size_t len;
		if(target<3)server_path(path,sizeof(path),SERVERS);
		else if(target<5)server_path(path,sizeof(path),below(&t->rng,SERVERS));
		else{
			snprintf(path,sizeof(path),"/kernel/ipcbus");
			name="Ping";
		}
		fill(t->req,size,seed);
		ipcbus_writer_init(&w,t->reqv,MAX_SIZE+64);
		ipcbus_write_blob(&w,t->req,size);
		if(ipcbus_writer_finish(&w,&data,&len))fail("encode",0,(long)size);
		struct ipcbus_call_args a={
			.path=(uintptr_t)path,
			.name=(uintptr_t)name,
			.data=(uintptr_t)data,
			.len=(uint32_t)len,
			.reply=(uintptr_t)t->rep,
			.reply_cap=below(&t->rng,2)?IPCBUS_REPLY_INLINE:MAX_SIZE+64,
			.timeout_ms=below(&t->rng,8)?CALL_TIMEOUT:1+(int)below(&t->rng,3),
			.release=release,
		};
		release=0;
		if(ipcbus_sys_call(t->bus->fd,&a)<0){
			expect_error("mtclient call",errno);
			continue;
		}
		if(a.reply_off!=IPCBUS_OFF_NONE){
			const struct ipcbus_msg_hdr*h=raw_msg(t->bus,a.reply_off);
			if(a.reply_off>=t->bus->size)fail("answer outside the pool",0,a.reply_off);
			data=(const uint8_t*)h+h->payload_off;
			len=h->payload_len;
			release=a.reply_handle;
		}else{
			data=t->rep;
			len=a.reply_len;
		}
		if(!same_blob(ipcbus_view_root(data,len,NULL),size,seed))fail("threaded echo differs",0,(long)size);
		count(calls,1);
	}
	return NULL;
}

static void run_mtclient(void){
	raw_bus b;
	raw_open(&b,below(&rng,2)?IPCBUS_POOL_DEFAULT:IPCBUS_POOL_MAX);
	run_workers(&b,mtclient_thread);
	close(b.fd);
}

/* ------------------------------------------------------------ channels */

static void run_publisher(void){
	uint8_t*buf=malloc(16384);
	int bus=ipcbus_create(),ch=-1,shared_ch=-1;
	pid_t self=getpid();
	ipcbus_writer w;
	uint64_t n=0;
	char name[16];
	if(!buf)fail("malloc",ENOMEM,0);
	if(bus<0)fail("ipcbus_create",errno,0);
	snprintf(name,sizeof(name),"Ev%u",my_index);
	ipcbus_writer_init(&w,NULL,0);
	while(!over()){
		unsigned burst=1+below(&rng,300);
		uint32_t r;
		// the one this replaced was reaped, its channel must be gone
		if(ch<0&&(ch=ipcbus_create_channel(bus,CH_PATH,name))<0)fail("ipcbus_create_channel",errno,0);
		// both publishers want this one
		if(shared_ch<0&&(shared_ch=ipcbus_create_channel(bus,CH_PATH,"Shared"))<0){
			if(errno!=EEXIST)fail("ipcbus_create_channel Shared",errno,0);
			count(errors[E_EXIST],1);
		}
		for(unsigned i=0;i<burst&&!over();i++,n++){
			int to=shared_ch>=0&&!below(&rng,4)?shared_ch:ch,p[2]={-1,-1};
			size_t len=below(&rng,16)?below(&rng,2049):below(&rng,16385);
			fill(buf,len,event_seed((uint64_t)self,n));
			ipcbus_writer_reset(&w);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"pub");
			ipcbus_write_int(&w,self);
			ipcbus_write_key(&w,"n");
			ipcbus_write_int(&w,(int64_t)n);
			ipcbus_write_key(&w,"data");
			ipcbus_write_blob(&w,buf,len);
			if(!below(&rng,16)&&!pipe(p)){
				ipcbus_write_key(&w,"fd");
				ipcbus_write_fd(&w,p[0]);
			}
			ipcbus_write_map_end(&w);
			if(ipcbus_send_channel_writer(to,&w)<0)expect_error("send",errno);
			else count(sends,1);
			if(p[0]>=0){
				close(p[0]);
				close(p[1]);
			}
		}
		r=below(&rng,16);
		if(r<2){
			ipcbus_close(ch);
			ch=-1;
		}else if(r<4&&shared_ch>=0){
			ipcbus_close(shared_ch);
			shared_ch=-1;
		}else if(r==4){
			ipcbus_destroy(bus);
			if((bus=ipcbus_create())<0)fail("ipcbus_create",errno,0);
			ch=shared_ch=-1;
			count(rebuilt,1);
		}
	}
	ipcbus_writer_fini(&w);
	ipcbus_destroy(bus);
	free(buf);
}

// one subscription and what it has seen so far
typedef struct sub_state{
	int fd;
	char name[16];
	uint64_t last_seq;
	pid_t pids[PIDS_KEPT];
	uint64_t last_n[PIDS_KEPT];
	unsigned npids;
}sub_state;

static sub_state subs[PUBLISHERS+1];
static int sub_bus=-1;

static void check_event(sub_state*s,const ipcbus_message*msg){
	int64_t pub=0,n=0;
	unsigned i;
	size_t len;
	const uint8_t*data;
	ipcbus_view fd;
	// a subscription sees its channel's events in the order they were sent
	if(msg->seq<=s->last_seq)fail("event out of order",0,(long)msg->seq);
	s->last_seq=msg->seq;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"pub"),&pub)||!ipcbus_view_int(ipcbus_view_get(msg->value,"n"),&n))
		fail("event fields",0,0);
	if(msg->tgid!=(pid_t)pub)fail("event sender",0,msg->tgid);
	if(!(data=ipcbus_view_blob(ipcbus_view_get(msg->value,"data"),&len))||!matches(data,len,event_seed((uint64_t)pub,(uint64_t)n)))
		fail("event data differs",0,(long)n);
	fd=ipcbus_view_get(msg->value,"fd");
	if(fd.at&&fcntl(ipcbus_view_fd(fd),F_GETFD)<0)fail("event descriptor",errno,0);
	// and each publisher's own numbering only goes up
	for(i=0;i<s->npids&&s->pids[i]!=(pid_t)pub;i++);
	if(i<s->npids){
		if((uint64_t)n<=s->last_n[i])fail("event numbering",0,(long)n);
	}else{
		i=s->npids<PIDS_KEPT?s->npids++:below(&rng,PIDS_KEPT);
		s->pids[i]=(pid_t)pub;
	}
	s->last_n[i]=(uint64_t)n;
}

static void on_channel(int bus,int sub,const ipcbus_message*msg,void*ud){
	sub_state*s=ud;
	(void)bus;
	if(sub!=s->fd)fail("event for another subscription",0,sub);
	switch(msg->type){
		case IPCBUS_MSG_UP:break;
		case IPCBUS_MSG_HANGUP:count(hangups,1);break;
		case IPCBUS_MSG_LOST:count(lost,msg->lost);break;
		case IPCBUS_MSG_EVENT:
			check_event(s,msg);
			count(events,1);
		break;
		default:fail("subscription message type",0,msg->type);
	}
}

static void subscribe(sub_state*s){
	s->last_seq=0;
	s->npids=0;
	if((s->fd=ipcbus_subscribe(sub_bus,CH_PATH,s->name,on_channel,s))<0)fail("ipcbus_subscribe",errno,0);
}

static void subscriber_bus(void){
	// a small pool, for some, loses events sooner
	sub_bus=ipcbus_create_ex(IPCBUS_CLOEXEC,my_index&1?IPCBUS_POOL_MIN:IPCBUS_POOL_MAX);
	if(sub_bus<0)fail("ipcbus_create",errno,0);
	for(unsigned i=0;i<PUBLISHERS+1;i++)subscribe(&subs[i]);
}

static void run_subscriber(void){
	unsigned fds=open_fds();
	for(unsigned i=0;i<PUBLISHERS;i++)snprintf(subs[i].name,sizeof(subs[i].name),"Ev%u",i);
	snprintf(subs[PUBLISHERS].name,sizeof(subs[PUBLISHERS].name),"Shared");
	subscriber_bus();
	while(!over()){
		if(ipcbus_poll(sub_bus,20)<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		// slow now and then, to lose events
		if(!below(&rng,64))spin_us(below(&rng,5000));
		if(!below(&rng,128)){
			sub_state*s=&subs[below(&rng,PUBLISHERS+1)];
			ipcbus_close(s->fd);
			subscribe(s);
			count(resubscribed,1);
		}
		if(!below(&rng,2048)){
			ipcbus_destroy(sub_bus);
			subscriber_bus();
			count(rebuilt,1);
		}
	}
	ipcbus_destroy(sub_bus);
	if(open_fds()!=fds)fail("descriptors left open",0,(long)open_fds()-(long)fds);
}

/* --------------------------------------------------------------- names */

// method, channel or subscription, by the call that made it
typedef struct held{
	int fd;
	bool channel;
}held;

// everything queued on the bus goes back, calls answered with a failure
static void namer_drain(raw_bus*b){
	struct ipcbus_recv_ent ents[BATCH];
	struct ipcbus_recv_args a={.ents=(uintptr_t)ents,.ents_cap=BATCH};
	uint32_t release[BATCH];
	int n=ipcbus_sys_recv(b->fd,&a);
	unsigned nrelease=0;
	// nothing queued
	if(n<0&&errno==EAGAIN)return;
	if(n<0)fail("namer recv",errno,0);
	for(int i=0;i<n;i++){
		if(ents[i].off==IPCBUS_OFF_NONE)continue;
		if(ents[i].type==IPCBUS_MSG_CALL){
			struct ipcbus_reply_args r={.call_id=raw_msg(b,ents[i].off)->call_id,.status=-1};
			// the caller may have given up already
			if(ipcbus_sys_reply(b->fd,&r)<0&&errno!=ENOENT)expect_error("namer reply",errno);
		}
		release[nrelease++]=ents[i].handle;
	}
	if(nrelease){
		struct ipcbus_recv_args rel={.release=(uintptr_t)release,.nrelease=nrelease};
		if(ipcbus_sys_recv(b->fd,&rel)<0)fail("namer release",errno,0);
	}
}

static void*namer_thread(void*arg){
	worker*t=arg;
	struct ipcbus_send_args send={.data=(uintptr_t)t->reqv};
	held h[HELD_MAX];
	unsigned nheld=0;
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,t->reqv,MAX_SIZE+64);
	ipcbus_write_int(&w,(int64_t)t->index);
	if(ipcbus_writer_finish(&w,&data,&len))fail("encode",0,0);
	send.len=(uint32_t)len;
	while(!over()){
		uint32_t op=below(&t->rng,10);
		char name[16];
		int fd=-1;
		snprintf(name,sizeof(name),"n%u",below(&t->rng,32));
		if(op<3&&nheld<HELD_MAX){
			if(op==0)fd=raw_reg(t->bus->fd,ipcbus_sys_method,NAMES_PATH,name);
			else if(op==1)fd=raw_reg(t->bus->fd,ipcbus_sys_channel,NAMES_PATH,name);
			else fd=raw_reg(t->bus->fd,ipcbus_sys_subscribe,NAMES_PATH,name);
			if(fd<0)expect_error("namer register",errno);
			else{
				h[nheld++]=(held){.fd=fd,.channel=op==1};
				count(names,1);
			}
		}else if(op<6&&nheld){
			unsigned i=below(&t->rng,nheld);
			close(h[i].fd);
			h[i]=h[--nheld];
		}else if(op==6){
			// answered by a namer's draining thread, if at all
			struct ipcbus_call_args a={
				.path=(uintptr_t)NAMES_PATH,
				.name=(uintptr_t)name,
				.data=(uintptr_t)data,
				.len=(uint32_t)len,
				.timeout_ms=1+(int)below(&t->rng,3),
			};
			if(ipcbus_sys_call(t->bus->fd,&a)<0)expect_error("namer call",errno);
		}else if(op<9&&nheld){
			held*c=&h[below(&t->rng,nheld)];
			if(c->channel&&ipcbus_sys_send(c->fd,&send)<0)expect_error("namer send",errno);
		}else if(t->index==0)namer_drain(t->bus);
	}
	while(nheld)close(h[--nheld].fd);
	return NULL;
}

static void run_namer(void){
	raw_bus b;
	raw_open(&b,IPCBUS_POOL_MIN);
	run_workers(&b,namer_thread);
	close(b.fd);
}

/* ----------------------------------------------------------- properties */

#define PROP_DATA_MAX 4096

// {"w": the writer's pid, "n": its count, "data": a BLOB made from both}
static void prop_value(ipcbus_writer*w,uint8_t*buf,uint64_t n){
	size_t len=below(&rng,PROP_DATA_MAX+1);
	pid_t self=getpid();
	fill(buf,len,event_seed((uint64_t)self,n));
	ipcbus_writer_reset(w);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"w");
	ipcbus_write_int(w,self);
	ipcbus_write_key(w,"n");
	ipcbus_write_int(w,(int64_t)n);
	ipcbus_write_key(w,"data");
	ipcbus_write_blob(w,buf,len);
	ipcbus_write_map_end(w);
}

static bool prop_value_ok(ipcbus_view v,int64_t*n){
	const uint8_t*data;
	int64_t w;
	size_t len;
	return ipcbus_view_int(ipcbus_view_get(v,"w"),&w)&&ipcbus_view_int(ipcbus_view_get(v,"n"),n)&&
		(data=ipcbus_view_blob(ipcbus_view_get(v,"data"),&len))&&matches(data,len,event_seed((uint64_t)w,(uint64_t)*n));
}

static void prop_name(char*buf,size_t size,uint32_t owner){
	snprintf(buf,size,"P%u",owner);
}

// writes by others: checked, and on review an odd count refused
static int32_t on_owned(int bus,int prop,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	int64_t n;
	(void)bus;(void)prop;(void)ud;
	if(msg->type!=IPCBUS_MSG_CHANGED&&msg->type!=IPCBUS_MSG_SET)return 0;
	if(!prop_value_ok(msg->value,&n))fail("a write to my property differs",0,msg->type);
	if(!call){
		count(prop_changes,1);
		return 0;
	}
	count(prop_reviews,1);
	return n%2?-EDOM:0;
}

// the same value as prop_value writes, as a tree
static ipcbus_value*prop_tree(uint8_t*buf,uint64_t n){
	size_t len=below(&rng,PROP_DATA_MAX+1);
	ipcbus_value*v=ipcbus_value_map();
	fill(buf,len,event_seed((uint64_t)getpid(),n));
	ipcbus_value_set(v,"w",ipcbus_value_int(getpid()));
	ipcbus_value_set(v,"n",ipcbus_value_int((int64_t)n));
	ipcbus_value_set(v,"data",ipcbus_value_blob(buf,len));
	return v;
}

/*
 * A pair of read only properties of the owner's, Pa and Pb, only ever
 * written together and to the same count: nobody reading them together
 * may see them apart.
 */
static void pair_name(char*buf,size_t size,char which,uint32_t owner){
	snprintf(buf,size,"P%c%u",which,owner);
}

static void pair_write(int*pair,uint8_t*buf,uint64_t n){
	ipcbus_value*v[2]={prop_tree(buf,n),prop_tree(buf,n)};
	if(ipcbus_property_set_many(pair,(const ipcbus_value*const*)v,2)<0)fail("ipcbus_property_set_many",errno,0);
	ipcbus_value_free(v[0]);
	ipcbus_value_free(v[1]);
	count(prop_batches,1);
}

static void pair_make(int bus,int*pair,uint8_t*buf,uint64_t n){
	for(unsigned i=0;i<2;i++){
		ipcbus_value*v=prop_tree(buf,n);
		char name[16];
		pair_name(name,sizeof(name),i?'b':'a',my_index);
		if((pair[i]=ipcbus_create_property(bus,PROP_PATH,name,IPCBUS_PROP_READONLY,v,NULL,NULL))<0)
			fail("ipcbus_create_property pair",errno,i);
		ipcbus_value_free(v);
	}
}

// open, read only or reviewed, and now and then outliving its owner
static uint32_t prop_mode(void){
	static const uint32_t modes[]={0,IPCBUS_PROP_READONLY,IPCBUS_PROP_REVIEW};
	return modes[below(&rng,3)]|(below(&rng,2)?IPCBUS_PROP_PERSISTENT:0);
}

/*
 * The owner's property, made, or taken over from the kernel when the one
 * killed before this left it persistent: never EEXIST, as that one was
 * reaped before this started.
 */
static int prop_make(int bus,const char*name,ipcbus_writer*w,uint8_t*buf,uint64_t*n){
	int prop;
	prop_value(w,buf,(*n)++);
	if((prop=ipcbus_create_property_writer(bus,PROP_PATH,name,prop_mode(),w,on_owned,NULL))<0)
		fail("ipcbus_create_property",errno,0);
	count(prop_remade,1);
	return prop;
}

static void run_propowner(void){
	uint8_t*buf=malloc(PROP_DATA_MAX);
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX),prop=-1,pair[2]={-1,-1};
	ipcbus_writer w;
	uint64_t n=0;
	char name[16];
	if(!buf)fail("malloc",ENOMEM,0);
	if(bus<0)fail("ipcbus_create",errno,0);
	prop_name(name,sizeof(name),my_index);
	ipcbus_writer_init(&w,NULL,0);
	// whatever the last one left behind is this one's at once, even past the deadline
	prop=prop_make(bus,name,&w,buf,&n);
	while(!over()){
		uint32_t r;
		if(prop<0)prop=prop_make(bus,name,&w,buf,&n);
		if(ipcbus_poll(bus,(int)below(&rng,6))<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		r=below(&rng,16);
		if(r<6){
			prop_value(&w,buf,n++);
			if(ipcbus_property_set_writer(prop,&w)<0)fail("ipcbus_property_set",errno,0);
			count(prop_owner_writes,1);
		}else if(r==6){
			if(ipcbus_property_set_flags(prop,prop_mode())<0)fail("ipcbus_property_set_flags",errno,0);
		}else if(r==7){
			ipcbus_close(prop);
			prop=-1;
		}else if(r<12){
			if(pair[0]<0)pair_make(bus,pair,buf,n++);
			else pair_write(pair,buf,n++);
		}else if(r==12&&pair[0]>=0){
			ipcbus_close(pair[0]);
			ipcbus_close(pair[1]);
			pair[0]=pair[1]=-1;
		}else if(r==13){
			// who else may read and write it, which the clients that are not root feel
			static const mode_t modes[]={0777,0744,0700,0640};
			if(ipcbus_chmod(prop,modes[below(&rng,ARRAY_SIZE(modes))])<0)fail("ipcbus_chmod",errno,0);
		}
	}
	// nothing left behind at the end: one closed persistent is taken back first
	if(prop<0)prop=prop_make(bus,name,&w,buf,&n);
	if(ipcbus_property_set_flags(prop,0)<0)fail("ipcbus_property_set_flags",errno,0);
	ipcbus_writer_fini(&w);
	ipcbus_destroy(bus);
	free(buf);
}

// one watch, and what reading the property it keeps may no longer go below
typedef struct prop_watch{
	int fd;
	uint64_t version;
	uint64_t read_floor;
}prop_watch;

static prop_watch watches[PROP_OWNERS];

static void on_prop_watch(int bus,int sub,const ipcbus_message*msg,void*ud){
	prop_watch*pw=ud;
	int64_t n;
	(void)bus;
	if(sub!=pw->fd)fail("a change for another watch",0,sub);
	if(msg->type!=IPCBUS_MSG_CHANGED)return;
	if(!prop_value_ok(msg->value,&n))fail("a watched value differs",0,(long)msg->seq);
	if(msg->seq<=pw->version)fail("a watch went back a version",0,(long)msg->seq);
	pw->version=msg->seq;
	count(prop_changes,1);
}

// every property at once: each well formed, and each owner's pair never apart
static void read_all(int bus){
	ipcbus_result res={0};
	if(ipcbus_read_properties(bus,PROP_PATH,&res)<0){
		expect_error("ipcbus_read_properties",errno);
		return;
	}
	if(res.status<0||(size_t)res.status!=ipcbus_view_count(res.value))fail("Properties counts wrong",0,res.status);
	for(size_t i=0;i<ipcbus_view_count(res.value);i++){
		int64_t n;
		if(!prop_value_ok(ipcbus_view_at(res.value,i),&n))fail("a property read with the rest differs",0,(long)i);
	}
	for(uint32_t owner=0;owner<PROP_OWNERS;owner++){
		char a[16],b[16];
		ipcbus_view va,vb;
		int64_t na=0,nb=0;
		pair_name(a,sizeof(a),'a',owner);
		pair_name(b,sizeof(b),'b',owner);
		va=ipcbus_view_get(res.value,a);
		vb=ipcbus_view_get(res.value,b);
		if(!va.at||!vb.at)continue;
		if(!prop_value_ok(va,&na)||!prop_value_ok(vb,&nb)||na!=nb)fail("a pair written together read apart",0,(long)(na-nb));
		count(prop_pairs_read,1);
	}
	ipcbus_result_release(bus,&res);
}

// what half the property clients run as, so the owners' permissions apply to them
#define PROP_CLIENT_UID 2000

static void run_propclient(void){
	unsigned fds=open_fds();
	uint8_t*buf=malloc(PROP_DATA_MAX);
	ipcbus_writer w;
	uint64_t n=0;
	char name[16];
	int bus;
	if((my_index&1)&&setresuid(PROP_CLIENT_UID,PROP_CLIENT_UID,PROP_CLIENT_UID))fail("setresuid",errno,0);
	bus=new_bus();
	if(!buf)fail("malloc",ENOMEM,0);
	ipcbus_writer_init(&w,NULL,0);
	for(unsigned i=0;i<PROP_OWNERS;i++)watches[i].fd=-1;
	while(!over()){
		uint32_t owner=below(&rng,PROP_OWNERS),r=below(&rng,10);
		prop_watch*pw=&watches[owner];
		prop_name(name,sizeof(name),owner);
		if(r<4){
			ipcbus_result res={0};
			int64_t k;
			if(ipcbus_read_property(bus,PROP_PATH,name,&res)<0){
				expect_error("ipcbus_read_property",errno);
				continue;
			}
			if(!prop_value_ok(res.value,&k))fail("a property read differs",0,(long)res.version);
			// the watch keeps the name, and with it the versions
			if(pw->fd>=0){
				if(res.version<pw->read_floor)fail("a read went back a version",0,(long)res.version);
				pw->read_floor=res.version;
			}
			ipcbus_result_release(bus,&res);
			count(prop_reads,1);
		}else if(r<7){
			prop_value(&w,buf,n++);
			// some short enough to give up on a review on its way
			ipcbus_set_timeout(bus,below(&rng,8)?CALL_TIMEOUT:1+(int)below(&rng,3));
			if(ipcbus_write_property_writer(bus,PROP_PATH,name,&w)<0)expect_error("ipcbus_write_property",errno);
			else count(prop_writes,1);
		}else if(r==7){
			if(pw->fd>=0){
				ipcbus_close(pw->fd);
				pw->fd=-1;
			}else{
				*pw=(prop_watch){0};
				if((pw->fd=ipcbus_watch_property(bus,PROP_PATH,name,on_prop_watch,pw))<0)expect_error("ipcbus_watch_property",errno);
			}
		}else if(r==8)read_all(bus);
		else if(ipcbus_poll(bus,(int)below(&rng,6))<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
	}
	ipcbus_writer_fini(&w);
	ipcbus_destroy(bus);
	free(buf);
	if(open_fds()!=fds)fail("descriptors left open",0,(long)open_fds()-(long)fds);
}

/* -------------------------------------------------------------- watchers */

enum{W_NAMES,W_EVENTS,W_CHANGES,W_MONITOR,WATCHES};
static const char*const watch_prefix[WATCHES]={"/stress","/stress/ch",PROP_PATH,"/stress"};

static bool path_under(const char*path,const char*prefix){
	size_t len=strlen(prefix);
	return !strncmp(path,prefix,len)&&(!path[len]||path[len]=='/');
}

static void on_watched(int bus,int sub,const ipcbus_message*msg,void*ud){
	unsigned what=(unsigned)(uintptr_t)ud;
	int64_t n;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST)return;
	if(!msg->path||!msg->name||!*msg->name||!path_under(msg->path,watch_prefix[what]))
		fail("a message not about a name under its prefix",0,msg->type);
	switch(what){
		case W_NAMES:
			if((msg->type!=IPCBUS_MSG_UP&&msg->type!=IPCBUS_MSG_HANGUP)||msg->kind<IPCBUS_OBJ_CHANNEL||msg->kind>IPCBUS_OBJ_PROPERTY)
				fail("a name watched comes or goes wrong",0,msg->type);
			count(watched_names,1);
		break;
		case W_EVENTS:
			if(msg->type!=IPCBUS_MSG_EVENT||msg->kind!=IPCBUS_OBJ_CHANNEL)fail("an event by prefix",0,msg->type);
			count(watched_events,1);
		break;
		case W_CHANGES:
			if(msg->type!=IPCBUS_MSG_CHANGED||msg->kind!=IPCBUS_OBJ_PROPERTY||!prop_value_ok(msg->value,&n))
				fail("a change by prefix",0,msg->type);
			count(watched_changes,1);
		break;
		default:
			if(!(msg->flags&IPCBUS_MSGF_MONITOR))fail("a monitor's copy unflagged",0,msg->type);
			count(monitored,1);
		break;
	}
}

static void run_watcher(void){
	unsigned fds=open_fds();
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX),subs[WATCHES];
	if(bus<0)fail("ipcbus_create",errno,0);
	for(unsigned i=0;i<WATCHES;i++)subs[i]=-1;
	while(!over()){
		unsigned i=below(&rng,WATCHES);
		if(ipcbus_poll(bus,(int)below(&rng,10))<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		if(below(&rng,8))continue;
		if(subs[i]>=0){
			ipcbus_close(subs[i]);
			subs[i]=-1;
			continue;
		}
		switch(i){
			case W_NAMES:subs[i]=ipcbus_watch_names(bus,watch_prefix[i],on_watched,(void*)(uintptr_t)i);break;
			case W_EVENTS:subs[i]=ipcbus_subscribe_prefix(bus,watch_prefix[i],on_watched,(void*)(uintptr_t)i);break;
			case W_CHANGES:subs[i]=ipcbus_watch_properties(bus,watch_prefix[i],on_watched,(void*)(uintptr_t)i);break;
			default:subs[i]=ipcbus_monitor(bus,watch_prefix[i],on_watched,(void*)(uintptr_t)i);break;
		}
		if(subs[i]<0)fail("subscribe by prefix",errno,i);
	}
	ipcbus_destroy(bus);
	if(open_fds()!=fds)fail("descriptors left open",0,(long)open_fds()-(long)fds);
}

/* --------------------------------------------------------------- sharers */

#define SHARED_PATH "/stress/shared"

static unsigned share_acquired,share_lost;

// echoes, and keeps count of the name coming and going
static int32_t on_share(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)ud;
	if(!call){
		if(msg->type==IPCBUS_MSG_NAME_ACQUIRED)share_acquired++;
		else if(msg->type==IPCBUS_MSG_NAME_LOST)share_lost++;
		else fail("a method's notice of no kind",0,msg->type);
		count(name_changes,1);
		return 0;
	}
	return srv_echo(bus,call,msg,NULL);
}

static void run_sharer(void){
	static const uint32_t ways[]={
		IPCBUS_REG_ALLOW_REPLACE|IPCBUS_REG_QUEUE,
		IPCBUS_REG_REPLACE|IPCBUS_REG_ALLOW_REPLACE,
		IPCBUS_REG_QUEUE,
		IPCBUS_REG_REPLACE|IPCBUS_REG_QUEUE,
	};
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX),m=-1;
	if(bus<0)fail("ipcbus_create",errno,0);
	while(!over()){
		if(m<0){
			uint32_t way=ways[below(&rng,4)];
			if((m=ipcbus_create_method_ex(bus,SHARED_PATH,"Svc",way,on_share,NULL))<0){
				// a name taken by one that does not give way, and we would not wait
				if(errno!=EEXIST||(way&IPCBUS_REG_QUEUE))fail("ipcbus_create_method_ex",errno,(long)way);
				count(errors[E_EXIST],1);
			}
		}
		if(ipcbus_poll(bus,(int)below(&rng,20))<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		if(m>=0&&!below(&rng,16)){
			int owns=ipcbus_method_owns(m);
			if(owns<0)fail("ipcbus_method_owns",errno,0);
			ipcbus_close(m);
			m=-1;
		}
	}
	ipcbus_destroy(bus);
}

/* ------------------------------------------------------------ activator */

#define ACT_PATH "/stress/act"
// Svc0 to Svc3 can be started, Svc4 cannot
#define ACT_METHODS 4

static int act_methods[ACT_METHODS+1];

static void on_activate(int bus,int sub,const ipcbus_message*msg,void*ud){
	unsigned k;
	(void)ud;
	if(msg->type==IPCBUS_MSG_LOST)return;
	if(msg->type!=IPCBUS_MSG_ACTIVATE||!msg->name||strncmp(msg->name,"Svc",3))fail("an activation of nothing",0,msg->type);
	k=(unsigned)atoi(msg->name+3);
	count(activations,1);
	if(k>=ACT_METHODS){
		if(ipcbus_activation_failed(sub,msg->path,msg->name,EDOM)<0&&errno!=ENOENT)fail("ipcbus_activation_failed",errno,0);
		return;
	}
	// asked again for one already started, by callers that came in between
	if(act_methods[k]>=0)return;
	if((act_methods[k]=ipcbus_create_method(bus,ACT_PATH,msg->name,srv_echo,NULL))<0)fail("start a method",errno,(long)k);
}

static void run_activator(void){
	int bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX);
	if(bus<0)fail("ipcbus_create",errno,0);
	for(unsigned i=0;i<=ACT_METHODS;i++)act_methods[i]=-1;
	// the one killed before this was reaped, its activator with it
	if(ipcbus_activator(bus,ACT_PATH,on_activate,NULL)<0)fail("ipcbus_activator",errno,0);
	while(!over()){
		unsigned k=below(&rng,ACT_METHODS);
		if(ipcbus_poll(bus,(int)below(&rng,20))<0&&errno!=EINTR)fail("ipcbus_poll",errno,0);
		// gone again, for the next call to start
		if(act_methods[k]>=0&&!below(&rng,32)){
			ipcbus_close(act_methods[k]);
			act_methods[k]=-1;
		}
	}
	ipcbus_destroy(bus);
}

/* ----------------------------------------------------------- controller */

typedef struct child{
	role role;
	unsigned index;
	pid_t pid;
	bool killed;
}child;

static child*children;
static unsigned nchildren,failures,kills;

static pid_t spawn(child*c){
	pid_t pid;
	fflush(stdout);
	if((pid=fork())<0){
		printf("ipcbus stress: fork: %s\n",strerror(errno));
		failures++;
		return -1;
	}
	if(pid){
		c->pid=pid;
		c->killed=false;
		return pid;
	}
	my_role=c->role;
	my_index=c->index;
	rng=seed_for(c->role*16+c->index);
	close(ctl_bus);
	switch(c->role){
		case R_SERVER:run_server();break;
		case R_MTSERVER:run_mtserver();break;
		case R_CLIENT:run_client();break;
		case R_MTCLIENT:run_mtclient();break;
		case R_PUBLISHER:run_publisher();break;
		case R_SUBSCRIBER:run_subscriber();break;
		case R_NAMER:run_namer();break;
		case R_PROPOWNER:run_propowner();break;
		case R_PROPCLIENT:run_propclient();break;
		case R_WATCHER:run_watcher();break;
		case R_SHARER:run_sharer();break;
		case R_ACTIVATOR:run_activator();break;
		default:break;
	}
	fflush(stdout);
	_exit(0);
}

// how a child ended: killed by us, or done in time, is fine
static void ended(child*c,int status){
	bool ok=WIFEXITED(status)&&!WEXITSTATUS(status);
	if(c->killed&&WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL)ok=true;
	if(!ok){
		printf("ipcbus stress: %s %u (pid %d) ended with status %#x\n",role_names[c->role],c->index,c->pid,status);
		failures++;
	}
	c->pid=0;
}

static bool reap(child*c,bool wait,unsigned ms){
	uint64_t until=now_ms()+ms;
	for(;;){
		int status;
		pid_t r=waitpid(c->pid,&status,WNOHANG);
		if(r==c->pid){
			ended(c,status);
			return true;
		}
		if(r<0&&errno!=EINTR){
			printf("ipcbus stress: waitpid %d: %s\n",c->pid,strerror(errno));
			failures++;
			c->pid=0;
			return true;
		}
		if(!wait||now_ms()>=until)return false;
		pace(5);
	}
}

static void kill_child(child*c){
	c->killed=true;
	kill(c->pid,SIGKILL);
	if(reap(c,true,5000))return;
	printf("ipcbus stress: HUNG %s %u (pid %d) did not die when killed\n",role_names[c->role],c->index,c->pid);
	failures++;
	c->pid=0;
}

static bool get_stats(int64_t*out){
	uint64_t buf[IPCBUS_REPLY_INLINE/8];
	struct ipcbus_call_args a={
		.path=(uintptr_t)"/kernel/ipcbus",
		.name=(uintptr_t)"Stats",
		.reply=(uintptr_t)buf,
		.reply_cap=sizeof(buf),
		.timeout_ms=CALL_TIMEOUT,
	};
	ipcbus_view root;
	if(ipcbus_sys_call(ctl_bus,&a)<0||a.reply_off!=IPCBUS_OFF_NONE)return false;
	root=ipcbus_view_root(buf,a.reply_len,NULL);
	for(int i=0;i<STATS;i++)if(!ipcbus_view_int(ipcbus_view_get(root,stat_names[i]),&out[i]))return false;
	return true;
}

static void print_stats(const char*what,const int64_t*s){
	printf("ipcbus stress: %s:",what);
	for(int i=0;i<STATS;i++)printf(" %s %lld",stat_names[i],(long long)s[i]);
	printf("\n");
}

static void summary(unsigned seconds){
	counters c=*shared;
	printf("ipcbus stress: %u s, %u processes, %u killed and restarted\n",seconds,nchildren,kills);
	printf("ipcbus stress: calls %llu async %llu cancelled %llu kernel %llu fd %llu shm %llu deferred %llu oneway %llu\n",
		(unsigned long long)c.calls,(unsigned long long)c.async,(unsigned long long)c.cancelled,
		(unsigned long long)c.kernel,(unsigned long long)c.fdpass,(unsigned long long)c.shm,
		(unsigned long long)c.deferred,(unsigned long long)c.oneway);
	printf("ipcbus stress: sends %llu events %llu lost %llu hangups %llu names %llu resubscribed %llu rebuilt %llu\n",
		(unsigned long long)c.sends,(unsigned long long)c.events,(unsigned long long)c.lost,
		(unsigned long long)c.hangups,(unsigned long long)c.names,(unsigned long long)c.resubscribed,
		(unsigned long long)c.rebuilt);
	printf("ipcbus stress: properties read %llu written %llu by owners %llu changes seen %llu reviewed %llu made %llu\n",
		(unsigned long long)c.prop_reads,(unsigned long long)c.prop_writes,(unsigned long long)c.prop_owner_writes,
		(unsigned long long)c.prop_changes,(unsigned long long)c.prop_reviews,(unsigned long long)c.prop_remade);
	printf("ipcbus stress: pairs written together %llu read together %llu\n",
		(unsigned long long)c.prop_batches,(unsigned long long)c.prop_pairs_read);
	printf("ipcbus stress: watched names %llu events %llu changes %llu monitored %llu\n",
		(unsigned long long)c.watched_names,(unsigned long long)c.watched_events,
		(unsigned long long)c.watched_changes,(unsigned long long)c.monitored);
	printf("ipcbus stress: shared name calls %llu passed on %llu times\n",
		(unsigned long long)c.shared_calls,(unsigned long long)c.name_changes);
	printf("ipcbus stress: activations %llu calls to what was started %llu\n",
		(unsigned long long)c.activations,(unsigned long long)c.activated_calls);
	printf("ipcbus stress: expected errors:");
	for(int i=0;i<E_COUNT;i++)printf(" %s %llu",expected_names[i],(unsigned long long)c.errors[i]);
	printf("\n");
}

// SECONDS[,SCALE]: 30 s and a scale of 1 unless given
int main(int argc,char**argv){
	const char*comma=argc>1?strchr(argv[1],','):NULL;
	unsigned seconds=argc>1?(unsigned)atoi(argv[1]):30,scale=comma?(unsigned)atoi(comma+1):1,n=0;
	int64_t before[STATS],after[STATS];
	bool same=false;
	int mfd;
	signal(SIGPIPE,SIG_IGN);
	if(!seconds)seconds=30;
	if(!scale)scale=1;
	for(int r=0;r<ROLES;r++)nchildren+=role_count[r]*(role_scales[r]?scale:1);
	if(!(children=calloc(nchildren,sizeof(*children)))){
		printf("ipcbus stress: no memory for %u processes\n",nchildren);
		return 1;
	}
	// the counters live in a memfd every child maps through fork
	if((mfd=memfd_create("ipcbus-stress",0))<0||ftruncate(mfd,sizeof(counters))<0||
		(shared=mmap(NULL,sizeof(counters),PROT_READ|PROT_WRITE,MAP_SHARED,mfd,0))==MAP_FAILED){
		printf("ipcbus stress: counters: %s\n",strerror(errno));
		return 1;
	}
	close(mfd);
	memset(shared,0,sizeof(*shared));
	rng=seed_for(0);
	if((ctl_bus=ipcbus_sys_create(IPCBUS_CLOEXEC,0))<0||!get_stats(before)){
		printf("ipcbus stress: Stats: %s\n",strerror(errno));
		return 1;
	}
	printf("ipcbus stress: start, %u s, %u processes\n",seconds,nchildren);
	print_stats("before",before);
	deadline=now_ms()+(uint64_t)seconds*1000U;
	for(int r=0;r<ROLES;r++)for(unsigned i=0;i<role_count[r]*(role_scales[r]?scale:1);i++){
		children[n]=(child){.role=(role)r,.index=i};
		spawn(&children[n++]);
	}
	// kill one at random every few ms, and start it again
	while(!over()){
		child*c=&children[below(&rng,nchildren)];
		pace(10+below(&rng,90));
		for(unsigned i=0;i<nchildren;i++)
			if(children[i].pid&&reap(&children[i],false,0)&&!over())spawn(&children[i]);
		if(over()||!c->pid)continue;
		kill_child(c);
		kills++;
		spawn(c);
	}
	// everyone stops by itself once past the deadline, a call or two later
	for(uint64_t until=now_ms()+20000;;){
		bool alive=false;
		for(unsigned i=0;i<nchildren;i++)if(children[i].pid&&!reap(&children[i],false,0))alive=true;
		if(!alive||now_ms()>=until)break;
		pace(20);
	}
	for(unsigned i=0;i<nchildren;i++)if(children[i].pid){
		printf("ipcbus stress: HUNG %s %u (pid %d) still running 20 s after the end\n",
			role_names[children[i].role],children[i].index,children[i].pid);
		failures++;
		kill_child(&children[i]);
	}
	summary(seconds);
	// whatever the processes had must all be gone with them
	for(unsigned tries=0;tries<40&&!same;tries++){
		if(tries)pace(50);
		if(!get_stats(after)){
			printf("ipcbus stress: Stats: %s\n",strerror(errno));
			failures++;
			break;
		}
		same=!memcmp(before,after,sizeof(before));
	}
	print_stats("after",after);
	if(!same){
		printf("ipcbus stress: kernel objects left behind\n");
		failures++;
	}
	if(shared->fails)printf("ipcbus stress: %llu checks failed in the children\n",(unsigned long long)shared->fails);
	if(failures||shared->fails)printf("ipcbus stress: FAIL\n");
	else printf("ipcbus stress: PASS\n");
	close(ctl_bus);
	return failures||shared->fails;
}
