/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include"../logd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<sys/prctl.h>
#include<sys/capability.h>
#include<poll.h>
#include<cJSON.h>
#include"../logcat.h"

#ifndef CAP_SYSLOG
#define CAP_SYSLOG 34
#endif

extern void logd_test_unix(void(*check)(bool,const char*));
extern void logd_test_fair_writers(void(*check)(bool,const char*));
extern void logd_test_lines(void(*check)(bool,const char*));
extern int logd_test_line_writer(void);
extern void logd_test_bus_stream(void(*check)(bool,const char*));
extern void logd_test_security_resume(logd*,void(*check)(bool,const char*));
extern void logd_test_security_sync(logd *store, void (*check)(bool, const char *));

static unsigned passed,failed;
static logd store;
static int bus;
static uint64_t fixture_time;

extern int logd_test_clock_gettime(clockid_t clock,struct timespec*value);
int logd_test_clock_gettime(clockid_t clock,struct timespec*value){
	if(clock!=CLOCK_MONOTONIC||!fixture_time)return clock_gettime(clock,value);
	value->tv_sec=fixture_time/1000000;
	value->tv_nsec=(fixture_time%1000000)*1000;
	return 0;
}

static void check(bool ok,const char*what){
	printf("%s: %s\n",ok?"pass":"FAIL",what);
	if(ok)passed++;else failed++;
}

static void pause_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(ms%1000)*1000000};
	nanosleep(&ts,NULL);
}

static int call(int b,const char*path,const char*method,ipcbus_value*args){
	ipcbus_result result={.timeout_ms=TEST_WAIT_MS};
	int r=ipcbus_call_method(b,path,method,args,&result);
	if(r<0)return -errno;
	r=result.status;
	ipcbus_result_release(b,&result);
	return r;
}

static int service(const char*method,const char*name){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	int r=call(bus,"/system/esysmgr",method,args);
	ipcbus_value_free(args);
	return r;
}

static bool service_stopped(const char*name){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={.timeout_ms=TEST_WAIT_MS};
	bool stopped=false;
	if(!args)return false;
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(ipcbus_call_method(bus,"/system/esysmgr","Get",args,&result)>=0){
		const char*status=ipcbus_view_string(ipcbus_view_get(result.value,"status"),NULL);
		stopped=result.status>=0&&status&&!strcmp(status,"stopped");
		ipcbus_result_release(bus,&result);
	}
	ipcbus_value_free(args);
	return stopped;
}

static ipcbus_value*message(const char*tag,int level,const char*text){
	ipcbus_value*v=ipcbus_value_map();
	ipcbus_value_set(v,"tag",ipcbus_value_string(tag));
	ipcbus_value_set(v,"level",ipcbus_value_int(level));
	ipcbus_value_set(v,"message",ipcbus_value_string(text));
	return v;
}

static int write_log(int b,const char*tag,int level,const char*text){
	ipcbus_value*v=message(tag,level,text);
	int r=call(b,AUX_LOG_PATH,"Write",v);
	ipcbus_value_free(v);
	return r;
}

static bool drop_effective_cap(unsigned cap){
	struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
	struct __user_cap_data_struct caps[2]={{0}};
	if(capget(&header,caps)<0||cap>=64)return false;
	if(cap<32)caps[0].effective&=~(1U<<cap);
	else caps[1].effective&=~(1U<<(cap-32));
	return capset(&header,caps)==0;
}

typedef struct collected{
	unsigned count;
	aux_log_record first,last;
	bool ordered;
}collected;

static void collect(const aux_log_record*r,void*opaque){
	collected*c=opaque;
	if(!c->count)c->first=*r,c->ordered=true;
	else if(c->last.seq>=r->seq)c->ordered=false;
	c->last=*r,c->count++;
}

static int read_logs(aux_log_query*q,collected*c,uint64_t*lost){
	int n;
	for(unsigned page=0;page<65;page++){
		uint64_t dropped=0;
		n=aux_log_read(bus,q,collect,c,&dropped);
		if(lost)*lost+=dropped;
		if(n<16)return n;
	}
	return -1;
}

static __attribute__((noinline)) collected find(const char*tag){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1,.tag=tag};
	collected c={0};
	read_logs(&q,&c,NULL);
	return c;
}

static aux_log_record sample(pid_t pid,const char*tag,const char*text){
	aux_log_record r={.pid=pid,.uid=pid,.level=AUX_LOG_INFO,.time=42};
	snprintf(r.tag,sizeof(r.tag),"%s",tag);
	snprintf(r.message,sizeof(r.message),"%s",text);
	strcpy(r.source,"client");
	return r;
}

