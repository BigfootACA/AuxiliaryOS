/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS from userspace, through <ipcbus.h> and the raw calls: values and
 * their encoding, a forked child serving methods and properties while this
 * process calls, reads, watches and writes them, events, descriptors and
 * shared memory passed in values, the pool, and finally the child dying in
 * the middle of a call.
 */
#include<tests/wait.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<signal.h>
#include<sched.h>
#include<time.h>
#include<pthread.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/resource.h>
#include <sys/stat.h>
#include<sys/capability.h>
#include<sys/socket.h>
#include<sys/epoll.h>
#include<sys/wait.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<syscall.h>
#include<ipcbus.h>
#include<linux/posix_acl_xattr.h>

#ifndef SYS_ipcbus_ctl
#define SYS_ipcbus_ctl 65561
#endif
#define PATH "/ktest/ipcbus"
#define BIG 4096
#define SHM_SIZE 8192
#define COPYOUT_PAGE 4096U
#define COPYOUT_ROUNDS 16
#define COPYOUT_REQUEST 1024
#ifndef IPCBUS_REG_CAP
#define IPCBUS_REG_CAP(cap) 0U
#endif

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static uint64_t ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static int new_bus(void){
	int bus=ipcbus_create();
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	return bus;
}

// Milliseconds only control diagnostics; callbacks determine completion.
static bool poll_until(int bus,volatile bool*flag,int timeout_ms){
	uint64_t end=timeout_ms<0?UINT64_MAX:ms()+(uint64_t)timeout_ms;
	test_wait_while_state(!*flag,"bus=%d callback=%u",bus,*flag){
		uint64_t now=ms();
		if(now>=end){
			printf("  waiting for IPCBUS callback\n");
			end=UINT64_MAX;
		}
		if(ipcbus_poll(bus,timeout_ms<0?100:10)<0&&errno!=EINTR)return false;
	}
	return true;
}

static uint8_t big_byte(size_t i){
	return (uint8_t)(i*131U+7U);
}

static bool is_string(ipcbus_view v,const char*str){
	size_t len;
	const char*s=ipcbus_view_string(v,&len);
	return s&&len==strlen(str)&&!memcmp(s,str,len);
}

static ipcbus_value*map_of(const char*key,ipcbus_value*value){
	ipcbus_value*map=ipcbus_value_map();
	ipcbus_value_set(map,key,value);
	return map;
}

/* ---------------------------------------------------------------- server */

static ipcbus_call*later;

// answers with what it was sent, and its encoded size as the status
static int32_t srv_echo(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_writer w;
	(void)bus;(void)ud;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_view(&w,msg->value);
	ipcbus_reply_writer(call,(int32_t)ipcbus_view_size(msg->value),&w);
	ipcbus_writer_fini(&w);
	return 0;
}

static unsigned queued_reply_calls;

static int32_t srv_cap_echo(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	queued_reply_calls++;
	return srv_echo(bus,call,msg,ud);
}

static int32_t srv_creds(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)ud;
	return msg->tgid==getppid()&&msg->pid>0;
}

static int32_t srv_authorized(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	if(ipcbus_call_authorized(call)<0)return -errno;
	return 0;
}

static int32_t srv_credential_snapshot(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*ud){
	ipcbus_writer w;
	(void)ud;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"fowner");
	ipcbus_write_bool(&w,ipcbus_peer_capable(msg,CAP_FOWNER));
	ipcbus_write_key(&w,"unknown-unit");
	ipcbus_write_bool(&w,ipcbus_peer_in_unit(bus,msg,"unit-that-does-not-exist"));
	ipcbus_write_key(&w,"handle");
	ipcbus_write_int(&w,msg->handle);
	ipcbus_write_map_end(&w);
	return ipcbus_reply_writer(call,0,&w);
}

static int32_t srv_big(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	static uint8_t big[BIG];
	ipcbus_value*v;
	(void)bus;(void)msg;(void)ud;
	for(size_t i=0;i<BIG;i++)big[i]=big_byte(i);
	v=ipcbus_value_blob(big,BIG);
	ipcbus_reply(call,1,v);
	ipcbus_value_free(v);
	return 0;
}

static int32_t srv_silent(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	// kept and never answered
	(void)ipcbus_defer(call);
	return 0;
}

static int32_t srv_later(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	later=ipcbus_defer(call);
	return 0;
}

static int32_t srv_kick(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*v;
	(void)bus;(void)call;(void)msg;(void)ud;
	if(!later)return 0;
	v=ipcbus_value_string("later");
	ipcbus_reply(later,77,v);
	ipcbus_value_free(v);
	later=NULL;
	return 1;
}

// reads a byte from {"pipe": FD}, answers {"byte": it, "back": a new FD}
static int32_t srv_fd(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*answer;
	int p[2],fd;
	char c=0;
	(void)bus;(void)ud;
	if((fd=ipcbus_view_fd(ipcbus_view_get(msg->value,"pipe")))<0)return -1;
	if(read(fd,&c,1)!=1)c='?';
	if(pipe(p))return -2;
	(void)!write(p[1],"z",1);
	answer=map_of("byte",ipcbus_value_int(c));
	ipcbus_value_set(answer,"back",ipcbus_value_fd(p[0]));
	ipcbus_reply(call,0,answer);
	ipcbus_value_free(answer);
	close(p[0]);
	close(p[1]);
	return 0;
}

/*
 * {"shm": SHM}: checks what it shows, tries to map it writable, and
 * writes into it when it may. The status says what happened, bit by bit.
 */
static int32_t srv_shm(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_shm_ref ref;
	int32_t status=0;
	uint8_t*at;
	(void)bus;(void)call;(void)ud;
	if(!ipcbus_view_shm(ipcbus_view_get(msg->value,"shm"),&ref))return -1;
	if(!ipcbus_shm_map(&ref,false,(void**)&at)){
		bool same=true;
		for(size_t i=0;i<ref.size;i++)same=same&&at[i]==(uint8_t)(i+3);
		if(same)status|=1;
		ipcbus_shm_unmap(&ref,at);
	}
	// the kernel refuses a writable mapping of a read only window, whatever the value says
	if(mmap(NULL,(size_t)(ref.offset+ref.size),PROT_READ|PROT_WRITE,MAP_SHARED,ref.fd,0)==MAP_FAILED&&errno==EACCES)status|=2;
	if(ref.writable&&!ipcbus_shm_map(&ref,true,(void**)&at)){
		at[0]='W';
		status|=4;
		ipcbus_shm_unmap(&ref,at);
	}
	return status;
}

static int32_t counted;
static bool count_answered;

// one way, and whatever it answers goes nowhere
static int32_t srv_count(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)ud;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)counted++;
	if(!ipcbus_reply(call,1,NULL))count_answered=true;
	return 0;
}

// how many one way calls came, and whether answering them looked like it worked
static int32_t srv_counted(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	return count_answered?counted:-counted;
}

#define TEST_ERROR "org.auxiliaryos.Test.Error.Missing"

static int32_t srv_fail(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	ipcbus_reply_error(call,-ENOENT,TEST_ERROR,"nothing here");
	return 0;
}

// an error answer that is not shaped as one, which the kernel refuses
static int32_t srv_bad_fail(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	uint64_t value=IPCBUS_TYPE_NULL;
	struct ipcbus_reply_args a={
		.call_id=ipcbus_call_id(call),
		.data=(uintptr_t)&value,
		.len=sizeof(value),
		.status=-1,
		.flags=IPCBUS_REPLY_ERROR,
	};
	(void)msg;(void)ud;
	return ipcbus_sys_reply(bus,&a)<0&&errno==EINVAL?0:-1;
}

static int32_t srv_die(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	_exit(0);
}

/* -------------------------------------------------- the server's properties */

static int prop_locked=-1;
static int32_t open_writes;
static pid_t open_writer;

// what others wrote to "Open", which takes effect without asking
static int32_t on_open(int bus,int prop,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)prop;(void)call;(void)ud;
	if(msg->type==IPCBUS_MSG_CHANGED){
		open_writes++;
		open_writer=msg->pid;
	}
	return 0;
}

// "Reviewed" takes even integers, refuses odd ones, and holds 100 for a negative one
static int32_t on_reviewed(int bus,int prop,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*v;
	int64_t i;
	(void)bus;(void)ud;
	if(!call)return 0;
	if(!ipcbus_view_int(msg->value,&i))return -EINVAL;
	if(i<0){
		v=ipcbus_value_int(100);
		ipcbus_property_set(prop,v);
		ipcbus_value_free(v);
		return 1;
	}
	return i%2?-EINVAL:0;
}

// how many writes to "Open" the server was told of, and the last writer
static int32_t srv_seen(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*v=ipcbus_value_int(open_writer);
	(void)bus;(void)msg;(void)ud;
	ipcbus_reply(call,open_writes,v);
	ipcbus_value_free(v);
	return 0;
}

// the owner writes "Locked", read only to everyone else
static int32_t srv_bump(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*v=ipcbus_value_string("bumped");
	int32_t r;
	(void)bus;(void)call;(void)msg;(void)ud;
	r=ipcbus_property_set(prop_locked,v)?-errno:0;
	ipcbus_value_free(v);
	return r;
}

static int32_t srv_unlock(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	return ipcbus_property_set_flags(prop_locked,0)?-errno:0;
}

static bool serve_properties(int bus){
	ipcbus_value*one=ipcbus_value_int(1),*locked=ipcbus_value_string("locked"),*zero=ipcbus_value_int(0);
	bool good=ipcbus_create_property(bus,PATH,"Open",0,one,on_open,NULL)>=0&&
		(prop_locked=ipcbus_create_property(bus,PATH,"Locked",IPCBUS_PROP_READONLY,locked,NULL,NULL))>=0&&
		ipcbus_create_property(bus,PATH,"Reviewed",IPCBUS_PROP_REVIEW,zero,on_reviewed,NULL)>=0&&
		// these outlive the server
		ipcbus_create_property(bus,PATH,"Keep",IPCBUS_PROP_PERSISTENT,one,on_open,NULL)>=0&&
		ipcbus_create_property(bus,PATH,"KeepReviewed",IPCBUS_PROP_PERSISTENT|IPCBUS_PROP_REVIEW,zero,on_reviewed,NULL)>=0;
	ipcbus_value_free(one);
	ipcbus_value_free(locked);
	ipcbus_value_free(zero);
	return good;
}

static int serve(void){
	static const struct{const char*name;ipcbus_method_cb cb;}methods[]={
		{"Echo",srv_echo},{"Creds",srv_creds},{"Authorized",srv_authorized},
		{"Credentials",srv_credential_snapshot},
		{"Big",srv_big},{"Silent",srv_silent},
		{"Later",srv_later},{"Kick",srv_kick},{"Fd",srv_fd},{"Shm",srv_shm},{"Die",srv_die},
		{"Seen",srv_seen},{"Bump",srv_bump},{"Unlock",srv_unlock},
		{"Fail",srv_fail},{"BadFail",srv_bad_fail},{"Count",srv_count},{"Counted",srv_counted},
	};
	int bus=new_bus();
	if(bus<0)return 1;
	if(ipcbus_set_mode(bus,0777)<0)return 1;
	for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++)
		if(ipcbus_create_method(bus,PATH,methods[i].name,methods[i].cb,NULL)<0)return 2;
	if(!serve_properties(bus))return 5;
	// the parent waits for this to come up
	if(ipcbus_create_channel(bus,PATH,"Ready")<0)return 3;
	for(;;)if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)return 4;
}

/* ---------------------------------------------------------------- client */

static volatile bool ready,done,hangup;
static ipcbus_message last;
static char last_data[64];
static unsigned events,ups,lost;
static uint64_t first_seq,last_seq;

static void on_ready(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_UP)ready=true;
}

// keeps the answer's string, the view is gone once this returns
static void on_done(int bus,int async,const ipcbus_message*msg,void*ud){
	const char*s;
	size_t len;
	(void)bus;(void)async;(void)ud;
	last=*msg;
	last.value=(ipcbus_view){0};
	memset(last_data,0,sizeof(last_data));
	if((s=ipcbus_view_string(msg->value,&len))&&len<sizeof(last_data))memcpy(last_data,s,len);
	done=true;
}

static void on_event(int bus,int sub,const ipcbus_message*msg,void*ud){
	int64_t value;
	(void)bus;(void)sub;(void)ud;
	switch(msg->type){
		case IPCBUS_MSG_UP:ups++;break;
		case IPCBUS_MSG_HANGUP:hangup=true;break;
		case IPCBUS_MSG_LOST:lost+=(unsigned)msg->lost;break;
		case IPCBUS_MSG_EVENT:
			if(!events)first_seq=msg->seq;
			last_seq=msg->seq;
			// sent by this very process, in order
			if(msg->tgid==getpid()&&ipcbus_view_int(msg->value,&value)&&value==events)events++;
		break;
	}
}

static int32_t self_result,self_errno;

static int32_t self_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)call;(void)msg;(void)ud;
	self_result=ipcbus_call_method(bus,PATH,"Self",NULL,NULL);
	self_errno=errno;
	return 5;
}

static void test_values(void){
	uint64_t buf[64];
	ipcbus_writer w;
	ipcbus_value*tree,*copy;
	ipcbus_view root;
	const void*data=NULL;
	size_t len=0;
	int64_t i;
	tree=ipcbus_value_map();
	ipcbus_value_set(tree,"text",ipcbus_value_string("\xe4\xb8\xad\xe6\x96\x87"));
	ipcbus_value_set(tree,"count",ipcbus_value_int(-42));
	ipcbus_value_set(tree,"ok",ipcbus_value_bool(true));
	ipcbus_writer_init(&w,buf,sizeof(buf));
	check(!ipcbus_value_write(tree,&w)&&!ipcbus_writer_finish(&w,&data,&len)&&!ipcbus_value_check(data,len,NULL),
		"a tree writes a well formed value into a fixed buffer");
	root=ipcbus_view_root(data,len,NULL);
	check(is_string(ipcbus_view_get(root,"text"),"\xe4\xb8\xad\xe6\x96\x87")&&
		ipcbus_view_int(ipcbus_view_get(root,"count"),&i)&&i==-42,"a value reads back in place");
	copy=ipcbus_value_from_view(root);
	check(copy&&ipcbus_value_count(copy)==3&&ipcbus_value_as_int(ipcbus_value_get(copy,"count"),&i)&&i==-42,
		"a value reads back into a tree");
	ipcbus_value_free(copy);
	ipcbus_writer_reset(&w);
	for(int k=0;k<4;k++)ipcbus_write_array_begin(&w);
	check(ipcbus_writer_finish(&w,&data,&len)==EINVAL,"a writer with containers open does not finish");
	ipcbus_writer_init(&w,buf,64);
	check(ipcbus_write_blob(&w,buf,128)==ENOBUFS,"a fixed buffer that is full says so");
	ipcbus_value_free(tree);
	check(!ipcbus_value_string("\xc0\x80"),"an overlong UTF-8 string is not a string");
}

static void test_pool_mapping(void){
	struct ipcbus_info info;
	int fd=ipcbus_sys_create(IPCBUS_CLOEXEC,0);
	void*map;
	check(fd>=0,"ipcbus_create gives a bus descriptor");
	if(fd<0)return;
	check(ipcbus_sys_ctl(fd,IPCBUS_CTL_INFO,&info)==0&&info.pool_size==IPCBUS_POOL_DEFAULT&&!info.pool_used,
		"a new bus has an empty pool of the default size");
	errno=0;
	check(mmap(NULL,info.pool_size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0)==MAP_FAILED&&errno==EACCES,
		"the pool cannot be mapped writable");
	check(mmap(NULL,info.pool_size,PROT_READ,MAP_PRIVATE,fd,0)==MAP_FAILED,"the pool cannot be mapped private");
	map=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,fd,0);
	check(map!=MAP_FAILED,"the pool maps read only");
	if(map!=MAP_FAILED){
		errno=0;
		check(mprotect(map,info.pool_size,PROT_READ|PROT_WRITE)<0&&errno==EACCES,
			"mprotect cannot make the pool writable");
		munmap(map,info.pool_size);
	}
	{
		struct ipcbus_recv_ent ent;
		struct ipcbus_recv_args a={
			.ents=(uintptr_t)&ent,
			.ents_cap=1,
			.flags=IPCBUS_RECV_REPLY,
			.reply={.call_id=12345},
		};
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EAGAIN,
			"an answer nobody waits for is dropped and the receive goes on");
		a.flags=0;
		a.nrelease_inline=IPCBUS_RELEASE_INLINE+1;
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EINVAL,"no more handles than fit inline are taken from there");
		a.nrelease_inline=0;
		a.nrelease=IPCBUS_RELEASE_MAX+1;
		a.release=1;
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EINVAL,
			"ipcbus_recv rejects an oversized release array");
		a.nrelease=2;
		a.release=UINTPTR_MAX-1;
		errno=0;
		check(ipcbus_sys_recv(-1,&a)<0&&errno==EFAULT,
			"ipcbus_recv validates release range before descriptor lookup");
		errno=0;
		check(ipcbus_sys_recv(fd,&a)<0&&errno==EFAULT,
			"ipcbus_recv rejects a wrapping release range");
	}
	close(fd);
	errno=0;
	check(ipcbus_sys_create(0,12345)<0&&errno==EINVAL,"a pool size that is not a power of two is refused");
	errno=0;
	check(syscall(65600)==-ENOSYS,"a number past the bus calls is still unknown");
}

static void test_property_copyout_spill(void){
	struct ipcbus_prop_args args={
		.path=(uintptr_t)"/ktest/ipcbus-copyout",
		.name=(uintptr_t)"Value",
	};
	struct ipcbus_info info={0};
	ipcbus_value*value=NULL;
	void*page=MAP_FAILED;
	char*text=malloc(BIG+1);
	int bus=-1,prop=-1,i=0,error=0;
	if(text){
		memset(text,'p',BIG);
		text[BIG]=0;
		value=ipcbus_value_string(text);
	}
	bus=ipcbus_create_ex(0,IPCBUS_POOL_MIN);
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	if(value)prop=ipcbus_create_property(bus,"/ktest/ipcbus-copyout","Value",0,value,NULL,NULL);
	page=mmap(NULL,COPYOUT_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(text&&value&&bus>=0&&prop>=0&&page!=MAP_FAILED,
		"create a property and a read-only args page for spill copy-out");
	if(text&&value&&bus>=0&&prop>=0&&page!=MAP_FAILED){
		memcpy(page,&args,sizeof(args));
		if(mprotect(page,COPYOUT_PAGE,PROT_READ))error=errno?errno:EACCES;
		for(i=0;!error&&i<COPYOUT_ROUNDS;i++){
			errno=0;
			if(ipcbus_sys_property_get(bus,page)>=0||errno!=EFAULT)
				error=errno?errno:EIO;
		}
		if(!error&&ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info))
			error=errno?errno:EIO;
		if(!error&&info.pool_used)error=EBUSY;
	}
	check(!error&&!info.pool_used,
		"property get drops a spill when the final copy-out faults");
	if(error)printf("  property copy-out: round=%d error=%d pool_used=%u\n",
		i,error,info.pool_used);
	if(page!=MAP_FAILED)munmap(page,COPYOUT_PAGE);
	if(prop>=0)close(prop);
	if(value)ipcbus_value_free(value);
	free(text);
	if(bus>=0)ipcbus_close(bus);
}

static void test_call_copyout_spill(void){
	struct ipcbus_call_args args={
		.path=(uintptr_t)PATH,
		.name=(uintptr_t)"Big",
		.timeout_ms=TEST_WAIT_MS,
	};
	struct ipcbus_info info={0};
	void*page=MAP_FAILED;
	int bus=ipcbus_create_ex(0,IPCBUS_POOL_MIN);
	int i=0,error=0;
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	page=mmap(NULL,COPYOUT_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(bus>=0&&page!=MAP_FAILED,
		"create a call bus and a read-only args page for spill copy-out");
	if(bus>=0&&page!=MAP_FAILED){
		memcpy(page,&args,sizeof(args));
		if(mprotect(page,COPYOUT_PAGE,PROT_READ))error=errno?errno:EACCES;
		for(i=0;!error&&i<COPYOUT_ROUNDS;i++){
			errno=0;
			if(ipcbus_sys_call(bus,page)>=0||errno!=EFAULT)
				error=errno?errno:EIO;
		}
		if(!error&&ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info))
			error=errno?errno:EIO;
		if(!error&&info.pool_used)error=EBUSY;
	}
	check(!error&&!info.pool_used,
		"call copy-out faults leave no reply handle held");
	if(error)printf("  call copy-out: round=%d error=%d pool_used=%u\n",
		i,error,info.pool_used);
	if(page!=MAP_FAILED)munmap(page,COPYOUT_PAGE);
	if(bus>=0)ipcbus_close(bus);
}

static void test_kernel_call_copyout_spill(void){
	struct ipcbus_call_args args={.path=(uintptr_t)"/bus",.name=(uintptr_t)"Ping"};
	struct ipcbus_info info={0};
	uint8_t encoded[COPYOUT_REQUEST+64];
	const void*data=NULL;
	size_t len=0;
	ipcbus_writer w;
	ipcbus_value*value=NULL;
	void*page=MAP_FAILED;
	char*text=malloc(COPYOUT_REQUEST+1);
	int bus=ipcbus_create_ex(0,IPCBUS_POOL_MIN);
	int i=0,error=0;
	if(text){
		memset(text,'k',COPYOUT_REQUEST);
		text[COPYOUT_REQUEST]=0;
		value=ipcbus_value_string(text);
	}
	ipcbus_writer_init(&w,encoded,sizeof(encoded));
	if(value&&!ipcbus_value_write(value,&w)&&!ipcbus_writer_finish(&w,&data,&len)){
		args.data=(uintptr_t)data;
		args.len=(uint32_t)len;
		args.timeout_ms=TEST_WAIT_MS;
	}
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	page=mmap(NULL,COPYOUT_PAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	check(text&&value&&data&&bus>=0&&page!=MAP_FAILED,
		"create a kernel-call bus and a read-only args page for spill copy-out");
	if(text&&value&&data&&bus>=0&&page!=MAP_FAILED){
		memcpy(page,&args,sizeof(args));
		if(mprotect(page,COPYOUT_PAGE,PROT_READ))error=errno?errno:EACCES;
		for(i=0;!error&&i<COPYOUT_ROUNDS;i++){
			errno=0;
			if(ipcbus_sys_call(bus,page)>=0||errno!=EFAULT)
				error=errno?errno:EIO;
		}
		if(!error&&ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info))
			error=errno?errno:EIO;
		if(!error&&info.pool_used)error=EBUSY;
	}
	check(!error&&!info.pool_used,
		"kernel call copy-out faults leave no reply handle held");
	if(error)printf("  kernel call copy-out: round=%d error=%d pool_used=%u\n",
		i,error,info.pool_used);
	if(page!=MAP_FAILED)munmap(page,COPYOUT_PAGE);
	ipcbus_writer_fini(&w);
	if(value)ipcbus_value_free(value);
	free(text);
	if(bus>=0)ipcbus_close(bus);
}
/* The parent owns the temporary unit. Only this child changes membership. */
#define SNAPSHOT_SYSTEM "/sys/fs/cgroup/system"
#define SNAPSHOT_UNIT "ktest-ipcbus-snapshot"
#define SNAPSHOT_GROUP SNAPSHOT_SYSTEM "/" SNAPSHOT_UNIT

static int check_received_snapshot(void)
{
	struct ipcbus_recv_ent ent;
	struct ipcbus_recv_args recv = { .ents = (uintptr_t)&ent,
					 .ents_cap = 1 };
	struct ipcbus_reg_args method = { .path = (uintptr_t)PATH,
					  .name = (uintptr_t)"SnapshotProbe" };
	struct ipcbus_peer_cgroup_args query = {
		.kind = IPCBUS_PEER_UNIT, .unit = (uintptr_t)SNAPSHOT_UNIT
	};
	struct ipcbus_info info;
	const struct ipcbus_msg_hdr *header;
	uint32_t old_handle;
	uint64_t old_identity;
	int receiver = ipcbus_sys_create(IPCBUS_CLOEXEC, 0);
	int sender = new_bus(), procs;
	void *pool;

	if (receiver < 0 || sender < 0 ||
	    ipcbus_sys_ctl(receiver, IPCBUS_CTL_INFO, &info) ||
	    ipcbus_sys_method(receiver, &method) < 0)
		return 1;
	pool = mmap(NULL, info.pool_size, PROT_READ, MAP_SHARED, receiver, 0);
	if (pool == MAP_FAILED ||
	    ipcbus_call_method_oneway(sender, PATH, "SnapshotProbe", NULL))
		return 2;
	procs = open(SNAPSHOT_GROUP "/cgroup.procs", O_WRONLY | O_CLOEXEC);
	if (procs < 0 || write(procs, "0", 1) != 1 || close(procs))
		return 3;
	if (ipcbus_sys_recv(receiver, &recv) != 1 ||
	    ent.type != IPCBUS_MSG_CALL)
		return 4;
	header = (const void *)((const char *)pool + ent.off);
	query.receiver_bus = info.bus;
	old_handle = query.handle = ent.handle;
	old_identity = query.identity = header->identity;
	if (ipcbus_sys_ctl(receiver, IPCBUS_CTL_PEER_CGROUP, &query) != 0)
		return 5;
	struct ipcbus_recv_args release = { .nrelease_inline = 1,
					    .release_inline = { old_handle } };
	if (ipcbus_sys_recv(receiver, &release) ||
	    ipcbus_call_method_oneway(sender, PATH, "SnapshotProbe", NULL) ||
	    ipcbus_sys_recv(receiver, &recv) != 1 ||
	    ent.type != IPCBUS_MSG_CALL)
		return 6;
	header = (const void *)((const char *)pool + ent.off);
	if ((ent.handle & 0xffff) != (old_handle & 0xffff) ||
	    ent.handle == old_handle || header->identity == old_identity ||
	    ipcbus_sys_ctl(receiver, IPCBUS_CTL_PEER_CGROUP, &query) >= 0 ||
	    errno != EINVAL)
		return 7;
	query.handle = ent.handle;
	if (ipcbus_sys_ctl(receiver, IPCBUS_CTL_PEER_CGROUP, &query) >= 0 ||
	    errno != EINVAL)
		return 8;
	query.identity = header->identity;
	return ipcbus_sys_ctl(receiver, IPCBUS_CTL_PEER_CGROUP, &query) == 1 ?
		       0 :
		       9;
}

static void test_received_snapshot(void)
{
	bool made_system = mkdir(SNAPSHOT_SYSTEM, 0755) == 0;
	bool made_unit = mkdir(SNAPSHOT_GROUP, 0755) == 0;
	pid_t child = made_unit ? fork() : -1;
	int status = -1;

	if (!child)
		_exit(check_received_snapshot());
	if (child > 0)
		while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
		}
	check(status == 0 && child > 0,
	      "cgroup credentials survive sender migration and reject a reused descriptor");
	if (status)
		printf("  received snapshot probe: %d\n", status);
	if (made_unit)
		rmdir(SNAPSHOT_GROUP);
	if (made_system)
		rmdir(SNAPSHOT_SYSTEM);
}

