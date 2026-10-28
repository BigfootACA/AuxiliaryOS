/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * ipcbus-bench: how fast IPCBUS is, next to the IPC this system already had
 *
 * Every figure is measured between two processes, or against the kernel's
 * own Ping method, with the same payload sizes over AF_UNIX stream sockets
 * and pipes for comparison:
 *
 *   call    one synchronous call and its answer of the same size, ns each
 *   event   a channel streaming to subscribers, events and MB a second
 *   async   asynchronous calls kept 32 deep, calls a second
 *
 * A stream socket or pipe cannot carry a zero byte message, so the
 * comparison uses one byte where IPCBUS uses none.
 */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<signal.h>
#include<time.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/ipcbus.h>
#include<ipcbus.h>

#define PATH "/bench/ipcbus"
#define BATCH 32
#define ASYNC_DEPTH 32
#define FANOUT 4
#define MAX_SIZE 65536

#if WORD_SIZE==4
#define SYS_getppid_nr 64
#define SYS_fcntl_nr 55
#define SYS_clock_gettime_nr 263
#else
#define SYS_getppid_nr 173
#define SYS_fcntl_nr 25
#define SYS_clock_gettime_nr 113
#endif

typedef struct bus{
	int fd;
	const uint8_t*pool;
	uint32_t size;
	uint32_t release[BATCH*2];
	unsigned nrelease;
}bus;

static uint8_t req[MAX_SIZE],rep[MAX_SIZE];
// req as an IPCBUS value, a BLOB of however many of its bytes are sent
static uint64_t reqv[(MAX_SIZE+64)/8];

static size_t encode(size_t size){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,reqv,sizeof(reqv));
	ipcbus_write_blob(&w,req,size);
	if(ipcbus_writer_finish(&w,&data,&len)){
		printf("ipcbus-bench: cannot encode %zu bytes\n",size);
		exit(1);
	}
	return len;
}

static uint64_t now_ns(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000000U+(uint64_t)ts.tv_nsec;
}

static void die(const char*what){
	printf("ipcbus-bench: %s: %s\n",what,strerror(errno));
	exit(1);
}

static void bus_open(bus*b,uint32_t pool){
	struct ipcbus_info info;
	void*map;
	memset(b,0,sizeof(*b));
	if((b->fd=ipcbus_sys_create(IPCBUS_CLOEXEC,pool))<0)die("ipcbus_create");
	if(ipcbus_sys_ctl(b->fd,IPCBUS_CTL_INFO,&info)<0)die("ipcbus_ctl");
	if((map=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,b->fd,0))==MAP_FAILED)die("mmap pool");
	b->pool=map;
	b->size=info.pool_size;
}

// one receive, giving back what the last one handed out
static int bus_recv(bus*b,struct ipcbus_recv_ent*ents,int timeout_ms){
	struct ipcbus_recv_args a={
		.release=(uintptr_t)b->release,
		.nrelease=b->nrelease,
		.ents=(uintptr_t)ents,
		.ents_cap=BATCH,
		.timeout_ms=timeout_ms,
	};
	int n=ipcbus_sys_recv(b->fd,&a);
	if(n>=0||errno==EINTR)b->nrelease=0;
	return n;
}

static void bus_hold(bus*b,const struct ipcbus_recv_ent*ent){
	if(ent->off!=IPCBUS_OFF_NONE)b->release[b->nrelease++]=ent->handle;
}

static const struct ipcbus_msg_hdr*bus_msg(const bus*b,uint32_t off){
	return (const struct ipcbus_msg_hdr*)(b->pool+off);
}

static int reg(int fd,int(*fn)(int,const struct ipcbus_reg_args*),const char*name){
	struct ipcbus_reg_args a={.path=(uintptr_t)PATH,.name=(uintptr_t)name,.flags=IPCBUS_CLOEXEC};
	return fn(fd,&a);
}

