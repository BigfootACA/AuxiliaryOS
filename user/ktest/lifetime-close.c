/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * F02: a service cleans up a dead client exactly once. This compiles against
 * the lifetime interfaces and fails only when their behavior is wrong.
 */
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define MGR "/system/esysmgr"
#define UNIT "test-client-death"
#define UNIT2 "test-client-death-two"
#define LIFE_PATH "/tests/ff-lifetime-close"
#define LIFE_MEMBER "Lifetime"
#define RACE_PATH "/tests/ff-lifetime-close-race"
#define RACE_ACK "/run/esysmgr-lifetime-ack"

struct lifetime_state{
	unsigned checks,failed;
	unsigned death_events,stopped_events,running_events,second_stopped_events;
	uint64_t epoch;
	bool saw_death;
};

static void check(struct lifetime_state*state,bool ok,const char*what){
	state->checks++;
	printf("ff-lifetime-close: %s: %s\n",ok?"ok":"FAIL",what);
	if(!ok)state->failed++;
}

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static void sleep_ms(unsigned ms){
	struct timespec delay={.tv_sec=ms/1000,.tv_nsec=(long)(ms%1000)*1000000};
	while(nanosleep(&delay,&delay)<0&&errno==EINTR);
}

static int32_t lifetime(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;(void)call;(void)msg;(void)data;
	return 0;
}

static int unit_call_name(int bus,const char*name,const char*method){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	status=ipcbus_call_method(bus,MGR,method,args,&reply);
	if(status>=0)status=reply.status;
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static int unit_call(int bus,const char*method){
	return unit_call_name(bus,UNIT,method);
}

static int unit_call_oneway(int bus,const char*method){
	ipcbus_value*args=ipcbus_value_map();
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"name",ipcbus_value_string(UNIT));
	status=ipcbus_call_method_oneway(bus,MGR,method,args);
	ipcbus_value_free(args);
	return status;
}

static int watch_client_path(int bus,const char*path,uint64_t epoch);

static int watch_client(int bus,uint64_t epoch){
	return watch_client_path(bus,LIFE_PATH,epoch);
}