static void test_events(void){
	int bus=new_bus(),bus2=new_bus(),ch,ep,fd;
	struct epoll_event ev={.events=EPOLLIN};
	struct ipcbus_info info;
	struct ipcbus_send_args raw={.data=(uintptr_t)"not a value",.len=11};
	check(bus>=0&&bus2>=0,"create two buses in one process");
	errno=0;
	check(ipcbus_create_channel(bus,"no/slash","X")<0&&errno==EINVAL,"a relative path is refused");
	{
		// 32 components may be a path, one more is too deep for a name's charge to cover
		char deep[128]="";
		for(int i=0;i<32;i++)strcat(deep,"/d");
		check(ipcbus_subscribe(bus2,deep,"X",on_event,NULL)>=0,"a path of 32 components is taken");
		strcat(deep,"/d");
		errno=0;
		check(ipcbus_subscribe(bus2,deep,"X",on_event,NULL)<0&&errno==EINVAL,"and one of 33 is refused");
	}
	check(ipcbus_subscribe(bus2,PATH,"Events",on_event,NULL)>=0,"subscribe before the channel exists");
	ch=ipcbus_create_channel(bus,PATH,"Events");
	check(ch>=0,"create a channel");
	errno=0;
	check(ipcbus_create_channel(bus,PATH,"Events")<0&&errno==EEXIST,"a taken name is refused");
	for(unsigned i=0;i<3;i++){
		ipcbus_value*v=ipcbus_value_int(i);
		ipcbus_send_channel(ch,v);
		ipcbus_value_free(v);
	}
	errno=0;
	check(ipcbus_sys_send(ch,&raw)<0&&errno==EINVAL,"an event that is not a value is refused");
	if((fd=dup(0))>=0){
		uint64_t buf[8];
		ipcbus_writer w;
		ipcbus_writer_init(&w,buf,sizeof(buf));
		ipcbus_write_null(&w);
		w.fds[w.nfds++]=fd;
		errno=0;
		check(ipcbus_send_channel_writer(ch,&w)<0&&errno==EINVAL,"a descriptor no value names is refused");
		close(fd);
	}
	test_wait_while(ipcbus_poll(bus2,0)>0);
	check(ups==1&&events==3&&last_seq==first_seq+2,"the subscriber hears UP and three events in order from us");
	// many more than its queue holds, all sent without waiting
	ups=events=lost=0;
	for(unsigned i=0;i<300;i++){
		uint64_t buf[4];
		ipcbus_writer w;
		ipcbus_writer_init(&w,buf,sizeof(buf));
		ipcbus_write_int(&w,i);
		ipcbus_send_channel_writer(ch,&w);
	}
	test_wait_while(ipcbus_poll(bus2,0)>0);
	check(events==256&&lost==44,"a subscriber that falls behind loses events and is told how many");
	ep=epoll_create1(0);
	check(ep>=0,"create an epoll instance");
	if(ep>=0){
		epoll_ctl(ep,EPOLL_CTL_ADD,bus2,&ev);
		check(epoll_wait(ep,&ev,1,0)==0,"an empty bus is not readable");
		ipcbus_send_channel(ch,NULL);
		check(epoll_wait(ep,&ev,1,-1)==1,"epoll sees a bus with a message waiting");
		close(ep);
	}
	test_wait_while(ipcbus_poll(bus2,0)>0);
	ipcbus_close(ch);
	check(poll_until(bus2,&hangup,1000),"closing the channel is a HANGUP for its subscriber");
	// what was received is back in the pool by the next receive
	ipcbus_poll(bus2,0);
	check(ipcbus_sys_ctl(bus2,IPCBUS_CTL_INFO,&info)==0&&!info.pool_used&&!info.queued,"the pool is empty again");
	ipcbus_destroy(bus);
	ipcbus_destroy(bus2);
}

static int64_t files_in_flight(int bus){
	ipcbus_result res={0};
	int64_t files=-1;
	if(!ipcbus_call_method(bus,"/kernel/ipcbus","Stats",NULL,&res))
		ipcbus_view_int(ipcbus_view_get(res.value,"files"),&files);
	ipcbus_result_release(bus,&res);
	return files;
}

static int64_t wait_files_in_flight(int bus,int64_t target){
	int64_t files=target;
	for(unsigned i=0;i<1000&&(files=files_in_flight(bus))!=target;i++)usleep(1000);
	return files;
}

// a new descriptor that reads what was written into p
static bool reads_back(int fd,int p[2],char c){
	char got=0;
	return fd>=0&&fd!=p[0]&&write(p[1],&c,1)==1&&read(fd,&got,1)==1&&got==c;
}

static int async_fd=-1;

static void on_done_fd(int bus,int async,const ipcbus_message*msg,void*ud){
	(void)bus;(void)async;(void)ud;
	async_fd=ipcbus_view_take_fd(msg->value);
	done=true;
}

/*
 * Descriptors reach a kernel method as they do one in another process, and
 * come back from it the same way: Ping answers with the ones it was sent,
 * new descriptors of the caller's, in the call's buffer, in the pool, and
 * with an asynchronous answer; shared memory comes back as a window.
 */
static void kernel_method_fds(int bus){
	static uint8_t blob[1000];
	ipcbus_result res={0};
	ipcbus_shm_ref ref;
	ipcbus_value*v;
	int64_t before;
	uint8_t*mem,*at;
	int p[2],fd,mfd;
	if(pipe(p)){
		check(false,"make a pipe for a kernel method");
		return;
	}
	// PID 1 can still be passing service log descriptors at startup.
	test_wait_while((before=files_in_flight(bus))>0)usleep(1000);
	check(before==0,"initial descriptor transfers drain before kernel method accounting");
	v=ipcbus_value_fd(p[0]);
	fd=-1;
	check(!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&!res.status&&!res.handle&&
		reads_back(fd=ipcbus_view_take_fd(res.value),p,'a'),"a kernel method is passed a descriptor and answers with it");
	ipcbus_result_release(bus,&res);
	if(fd>=0)close(fd);
	ipcbus_value_free(v);
	v=map_of("blob",ipcbus_value_blob(blob,sizeof(blob)));
	ipcbus_value_set(v,"fd",ipcbus_value_fd(p[0]));
	fd=-1;
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&!res.status&&res.handle&&
		reads_back(fd=ipcbus_view_take_fd(ipcbus_view_get(res.value,"fd")),p,'b'),
		"a kernel method's answer in the pool brings its descriptor back with the call");
	ipcbus_result_release(bus,&res);
	if(fd>=0)close(fd);
	ipcbus_value_free(v);
	v=ipcbus_value_fd(p[0]);
	done=false;
	async_fd=-1;
	check(ipcbus_call_method_async(bus,"/bus","Ping",v,0,on_done_fd,NULL)>=0&&poll_until(bus,&done,1000)&&
		reads_back(async_fd,p,'c'),"an asynchronous answer from a kernel method brings its descriptor");
	if(async_fd>=0)close(async_fd);
	ipcbus_value_free(v);
	// a window past a page, on memory that ends inside its last
	if((mfd=ipcbus_shm_create("ktest-ping",9216,(void**)&mem))>=0){
		bool same=true,mapped;
		for(size_t i=0;i<1024;i++)mem[8192+i]=(uint8_t)(i*5);
		v=ipcbus_value_shm(mfd,8192+16,1000,false);
		res=(ipcbus_result){0};
		mapped=!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&!res.status&&ipcbus_view_shm(res.value,&ref)&&
			ref.size==1000&&!ref.writable&&!ipcbus_shm_map(&ref,false,(void**)&at);
		check(mapped,"shared memory a kernel method answers with is mapped");
		if(mapped){
			for(size_t i=0;i<1000;i++)same=same&&at[i]==(uint8_t)((i+16)*5);
			check(same,"and shows what was written into it");
			ipcbus_shm_unmap(&ref,at);
		}
		ipcbus_result_release(bus,&res);
		ipcbus_value_free(v);
		munmap(mem,9216);
		close(mfd);
	}else check(false,"make shared memory for a kernel method");
	check(before>=0&&wait_files_in_flight(bus,before)==before,
		"and nothing is left in flight once they are answered");
	v=ipcbus_value_fd(p[0]);
	check(ipcbus_call_method_oneway(bus,"/bus","Ping",v)==0&&wait_files_in_flight(bus,before)==before,
		"a one way call to a kernel method lets its descriptor go");
	ipcbus_value_free(v);
	close(p[0]);
	close(p[1]);
}

static void test_kernel_method(int bus){
	static uint8_t blob[1000];
	ipcbus_result res={0};
	ipcbus_value*v=ipcbus_value_string("ping");
	const void*data=NULL;
	size_t len=0;
	check(!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&is_string(res.value,"ping")&&!res.handle,
		"the kernel's Ping answers in the call's own buffer");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(v);
	for(size_t i=0;i<sizeof(blob);i++)blob[i]=(uint8_t)i;
	v=ipcbus_value_blob(blob,sizeof(blob));
	check(!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&res.handle&&
		(data=ipcbus_view_blob(res.value,&len))&&len==sizeof(blob)&&!memcmp(data,blob,len),
		"an answer longer than the call's buffer comes in the pool");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){0};
	if(!ipcbus_call_method(bus,"/bus","Ping",v,&res)&&res.handle){
		struct ipcbus_call_args a={.path=(uintptr_t)"bad path",.name=(uintptr_t)"Ping",.release=res.handle};
		struct ipcbus_info before={0},after={0};
		ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&before);
		errno=0;
		check(ipcbus_sys_call(bus,&a)<0&&errno==EINVAL&&!ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&after)&&
			after.pool_used<before.pool_used,"a call that fails its checks still gives back what it was to release");
		// given back already
		res.handle=0;
	}
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(v);
	done=false;
	v=ipcbus_value_string("async");
	check(ipcbus_call_method_async(bus,"/bus","Ping",v,0,on_done,NULL)>=0&&
		poll_until(bus,&done,1000)&&!last.error&&!strcmp(last_data,"async"),
		"an asynchronous call to a kernel method is answered at once");
	ipcbus_value_free(v);
	kernel_method_fds(bus);
}

static void test_shm(int bus){
	ipcbus_result res={0};
	ipcbus_value*args;
	uint8_t*mem;
	int fd=ipcbus_shm_create("ktest",SHM_SIZE,(void**)&mem);
	check(fd>=0,"make shared memory to send");
	if(fd<0)return;
	for(size_t i=0;i<200;i++)mem[4196+i]=(uint8_t)(i+3);
	// a read only window, not on a page boundary
	args=map_of("shm",ipcbus_value_shm(fd,4196,200,false));
	check(!ipcbus_call_method(bus,PATH,"Shm",args,&res)&&res.status==3,
		"a read only window shows the bytes sent and cannot be mapped writable");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	args=map_of("shm",ipcbus_value_shm(fd,4196,200,true));
	check(!ipcbus_call_method(bus,PATH,"Shm",args,&res)&&res.status==5&&mem[4196]=='W',
		"a writable window lets the receiver write what the sender reads");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	// memory that ends inside its last page, as a small image does
	{
		static const size_t sizes[]={32,9216};
		for(size_t k=0;k<2;k++){
			size_t size=sizes[k],off=k?8192:0;
			uint8_t*small;
			int sfd=ipcbus_shm_create("ktest-small",size,(void**)&small);
			if(sfd<0){
				check(false,"make shared memory that ends inside a page");
				continue;
			}
			for(size_t i=0;i<size-off;i++)small[off+i]=(uint8_t)(i+3);
			args=map_of("shm",ipcbus_value_shm(sfd,off,size-off,false));
			check(!ipcbus_call_method(bus,PATH,"Shm",args,&res)&&res.status==3,
				k?"a window on a memfd's last, partial page is read":"a window on a memfd smaller than a page is read");
			ipcbus_result_release(bus,&res);
			ipcbus_value_free(args);
			munmap(small,size);
			close(sfd);
		}
	}
	args=map_of("shm",ipcbus_value_shm(fd,SHM_SIZE-10,20,false));
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Shm",args,&res)<0&&errno==EINVAL,"a window past the end of the memory is refused");
	ipcbus_value_free(args);
	// sealed at its size: the receivers' pages cannot be cut away under them
	errno=0;
	check(fcntl(fd,F_GET_SEALS)==(F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)&&ftruncate(fd,0)<0&&errno==EPERM&&
		fcntl(fd,F_ADD_SEALS,F_SEAL_GROW)<0&&errno==EPERM,"the memory sent is sealed at its size for good");
	munmap(mem,SHM_SIZE);
	close(fd);
	// a memfd that could shrink is not sent
	fd=memfd_create("ktest-unsealed",MFD_CLOEXEC|MFD_ALLOW_SEALING);
	if(fd>=0&&!ftruncate(fd,SHM_SIZE)){
		args=map_of("shm",ipcbus_value_shm(fd,0,200,false));
		errno=0;
		check(ipcbus_call_method(bus,PATH,"Shm",args,&res)<0&&errno==EPERM,"memory that could shrink under the receiver is not sent");
		ipcbus_value_free(args);
		errno=0;
		check(!fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK)&&fcntl(fd,F_GET_SEALS)==F_SEAL_SHRINK&&ftruncate(fd,SHM_SIZE*2)==0&&
			ftruncate(fd,SHM_SIZE)<0&&errno==EPERM,"a memfd sealed against shrinking grows still, and shrinks no more");
	}else check(false,"make a memfd to seal");
	if(fd>=0)close(fd);
	// one not open to seals takes none
	fd=memfd_create("ktest-sealed",MFD_CLOEXEC);
	errno=0;
	check(fd>=0&&fcntl(fd,F_GET_SEALS)==F_SEAL_SEAL&&fcntl(fd,F_ADD_SEALS,F_SEAL_SHRINK)<0&&errno==EPERM,
		"a memfd made without MFD_ALLOW_SEALING takes no seals");
	if(fd>=0)close(fd);
}

static void test_calls(int bus){
	ipcbus_result res={0};
	ipcbus_value*v;
	const uint8_t*data=NULL;
	size_t len=0;
	bool same=true;
	bool fowner=false,unknown=false;
	int p[2],sp[2],ep,async,fd;
	char c=0;
	int64_t i,handle=0;
	v=ipcbus_value_string("hello");
	check(!ipcbus_call_method(bus,PATH,"Echo",v,&res)&&res.status==16&&is_string(res.value,"hello"),
		"a method in another process answers");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(v);
	check(!ipcbus_call_method(bus,PATH,"Authorized",NULL,&res)&&!res.status,
		"the server can recheck an authorized call");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_call_method(bus,PATH,"Creds",NULL,&res)&&res.status==1&&ipcbus_view_is_null(res.value),
		"the server sees who called, and a status alone answers NULL");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_call_method(bus,PATH,"Credentials",NULL,&res)&&res.status==0&&
		ipcbus_view_bool(ipcbus_view_get(res.value,"fowner"),&fowner)&&
		ipcbus_view_bool(ipcbus_view_get(res.value,"unknown-unit"),&unknown)&&
		ipcbus_view_int(ipcbus_view_get(res.value,"handle"),&handle)&&
		fowner&&!unknown&&handle,
		"a message carries its send-time capability snapshot and kernel cgroup handle");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_call_method(bus,PATH,"Big",NULL,&res)&&res.handle&&
		(data=ipcbus_view_blob(res.value,&len))&&len==BIG,"a long answer comes in the pool");
	for(size_t k=0;data&&k<BIG;k++)same=same&&data[k]==big_byte(k);
	check(same,"and arrives whole");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){.timeout_ms=100};
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Silent",NULL,&res)<0&&errno==ETIMEDOUT,"a call nobody answers times out");
	done=false;
	v=ipcbus_value_string("async");
	check(ipcbus_call_method_async(bus,PATH,"Echo",v,0,on_done,NULL)>=0&&
		poll_until(bus,&done,2000)&&!last.error&&last.status==16&&!strcmp(last_data,"async"),
		"an asynchronous call is answered through the bus");
	ipcbus_value_free(v);
	done=false;
	async=ipcbus_call_method_async(bus,PATH,"Silent",NULL,0,on_done,NULL);
	check(async>=0&&!ipcbus_close(async),"an asynchronous call can be withdrawn");
	ipcbus_poll(bus,100);
	check(!done,"a withdrawn call is never answered");
	done=false;
	ipcbus_call_method_async(bus,PATH,"Later",NULL,0,on_done,NULL);
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Kick",NULL,&res)&&res.status==1,"another call releases a deferred one");
	check(poll_until(bus,&done,2000)&&last.status==77&&!strcmp(last_data,"later"),"a deferred call is answered later");
	// descriptors both ways, inside values
	if(!pipe(p)){
		(void)!write(p[1],"q",1);
		v=map_of("pipe",ipcbus_value_fd(p[0]));
		res=(ipcbus_result){0};
		check(!ipcbus_call_method(bus,PATH,"Fd",v,&res)&&res.status==0&&
			ipcbus_view_int(ipcbus_view_get(res.value,"byte"),&i)&&i=='q',"a descriptor goes with a call in a value");
		fd=ipcbus_view_take_fd(ipcbus_view_get(res.value,"back"));
		check(fd>=0&&read(fd,&c,1)==1&&c=='z',"and one comes back in the answer, taken over");
		check(ipcbus_view_fd(ipcbus_view_get(res.value,"back"))<0,"a taken descriptor is the taker's alone");
		ipcbus_result_release(bus,&res);
		if(fd>=0)close(fd);
		ipcbus_value_free(v);
		close(p[0]);
		close(p[1]);
	}
	v=map_of("pipe",ipcbus_value_fd(bus));
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Fd",v,NULL)<0&&errno==EBADF,"a bus descriptor cannot be passed");
	ipcbus_value_free(v);
	ep=epoll_create1(0);
	v=map_of("pipe",ipcbus_value_fd(ep));
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Fd",v,NULL)<0&&errno==EBADF,"an epoll descriptor cannot be passed");
	ipcbus_value_free(v);
	close(ep);
	if(!socketpair(AF_UNIX,SOCK_STREAM,0,sp)){
		(void)!write(sp[1],"q",1);
		v=map_of("pipe",ipcbus_value_fd(sp[0]));
		res=(ipcbus_result){0};
		check(!ipcbus_call_method(bus,PATH,"Fd",v,&res)&&res.status==0&&
			ipcbus_view_int(ipcbus_view_get(res.value,"byte"),&i)&&i=='q',"a unix socket can be passed with queued data");
		ipcbus_result_release(bus,&res);
		ipcbus_value_free(v);
		close(sp[0]);
		close(sp[1]);
	}
	{
		struct ipcbus_call_args a={.path=(uintptr_t)PATH,.name=(uintptr_t)"Echo",.data=(uintptr_t)"not a value",.len=11};
		errno=0;
		check(ipcbus_sys_call(bus,&a)<0&&errno==EINVAL,"a call that is not a value is refused");
	}
	test_shm(bus);
}

/* ----------------------------------------------------------- properties */

static unsigned watch_ups,watch_changes,watch_hangups;
static int64_t watch_value;
static pid_t watch_writer;
static uint64_t watch_version;

static void on_watch(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	switch(msg->type){
		case IPCBUS_MSG_UP:watch_ups++;break;
		case IPCBUS_MSG_HANGUP:watch_hangups++;break;
		case IPCBUS_MSG_CHANGED:
			// versions only go up
			if(msg->seq<=watch_version)watch_value=-12345;
			else if(!ipcbus_view_int(msg->value,&watch_value))watch_value=-54321;
			watch_version=msg->seq;
			watch_writer=msg->pid;
			watch_changes++;
		break;
	}
}

static bool watch_until(int bus,unsigned changes,int timeout_ms){
	uint64_t end=ms()+(uint64_t)timeout_ms;
	test_wait_while_state(watch_changes<changes,"bus=%d changes=%u expected=%u",bus,watch_changes,changes){
		uint64_t now=ms();
		if(now>=end){printf("  waiting for IPCBUS property change\n");end=UINT64_MAX;}
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return false;
	}
	return true;
}

static bool read_int(int bus,const char*name,int64_t want,pid_t writer){
	ipcbus_result res={0};
	int64_t i;
	bool good=!ipcbus_read_property(bus,PATH,name,&res)&&ipcbus_view_int(res.value,&i)&&i==want&&res.version&&res.pid==writer;
	ipcbus_result_release(bus,&res);
	return good;
}

static int write_int(int bus,const char*name,int64_t value){
	ipcbus_value*v=ipcbus_value_int(value);
	int r=ipcbus_write_property(bus,PATH,name,v);
	ipcbus_value_free(v);
	return r;
}

static void test_properties(int bus,pid_t server){
	static uint8_t blob[2000];
	ipcbus_result res={0};
	ipcbus_value*v;
	const uint8_t*data;
	size_t len=0;
	int watch,fd;
	int64_t i;
	check(read_int(bus,"Open",1,server),"anyone reads a property, its version and its writer");
	errno=0;
	check(ipcbus_read_property(bus,PATH,"Nothing",&res)<0&&errno==ENOENT,"a property nobody made is not there");
	watch=ipcbus_watch_property(bus,PATH,"Open",on_watch,NULL);
	check(watch>=0&&watch_until(bus,1,2000)&&watch_ups==1&&watch_value==1&&watch_writer==server,
		"a watcher hears the property is up, and its value");
	check(!write_int(bus,"Open",5)&&read_int(bus,"Open",5,getpid()),"anyone writes a property open to all");
	check(watch_until(bus,2,2000)&&watch_value==5&&watch_writer==getpid(),"the watcher sees the new value and its writer");
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Seen",NULL,&res)&&res.status==1&&
		ipcbus_view_int(res.value,&i)&&i==getpid(),"the owner is told of the write, and by whom");
	ipcbus_result_release(bus,&res);
	errno=0;
	check(write_int(bus,"Locked",1)<0&&errno==EACCES,"nobody else writes a read only property");
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Bump",NULL,&res)&&!res.status&&
		!ipcbus_read_property(bus,PATH,"Locked",&res)&&is_string(res.value,"bumped"),"its owner does");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Unlock",NULL,&res)&&!res.status&&
		!write_int(bus,"Locked",3)&&read_int(bus,"Locked",3,getpid()),"the owner can open it up again");
	check(!write_int(bus,"Reviewed",8)&&read_int(bus,"Reviewed",8,server),"a write the owner reviews and takes takes effect");
	errno=0;
	check(write_int(bus,"Reviewed",9)<0&&errno==EINVAL&&read_int(bus,"Reviewed",8,server),
		"one it refuses fails with its errno, and changes nothing");
	check(!write_int(bus,"Reviewed",-1)&&read_int(bus,"Reviewed",100,server),"the owner may write something else instead");
	if((fd=dup(0))>=0){
		v=ipcbus_value_fd(fd);
		errno=0;
		check(ipcbus_write_property(bus,PATH,"Open",v)<0&&errno==EINVAL,"a property holds no descriptor");
		ipcbus_value_free(v);
		close(fd);
	}
	for(size_t k=0;k<sizeof(blob);k++)blob[k]=(uint8_t)(k*7);
	v=ipcbus_value_blob(blob,sizeof(blob));
	res=(ipcbus_result){0};
	check(!ipcbus_write_property(bus,PATH,"Open",v)&&!ipcbus_read_property(bus,PATH,"Open",&res)&&res.handle&&
		(data=ipcbus_view_blob(res.value,&len))&&len==sizeof(blob)&&!memcmp(data,blob,len),
		"a value longer than the result's buffer is read through the pool");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(v);
	ipcbus_close(watch);
}

static void test_property_cap_batch(int bus){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct original[2]={0},dropped[2]={0};
	ipcbus_value*one=ipcbus_value_int(1),*two=ipcbus_value_int(2);
	int prop=-1,pid,status=0;
	bool ready=false,restored=true;
	unsigned word=CAP_FOWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_FOWNER%32U);
	if(!one||!two||capget(&header,original)<0)goto out;
	if(!(original[word].effective&mask))goto out;
	prop=ipcbus_create_property(bus,PATH,"CapBatch",
		IPCBUS_PROP_CAP(CAP_FOWNER),one,NULL,NULL);
	if(prop<0)goto out;
	memcpy(dropped,original,sizeof(dropped));
	dropped[word].effective&=~mask;
	if((pid=fork())<0)goto out;
	if(!pid){
		ipcbus_writer w;
		const void*raw;
		size_t raw_len;
		struct ipcbus_prop_args single={0};
		struct ipcbus_prop_item item={0};
		struct ipcbus_prop_many_args many={0};
		int props[1]={prop};
		errno=0;
		if(capset(&header,dropped)<0)_exit(1);
		ipcbus_writer_init(&w,NULL,0);
		if(ipcbus_value_write(two,&w)||ipcbus_writer_finish(&w,&raw,&raw_len))_exit(2);
		single.data=(uintptr_t)raw;
		single.len=(uint32_t)raw_len;
		if(ipcbus_sys_property_set(prop,&single)>=0||errno!=EACCES)_exit(2);
		errno=0;
		if(ipcbus_property_set_flags(prop,0)>=0||errno!=EACCES)_exit(3);
		errno=0;
		item=(struct ipcbus_prop_item){
			.data=(uintptr_t)raw,.len=(uint32_t)raw_len,.prop=props[0],
		};
		many=(struct ipcbus_prop_many_args){
			.items=(uintptr_t)&item,.count=1,
		};
		if(ipcbus_sys_property_set_many(&many)>=0||errno!=EACCES)_exit(4);
		ipcbus_writer_fini(&w);
		if(capset(&header,original)<0)_exit(5);
		_exit(0);
	}
	ready=waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
	if(!ready)restored=false;
out:
	if(prop>=0)ipcbus_close(prop);
	ipcbus_value_free(one);
	ipcbus_value_free(two);
	check(ready&&restored,
		"an inherited property fd rejects writes and flag changes after CAP_FOWNER drops");
}

static void test_property_batch_owner_ceiling(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct original[2]={0},limited[2]={0};
	ipcbus_value*value=ipcbus_value_int(7);
	int restricted=-1,full=-1,first=-1,last=-1;
	bool good=false,restored=true;
	unsigned word=CAP_FOWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_FOWNER%32U);
	if(!value||capget(&header,original)<0||
		!(original[word].effective&mask))goto out;
	memcpy(limited,original,sizeof(limited));
	limited[word].effective&=~mask;
	if(capset(&header,limited)<0||(restricted=new_bus())<0)goto out;
	if(capset(&header,original)<0){restored=false;goto out;}
	if((full=new_bus())<0||
		(first=ipcbus_create_property(restricted,PATH,"BatchOwnerCapFirst",
			IPCBUS_PROP_CAP(CAP_FOWNER),value,NULL,NULL))<0||
		(last=ipcbus_create_property(full,PATH,"BatchOwnerCapLast",
			IPCBUS_PROP_CAP(CAP_FOWNER),value,NULL,NULL))<0)goto out;
	{
		const int props_first[]={first,last};
		const int props_last[]={last,first};
		const ipcbus_value*values[]={value,value};
		errno=0;
		good=ipcbus_property_set_many(props_first,values,ARRAY_SIZE(props_first))<0&&
			errno==EACCES;
		errno=0;
		good=good&&ipcbus_property_set_many(props_last,values,ARRAY_SIZE(props_last))<0&&
			errno==EACCES;
	}
out:
	if(capset(&header,original)<0)restored=false;
	if(first>=0)ipcbus_close(first);
	if(last>=0)ipcbus_close(last);
	if(restricted>=0)ipcbus_destroy(restricted);
	if(full>=0)ipcbus_destroy(full);
	ipcbus_value_free(value);
	check(good&&restored,
		"a property batch uses each owner's credential ceiling");
}

/* ------------------------------------------------- watching and monitoring */

static unsigned method_ups,method_hangups,name_ups,name_hangups,mon_calls,mon_replies;
static bool mon_right;

static void on_method(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_UP)method_ups++;
	if(msg->type==IPCBUS_MSG_HANGUP)method_hangups++;
}

static void on_names(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(!msg->path||strcmp(msg->path,PATH)||!msg->name||strcmp(msg->name,"Mine")||msg->kind!=IPCBUS_OBJ_CHANNEL)return;
	if(msg->type==IPCBUS_MSG_UP)name_ups++;
	if(msg->type==IPCBUS_MSG_HANGUP)name_hangups++;
}