static bool read_full(int fd,void*buf,size_t len){
	for(size_t done=0;done<len;){
		ssize_t r=read(fd,(uint8_t*)buf+done,len-done);
		if(r<=0){
			if(r<0&&errno==EINTR)continue;
			return false;
		}
		done+=(size_t)r;
	}
	return true;
}

static bool write_full(int fd,const void*buf,size_t len){
	for(size_t done=0;done<len;){
		ssize_t r=write(fd,(const uint8_t*)buf+done,len-done);
		if(r<=0){
			if(r<0&&errno==EINTR)continue;
			return false;
		}
		done+=(size_t)r;
	}
	return true;
}

static void wait_ready(int fd){
	char c;
	if(!read_full(fd,&c,1))die("child did not start");
}

static void reap(pid_t pid){
	int status;
	kill(pid,SIGKILL);
	while(waitpid(pid,&status,0)<0&&errno==EINTR);
}

static void report(const char*what,size_t size,uint64_t ops,uint64_t ns,uint64_t bytes){
	double each=(double)ns/(double)ops,secs=(double)ns/1e9;
	printf("bench: %-28s %6zu B %10.0f ns/op %12.0f op/s",what,size,each,(double)ops/secs);
	if(bytes)printf(" %9.1f MB/s",(double)bytes/secs/1e6);
	printf("\n");
}

/* ------------------------------------------------------------- echo servers */

/*
 * Answers every call with what it was sent. The last answer of a batch
 * goes with the next receive, which also gives back the batch's space:
 * one system call per call served.
 */
static void echo_server(int ready){
	struct ipcbus_recv_ent ents[BATCH];
	struct ipcbus_recv_args a={.ents=0,.ents_cap=BATCH,.timeout_ms=-1};
	bus b;
	bus_open(&b,IPCBUS_POOL_MAX);
	if(reg(b.fd,ipcbus_sys_method,"Echo")<0)die("method Echo");
	(void)!write(ready,"r",1);
	a.ents=(uintptr_t)ents;
	for(;;){
		int n=ipcbus_sys_recv(b.fd,&a);
		if(n<0){
			if(errno==EINTR)continue;
			_exit(1);
		}
		a.flags=0;
		a.nrelease_inline=0;
		for(int i=0;i<n;i++){
			if(ents[i].type==IPCBUS_MSG_CALL){
				const struct ipcbus_msg_hdr*h=bus_msg(&b,ents[i].off);
				struct ipcbus_reply_args r={
					.call_id=h->call_id,
					.data=(uintptr_t)((const uint8_t*)h+h->payload_off),
					.len=h->payload_len,
				};
				// one held back is answered by the next receive
				if(a.flags&IPCBUS_RECV_REPLY)ipcbus_sys_reply(b.fd,&a.reply);
				a.reply=r;
				a.flags|=IPCBUS_RECV_REPLY;
			}
			if(ents[i].off==IPCBUS_OFF_NONE)continue;
			if(a.nrelease_inline<IPCBUS_RELEASE_INLINE)a.release_inline[a.nrelease_inline++]=ents[i].handle;
			else{
				struct ipcbus_recv_args rel={.release=(uintptr_t)&ents[i].handle,.nrelease=1};
				// a held-back answer still needs its request in the pool
				if(a.flags&IPCBUS_RECV_REPLY){
					ipcbus_sys_reply(b.fd,&a.reply);
					a.flags&=~IPCBUS_RECV_REPLY;
				}
				ipcbus_sys_recv(b.fd,&rel);
			}
		}
	}
}

static void stream_echo_server(int in,int out,size_t size){
	static uint8_t buf[MAX_SIZE];
	for(;;){
		if(!read_full(in,buf,size))_exit(0);
		if(!write_full(out,buf,size))_exit(0);
	}
}

/* ---------------------------------------------------------------- calls */

/*
 * Calls with a BLOB of size bytes, answered by the same. An answer past
 * IPCBUS_REPLY_INLINE comes in the pool, and each call gives the last one
 * back.
 */
