// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include"standby.h"

#define TEST_UID_A 20100
#define TEST_UID_B 20101

static unsigned int passed,failed;
static unsigned int event_admitted,event_deferred,event_expired;
static bool method_hangup,method_up;

static void check(bool ok,const char*what){
	if(ok){passed++;printf("  ok %s\n",what);}
	else{failed++;printf("  FAIL %s\n",what);}
	fflush(stdout);
}

static void test_policy(void){
	standby_policy policy={0};
	const uint64_t off=1234,first=off+STANDBY_INTERVAL_MS;
	bool filled=true;
	check(!standby_delay(&policy,TEST_UID_A,off),"initial state permits work");
	standby_screen(&policy,true,off);
	check(standby_delay(&policy,TEST_UID_A,off)==STANDBY_INTERVAL_MS&&
		standby_delay(&policy,TEST_UID_A,first-1)==1,
		"screen-off defers work up to the maintenance boundary");
	standby_screen(&policy,true,first-1);
	check(!standby_delay(&policy,TEST_UID_A,first)&&
		!standby_delay(&policy,TEST_UID_A,first+STANDBY_WINDOW_MS-1),
		"first window opens on time despite a repeated off notification");
	check(standby_delay(&policy,TEST_UID_A,first+STANDBY_WINDOW_MS)==
		STANDBY_INTERVAL_MS-STANDBY_WINDOW_MS&&
		!standby_delay(&policy,TEST_UID_A,first+STANDBY_INTERVAL_MS),
		"window closes at its boundary and reopens on the next period");
	check(!standby_exempt(&policy,TEST_UID_A,true)&&
		!standby_delay(&policy,TEST_UID_A,off)&&
		standby_delay(&policy,TEST_UID_B,off)>0,
		"exemption applies only to the listed UID");
	check(!standby_exempt(&policy,TEST_UID_A,false)&&
		standby_delay(&policy,TEST_UID_A,off)>0,"removing exemption restores deferral");
	for(uid_t uid=1;uid<=STANDBY_EXEMPT_MAX;uid++)
		if(standby_exempt(&policy,uid,true))filled=false;
	check(filled&&!standby_exempt(&policy,1,true)&&
		standby_exempt(&policy,STANDBY_EXEMPT_MAX+1,true)==-ENOSPC&&
		!standby_exempt(&policy,1,false)&&!standby_exempt(&policy,STANDBY_EXEMPT_MAX+1,true),
		"full exemption list rejects new entries and reuses removed slots");
	standby_screen(&policy,false,first+STANDBY_WINDOW_MS);
	check(!standby_delay(&policy,TEST_UID_A,first+STANDBY_WINDOW_MS),"screen-on cancels deferral");
	standby_screen(&policy,true,UINT64_MAX-5);
	check(standby_delay(&policy,TEST_UID_A,UINT64_MAX)==STANDBY_INTERVAL_MS-5&&
		standby_delay(&policy,TEST_UID_A,0)==STANDBY_INTERVAL_MS,
		"large timestamps and backward samples do not admit early");
}

static int request(int bus,const char*method,const char*key,bool value,int64_t uid){
	ipcbus_result result={.timeout_ms=5000};
	ipcbus_writer w;
	uint64_t buffer[16];
	int error;
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,key);ipcbus_write_bool(&w,value);
	if(uid>=0){ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,uid);}
	ipcbus_write_map_end(&w);
	if(ipcbus_call_method_writer(bus,STANDBY_PATH,method,&w,&result)<0)error=errno;
	else error=-result.status;
	ipcbus_result_release(bus,&result);
	return error;
}

static int set_screen(int bus,bool off){
	ipcbus_value*value=ipcbus_value_map();
	int error;
	if(!value||ipcbus_value_set(value,"off",ipcbus_value_bool(off))){
		ipcbus_value_free(value);
		return ENOMEM;
	}
	error=ipcbus_write_property(bus,STANDBY_PATH,"Screen",value)<0?errno:0;
	ipcbus_value_free(value);
	if(error==ENOENT)
		error=request(bus,"SetScreen","off",off,-1);
	return error;
}

static bool read_screen(int bus,bool*off,int64_t*off_since){
	ipcbus_result result={0};
	bool good;
	if(ipcbus_read_property(bus,STANDBY_PATH,"Screen",&result)<0)return false;
	good=ipcbus_view_bool(ipcbus_view_get(result.value,"off"),off)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"off_since"),off_since);
	ipcbus_result_release(bus,&result);
	return good;
}