// copies of our call to Echo and its answer, from us and from the server's bus
static void on_monitor(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)sub;(void)ud;
	if(!(msg->flags&IPCBUS_MSGF_MONITOR)||!msg->name||strcmp(msg->name,"Echo")||!is_string(msg->value,"watched"))return;
	if(msg->type==IPCBUS_MSG_CALL){
		mon_calls++;
		mon_right=msg->bus==ipcbus_bus_id(bus);
	}
	if(msg->type==IPCBUS_MSG_REPLY){
		mon_replies++;
		mon_right=mon_right&&msg->bus&&msg->bus!=ipcbus_bus_id(bus);
	}
}

static bool poll_count(int bus,unsigned*count,unsigned want,int timeout_ms){
	uint64_t end=ms()+(uint64_t)timeout_ms;
	test_wait_while_state(*count<want,"bus=%d count=%u expected=%u",bus,*count,want){
		if(ms()>=end){printf("  waiting for IPCBUS count %u/%u\n",*count,want);end=UINT64_MAX;}
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return false;
	}
	return *count>=want;
}

static ipcbus_view listed(ipcbus_view list,const char*name){
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view one=ipcbus_view_at(list,i);
		if(is_string(ipcbus_view_get(one,"name"),name))return one;
	}
	return (ipcbus_view){0};
}

static void test_listing(int bus,pid_t server){
	ipcbus_result res={0};
	ipcbus_value*v=ipcbus_value_string("for listing");
	int ch=ipcbus_create_channel(bus,PATH,"Described");
	int64_t kind=0,pid=0,id=0;
	ipcbus_view one;
	check(ch>=0&&!ipcbus_describe(ch,v),"describe a channel");
	ipcbus_value_free(v);
	check(!ipcbus_list(bus,PATH,&res)&&res.status>=12&&(size_t)res.status==ipcbus_view_count(res.value),
		"list what is under a prefix, its count as the status");
	one=listed(res.value,"Echo");
	check(ipcbus_view_int(ipcbus_view_get(one,"kind"),&kind)&&kind==IPCBUS_OBJ_METHOD&&
		ipcbus_view_int(ipcbus_view_get(one,"pid"),&pid)&&pid==server,"another process's method, with its owner");
	one=listed(res.value,"Described");
	check(ipcbus_view_int(ipcbus_view_get(one,"bus"),&id)&&(uint64_t)id==ipcbus_bus_id(bus)&&
		is_string(ipcbus_view_get(one,"description"),"for listing"),"our channel, from our bus, as we described it");
	ipcbus_result_release(bus,&res);
	ipcbus_close(ch);
}

static void test_watching(int bus){
	int names,mon,ch;
	ipcbus_value*v;
	check(ipcbus_bus_id(bus)!=0,"a bus has an id");
	check(ipcbus_watch_method(bus,PATH,"Die",on_method,NULL)>=0&&poll_count(bus,&method_ups,1,2000),
		"watching a method someone serves hears it is up");
	names=ipcbus_watch_names(bus,PATH,on_names,NULL);
	ch=ipcbus_create_channel(bus,PATH,"Mine");
	check(names>=0&&ch>=0&&poll_count(bus,&name_ups,1,2000),"names watched under a prefix tell one coming up");
	ipcbus_close(ch);
	check(poll_count(bus,&name_hangups,1,2000),"and going");
	ipcbus_close(names);
	mon=ipcbus_monitor(bus,PATH,on_monitor,NULL);
	v=ipcbus_value_string("watched");
	check(mon>=0&&!ipcbus_call_method(bus,PATH,"Echo",v,NULL)&&poll_count(bus,&mon_replies,1,2000)&&mon_calls==1&&mon_right,
		"a monitor sees a call and its answer, from which bus each came");
	ipcbus_value_free(v);
	ipcbus_close(mon);
}

static bool async_error_right;

static void on_fail_done(int bus,int async,const ipcbus_message*msg,void*ud){
	const char*name,*message;
	(void)bus;(void)async;(void)ud;
	async_error_right=msg->status==-ENOENT&&(name=ipcbus_error_name(msg->value,msg->flags,&message))&&
		!strcmp(name,TEST_ERROR)&&message&&!strcmp(message,"nothing here");
	done=true;
}

static void test_errors(int bus){
	ipcbus_result res={0};
	const char*name,*message;
	check(!ipcbus_call_method(bus,PATH,"Fail",NULL,&res)&&res.status==-ENOENT&&
		(name=ipcbus_error_name(res.value,res.flags,&message))&&!strcmp(name,TEST_ERROR)&&message&&!strcmp(message,"nothing here"),
		"an error answer names what went wrong and says it");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,PATH,"Echo",NULL,&res)&&!ipcbus_error_name(res.value,res.flags,NULL),"another answer is no error");
	ipcbus_result_release(bus,&res);
	done=false;
	check(ipcbus_call_method_async(bus,PATH,"Fail",NULL,0,on_fail_done,NULL)>=0&&poll_until(bus,&done,2000)&&async_error_right,
		"and so does one to an asynchronous call");
	errno=0;
	check(ipcbus_call_method(bus,PATH,"BadFail",NULL,NULL)<0&&errno==EBADMSG,"an error answer not shaped as one is refused");
}

static void test_oneway(int bus){
	ipcbus_result res={0};
	bool sent=true;
	for(int i=0;i<10;i++)sent=sent&&!ipcbus_call_method_oneway(bus,PATH,"Count",NULL);
	check(sent,"one way calls go without waiting");
	check(!ipcbus_call_method(bus,PATH,"Counted",NULL,&res)&&res.status==10,
		"the method sees them in order before a later call, and answering them is harmless");
	ipcbus_result_release(bus,&res);
	check(!ipcbus_call_method_oneway(bus,"/bus","Ping",NULL),"a kernel method takes one too");
	errno=0;
	check(ipcbus_call_method_oneway(bus,PATH,"Nothing",NULL)<0&&errno==ENOENT,"one to nobody fails");
	{
		struct ipcbus_call_args a={.path=(uintptr_t)PATH,.name=(uintptr_t)"Count",.flags=IPCBUS_CALL_NOREPLY};
		errno=0;
		check(ipcbus_sys_call_async(bus,&a)<0&&errno==EINVAL,"an asynchronous call cannot be one way");
	}
}

// the flags of the last change each of two prefix watchers heard
static uint32_t batch_flags[2];
static unsigned batch_heard[2];

static void on_batch(int b,int sub,const ipcbus_message*msg,void*ud){
	unsigned which=(unsigned)(uintptr_t)ud;
	(void)b;(void)sub;
	if(msg->type!=IPCBUS_MSG_CHANGED)return;
	batch_flags[which]=msg->flags;
	batch_heard[which]++;
}

/*
 * One write to properties under two prefixes: each watcher hears the end
 * of it, its last change with no IPCBUS_MSGF_MORE, whichever property of
 * the write comes last to it.
 */
static void test_property_batch_ends(int bus){
	int watcher=new_bus(),props[2];
	ipcbus_value*v[2]={ipcbus_value_int(1),ipcbus_value_int(2)};
	props[0]=ipcbus_create_property(bus,PATH "/batch/a","X",0,NULL,NULL,NULL);
	props[1]=ipcbus_create_property(bus,PATH "/batch/b","Y",0,NULL,NULL,NULL);
	batch_heard[0]=batch_heard[1]=0;
	check(watcher>=0&&props[0]>=0&&props[1]>=0&&
		ipcbus_watch_properties(watcher,PATH "/batch/a",on_batch,(void*)0)>=0&&
		ipcbus_watch_properties(watcher,PATH "/batch/b",on_batch,(void*)1)>=0&&
		!ipcbus_property_set_many(props,(const ipcbus_value*const*)v,2),"one write to properties under two prefixes, each watched");
	test_wait_while(batch_heard[0]<1||batch_heard[1]<1)ipcbus_poll(watcher,100);
	check(batch_heard[0]>=1&&batch_heard[1]>=1&&!(batch_flags[0]&IPCBUS_MSGF_MORE)&&!(batch_flags[1]&IPCBUS_MSGF_MORE),
		"each watcher hears the write end, more following neither");
	ipcbus_value_free(v[0]);
	ipcbus_value_free(v[1]);
	ipcbus_close(props[0]);
	ipcbus_close(props[1]);
	ipcbus_destroy(watcher);
}

static void test_owner_bus(int bus){
	static const char path[]=PATH "/owner-bus";
	ipcbus_result res={0};
	ipcbus_value*value=ipcbus_value_int(7);
	int other=new_bus();
	int prop=ipcbus_create_property(bus,path,"Value",0,value,NULL,NULL);
	bool set=prop>=0&&!ipcbus_set_owner_bus(prop,ipcbus_bus_id(bus));
	check(set,"a property accepts its owner bus");
	if(set){
		int64_t got=0;
		check(!ipcbus_read_property(bus,path,"Value",&res)&&ipcbus_view_int(res.value,&got)&&got==7,
			"the owner bus can still read its property");
		ipcbus_result_release(bus,&res);
		errno=0;
		check(ipcbus_read_property(other,path,"Value",&res)<0&&errno==EACCES,
			"another bus cannot read an owner-bus property");
		ipcbus_result_release(other,&res);
	}
	if(prop>=0)ipcbus_close(prop);
	if(value)ipcbus_value_free(value);
	if(other>=0)ipcbus_destroy(other);
	static const int refused[]={IPCBUS_CTL_OWNER_BUS,IPCBUS_CTL_PEER_BUS};
	for(size_t i=0;i<sizeof(refused)/sizeof(*refused);i++){
		int ends[2];
		char byte;
		if(pipe2(ends,O_NONBLOCK|O_CLOEXEC)){
			check(false,"a pipe to see whether a file is kept");
			break;
		}
		check(syscall(SYS_ipcbus_ctl,(uintn_t)ends[1],(uintn_t)refused[i],0)<0,"a control call without arguments fails");
		close(ends[1]);
		check(read(ends[0],&byte,1)==0,"and does not keep the file it was made on");
		close(ends[0]);
	}
}

static void test_property_many(int bus){
	ipcbus_value*v[2]={ipcbus_value_int(3),ipcbus_value_string("three")};
	int props[2]={
		ipcbus_create_property(bus,PATH "/many","Num",0,NULL,NULL,NULL),
		ipcbus_create_property(bus,PATH "/many","Word",0,NULL,NULL,NULL),
	},twice[2]={props[0],props[0]};
	ipcbus_result res={0};
	int64_t i=0;
	check(props[0]>=0&&props[1]>=0&&!ipcbus_property_set_many(props,(const ipcbus_value*const*)v,2),"write two properties at once");
	check(!ipcbus_read_properties(bus,PATH "/many",&res)&&res.status==2&&
		ipcbus_view_int(ipcbus_view_get(res.value,"Num"),&i)&&i==3&&is_string(ipcbus_view_get(res.value,"Word"),"three"),
		"and read them together");
	ipcbus_result_release(bus,&res);
	errno=0;
	check(ipcbus_property_set_many(twice,(const ipcbus_value*const*)v,2)<0&&errno==EINVAL,"one property is written once at a time");
	ipcbus_value_free(v[0]);
	ipcbus_value_free(v[1]);
	ipcbus_close(props[0]);
	ipcbus_close(props[1]);
}

/* ------------------------------------------------------------ shared names */

static unsigned acquired[4],name_lost[4];

// answers with which method it is, 1 to 3, and counts its name's comings and goings
static int32_t sharer(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	unsigned who=(unsigned)(uintptr_t)ud;
	(void)bus;
	if(!call){
		if(msg->type==IPCBUS_MSG_NAME_ACQUIRED)acquired[who]++;
		if(msg->type==IPCBUS_MSG_NAME_LOST)name_lost[who]++;
		return 0;
	}
	return (int32_t)who;
}

static int32_t answered_by;
static bool answered;

static void on_shared(int bus,int async,const ipcbus_message*msg,void*ud){
	(void)bus;(void)async;(void)ud;
	answered_by=msg->error?-msg->error:msg->status;
	answered=true;
}

// a call to Shared from caller, while every bus that may serve it is polled
static int32_t call_shared(int caller,const int*buses,unsigned n){
	answered=false;
	if(ipcbus_call_method_async(caller,PATH "/shared","Shared",NULL,0,on_shared,NULL)<0)return -errno;
	test_wait_while(!answered){
		ipcbus_poll(caller,0);
		for(unsigned i=0;i<n;i++)ipcbus_poll(buses[i],0);
		ipcbus_poll(caller,5);
	}
	return answered?answered_by:-ETIMEDOUT;
}

static void poll_all(const int*buses,unsigned n){
	for(unsigned i=0;i<n;i++)while(ipcbus_poll(buses[i],0)>0);
}

static void test_shared_names(void){
	int caller=new_bus(),b[4]={-1,new_bus(),new_bus(),new_bus()},m[4]={-1,-1,-1,-1};
	const int*servers=b+1;
	m[1]=ipcbus_create_method_ex(b[1],PATH "/shared","Shared",IPCBUS_REG_ALLOW_REPLACE|IPCBUS_REG_QUEUE,sharer,(void*)1);
	poll_all(servers,3);
	check(m[1]>=0&&acquired[1]==1&&ipcbus_method_owns(m[1])==1,"a method sharing its name hears it is its own");
	errno=0;
	check(ipcbus_create_method(b[2],PATH "/shared","Shared",sharer,(void*)2)<0&&errno==EEXIST,"one that does not wait is refused");
	m[2]=ipcbus_create_method_ex(b[2],PATH "/shared","Shared",IPCBUS_REG_QUEUE,sharer,(void*)2);
	check(m[2]>=0&&ipcbus_method_owns(m[2])==0&&call_shared(caller,servers,3)==1,"one that waits is queued, and the owner serves");
	m[3]=ipcbus_create_method_ex(b[3],PATH "/shared","Shared",IPCBUS_REG_REPLACE,sharer,(void*)3);
	poll_all(servers,3);
	check(m[3]>=0&&name_lost[1]==1&&acquired[3]==1&&ipcbus_method_owns(m[1])==0&&call_shared(caller,servers,3)==3,
		"one that replaces takes it from an owner that allows it, who is told");
	ipcbus_close(m[3]);
	poll_all(servers,3);
	check(acquired[1]==2&&!acquired[2]&&call_shared(caller,servers,3)==1,"the one replaced, having asked to wait, is next");
	ipcbus_close(m[1]);
	poll_all(servers,3);
	check(acquired[2]==1&&call_shared(caller,servers,3)==2,"then the one queued first");
	errno=0;
	check(ipcbus_create_method_ex(b[3],PATH "/shared","Shared",IPCBUS_REG_REPLACE,sharer,(void*)3)<0&&errno==EEXIST,
		"an owner that does not allow it is not replaced");
	ipcbus_close(m[2]);
	check(call_shared(caller,servers,3)==-ENOENT,"and once all are gone, nobody serves it");
	for(unsigned i=1;i<4;i++)ipcbus_destroy(b[i]);
	ipcbus_destroy(caller);
}

/* ------------------------------------------------------ persistent properties */

static unsigned keep_hangups,keep_changes;

static void on_keep(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_HANGUP)keep_hangups++;
	if(msg->type==IPCBUS_MSG_CHANGED)keep_changes++;
}

// what List says of the owner of a name under PATH: its pid, -1 when it is not listed
static int64_t listed_owner(int bus,const char*name,int64_t*uid,int64_t*id){
	ipcbus_result res={0};
	int64_t pid=-1;
	if(!ipcbus_list(bus,PATH,&res)){
		ipcbus_view one=listed(res.value,name);
		if(one.at&&ipcbus_view_int(ipcbus_view_get(one,"pid"),&pid)){
			ipcbus_view_int(ipcbus_view_get(one,"uid"),uid);
			ipcbus_view_int(ipcbus_view_get(one,"bus"),id);
		}
	}
	ipcbus_result_release(bus,&res);
	return pid;
}

// whether a property is there, and holds want
static bool holds(int bus,const char*name,int64_t want){
	ipcbus_result res={0};
	int64_t i;
	bool good=!ipcbus_read_property(bus,PATH,name,&res)&&ipcbus_view_int(res.value,&i)&&i==want;
	ipcbus_result_release(bus,&res);
	return good;
}

static bool gone(int bus,const char*name){
	ipcbus_result res={0};
	errno=0;
	return ipcbus_read_property(bus,PATH,name,&res)<0&&errno==ENOENT;
}

// after the server that made Keep and KeepReviewed is gone
static void test_orphans(int bus,int watch){
	ipcbus_value*v;
	int64_t uid=-1,id=-1;
	int prop;
	for(int i=0;i<20;i++)ipcbus_poll(bus,5);
	check(!keep_hangups&&holds(bus,"Keep",1),"a persistent property outlives its owner, its watcher told nothing");
	check(listed_owner(bus,"Keep",&uid,&id)==0&&!uid&&!id,"the kernel owns it now");
	keep_changes=0;
	check(!write_int(bus,"Keep",5)&&poll_count(bus,&keep_changes,1,2000),"anyone still writes it, and its watcher hears it");
	errno=0;
	check(write_int(bus,"KeepReviewed",6)<0&&errno==ECONNRESET,"but nobody is left to review a write");
	v=ipcbus_value_int(999);
	prop=ipcbus_create_property(bus,PATH,"Keep",0,v,NULL,NULL);
	ipcbus_value_free(v);
	check(prop>=0&&read_int(bus,"Keep",5,getpid())&&listed_owner(bus,"Keep",&uid,&id)==getpid()&&(uint64_t)id==ipcbus_bus_id(bus),
		"making it again takes it over from the kernel, value and all");
	keep_hangups=0;
	ipcbus_close(prop);
	test_wait_while(!keep_hangups)ipcbus_poll(bus,100);
	check(keep_hangups==1&&gone(bus,"Keep"),"one taken over without the flag goes with its owner");
	// and the other one, taken over to be rid of it
	v=ipcbus_value_int(0);
	prop=ipcbus_create_property(bus,PATH,"KeepReviewed",IPCBUS_PROP_PERSISTENT,v,NULL,NULL);
	ipcbus_value_free(v);
	check(prop>=0&&!ipcbus_property_set_flags(prop,0),"clearing the flag of one taken over");
	ipcbus_close(prop);
	check(gone(bus,"KeepReviewed"),"rids the bus of it");
	ipcbus_close(watch);
}

/* ------------------------------------------------------------- activation */

#define ACT "/ktest/act"

// when Late, asked for, is to be started: a while after, for callers to come and go meanwhile
static bool late_pending;
static int late_channel=-1;

// starts Svc when asked, Late a while after, cannot start Broken, and leaves anything else unanswered
static void on_activate(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)ud;
	if(msg->type!=IPCBUS_MSG_ACTIVATE||!msg->name)return;
	if(!strcmp(msg->name,"Svc"))ipcbus_create_method(bus,ACT,"Svc",srv_echo,NULL);
	else if(!strcmp(msg->name,"Late")){
		late_pending=true;
		(void)ipcbus_send_channel(late_channel,NULL);
	}
	else if(!strcmp(msg->name,"Broken"))ipcbus_activation_failed(sub,msg->path,msg->name,ENOEXEC);
}

static int32_t release_late(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)call;(void)msg;(void)ud;
	if(!late_pending)return -ENOENT;
	if(ipcbus_create_method(bus,ACT,"Late",srv_echo,NULL)<0)return -errno;
	late_pending=false;
	return 0;
}

static int activator(void){
	int bus=new_bus();
	if(bus<0||ipcbus_activator(bus,ACT,on_activate,NULL)<0)return 1;
	if(ipcbus_create_method(bus,ACT,"ReleaseLate",release_late,NULL)<0)return 2;
	if((late_channel=ipcbus_create_channel(bus,ACT,"LatePending"))<0)return 2;
	if(ipcbus_create_channel(bus,ACT,"Ready")<0)return 2;
	for(;;){
		if(ipcbus_poll(bus,100)<0&&errno!=EINTR)return 3;
	}
}

#define ACT2 "/ktest/act2"

static int deaf_ready[2],deaf_hold[2],act2_method=-1;

static void on_deaf(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)msg;(void)ud;
}

// takes ACT2 to activate and never reads what it is asked, until it is killed
static int deaf_activator(void){
	int bus=new_bus();
	char c;
	if(bus<0||ipcbus_activator(bus,ACT2,on_deaf,NULL)<0)return 1;
	if(write(deaf_ready[1],"r",1)!=1)return 2;
	struct pollfd pending={.fd=bus,.events=POLLIN};
	int r;
	{
		test_wait _do_wait=test_wait_begin("do/while r<0&&errno==EINTR",__FILE__,__LINE__);
		do r=test_wait_poll(&pending,1,-1);while(((r<0&&errno==EINTR) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(r!=1||!(pending.revents&POLLIN)||write(deaf_ready[1],"a",1)!=1)return 3;
	return read(deaf_hold[0],&c,1)<0?3:0;
}

// The replacement must answer a call already queued for the deaf activator.
static int waits_for_act2(void){
	ipcbus_result res={.timeout_ms=TEST_WAIT_MS};
	ipcbus_value*v=ipcbus_value_string("again");
	int bus=new_bus();
	if(bus<0)return 1;
	if(ipcbus_call_method(bus,ACT2,"Svc",v,&res)||!is_string(res.value,"again"))return 2;
	return 0;
}

static void on_activate2(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_ACTIVATE&&msg->name&&!strcmp(msg->name,"Svc")&&act2_method<0)
		act2_method=ipcbus_create_method(bus,ACT2,"Svc",srv_echo,NULL);
}

/*
 * An activator asked that goes without answering, and another that takes
 * the prefix: the caller waiting is answered by the new one, rather than
 * waiting out its time for the one that went.
 */
static void test_activator_replaced(int bus){
	pid_t deaf,caller=-1;
	int act=-1,status=0,r=-1;
	char c;
	if(pipe(deaf_ready))return;
	if(pipe(deaf_hold)){
		close(deaf_ready[0]);
		close(deaf_ready[1]);
		check(false,"create independent activator readiness and hold pipes");
		return;
	}
	deaf=fork();
	if(!deaf){
		close(deaf_ready[0]);
		close(deaf_hold[1]);
		_exit(deaf_activator());
	}
	close(deaf_ready[1]);
	close(deaf_hold[0]);
	if(deaf<0||read(deaf_ready[0],&c,1)!=1){
		check(false,"an activator that never answers comes up");
		goto out;
	}
	if(!(caller=fork()))_exit(waits_for_act2());
	if(read(deaf_ready[0],&c,1)!=1||c!='a'){
		check(false,"the deaf activator has the pending activation");
		goto out;
	}
	kill(deaf,SIGKILL);
	waitpid(deaf,NULL,0);
	deaf=-1;
	check((act=ipcbus_activator(bus,ACT2,on_activate2,NULL))>=0,"another activator takes the prefix of one that went");
	test_wait_while(caller>0){
		ipcbus_poll(bus,50);
		if(waitpid(caller,&status,WNOHANG)==caller){
			caller=-1;
			r=WIFEXITED(status)?WEXITSTATUS(status):-1;
		}
	}
	if(r)printf("  the waiting caller failed at %d\n",r);
	check(!r,"and is asked for what a caller still waits for, which it is answered");
	out:
	if(caller>0){
		kill(caller,SIGKILL);
		waitpid(caller,NULL,0);
	}
	if(deaf>0){
		kill(deaf,SIGKILL);
		waitpid(deaf,NULL,0);
	}
	if(act>=0)ipcbus_close(act);
	if(act2_method>=0)ipcbus_close(act2_method);
	close(deaf_ready[0]);
	close(deaf_hold[1]);
}

static void on_late_pending(int bus,int sub,const ipcbus_message*msg,void*userdata){
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_EVENT)*(bool*)userdata=true;
}

// The activator announces the blocked call before its explicit release.
static int waits_for_late(void){
	int bus=new_bus();
	ipcbus_result result={.timeout_ms=TEST_WAIT_MS};
	if(bus<0)return 1;
	int r=ipcbus_call_method(bus,ACT,"Late",NULL,&result);
	if(!r)ipcbus_result_release(bus,&result);
	return r?2:0;
}

static void test_activation(int bus){
	ipcbus_result res={0};
	ipcbus_value*v;
	pid_t pid;
	int sub,status;
	bool up;
	ready=false;
	if((pid=fork())==0)_exit(activator());
	sub=ipcbus_subscribe(bus,ACT,"Ready",on_ready,NULL);
	up=pid>0&&sub>=0&&poll_until(bus,&ready,5000);
	check(up,"an activator comes up");
	if(!up)goto out;
	v=ipcbus_value_string("woken");
	check(!ipcbus_call_method(bus,ACT,"Svc",v,&res)&&is_string(res.value,"woken"),
		"a call to a method nobody serves has it started, and is answered");
	ipcbus_result_release(bus,&res);
	res=(ipcbus_result){0};
	check(!ipcbus_call_method(bus,ACT,"Svc",v,&res)&&is_string(res.value,"woken"),"and the next goes straight to it");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(v);
	errno=0;
	check(ipcbus_call_method(bus,ACT,"Broken",NULL,NULL)<0&&errno==ENOEXEC,"one that cannot be started fails with the activator's errno");
	res=(ipcbus_result){.timeout_ms=200};
	errno=0;
	check(ipcbus_call_method(bus,ACT,"Never",NULL,&res)<0&&errno==ETIMEDOUT,"one nobody starts times out");
	{
		struct ipcbus_call_args a={.path=(uintptr_t)ACT,.name=(uintptr_t)"Other",.flags=IPCBUS_CALL_NO_ACTIVATE};
		errno=0;
		check(ipcbus_sys_call(bus,&a)<0&&errno==ENOENT,"a call that will not have it started fails at once");
	}
	errno=0;
	check(ipcbus_call_method(bus,"/ktest/inactive","X",NULL,NULL)<0&&errno==ENOENT,"with no activator over a name it fails at once");
	errno=0;
	check(ipcbus_activator(bus,ACT,on_activate,NULL)<0&&errno==EEXIST,"a prefix has one activator");
	{
		bool pending=false;
		int notification=ipcbus_subscribe(bus,ACT,"LatePending",on_late_pending,&pending);
		pid_t waiter=fork();
		int r=-1;
		if(!waiter)_exit(waits_for_late());
		bool waiting=notification>=0&&waiter>0&&poll_until(bus,&pending,-1);
		if(notification>=0)ipcbus_close(notification);
		res=(ipcbus_result){.timeout_ms=50};
		errno=0;
		check(ipcbus_call_method(bus,ACT,"Late",NULL,&res)<0&&errno==ETIMEDOUT,"a caller in a hurry gives up on a method being started");
		res=(ipcbus_result){.timeout_ms=TEST_WAIT_MS};
		bool released=waiting&&!ipcbus_call_method(bus,ACT,"ReleaseLate",NULL,&res)&&!res.status;
		ipcbus_result_release(bus,&res);
		if(!released&&waiter>0)kill(waiter,SIGKILL);
		if(waiter>0&&waitpid(waiter,&status,0)==waiter&&WIFEXITED(status))r=WEXITSTATUS(status);
		if(r)printf("  the patient caller failed at %d\n",r);
		check(released&&!r,"and one that waits on is answered once it is up, not at the end of its own time");
	}
	test_activator_replaced(bus);
	out:
	if(pid>0){
		kill(pid,SIGKILL);
		waitpid(pid,&status,0);
	}
	if(sub>=0)ipcbus_close(sub);
}

/* ----------------------------------------------------------------- policy */

#define OWNED "/ktest/owned"
#define GROUPED "/ktest/grouped"

static unsigned seen_uid;

static void on_own(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT)seen_uid=msg->uid;
}