static uint64_t time_calls_timeout(int fd,const char*path,const char*name,size_t size,unsigned iters,int timeout_ms){
	struct ipcbus_call_args a={
		.path=(uintptr_t)path,
		.name=(uintptr_t)name,
		.data=(uintptr_t)reqv,
		.len=(uint32_t)encode(size),
		.reply=(uintptr_t)rep,
		.reply_cap=IPCBUS_REPLY_INLINE,
		.timeout_ms=timeout_ms,
		.reply_off=IPCBUS_OFF_NONE,
	};
	uint64_t start=0;
	for(unsigned i=0;i<iters+iters/10;i++){
		if(i==iters/10)start=now_ns();
		a.release=a.reply_off!=IPCBUS_OFF_NONE?a.reply_handle:0;
		a.reply_off=IPCBUS_OFF_NONE;
		if(ipcbus_sys_call(fd,&a)<0){
			struct ipcbus_info info;
			int err=errno;
			if(!ipcbus_sys_ctl(fd,IPCBUS_CTL_INFO,&info))
				printf("ipcbus-bench: call %u of %zu bytes failed, pool %u/%u bytes %u/%u slots, released %#x\n",
					i,size,info.pool_used,info.pool_size,info.slots_used,info.slots,a.release);
			errno=err;
			die(name);
		}
	}
	return now_ns()-start;
}

static uint64_t time_calls(int fd,const char*path,const char*name,size_t size,unsigned iters){
	return time_calls_timeout(fd,path,name,size,iters,0);
}

static unsigned iterations(size_t size){
	return size>=MAX_SIZE?2000:size>=4096?10000:20000;
}

static void bench_null_syscall(void){
	unsigned iters=200000;
	uint64_t start=now_ns();
	for(unsigned i=0;i<iters;i++)syscall(SYS_getppid_nr);
	report("null syscall (getppid)",0,iters,now_ns()-start,0);
}

// what the pieces of a call cost on their own, with no other process involved
static void bench_primitives(void){
	struct ipcbus_recv_ent ents[BATCH];
	struct ipcbus_info info;
	unsigned iters=100000;
	uint64_t start;
	int ch;
	bus b;
	bus_open(&b,IPCBUS_POOL_MAX);
	start=now_ns();
	for(unsigned i=0;i<iters;i++)syscall(SYS_fcntl_nr,(uintn_t)b.fd,(uintn_t)3);
	report("fcntl F_GETFL (fd lookup)",0,iters,now_ns()-start,0);
	start=now_ns();
	for(unsigned i=0;i<iters;i++){
		struct timespec ts;
		syscall(SYS_clock_gettime_nr,(uintn_t)CLOCK_MONOTONIC,(uintn_t)&ts);
	}
	report("clock_gettime (copy out)",0,iters,now_ns()-start,0);
	start=now_ns();
	for(unsigned i=0;i<iters;i++)ipcbus_sys_ctl(b.fd,IPCBUS_CTL_INFO,&info);
	report("ipcbus ctl (fd + copy out)",0,iters,now_ns()-start,0);
	start=now_ns();
	for(unsigned i=0;i<iters;i++)bus_recv(&b,ents,0);
	report("ipcbus recv, nothing queued",0,iters,now_ns()-start,0);
	ch=reg(b.fd,ipcbus_sys_channel,"Alone");
	struct ipcbus_send_args send={.data=(uintptr_t)reqv,.len=(uint32_t)encode(64)};
	start=now_ns();
	for(unsigned i=0;i<iters;i++)ipcbus_sys_send(ch,&send);
	report("ipcbus send, no subscriber",64,iters,now_ns()-start,0);
	reg(b.fd,ipcbus_sys_subscribe,"Alone");
	bus_recv(&b,ents,0);
	start=now_ns();
	for(unsigned i=0;i<iters;i++){
		ipcbus_sys_send(ch,&send);
		bus_recv(&b,ents,0);
		bus_hold(&b,&ents[0]);
	}
	report("ipcbus send+recv, own bus",64,iters,now_ns()-start,0);
	start=now_ns();
	for(unsigned i=0;i<iters;i++){
		struct ipcbus_call_args a={.path=(uintptr_t)PATH,.name=(uintptr_t)"Nobody"};
		ipcbus_sys_call(b.fd,&a);
	}
	report("ipcbus call, no such method",0,iters,now_ns()-start,0);
	close(b.fd);
}