static bool exempt_has(int bus,uid_t uid){
	ipcbus_result result={0};
	bool found=false;
	if(ipcbus_read_property(bus,STANDBY_PATH,"Exempt",&result)<0)return false;
	if(ipcbus_view_type(result.value)==IPCBUS_TYPE_ARRAY)
		for(size_t i=0;i<ipcbus_view_count(result.value);i++){
			int64_t value;
			if(ipcbus_view_int(ipcbus_view_at(result.value,i),&value)&&value==(int64_t)uid)
				found=true;
		}
	ipcbus_result_release(bus,&result);
	return found;
}

static void event_received(int bus,int sub,const ipcbus_message*msg,void*data){
	const char*decision;
	(void)bus;(void)sub;(void)data;
	if(msg->type!=IPCBUS_MSG_EVENT||
	   !(decision=ipcbus_view_string(ipcbus_view_get(msg->value,"decision"),NULL)))return;
	if(!strcmp(decision,"admitted"))event_admitted++;
	else if(!strcmp(decision,"deferred"))event_deferred++;
	else if(!strcmp(decision,"expired"))event_expired++;
}

static void method_lifecycle(int bus,int sub,const ipcbus_message*msg,void*data){
	(void)bus;(void)sub;(void)data;
	if(msg->type==IPCBUS_MSG_HANGUP)method_hangup=true;
	if(msg->type==IPCBUS_MSG_UP&&method_hangup)method_up=true;
}

static pid_t service_pid(int bus,const char*name){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int64_t pid=-1;
	if(!args||ipcbus_value_set(args,"name",ipcbus_value_string(name))||
	   ipcbus_call_method(bus,"/system/esysmgr","Get",args,&result)<0||result.status||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"main-pid"),&pid))pid=-1;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return pid>0?(pid_t)pid:-1;
}

static uint64_t now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static bool credentials(uid_t uid){
	return !setgroups(0,NULL)&&!setgid(uid)&&!setuid(uid)&&geteuid()==uid;
}

static int32_t counterfeit(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	(void)bus;(void)call;(void)m;(void)opaque;
	return 0;
}

static void test_client_permissions(void){
	pid_t pid=fork();
	int status;
	if(pid==0){
		int bus,r;
		failed=0;
		if(!credentials(TEST_UID_A)||(bus=ipcbus_create())<0)_exit(100);
		r=set_screen(bus,false);
		check(r==EACCES||r==EPERM,"ordinary UID cannot end screen-off policy");
		r=request(bus,"SetExempt","exempt",true,TEST_UID_A);
		check(r==EACCES||r==EPERM,"ordinary UID cannot exempt itself");
		check(request(bus,"Admit","wait",false,0)==EINVAL,"client cannot supply an identity for admission");
		check(ipcbus_create_method(bus,STANDBY_PATH,"Counterfeit",counterfeit,NULL)<0&&
			errno==EACCES,"ordinary UID cannot publish at the reserved service path");
		check(request(bus,"Admit","wait",false,-1)==EAGAIN,"ordinary UID remains deferred");
		_exit(failed?1:0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"unprivileged IPC checks pass");
}

static void wait_answer(int bus,int handle,const ipcbus_message*msg,void*data){
	int*answer=data;
	(void)bus;(void)handle;
	*answer=msg->error?msg->error:-msg->status;
}

static int submit_wait(int bus,int*answer){
	ipcbus_writer w;
	uint64_t buffer[16];
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"wait");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	return ipcbus_call_method_async_writer(bus,STANDBY_PATH,"Admit",&w,10000,wait_answer,answer);
}

static void test_wait_cancel(int bus){
	int calls[2],answers[2];
	int extra,answer=-1;
	bool queued=true;
	for(size_t i=0;i<2;i++){
		answers[i]=-1;
		calls[i]=submit_wait(bus,&answers[i]);
		if(calls[i]<0)queued=false;
	}
	extra=submit_wait(bus,&answer);
	(void)request(bus,"Admit","wait",false,-1);
	(void)ipcbus_poll(bus,0);
	check(queued&&extra>=0&&answer==EDQUOT,"per-UID quota rejects an excess waiter");
	if(extra>=0&&answer<0)ipcbus_close(extra);
	bool canceled=calls[0]>=0&&ipcbus_close(calls[0])==0;
	answer=-1;
	extra=submit_wait(bus,&answer);
	(void)request(bus,"Admit","wait",false,-1);
	(void)ipcbus_poll(bus,0);
	check(canceled&&extra>=0&&answer<0,"canceling a queued call makes room for another");
	if(extra>=0&&answer<0)ipcbus_close(extra);
	for(size_t i=1;i<2;i++)
		if(calls[i]>=0&&answers[i]<0)ipcbus_close(calls[i]);
}