// a child of uid 1001, which owns nothing: 0 when every check held
static int as_stranger(void){
	int bus;
	if(setuid(1001))return 1;
	if((bus=new_bus())<0)return 2;
	if(ipcbus_create_channel(bus,OWNED "/x","Mine")>=0||errno!=EACCES)return 3;
	if(ipcbus_create_method(bus,OWNED,"Mine",srv_echo,NULL)>=0||errno!=EACCES)return 4;
	if(ipcbus_create_property(bus,OWNED,"Mine",0,NULL,NULL,NULL)>=0||errno!=EACCES)return 5;
	if(ipcbus_create_channel(bus,"/ktest/free","Mine")>=0||errno!=EACCES)return 6;
	if(ipcbus_monitor(bus,"/",on_own,NULL)>=0||errno!=EACCES)return 7;
	if(ipcbus_set_policy(bus,"/ktest/free",1001,-1)>=0||errno!=EPERM)return 8;
	// what would outlive it, kept by the kernel for good, is not a stranger's to leave
	if(ipcbus_create_property(bus,"/ktest/free","Kept",IPCBUS_PROP_PERSISTENT,NULL,NULL,NULL)>=0||errno!=EACCES)return 9;
	// neither with no rule over the path, nor with one that gives it to another
	if(ipcbus_ensure_policy(bus,"/ktest/free",1001,-1)>=0||errno!=EPERM)return 10;
	if(ipcbus_ensure_policy(bus,OWNED,1001,-1)>=0||errno!=EPERM)return 11;
	ipcbus_destroy(bus);
	return 0;
}

// a child of uid 1000, which owns OWNED: its names, its monitor, its uid on what it sends
static int as_owner(void){
	ipcbus_value*v;
	int bus,ch;
	if(setuid(1000))return 1;
	if((bus=new_bus())<0)return 2;
	if((ch=ipcbus_create_channel(bus,OWNED "/x","Mine"))<0)return 3;
	if(ipcbus_monitor(bus,OWNED,on_own,NULL)<0)return 4;
	if(ipcbus_monitor(bus,"/",on_own,NULL)>=0||errno!=EACCES)return 5;
	if(ipcbus_subscribe(bus,OWNED "/x","Mine",on_own,NULL)<0)return 6;
	v=ipcbus_value_int(1);
	ipcbus_send_channel(ch,v);
	ipcbus_value_free(v);
	test_wait_while(!seen_uid)ipcbus_poll(bus,100);
	if(seen_uid!=1000)return 7;
	if(ipcbus_ensure_policy(bus,OWNED,1000,-1)||ipcbus_ensure_policy(bus,OWNED "/x",1000,-1))return 8;
	// a sibling that only starts the same is not under it, and a group is not no group
	if(ipcbus_ensure_policy(bus,OWNED "x",1000,-1)>=0||errno!=EPERM)return 9;
	if(ipcbus_ensure_policy(bus,OWNED,1000,50)>=0||errno!=EPERM)return 10;
	ipcbus_destroy(bus);
	return 0;
}

// a child in group 50, which GROUPED is given to
static int as_member(void){
	gid_t groups[1]={50};
	int bus;
	if(setgroups(1,groups)||setuid(1002))return 1;
	if((bus=new_bus())<0)return 2;
	if(ipcbus_create_channel(bus,GROUPED,"Ours")<0)return 3;
	ipcbus_destroy(bus);
	return 0;
}

#define QUEUED "/ktest/queued"

static int queue_to_child[2],queue_from_child[2],queue_holder=-1;

// uid 1001 waits in line for a name, then is not handed it once a rule gives its path to another
static int as_queued(void){
	int bus,m;
	char c;
	close(queue_to_child[1]);
	close(queue_from_child[0]);
	// the holder's descriptor came along with the fork, and would keep it from ever letting go
	close(queue_holder);
	if(setuid(1001))return 1;
	if((bus=new_bus())<0)return 2;
	if((m=ipcbus_create_method_ex(bus,QUEUED,"Q",IPCBUS_REG_QUEUE,srv_echo,NULL))<0)return 3;
	if(ipcbus_method_owns(m)!=0)return 4;
	if(write(queue_from_child[1],"q",1)!=1||read(queue_to_child[0],&c,1)!=1)return 5;
	return ipcbus_method_owns(m)==0?0:6;
}

static void test_policy_queue(int bus){
	int holder=ipcbus_create_method(bus,QUEUED,"Q",srv_echo,NULL),status=0,r=-1;
	pid_t pid;
	char c;
	bool ready=holder>=0&&!ipcbus_set_policy(bus,QUEUED,1001,-1)&&!pipe(queue_to_child)&&!pipe(queue_from_child);
	check(ready,"a name held, with one to wait in line for it");
	if(!ready)return;
	queue_holder=holder;
	if(!(pid=fork()))_exit(as_queued());
	close(queue_to_child[0]);
	close(queue_from_child[1]);
	if(pid>0&&read(queue_from_child[0],&c,1)==1){
		check(!ipcbus_set_policy(bus,QUEUED,1000,-1),"root gives a path to one user while another waits in line there");
		ipcbus_close(holder);
		holder=-1;
		(void)!write(queue_to_child[1],"g",1);
	}
	close(queue_to_child[1]);
	close(queue_from_child[0]);
	if(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status))r=WEXITSTATUS(status);
	if(r)printf("  the one in line failed at %d\n",r);
	check(!r,"the name its holder lets go is not handed to the one the rule no longer lets have it");
	if(holder>=0)ipcbus_close(holder);
	(void)ipcbus_remove_policy(bus,QUEUED);
}

static int run_as(int(*fn)(void)){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(fn());
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void test_default_modes(int bus){
	const char*path="/ktest/default-mode";
	int method,channel,property;
	mode_t mode;

	method=ipcbus_create_method(bus,path,"Act",srv_echo,NULL);
	channel=ipcbus_create_channel(bus,path,"Events");
	property=ipcbus_create_property(bus,path,"State",0,NULL,NULL,NULL);
	check(method>=0&&!ipcbus_get_perm(method,NULL,NULL,&mode,NULL,NULL)&&mode==0700,
		"a method defaults to owner-only execution");
	check(channel>=0&&!ipcbus_get_perm(channel,NULL,NULL,&mode,NULL,NULL)&&mode==0444,
		"a channel defaults to read-only events");
	check(property>=0&&!ipcbus_get_perm(property,NULL,NULL,&mode,NULL,NULL)&&mode==0444,
		"a property defaults to read-only state");
	if(method>=0)ipcbus_close(method);
	if(channel>=0)ipcbus_close(channel);
	if(property>=0)ipcbus_close(property);
}

static void test_policy(int bus){
	ipcbus_result res={0};
	int r;
	check(!ipcbus_set_policy(bus,OWNED,1000,-1)&&!ipcbus_set_policy(bus,GROUPED,0,50),"root gives prefixes to a user and a group");
	check(!ipcbus_call_method(bus,"/kernel/ipcbus","Policy",NULL,&res)&&res.status>=2,"the rules are listed");
	ipcbus_result_release(bus,&res);
	r=run_as(as_stranger);
	if(r)printf("  stranger failed at %d\n",r);
	check(!r,"others cannot make names under a prefix given away, monitor what is not theirs, or set rules");
	r=run_as(as_owner);
	if(r)printf("  owner failed at %d\n",r);
	check(!r,"the user given a prefix makes names and monitors there, and its messages carry its uid");
	r=run_as(as_member);
	if(r)printf("  member failed at %d\n",r);
	check(!r,"a member of the group a prefix is given to makes names there");
	check(!ipcbus_remove_policy(bus,OWNED)&&!ipcbus_remove_policy(bus,GROUPED),"root takes them back");
	errno=0;
	check(ipcbus_remove_policy(bus,OWNED)<0&&errno==ENOENT,"a rule that is gone cannot be taken back again");
}

static void test_policy_reply_bounded(int bus){
	char prefix[64];
	unsigned made=0;
	bool ok=true;
	for(unsigned index=0;index<1024;index++){
		snprintf(prefix,sizeof(prefix),"/ktest/policy-reply/%u",index);
		if(ipcbus_set_policy(bus,prefix,1000,-1)<0){
			ok=false;
			break;
		}
		made++;
	}
	for(unsigned index=0;index<made;index++){
		snprintf(prefix,sizeof(prefix),"/ktest/policy-reply/%u",index);
		(void)ipcbus_remove_policy(bus,prefix);
	}
	check(ok&&made==1024,"policy updates stay bounded as the rule table grows");
}

/* -------------------------------------------------------- what review found */

static unsigned dropped_calls;

static int32_t srv_dropped(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	dropped_calls++;
	return 0;
}

// one way calls its method never read go with it, rather than naming what is gone
static void test_oneway_dropped(void){
	int server=new_bus(),client=new_bus(),m;
	bool sent=true;
	m=server>=0?ipcbus_create_method(server,PATH "/drop","Drop",srv_dropped,NULL):-1;
	for(int i=0;i<5&&m>=0;i++)sent=sent&&!ipcbus_call_method_oneway(client,PATH "/drop","Drop",NULL);
	check(m>=0&&sent,"one way calls wait in a method's queue");
	ipcbus_close(m);
	check(ipcbus_poll(server,0)==0&&!dropped_calls,"and go with the method closed before they are read");
	ipcbus_destroy(client);
	ipcbus_destroy(server);
}

static int recv_abandon_server(int ready_fd){
	int bus=new_bus(),method;
	if(bus<0||(method=ipcbus_create_method(bus,PATH "/recv-race","Race",
		srv_silent,NULL))<0)return 1;
	if(write(ready_fd,"r",1)!=1)return 2;
	for(unsigned i=0;i<2000;i++)if(ipcbus_poll(bus,1)<0&&errno!=EINTR)return 3;
	ipcbus_close(method);
	ipcbus_destroy(bus);
	return 0;
}

static void on_nothing(int bus,int sub,const ipcbus_message*msg,void*ud);

static void test_recv_abandon_race(void){
	int ready_pipe[2],client=-1,status=0;
	pid_t server;
	char ready;
	bool good=false;
	if(pipe(ready_pipe)||(server=fork())<0){
		check(false,"prepare concurrent queued receive abandonment");
		return;
	}
	if(!server){
		close(ready_pipe[0]);
		_exit(recv_abandon_server(ready_pipe[1]));
	}
	close(ready_pipe[1]);
	if(read(ready_pipe[0],&ready,1)==1&&(client=new_bus())>=0){
		for(unsigned i=0;i<256;i++)
			(void)ipcbus_call_method_async(client,PATH "/recv-race","Race",
				NULL,0,on_done,NULL);
		ipcbus_destroy(client);
		client=-1;
	}
	if(client>=0)ipcbus_destroy(client);
	close(ready_pipe[0]);
	if(waitpid(server,&status,0)==server&&WIFEXITED(status))good=!WEXITSTATUS(status);
	check(good,"concurrent caller abandonment cannot free a descriptor being rechecked");
}

static int close_after_yield(int fd,int wait_fd,int done_fd){
	char ready;
	if(read(wait_fd,&ready,1)!=1)return 1;
	for(unsigned i=0;i<10000;i++)sched_yield();
	close(fd);
	if(write(done_fd,"d",1)!=1)return 1;
	close(done_fd);
	return 0;
}

static bool run_object_lifetime_once(bool monitor){
	int server=-1,caller=-1,method=-1,watch=-1,go[2]={-1,-1},done[2]={-1,-1},
		replacements[32],nreplacements=0,status=0;
	pid_t closer=-1;
	bool good=false;
	memset(replacements,-1,sizeof(replacements));
	if((server=new_bus())<0||(caller=new_bus())<0||
		(method=ipcbus_create_method(server,PATH "/uaf","Uaf",srv_silent,NULL))<0||
		((watch=monitor?ipcbus_monitor(caller,PATH,on_nothing,NULL):method)<0)||
		pipe(go)||pipe(done)||(closer=fork())<0)goto out;
	for(unsigned i=0;i<512;i++)
		if(ipcbus_call_method_oneway(caller,PATH "/uaf","Uaf",NULL))break;
	if(!closer){
		close(go[1]);close(done[0]);
		_exit(close_after_yield(watch,go[0],done[1]));
	}
	close(go[0]);close(done[1]);
	ipcbus_close(watch);
	if(!monitor)method=-1;
	watch=-1;
	if(write(go[1],"x",1)!=1)goto out;
	{
		char closed;
		if(read(done[0],&closed,1)!=1)goto out;
	}
	if(monitor)while(nreplacements<ARRAY_SIZE(replacements)&&
		(replacements[nreplacements]=ipcbus_monitor(caller,PATH,on_nothing,NULL))>=0)
		nreplacements++;
	for(unsigned i=0;i<4000;i++){
		if(ipcbus_poll(server,0)<0&&errno!=EINTR)break;
		if(monitor&&ipcbus_poll(caller,0)<0&&errno!=EINTR)break;
	}
	good=waitpid(closer,&status,0)==closer&&WIFEXITED(status)&&!WEXITSTATUS(status);
	closer=-1;
out:
	if(closer>0){kill(closer,SIGKILL);waitpid(closer,&status,0);}
	if(go[0]>=0)close(go[0]);
	if(go[1]>=0)close(go[1]);
	if(done[0]>=0)close(done[0]);
	if(done[1]>=0)close(done[1]);
	for(int i=0;i<nreplacements;i++)if(replacements[i]>=0)ipcbus_close(replacements[i]);
	if(watch>=0)ipcbus_close(watch);
	if(method>=0&&method!=watch)ipcbus_close(method);
	if(caller>=0)ipcbus_destroy(caller);
	if(server>=0)ipcbus_destroy(server);
	return good;
}

static bool run_object_lifetime_race(bool monitor){
	for(unsigned i=0;i<64;i++)if(!run_object_lifetime_once(monitor))return false;
	return true;
}

static void test_object_lifetime_race(void){
	check(run_object_lifetime_race(false),
		"a one-way call keeps its method alive while recv checks it");
	check(run_object_lifetime_race(true),
		"a monitored call keeps its subscription alive while recv checks it");
}

#define OUTER "/ktest/outer"
#define INNER OUTER "/inner"

static int ready_pipe[2];
static unsigned outer_seen,inner_seen,private_seen,outer_unmarked;

static void on_outer(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type!=IPCBUS_MSG_EVENT||!msg->name)return;
	if(!(msg->flags&IPCBUS_MSGF_MONITOR))outer_unmarked++;
	if(!strcmp(msg->name,"Open"))outer_seen++;
	if(!strcmp(msg->name,"Secret"))inner_seen++;
	if(!strcmp(msg->name,"Private"))private_seen++;
}

// uid 1000, given OUTER but not INNER within it, monitors OUTER: 0 when it sees only its own that it may read
static int as_outer_monitor(void){
	int bus;
	if(setuid(1000))return 1;
	if((bus=new_bus())<0)return 2;
	if(ipcbus_monitor(bus,OUTER,on_outer,NULL)<0)return 3;
	if(write(ready_pipe[1],"r",1)!=1)return 4;
	for(unsigned i=0;i<50&&!outer_seen;i++)ipcbus_poll(bus,100);
	test_wait_while(ipcbus_poll(bus,0)>0);
	if(!outer_seen)return 5;
	if(inner_seen)return 6;
	if(outer_unmarked)return 7;
	if(private_seen)return 8;
	ipcbus_destroy(bus);
	return 0;
}

static void test_monitor_delegated(int bus){
	int open,secret,private,status=0;
	char c;
	pid_t pid;
	ipcbus_value*v=ipcbus_value_int(1);
	outer_seen=inner_seen=private_seen=outer_unmarked=0;
	check(!ipcbus_set_policy(bus,OUTER,1000,-1)&&!ipcbus_set_policy(bus,INNER,1003,-1),"a prefix is given away, and a part of it to someone else");
	open=ipcbus_create_channel(bus,OUTER,"Open");
	secret=ipcbus_create_channel(bus,INNER,"Secret");
	private=ipcbus_create_channel(bus,OUTER,"Private");
	check(private>=0&&!ipcbus_chmod(private,0700),"an object under the prefix is kept from its user");
	if(pipe(ready_pipe))ready_pipe[0]=ready_pipe[1]=-1;
	if(!(pid=fork()))_exit(as_outer_monitor());
	if(read(ready_pipe[0],&c,1)==1){
		ipcbus_send_channel(secret,v);
		ipcbus_send_channel(private,v);
		ipcbus_send_channel(open,v);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))status=-1;
	else status=WEXITSTATUS(status);
	if(status)printf("  the outer monitor failed at %d\n",status);
	check(!status,"monitoring the prefix shows what is its own, not the part given to another");
	ipcbus_value_free(v);
	close(ready_pipe[0]);
	close(ready_pipe[1]);
	ipcbus_close(open);
	ipcbus_close(secret);
	ipcbus_close(private);
	ipcbus_remove_policy(bus,INNER);
	ipcbus_remove_policy(bus,OUTER);
}

#define FOLD PATH "/fold"

static volatile bool called_back;
static bool answer_first_done;
static int answer_first_error;

static int32_t srv_back(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus;(void)call;(void)msg;(void)ud;
	called_back=true;
	return 0;
}

// answers, then calls the caller back, which can only answer once it has the answer
static int32_t srv_answer_first(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)msg;(void)ud;
	answer_first_error=ipcbus_reply(call,7,NULL);
	if(!answer_first_error&&ipcbus_call_method(bus,FOLD,"Back",NULL,NULL)<0)
		answer_first_error=errno;
	answer_first_done=true;
	return 0;
}

static int answer_first_server(int signal){
	int bus=new_bus();
	if(bus<0||ipcbus_create_method(bus,FOLD "/server","First",srv_answer_first,NULL)<0)return 1;
	if(write(signal,"r",1)!=1)return 2;
	test_wait_while(!answer_first_done)if(ipcbus_poll(bus,100)<0&&errno!=EINTR)return 3;
	return write(signal,&answer_first_error,sizeof(answer_first_error))==sizeof(answer_first_error)?0:4;
}

static void test_answer_first(int bus){
	ipcbus_result res={0};
	int back=ipcbus_create_method(bus,FOLD,"Back",srv_back,NULL),r=-1;
	int signal[2],error=-1;
	char ready;
	bool delivered=false;
	if(pipe(signal)){check(false,"create reply ordering readiness pipe");ipcbus_close(back);return;}
	called_back=false;
	pid_t pid=fork();
	if(!pid){close(signal[0]);_exit(answer_first_server(signal[1]));}
	close(signal[1]);
	if(pid>0&&read(signal[0],&ready,1)==1)
		r=ipcbus_call_method(bus,FOLD "/server","First",NULL,&res);
	if(r)printf("  the first call failed: %s\n",strerror(errno));
	check(back>=0&&!r&&res.status==7,"an answer given before the callback calls back");
	ipcbus_result_release(bus,&res);
	test_wait_while(!r){
		struct pollfd pending[]={{.fd=bus,.events=POLLIN},{.fd=signal[0],.events=POLLIN}};
		int n=test_wait_poll(pending,2,-1);
		if(n<0){if(errno==EINTR)continue;break;}
		if(pending[0].revents&&ipcbus_poll(bus,0)<0&&errno!=EINTR)break;
		if(pending[1].revents){
			delivered=read(signal[0],&error,sizeof(error))==sizeof(error)&&!error;
			break;
		}
	}
	check(called_back&&delivered,"the reply arrives before the callback can complete successfully");
	if(pid>0){if(!delivered)kill(pid,SIGKILL);test_waitpid(pid,NULL,0);}
	close(signal[0]);
	ipcbus_close(back);
}

static void on_nothing(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)msg;(void)ud;
}

static int hoard_ready[2],hoard_hold[2];

// uid 1001 queues descriptors to itself and never reads them, until told to go
static int as_fd_hoarder(void){
	static const char keys[]="abcdefgh";
	ipcbus_value*v=ipcbus_value_map();
	int bus,ch,p[2];
	char c;
	if(setuid(1001))return 1;
	if((bus=ipcbus_create_ex(IPCBUS_CLOEXEC,1u<<20))<0)return 2;
	if((ch=ipcbus_create_channel(bus,"/ktest/hoard","Fds"))<0||pipe(p))return 3;
	for(int i=0;i<3;i++)if(ipcbus_subscribe(bus,"/ktest/hoard","Fds",on_nothing,NULL)<0)return 4;
	for(int i=0;i<8;i++){
		char key[2]={keys[i],0};
		ipcbus_value_set(v,key,ipcbus_value_fd(p[0]));
	}
	// 24 a send, far past what one user may have waiting
	for(int i=0;i<256;i++)(void)ipcbus_send_channel(ch,v);
	if(write(hoard_ready[1],"r",1)!=1)return 5;
	if(read(hoard_hold[0],&c,1)<0)return 6;
	return 0;
}

static volatile bool fd_arrived;

static void on_fd(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT&&!(msg->flags&IPCBUS_MSGF_FDS_TRUNC)&&ipcbus_view_fd(ipcbus_view_get(msg->value,"fd"))>=0)fd_arrived=true;
}

// uid 1002 passes a descriptor to itself all the same
static int as_fd_passer(void){
	int bus,ch,p[2];
	ipcbus_value*v;
	if(setuid(1002))return 1;
	if((bus=new_bus())<0||pipe(p))return 2;
	if((ch=ipcbus_create_channel(bus,"/ktest/pass","Fd"))<0)return 3;
	if(ipcbus_subscribe(bus,"/ktest/pass","Fd",on_fd,NULL)<0)return 4;
	v=map_of("fd",ipcbus_value_fd(p[0]));
	if(ipcbus_send_channel(ch,v))return 5;
	if(!poll_until(bus,&fd_arrived,2000))return 6;
	return 0;
}

static int64_t listed_under(int bus,const char*prefix){
	ipcbus_value*args=map_of("prefix",ipcbus_value_string(prefix));
	ipcbus_result res={0};
	int64_t n=-1;
	if(!ipcbus_call_method(bus,"/bus","List",args,&res))n=res.status;
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	return n;
}

// a path's names are found under it, deep or not, and the table is as it was once they go
static void test_name_tree(int bus){
	static const char*const paths[]={PATH "/tree/a",PATH "/tree/a/b",PATH "/tree/a/b/c",PATH "/tree/z"};
	int ch[4];
	for(int i=0;i<4;i++)ch[i]=ipcbus_create_channel(bus,paths[i],"Leaf");
	check(ch[0]>=0&&ch[1]>=0&&ch[2]>=0&&ch[3]>=0,"names at paths within each other");
	check(listed_under(bus,PATH "/tree/a")==3&&listed_under(bus,PATH "/tree")==4&&listed_under(bus,PATH "/tree/a/b/c")==1,
		"are listed under each path above them, and nothing beside");
	check(listed_under(bus,PATH "/tree/nowhere")==0,"and nothing under a path nothing is at");
	for(int i=0;i<4;i++)ipcbus_close(ch[i]);
	check(listed_under(bus,PATH "/tree")==0,"gone, they leave the table as it was");
}

// one object described as deep as a value may be does not make the list fail
static void test_deep_description(int bus){
	ipcbus_result res={0};
	ipcbus_writer w;
	int ch=ipcbus_create_channel(bus,PATH "/deep","Deep"),r;
	ipcbus_writer_init(&w,NULL,0);
	for(int i=0;i<IPCBUS_VALUE_DEPTH-1;i++)ipcbus_write_array_begin(&w);
	for(int i=0;i<IPCBUS_VALUE_DEPTH-1;i++)ipcbus_write_array_end(&w);
	r=ch>=0?ipcbus_describe_writer(ch,&w):-1;
	ipcbus_writer_fini(&w);
	check(!r,"a channel describes itself sixty-three arrays deep");
	ipcbus_value*args=map_of("prefix",ipcbus_value_string(PATH "/deep"));
	check(!ipcbus_call_method(bus,"/bus","List",args,&res)&&res.status==1,"and is listed all the same");
	ipcbus_result_release(bus,&res);
	ipcbus_value_free(args);
	ipcbus_close(ch);
}

static void test_fd_quota(int bus){
	ipcbus_result res={0};
	int64_t files=-1;
	pid_t hoarder;
	char c;
	int r;
	if(pipe(hoard_ready)||pipe(hoard_hold))return;
	if(!(hoarder=fork()))_exit(as_fd_hoarder());
	r=read(hoard_ready[0],&c,1)==1?0:-1;
	if(!r&&!ipcbus_call_method(bus,"/kernel/ipcbus","Stats",NULL,&res))
		ipcbus_view_int(ipcbus_view_get(res.value,"files"),&files);
	ipcbus_result_release(bus,&res);
	if(files<0||files>4096)printf("  %lld descriptors in flight\n",(long long)files);
	check(!r&&files>=0&&files<=4096,"one user that never reads holds no more descriptors in queues than its share");
	r=run_as(as_fd_passer);
	if(r)printf("  the other user failed at %d\n",r);
	check(!r,"and another user still passes descriptors meanwhile");
	if(write(hoard_hold[1],"g",1)!=1)kill(hoarder,SIGKILL);
	waitpid(hoarder,NULL,0);
	for(int i=0;i<2;i++){
		close(hoard_ready[i]);
		close(hoard_hold[i]);
	}
}

/* ------------------------------------------------------------ name quota */

#define QUOTA "/ktest/quota"
#define QUOTA_FILLER 1101
#define QUOTA_HOLDER 1102
// as many names as one user may hold
#define QUOTA_NAMES 65536U

static int quota_to_filler[2],quota_from_filler[2],quota_to_holder[2],quota_from_holder[2];

static bool quota_wait(int fd){
	char c;
	return read(fd,&c,1)==1;
}

static bool quota_tell(int fd){
	return write(fd,"g",1)==1;
}

static int quota_prop(int bus,unsigned i,uint32_t flags){
	char name[16];
	ipcbus_value*v=ipcbus_value_int(i);
	int prop;
	snprintf(name,sizeof(name),"p%u",i);
	prop=ipcbus_create_property(bus,QUOTA,name,flags,v,NULL,NULL);
	ipcbus_value_free(v);
	return prop;
}

/*
 * Holds every name it may, its properties left behind and a channel, then
 * lets the channel go while another user still subscribes to it: the name
 * stays, but no longer counts against it.
 */
// the ends of the pipes nobody here uses closed, so that one gone is read as gone
static void quota_keep(int keep_read,int keep_write){
	int*all[]={quota_to_filler,quota_from_filler,quota_to_holder,quota_from_holder};
	for(size_t i=0;i<sizeof(all)/sizeof(*all);i++)for(int end=0;end<2;end++){
		int fd=all[i][end];
		if(fd>=0&&fd!=keep_read&&fd!=keep_write){
			close(fd);
			all[i][end]=-1;
		}
	}
}

static int as_quota_filler(void){
	int bus,ch,prop,r=0;
	unsigned made=0;
	quota_keep(quota_to_filler[0],quota_from_filler[1]);
	if(setgroups(0,NULL)||setresgid(QUOTA_FILLER,QUOTA_FILLER,QUOTA_FILLER)||setresuid(QUOTA_FILLER,QUOTA_FILLER,QUOTA_FILLER))return 1;
	if((bus=new_bus())<0)return 2;
	for(;made<QUOTA_NAMES-1;made++){
		if((prop=quota_prop(bus,made,IPCBUS_PROP_PERSISTENT))<0)break;
		ipcbus_close(prop);
	}
	if(made<QUOTA_NAMES-1){
		fprintf(stderr,"  %u names made, then: %s\n",made,strerror(errno));
		r=3;
	}
	else if((ch=ipcbus_create_channel(bus,QUOTA,"Shared"))<0)r=4;
	else{
		errno=0;
		if(quota_prop(bus,made,0)>=0||errno!=EDQUOT)r=5;
		else if(!quota_tell(quota_from_filler[1])||!quota_wait(quota_to_filler[0]))r=6;
		else{
			ipcbus_close(ch);
			if((prop=quota_prop(bus,made,0))<0)r=7;
			else ipcbus_close(prop);
		}
	}
	// each taken over without the flag goes with it
	for(unsigned i=0;i<made;i++)if((prop=quota_prop(bus,i,0))>=0)ipcbus_close(prop);
	ipcbus_destroy(bus);
	return r;
}