static __attribute__((noinline)) void test_store(void){
	fixture_time=100000000;
	logd_source*a,*b;
	static aux_log_record quiet,busy;
	quiet=sample(10,"quiet","retained"),busy=sample(20,"busy","flood");
	logd_init(&store);
	a=logd_source_get(&store,&quiet);
	b=logd_source_get(&store,&busy);
	check(a&&b&&a!=b,"sources have independent budgets");
	logd_push(&store,&quiet);
	unsigned accepted=0;
	for(unsigned i=0;i<1000;i++)if(!logd_push(&store,&busy))accepted++;
	check(accepted==LOGD_BURST&&b->suppressed==1000-LOGD_BURST,"token bucket bounds a flood");
	b->summary=logd_now()-1000000;
	store.maintenance=logd_now()-1000000;
	logd_summaries(&store);
	bool summary=false;
	int summary_level=-1;
	for(unsigned i=0;i<LOGD_RECORDS;i++)if(strstr(store.ring[i].record.message,"968 messages suppressed")){
		summary=true;
		summary_level=store.ring[i].record.level;
	}
	check(summary&&!b->suppressed,"idle sources receive suppression summaries");
	check(summary,"flood produces a suppression summary");
	check(summary_level==AUX_LOG_INFO,
		"a suppressed run of informational records is summarised as information");
	static aux_log_record errors;
	logd_source*e;
	errors=sample(30,"errors","fault");
	errors.level=AUX_LOG_ERR;
	e=logd_source_get(&store,&errors);
	for(unsigned i=0;i<LOGD_BURST+5;i++)logd_push(&store,&errors);
	e->summary=logd_now()-1000000;
	store.maintenance=logd_now()-1000000;
	logd_summaries(&store);
	int error_level=-1;
	for(unsigned i=0;i<LOGD_RECORDS;i++)
		if(store.ring[i].source==e&&
			strstr(store.ring[i].record.message,"messages suppressed"))
			error_level=store.ring[i].record.level;
	check(error_level==AUX_LOG_ERR,
		"suppressed errors keep their severity in the summary");
	for(unsigned i=0;i<LOGD_RECORDS*3;i++){
		b->tokens=1;
		logd_push(&store,&busy);
	}
	bool retained=false;
	for(unsigned i=0;i<LOGD_RECORDS;i++)if(store.ring[i].record.seq&&store.ring[i].source==a)retained=true;
	check(retained&&b->records==LOGD_SOURCE_RECORDS,"one source cannot evict another source's history");
	uint64_t next=store.next;
	logd_clear(&store);
	check(store.next==next&&!b->records,"clear preserves monotonic sequence numbers");
	logd_kernel(&store,"[   12.345678] WARN: native kernel record\r\n");
	logd_kernel(&store,"3,99,12345679,-;linux kernel record\n");
	bool native=false,linux_record=false;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		aux_log_record*r=&store.ring[i].record;
		if(!strcmp(r->message,"native kernel record"))native=r->time==12345678&&r->level==AUX_LOG_WARN;
		if(!strcmp(r->message,"linux kernel record"))linux_record=r->time==12345679&&r->level==AUX_LOG_ERR;
	}
	check(native&&linux_record,"kernel import retains priority and microsecond timestamp");
	b->tokens=1;
	strcpy(busy.message,"bad\033[2J\xff\n");
	logd_push(&store,&busy);
	bool escaped=false;
	for(unsigned i=0;i<LOGD_RECORDS;i++)if(!strcmp(store.ring[i].record.message,"bad\\x1b[2J\\xff\\x0a"))escaped=true;
	check(escaped,"terminal controls and malformed UTF-8 are escaped");
	int fd=open("/tmp/logd-rotation",O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&ftruncate(fd,LOGD_FILE_SIZE-1)==0,"prepare a nearly full file target");
	if(fd>=0)close(fd);
	store.file_path="/tmp/logd-rotation";
	b->tokens=1;
	strcpy(busy.message,"rotated");
	logd_push(&store,&busy);
	struct stat current={0},old={0};
	bool rotated=stat("/tmp/logd-rotation",&current)==0&&stat("/tmp/logd-rotation.1",&old)==0&&
		current.st_size>0&&current.st_size<1024&&old.st_size==LOGD_FILE_SIZE-1;
	check(rotated,"persistent target rotates at its bound");
	if(!rotated)printf("rotation: fd %d size %llu old %llu errno %d\n",store.file,
		(unsigned long long)current.st_size,(unsigned long long)old.st_size,errno);
	store.max_size=8192,store.maintenance=logd_now()-1000000;
	logd_summaries(&store);
	check(access("/tmp/logd-rotation.1",F_OK)<0&&!access("/tmp/logd-rotation",F_OK),
		"lowering the size limit removes an oversized existing backup");
	if(store.file>=0)close(store.file);
	store.file=-1,store.file_path=NULL;
	unlink("/tmp/logd-rotation"),unlink("/tmp/logd-rotation.1");
	bool many=true;
	for(unsigned i=0;i<512;i++){
		quiet.pid=1000+i,quiet.uid=1000+i;
		if(logd_push(&store,&quiet))many=false;
	}
	check(many,"dynamic sources accept more than 128 identities without ENOSPC");
	store.max_age=1,store.maintenance=logd_now()-1000000;
	fixture_time+=1000;
	logd_summaries(&store);
	unsigned kept=0;
	for(unsigned i=0;i<LOGD_RECORDS;i++)if(store.ring[i].record.seq)kept++;
	check(!kept,"age retention expires memory records");
	FILE*aged=fopen("/tmp/logd-age","w");
	if(aged){fputs("{\"received\":1,\"message\":\"old\"}\n",aged);fclose(aged);}
	aged=fopen("/tmp/logd-age.1","w");
	if(aged){fputs("{\"received\":1,\"message\":\"old backup\"}\n",aged);fclose(aged);}
	store.file_path="/tmp/logd-age",store.max_age=1000000,store.maintenance=logd_now()-1000000;
	logd_summaries(&store);
	check(access("/tmp/logd-age",F_OK)<0&&access("/tmp/logd-age.1",F_OK)<0,"age retention removes active and rotated segments by their oldest record");
	int console[2];
	if(!pipe(console)){
		char line[256];
		ssize_t n;
		store.console=console[1],store.console_level=AUX_LOG_INFO;
		b->tokens=1;
		strcpy(busy.message,"console line");
		logd_push(&store,&busy);
		n=read(console[0],line,sizeof(line)-1);
		line[n>0?n:0]=0;
		check(n>1&&line[n-2]=='\r'&&line[n-1]=='\n'&&strstr(line,"console line"),
			"console echo ends every record in CRLF");
		close(console[0]),close(console[1]);
		store.console=-1;
	}else check(false,"create console echo pipe");
	logd_free(&store);
	/* One user's processes share what is past its limit, and get nothing anew. */
	logd_init(&store);
	static aux_log_record service,rotating;
	service=sample(5,"system","service");
	strcpy(service.unit,"netd");
	logd_source*kept_source=logd_source_get(&store,&service);
	logd_push(&store,&service);
	unsigned tokens=kept_source->tokens,taken=0,sources=0;
	rotating=sample(1,"rotate","flood");
	rotating.uid=2000;
	for(unsigned i=0;i<4096;i++){
		rotating.pid=10000+i;
		if(!logd_push(&store,&rotating))taken++;
	}
	for(unsigned i=0;i<LOGD_BUCKETS;i++)for(logd_source*s=store.sources[i];s;s=s->next)sources++;
	check(sources<=LOGD_UID_SOURCES+2U,"one user's processes make a bounded number of sources");
	check(taken<=(LOGD_UID_SOURCES+1U)*LOGD_BURST,"rotating processes cannot renew a user's log budget");
	for(unsigned i=0;i<4096;i++){
		rotating.pid=20000+i,rotating.uid=20000+i;
		logd_push(&store,&rotating);
	}
	sources=0;
	for(unsigned i=0;i<LOGD_BUCKETS;i++)for(logd_source*s=store.sources[i];s;s=s->next)sources++;
	check(sources<=LOGD_SOURCES+LOGD_UID_SOURCES+4U,"many users make a bounded number of sources");
	check(logd_source_get(&store,&service)==kept_source&&kept_source->tokens==tokens,
		"a system service keeps its budget through the floods");
	logd_free(&store);
}