typedef struct{
	pid_t pid;
	int output;
}worker;

static worker start_worker(uid_t uid){
	int fds[2];
	pid_t pid;
	if(pipe(fds)<0)return (worker){.pid=-1,.output=-1};
	pid=fork();
	if(pid==0){
		char*args[]={"standbyctl","run","--","/bin/ktests","standby-selftest","--worker",NULL};
		close(fds[0]);
		if(dup2(fds[1],STDOUT_FILENO)<0||!credentials(uid))_exit(100);
		close(fds[1]);
		execv("/bin/standbyctl",args);
		_exit(101);
	}
	close(fds[1]);
	if(pid<0){close(fds[0]);return (worker){.pid=-1,.output=-1};}
	return (worker){.pid=pid,.output=fds[0]};
}

static bool quiet(worker*w){
	struct pollfd p={.fd=w->output,.events=POLLIN};
	return w->pid>0&&poll(&p,1,250)==0;
}

static bool finish(worker*w,uid_t uid,int timeout){
	struct pollfd p={.fd=w->output,.events=POLLIN};
	char expected[24],actual[24];
	int status;
	ssize_t n=-1;
	if(w->pid<=0)return false;
	int len=snprintf(expected,sizeof(expected),"%u\n",(unsigned int)uid);
	if(poll(&p,1,timeout)>0)n=read(w->output,actual,sizeof(actual));
	close(w->output);
	if(n<=0)(void)kill(w->pid,SIGKILL);
	bool exited=waitpid(w->pid,&status,0)==w->pid&&WIFEXITED(status)&&!WEXITSTATUS(status);
	return exited&&n==len&&!memcmp(actual,expected,(size_t)len);
}

/* Kills standbyd and waits, on a watched Admit, for the next one. */
static int crash_service(int bus){
	pid_t pid=service_pid(bus,"standbyd");
	uint64_t deadline=now_ms()+10000;
	method_hangup=method_up=false;
	if(pid<=0)return ESRCH;
	if(kill(pid,SIGKILL)<0)return errno;
	while(!method_up&&now_ms()<deadline)(void)ipcbus_poll(bus,20);
	return method_hangup&&method_up?0:ETIMEDOUT;
}

static void test_damaged_state(int bus){
	static const char damage[]="20100\nnot a UID\n";
	char kept[sizeof(damage)+1];
	ssize_t length=-1;
	int fd=open("/run/standby-exempt",O_WRONLY|O_TRUNC|O_CLOEXEC);
	check(fd>=0&&write(fd,damage,sizeof(damage)-1)==(ssize_t)sizeof(damage)-1,
		"the saved exemptions can be damaged");
	if(fd>=0)close(fd);
	check(!crash_service(bus)&&!request(bus,"Admit","wait",false,-1),
		"standbyd starts with damaged exemptions");
	fd=open("/run/standby-exempt.invalid",O_RDONLY|O_CLOEXEC);
	if(fd>=0){length=read(fd,kept,sizeof(kept));close(fd);}
	check(length==(ssize_t)sizeof(damage)-1&&!memcmp(kept,damage,sizeof(damage)-1),
		"the damaged exemptions are set aside as they were");
	check(!crash_service(bus),"standbyd restarts from what it saved over them");
}