static int as_quota_holder(void){
	int bus,sub;
	quota_keep(quota_to_holder[0],quota_from_holder[1]);
	if(setgroups(0,NULL)||setresgid(QUOTA_HOLDER,QUOTA_HOLDER,QUOTA_HOLDER)||setresuid(QUOTA_HOLDER,QUOTA_HOLDER,QUOTA_HOLDER))return 1;
	if((bus=new_bus())<0)return 2;
	if((sub=ipcbus_subscribe(bus,QUOTA,"Shared",on_nothing,NULL))<0)return 3;
	if(!quota_tell(quota_from_holder[1])||!quota_wait(quota_to_holder[0]))return 4;
	ipcbus_close(sub);
	ipcbus_destroy(bus);
	return 0;
}

static int quota_reap(pid_t pid){
	int status=0;
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// a name counts against each user holding it, not whoever made it first
static void test_name_quota(int bus){
	pid_t filler,holder=-1;
	int rf,rh=0;
	if(pipe(quota_to_filler)||pipe(quota_from_filler)||pipe(quota_to_holder)||pipe(quota_from_holder))return;
	// what outlives its process is only made where the user was given the path
	check(!ipcbus_set_policy(bus,QUOTA,QUOTA_FILLER,-1),"root gives the filler a path to leave names in");
	if(!(filler=fork()))_exit(as_quota_filler());
	// the child's ends are the child's: here they would keep a pipe open after it went
	close(quota_to_filler[0]);
	close(quota_from_filler[1]);
	quota_to_filler[0]=quota_from_filler[1]=-1;
	// once the filler holds all it may, the holder subscribes to its channel, which the filler then lets go
	if(filler>0&&quota_wait(quota_from_filler[0])&&(holder=fork())==0)_exit(as_quota_holder());
	close(quota_to_holder[0]);
	close(quota_from_holder[1]);
	quota_to_holder[0]=quota_from_holder[1]=-1;
	if(holder>0&&quota_wait(quota_from_holder[0]))(void)quota_tell(quota_to_filler[1]);
	else if(filler>0)kill(filler,SIGKILL);
	rf=quota_reap(filler);
	if(holder>0){
		(void)quota_tell(quota_to_holder[1]);
		rh=quota_reap(holder);
	}
	if(rf||rh)printf("  the filler failed at %d, the holder at %d\n",rf,rh);
	check(!rf&&!rh,"a user holds 65536 names, and one let go is its again though another user still keeps it");
	check(listed_under(bus,QUOTA)==0,"and all of them are gone after");
	(void)ipcbus_remove_policy(bus,QUOTA);
	quota_keep(-1,-1);
}

/* ------------------------------------------------------------ permissions */

#define PERM "/ktest/perm"
#define STRANGER 1003

static unsigned perm_events,perm_changes;
static volatile bool perm_done;
static int32_t perm_status;

static void on_perm_event(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT)perm_events++;
	if(msg->type==IPCBUS_MSG_CHANGED)perm_changes++;
}

static void on_perm_done(int bus,int async,const ipcbus_message*msg,void*ud){
	(void)bus;(void)async;(void)ud;
	perm_status=msg->error?-msg->error:msg->status;
	perm_done=true;
}

// an access control list: the owner rwx, STRANGER and group 60 may call, nobody else
static size_t shared_acl(void*buf){
	static const struct posix_acl_xattr_entry ent[]={
		{ACL_USER_OBJ,7,ACL_UNDEFINED_ID},
		{ACL_USER,ACL_EXECUTE,STRANGER},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_GROUP,ACL_EXECUTE,60},
		{ACL_MASK,ACL_EXECUTE,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	struct posix_acl_xattr_header h={POSIX_ACL_XATTR_VERSION};
	memcpy(buf,&h,sizeof(h));
	memcpy((uint8_t*)buf+sizeof(h),ent,sizeof(ent));
	return posix_acl_xattr_size(ARRAY_SIZE(ent));
}

// whether res, a MAP of properties, has name
static bool has_key(const ipcbus_result*res,const char*name){
	return ipcbus_view_get(res->value,name).at!=NULL;
}

static int send_int(int ch,int64_t i){
	ipcbus_value*v=ipcbus_value_int(i);
	int r=ipcbus_send_channel(ch,v);
	ipcbus_value_free(v);
	return r;
}

static void poll_for(int bus,int timeout_ms){
	for(uint64_t end=ms()+(uint64_t)timeout_ms;ms()<end;)ipcbus_poll(bus,10);
}

/* The parent keeps serving with the credentials that mapped the server pool. */
static int perm_stranger(int locked,int shared,ipcbus_value*v){
	ipcbus_result res={0};
	int cli,mine;
	if(setgroups(0,NULL)||setresgid(STRANGER,STRANGER,STRANGER)||
		setresuid(STRANGER,STRANGER,STRANGER))return 11;
	if((cli=new_bus())<0)return 12;
	if(ipcbus_call_method(cli,PERM,"Locked",NULL,&res)>=0||errno!=EACCES)return 12;
	if(ipcbus_call_method_async(cli,PERM,"Locked",NULL,0,on_perm_done,NULL)>=0||errno!=EACCES)return 13;
	perm_done=false;
	perm_status=0;
	if(ipcbus_call_method_async(cli,PERM,"Shared",v,0,on_perm_done,NULL)<0)return 14;
	test_wait_while(!perm_done){
		ipcbus_poll(cli,5);
	}
	if(!perm_done||perm_status<0)return 15;
	if(ipcbus_subscribe(cli,PERM,"Secret",on_perm_event,NULL)>=0||errno!=EACCES)return 16;
	if(ipcbus_read_property(cli,PERM,"Value",&res))return 17;
	ipcbus_result_release(cli,&res);
	if(ipcbus_write_property(cli,PERM,"Value",v)>=0||errno!=EACCES)return 18;
	if(ipcbus_read_property(cli,PERM,"Hidden",&res)>=0||errno!=EACCES)return 19;
	if(ipcbus_watch_property(cli,PERM,"Hidden",on_perm_event,NULL)>=0||errno!=EACCES)return 20;
	if(ipcbus_read_properties(cli,PERM,&res)||!has_key(&res,"Value")||has_key(&res,"Hidden"))return 21;
	ipcbus_result_release(cli,&res);
	if(ipcbus_chmod(locked,0777)>=0||errno!=EPERM)return 22;
	if(ipcbus_set_acl(shared,NULL,0)>=0||errno!=EPERM)return 23;

	// what is its own: a subscriber by name and one by prefix get each event, until it may not read
	if((mine=ipcbus_create_channel(cli,PERM "/mine","Ch"))<0)return 24;
	if(ipcbus_subscribe(cli,PERM "/mine","Ch",on_perm_event,NULL)<0)return 25;
	if(ipcbus_subscribe_prefix(cli,PERM "/mine",on_perm_event,NULL)<0)return 26;
	if(send_int(mine,1)||!poll_count(cli,&perm_events,2,2000))return 27;
	if(ipcbus_chmod(mine,0200))return 28;
	if(send_int(mine,2))return 29;
	poll_for(cli,100);
	if(perm_events!=2)return 30;
	if(ipcbus_subscribe(cli,PERM "/mine","Ch",on_perm_event,NULL)>=0||errno!=EACCES)return 31;
	if(ipcbus_chown(mine,0,(gid_t)-1)>=0||errno!=EPERM)return 32;
	if(ipcbus_chown(mine,(uid_t)-1,0)>=0||errno!=EPERM)return 33;
	if(ipcbus_chown(mine,STRANGER,STRANGER))return 34;
	// and a property it watches, until it may not read it
	ipcbus_set_mode(cli,0600);
	if((mine=ipcbus_create_property(cli,PERM "/mine","Prop",0,v,NULL,NULL))<0)return 35;
	if(ipcbus_watch_property(cli,PERM "/mine","Prop",on_perm_event,NULL)<0)return 36;
	if(!poll_count(cli,&perm_changes,1,2000))return 37;
	if(ipcbus_chmod(mine,0200)||ipcbus_property_set(mine,v))return 38;
	poll_for(cli,100);
	if(perm_changes!=1)return 39;
	ipcbus_value_free(v);
	ipcbus_destroy(cli);
	return 0;
}

/*
 * A child uses root-owned objects as STRANGER while the parent polls their
 * server bus, whose pool mapping must retain the credentials that made it.
 */
static int perm_child(void){
	uint8_t acl[256],back[256];
	size_t len=sizeof(back);
	ipcbus_result res={0};
	ipcbus_value*v;
	int srv,locked,shared,secret,status=0;
	mode_t mode=0;
	uid_t uid=1;
	pid_t child;
	if((srv=new_bus())<0)return 1;
	ipcbus_set_mode(srv,0700);
	locked=ipcbus_create_method(srv,PERM,"Locked",srv_echo,NULL);
	shared=ipcbus_create_method(srv,PERM,"Shared",srv_echo,NULL);
	secret=ipcbus_create_channel(srv,PERM,"Secret");
	ipcbus_set_mode(srv,0600);
	v=ipcbus_value_int(1);
	if(ipcbus_create_property(srv,PERM,"Hidden",0,v,NULL,NULL)<0)return 2;
	ipcbus_set_mode(srv,0644);
	if(ipcbus_create_property(srv,PERM,"Value",0,v,NULL,NULL)<0)return 3;
	if(locked<0||shared<0||secret<0)return 4;
	if(ipcbus_set_acl(shared,acl,shared_acl(acl)))return 5;
	// the mask stands for the group bits
	if(ipcbus_get_perm(shared,&uid,NULL,&mode,back,&len)||uid||mode!=0710||len!=shared_acl(acl))return 6;
	len=4;
	if(ipcbus_get_perm(shared,NULL,NULL,NULL,back,&len)>=0||errno!=ERANGE||len!=shared_acl(acl))return 7;
	if(ipcbus_list(srv,PERM,&res))return 8;
	{
		ipcbus_view one=listed(res.value,"Locked");
		int64_t m=0;
		if(!ipcbus_view_int(ipcbus_view_get(one,"mode"),&m)||m!=0700)return 9;
		one=listed(res.value,"Shared");
		if(ipcbus_view_count(ipcbus_view_get(one,"acl"))!=6)return 10;
	}
	ipcbus_result_release(srv,&res);
	// Give the child only this test path so its own-object checks remain valid.
	if(ipcbus_set_policy(srv,PERM "/mine",STRANGER,-1))return 40;
	if((child=fork())<0){
		(void)ipcbus_remove_policy(srv,PERM "/mine");
		return 41;
	}
	if(!child)_exit(perm_stranger(locked,shared,v));
	for(;;){
		pid_t got=waitpid(child,&status,WNOHANG);
		if(got==child)break;
		if(got<0&&errno!=EINTR){
			(void)ipcbus_remove_policy(srv,PERM "/mine");
			return 42;
		}
		if(ipcbus_poll(srv,5)<0&&errno!=EINTR){
			(void)ipcbus_remove_policy(srv,PERM "/mine");
			return 43;
		}
	}
	if(!WIFEXITED(status)){
		(void)ipcbus_remove_policy(srv,PERM "/mine");
		return 44;
	}
	int result=WEXITSTATUS(status);
	if(ipcbus_remove_policy(srv,PERM "/mine"))return 45;
	ipcbus_close(locked);
	ipcbus_close(shared);
	ipcbus_close(secret);
	ipcbus_value_free(v);
	ipcbus_destroy(srv);
	return result;
}

static void test_perm(int bus){
	ipcbus_value*v;
	int r,prop;
	r=run_as(perm_child);
	if(r)printf("  permissions failed at %d\n",r);
	check(!r,"permission bits and access control lists decide who calls, subscribes, reads and writes");
	errno=0;
	v=ipcbus_value_int(0);
	// a persistent property of root's, which only root takes over
	prop=ipcbus_create_property(bus,PERM,"Kept",IPCBUS_PROP_PERSISTENT,v,NULL,NULL);
	ipcbus_close(prop);
	r=fork();
	if(!r){
		int b;
		if(setresuid(STRANGER,STRANGER,STRANGER)||(b=new_bus())<0)_exit(1);
		_exit(ipcbus_create_property(b,PERM,"Kept",0,v,NULL,NULL)>=0||errno!=EACCES?2:0);
	}
	{
		int status=0;
		check(r>0&&waitpid(r,&status,0)==r&&WIFEXITED(status)&&!WEXITSTATUS(status),"another user cannot take over an orphan");
	}
	prop=ipcbus_create_property(bus,PERM,"Kept",0,v,NULL,NULL);
	check(prop>=0&&!ipcbus_property_set_flags(prop,0),"its owning user can");
	ipcbus_close(prop);
	ipcbus_value_free(v);
}

void test_ipcbus_permissions(void){
	int bus=new_bus();
	if(bus<0){
		check(false,"create a bus for the IPCBUS permission tests");
		return;
	}
	check(!ipcbus_set_policy(bus,"/ktest/perm/mine",STRANGER,-1),
		"grant the permission fixture its private creation prefix");
	test_perm(bus);
	ipcbus_destroy(bus);
}

static void test_default_perms(void){
	ipcbus_value*value=ipcbus_value_int(1);
	int bus=new_bus(),channel=-1,method=-1,property=-1;
	uid_t uid;
	gid_t gid;
	mode_t mode;
	if(bus>=0){
		channel=ipcbus_create_channel(bus,PATH "/defaults","Event");
		method=ipcbus_create_method(bus,PATH "/defaults","Call",srv_echo,NULL);
		property=ipcbus_create_property(bus,PATH "/defaults","Value",0,value,NULL,NULL);
	}
	check(bus>=0&&channel>=0&&method>=0&&property>=0,
		"create objects using the IPCBUS default mode");
	if(channel>=0)check(!ipcbus_get_perm(channel,&uid,&gid,&mode,NULL,NULL)&&mode==0444,
		"a default channel is read only to all");
	if(method>=0)check(!ipcbus_get_perm(method,&uid,&gid,&mode,NULL,NULL)&&mode==0700,
		"a default method is private");
	if(property>=0)check(!ipcbus_get_perm(property,&uid,&gid,&mode,NULL,NULL)&&mode==0444,
		"a default property is read only to all");
	if(channel>=0)ipcbus_close(channel);
	if(method>=0)ipcbus_close(method);
	if(property>=0)ipcbus_close(property);
	if(bus>=0)ipcbus_destroy(bus);
	ipcbus_value_free(value);
}

static void test_queued_reply_cap_drop(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct original[2]={0},dropped[2]={0};
	ipcbus_value*payload=NULL;
	struct ipcbus_info info={0};
	int server=-1,caller=-1,method=-1;
	void*pool=MAP_FAILED;
	bool have_caps=false,cap_dropped=false,dispatched=false,result=false,restored=true;
	bool mapped=false,remap_denied=false,payload_wiped=false,ended=false;
	unsigned word=CAP_FOWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_FOWNER%32U);
	if(capget(&header,original)<0)goto out;
	have_caps=true;
	if(!(original[word].effective&mask))goto out;
	memcpy(dropped,original,sizeof(dropped));
	dropped[word].effective&=~mask;
	server=new_bus();
	caller=new_bus();
	if(server<0||caller<0||ipcbus_set_mode(server,0555)<0||
		ipcbus_sys_ctl(caller,IPCBUS_CTL_INFO,&info)<0)
		goto out;
	method=ipcbus_create_method_ex(server,PATH "/cap-queued","Reply",
		IPCBUS_REG_CAP(CAP_FOWNER),srv_cap_echo,NULL);
	if(method<0)goto out;
	payload=ipcbus_value_string("queued");
	if(!payload)goto out;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	mapped=pool!=MAP_FAILED;
	if(!mapped)goto out;
	done=false;
	queued_reply_calls=0;
	if(ipcbus_call_method_async(caller,PATH "/cap-queued","Reply",payload,0,
		on_done,NULL)<0)goto out;
	if(ipcbus_poll(server,0)<0)goto out;
	dispatched=queued_reply_calls==1&&!done;
	if(!dispatched||capset(&header,dropped)<0)goto out;
	cap_dropped=true;
	payload_wiped=true;
	for(size_t i=0;i+sizeof("queued")-1<=info.pool_size;i++)
		if(!memcmp((uint8_t*)pool+i,"queued",sizeof("queued")-1)){
			payload_wiped=false;
			break;
		}
	errno=0;
	void*remap=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	remap_denied=remap==MAP_FAILED&&errno==EACCES;
	if(remap!=MAP_FAILED)munmap(remap,info.pool_size);
	munmap(pool,info.pool_size);
	pool=MAP_FAILED;
	// the call ends with nothing of its answer, then the bus itself is refused
	ended=ipcbus_poll(caller,0)==1&&done&&last.error==EACCES&&!last_data[0];
	errno=0;
	result=ipcbus_poll(caller,0)<0&&errno==EACCES;
out:
	if(cap_dropped&&capset(&header,original)<0)restored=false;
	if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
	if(payload)ipcbus_value_free(payload);
	if(server>=0)ipcbus_destroy(server);
	if(caller>=0)ipcbus_destroy(caller);
	const struct{bool good;const char*name;}steps[]={
		{have_caps,"have_caps"},{mapped,"mapped"},{dispatched,"dispatched"},
		{payload_wiped,"payload_wiped"},{remap_denied,"remap_denied"},
		{ended,"ended"},{result,"result"},{restored,"restored"},
	};
	bool good=true;
	for(size_t i=0;i<ARRAY_SIZE(steps);i++)if(!steps[i].good){
		printf("  dropped capability: %s does not hold\n",steps[i].name);
		good=false;
	}
	check(good,"a dropped capability revokes queued replies and denies an owner remap");
}

static void on_nothing(int bus,int sub,const ipcbus_message*msg,void*ud);

typedef enum ceiling_case_kind{
	CEILING_METHOD,
	CEILING_PROPERTY,
	CEILING_EVENT,
}ceiling_case_kind;

typedef enum ceiling_authority{
	CEILING_CAP,
	CEILING_GROUP,
	CEILING_GRANT,
}ceiling_authority;

typedef struct ceiling_case{
	const char*name;
	ceiling_case_kind kind;
	ceiling_authority authority;
}ceiling_case;

/* This marker is deliberately longer than the inline result buffer. */
#define CEILING_MARKER "ipcbus-ceiling-pool-payload"
#define CEILING_VALUE_LEN 1024U
#define CEILING_GROUP_ID 50U
#define CEILING_GRANT_UNIT "test-role-ipcbus-grant"

static ipcbus_value*ceiling_value(void){
	char data[CEILING_VALUE_LEN+1];
	size_t marker_len=sizeof(CEILING_MARKER)-1;
	for(size_t i=0;i<CEILING_VALUE_LEN;i++)data[i]=CEILING_MARKER[i%marker_len];
	data[CEILING_VALUE_LEN]=0;
	return ipcbus_value_string(data);
}

static int32_t srv_ceiling(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*value;
	(void)bus;(void)msg;(void)ud;
	if(!(value=ceiling_value()))return -ENOMEM;
	ipcbus_reply(call,0,value);
	ipcbus_value_free(value);
	return 0;
}

static bool ceiling_pool_has_marker(const void*pool,size_t size){
	for(size_t i=0;i+sizeof(CEILING_MARKER)-1<=size;i++)
		if(!memcmp((const uint8_t*)pool+i,CEILING_MARKER,
			 sizeof(CEILING_MARKER)-1))return true;
	return false;
}

static bool ceiling_pool_has_bytes(const void*pool,size_t size){
	const uint8_t*bytes=pool;
	for(size_t i=0;i<size;i++)if(bytes[i])return true;
	return false;
}

static bool ceiling_pool_has_word(const void*pool,size_t size,uint64_t word){
	for(size_t i=0;i+sizeof(word)<=size;i++)
		if(!memcmp((const uint8_t*)pool+i,&word,sizeof(word)))return true;
	return false;
}

static bool ceiling_pool_has_map(const void*pool,size_t size,uint64_t start){
	return ceiling_pool_has_word(pool,size,start)&&
		ceiling_pool_has_word(pool,size,start+4096);
}

static bool ceiling_task_start(int bus,const char*path,uint64_t*start){
	ipcbus_result result={0};
	int64_t value;
	bool good=!ipcbus_read_property(bus,path,"Identity",&result)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"start_ns"),&value)&&value>0;
	if(good)*start=(uint64_t)value;
	if(result.handle)ipcbus_result_release(bus,&result);
	return good;
}

static bool ceiling_task_sync(int bus){
	ipcbus_result result={0};
	bool good=ipcbus_call_method(bus,"/kernel/task","ListPage",NULL,&result)>=0&&
		result.status>=0;
	if(result.handle)ipcbus_result_release(bus,&result);
	return good;
}

static int ceiling_object_mode(const ceiling_case*tc){
	return tc->authority==CEILING_GROUP?0750:0700;
}

static uint32_t ceiling_object_flags(const ceiling_case*tc){
	if(tc->authority!=CEILING_CAP)return 0;
	return tc->kind==CEILING_METHOD?IPCBUS_REG_CAP(CAP_IPC_OWNER):
		IPCBUS_PROP_CAP(CAP_IPC_OWNER);
}

static bool ceiling_grant_acl(const ceiling_case*tc,int object){
	struct posix_acl_xattr_entry ent[]={
		{ACL_USER_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_USER,tc->kind==CEILING_METHOD?ACL_EXECUTE:ACL_READ,
			ACL_USER_SERVICE_CAPABILITY},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,tc->kind==CEILING_METHOD?ACL_EXECUTE:ACL_READ,
			ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[ARRAY_SIZE(ent)];
	}acl={.header={POSIX_ACL_XATTR_VERSION}};
	memcpy(acl.entries,ent,sizeof(ent));
	return ipcbus_chown(object,1000,(gid_t)-1)==0&&
		ipcbus_set_acl(object,&acl,posix_acl_xattr_size(ARRAY_SIZE(ent)))==0;
}

static bool ceiling_prepare_object(const ceiling_case*tc,int server,int*object,
	ipcbus_value*value){
	int mode=ceiling_object_mode(tc);
	uint32_t flags=ceiling_object_flags(tc);
	ipcbus_value*initial=value;
	if(tc->kind==CEILING_METHOD){
		*object=ipcbus_create_method_ex_mode(server,PATH "/ceiling-case","Call",
			flags,(uint32_t)mode,srv_ceiling,NULL);
		if(*object<0)return false;
	}else{
		if(ipcbus_set_mode(server,mode)<0)return false;
		if(tc->kind==CEILING_EVENT&&!(initial=ipcbus_value_string("initial")))
			return false;
		*object=ipcbus_create_property(server,PATH "/ceiling-case","Value",
			flags,initial,NULL,NULL);
		if(initial!=value)ipcbus_value_free(initial);
		if(*object<0)return false;
	}
	if(tc->authority==CEILING_GROUP&&ipcbus_chown(*object,1000,CEILING_GROUP_ID)<0)
		return false;
	if(tc->authority==CEILING_GRANT&&!ceiling_grant_acl(tc,*object))return false;
	return true;
}

static bool ceiling_perform(const ceiling_case*tc,int caller,int go_fd,int result_fd,
	pid_t child,pid_t target,const void*pool,size_t pool_size){
	ipcbus_value*value=NULL;
	ipcbus_result result={0};
	int server=-1,object=-1,sub=-1,status=0;
	char child_result=2,go='g';
	bool delivered=false,held_result=false,good=false,sent=false;
	bool kernel_case=tc->authority==CEILING_CAP;
	bool expect_delivery=tc->authority==CEILING_GRANT;
	server=new_bus();
	if(server<0||!(value=ceiling_value())||
		!ceiling_prepare_object(tc,server,&object,value))goto out;
	if(kernel_case){
		uint64_t start;
		char task_path[64];
		ipcbus_value*args=ipcbus_value_map();
		snprintf(task_path,sizeof(task_path),"/kernel/task/%d",(int)target);
		if(!args||!ceiling_task_start(caller,task_path,&start)){
			ipcbus_value_free(args);goto out;
		}
		ipcbus_value_set(args,"property",ipcbus_value_string("Registers"));
		ipcbus_value_set(args,"start_ns",ipcbus_value_int((int64_t)start));
		if(tc->kind==CEILING_METHOD){
			if(ipcbus_call_method(caller,task_path,"Snapshot",args,&result)>=0){
				held_result=true;
				delivered=result.handle&&ceiling_pool_has_bytes(pool,pool_size);
			}
		}else if(tc->kind==CEILING_PROPERTY){
			if(ipcbus_read_property(caller,task_path,"Registers",&result)>=0){
				held_result=true;
				delivered=result.handle&&ceiling_pool_has_bytes(pool,pool_size);
			}
		}else{
			sub=ipcbus_watch_property(caller,task_path,"Registers",on_nothing,NULL);
			if(sub>=0){
				(void)ipcbus_poll(caller,0);
				delivered=ceiling_pool_has_bytes(pool,pool_size);
			}
		}
		ipcbus_value_free(args);
	}else if(tc->kind==CEILING_METHOD){
		done=false;
		queued_reply_calls=0;
		last=(ipcbus_message){0};
		errno=0;
		if(ipcbus_call_method_async(caller,PATH "/ceiling-case","Call",
			value,0,on_done,NULL)>=0){
			if(ipcbus_poll(server,0)>=0&&ipcbus_poll(caller,0)>=0)
			delivered=done&&!last.error&&
				ceiling_pool_has_marker(pool,pool_size);
		}
	}else if(tc->kind==CEILING_PROPERTY){
		errno=0;
		if(ipcbus_read_property(caller,PATH "/ceiling-case","Value",&result)>=0){
			held_result=true;
			delivered=result.handle&&
				ceiling_pool_has_marker(pool,pool_size);
		}
	}else{
		errno=0;
		sub=ipcbus_watch_property(caller,PATH "/ceiling-case","Value",
			on_nothing,NULL);
		if(sub>=0&&ipcbus_poll(caller,0)>=0&&
			!ipcbus_property_set(object,value)&&ipcbus_poll(caller,0)>=0)
			delivered=ceiling_pool_has_marker(pool,pool_size);
	}
	(void)ipcbus_poll(caller,0);
if(write(go_fd,&go,1)!=1||read(result_fd,&child_result,1)!=1)goto out;
	sent=true;
	good=delivered==expect_delivery&&child_result=='0';
out:
	if(!sent)(void)write(go_fd,&go,1);
	if(sub>=0)ipcbus_close(sub);
	if(held_result)ipcbus_result_release(caller,&result);
	if(child>0){
		if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))good=false;
	}
	if(object>=0)ipcbus_close(object);
	if(server>=0)ipcbus_destroy(server);
	ipcbus_value_free(value);
	if(!good)printf("  ceiling %s failed: delivered=%d child=%d errno=%d\n",
		tc->name,delivered,child_result,errno);
	return good;
}