static __attribute__((noinline)) void test_credentials(void){
	check(!aux_log(AUX_LOG_INFO,"helper-parent","logd-no-kmsg-loop"),"the libc helper submits a structured record");
	pid_t child=fork();
	if(!child){
		if(setgid(1000)<0||setuid(1000)<0)_exit(1);
		if(aux_log(AUX_LOG_INFO,"helper-child","forked helper")<0)_exit(5);
		int b=ipcbus_create();
		ipcbus_value*v=message("unprivileged",AUX_LOG_INFO,"trusted credentials");
		ipcbus_value_set(v,"pid",ipcbus_value_int(1));
		ipcbus_value_set(v,"uid",ipcbus_value_int(0));
		ipcbus_value_set(v,"source",ipcbus_value_string("kernel"));
		int r=call(b,AUX_LOG_PATH,"Write",v);
		ipcbus_value_free(v);
		if(r)_exit(2);
		if(call(b,AUX_LOG_PATH,"Read",NULL)!=-EACCES||call(b,AUX_LOG_PATH,"Clear",NULL)!=-EACCES)_exit(3);
		if(call(b,AUX_LOG_PATH,"OpenStream",NULL)!=-EACCES)_exit(4);
		ipcbus_destroy(b);
		_exit(0);
	}
	int status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"unprivileged clients can write but cannot read, clear or attach");
	pid_t unprivileged=child;
	child=fork();
	if(!child){
		if(setgid(2000)<0||setuid(2000)<0)_exit(1);
		int b=ipcbus_create();
		ipcbus_value*v=message("impostor",AUX_LOG_INFO,"claims a system service");
		ipcbus_value_set(v,"unit",ipcbus_value_string("impersonated"));
		ipcbus_value_set(v,"stream",ipcbus_value_string("stderr"));
		int r=call(b,AUX_LOG_PATH,"Write",v);
		ipcbus_value_free(v);
		ipcbus_destroy(b);
		_exit(r?2:0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"an unprivileged client writes with a unit of its choosing");
	static collected claimed;
	claimed=find("impostor");
	check(claimed.count==1&&claimed.first.uid==2000&&strcmp(claimed.first.unit,"impersonated")&&
		!claimed.first.stream[0],"payload cannot name the unit or the stream");
	child=fork();
	if(!child){
		int b;
		ipcbus_value*level;
		if(!drop_effective_cap(CAP_SYSLOG)||(b=ipcbus_create())<0)_exit(6);
		if(call(b,AUX_LOG_PATH,"Read",NULL)!=-EACCES||
			call(b,AUX_LOG_PATH,"Clear",NULL)!=-EACCES||
			call(b,AUX_LOG_PATH,"OpenStream",NULL)!=-EACCES)_exit(7);
		level=ipcbus_value_int(-1);
		if(ipcbus_write_property(b,AUX_LOG_PATH,"Level",level)>=0||errno!=EACCES)_exit(8);
		if(ipcbus_write_property(b,AUX_LOG_PATH,"ConsoleLevel",level)>=0||errno!=EACCES)_exit(9);
		ipcbus_value_free(level);
		ipcbus_destroy(b);
		_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"root without CAP_SYSLOG cannot read, clear or attach");
	static collected c;
	c=find("unprivileged");
	check(c.count==1&&c.first.pid==unprivileged&&c.first.uid==1000&&!strcmp(c.first.source,"client"),
		"payload cannot forge pid, uid or source");
	c=find("helper-child");
	check(c.count==1&&c.first.pid==unprivileged&&c.first.uid==1000,"the libc helper reconnects after fork with new credentials");
	int fd=open("/dev/kmsg",O_RDONLY|O_NONBLOCK);
	bool echoed=false;
	static char line[1024];
	ssize_t n;
	if(fd>=0){
		while((n=read(fd,line,sizeof(line)-1))>0){line[n]=0;if(strstr(line,"logd-no-kmsg-loop"))echoed=true;}
		close(fd);
	}
	check(fd>=0&&!echoed,"userspace records are not reinjected into the kernel ring");
	check(call(bus,AUX_LOG_PATH,"OpenStream",NULL)==-EACCES,"even root cannot impersonate init's stream request");
}

static unsigned events;
static void follow(int b,int sub,const ipcbus_message*m,void*opaque){
	(void)b;(void)sub;(void)opaque;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST)events++;
}