static int watch_client_path(int bus,const char*path,uint64_t epoch){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"path",ipcbus_value_string(path));
	ipcbus_value_set(args,"member",ipcbus_value_string(LIFE_MEMBER));
	ipcbus_value_set(args,"ownerEpoch",ipcbus_value_int((int64_t)epoch));
	status=ipcbus_call_method(bus,MGR,"WatchClient",args,&reply);
	if(status<0)status=-errno;
	else{
		status=reply.status;
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static int watch_client_args(int bus,const char*path,const char*member,uint64_t epoch){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	int status;
	if(!args)return -ENOMEM;
	ipcbus_value_set(args,"path",ipcbus_value_string(path));
	ipcbus_value_set(args,"member",ipcbus_value_string(member));
	ipcbus_value_set(args,"ownerEpoch",ipcbus_value_int((int64_t)epoch));
	status=ipcbus_call_method(bus,MGR,"WatchClient",args,&reply);
	if(status<0)status=-errno;
	else status=reply.status;
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
	return status;
}

static void ignored_client_death(int bus,int sub,const ipcbus_message*msg,void*userdata){
	(void)bus;(void)sub;(void)msg;(void)userdata;
}

static bool unprivileged_subscribe(int*result){
	int bus=ipcbus_create();
	if(bus<0)return false;
	if(setgid(1000)<0||setuid(1000)<0){
		ipcbus_destroy(bus);
		return false;
	}
	errno=0;
	*result=ipcbus_subscribe(bus,MGR,"ClientDeath",ignored_client_death,NULL);
	if(*result>=0)ipcbus_close(*result);
	else *result=-errno;
	ipcbus_destroy(bus);
	return true;
}

static void unlink_death(int link){
	if(link>=0)ipcbus_unlink_to_death(link);
}

static void unit_field(int bus,const char*field,char*out,size_t len);
static void unit_status(const char*name,int bus,char*out,size_t len);
static void drain(int bus,int timeout_ms);
static bool wait_file(const char*path,int timeout_ms);

static void race_test(struct lifetime_state*state,int observer){
	int client=-1,method=-1,ready=-1;
	unsigned death_before=0,stopped_before=0,running_before=0;
	uint64_t epoch_before=state->epoch;
	char field[32];
	unlink("/run/esysmgr-lifetime-ready");
	unlink(RACE_ACK);
	unlink("/run/esysmgr-lifetime-go");
	client=ipcbus_create();
	check(state,client>=0,"create the race client bus");
	if(client<0)return;
	ipcbus_set_timeout(client,5000);
	state->epoch=ipcbus_bus_id(client);
	method=ipcbus_create_method(client,RACE_PATH,LIFE_MEMBER,lifetime,NULL);
	check(state,method>=0,"publish the race lifetime method");
	if(method<0)goto out;
	check(state,watch_client_args(client,RACE_PATH,LIFE_MEMBER,state->epoch)==0,"register the race death link");
	if(state->failed)goto out;
	death_before=state->death_events;
	stopped_before=state->stopped_events;
	running_before=state->running_events;
	check(state,unit_call_oneway(client,"StartBound")==0,
		"the race asks to bind before the client dies");
	ready=open("/run/esysmgr-lifetime-ready",O_CREAT|O_WRONLY|O_TRUNC|O_CLOEXEC,0600);
	check(state,ready>=0,"the race test reaches the manager interleave point");
	if(ready<0)goto out;
	close(ready);ready=-1;
	check(state,wait_file(RACE_ACK,5000),"the manager acknowledges the interleave point");
	if(state->failed)goto out;
	ipcbus_destroy(client);
	client=-1;
	ready=open("/run/esysmgr-lifetime-go",O_CREAT|O_WRONLY|O_TRUNC|O_CLOEXEC,0600);
	check(state,ready>=0,"the race client is destroyed before StartBound");
	if(ready>=0)close(ready);
	ready=-1;
	drain(observer,500);
	unit_field(observer,"status",field,sizeof(field));
	check(state,!strcmp(field,"stopped")&&state->running_events==running_before,
		"the race leaves no running bound unit");
	check(state,state->stopped_events==stopped_before,
		"the pre-bind death leaves no extra bound-unit transition");
out:
	if(ready>=0)close(ready);
	if(client>=0)ipcbus_destroy(client);
	unlink("/run/esysmgr-lifetime-ready");
	unlink(RACE_ACK);
	unlink("/run/esysmgr-lifetime-go");
	state->epoch=epoch_before;
	state->death_events=death_before;
	state->stopped_events=stopped_before;
}

static void unit_event(int bus,int sub,const ipcbus_message*msg,void*userdata){
	struct lifetime_state*state=userdata;
	const char*name,*status;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	name=ipcbus_view_string(ipcbus_view_get(msg->value,"name"),NULL);
	status=ipcbus_view_string(ipcbus_view_get(msg->value,"status"),NULL);
	if(!name||!status)return;
	if(!strcmp(name,UNIT)&&!strcmp(status,"stopped"))state->stopped_events++;
	else if(!strcmp(name,UNIT2)&&!strcmp(status,"stopped"))state->second_stopped_events++;
	if(!strcmp(name,UNIT)&&!strcmp(status,"running"))state->running_events++;
}

static void death_event(int bus,int sub,const ipcbus_message*msg,void*userdata){
	struct lifetime_state*state=userdata;
	int64_t owner;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	if(ipcbus_view_int(ipcbus_view_get(msg->value,"bus"),&owner)&&
		(uint64_t)owner==state->epoch){state->death_events++;state->saw_death=true;}
}

static void death_cleanup(void*userdata){
	death_event(-1,-1,NULL,userdata);
}

static void unit_field(int bus,const char*field,char*out,size_t len){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	const char*text;
	int64_t number;
	out[0]=0;
	if(!args)return;
	ipcbus_value_set(args,"name",ipcbus_value_string(UNIT));
	if(ipcbus_call_method(bus,MGR,"Get",args,&reply)>=0&&reply.status>=0){
		ipcbus_view value=ipcbus_view_get(reply.value,field);
		if((text=ipcbus_view_string(value,NULL)))snprintf(out,len,"%s",text);
		else if(ipcbus_view_int(value,&number))snprintf(out,len,"%lld",(long long)number);
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
}

static bool wait_status(int bus,const char*want,int timeout_ms){
	char got[32];
	uint64_t deadline=now_ms()+(uint64_t)timeout_ms;
	do{
		unit_field(bus,"status",got,sizeof(got));
		if(!strcmp(got,want))return true;
		if(ipcbus_poll(bus,20)<0&&errno!=EINTR&&errno!=EAGAIN)break;
	}while(now_ms()<deadline);
	return false;
}

static void unit_status(const char*name,int bus,char*out,size_t len){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result reply={0};
	const char*text;
	out[0]=0;
	if(!args)return;
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(ipcbus_call_method(bus,MGR,"Get",args,&reply)>=0&&reply.status>=0){
		text=ipcbus_view_string(ipcbus_view_get(reply.value,"status"),NULL);
		if(text)snprintf(out,len,"%s",text);
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_value_free(args);
}

static bool wait_unit_status(const char*name,int bus,const char*want,int timeout_ms){
	char got[32];
	uint64_t deadline=now_ms()+(uint64_t)timeout_ms;
	do{
		unit_status(name,bus,got,sizeof(got));
		if(!strcmp(got,want))return true;
		if(ipcbus_poll(bus,20)<0&&errno!=EINTR&&errno!=EAGAIN)break;
	}while(now_ms()<deadline);
	return false;
}

static bool wait_event_count(int bus,unsigned*counter,unsigned want,int timeout_ms){
	uint64_t deadline=now_ms()+(uint64_t)timeout_ms;
	do{
		if(*counter>=want)return true;
		if(ipcbus_poll(bus,20)<0&&errno!=EINTR&&errno!=EAGAIN)break;
	}while(now_ms()<deadline);
	return false;
}

static bool wait_file(const char*path,int timeout_ms){
	uint64_t deadline=now_ms()+(uint64_t)timeout_ms;
	do{
		int fd=open(path,O_RDONLY|O_CLOEXEC);
		if(fd>=0){
			close(fd);
			return true;
		}
		if(errno!=ENOENT)return false;
		usleep(1000);
	}while(now_ms()<deadline);
	return false;
}

static void drain(int bus,int timeout_ms){
	uint64_t deadline=now_ms()+(uint64_t)timeout_ms;
	while(now_ms()<deadline)
		if(ipcbus_poll(bus,20)<0&&errno!=EINTR&&errno!=EAGAIN)break;
}

int ff_lifetime_close_main(int argc,char**argv){
	struct lifetime_state state={0};
	char field[32];
	unsigned death_before,stopped_before;
	unsigned second_stopped_before;
	int client=-1,observer=-1,resurrect=-1,method=-1,again=-1;
	int unit_sub=-1,death_sub=-1;
	int forged=-1,other=-1,second=-1,link=-1;
	int limit_bus[17],limit_method[17];
	pid_t child=-1;
	int child_status=0;
	int index;
	(void)argc;(void)argv;
	for(index=0;index<17;index++)limit_bus[index]=limit_method[index]=-1;
	client=ipcbus_create();
	observer=ipcbus_create();
	check(&state,client>=0&&observer>=0,"create the client and observer buses");
	if(client<0||observer<0)goto out;
	ipcbus_set_timeout(client,5000);
	ipcbus_set_timeout(observer,5000);
	state.epoch=ipcbus_bus_id(client);
	unit_sub=ipcbus_subscribe(observer,MGR,"UnitChanged",unit_event,&state);
	death_sub=ipcbus_subscribe(observer,MGR,"ClientDeath",death_event,&state);
	check(&state,unit_sub>=0&&death_sub>=0,"observe unit and client-death channels");
	if(unit_sub<0||death_sub<0)goto out;
	method=ipcbus_create_method(client,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
	check(&state,method>=0,"the client publishes its lifetime member");
	if(method<0)goto out;
	forged=ipcbus_create();
	check(&state,forged>=0,"create the forged owner bus");
	if(forged>=0){
		check(&state,watch_client_args(client,LIFE_PATH,LIFE_MEMBER,ipcbus_bus_id(forged))==-EINVAL,
			"a caller cannot name another bus as owner");
	}
	other=ipcbus_create();
	check(&state,other>=0,"create another owner bus");
	if(other>=0){
		check(&state,watch_client_args(client,LIFE_PATH,LIFE_MEMBER,ipcbus_bus_id(other))==-EINVAL,
			"the manager rejects a mismatched owner epoch");
		ipcbus_close(method);
		method=-1;
		int other_method=ipcbus_create_method(other,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
		check(&state,other_method>=0,"publish another bus's lifetime method");
		if(other_method>=0){
			check(&state,watch_client_args(client,LIFE_PATH,LIFE_MEMBER,state.epoch)==-ECONNRESET,
				"the manager rejects a method owned by another bus");
			ipcbus_close(other_method);
		}
		method=ipcbus_create_method(client,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
		check(&state,method>=0,"republish the client lifetime method");
	}
	child=fork();
	if(!child){
		int bus=ipcbus_create(),result;
		if(bus<0||setgid(1000)<0||setuid(1000)<0)_exit(2);
		ipcbus_set_timeout(bus,5000);
		result=watch_client(bus,ipcbus_bus_id(bus));
		ipcbus_destroy(bus);
		_exit(result==-EACCES?0:1);
	}
	check(&state,child>0&&waitpid(child,&child_status,0)==child&&WIFEXITED(child_status)&&
		WEXITSTATUS(child_status)==0,"an unprivileged caller cannot register a watch");
	{
		child=fork();
		if(!child){
			int result=-1;
			int ok=unprivileged_subscribe(&result);
			_exit(ok&&result==-EACCES?0:1);
		}
		check(&state,child>0&&waitpid(child,&child_status,0)==child&&
			WIFEXITED(child_status)&&WEXITSTATUS(child_status)==0,
			"an unprivileged caller cannot subscribe to ClientDeath");
	}
	check(&state,watch_client(client,state.epoch)==0,
		"the manager accepts a client death link");
	if(state.failed)goto out;
	sleep_ms(10100);
	check(&state,watch_client(client,state.epoch)==-EBUSY,
		"a duplicate client watch is rejected");
	link=ipcbus_link_to_death(observer,LIFE_PATH,LIFE_MEMBER,state.epoch,death_cleanup,&state);
	check(&state,link>=0,"observe the lifetime method with a direct death link");
	unlink_death(link);link=-1;
	drain(observer,100);
	check(&state,!state.saw_death,"unlink suppresses a queued lifetime callback");
	state.saw_death=false;
	race_test(&state,observer);
	if(state.failed)goto out;
	check(&state,unit_call(client,"StartBound")==0,
		"a root client watch remains valid beyond the ten-second idle expiry");
	if(state.failed)goto out;
	check(&state,wait_status(observer,"running",5000),"the unit reaches running");
	if(state.failed)goto out;
	check(&state,unit_call_name(client,UNIT2,"StartBound")==0,
		"the same client binds a second unit");
	check(&state,wait_unit_status(UNIT2,observer,"running",5000),
		"the second bound unit reaches running");
	if(state.failed)goto out;
	death_before=state.death_events;
	stopped_before=state.stopped_events;
	second_stopped_before=state.second_stopped_events;
	check(&state,unit_call(client,"Stop")==0,"stop one unit of the shared client");
	check(&state,wait_unit_status(UNIT,observer,"stopped",5000),
		"the stopped unit reaches stopped");
	ipcbus_destroy(client);
	client=-1;
	method=-1;
	check(&state,wait_unit_status(UNIT2,observer,"stopped",5000),
		"the remaining unit stops after its client is destroyed");
	check(&state,wait_event_count(observer,&state.death_events,death_before+1,5000),
		"the shared client is cleaned up after one unit stopped");
	check(&state,wait_event_count(observer,&state.stopped_events,stopped_before+1,5000)&&
		wait_event_count(observer,&state.second_stopped_events,second_stopped_before+1,5000),
		"both shared bindings stop exactly once");
	drain(observer,300);
	check(&state,state.death_events==death_before+1,
		"the shared client cleanup fires exactly once");
	second=ipcbus_create();
	check(&state,second>=0,"create a second client bus for method-only cleanup");
	if(second>=0){
		int second_method=ipcbus_create_method(second,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
		uint64_t second_epoch=ipcbus_bus_id(second);
		check(&state,second_method>=0,"publish the second lifetime method");
		if(second_method>=0){
			check(&state,watch_client(second,second_epoch)==0,"register the second death link");
			check(&state,unit_call_name(second,UNIT2,"StartBound")==0,
				"the method-only cleanup client binds a unit");
			check(&state,wait_unit_status(UNIT2,observer,"running",5000),
				"the method-only cleanup unit reaches running");
			state.death_events=0;
			state.second_stopped_events=0;
			state.epoch=second_epoch;
			ipcbus_close(second_method);
			check(&state,wait_event_count(observer,&state.death_events,1,5000),
				"closing the lifetime method reports one client cleanup");
			check(&state,wait_unit_status(UNIT2,observer,"stopped",5000),
				"closing the lifetime method stops its bound unit");
			check(&state,wait_event_count(observer,&state.second_stopped_events,1,5000),
				"the method-only unit stop is observed once");
			check(&state,state.death_events==1&&state.second_stopped_events==1,
				"closing only the lifetime method cleans up once");
			ipcbus_destroy(second);
			second=-1;
			drain(observer,300);
			check(&state,state.death_events==1&&state.second_stopped_events==1,
				"closing the second bus does not clean up twice");
		}
	}
	check(&state,wait_unit_status(UNIT2,observer,"stopped",5000),
		"the unit stops when the registration bus closes");
	drain(observer,300);
	check(&state,state.death_events==1,"one cleanup runs for the dead client");
	check(&state,state.second_stopped_events==1,
		"exactly one stopped transition is published");
	/* A later owner of the same name is new, not a resurrection. */
	resurrect=ipcbus_create();
	check(&state,resurrect>=0,"create a replacement owner bus");
	if(resurrect>=0){
		again=ipcbus_create_method(resurrect,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
		check(&state,again>=0,"a later owner takes the same path and member");
		drain(observer,300);
		unit_field(observer,"status",field,sizeof(field));
		check(&state,!strcmp(field,"stopped"),
			"a new owner does not resurrect the stopped unit");
		check(&state,state.death_events==1&&state.second_stopped_events==1,
			"cleanup does not fire twice");
		ipcbus_destroy(resurrect);
		resurrect=-1;
		again=-1;
	}
	resurrect=ipcbus_create();
	if(resurrect>=0){
		again=ipcbus_create_method(resurrect,LIFE_PATH,LIFE_MEMBER,lifetime,NULL);
		check(&state,again>=0&&watch_client(resurrect,ipcbus_bus_id(resurrect))==0,
			"watch a client before rebinding");
		check(&state,unit_call_name(resurrect,UNIT,"StartBound")==0,
			"the watched client binds a unit");
		check(&state,wait_unit_status(UNIT,observer,"running",5000),
			"the rebind starts its unit");
		check(&state,unit_call_name(resurrect,UNIT,"Stop")==0,"stop the bound unit");
		check(&state,wait_unit_status(UNIT,observer,"stopped",5000),
			"the rebind stop completes");
		check(&state,watch_client(resurrect,ipcbus_bus_id(resurrect))==0,
			"watch the client again after a normal stop");
		check(&state,unit_call_name(resurrect,UNIT,"StartBound")==0,
			"the rewatched client binds again");
		check(&state,wait_unit_status(UNIT,observer,"running",5000),
			"the rewatched client reaches running");
		ipcbus_destroy(resurrect);
		resurrect=-1;
		again=-1;
		drain(observer,300);
	}
	death_before=state.death_events;
	stopped_before=state.stopped_events;
	second_stopped_before=state.second_stopped_events;
	for(index=0;index<16;index++){
		char limit_path[64];
		snprintf(limit_path,sizeof(limit_path),"/tests/ff-lifetime-limit-%d",index);
		limit_bus[index]=ipcbus_create();
		check(&state,limit_bus[index]>=0,"create a client for the watch limit");
		if(limit_bus[index]<0)break;
		limit_method[index]=ipcbus_create_method(limit_bus[index],limit_path,
			LIFE_MEMBER,lifetime,NULL);
		check(&state,limit_method[index]>=0,"publish a lifetime method at the limit");
		if(limit_method[index]<0)break;
		int limit_status=watch_client_path(limit_bus[index],limit_path,
				ipcbus_bus_id(limit_bus[index]));
		check(&state,limit_status==0,"fill the client lifetime watch list");
		if(limit_status)break;
	}
		int limit_index=16;
		limit_bus[limit_index]=ipcbus_create();
		check(&state,limit_bus[limit_index]>=0,"create a client beyond the watch limit");
		if(limit_bus[limit_index]>=0){
			char limit_path[64];
			snprintf(limit_path,sizeof(limit_path),"/tests/ff-lifetime-limit-beyond");
			limit_method[limit_index]=ipcbus_create_method(limit_bus[limit_index],
				limit_path,LIFE_MEMBER,lifetime,NULL);
			check(&state,limit_method[limit_index]>=0,
				"publish a method beyond the watch limit");
			if(limit_method[limit_index]>=0){
				int limit_status=watch_client_path(limit_bus[limit_index],limit_path,
					ipcbus_bus_id(limit_bus[limit_index]));
				check(&state,limit_status==-ENOSPC,"the watch list rejects a new link");
				int limit_retry=watch_client(limit_bus[0],ipcbus_bus_id(limit_bus[0]));
				check(&state,limit_retry==-EBUSY,"failed admission keeps existing links");
			}
		}
	drain(observer,300);
	check(&state,state.death_events==death_before&&
		state.stopped_events==stopped_before&&
		state.second_stopped_events==second_stopped_before,
		"the watch limit leaves existing cleanup counts unchanged");
out:
	unlink_death(link);
	for(index=0;index<17;index++){
		if(limit_method[index]>=0)ipcbus_close(limit_method[index]);
		if(limit_bus[index]>=0)ipcbus_destroy(limit_bus[index]);
	}
	if(second>=0)ipcbus_destroy(second);
	if(other>=0)ipcbus_destroy(other);
	if(forged>=0)ipcbus_destroy(forged);
	if(again>=0)ipcbus_close(again);
	if(method>=0)ipcbus_close(method);
	if(unit_sub>=0)ipcbus_close(unit_sub);
	if(death_sub>=0)ipcbus_close(death_sub);
	if(client>=0)ipcbus_destroy(client);
	if(resurrect>=0)ipcbus_destroy(resurrect);
	if(observer>=0)ipcbus_destroy(observer);
	printf("ff-lifetime-close: %u checks, %u failures\n",state.checks,state.failed);
	return state.failed?1:0;
}