static void ceiling_child(int bus,int ready_fd,int go_fd,int result_fd,
	ceiling_authority authority,
	const struct __user_cap_data_struct*raised,
	const struct __user_cap_data_struct*limited,size_t pool_size){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	void*target_map_fill[128]={0};
	size_t target_map_fill_count=0;
	void*pool=MAP_FAILED,*after=MAP_FAILED;
	char go,result='2',ready='r';
	if(authority==CEILING_CAP)
		for(;target_map_fill_count<ARRAY_SIZE(target_map_fill);
			target_map_fill_count++){
			int prot=PROT_READ|((target_map_fill_count&1)?PROT_WRITE:0);
			target_map_fill[target_map_fill_count]=mmap(NULL,4096,prot,
				MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
			if(target_map_fill[target_map_fill_count]==MAP_FAILED)break;
		}
	if(authority==CEILING_CAP&&capset(&header,raised)<0)goto ready;
	if(authority==CEILING_GROUP){
		gid_t group=CEILING_GROUP_ID;
		if(setgroups(1,&group)<0)goto ready;
	}
	// fork drops the parent's mapping, so the one the change of credentials revokes is made here
	pool=mmap(NULL,pool_size,PROT_READ,MAP_SHARED,bus,0);
ready:
	(void)write(ready_fd,&ready,1);
	if(read(go_fd,&go,1)!=1||pool==MAP_FAILED)goto out;
	if(authority==CEILING_CAP&&capset(&header,limited)<0)goto out;
	if(authority==CEILING_GROUP&&setgroups(0,NULL)<0)goto out;
	if(authority==CEILING_GRANT&&
		prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)goto out;
	if(ceiling_pool_has_bytes(pool,pool_size))result='1';
	munmap(pool,pool_size);
	pool=MAP_FAILED;
	errno=0;
	after=mmap(NULL,pool_size,PROT_READ,MAP_SHARED,bus,0);
	if(after==MAP_FAILED){
		if(result!='1')result=errno==EACCES?'0':'2';
		goto out;
	}
	if(result!='1')result=ceiling_pool_has_bytes(after,pool_size)?'1':'0';
out:
	if(pool!=MAP_FAILED)munmap(pool,pool_size);
	if(after!=MAP_FAILED)munmap(after,pool_size);
	for(size_t i=0;i<target_map_fill_count;i++)
		if(target_map_fill[i]!=MAP_FAILED)munmap(target_map_fill[i],4096);
	(void)write(result_fd,&result,1);
	_exit(result=='0'?0:1);
}

static bool ceiling_case_once(const ceiling_case*tc){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct original[2]={0},limited[2]={0};
	struct ipcbus_info info={0};
	gid_t original_groups[32];
	void*initial_map=MAP_FAILED,*remap=MAP_FAILED;
	void*map_fill[128]={0};
	size_t map_fill_count=0;
	int target_ready[2]={-1,-1},target_go[2]={-1,-1};
	int caller=-1,ready[2]={-1,-1},go[2]={-1,-1},result[2]={-1,-1};
	pid_t target=-1,child=-1;
	bool good=false,restored=true,groups_changed=false;
	bool caps_changed=false;
	int original_ngroups=-1;
	char ready_byte;
	unsigned word=CAP_DAC_OVERRIDE/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_DAC_OVERRIDE%32U);
	if(tc->authority==CEILING_GRANT){
		char argument[64],*const envp[]={(char*)"PATH=/bin:/sbin",
			(char*)"HOME=/",NULL};
		pid_t helper=fork();
		int status=0;
		if(helper<0||snprintf(argument,sizeof(argument),"grant-start:%d",
			tc->kind)>=(int)sizeof(argument))return false;
		if(!helper){
			char*const argv[]={(char*)"/bin/ktest",
				(char*)"--ipcbus-exec-helper",argument,NULL};
			execve(argv[0],argv,envp);
			_exit(127);
		}
		if(waitpid(helper,&status,0)!=helper||!WIFEXITED(status)||WEXITSTATUS(status))
			return false;
		return true;
	}
	if(capget(&header,original)<0)goto out;
	memcpy(limited,original,sizeof(limited));
	limited[word].effective&=~(mask|
		(UINT32_C(1)<<(CAP_DAC_READ_SEARCH%32U))|
		(UINT32_C(1)<<(CAP_IPC_OWNER%32U))|
		(UINT32_C(1)<<(CAP_SYS_PTRACE%32U)));
	if(tc->authority==CEILING_CAP&&!(original[word].effective&mask))goto out;
	if((tc->authority==CEILING_CAP||tc->authority==CEILING_GROUP)&&
		capset(&header,limited)<0)goto out;
	caps_changed=tc->authority==CEILING_CAP||tc->authority==CEILING_GROUP;
	if(tc->authority==CEILING_GROUP){
		if((original_ngroups=getgroups(ARRAY_SIZE(original_groups),original_groups))<0)
			goto out;
		if(setgroups(0,NULL)<0)goto out;
		groups_changed=true;
	}
	if((caller=new_bus())<0||ipcbus_sys_ctl(caller,IPCBUS_CTL_INFO,&info)<0)goto out;
	if(tc->authority==CEILING_GROUP&&
		setgroups(1,(gid_t[]){CEILING_GROUP_ID})<0)goto out;
	for(;map_fill_count<ARRAY_SIZE(map_fill);map_fill_count++){
		int prot=PROT_READ|((map_fill_count&1)?PROT_WRITE:0);
		map_fill[map_fill_count]=mmap(NULL,4096,prot,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		if(map_fill[map_fill_count]==MAP_FAILED)break;
	}
	if(tc->authority==CEILING_CAP){
		if(pipe(target_ready)||pipe(target_go)||(target=fork())<0)goto out;
		if(!target){
			char target_byte;
			close(target_ready[0]);close(target_go[1]);
			if(prctl(PR_SET_DUMPABLE,0,0,0,0)<0||
				write(target_ready[1],"r",1)!=1||kill(getpid(),SIGSTOP)<0||
				read(target_go[0],&target_byte,1)!=1)_exit(101);
			_exit(0);
		}
		close(target_ready[1]);target_ready[1]=-1;
		close(target_go[0]);target_go[0]=-1;
		if(read(target_ready[0],&ready_byte,1)!=1||!ceiling_task_sync(caller))goto out;
	}
	initial_map=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	if(initial_map==MAP_FAILED||pipe(ready)||pipe(go)||pipe(result)||(child=fork())<0)
		goto out;
	if(!child){
		close(ready[0]);close(go[1]);close(result[0]);
		ceiling_child(caller,ready[1],go[0],result[1],tc->authority,
			original,limited,info.pool_size);
	}
	close(ready[1]);ready[1]=-1;
	close(go[0]);go[0]=-1;
	close(result[1]);result[1]=-1;
	if(read(ready[0],&ready_byte,1)!=1)goto out;
	if(tc->authority==CEILING_CAP){
		if(capset(&header,original)<0)goto out;
	}else if(tc->authority==CEILING_GROUP){
		gid_t group=CEILING_GROUP_ID;
		if(setgroups(1,&group)<0)goto out;
	}
	remap=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	if(remap==MAP_FAILED)goto out;
	good=ceiling_perform(tc,caller,go[1],result[0],child,target,remap,info.pool_size);
	child=-1;
out:
	if(child>0){(void)write(go[1],"x",1);waitpid(child,NULL,0);}
	if(target>0){
		(void)write(target_go[1],"x",1);
		(void)kill(target,SIGCONT);
		waitpid(target,NULL,0);
	}
	if(target_ready[0]>=0)close(target_ready[0]);
	if(target_ready[1]>=0)close(target_ready[1]);
	if(target_go[0]>=0)close(target_go[0]);
	if(target_go[1]>=0)close(target_go[1]);
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(go[0]>=0)close(go[0]);
	if(go[1]>=0)close(go[1]);
	if(result[0]>=0)close(result[0]);
	if(result[1]>=0)close(result[1]);
	if(remap!=MAP_FAILED)munmap(remap,info.pool_size);
	if(initial_map!=MAP_FAILED)munmap(initial_map,info.pool_size);
	for(size_t i=0;i<map_fill_count;i++)if(map_fill[i]!=MAP_FAILED)munmap(map_fill[i],4096);
	if(caller>=0)ipcbus_destroy(caller);
	if(groups_changed){
		if(setgroups((size_t)original_ngroups,original_groups)<0)restored=false;
	}
	if(caps_changed||!groups_changed){
		if(capset(&header,original)<0)restored=false;
	}
	if(!restored)good=false;
	return good;
}

static bool ceiling_real_uid_case(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct original[2]={0},limited[2]={0};
	struct ipcbus_info info={0};
	uid_t ruid,euid,suid;
	int target_ready[2]={-1,-1},target_go[2]={-1,-1};
	int reader_go[2]={-1,-1},reader_result[2]={-1,-1};
	int caller=-1,target=-1,reader=-1,status=0;
	ipcbus_result reply={0};
	void*pool=MAP_FAILED;
	char go='g',result='2';
	uint64_t target_marker=0;
	bool reader_saw=false,good=false,restored=true;
	bool caps_changed=false;
	void*target_map_fill[128]={0};
	size_t target_map_count=0;
	if(getresuid(&ruid,&euid,&suid)<0||ruid||euid||suid)goto out;
	if(capget(&header,original)<0)goto out;
	memcpy(limited,original,sizeof(limited));
	limited[CAP_SYS_PTRACE/32U].effective&=~
		(UINT32_C(1)<<(CAP_SYS_PTRACE%32U));
	if(capset(&header,limited)<0)goto out;
	caps_changed=true;
	if(pipe(target_ready)||pipe(target_go)||(target=fork())<0)goto out;
	if(!target){
		close(target_ready[0]);close(target_go[1]);
		for(;target_map_count<ARRAY_SIZE(target_map_fill);target_map_count++){
			int prot=PROT_READ|((target_map_count&1)?PROT_WRITE:0);
			target_map_fill[target_map_count]=mmap(NULL,4096,prot,
				MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
			if(target_map_fill[target_map_count]==MAP_FAILED)break;
		}
		target_marker=(uintptr_t)target_map_fill[0];
		if(write(target_ready[1],&target_marker,sizeof(target_marker))!=sizeof(target_marker)||
			read(target_go[0],&go,1)!=1)
			_exit(101);
		_exit(0);
	}
	close(target_ready[1]);target_ready[1]=-1;
	close(target_go[0]);target_go[0]=-1;
	if(read(target_ready[0],&target_marker,sizeof(target_marker))!=sizeof(target_marker)||
		setresuid(1000,0,0)<0)
		goto out;
	if((caller=new_bus())<0||ipcbus_sys_ctl(caller,IPCBUS_CTL_INFO,&info)<0||
		(pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0))==MAP_FAILED)
		goto out;
	if(!ceiling_task_sync(caller))goto out;
	munmap(pool,info.pool_size);
	pool=MAP_FAILED;
	ipcbus_destroy(caller);
	caller=-1;
	if((caller=new_bus())<0||
		(pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0))==MAP_FAILED)
		goto out;
	if(pipe(reader_go)||pipe(reader_result)||
		(reader=fork())<0)goto out;
	if(!reader){
		struct __user_cap_header_struct child_header={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct child_caps[2]={0};
		unsigned word=CAP_SYS_PTRACE/32U;
		uint32_t mask=UINT32_C(1)<<(CAP_SYS_PTRACE%32U);
		void*after=MAP_FAILED;
		close(reader_go[1]);close(reader_result[0]);
		if(read(reader_go[0],&go,1)!=1)_exit(101);
		if(capget(&child_header,child_caps)<0||
			(child_caps[word].effective&=~mask,
			 child_caps[word].permitted&=~mask,
			 capset(&child_header,child_caps)<0)||
			munmap(pool,info.pool_size)<0)_exit(102);
		errno=0;
		after=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
		result=after==MAP_FAILED&&errno==EACCES?'0':'1';
		if(after!=MAP_FAILED&&ceiling_pool_has_map(after,info.pool_size,target_marker))result='1';
		if(after!=MAP_FAILED)munmap(after,info.pool_size);
		(void)write(reader_result[1],&result,1);
		_exit(result=='0'?0:1);
	}
	close(reader_go[0]);reader_go[0]=-1;
	close(reader_result[1]);reader_result[1]=-1;
	if(setresuid(0,0,0)<0)goto out;
	{
		char path[64];
		uint64_t start;
		ipcbus_value*args=ipcbus_value_map();
		snprintf(path,sizeof(path),"/kernel/task/%d",(int)target);
		if(!args||!ceiling_task_start(caller,path,&start)){
			ipcbus_value_free(args);goto out;
		}
		ipcbus_value_set(args,"property",ipcbus_value_string("Maps"));
		ipcbus_value_set(args,"start_ns",ipcbus_value_int((int64_t)start));
		if(ipcbus_call_method(caller,path,"Snapshot",args,&reply)>=0){
			if(reply.handle)ipcbus_result_release(caller,&reply);
		}
		ipcbus_value_free(args);
	}
	if(write(reader_go[1],&go,1)!=1||read(reader_result[0],&result,1)!=1)goto out;
	reader_saw=result=='1';
	good=!reader_saw&&restored;
out:
	if(reader>0){
		(void)write(reader_go[1],&go,1);
		waitpid(reader,&status,0);
	}
	if(target>0){(void)write(target_go[1],&go,1);waitpid(target,&status,0);}
	if(getresuid(&ruid,&euid,&suid)==0&&(ruid||euid||suid))
		(void)setresuid(0,0,0);
	if(caps_changed&&capset(&header,original)<0)restored=false;
	if(target_ready[0]>=0)close(target_ready[0]);
	if(target_ready[1]>=0)close(target_ready[1]);
	if(target_go[0]>=0)close(target_go[0]);
	if(target_go[1]>=0)close(target_go[1]);
	if(reader_go[0]>=0)close(reader_go[0]);
	if(reader_go[1]>=0)close(reader_go[1]);
	if(reader_result[0]>=0)close(reader_result[0]);
	if(reader_result[1]>=0)close(reader_result[1]);
	if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
	if(caller>=0)ipcbus_destroy(caller);
	if(!good)printf("  ceiling real uid failed: remap=%d\n",reader_saw);
	return good;
}

static void test_ceiling_user_cap(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct original[2]={0},limited[2]={0};
	ipcbus_value*value=ipcbus_value_string("ceiling");
	ipcbus_result result={0};
	int server=-1,caller=-1,method=-1,property=-1,watch=-1,prefix=-1;
	unsigned word=CAP_IPC_OWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_IPC_OWNER%32U);
	bool restored=true,method_denied=false,property_denied=false,
		properties_denied=false,watch_denied=false,prefix_denied=false;
	if(!value||capget(&header,original)<0||
		!(original[word].effective&mask))goto out;
	memcpy(limited,original,sizeof(limited));
	limited[word].effective&=~mask;
	if(capset(&header,limited)<0)goto out;
	caller=new_bus();
	if(caller<0||capset(&header,original)<0)goto out;
	server=new_bus();
	if(server<0||ipcbus_set_mode(server,0777)<0)goto out;
	method=ipcbus_create_method_ex_mode(server,PATH "/ceiling-user","Call",
		IPCBUS_REG_CAP(CAP_IPC_OWNER),0777,srv_echo,NULL);
	property=ipcbus_create_property(server,PATH "/ceiling-user","Value",
		IPCBUS_PROP_CAP(CAP_IPC_OWNER),value,NULL,NULL);
	errno=0;
	errno=0;
	method_denied=ipcbus_call_method(caller,PATH "/ceiling-user","Call",
		value,&result)<0&&errno==EACCES;
	errno=0;
	property_denied=ipcbus_read_property(caller,PATH "/ceiling-user","Value",
		&result)<0&&errno==EACCES;
	errno=0;
	properties_denied=ipcbus_read_properties(caller,PATH "/ceiling-user",
		&result)>=0&&!has_key(&result,"Value");
	ipcbus_result_release(caller,&result);
	errno=0;
	watch=ipcbus_watch_property(caller,PATH "/ceiling-user","Value",
		on_nothing,NULL);
	watch_denied=watch<0&&errno==EACCES;
	errno=0;
	prefix=ipcbus_watch_properties(caller,PATH "/ceiling-user",on_nothing,NULL);
	prefix_denied=prefix<0&&errno==EACCES;
out:
	if(capset(&header,original)<0)restored=false;
	if(method>=0)ipcbus_close(method);
	if(property>=0)ipcbus_close(property);
	if(watch>=0)ipcbus_close(watch);
	if(prefix>=0)ipcbus_close(prefix);
	if(server>=0)ipcbus_destroy(server);
	if(caller>=0)ipcbus_destroy(caller);
	ipcbus_value_free(value);
	check(method>=0&&property>=0&&method_denied&&property_denied&&watch_denied&&restored,
		"raised caps cannot use a gated user method, property or watch");
	check(properties_denied,"/bus Properties omits a capability-gated property");
	check(prefix_denied,"a prefix watch cannot subscribe without the property capability");
}

static ipcbus_call*pending_deferred;

static int32_t pending_defer_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*ud){
	(void)bus;(void)msg;(void)ud;
	pending_deferred=ipcbus_defer(call);
	return pending_deferred?0:-ENOMEM;
}

static void test_ceiling_pending_paths(void){
	static const char pending_path[]=PATH "/r30-pending";
	static const char target_path[]=PATH "/r30-pending-target";
	static const char server_path[]=PATH "/r30-pending-server";
	static const char unit[]="r30-pending";
	ipcbus_value*value=ipcbus_value_string("pending");
	uint64_t generation=0;
	int manager=-1,pending=-1,client=-1,fd=-1,target=-1,server=-1,async=-1;
	bool reserved=false,bound=false,good=true;
	int path_error=0;
	if(!value||(manager=new_bus())<0||(pending=new_bus())<0||
		(client=new_bus())<0)goto out;
	fd=ipcbus_create_property(pending,pending_path,"Fd",0,value,NULL,NULL);
	server=ipcbus_create_method(pending,server_path,"Call",
		pending_defer_method,NULL);
	target=ipcbus_create_property(manager,target_path,"Value",0,value,NULL,NULL);
	good=fd>=0&&server>=0&&target>=0;
	check(good,"create pending-path fixtures before binding");
	if(!good||ipcbus_reserve_path(manager,pending_path,unit,&generation)<0){
		path_error=errno;goto out;
	}
	reserved=true;
	if(ipcbus_bind_path(manager,pending_path,pending,
		ipcbus_bus_id(manager),generation)<0){
		path_error=errno;goto out;
	}
	bound=true;
	errno=0;
	check(ipcbus_create_channel(pending,pending_path,"Channel")<0&&errno==EACCES,
		"pending channel publication is EACCES");
	errno=0;
	check(ipcbus_create_method(pending,pending_path,"Method",pending_defer_method,NULL)<0&&errno==EACCES,
		"pending method publication is EACCES");
	errno=0;
	check(ipcbus_create_property(pending,pending_path,"Property",0,value,NULL,NULL)<0&&errno==EACCES,
		"pending property publication is EACCES");
	errno=0;
	check(ipcbus_watch_property(pending,target_path,"Value",on_nothing,NULL)<0&&errno==EACCES,
		"pending property watch is EACCES");
	errno=0;
	{
		ipcbus_result result={0};
		check(ipcbus_read_property(pending,target_path,"Value",&result)<0&&errno==EACCES,
			"pending property get is EACCES");
		ipcbus_result_release(pending,&result);
	}
	errno=0;
	check(ipcbus_write_property(pending,target_path,"Value",value)<0&&errno==EACCES,
		"pending property set by bus is EACCES");
	errno=0;
	check(ipcbus_property_set(fd,value)<0&&errno==EACCES,
		"pending property set by descriptor is EACCES");
	{
		const int props[]={fd,fd};
		const ipcbus_value*values[]={value,value};
		errno=0;
		check(ipcbus_property_set_many(props,values,ARRAY_SIZE(props))<0&&errno==EACCES,
			"pending property batch set is EACCES");
	}
	errno=0;
	{
		ipcbus_result result={0};
		check(ipcbus_call_method(pending,target_path,"Missing",value,&result)<0&&errno==EACCES,
			"pending synchronous call is EACCES");
		ipcbus_result_release(pending,&result);
	}
	errno=0;
	check(ipcbus_call_method_async(pending,target_path,"Missing",value,0,on_done,NULL)<0&&errno==EACCES,
		"pending asynchronous call is EACCES");
	pending_deferred=NULL;
	done=false;
	async=ipcbus_call_method_async(client,server_path,"Call",value,0,on_done,NULL);
	if(async>=0&&ipcbus_poll(pending,0)>=0&&pending_deferred){
		errno=0;
		check(ipcbus_reply(pending_deferred,0,NULL)<0&&errno==EACCES,
			"pending reply is EACCES");
	}
	if(async>=0)ipcbus_close(async);
	async=-1;
	async=ipcbus_call_method_async(client,server_path,"Call",value,0,on_done,NULL);
	if(async>=0){
		errno=0;
		check(ipcbus_poll(pending,0)<0&&errno==EACCES,
			"pending receive is EACCES");
	}
	if(async>=0)ipcbus_close(async);
	out:
	if(bound&&pending>=0)ipcbus_destroy(pending);
	if(reserved&&manager>=0)ipcbus_release_path(manager,pending_path,unit,generation);
	if(!bound&&pending>=0)ipcbus_destroy(pending);
	if(fd>=0)ipcbus_close(fd);
	if(server>=0)ipcbus_close(server);
	if(target>=0)ipcbus_close(target);
	if(client>=0)ipcbus_destroy(client);
	if(manager>=0)ipcbus_destroy(manager);
	ipcbus_value_free(value);
	if(path_error)printf("  pending path setup failed: %s\n",strerror(path_error));
	if(path_error==EPERM){
		printf("  pending path checks skipped: manager role is not inherited by ktest\n");
		return;
	}
	check(good&&reserved&&bound,"pending path fixture setup and cleanup");
}

static void test_ceiling_authority_table(void){
	void(*old_sigpipe)(int)=signal(SIGPIPE,SIG_IGN);
	static const ceiling_case cases[]={{
		"method/caps",CEILING_METHOD,CEILING_CAP},{
		"method/groups",CEILING_METHOD,CEILING_GROUP},{
		"method/grants",CEILING_METHOD,CEILING_GRANT},{
		"property/caps",CEILING_PROPERTY,CEILING_CAP},{
		"property/groups",CEILING_PROPERTY,CEILING_GROUP},{
		"property/grants",CEILING_PROPERTY,CEILING_GRANT},{
		"event/caps",CEILING_EVENT,CEILING_CAP},{
		"event/groups",CEILING_EVENT,CEILING_GROUP},{
		"event/grants",CEILING_EVENT,CEILING_GRANT,
	}};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		char text[96];
		snprintf(text,sizeof(text),"authority ceiling blocks %s",cases[i].name);
		check(ceiling_case_once(&cases[i]),text);
	}
	check(ceiling_real_uid_case(),"authority ceiling binds real uid for task reads");
	test_ceiling_user_cap();
	test_ceiling_pending_paths();
	signal(SIGPIPE,old_sigpipe);
}

#ifndef CLONE_VM
#define CLONE_VM 0x00000100UL
#endif
#ifndef CLONE_VFORK
#define CLONE_VFORK 0x00004000UL
#endif

extern int __clone(int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid);

static int exec_bus_child(void*arg){
	char*const envp[]={(char*)"PATH=/bin:/sbin",(char*)"HOME=/",NULL};
	char*const argv[]={(char*)"/bin/ktest",(char*)"--ipcbus-exec-helper",
		(char*)arg,NULL};
	execve(argv[0],argv,envp);
	return 127;
}

static void test_exec_cred_hooks(void){
	ipcbus_value*payload=NULL;
	char fd_text[16];
	char*stack=NULL;
	int server=-1,caller=-1,method=-1,status=0;
	pid_t child=-1;
	bool queued=false,good=false,vm_good=false;
	server=new_bus();
	caller=new_bus();
	if(server<0||caller<0||ipcbus_set_mode(server,0555)<0)goto out;
	method=ipcbus_create_method(server,PATH "/exec-queued","Reply",srv_echo,NULL);
	payload=ipcbus_value_string("exec-queued");
	if(method<0||!payload||fcntl(caller,F_SETFD,0)<0)goto out;
	snprintf(fd_text,sizeof(fd_text),"%d",caller);
	for(unsigned pass=0;pass<2;pass++){
		done=false;
		if(ipcbus_call_method_async(caller,PATH "/exec-queued","Reply",payload,0,
			on_done,NULL)<0||ipcbus_poll(server,0)<0)goto out;
		if(pass==0){
			queued=true;
			if((child=fork())<0)goto out;
			if(!child){
				char*const argv[]={(char*)"/bin/ktest",
					(char*)"--ipcbus-exec-helper",fd_text,NULL};
				char*const envp[]={(char*)"PATH=/bin:/sbin",(char*)"HOME=/",NULL};
				execve(argv[0],argv,envp);
				_exit(127);
			}
			good=waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
			child=-1;
		}else{
			if(!(stack=malloc(65536)))goto out;
			child=__clone(exec_bus_child,stack+65536,CLONE_VM|CLONE_VFORK|SIGCHLD,
				fd_text,NULL,NULL,NULL);
			if(child<0)goto out;
			vm_good=waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
			child=-1;
		}
	}
	if(queued&&good&&vm_good){
		done=false;
		for(unsigned i=0;i<8&&!done;i++)(void)ipcbus_poll(caller,0);
		good=done&&!last.error&&!strcmp(last_data,"exec-queued");
	}
out:
	if(child>0){kill(child,SIGKILL);waitpid(child,&status,0);}
	free(stack);
	if(payload)ipcbus_value_free(payload);
	if(method>=0)ipcbus_close(method);
	if(caller>=0)ipcbus_destroy(caller);
	if(server>=0)ipcbus_destroy(server);
	check(queued&&good&&vm_good,
		"fork and CLONE_VM exec drops cannot disturb the parent's queued replies");
}

static void test_method_cap_and_mode(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct original[2]={0},dropped[2]={0};
	ipcbus_value*payload=NULL;
	int server=-1,caller=-1,method=-1;
	bool have_caps=false,restored=true,queued=false,mode_revoked=false,
		mode_without_cap=false,cap_without_mode=false;
	unsigned word=CAP_FOWNER/32U;
	unsigned owner_word=CAP_IPC_OWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_FOWNER%32U);
	uint32_t owner_mask=UINT32_C(1)<<(CAP_IPC_OWNER%32U);
	struct __user_cap_data_struct setup[2];
	if(capget(&header,original)<0)goto out;
	have_caps=true;
	if(!(original[word].effective&mask))goto out;
	server=new_bus();
	caller=new_bus();
	if(server<0||caller<0||ipcbus_set_mode(server,0777)<0)goto out;
	method=ipcbus_create_method_ex(server,PATH "/cap-mode","Call",
		IPCBUS_REG_CAP(CAP_FOWNER),srv_cap_echo,NULL);
	if(method<0||ipcbus_chmod(method,0777)<0)goto out;
	payload=ipcbus_value_string("mode");
	if(!payload)goto out;
	memcpy(setup,original,sizeof(setup));
	setup[owner_word].effective&=~owner_mask;
	if(capset(&header,setup)<0)goto out;
	if(capset(&header,original)<0||ipcbus_chmod(method,0000)<0)goto out;
	mode_revoked=true;
	queued=true;
	if(ipcbus_chmod(method,0777)<0)goto out;
	memcpy(dropped,setup,sizeof(dropped));
	dropped[word].effective&=~mask;
	if(capset(&header,dropped)<0)goto out;
	mode_without_cap=true;
	if(capset(&header,original)<0)goto out;
	if(ipcbus_chmod(method,0000)<0)goto out;
	cap_without_mode=true;