static __attribute__((noinline)) void test_cursor(void){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="cursor"};
	static collected c;
	uint64_t lost=0;
	int sub=ipcbus_subscribe(bus,AUX_LOG_PATH,"Follow",follow,NULL);
	check(sub>=0,"subscribe before taking the cursor snapshot");
	check(!write_log(bus,"cursor",AUX_LOG_INFO,"first")&&!write_log(bus,"cursor",AUX_LOG_ERR,"second"),"write two priorities");
	check(read_logs(&q,&c,&lost)>=0&&c.count==2&&c.ordered,"cursor returns ordered records");
	static collected empty;
	check(read_logs(&q,&empty,NULL)>=0&&!empty.count,"reusing a cursor never duplicates records");
	aux_log_query filter={.level=AUX_LOG_ERR,.pid=getpid(),.tag="cursor",.source="client",.since=c.last.time,.until=c.last.time};
	static collected selected;
	check(read_logs(&filter,&selected,NULL)>=0&&selected.count==1&&!strcmp(selected.first.message,"second"),
		"level, tag, pid, source and inclusive time filters combine");
	filter=(aux_log_query){.level=AUX_LOG_VERBOSE,.pid=-1,.tag="absent"};
	selected=(collected){0};
	check(read_logs(&filter,&selected,NULL)>=0&&!selected.count&&filter.cursor>=q.cursor,
		"a filter with no matches still advances the cursor");
	check(!write_log(bus,"cursor",AUX_LOG_NOTICE,"after snapshot"),"write after the snapshot");
	test_wait_while(!events)ipcbus_poll(bus,100);
	check(events>0,"Follow wakes a subscriber");
	empty=(collected){0};
	check(read_logs(&q,&empty,NULL)>=0&&empty.count==1&&!strcmp(empty.first.message,"after snapshot"),
		"follow then cursor Read recovers exactly the new record");
	if(sub>=0)ipcbus_close(sub);
	check(!write_log(bus,"cursor",AUX_LOG_INFO,"clear me")&&!call(bus,AUX_LOG_PATH,"Clear",NULL),"clear the retained records");
	empty=(collected){0};
	lost=0;
	check(read_logs(&q,&empty,&lost)>=0&&!empty.count&&lost>0,"stale cursors report cleared records as lost");
	check(!write_log(bus,"cursor",AUX_LOG_INFO,"seen")&&read_logs(&q,&empty,NULL)>=0,
		"catch up before another clear");
	uint64_t cleared=q.cleared,epoch=q.epoch;
	check(!call(bus,AUX_LOG_PATH,"Clear",NULL)&&read_logs(&q,&empty,NULL)>=0&&
		q.cleared!=cleared&&q.epoch==epoch,"a caught-up cursor learns of a clear and keeps its place");
	ipcbus_value*v=ipcbus_value_int(6);
	check(ipcbus_write_property(bus,AUX_LOG_PATH,"ConsoleLevel",v)<0&&errno==EINVAL,
		"console forwarding cannot be raised above WARN");
	ipcbus_value_free(v);
}