static void bench_kernel_ping(void){
	static const size_t sizes[]={0,64,256};
	bus b;
	bus_open(&b,0);
	for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++){
		unsigned iters=100000;
		report("ipcbus call kernel Ping",sizes[i],iters,time_calls(b.fd,"/kernel/ipcbus","Ping",sizes[i],iters),0);
	}
	close(b.fd);
}

static const size_t call_sizes[]={0,64,512,4096,MAX_SIZE};

static void bench_ipcbus_calls(void){
	int ready[2];
	pid_t pid;
	bus b;
	if(pipe(ready))die("pipe");
	if(!(pid=fork()))echo_server(ready[1]);
	wait_ready(ready[0]);
	bus_open(&b,IPCBUS_POOL_MAX);
	for(size_t i=0;i<sizeof(call_sizes)/sizeof(call_sizes[0]);i++){
		size_t size=call_sizes[i];
		unsigned iters=iterations(size);
		report("ipcbus call (process)",size,iters,time_calls(b.fd,PATH,"Echo",size,iters),2*(uint64_t)size*iters);
	}
	// a call that can time out sleeps on a timer as well
	report("ipcbus call, 25 s timeout",64,20000,time_calls_timeout(b.fd,PATH,"Echo",64,20000,25000),0);
	// the same through the callback library, for what it adds
	{
		int lib=ipcbus_create();
		unsigned iters=20000;
		uint64_t start=0;
		ipcbus_writer w;
		ipcbus_writer_init(&w,reqv,sizeof(reqv));
		ipcbus_write_blob(&w,req,64);
		for(unsigned i=0;i<iters+iters/10;i++){
			ipcbus_result res={0};
			if(i==iters/10)start=now_ns();
			if(ipcbus_call_method_writer(lib,PATH,"Echo",&w,&res)<0)die("lib call");
			ipcbus_result_release(lib,&res);
		}
		report("ipcbus call via <ipcbus.h>",64,iters,now_ns()-start,0);
		ipcbus_destroy(lib);
	}
	close(b.fd);
	reap(pid);
}

static void bench_stream_calls(const char*what,bool sockets){
	for(size_t i=0;i<sizeof(call_sizes)/sizeof(call_sizes[0]);i++){
		size_t size=call_sizes[i]?call_sizes[i]:1;
		unsigned iters=iterations(call_sizes[i]);
		int to[2],from[2],in,out;
		uint64_t start=0;
		pid_t pid;
		// a socket pair carries both directions, pipes need one each way
		if(sockets){
			if(socketpair(AF_UNIX,SOCK_STREAM,0,to))die("socketpair");
			if(!(pid=fork())){
				close(to[0]);
				stream_echo_server(to[1],to[1],size);
			}
			close(to[1]);
			in=out=to[0];
		}else{
			if(pipe(to)||pipe(from))die("pipe");
			if(!(pid=fork())){
				close(to[1]);
				close(from[0]);
				stream_echo_server(to[0],from[1],size);
			}
			close(to[0]);
			close(from[1]);
			out=to[1];
			in=from[0];
		}
		for(unsigned k=0;k<iters+iters/10;k++){
			if(k==iters/10)start=now_ns();
			if(!write_full(out,req,size)||!read_full(in,rep,size))die(what);
		}
		report(what,call_sizes[i],iters,now_ns()-start,2*(uint64_t)size*iters);
		close(out);
		if(in!=out)close(in);
		reap(pid);
	}
}

/* -------------------------------------------------------- event streams */