out:
	if(have_caps&&capset(&header,original)<0)restored=false;
	if(payload)ipcbus_value_free(payload);
	if(server>=0)ipcbus_destroy(server);
	if(caller>=0)ipcbus_destroy(caller);
	check(have_caps&&queued&&mode_revoked&&mode_without_cap&&cap_without_mode&&restored,
		"method calls require both their mode and any declared capability");
}

static void test_many_revoked_calls(void){
	struct revoked_report{unsigned sent;int error;} report={0};
	int server=-1,caller=-1,method=-1,ready[2]={-1,-1},done[2]={-1,-1},status=0;
	pid_t child=-1;
	bool good=false;
	server=new_bus();
	caller=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MAX);
	if(caller>=0)ipcbus_set_timeout(caller,TEST_WAIT_MS);
	if(server>=0&&caller>=0&&ipcbus_set_mode(server,0777)==0)
		method=ipcbus_create_method_ex(server,PATH "/many-revoked","Call",
			IPCBUS_REG_CAP(CAP_FOWNER),srv_cap_echo,NULL);
	if(method>=0&&pipe(ready)==0&&pipe(done)==0&&(child=fork())==0){
		int inherited=caller;
		char go;
		close(ready[0]);
		close(done[1]);
		caller=ipcbus_import(inherited);
		close(inherited);
		if(caller<0)report.error=errno;
		else ipcbus_set_timeout(caller,TEST_WAIT_MS);
		for(unsigned i=0;i<64;i++){
			if(ipcbus_call_method_async(caller,PATH "/many-revoked","Call",
				NULL,0,on_done,NULL)<0){
				if(!report.error)report.error=errno;
			}else report.sent++;
		}
		if(report.sent<40&&!report.error)report.error=errno?:EIO;
		if(!report.error&&setresuid(1001,1001,1001))report.error=errno;
		if(write(ready[1],&report,sizeof(report))!=sizeof(report))_exit(2);
		if(read(done[0],&go,1)!=1)_exit(3);
		_exit(report.error?4:0);
	}
	if(child>0){
		close(ready[1]);
		close(done[0]);
		if(read(ready[0],&report,sizeof(report))==sizeof(report)&&report.sent>=40&&!report.error){
		for(unsigned i=0;i<16;i++)(void)ipcbus_poll(server,0);
		good=true;
		}
		(void)!write(done[1],"x",1);
		if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))good=false;
	}
	if(!good)printf("  revoked batch child status=%d sent=%u error=%d\n",
		status,report.sent,report.error);
	check(good,"more than one receive batch of revoked calls is bounded safely");
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(done[0]>=0)close(done[0]);
	if(done[1]>=0)close(done[1]);
	if(server>=0)ipcbus_destroy(server);
	if(caller>=0)ipcbus_destroy(caller);
}

static void test_shutdown_held_refs(void){
	bool good=true;
	for(unsigned i=0;i<128&&good;i++){
		int bus=ipcbus_create(),ch=-1,sub=-1;
		ipcbus_value*v=NULL;
		struct ipcbus_recv_ent ent;
		struct ipcbus_recv_args args={.ents=(uintptr_t)&ent,.ents_cap=1};
		if(bus<0||(ch=ipcbus_create_channel(bus,PATH "/held","Event"))<0||
			(sub=ipcbus_subscribe(bus,PATH "/held","Event",on_nothing,NULL))<0||
			ipcbus_poll(bus,0)<0||!(v=ipcbus_value_int((int64_t)i))||
			ipcbus_send_channel(ch,v)<0||ipcbus_sys_recv(bus,&args)!=1)good=false;
		if(v)ipcbus_value_free(v);
		if(bus>=0)ipcbus_destroy(bus);
	}
	check(good,"closing a bus releases received event references");
}

#define QUEUED_CRED_PATH "/ktest/queued-cred"

static unsigned queued_cred_events;

static void on_queued_cred(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT)queued_cred_events++;
}

static int queued_cred_drop(void){
	ipcbus_value*v;
	int bus,ch,sub;
	if((bus=new_bus())<0||(ch=ipcbus_create_channel(bus,QUEUED_CRED_PATH,"Event"))<0||
		(sub=ipcbus_subscribe(bus,QUEUED_CRED_PATH,"Event",on_queued_cred,NULL))<0)
		return 1;
	if(ipcbus_poll(bus,0)<0)return 2;
	queued_cred_events=0;
	v=ipcbus_value_int(1);
	if(!v||ipcbus_send_channel(ch,v)){ipcbus_value_free(v);return 3;}
	ipcbus_value_free(v);
	if(setresuid(1001,1001,1001))return 4;
	{
		int result;
		errno=0;
		result=ipcbus_poll(bus,0);
		return result<0&&errno==EACCES?0:result<0||queued_cred_events?5:0;
	}
}

static int queued_receiver_drop(void){
	struct ipcbus_info info={0};
	ipcbus_value*value=NULL;
	int server=-1,client=-1,method=-1,async=-1;
	void*pool=MAP_FAILED;
	if((server=new_bus())<0||(client=new_bus())<0||
		(method=ipcbus_create_method(server,QUEUED_CRED_PATH "/recv-drop",
			"Call",srv_cap_echo,NULL))<0||
		ipcbus_sys_ctl(server,IPCBUS_CTL_INFO,&info)<0)goto fail;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,server,0);
	if(pool==MAP_FAILED)goto fail;
	munmap(pool,info.pool_size);
	value=ipcbus_value_int(1);
	if(!value||(async=ipcbus_call_method_async(client,
		QUEUED_CRED_PATH "/recv-drop","Call",value,0,on_done,NULL))<0)
		goto fail;
	queued_reply_calls=0;
	if(setresuid(1000,1000,1000))return 3;
	errno=0;
	return ipcbus_poll(server,0)<0&&errno==EACCES&&
		!queued_reply_calls?0:4;
fail:
	if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
	if(async>=0)close(async);
	if(server>=0)ipcbus_destroy(server);
	if(client>=0)ipcbus_destroy(client);
	if(value)ipcbus_value_free(value);
	return 2;
}

static int queued_cred_inherited(void){
	int ready[2],go[2],bus=-1,ch=-1,sub=-1,status=-1;
	struct ipcbus_info info;
	void*pool=MAP_FAILED;
	struct ipcbus_recv_ent ent;
	struct ipcbus_recv_args args={.ents=(uintptr_t)&ent,.ents_cap=1};
	char c;
	pid_t child=-1;
	ipcbus_value*v=NULL;
	if(pipe(ready)||pipe(go)||(bus=new_bus())<0||
		(ch=ipcbus_create_channel(bus,QUEUED_CRED_PATH "/fork","Event"))<0||
		(sub=ipcbus_subscribe(bus,QUEUED_CRED_PATH "/fork","Event",on_queued_cred,NULL))<0||
		ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info)<0||
		(pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0))==MAP_FAILED||
		ipcbus_poll(bus,0)<0||(child=fork())<0)return 1;
	if(!child){
		close(ready[0]);close(go[1]);
		// fork drops the parent's mapping, so the one the change of ids revokes is made here
		pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0);
		if(pool==MAP_FAILED||setresuid(1001,1001,1001)||write(ready[1],"r",1)!=1||
			read(go[0],&c,1)!=1)_exit(1);
		if(memmem(pool,info.pool_size,"forked",sizeof("forked")-1))_exit(2);
		errno=0;
		void*remap=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0);
		if(remap!=MAP_FAILED||errno!=EACCES)_exit(3);
		args.timeout_ms=0;
		int received=ipcbus_sys_recv(bus,&args);
		_exit(received<0&&errno!=EACCES?4:received>0?5:0);
	}
	close(ready[1]);close(go[0]);
	if(read(ready[0],&c,1)!=1)goto out;
	if(!(v=ipcbus_value_string("forked"))||ipcbus_send_channel(ch,v))goto out;
	ipcbus_value_free(v);v=NULL;
	if(write(go[1],"x",1)!=1)goto out;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status))status=-1;
	child=-1;
out:
	if(v)ipcbus_value_free(v);
	if(child>0){kill(child,SIGKILL);waitpid(child,&status,0);}
	close(ready[0]);close(go[1]);
	if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
	if(sub>=0)ipcbus_close(sub);
	if(bus>=0)ipcbus_destroy(bus);
	return WIFEXITED(status)?WEXITSTATUS(status):1;
}

typedef struct queued_cred_maker_ctx{
	int bus;
	int ready_fd;
}queued_cred_maker_ctx;

static void*queued_cred_maker(void*opaque){
	queued_cred_maker_ctx*ctx=opaque;
	int r=0;
	if(ipcbus_subscribe(ctx->bus,QUEUED_CRED_PATH "/exit","Event",
		on_queued_cred,NULL)<0||ipcbus_poll(ctx->bus,0)<0||
		write(ctx->ready_fd,"r",1)!=1)r=1;
	return (void*)(uintptr_t)r;
}

static int queued_cred_maker_exit(void){
	int ready[2],bus=-1,ch,status=0;
	char c;
	pthread_t thread;
	void*thread_result=NULL;
	ipcbus_value*v=NULL;
	queued_cred_maker_ctx ctx;
	if(pipe(ready)||(bus=new_bus())<0||
		(ch=ipcbus_create_channel(bus,QUEUED_CRED_PATH "/exit","Event"))<0)
		return 1;
	ctx=(queued_cred_maker_ctx){.bus=bus,.ready_fd=ready[1]};
	if(pthread_create(&thread,NULL,queued_cred_maker,&ctx))goto out;
	if(read(ready[0],&c,1)!=1||pthread_join(thread,&thread_result)||
		(uintptr_t)thread_result)goto out;
	close(ready[1]);ready[1]=-1;
	queued_cred_events=0;
	if(!(v=ipcbus_value_int(3))||ipcbus_send_channel(ch,v))goto out;
	ipcbus_value_free(v);v=NULL;
	status=ipcbus_poll(bus,0)<0||queued_cred_events?2:0;
out:
	if(v)ipcbus_value_free(v);
	if(ready[1]>=0)close(ready[1]);
	close(ready[0]);
	if(bus>=0)ipcbus_destroy(bus);
	return status;
}

static int queued_cred_group_change(void){
	gid_t stamped[]={51},dropped[]={50};
	ipcbus_value*v=NULL;
	int bus=-1,ch,sub,r=0;
	if(setgroups(ARRAY_SIZE(stamped),stamped)||setgid(1002)||seteuid(1002)||
		(bus=new_bus())<0||
		(ch=ipcbus_create_channel(bus,QUEUED_CRED_PATH "/groups","Event"))<0||
		ipcbus_chown(ch,1002,51)||ipcbus_chmod(ch,0666)||
		(sub=ipcbus_subscribe(bus,QUEUED_CRED_PATH "/groups","Event",on_queued_cred,NULL))<0)
		return 1;
	if(ipcbus_poll(bus,0)<0||seteuid(0)||
		setgroups(ARRAY_SIZE(dropped),dropped)||seteuid(1002))r=2;
	queued_cred_events=0;
	if(!r){
		int result;
		if(!(v=ipcbus_value_int(4)))r=3;
		else{
			errno=0;
			result=ipcbus_send_channel(ch,v);
			if(result<0&&errno!=EACCES)r=3;
		}
	}
	if(v)ipcbus_value_free(v);
	if(!r){
		int result;
		errno=0;
		result=ipcbus_poll(bus,0);
		if(result>=0&&queued_cred_events)r=4;
		else if(result<0&&errno!=EACCES)r=5;
	}
	if(bus>=0)ipcbus_destroy(bus);
	return r;
}

#define CEILING_KIND_FILE "/run/ktest-ipcbus-ceiling-kind"
#define CEILING_RESULT_FILE "/run/ktest-ipcbus-ceiling-result"

static bool ceiling_start_unit(const char*name){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int manager=new_bus();
	bool good=false;
	if(args&&manager>=0){
		ipcbus_value_set(args,"name",ipcbus_value_string(name));
		good=!ipcbus_call_method(manager,"/system/esysmgr","Start",args,
			&result)&&result.status>=0;
		if(!good)printf("  ceiling start %s failed: errno=%d status=%d\n",
			name,errno,result.status);
	}
	if(manager>=0){
		if(result.handle)ipcbus_result_release(manager,&result);
		ipcbus_destroy(manager);
	}
	ipcbus_value_free(args);
	return good;
}

static bool ceiling_stop_unit(const char*name){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int manager=new_bus();
	bool good=false;
	if(args&&manager>=0){
		ipcbus_value_set(args,"name",ipcbus_value_string(name));
		good=!ipcbus_call_method(manager,"/system/esysmgr","Stop",args,
			&result)&&result.status>=0;
	}
	if(manager>=0){
		if(result.handle)ipcbus_result_release(manager,&result);
		ipcbus_destroy(manager);
	}
	ipcbus_value_free(args);
	return good;
}

static bool ceiling_write_kind(long kind){
	char text[16];
	int fd;
	if((fd=open(CEILING_KIND_FILE,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return false;
	int len=snprintf(text,sizeof(text),"%ld\n",kind);
	bool good=len>0&&write(fd,text,(size_t)len)==len;
	close(fd);
	return good;
}

static int ceiling_read_kind(void){
	char text[16]={0},*end;
	int fd;
	ssize_t len;
	long kind;
	if((fd=open(CEILING_KIND_FILE,O_RDONLY|O_CLOEXEC))<0)return -1;
	len=read(fd,text,sizeof(text)-1);
	close(fd);
	if(len<=0)return -1;
	kind=strtol(text,&end,10);
	return end==text||kind<CEILING_METHOD||kind>CEILING_EVENT?-1:(int)kind;
}

static int ceiling_grant_high_helper(void){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct original[2]={0},limited[2]={0};
	struct ipcbus_info info={0};
	ceiling_case tc={"grant",CEILING_METHOD,CEILING_GRANT};
	int caller=-1,ready[2]={-1,-1},go[2]={-1,-1},result_fd[2]={-1,-1};
	char result='1',ready_byte;
	pid_t child=-1;
	int status=0;
	void*pool=MAP_FAILED,*remap=MAP_FAILED;
	bool good=false;
	int kind=ceiling_read_kind();
	unsigned word=CAP_IPC_OWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_IPC_OWNER%32U);
	if(capget(&header,original)<0)goto out;
	memcpy(limited,original,sizeof(limited));
	limited[word].effective&=~mask;
	if(capset(&header,limited)<0)goto out;
	if(kind<0||(caller=new_bus())<0||ipcbus_sys_ctl(caller,IPCBUS_CTL_INFO,&info)<0)
		goto out;
	tc.kind=(ceiling_case_kind)kind;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	if(pool==MAP_FAILED||pipe(ready)||pipe(go)||pipe(result_fd)||(child=fork())<0)
		goto out;
	if(!child){
		close(ready[0]);close(go[1]);close(result_fd[0]);
		ceiling_child(caller,ready[1],go[0],result_fd[1],CEILING_GRANT,
			NULL,NULL,info.pool_size);
	}
	close(ready[1]);ready[1]=-1;
	close(go[0]);go[0]=-1;
	close(result_fd[1]);result_fd[1]=-1;
	if(read(ready[0],&ready_byte,1)!=1)goto out;
	remap=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,caller,0);
	if(remap==MAP_FAILED)goto out;
	good=ceiling_perform(&tc,caller,go[1],result_fd[0],child,0,remap,info.pool_size);
	child=-1;
	result=good?'0':'1';
	if(!good)printf("  ceiling grant helper failed kind=%d\n",kind);
out:
	if(child>0){(void)write(go[1],"x",1);waitpid(child,&status,0);}
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(go[0]>=0)close(go[0]);
	if(go[1]>=0)close(go[1]);
	if(result_fd[0]>=0)close(result_fd[0]);
	if(result_fd[1]>=0)close(result_fd[1]);
	if(remap!=MAP_FAILED)munmap(remap,info.pool_size);
	if(pool!=MAP_FAILED)munmap(pool,info.pool_size);
	if(caller>=0)ipcbus_destroy(caller);
	if((kind= open(CEILING_RESULT_FILE,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))>=0){
		(void)write(kind,&result,1);close(kind);
	}
	return good?0:1;
}

static int ceiling_grant_start(const char*arg){
	char*end;
	long kind;
	char result=1;
	int fd=-1;
	if(strncmp(arg,"grant-start:",12))return -1;
	kind=strtol(arg+12,&end,10);
	if(*end||kind<CEILING_METHOD||kind>CEILING_EVENT||!ceiling_write_kind(kind))return 1;
	unlink(CEILING_RESULT_FILE);
	if(!ceiling_start_unit("test-role-ipcbus-grant")){
		unlink(CEILING_KIND_FILE);
		return 1;
	}
	for(unsigned attempt=0;attempt<100;attempt++){
		if((fd=open(CEILING_RESULT_FILE,O_RDONLY|O_CLOEXEC))>=0){
			if(read(fd,&result,1)!=1){
				close(fd);
				usleep(10000);
				continue;
			}
			close(fd);
			if(!ceiling_stop_unit(CEILING_GRANT_UNIT))result=1;
			unlink(CEILING_KIND_FILE);
			unlink(CEILING_RESULT_FILE);
			return result=='0'?0:1;
		}
		usleep(10000);
	}
	printf("  ceiling grant helper timed out kind=%ld\n",kind);
	unlink(CEILING_KIND_FILE);
	return result=='0'?0:1;
}

int ipcbus_exec_cred_helper(int argc,char**argv){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,.pid=0,
	};
	struct __user_cap_data_struct original[2]={0},dropped[2]={0};
	struct ipcbus_info info={0};
	void*pool;
	char*end;
	int bus;
	unsigned word=CAP_FOWNER/32U;
	uint32_t mask=UINT32_C(1)<<(CAP_FOWNER%32U);
	if(argc!=3)return 1;
	if(!strncmp(argv[2],"grant-start:",12))return ceiling_grant_start(argv[2]);
	if(!strcmp(argv[2],"grant-high"))return ceiling_grant_high_helper();
	bus=(int)strtol(argv[2],&end,10);
	if(*end||bus<0||ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&info)<0)return 2;
	pool=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0);
	if(pool==MAP_FAILED)return 3;
	if(capget(&header,original)<0||!(original[word].effective&mask)){
		munmap(pool,info.pool_size);
		return 4;
	}
	/* A successful no-op capset in a child must not revoke the parent. */
	if(capset(&header,original)<0){
		munmap(pool,info.pool_size);
		return 5;
	}
	memcpy(dropped,original,sizeof(dropped));
	dropped[word].effective&=~mask;
	if(capset(&header,dropped)<0){
		munmap(pool,info.pool_size);
		return 6;
	}
	errno=0;
	void*remap=mmap(NULL,info.pool_size,PROT_READ,MAP_SHARED,bus,0);
	bool denied=remap==MAP_FAILED&&errno==EACCES;
	munmap(pool,info.pool_size);
	return denied?0:7;
}

static void test_queued_record_credentials(void){
	int bus=new_bus(),r;
	check(!run_as(queued_cred_drop),
		"a root-only queued event is rejected after its maker drops privileges");
	check(!run_as(queued_receiver_drop),
		"a receiver cannot take queued calls after dropping its credentials");
	check(!queued_cred_inherited(),
		"a forked receiver's queued event is rejected after its credential drop");
	check(!queued_cred_maker_exit(),
		"queued records from an exited maker are rejected on delivery");
	check(bus>=0&&!ipcbus_set_policy(bus,QUEUED_CRED_PATH "/groups",1002,-1),
		"root gives the group fixture its path");
	if((r=run_as(queued_cred_group_change)))printf("  group change failed at %d\n",r);
	check(!r,"a queued event is rejected after its subscription group is dropped");
	if(bus>=0){
		(void)ipcbus_remove_policy(bus,QUEUED_CRED_PATH "/groups");
		ipcbus_destroy(bus);
	}
}

/* ----------------------------------------------------------------- busctl */

#define BUSCTL_OUT "/tmp/busctl-out"

/*
 * busctl with argv, its output in BUSCTL_OUT, waited for unless pid is
 * asked for: its exit status, -1 when it did not exit.
 */
static int busctl(char*const*argv,pid_t*pid){
	char*envp[]={"PATH=/bin:/sbin","HOME=/",NULL};
	int status=0;
	pid_t p=fork();
	if(!p){
		int fd=open(BUSCTL_OUT,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
		if(fd<0||dup2(fd,1)<0)_exit(126);
		execve("/bin/busctl",argv,envp);
		_exit(127);
	}
	if(p<0)return -1;
	if(pid){
		*pid=p;
		return 0;
	}
	if(waitpid(p,&status,0)!=p||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

// what busctl printed, all of it
static bool busctl_said(const char*want){
	static char buf[1024];
	ssize_t n;
	int fd=open(BUSCTL_OUT,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	n=read(fd,buf,sizeof(buf)-1);
	close(fd);
	buf[n>0?n:0]=0;
	if(strcmp(buf,want))printf("  busctl said: %s",buf);
	return !strcmp(buf,want);
}

static bool busctl_said_part(const char*part){
	static char buf[8192];
	size_t keep=0,len=strlen(part);
	ssize_t n;
	bool found=!len;
	int fd=open(BUSCTL_OUT,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	if(len>=sizeof(buf)){
		close(fd);
		return false;
	}
	while(!found&&(n=read(fd,buf+keep,sizeof(buf)-keep-1))>0){
		size_t used=keep+(size_t)n;
		buf[used]=0;
		if(strstr(buf,part)){
			found=true;
			break;
		}
		keep=used<len-1?used:len-1;
		memmove(buf,buf+used-keep,keep);
	}
	close(fd);
	return found;
}

static void test_busctl(int bus){
	static char*stats[]={"busctl","--json","stats",NULL};
	static char*list[]={"busctl","list","/",NULL};
	static char*ping[]={"busctl","--json","call","/bus","Ping",
		"{\"a\":[1,2.5,\"x\",true,null],\"b\":{\"$blob\":\"AAEC\"},\"c\":{\"$int\":\"9007199254740993\"}}",NULL};
	static char*word[]={"busctl","call","/bus","Ping","hello",NULL};
	static char*nowhere[]={"busctl","call","/ktest/nowhere","X",NULL};
	static char*bad[]={"busctl","frobnicate",NULL};
	static char*serve[]={"busctl","serve",PATH "/busctl","Echo","{\"served\":1}",NULL};
	static char*wait[]={"busctl","--timeout","300000","wait",PATH "/busctl","Echo",NULL};
	static char*introspect[]={"busctl","introspect","/bus",NULL};
	ipcbus_result res={0};
	pid_t server=-1;
	int64_t served=0;
	check(!busctl(stats,NULL)&&busctl_said_part("\"entries\":"),"busctl stats says what the kernel holds");
	check(!busctl(list,NULL)&&busctl_said_part("/bus/Ping")&&busctl_said_part("kernel"),"busctl list names the bus and kernel paths");
	check(!busctl(introspect,NULL)&&busctl_said_part("ListPage"),"busctl introspect says what is at a path");
	check(!busctl(ping,NULL)&&busctl_said("{\"status\":0,\"value\":{\"a\":[1,2.5,\"x\",true,null],"
		"\"b\":{\"$blob\":\"AAEC\"},\"c\":{\"$int\":\"9007199254740993\"}}}\n"),
		"busctl call sends JSON as a value and prints the answer back as JSON, bytes and large integers too");
	check(!busctl(word,NULL)&&busctl_said("\"hello\"\n"),"a word that is not JSON goes as a string");
	check(busctl(nowhere,NULL)==1,"a call to nothing fails");
	check(busctl(bad,NULL)==2,"a command there is not is told apart");
	check(!busctl(serve,&server)&&!busctl(wait,NULL),"busctl serve answers for a method, and busctl wait sees it come");
	check(!ipcbus_call_method(bus,PATH "/busctl","Echo",NULL,&res)&&ipcbus_view_int(ipcbus_view_get(res.value,"served"),&served)&&served==1,
		"with the answer it was given");
	ipcbus_result_release(bus,&res);
	if(server>0){
		kill(server,SIGTERM);
		waitpid(server,NULL,0);
	}
	unlink(BUSCTL_OUT);
}

static void test_self_call(void){
	int bus=new_bus();
	ipcbus_create_method(bus,PATH,"Self",self_method,NULL);
	done=false;
	ipcbus_call_method_async(bus,PATH,"Self",NULL,0,on_done,NULL);
	check(poll_until(bus,&done,2000)&&last.status==5,"a bus can call its own method asynchronously");
	check(self_result<0&&self_errno==EDEADLK,"but a synchronous call to itself from its dispatch is refused");
	ipcbus_destroy(bus);
}

/*
 * A user's pinned pools, 64 MiB of them, sixteen of the largest: the next is
 * EDQUOT, and one closed makes room for it again.
 */
static int as_pool_filler(void){
	int fds[17],n=0,r=0;
	if(setgroups(0,NULL)||setresgid(1006,1006,1006)||setresuid(1006,1006,1006))return 1;
	for(;n<16;n++)if((fds[n]=ipcbus_sys_create(0,IPCBUS_POOL_MAX))<0)break;
	if(n<16)r=2;
	else if(ipcbus_sys_create(0,IPCBUS_POOL_MAX)>=0||errno!=EDQUOT)r=3;
	else{
		close(fds[0]);
		if((fds[0]=ipcbus_sys_create(0,IPCBUS_POOL_MAX))<0)r=4;
	}
	return r;
}

#define BYTES_PATH "/ktest/bytes"
#define BYTES_VALUE 60000U

#define BYTES_HELD 300U

/*
 * As one user, properties of a big value and a big description each, the
 * name of each from first on: as many as there is room for, to_the_end,
 * or else BYTES_HELD, held until told through hold when there is one. A
 * process has too few descriptors for the user's whole room, so two share
 * it.
 */
static int as_bytes_filler(unsigned first,bool to_the_end,int ready,int hold){
	char name[16],c,*big=malloc(BYTES_VALUE+1);
	ipcbus_value*v;
	unsigned n=0;
	int bus,prop,r=0;
	if(!big)return 1;
	memset(big,'x',BYTES_VALUE);
	big[BYTES_VALUE]=0;
	v=ipcbus_value_string(big);
	free(big);
	if(!v||setgroups(0,NULL)||setresgid(1008,1008,1008)||setresuid(1008,1008,1008))return 1;
	if((bus=new_bus())<0)return 2;
	for(errno=0;n<(to_the_end?BYTES_HELD*2:BYTES_HELD);n++){
		snprintf(name,sizeof(name),"b%u",first+n);
		if((prop=ipcbus_create_property(bus,BYTES_PATH,name,0,v,NULL,NULL))<0||ipcbus_describe(prop,v)<0)break;
	}
	// 64 MiB in all, about five hundred properties, and then no more
	if(to_the_end){
		if(n==BYTES_HELD*2||errno!=EDQUOT||n+BYTES_HELD<500)r=5;
	}else if(n<BYTES_HELD)r=3;
	else if(hold>=0&&(write(ready,"",1)!=1||read(hold,&c,1)!=1))r=4;
	if(r)fprintf(stderr,"  %u made, then: %s\n",n,strerror(errno));
	ipcbus_destroy(bus);
	ipcbus_value_free(v);
	return r;
}

static void test_bytes_quota(int bus){
	int ready[2],hold[2],holder_status=0,status=-1;
	pid_t holder,filler;
	char c;
	if(pipe(ready)||pipe(hold))return;
	if(!(holder=fork())){
		close(ready[0]);
		close(hold[1]);
		_exit(as_bytes_filler(0,false,ready[1],hold[0]));
	}
	close(ready[1]);
	close(hold[0]);
	if(holder>0&&read(ready[0],&c,1)==1){
		if(!(filler=fork()))_exit(as_bytes_filler(BYTES_HELD,true,-1,-1));
		if(filler<0||waitpid(filler,&status,0)!=filler||!WIFEXITED(status))status=-1;
		else status=WEXITSTATUS(status);
	}
	if(write(hold[1],"",1)!=1&&holder>0)kill(holder,SIGKILL);
	if(holder>0)waitpid(holder,&holder_status,0);
	close(ready[0]);
	close(hold[1]);
	check(!status&&WIFEXITED(holder_status)&&!WEXITSTATUS(holder_status),"what a user's names keep in values and descriptions counts against it");
	if(status||!WIFEXITED(holder_status)||WEXITSTATUS(holder_status))
		printf("  bytes quota: filler %d, holder %d\n",status,WIFEXITED(holder_status)?WEXITSTATUS(holder_status):-1);
	// all of it given back: as much as the holder had fits again
	if(!(filler=fork()))_exit(as_bytes_filler(0,false,-1,-1));
	status=-1;
	if(filler>0&&waitpid(filler,&status,0)==filler&&WIFEXITED(status))status=WEXITSTATUS(status);
	check(!status&&listed_under(bus,BYTES_PATH)==0,"and comes back as they go");
}

#define SHARE_PATH "/ktest/share"
#define SHARE_PAYLOAD 40000U

static int32_t on_hold(int b,ipcbus_call*call,const ipcbus_message*m,void*ud){
	(void)b;(void)call;(void)m;(void)ud;
	return 0;
}

static void on_async_ignored(int b,int async,const ipcbus_message*m,void*ud){
	(void)b;(void)async;(void)m;(void)ud;
}

// as uid, big calls to a server that reads none of them: how many it got in before none would go
static int share_caller(uid_t uid){
	char*big=malloc(SHARE_PAYLOAD+1);
	ipcbus_value*v;
	int bus,n=0;
	if(!big)return 100;
	memset(big,'s',SHARE_PAYLOAD);
	big[SHARE_PAYLOAD]=0;
	v=ipcbus_value_string(big);
	free(big);
	if(!v||setgroups(0,NULL)||setresgid(uid,uid,uid)||setresuid(uid,uid,uid)||(bus=new_bus())<0)return 101;
	for(errno=0;n<16&&ipcbus_call_method_async(bus,SHARE_PATH,"Hold",v,0,on_async_ignored,NULL)>=0;n++);
	if(n==16||errno!=ENOBUFS)return 102;
	ipcbus_value_free(v);
	return n;
}

static int cancelled_error;

static void on_cancelled(int b,int async,const ipcbus_message*m,void*ud){
	(void)b;(void)async;(void)ud;
	cancelled_error=m->error;
}

// a call's time is known to one waiting with epoll, and one not answered hears the bus go
static void test_async_ends(void){
	int server=new_bus(),client=new_bus(),left;
	ipcbus_set_timeout(client,5000);
	left=ipcbus_timeout(client);
	check(server>=0&&client>=0&&left==-1&&ipcbus_create_method(server,SHARE_PATH,"Hold",on_hold,NULL)>=0&&
		ipcbus_call_method_async(client,SHARE_PATH,"Hold",NULL,0,on_cancelled,NULL)>=0&&
		(left=ipcbus_timeout(client))>=0&&left<=5000,"the time left of a call waited on is told");
	cancelled_error=0;
	check(!ipcbus_destroy(client)&&cancelled_error==ECANCELED,"and a bus destroyed ends its calls with ECANCELED");
	ipcbus_destroy(server);
}

static void test_pool_share(void){
	int server=new_bus(),status,first=-9,second=-9;
	pid_t pid;
	// a server that never reads what comes: what callers send stays in its pool
	int method=ipcbus_create_method(server,SHARE_PATH,"Hold",on_hold,NULL);

	check(server>=0&&method>=0&&!ipcbus_chmod(method,0555),"a server that reads nothing");
	if((pid=fork())==0)_exit(share_caller(1011));
	if(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status))first=WEXITSTATUS(status);
	if((pid=fork())==0)_exit(share_caller(1012));
	if(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status))second=WEXITSTATUS(status);
	if(first<1||second<1)printf("  pool share: first %d, second %d\n",first,second);
	check(first>=1&&first<=3&&second>=1&&second<=3,"one user's calls take half its server's pool at most, and another's still go");
	ipcbus_destroy(server);
}

#define PREFIX_HELD 300U

/*
 * As one user, subscriptions to prefixes: PREFIX_HELD of them, held until
 * told through hold, or as many as there is room for, which is about five
 * hundred in all, about as many as one process has descriptors for.
 */
static int as_prefix_filler(bool to_the_end,int ready,int hold){
	char prefix[32],c;
	unsigned n=0;
	int bus,r=0;
	if(setgroups(0,NULL)||setresgid(1009,1009,1009)||setresuid(1009,1009,1009))return 1;
	if((bus=new_bus())<0)return 2;
	for(errno=0;n<PREFIX_HELD;n++){
		snprintf(prefix,sizeof(prefix),"/ktest/prefix/%c%u",to_the_end?'b':'a',n);
		if(ipcbus_subscribe_prefix(bus,prefix,on_nothing,NULL)<0)break;
	}
	if(to_the_end){
		if(n==PREFIX_HELD||errno!=EDQUOT||n+PREFIX_HELD<400)r=3;
	}else if(n<PREFIX_HELD)r=4;
	else if(write(ready,"",1)!=1||read(hold,&c,1)!=1)r=5;
	if(r)fprintf(stderr,"  %u subscribed, then: %s\n",n,strerror(errno));
	ipcbus_destroy(bus);
	return r;
}

static void test_prefix_quota(void){
	int ready[2],hold[2],holder_status=0,status=-1;
	pid_t holder,filler;
	char c;
	if(pipe(ready)||pipe(hold))return;
	if(!(holder=fork())){
		close(ready[0]);
		close(hold[1]);
		_exit(as_prefix_filler(false,ready[1],hold[0]));
	}
	close(ready[1]);
	close(hold[0]);
	if(holder>0&&read(ready[0],&c,1)==1){
		if(!(filler=fork()))_exit(as_prefix_filler(true,-1,-1));
		if(filler<0||waitpid(filler,&status,0)!=filler||!WIFEXITED(status))status=-1;
		else status=WEXITSTATUS(status);
	}
	if(write(hold[1],"",1)!=1&&holder>0)kill(holder,SIGKILL);
	if(holder>0)waitpid(holder,&holder_status,0);
	close(ready[0]);
	close(hold[1]);
	check(!status&&WIFEXITED(holder_status)&&!WEXITSTATUS(holder_status),"a user subscribes to about five hundred prefixes at most");
	if(status||!WIFEXITED(holder_status)||WEXITSTATUS(holder_status))
		printf("  prefix quota: filler %d, holder %d\n",status,WIFEXITED(holder_status)?WEXITSTATUS(holder_status):-1);
}

static void test_pool_quota(void){
	int status=0;
	pid_t pid=fork();
	if(!pid)_exit(as_pool_filler());
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"a user's buses pin no more than their quota of pool, and get it back as they close");
	if(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status))printf("  pool quota child: %d\n",WEXITSTATUS(status));
}

#define REVOKED PATH "-revoked"
#define REVOKED_EVENTS PATH "-revoked-events"
#define REVOKED_BIG 4096
#define REVOKED_WAITING 40
#define REVOKED_CALLER 1003
#define REVOKED_SERVER 65534

typedef struct revoked_seen{
	unsigned calls,writes,events;
	uint32_t uid;
}revoked_seen;

static revoked_seen revoked;

static int32_t revoked_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus,(void)call,(void)ud;
	revoked.calls++;
	revoked.uid=msg->uid;
	return 0;
}