static __attribute__((noinline)) void test_flood(void){
	int ready[2],release[2];
	if(pipe2(ready,O_CLOEXEC)<0||pipe2(release,O_CLOEXEC|O_NONBLOCK)<0){
		check(false,"start a concurrent Write flood");return;
	}
	pid_t spam=fork();
	if(!spam){
		close(ready[0]),close(release[1]);
		int b=ipcbus_create();
		ipcbus_value*v=message("flood",AUX_LOG_DEBUG,"spam");
		for(unsigned i=0;i<1024;i++)(void)ipcbus_call_method_oneway(b,AUX_LOG_PATH,"Write",v);
		if(write(ready[1],"r",1)!=1)_exit(1);
		char done;
		test_wait_while(read(release[0],&done,1)<0&&errno==EAGAIN)
			(void)ipcbus_call_method_oneway(b,AUX_LOG_PATH,"Write",v);
		ipcbus_value_free(v),ipcbus_destroy(b);
		_exit(0);
	}
	close(ready[1]),close(release[0]);
	check(spam>0,"start a concurrent Write flood");
	if(spam<0){close(ready[0]),close(release[1]);return;}
	char active=0;
	(void)read(ready[0],&active,1);
	close(ready[0]);
	check(!write_log(bus,"quiet",AUX_LOG_NOTICE,"survives flood"),"another source can write during the flood");
	static collected c;
	c=find("quiet");
	check(active=='r'&&c.count==1,"Read remains responsive while Write is flooded");
	(void)write(release[1],"r",1);
	close(release[1]);
	int status=0;
	check(waitpid(spam,&status,0)==spam&&WIFEXITED(status)&&!WEXITSTATUS(status),"flooding process exits cleanly");
	{
		test_wait _do_wait=test_wait_begin("loop exit: do{c=find(\"flood\");if(!c.count)pause_ms(10);}while(",__FILE__,__LINE__);
		do{c=find("flood");if(!c.count)pause_ms(10);}while(((!c.count) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(c.count<=LOGD_SOURCE_RECORDS&&c.count>0,"flood storage stays bounded by the source limiter");
	c=find("quiet");
	check(c.count==1,"the quiet source's record survives the flood");
}

static __attribute__((noinline)) void test_service(void){
	check(!service("Start","test-log-output"),"start a service with captured stdout and stderr");
	static collected c,old,empty;
	test_wait_loop_state("logd captures all four service output records","records=%u expected=4",c.count){
		c=find("test-log-output");
		if(c.count>=4)break;
		pause_ms(100);
	}
	check(c.count==4&&!strcmp(c.first.message,"service stdout")&&!strcmp(c.last.message,"last before exit")&&
		!strcmp(c.first.source,"service")&&c.first.uid==1000&&c.first.pid>1,
		"init hands output to logd with service credentials and flushes EOF fragments");
	check(c.first.tid==c.first.pid&&c.first.gid==1000&&c.first.comm[0]&&
		!strcmp(c.first.unit,"test-log-output")&&!strcmp(c.first.stream,"stdout"),"service records expose real task and unit provenance");
	aux_log_query only={.level=AUX_LOG_ERR,.pid=-1,.unit="test-log-output"};
	empty=(collected){0};
	read_logs(&only,&empty,NULL);
	check(empty.count==1&&!strcmp(empty.first.stream,"stderr"),"stdout and stderr have distinct fds and priorities");
	check(!service("Start","test-log-live"),"start a service that outlives logd");
	test_wait_loop_state("logd captures the live service before restart","records=%u",c.count){
		c=find("test-log-live");
		if(c.count)break;
		pause_ms(100);
	}
	check(c.count==1,"capture the live service before restart");
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="test-log-live"};
	read_logs(&q,&old,NULL);
	uint64_t epoch=q.epoch;
	char boot[33];
	snprintf(boot,sizeof(boot),"%s",old.first.boot);
	check(!service("Restart","logd"),"restart logd through esysmgr");
	test_wait_loop_state("restarted logd publishes a new cursor epoch",
		"epoch=%llu previous=%llu",(unsigned long long)q.epoch,(unsigned long long)epoch){
		pause_ms(100);
		empty=(collected){0};
		if(read_logs(&q,&empty,NULL)>=0&&q.epoch!=epoch)break;
	}
	check(q.epoch!=epoch,"cursor epoch detects a restarted daemon");
	int fd=open("/run/logd-test-resume",O_WRONLY|O_CREAT,0644);
	if(fd>=0)close(fd);
	test_wait_loop_state("logd reattaches the live service output after restart","records=%u",c.count){
		c=find("test-log-live");
		if(c.count)break;
		pause_ms(100);
	}
	check(c.count==1&&!strcmp(c.first.message,"after restart"),"init reattaches existing output pipes after logd restarts");
	check(strlen(boot)==32&&!strcmp(boot,c.first.boot),"boot ID survives a logd restart");
	unlink("/run/logd-test-resume");
}

static __attribute__((noinline)) void test_stopped_output(void){
	static collected c;
	check(!service("Stop","test-log-output"),"stop the prior once unit before its next output run");
	test_wait_while(!service_stopped("test-log-output"))pause_ms(1);
	c=find("test-log-output");
	unsigned expected=c.count+4;
	check(!service("Start","test-log-output"),"capture a service that writes immediately before exit");
	test_wait_loop_state("logd drains the stopped service output","records=%u expected=%u",c.count,expected){
		c=find("test-log-output");
		if(c.count>=expected)break;
		pause_ms(100);
	}
	check(c.count>=expected&&strstr(c.last.message,"last before exit"),
		"stopped service output is drained after its cgroup empties");
}

static unsigned received;
static int receive_many(int b,ipcbus_call*c,const ipcbus_message*m,void*opaque){
	(void)b;(void)m;(void)opaque;
	received++;
	ipcbus_reply(c,0,NULL);
	return 0;
}

/* What is left shows what each writer costs when the guest runs short. */
static void report_available(unsigned writers){
	FILE*f=fopen("/proc/meminfo","r");
	char line[128];
	if(!f)return;
	while(fgets(line,sizeof(line),f))if(!strncmp(line,"MemAvailable:",13)){
		printf("logd: %u writers, %s",writers,line);
		break;
	}
	fclose(f);
	fflush(stdout);
}

static __attribute__((noinline)) void test_many(void){
	enum{WRITERS=160};
	pid_t children[WRITERS];
	int gate[2],server=ipcbus_create_ex(IPCBUS_CLOEXEC|IPCBUS_FAIR_CALLS,0);
	bool ok=server>=0&&ipcbus_create_method(server,"/test/logd","Many",receive_many,NULL)>=0&&pipe(gate)==0;
	check(ok,"create a paused fair receiver for concurrent admission");
	if(!ok)return;
	unsigned started=0;
	for(;started<WRITERS;started++){
		if(!(started%40))report_available(started);
		pid_t pid=fork();
		if(pid<0)break;
		if(!pid){
			char go,tag[32];
			close(gate[1]);
			if(read(gate[0],&go,1)!=1)_exit(1);
			int b=ipcbus_create();
			if(b<0||ipcbus_call_method_oneway(b,"/test/logd","Many",NULL)<0)_exit(2);
			snprintf(tag,sizeof(tag),"many-%u",started);
			int r=write_log(b,tag,AUX_LOG_INFO,"concurrent writer");
			ipcbus_destroy(b);
			_exit(r?3:0);
		}
		children[started]=pid;
	}
	report_available(started);
	close(gate[0]);
	char go[WRITERS];
	memset(go,1,sizeof(go));
	(void)write(gate[1],go,started);
	close(gate[1]);
	ok=started==WRITERS;
	for(unsigned i=0;i<started;i++){
		int status=-1;
		if(waitpid(children[i],&status,0)!=children[i]||status)ok=false;
	}
	check(ok,"160 simultaneous processes enqueue without the old 16-source cap");
	test_wait_while(received<started)if(ipcbus_poll(server,100)<0)break;
	check(received==started,"all concurrent IPCBUS messages survive until the receiver drains");
	static collected c;
	ok=true;
	for(unsigned i=0;i<started;i++){
		char tag[32];
		snprintf(tag,sizeof(tag),"many-%u",i);
		c=find(tag);
		if(c.count!=1||c.first.pid!=children[i])ok=false;
	}
	check(ok,"logd retains all 160 concurrently writing processes");
	ipcbus_destroy(server);
}

static __attribute__((noinline)) void test_syslog(void){
	struct stat st;
	check(lstat("/dev/log",&st)==0&&S_ISSOCK(st.st_mode)&&!st.st_uid,"esysmgr owns the activated syslog socket");
	int lifetime[2];
	if(pipe(lifetime)<0){check(false,"syslog datagrams accept clients and reject forged credentials");return;}
	pid_t child=fork();
	if(!child){
		close(lifetime[1]);
		if(setgid(1234)||setuid(1234)||prctl(PR_SET_NAME,"syslog-writer",0,0,0))_exit(1);
		int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0);
		struct sockaddr_un sa={.sun_family=AF_UNIX,.sun_path="/dev/log"};
		if(fd<0||connect(fd,(struct sockaddr*)&sa,sizeof(sa)))_exit(2);
		const char*a="<30>Oct 24 12:34:56 host legacy[999]: legacy message";
		const char*b="<164>1 2026-10-24T12:34:56.123Z host modern 999 ID47 [meta@1 key=\"a\\]b\"] modern message";
		if(send(fd,a,strlen(a),0)<0||send(fd,b,strlen(b),0)<0)_exit(3);
		char control[CMSG_SPACE(sizeof(struct ucred))]={0};
		struct iovec iov={.iov_base=(void*)a,.iov_len=strlen(a)};
		struct msghdr msg={.msg_iov=&iov,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof(control)};
		struct cmsghdr*c=CMSG_FIRSTHDR(&msg);
		c->cmsg_level=SOL_SOCKET,c->cmsg_type=SCM_CREDENTIALS,c->cmsg_len=CMSG_LEN(sizeof(struct ucred));
		struct ucred cred={.pid=1,.uid=0,.gid=0};
		memcpy(CMSG_DATA(c),&cred,sizeof(cred));
		if(sendmsg(fd,&msg,0)>=0||errno!=EPERM)_exit(4);
		close(fd);
		char released;
		if(read(lifetime[0],&released,1)!=1)_exit(5);
		_exit(0);
	}
	close(lifetime[0]);
	static collected c;
	{
		test_wait _do_wait=test_wait_begin("loop exit: do{c=find(\"legacy\");if(!c.count)pause_ms(10);}while(",__FILE__,__LINE__);
		do{c=find("legacy");if(!c.count)pause_ms(10);}while(((child>0&&!c.count) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(c.count==1&&c.first.pid==child&&c.first.tid==child&&c.first.uid==1234&&c.first.gid==1234&&
		c.first.level==6&&c.first.facility==3&&!strcmp(c.first.message,"legacy message")&&
		!strcmp(c.first.comm,"syslog-writer")&&strstr(c.first.fields,"999"),"RFC 3164 priority, tag and claimed pid preserve trusted sender identity");
	{
		test_wait _do_wait=test_wait_begin("loop exit: do{c=find(\"modern\");if(!c.count)pause_ms(10);}while(",__FILE__,__LINE__);
		do{c=find("modern");if(!c.count)pause_ms(10);}while(((child>0&&!c.count) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(c.count==1&&c.first.pid==child&&c.first.level==4&&c.first.facility==20&&
		c.first.realtime%1000000==123000&&!strcmp(c.first.message,"modern message")&&
		strstr(c.first.fields,"ID47")&&strstr(c.first.fields,"meta@1"),"RFC 5424 time, facility and escaped structured data parse correctly");
	(void)write(lifetime[1],"r",1);close(lifetime[1]);
	int status=-1;
	if(child>0)test_waitpid(child,&status,0);
	check(child>0&&!status,"syslog datagrams accept clients and reject forged credentials");
}

static int run(const char*command){
	pid_t child=fork();
	if(!child){char*args[]={"sh","-c",(char*)command,NULL};execv("/bin/sh",args);_exit(127);}
	int status=-1;
	if(child>0)waitpid(child,&status,0);
	return status;
}

static __attribute__((noinline)) bool output_has(const char*command,const char*yes,const char*no){
	if(run(command))return false;
	FILE*f=fopen("/tmp/logcat-check","r");
	if(!f)return false;
	char text[2048];
	size_t n=fread(text,1,sizeof(text)-1,f);
	text[n]=0;
	fclose(f);
	return (!yes||strstr(text,yes))&&(!no||!strstr(text,no));
}

static bool file_has(const char*path,const char*text){
	char data[2048];
	FILE*file=fopen(path,"r");
	if(!file)return false;
	size_t length=fread(data,1,sizeof(data)-1,file);
	fclose(file);data[length]=0;
	return strstr(data,text)!=NULL;
}

static __attribute__((noinline)) void test_cli(void){
	check(!write_log(bus,"cli",AUX_LOG_INFO,"first CLI")&&!write_log(bus,"cli",AUX_LOG_ERR,"second CLI")&&
		!write_log(bus,"cli",AUX_LOG_DEBUG,"third CLI"),"prepare logcat priorities and tail records");
	static collected c;
	c=find("cli");
	char line[128];
	const char*formats[]={"brief","process","tag","time","threadtime","long","raw"};
	for(unsigned i=0;i<sizeof(formats)/sizeof(formats[0]);i++){
		char command[256];
		snprintf(command,sizeof(command),"logcat -d -b all -s cli:V -v %s > /tmp/logcat-check",formats[i]);
		snprintf(line,sizeof(line),"logcat %s format",formats[i]);
		check(output_has(command,"second CLI",NULL),line);
	}
	static aux_log_record example={.pid=12,.tid=34,.level=4,.tag="test",.message="message"};
	const char*expected[]={
		"W/test    (   12): message\n","W(   12) message  (test)\n","W/test    : message\n",
		"01-01 00:00:00.000 W/test    (   12): message\n",
		"01-01 00:00:00.000    12    34 W test    : message\n",
		"[ 01-01 00:00:00.000    12:   34 W/test ]\nmessage\n\n","message\n",
	};
	bool exact=true;
	for(unsigned i=0;i<sizeof(formats)/sizeof(formats[0]);i++)
		if(logcat_format(&example,formats[i],line,sizeof(line))<0||strcmp(line,expected[i]))exact=false;
	check(exact,"logcat formatting matches Android field layouts and priority letters");
	const char*zone=getenv("TZ");
	char*saved=zone?strdup(zone):NULL;
	setenv("TZ","UTC-3",1),tzset();
	check(logcat_format(&example,"time",line,sizeof(line))>0&&strstr(line,"01-01 03:00:00.000"),
		"logcat timestamps use the configured local timezone");
	if(saved){setenv("TZ",saved,1);free(saved);}else unsetenv("TZ");
	tzset();
	check(output_has("logcat -d -b main -s cli:E -v raw > /tmp/logcat-check","second CLI","first CLI"),
		"logcat filterspec and buffer filters combine");
	check(output_has("logcat -d -b all '*:S' cli:V -e '^second' -v raw > /tmp/logcat-check","second CLI","third CLI"),
		"logcat wildcard priority and regex filters combine");
	check(output_has("logcat -t 1 -s cli:V -v raw > /tmp/logcat-check","third CLI","second CLI"),"logcat -t selects the newest matching record");
	check(output_has("logcat -d -T 2 -s cli:V -v raw > /tmp/logcat-check","second CLI","first CLI"),"logcat -T count keeps the matching tail");
	char command[256];
	snprintf(command,sizeof(command),"logcat -d --pid %d -s cli:V -v raw -f /tmp/logcat-file",getpid());
	unlink("/tmp/logcat-file");
	check(!run(command)&&!rename("/tmp/logcat-file","/tmp/logcat-check")&&
		output_has("true","first CLI",NULL),"logcat --pid and -f write the selected records");
	check(output_has("logcat -d --pid 1 -s cli:V -v raw > /tmp/logcat-check",NULL,"CLI"),"logcat excludes other pids");
	check(output_has("logcat -d -T '01-01 00:00:00.000' -s cli:V -v raw > /tmp/logcat-check","first CLI",NULL),
		"logcat accepts an Android timestamp for -T");
	unlink("/tmp/logcat-follow");
	pid_t follower=fork();
	if(!follower){
		char*args[]={"logcat","-T","1","-s","cli:V","-v","raw","-f","/tmp/logcat-follow",NULL};
		execv("/bin/logcat",args);
		_exit(127);
	}
	test_wait_while(follower>0&&!file_has("/tmp/logcat-follow","third CLI"))pause_ms(10);
	write_log(bus,"cli",AUX_LOG_INFO,"live CLI");
	test_wait_while(follower>0&&!file_has("/tmp/logcat-follow","live CLI"))pause_ms(10);
	if(follower>0){kill(follower,SIGTERM);waitpid(follower,NULL,0);}
	check(follower>0&&!rename("/tmp/logcat-follow","/tmp/logcat-check")&&
		output_has("true","third CLI",NULL)&&output_has("true","live CLI","first CLI"),"logcat -T follows from a cursor without replaying history");
	ipcbus_value*v=message("structured",6,"quote \" slash \\");
	ipcbus_value*fields=ipcbus_value_map();
	ipcbus_value_set(fields,"request",ipcbus_value_string("abc"));
	ipcbus_value_set(v,"fields",fields);
	check(!call(bus,AUX_LOG_PATH,"Write",v),"Write accepts structured fields");
	ipcbus_value_free(v);
	c=find("structured");
	char*json=malloc(8192);
	int len=json?aux_log_json(&c.first,json,8192):-1;
	cJSON*object=len>0?cJSON_Parse(json):NULL;
	check(object&&cJSON_IsObject(cJSON_GetObjectItem(object,"fields"))&&strlen(c.first.boot)==32&&c.first.comm[0],
		"JSON preserves structured fields, escaping, boot ID and command name");
	cJSON_Delete(object),free(json);
	snprintf(command,sizeof(command),"logctl -j -b %s -t structured > /tmp/logcat-check",c.first.boot);
	check(output_has(command,"abc",NULL),"logctl boot filtering and JSON output work");
	check(!run("logcat -c")&&output_has("logcat -d -s cli:V > /tmp/logcat-check",NULL,"CLI"),"logcat -c clears retained records");
	unlink("/tmp/logcat-check");
}

static bool write_unit(const char*name,const char*mode){
	char path[128];
	snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",name);
	FILE*f=fopen(path,"w");
	if(!f)return false;
	fprintf(f,"name: %s\ntype: service\nservice:\n  mode: foreground\n  console: log\n  actions:\n"
		"    start:\n      command: /bin/logd-selftest %s\n",name,mode);
	return fclose(f)==0;
}

static __attribute__((noinline)) void test_streams(void){
	enum{UNITS=80};
	bool ok=true;
	char name[64],path[128];
	static collected c;
	mkdir("/run/esysmgr",0755),mkdir("/run/esysmgr/units",0755);
	for(unsigned i=0;i<UNITS;i++){
		snprintf(name,sizeof(name),"test-many-%u",i);
		if(!write_unit(name,"--hold"))ok=false;
	}
	check(ok&&!service("DaemonReload",""),"load 80 services for concurrent stdout and stderr");
	for(unsigned i=0;i<UNITS;i++){
		snprintf(name,sizeof(name),"test-many-%u",i);
		if(service("Start",name))ok=false;
	}
	for(unsigned i=0;i<UNITS;i++){
		snprintf(name,sizeof(name),"test-many-%u",i);
		{
			test_wait _do_wait=test_wait_begin("loop exit: do{c=find(name);if(c.count<2)pause_ms(10);}while(",__FILE__,__LINE__);
			do{c=find(name);if(c.count<2)pause_ms(10);}while(((c.count<2) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		if(c.count!=2)ok=false;
	}
	check(ok,"160 live service streams exceed the old 64 pipe limit");
	int release=open("/run/logd-many-release",O_WRONLY|O_CREAT,0600);
	if(release>=0)close(release);
	for(unsigned i=0;i<UNITS;i++){
		snprintf(name,sizeof(name),"test-many-%u",i);
		service("Stop",name);
		snprintf(path,sizeof(path),"/run/esysmgr/units/%s.yaml",name);
		unlink(path);
	}
	unlink("/run/logd-many-release");
	check(write_unit("test-fork-log","--fork-output")&&!service("DaemonReload","")&&
		!service("Start","test-fork-log"),"start forked writers sharing a service stdout");
	test_wait_loop_state("logd attributes both forked writers","records=%u expected=2",c.count){
		c=find("test-fork-log");
		if(c.count>=2)break;
		pause_ms(100);
	}
	check(c.count==2&&c.first.pid!=c.last.pid&&c.last.uid==1234&&c.last.gid==1234&&
		!strcmp(c.last.comm,"service-child")&&!strcmp(c.last.unit,"test-fork-log"),"logd attributes inherited stdout to each real writer");
	check(output_has("logctl -j -u test-fork-log > /tmp/logcat-check","service-child",NULL),"logctl unit filtering selects the forked writer");
	check(!service("Stop","logd"),"stop logd to exercise the bounded fallback");
	pause_ms(300);
	check(write_unit("test-fallback-log","--hold")&&!service("DaemonReload","")&&
		!service("Start","test-fallback-log"),"esysmgr starts a service while logd is unavailable");
	pause_ms(300);
	check(!service("Start","logd"),"restore logd and hand fallback readers over");
	pause_ms(1000);
	release=open("/run/logd-many-release",O_WRONLY|O_CREAT,0600);
	if(release>=0)close(release);
	test_wait_loop_state("logd captures the resumed fallback service","records=%u",c.count){
		c=find("test-fallback-log");
		if(c.count)break;
		pause_ms(100);
	}
	check(c.count&&strstr(c.last.message,"resumed"),"fallback switches to logd without replacing child stdout");
	service("Stop","test-fallback-log");
	unlink("/run/logd-many-release");
	unlink("/run/esysmgr/units/test-fallback-log.yaml");
	unlink("/run/esysmgr/units/test-fork-log.yaml");
	service("DaemonReload","");
}

int main(int argc,char**argv){
	if(argc==2){
		if(!strcmp(argv[1],"--credentials")){
			setvbuf(stdout,NULL,_IONBF,0);
			bus=ipcbus_create();
			check(bus>=0,"open a test IPCBUS connection");
			if(bus>=0){
				ipcbus_set_timeout(bus,TEST_WAIT_MS);
				test_credentials();
				ipcbus_destroy(bus);
			}
			printf("logd credentials selftest: %u passed, %u failed\n",passed,failed);
			return failed?1:0;
		}
		if(!strcmp(argv[1],"--security-resume")){
			logd_test_security_resume(&store,check);
			return failed?1:0;
		}
		if (!strcmp(argv[1], "--security-sync")) {
			logd_test_security_sync(&store, check);
			return failed ? 1 : 0;
		}
		if(!strcmp(argv[1],"--lines"))return logd_test_line_writer();
		if(!strcmp(argv[1],"--fork-output")){
			write(1,"parent writer\n",14);
			pid_t child=fork();
			if(!child){
				if(setgid(1234)||setuid(1234)||prctl(PR_SET_NAME,"service-child",0,0,0))_exit(1);
				int r=write(1,"child writer\n",13)==13?0:1;
				pause_ms(300);
				_exit(r);
			}
			int status=1;
			if(child>0)waitpid(child,&status,0);
			return status?1:0;
		}
		if(!strcmp(argv[1],"--hold")){
			write(1,"holding stdout\n",15),write(2,"holding stderr\n",15);
			test_wait_while(access("/run/logd-many-release",F_OK)<0)pause_ms(10);
			write(1,"resumed\n",8);
			return 0;
		}
		if(!strcmp(argv[1],"--output")){
			write(1,"service stdout\n",15);
			write(2,"service stderr\n",15);
			write(1,"final fragment\n",15);
			write(1,"last before exit",16);
			pause_ms(300);
			return 0;
		}
		if(!strcmp(argv[1],"--live")){
			write(1,"before restart\n",15);
			test_wait_while(access("/run/logd-test-resume",F_OK)<0)pause_ms(10);
			write(1,"after restart\n",14);
			return 0;
		}
		return 2;
	}
	setvbuf(stdout,NULL,_IONBF,0);
	(void)mkdir("/sys/fs/cgroup/logd-tests",0755);
	int group=open("/sys/fs/cgroup/logd-tests/cgroup.procs",O_WRONLY);
	if(group>=0){char pid[32];int n=snprintf(pid,sizeof(pid),"%d",getpid());(void)write(group,pid,n);close(group);}
	test_store();
	logd_test_security_resume(&store,check);
	fixture_time=0;
	logd_test_unix(check);
	logd_test_bus_stream(check);
	logd_test_fair_writers(check);
	bus=ipcbus_create();
	if(bus>=0)ipcbus_set_timeout(bus,TEST_WAIT_MS);
	check(bus>=0,"open a test IPCBUS connection");
	if(bus>=0){
		test_credentials();
		test_cursor();
		test_flood();
		test_service();
		test_stopped_output();
		test_many();
		test_syslog();
		test_cli();
		test_streams();
		logd_test_lines(check);
		ipcbus_destroy(bus);
	}
	printf("logd selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