// a BLOB of size bytes, with its value and message headers, in the pool
static uint32_t msg_bytes(size_t size){
	return (uint32_t)((sizeof(struct ipcbus_msg_hdr)+8+size+IPCBUS_ALIGN-1)&~(size_t)(IPCBUS_ALIGN-1));
}

/*
 * Two windows in flight must fit the queue limit and the pool, next to the
 * batch the receiver still holds until its next receive gives it back.
 */
static unsigned window_for(size_t size){
	unsigned fit=(unsigned)(IPCBUS_POOL_MAX/msg_bytes(size)),w=fit>BATCH+4?(fit-BATCH)/2-1:1;
	return w>120?120:w;
}

static void event_receiver(int ready,int ack,unsigned total,size_t size){
	struct ipcbus_recv_ent ents[BATCH];
	unsigned got=0,window=window_for(size);
	bus b;
	bus_open(&b,IPCBUS_POOL_MAX);
	if(reg(b.fd,ipcbus_sys_subscribe,"Events")<0)die("subscribe");
	(void)!write(ready,"r",1);
	while(got<total){
		int n=bus_recv(&b,ents,-1);
		if(n<0){
			if(errno==EINTR)continue;
			_exit(1);
		}
		for(int i=0;i<n;i++){
			if(ents[i].type==IPCBUS_MSG_LOST){
				(void)!write(ack,"L",1);
				_exit(2);
			}
			if(ents[i].type==IPCBUS_MSG_EVENT&&(++got%window==0||got==total))(void)!write(ack,"a",1);
			bus_hold(&b,&ents[i]);
		}
	}
	_exit(0);
}

static void wait_ack(int fd){
	char c;
	if(!read_full(fd,&c,1)||c=='L')die("a receiver lost events");
}

static void bench_events(unsigned receivers,size_t size,unsigned total){
	unsigned window=window_for(size),windows=(total+window-1)/window;
	pid_t pids[FANOUT];
	int ready[2],ack[FANOUT][2],ch;
	uint64_t start;
	char what[48];
	bus b;
	if(pipe(ready))die("pipe");
	// one acknowledgement pipe each, so a fast receiver cannot speak for a slow one
	for(unsigned r=0;r<receivers;r++){
		if(pipe(ack[r]))die("pipe");
		if(!(pids[r]=fork()))event_receiver(ready[1],ack[r][1],total,size);
	}
	for(unsigned r=0;r<receivers;r++)wait_ready(ready[0]);
	bus_open(&b,0);
	if((ch=reg(b.fd,ipcbus_sys_channel,"Events"))<0)die("channel");
	struct ipcbus_send_args send={.data=(uintptr_t)reqv,.len=(uint32_t)encode(size)};
	start=now_ns();
	for(unsigned w=0,sent=0;w<windows;w++){
		// at most two windows ahead of the slowest receiver
		if(w>=2)for(unsigned r=0;r<receivers;r++)wait_ack(ack[r][0]);
		for(unsigned i=0;i<window&&sent<total;i++,sent++)
			if(ipcbus_sys_send(ch,&send)<0)die("send");
	}
	for(unsigned w=windows>2?windows-2:0;w<windows;w++)
		for(unsigned r=0;r<receivers;r++)wait_ack(ack[r][0]);
	snprintf(what,sizeof(what),"ipcbus event to %u",receivers);
	report(what,size,(uint64_t)total*receivers,now_ns()-start,(uint64_t)size*total*receivers);
	close(ch);
	close(b.fd);
	for(unsigned r=0;r<receivers;r++){
		reap(pids[r]);
		close(ack[r][0]);
		close(ack[r][1]);
	}
	close(ready[0]);
	close(ready[1]);
}