static void test_service(void){
	int bus=ipcbus_create();
	int events=-1;
	uint64_t started;
	int r;
	bool off=false;
	int64_t off_since=0;
	check(bus>=0,"opens a client connection to the system bus");
	if(bus<0)return;
	events=ipcbus_subscribe(bus,STANDBY_PATH,"Events",event_received,NULL);
	check(events>=0&&read_screen(bus,&off,&off_since)&&!off,
		"screen property publishes the initial state");
	check(exempt_has(bus,TEST_UID_A)==false,
		"persistent exemption property starts empty");
	r=request(bus,"Admit","wait",false,-1);
	check(!r,"managed service initially admits background work");
	(void)ipcbus_poll(bus,0);
	check(event_admitted>0,"admission events report an immediate grant");
	if(r)fprintf(stderr,"initial Admit: %s\n",strerror(r));
	r=set_screen(bus,true);
	check(!r,"administrator reports screen off");
	if(r){fprintf(stderr,"Screen property: %s\n",strerror(r));goto done;}
	check(read_screen(bus,&off,&off_since)&&off&&off_since>0,
		"screen property publishes off state and transition time");
	check(request(bus,"Admit","wait",false,-1)==EAGAIN,"screen-off rejects immediate admission");
	{
		ipcbus_value*bad=ipcbus_value_map();
		int error=EINVAL;
		if(bad&&!ipcbus_value_set(bad,"badKey",ipcbus_value_bool(false)))
			error=ipcbus_write_property(bus,STANDBY_PATH,"Screen",bad)<0?errno:0;
		ipcbus_value_free(bad);
		check(error==EINVAL,"invalid screen property writes are rejected");
	}
	check(request(bus,"SetExempt","exempt",true,UINT32_MAX)==EINVAL,"invalid exemption UID is rejected");
	test_client_permissions();
	test_wait_cancel(bus);

	worker a=start_worker(TEST_UID_A),b=start_worker(TEST_UID_B);
	check(quiet(&a)&&quiet(&b),"two real background commands wait without executing");
	check(!request(bus,"SetExempt","exempt",true,TEST_UID_A),"administrator adds one UID to the exception list");
	check(exempt_has(bus,TEST_UID_A),"Exempt property publishes policy changes");
	check(finish(&a,TEST_UID_A,5000),"exempt worker executes with its original UID");
	check(quiet(&b),"another UID still waits after the exemption");
	check(!request(bus,"SetExempt","exempt",false,TEST_UID_A),"administrator removes exemption");
	a=start_worker(TEST_UID_A);
	check(quiet(&a),"revoked UID waits again");
	check(!set_screen(bus,false),"administrator reports screen on");
	bool resumed_a=finish(&a,TEST_UID_A,5000),resumed_b=finish(&b,TEST_UID_B,5000);
	check(resumed_a&&resumed_b,"screen-on releases both waiting workers");

	started=now_ms();
	check(!set_screen(bus,true),"starts a fresh screen-off interval");
	b=start_worker(TEST_UID_B);
	check(quiet(&b),"ordinary job remains queued outside the maintenance window");
	check(finish(&b,TEST_UID_B,STANDBY_INTERVAL_MS+5000)&&
		now_ms()-started>=STANDBY_INTERVAL_MS,
		"maintenance timer releases a real worker without another notification");
	for(int i=0;i<16;i++)if(ipcbus_poll(bus,0)<=0)break;
	check(event_deferred>0&&event_admitted>1,"event channel reports deferred and admitted work");
	{
		int watch=ipcbus_watch_method(bus,STANDBY_PATH,"Admit",method_lifecycle,NULL);
		int crash_error;
		check(!request(bus,"SetExempt","exempt",true,TEST_UID_A),
			"add an exemption before standbyd restarts");
		check(exempt_has(bus,TEST_UID_A),"exemption is visible before standbyd restarts");
		crash_error=watch<0?ENOMEM:crash_service(bus);
		check(!crash_error,"standbyd restarts after its process fails");
		bool screen_off=true;
		int64_t transition=0;
		check(!crash_error&&read_screen(bus,&screen_off,&transition)&&!screen_off,
			"screen state resets after standbyd restarts");
		if(!crash_error)
			check(exempt_has(bus,TEST_UID_A),
				"standbyd restores saved exemptions after restarting");
		if(watch>=0)ipcbus_close(watch);
	}
	if(method_up){
		worker exempt=start_worker(TEST_UID_A),ordinary=start_worker(TEST_UID_B);
		check(!set_screen(bus,true),"reapply screen-off after standbyd restart");
		check(finish(&exempt,TEST_UID_A,5000)&&quiet(&ordinary),
			"a retained exemption still admits its UID after restart");
		check(!set_screen(bus,false),"screen-on releases the ordinary worker");
		check(finish(&ordinary,TEST_UID_B,5000),
			"ordinary work resumes after the post-restart screen-on report");
		(void)request(bus,"SetExempt","exempt",false,TEST_UID_A);
		int watch=ipcbus_watch_method(bus,STANDBY_PATH,"Admit",method_lifecycle,NULL);
		check(watch>=0,"watch standbyd for the damaged state test");
		if(watch>=0){
			test_damaged_state(bus);
			ipcbus_close(watch);
		}
	}
done:
	(void)set_screen(bus,false);
	if(events>=0)ipcbus_close(events);
	ipcbus_destroy(bus);
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--worker"))
		return printf("%u\n",(unsigned int)geteuid())<0;
	test_policy();
	test_service();
	printf("standby selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