static int32_t revoked_write(int bus,int property,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus,(void)property,(void)ud;
	if(call){
		revoked.writes++;
		revoked.uid=msg->uid;
	}
	return 0;
}

static void revoked_event(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus,(void)sub,(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT)revoked.events++;
}

// serves until the test closes its end, after changing its ids for good or there and back
static void revoked_server(bool back,int ready,int stop,int report){
	int bus=new_bus(),closed=0;
	ipcbus_value*value=ipcbus_value_int(0);
	// a call takes the execute bit
	if(bus<0||!value||ipcbus_set_mode(bus,0777)<0||
		ipcbus_create_method(bus,REVOKED,"Call",revoked_method,NULL)<0||
		ipcbus_create_property(bus,REVOKED,"Value",IPCBUS_PROP_REVIEW,value,revoked_write,NULL)<0||
		ipcbus_subscribe(bus,REVOKED_EVENTS,"Changed",revoked_event,NULL)<0)_exit(1);
	if(back?seteuid(REVOKED_SERVER)||seteuid(0):
		setresgid(REVOKED_SERVER,REVOKED_SERVER,REVOKED_SERVER)||
		setresuid(REVOKED_SERVER,REVOKED_SERVER,REVOKED_SERVER))_exit(2);
	if(write(ready,"r",1)!=1)_exit(3);
	test_wait_while(!closed){
		struct pollfd fds[2]={{.fd=bus,.events=POLLIN},{.fd=stop,.events=POLLIN}};
		if(poll(fds,2,-1)<0&&errno!=EINTR)_exit(4);
		closed=fds[1].revents!=0;
		(void)ipcbus_poll(bus,0);
	}
	_exit(write(report,&revoked,sizeof(revoked))!=sizeof(revoked));
}

// calls and writes as another user: 1 the call was answered, 2 the write was
static void revoked_caller(void){
	int bus,answered=0;
	ipcbus_result res={0};
	ipcbus_value*value=ipcbus_value_int(1);
	if(setresgid(REVOKED_CALLER,REVOKED_CALLER,REVOKED_CALLER)||
		setresuid(REVOKED_CALLER,REVOKED_CALLER,REVOKED_CALLER)||!value||(bus=new_bus())<0)_exit(16);
	ipcbus_set_timeout(bus,1000);
	if(!ipcbus_call_method(bus,REVOKED,"Call",NULL,&res)&&!res.status)answered|=1;
	if(!ipcbus_write_property(bus,REVOKED,"Value",value))answered|=2;
	_exit(answered);
}

static void test_revoked_server(bool back){
	int ready[2],stop[2],report[2],status=0,answered=0,channel;
	int bus=new_bus();
	revoked_seen seen={0};
	pid_t server,caller;
	char byte;
	if(bus<0||ipcbus_set_mode(bus,0666)<0||(channel=ipcbus_create_channel(bus,REVOKED_EVENTS,"Changed"))<0||
		pipe2(ready,O_CLOEXEC)||pipe2(stop,O_CLOEXEC)||pipe2(report,O_CLOEXEC)){
		check(false,"set up a server that changes its ids");
		return;
	}
	server=fork();
	if(!server){
		close(stop[1]);
		revoked_server(back,ready[1],stop[0],report[1]);
	}
	close(ready[1]);
	close(stop[0]);
	close(report[1]);
	check(server>0&&read(ready[0],&byte,1)==1,"the server changes its ids after it registers");
	check(!ipcbus_send_channel(channel,NULL),"an event is sent to it");
	caller=fork();
	if(!caller){
		close(stop[1]);
		revoked_caller();
	}
	if(caller>0&&waitpid(caller,&status,0)==caller&&WIFEXITED(status))answered=WEXITSTATUS(status);
	close(stop[1]);
	check(read(report[0],&seen,sizeof(seen))==sizeof(seen),"the server reports what reached it");
	if(server>0)(void)waitpid(server,&status,0);
	if(back){
		check(answered==3,"a server that can map its pool again answers another user");
		check(seen.calls==1&&seen.writes==1&&seen.events==1&&seen.uid==REVOKED_CALLER,
			"and sees who called it");
	}else{
		check(!answered,"nothing is answered by a server that cannot read its pool");
		check(!seen.calls&&!seen.writes&&!seen.events,"no callback of it sees a message it cannot read");
	}
	if(back?seen.calls!=1||seen.writes!=1||seen.events!=1:seen.calls||seen.writes||seen.events)
		printf("  revoked server: calls %u writes %u events %u uid %u\n",seen.calls,seen.writes,seen.events,seen.uid);
	close(ready[0]);
	close(report[0]);
	ipcbus_destroy(bus);
}

static int32_t revoked_big(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_value*value=ipcbus_value_string(ud);
	(void)bus,(void)msg;
	int result=value?ipcbus_reply(call,0,value):-1;
	ipcbus_value_free(value);
	return result<0?-ENOMEM:0;
}

typedef struct revoked_done{
	bool done;
	int error;
	int status;
	unsigned calls;
}revoked_done;

static void revoked_answer(int bus,int async,const ipcbus_message*msg,void*ud){
	revoked_done*done=ud;
	(void)bus,(void)async;
	done->done=true;
	done->error=msg->error;
	done->status=msg->status;
	done->calls++;
}

// reads answers too long to come in line, after it can no longer map its pool
static void revoked_reader(void){
	int bus=new_bus(),failed=0;
	ipcbus_result res={0};
	revoked_done done={0};
	struct ipcbus_info held={0},given={0};
	if(bus<0||ipcbus_call_method(bus,REVOKED,"Big",NULL,&res)||
		!ipcbus_view_string(res.value,NULL)||ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&held))_exit(16);
	ipcbus_result_release(bus,&res);
	// there and back: the refused receive still carries the release
	if(seteuid(REVOKED_CALLER))_exit(17);
	errno=0;
	if(ipcbus_poll(bus,0)!=-1||errno!=EACCES)failed|=8;
	if(seteuid(0)||ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&given))_exit(17);
	if(given.pool_used>=held.pool_used)failed|=8;
	for(int i=0;i<REVOKED_WAITING;i++)
		if(ipcbus_call_method_async(bus,REVOKED,"Big",NULL,0,revoked_answer,&done)<0)_exit(17);
	if(setresgid(REVOKED_CALLER,REVOKED_CALLER,REVOKED_CALLER)||
		setresuid(REVOKED_CALLER,REVOKED_CALLER,REVOKED_CALLER))_exit(17);
	// 32 callbacks in one poll at most
	if(ipcbus_poll(bus,0)!=32||ipcbus_poll(bus,0)!=REVOKED_WAITING-32)failed|=32;
	if(!poll_until(bus,&done.done,TEST_WAIT_MS)||done.error!=EACCES)failed|=1;
	errno=0;
	if(ipcbus_call_method(bus,REVOKED,"Big",NULL,&res)!=-1||errno!=EACCES)failed|=2;
	errno=0;
	if(ipcbus_read_property(bus,REVOKED,"Large",&res)!=-1||errno!=EACCES)failed|=4;
	_exit(failed);
}

static void test_revoked_reader(void){
	static char big[REVOKED_BIG+1];
	int status=0,failed=16;
	int bus=new_bus();
	ipcbus_value*value;
	pid_t reader;
	memset(big,'x',REVOKED_BIG);
	value=ipcbus_value_string(big);
	if(bus<0||!value||ipcbus_set_mode(bus,0777)<0||
		ipcbus_create_method(bus,REVOKED,"Big",revoked_big,big)<0||
		ipcbus_create_property(bus,REVOKED,"Large",IPCBUS_PROP_READONLY,value,NULL,NULL)<0){
		check(false,"serve long answers");
		return;
	}
	reader=fork();
	if(!reader)revoked_reader();
	test_wait_while(reader>0&&!waitpid(reader,&status,WNOHANG))(void)ipcbus_poll(bus,10);
	if(reader>0&&WIFEXITED(status))failed=WEXITSTATUS(status);
	check(!(failed&16),"long answers come through the pool");
	check(!(failed&8),"a receive refused for its ids still gives back what it was to release");
	check(!(failed&1),"an asynchronous answer nobody can read fails the call");
	check(!(failed&32),"calls that wait fail a poll's worth at a time");
	check(!(failed&2),"a call whose answer cannot be read fails");
	check(!(failed&4),"a property that cannot be read fails");
	if(failed)printf("  revoked reader: %d\n",failed);
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
}

// gives no answer itself, so dispatch leaves one for a receive our ids no longer allow
static int32_t revoked_leave(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	(void)bus,(void)call,(void)msg,(void)ud;
	revoked.calls++;
	return seteuid(REVOKED_SERVER)?-EPERM:9;
}

static void revoked_late_server(int ready,int stop){
	int bus=new_bus();
	char byte;
	// a call takes the execute bit
	if(bus<0||ipcbus_set_mode(bus,0777)<0||
		ipcbus_create_method(bus,REVOKED,"Late",revoked_leave,NULL)<0||write(ready,"r",1)!=1)_exit(1);
	test_wait_while(!revoked.calls)if(ipcbus_poll(bus,10)<0)_exit(2);
	errno=0;
	if(ipcbus_poll(bus,0)!=-1||errno!=EACCES||write(ready,"r",1)!=1||read(stop,&byte,1)!=1)_exit(3);
	// back again: the first poll sends the answer, the second has none left
	if(seteuid(0)||ipcbus_poll(bus,0)<0||ipcbus_poll(bus,0)<0||write(ready,"r",1)!=1)_exit(4);
	(void)!read(stop,&byte,1);
	_exit(revoked.calls!=1);
}

static void test_revoked_reply(void){
	int ready[2],stop[2],status=0,bus=-1;
	revoked_done done={0};
	bool called,back;
	pid_t server;
	char byte;
	if(pipe2(ready,O_CLOEXEC)||pipe2(stop,O_CLOEXEC)){
		check(false,"set up a server that leaves its ids in a callback");
		return;
	}
	server=fork();
	if(!server){
		close(stop[1]);
		revoked_late_server(ready[1],stop[0]);
	}
	close(ready[1]);
	close(stop[0]);
	called=server>0&&read(ready[0],&byte,1)==1&&(bus=new_bus())>=0&&
		ipcbus_call_method_async(bus,REVOKED,"Late",NULL,0,revoked_answer,&done)>=0;
	check(called,"call a server that leaves its ids in the callback");
	if(!called){
		if(server>0)kill(server,SIGKILL);
		goto out;
	}
	check(read(ready[0],&byte,1)==1&&ipcbus_poll(bus,0)>=0&&!done.calls,
		"an answer refused with the bus does not go");
	back=write(stop[1],"r",1)==1&&read(ready[0],&byte,1)==1;
	check(back,"the server takes its ids back");
	if(back)(void)poll_until(bus,&done.done,2000);
	(void)ipcbus_poll(bus,0);
	check(done.calls==1&&!done.error&&done.status==9,"and its answer goes then, once");
out:
	close(stop[1]);
	close(ready[0]);
	if(server>0)check(waitpid(server,&status,0)==server&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the server was called once");
	if(status)printf("  revoked reply: status %#x\n",(unsigned)status);
	if(bus>=0)ipcbus_destroy(bus);
}

static int r36_method_up;
static int r36_name_up;
static int r36_prop_events;

static void on_r36_method_watch(int bus,int handle,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)handle;(void)opaque;
	if(msg->type==IPCBUS_MSG_UP)r36_method_up++;
}

static void on_r36_name_watch(int bus,int handle,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)handle;(void)opaque;
	if(msg->type==IPCBUS_MSG_UP&&msg->name&&!strcmp(msg->name,"Mode0111"))
		r36_name_up++;
}

static void on_r36_prop_watch(int bus,int handle,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)handle;(void)opaque;
	if(msg->name&&!strcmp(msg->name,"LateCapProp"))
		r36_prop_events++;
}

static void test_r36_watch_method_0111_and_caps(int bus){
	int ready_pipe[2]={-1,-1},done_pipe[2]={-1,-1};
	int method=-1,prop=-1,status=0;
	pid_t child=-1;
	ipcbus_value*one=ipcbus_value_int(1);
	ipcbus_value*two=ipcbus_value_int(2);
	bool mf1_ok=false,sf6_ok=false,sf7_ok=false;
	if(!one||!two||pipe(ready_pipe)<0||pipe(done_pipe)<0)goto out;

	/* MF1: non-root child with cleared caps watches not-yet-registered 0111 method + names */
	if((child=fork())==0){
		struct __user_cap_header_struct hdr={.version=_LINUX_CAPABILITY_VERSION_3,.pid=0};
		struct __user_cap_data_struct caps[2]={0};
		int cbus=-1,mw=-1,nw=-1,pw=-1;
		char byte='R';
		close(ready_pipe[0]);
		close(done_pipe[1]);
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0)_exit(11);
		if(capset(&hdr,caps)<0)_exit(12);
		cbus=ipcbus_create();
		if(cbus<0)_exit(13);
		r36_method_up=0;
		r36_name_up=0;
		r36_prop_events=0;
		mw=ipcbus_watch_method(cbus,PATH "/r36","Mode0111",on_r36_method_watch,NULL);
		nw=ipcbus_watch_names(cbus,PATH "/r36",on_r36_name_watch,NULL);
		/* SF7a: prefix watch installed BEFORE cap-gated property is created */
		pw=ipcbus_watch_properties(cbus,PATH "/r36",on_r36_prop_watch,NULL);
		if(mw<0||nw<0||pw<0)_exit(14);
		if(write(ready_pipe[1],&byte,1)!=1)_exit(15);
		if(read(done_pipe[0],&byte,1)!=1)_exit(16);
		for(int i=0;i<40&&(!r36_method_up||!r36_name_up);i++)
			ipcbus_poll(cbus,50);
		ipcbus_poll(cbus,100);
		int code=0;
		if(!r36_method_up)code|=1;
		if(!r36_name_up)code|=2;
		if(r36_prop_events)code|=4;
		ipcbus_close(pw);
		ipcbus_close(nw);
		ipcbus_close(mw);
		ipcbus_destroy(cbus);
		_exit(code);
	}
	close(ready_pipe[1]);ready_pipe[1]=-1;
	close(done_pipe[0]);done_pipe[0]=-1;
	char sig=0;
	if(child>0&&read(ready_pipe[0],&sig,1)==1){
		method=ipcbus_create_method_mode(bus,PATH "/r36","Mode0111",0111,srv_echo,NULL);
		prop=ipcbus_create_property(bus,PATH "/r36","LateCapProp",
			IPCBUS_PROP_CAP(CAP_FOWNER),one,NULL,NULL);
		if(prop>=0)(void)ipcbus_property_set(prop,two);
		sig='G';
		(void)write(done_pipe[1],&sig,1);
		if(waitpid(child,&status,0)==child&&WIFEXITED(status)){
			int rc=WEXITSTATUS(status);
			mf1_ok=(rc&3)==0;
			sf7_ok=(rc&4)==0;
		}
		child=-1;
	}
	if(prop>=0){
		/* SF6 & SF7b: inherited property fd after uid drop rejects PROPERTY_READER and PROPERTY_FLAGS */
		pid_t pchild=fork();
		if(pchild==0){
			if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0)_exit(21);
			errno=0;
			if(ipcbus_property_set_reader(prop,0,-1,0)>=0||errno!=EACCES)_exit(22);
			errno=0;
			if(ipcbus_property_set_flags(prop,0)>=0||errno!=EACCES)_exit(23);
			_exit(0);
		}
		if(pchild>0&&waitpid(pchild,&status,0)==pchild&&
			WIFEXITED(status)&&WEXITSTATUS(status)==0)
			sf6_ok=true;
	}
out:
	if(child>0)waitpid(child,&status,0);
	if(ready_pipe[0]>=0)close(ready_pipe[0]);
	if(ready_pipe[1]>=0)close(ready_pipe[1]);
	if(done_pipe[0]>=0)close(done_pipe[0]);
	if(done_pipe[1]>=0)close(done_pipe[1]);
	if(method>=0)ipcbus_close(method);
	if(prop>=0)ipcbus_close(prop);
	ipcbus_value_free(one);
	ipcbus_value_free(two);
	check(mf1_ok,"non-root method and names watches receive UP for a mode 0111 method");
	check(sf7_ok,"a prefix property watch installed before a cap-gated property stays silent without the cap");
	check(sf6_ok,"an inherited property fd rejects PROPERTY_READER and PROPERTY_FLAGS after uid drop");
}

void test_ipcbus(void){
	int bus,status=0,sub,keep;
	ipcbus_result res={0};
	pid_t child;
	printf("ktest: ipcbus\n");
	test_values();
	test_pool_mapping();
	test_property_copyout_spill();
	test_kernel_call_copyout_spill();
	test_received_snapshot();
	test_events();
	test_self_call();
	test_revoked_server(false);
	test_revoked_server(true);
	test_revoked_reader();
	test_revoked_reply();
	child=fork();
	if(!child)_exit(serve());
	bus=new_bus();
	check(bus>=0,"create the client bus");
	sub=ipcbus_subscribe(bus,PATH,"Ready",on_ready,NULL);
	check(sub>=0&&poll_until(bus,&ready,5000),"the server's Ready channel comes up");
	test_owner_bus(bus);
	test_kernel_method(bus);
	if(ready)test_calls(bus);
	if(ready)test_call_copyout_spill();
	if(ready){
		test_properties(bus,child);
		test_property_cap_batch(bus);
		test_property_batch_owner_ceiling();
		test_r36_watch_method_0111_and_caps(bus);
	}
	if(ready)test_watching(bus);
	if(ready)test_listing(bus,child);
	if(ready)test_errors(bus);
	if(ready)test_oneway(bus);
	test_property_many(bus);
	test_property_batch_ends(bus);
	test_default_modes(bus);
	check(!ipcbus_set_policy(bus,"/ktest/perm/mine",STRANGER,-1),
		"grant the permission fixture its private creation prefix");
	check(!ipcbus_set_policy(bus,BYTES_PATH,1008,-1),
		"grant the property-quota fixture its creation prefix");
	check(!ipcbus_set_policy(bus,"/ktest/hoard",1001,-1)&&!ipcbus_set_policy(bus,"/ktest/pass",1002,-1),
		"grant descriptor-quota fixtures separate creation prefixes");
	test_policy(bus);
	test_policy_queue(bus);
	test_busctl(bus);
	test_oneway_dropped();
	test_recv_abandon_race();
	test_object_lifetime_race();
	test_monitor_delegated(bus);
	test_answer_first(bus);
	test_fd_quota(bus);
	test_name_quota(bus);
	test_pool_quota();
	test_bytes_quota(bus);
	test_prefix_quota();
	test_pool_share();
	test_async_ends();
	test_deep_description(bus);
	test_name_tree(bus);
	test_perm(bus);
	test_default_perms();
	test_queued_reply_cap_drop();
	test_ceiling_authority_table();
	test_method_cap_and_mode();
	test_exec_cred_hooks();
	test_many_revoked_calls();
	test_shutdown_held_refs();
	test_queued_record_credentials();
	test_shared_names();
	test_activation(bus);
	test_policy_reply_bounded(bus);
	watch_hangups=0;
	ipcbus_watch_property(bus,PATH,"Open",on_watch,NULL);
	keep=ipcbus_watch_property(bus,PATH,"Keep",on_keep,NULL);
	errno=0;
	if(ipcbus_call_method(bus,PATH,"Die",NULL,&res)>=0)errno=0;
	if(errno!=ECONNRESET)printf("  the call to a dying server ended with: %s\n",strerror(errno));
	check(errno==ECONNRESET,"a server that dies fails the call it held");
	waitpid(child,&status,0);
	errno=0;
	check(ipcbus_call_method(bus,PATH,"Echo",NULL,&res)<0&&errno==ENOENT,"its methods are gone with it");
	errno=0;
	check(ipcbus_read_property(bus,PATH,"Open",&res)<0&&errno==ENOENT,"and so are its properties");
	test_wait_while(!watch_hangups||!method_hangups)ipcbus_poll(bus,100);
	check(watch_hangups==1,"a watcher hears its property go");
	check(method_hangups==1,"and a method's watcher hears it go");
	if(keep>=0)test_orphans(bus,keep);
	ipcbus_destroy(bus);
}