static void bench_stream_events(const char*what,bool sockets,size_t size,unsigned total){
	int fds[2],ack[2],in,out;
	uint64_t start;
	pid_t pid;
	size=size?size:1;
	if((sockets?socketpair(AF_UNIX,SOCK_STREAM,0,fds):pipe(fds))||pipe(ack))die("pair");
	// a pipe reads at [0], a socket pair at either end
	in=sockets?fds[1]:fds[0];
	out=sockets?fds[0]:fds[1];
	if(!(pid=fork())){
		static uint8_t buf[MAX_SIZE];
		close(out);
		for(unsigned i=0;i<total;i++)if(!read_full(in,buf,size))_exit(1);
		(void)!write(ack[1],"d",1);
		_exit(0);
	}
	close(in);
	start=now_ns();
	for(unsigned i=0;i<total;i++)if(!write_full(out,req,size))die(what);
	wait_ack(ack[0]);
	report(what,size,total,now_ns()-start,(uint64_t)size*total);
	close(out);
	close(ack[0]);
	close(ack[1]);
	reap(pid);
}

/* ------------------------------------------------------- async pipeline */

static void bench_async(size_t size,unsigned total){
	struct ipcbus_recv_ent ents[BATCH];
	int ready[2],fds[ASYNC_DEPTH];
	unsigned issued=0,done=0;
	uint64_t start;
	pid_t pid;
	bus b;
	if(pipe(ready))die("pipe");
	if(!(pid=fork()))echo_server(ready[1]);
	wait_ready(ready[0]);
	bus_open(&b,IPCBUS_POOL_MAX);
	struct ipcbus_call_args a={
		.path=(uintptr_t)PATH,
		.name=(uintptr_t)"Echo",
		.data=(uintptr_t)reqv,
		.len=(uint32_t)encode(size),
		.flags=IPCBUS_CLOEXEC,
	};
	start=now_ns();
	for(unsigned slot=0;slot<ASYNC_DEPTH&&issued<total;slot++,issued++){
		a.cookie=slot;
		if((fds[slot]=ipcbus_sys_call_async(b.fd,&a))<0)die("call_async");
	}
	while(done<total){
		int n=bus_recv(&b,ents,-1);
		if(n<0){
			if(errno==EINTR)continue;
			die("recv");
		}
		for(int i=0;i<n;i++){
			unsigned slot=(unsigned)ents[i].cookie;
			bus_hold(&b,&ents[i]);
			if(ents[i].type!=IPCBUS_MSG_REPLY)continue;
			close(fds[slot]);
			done++;
			if(issued<total){
				a.cookie=slot;
				if((fds[slot]=ipcbus_sys_call_async(b.fd,&a))<0)die("call_async");
				issued++;
			}
		}
	}
	report("ipcbus async calls, 32 deep",size,total,now_ns()-start,2*(uint64_t)size*total);
	close(b.fd);
	reap(pid);
}

int main(int argc,char**argv){
	static const size_t event_sizes[]={64,4096,MAX_SIZE};
	bool calls=argc==2&&!strcmp(argv[1],"--calls");
	if(argc!=1&&!calls){
		printf("Usage: ipcbus-bench [--calls]\n");
		return 1;
	}
	signal(SIGPIPE,SIG_IGN);
	for(size_t i=0;i<sizeof(req);i++)req[i]=(uint8_t)i;
	printf("ipcbus bench: start\n");
	if(calls){
		bench_kernel_ping();
		bench_ipcbus_calls();
		printf("ipcbus bench: done\n");
		return 0;
	}
	bench_null_syscall();
	bench_primitives();
	bench_kernel_ping();
	bench_ipcbus_calls();
	bench_stream_calls("unix socket ping-pong",true);
	bench_stream_calls("pipe ping-pong",false);
	for(size_t i=0;i<sizeof(event_sizes)/sizeof(event_sizes[0]);i++){
		size_t size=event_sizes[i];
		unsigned total=size>=MAX_SIZE?4000:size>=4096?40000:200000;
		bench_events(1,size,total);
		bench_events(FANOUT,size,total/2);
		bench_stream_events("unix socket stream",true,size,total);
		bench_stream_events("pipe stream",false,size,total);
	}
	bench_async(64,100000);
	printf("ipcbus bench: done\n");
	return 0;
}
