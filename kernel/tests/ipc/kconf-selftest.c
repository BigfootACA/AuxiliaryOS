/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "kconf-test"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/ipc/kconf.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<limits.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

typedef struct config_service{
	ipcbus_kmethod*get;
	ipcbus_kwatch*caller;
	ipcbus_kchannel*changed;
	bool gone;
	bool deleted;
	int value;
}config_service;

typedef struct kconf_idle_wait{
	kconf_watch_t*watch;
	completion ready;
	int result;
}kconf_idle_wait;

static int wait_for_config_change(void*arg){
	kconf_idle_wait*idle=arg;
	uint64_t buf[16];
	size_t len=0;
	idle->result=kconf_watch_begin("/boot/delay",&idle->watch);
	complete(&idle->ready);
	if(idle->result)return idle->result;
	idle->result=kconf_wait(idle->watch,buf,sizeof(buf),&len,-1);
	kconf_unwatch(idle->watch);
	return idle->result;
}

static void caller_gone(uint64_t bus,void*priv){
	config_service*s=priv;
	(void)bus;
	s->gone=true;
}

static int get(ipcbus_kcall*call,void*priv){
	config_service*s=priv;
	ipcbus_view req=ipcbus_kcall_request(call);
	const char*path=ipcbus_view_string(ipcbus_view_get(req,"path"),NULL);
	uint64_t buf[8];
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!path)return -EINVAL;
	if(strcmp(path,"/boot/delay")||s->deleted)return -ENOENT;
	ipcbus_kwatch_cancel(s->caller);
	s->caller=NULL;
	if((r=ipcbus_kcall_watch_bus(call,caller_gone,s,&s->caller)))return -r;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_int(&w,s->value);
	if((r=ipcbus_writer_finish(&w,&data,&len)))return -r;
	return -ipcbus_kcall_reply(call,data,len);
}

static int appear(void*arg){
	config_service*s=arg;
	task_msleep(20);
	return ipcbus_kmethod_create(KCONF_PATH,"Get",get,s,&s->get);
}

static int withdraw(void*arg){
	ipcbus_conn*server=arg;
	struct ipcbus_recv_ent ent;
	size_t count=0;
	int r;
	r=ipcbus_conn_recv(server,NULL,0,&ent,1,selftest_wait_budget(),0,&count,NULL);
	if(r==ETIMEDOUT)panic("selftest wait failed: kconf withdrawal receives its call; last result=%d count=%zu",r,count);
	if(!r&&count&&ent.type==IPCBUS_MSG_CALL)task_msleep(20);
	else if(r!=EPIPE){
		ipcbus_conn_shutdown(server);
		return r?:EPROTO;
	}
	ipcbus_conn_shutdown(server);
	return 0;
}

static int change(config_service*s,const char*path){
	uint64_t buf[32];
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");
	ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"deleted");
	ipcbus_write_bool(&w,s->deleted);
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&len)))return r;
	return ipcbus_kchannel_send(s->changed,data,len);
}

static int kconf_selftest(void){
	config_service s={.value=42};
	kconf_watch_t*watch=NULL;
	kconf_watch_t*cancelled=NULL;
	ipcbus_conn*server=NULL;
	ipcbus_method*silent=NULL;
	ipcbus_stats before,after;
	uint64_t buf[32];
	size_t len;
	int code,r;
	int64_t value;
	task*worker;
	passed=failed=0;
	ipcbus_stats_get(&before);
	size_t config_before=ipcbus_entry_count_prefix(KCONF_PATH);
	check(kconf_get("/boot/delay",buf,sizeof(buf),&len,20)==ETIMEDOUT,
		"absent config service has a bounded wait");
	check(kconf_watch("/boot/delay",20,&watch)==ETIMEDOUT&&!watch,"absent Changed channel times out");
	check(kconf_watch("/boot/delay",0,&watch)==ETIMEDOUT&&!watch,"zero timeout never waits for a channel");
	r=kconf_watch_begin("/boot/delay",&cancelled);
	check(!r&&cancelled,"begin an event watch without polling for confd");
	if(cancelled){
		kconf_watch_cancel(cancelled);
		check(kconf_wait(cancelled,buf,sizeof(buf),&len,-1)==EPIPE,
			"cancel wakes an indefinite config event wait");
		kconf_unwatch(cancelled);
		cancelled=NULL;
	}
	{
		kconf_idle_wait idle={0};
		uint64_t before=0,after=0;
		int idle_code=0;
		completion_init(&idle.ready,"kconf-idle-wait-ready");
		worker=task_create_kernel_ex("kconf-idle-wait",wait_for_config_change,
			&idle,TASK_PRIORITY_DEFAULT,false);
		if(!check(worker!=NULL,"create an indefinite config waiter"))goto out;
		r=task_start(worker);
		if(!check(!r,"start an indefinite config waiter")){
			task_free(worker);
			goto out;
		}
		if(!check(!wait_for_completion_timeout(&idle.ready,2000),
			"publish the idle config watch before measuring it")){
			if(idle.watch)kconf_watch_cancel(idle.watch);
			(void)task_join(worker,NULL);
			goto out;
		}
		before=task_runtime_milliseconds(worker);
		task_msleep(1100);
		after=task_runtime_milliseconds(worker);
		check(after<=before+1,"an indefinite idle config wait consumes no task runtime");
		kconf_watch_cancel(idle.watch);
		check(!task_join(worker,&idle_code)&&idle_code==EPIPE,
			"cancel an idle config wait and reap its worker");
	}
	check(kconf_get("/boot/delay",buf,sizeof(buf),&len,-1)==EINVAL,"unbounded config waits are refused");
	worker=task_create_kernel_ex("kconf-appear",appear,&s,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create delayed config service"))goto out;
	if((r=task_start(worker))){task_free(worker);check(!r,"start delayed config service");goto out;}
	r=kconf_get("/boot/delay",buf,sizeof(buf),&len,INT_MAX);
	check(!task_join(worker,&code)&&!code,"delayed config publisher exits");
	if(!check(!r&&ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)&&value==42,
		"Get waits for service appearance and returns its value"))goto out;
	check(s.gone,"Get connection notifies the service when released");
	check(kconf_get("/missing",buf,sizeof(buf),&len,INT_MAX)==ENOENT&&!len&&!buf[0],
		"missing key clears the buffer and permits a caller default");
	check(kconf_get("/boot/delay",buf,0,&len,INT_MAX)==ERANGE&&len>0,"small reply reports required size");
	if(!check(!ipcbus_kchannel_create(KCONF_CHANNEL_PATH,"Changed",&s.changed),"publish config changes"))goto out;
	if(!check(!kconf_watch("/boot/delay",INT_MAX,&watch),"watch an existing config service"))goto out;
	s.value=43;
	check(!change(&s,"/unrelated")&&!change(&s,"/boot/delay"),"publish unrelated and matching changes");
	check(!kconf_wait(watch,buf,sizeof(buf),&len,-1)&&
		ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)&&value==43,
		"watch filters paths and rereads the matching value");
	s.value=44;
	check(!change(&s,"/boo")&&!change(&s,"/boot")&&
		!kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX)&&
		ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)&&value==44,
		"ancestor replacement rereads the child and ignores partial components");
	s.deleted=true;
	check(!change(&s,"/boot")&&kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX)==ENOENT&&
		!len&&!buf[0],"ancestor deletion clears the watched value");
	s.deleted=false;
	check(!change(&s,"/boot"),"publish replacement before a concurrent deletion");
	s.deleted=true;
	check(kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX)==ENOENT&&!len&&!buf[0],
		"Get not-found after replacement clears the watched value");
	s.deleted=false;
	check(kconf_wait(watch,buf,sizeof(buf),&len,20)==ETIMEDOUT,"idle config watch sleeps until its deadline");
	check(!change(&s,"/boot/delay")&&kconf_wait(watch,buf,0,&len,INT_MAX)==ERANGE&&len>0,
		"small watch buffer releases its event and reports required value size");
	ipcbus_kchannel_destroy(s.changed);
	s.changed=NULL;
	check(kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX)==ECONNRESET,"watch reports service disappearance");
	check(!ipcbus_kchannel_create(KCONF_CHANNEL_PATH,"Changed",&s.changed)&&!change(&s,"/boot/delay")&&
		!kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX),"watch survives service replacement");
	for(unsigned i=0;i<IPCBUS_SUB_QUEUE_MAX+1;i++)(void)change(&s,"/boot/delay");
	for(unsigned i=0;i<IPCBUS_SUB_QUEUE_MAX+1;i++){
		r=kconf_wait(watch,buf,sizeof(buf),&len,INT_MAX);
		if(r)break;
	}
	check(r==EOVERFLOW,"lost config events request a fresh Get");
	ipcbus_kmethod_destroy(s.get);
	s.get=NULL;
	server=ipcbus_conn_new(0,true,&r);
	if(check(server!=NULL,"create a queued config service")){
		r=ipcbus_method_create(server,NULL,KCONF_PATH,"Get",0,0,IPCBUS_MODE_DEFAULT,0,NULL,NULL,&silent);
		if(check(!r,"publish a queued Get")){
			check(kconf_get("/boot/delay",buf,sizeof(buf),&len,20)==ETIMEDOUT,"an unanswered Get times out");
			worker=task_create_kernel_ex(
				"kconf-withdraw",withdraw,server,TASK_PRIORITY_DEFAULT,false
			);
			if(!check(worker!=NULL,"create a queued service rescuer"))goto out;
			r=task_start(worker);
			if(r){
				task_free(worker);
				check(false,"start the queued service rescuer");
				goto out;
			}
			r=kconf_get("/boot/delay",buf,sizeof(buf),&len,0);
			ipcbus_conn_shutdown(server);
			check(!task_join(worker,&code)&&!code&&r==ETIMEDOUT,
				"zero budget never waits for an unanswered Get");
			if(r!=ETIMEDOUT)log_error("zero-budget Get returned %d",r);
		}
	}
	out:
	if(silent)ipcbus_method_destroy(silent);
	if(server){ipcbus_conn_shutdown(server);ipcbus_conn_put(server);}
	kconf_unwatch(watch);
	ipcbus_kwatch_cancel(s.caller);
	ipcbus_kmethod_destroy(s.get);
	ipcbus_kchannel_destroy(s.changed);
	ipcbus_stats_get(&after);
	check(config_before==ipcbus_entry_count_prefix(KCONF_PATH)&&
		before.conns==after.conns&&before.subs==after.subs&&before.calls==after.calls,
		"config helper releases names, connections, subscriptions and calls");
	log_info("kconf self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kconf,"kconf","Kernel configuration client self test",kconf_selftest,SELFTEST_DEFAULT);
