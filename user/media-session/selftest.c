/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define MEDIA_SESSION_TEST 1
#include<errno.h>
#include<fcntl.h>
#include<aux/permissions.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<linux/input.h>
#include<sys/wait.h>
#include"media-session-private.h"

#define TEST_FOCUS_COUNT 40U
#define TEST_ROOT_SESSIONS 8U
#define TEST_OWNER_SESSIONS 8U
#define TEST_AUDIO_PREFIX "/system/audio/streams/media-test/"

static unsigned passed,failed;
static volatile sig_atomic_t stopping;
static volatile sig_atomic_t release_child;
static volatile sig_atomic_t proceed_child;

typedef struct test_events{
	unsigned count;
	bool malformed;
	char action[16];
	char path[AUX_MEDIASESSION_PATH_MAX];
	int64_t id;
}test_events;

typedef struct test_focus{
	int bus;
	char paths[TEST_FOCUS_COUNT][AUX_MEDIASESSION_AUDIO_MAX];
	int props[TEST_FOCUS_COUNT];
	int owner_uid_props[TEST_FOCUS_COUNT];
	int owner_bus_props[TEST_FOCUS_COUNT];
}test_focus;

typedef struct child_report{
	int32_t stage,opened,extra_error,lease_closed;
	int32_t state_denied,close_denied,action_denied,focus_denied;
	int64_t id;
	uint64_t bus;
	char path[AUX_MEDIASESSION_PATH_MAX];
	char audio[AUX_MEDIASESSION_AUDIO_MAX];
}child_report;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		printf("FAIL: media session: %s\n",message);
	}
}

static void stop_signal(int signal){
	(void)signal;
	stopping=1;
}

static void release_signal(int signal){
	(void)signal;
	release_child=1;
}

static void proceed_signal(int signal){
	(void)signal;
	proceed_child=1;
}

static __attribute__((noinline)) int service_loop(void){
	media_session *service;
	struct sigaction action={.sa_handler=stop_signal};
	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM,&action,NULL);
	if(!(service=calloc(1,sizeof(*service))))return 1;
	if(media_session_init(service)){
		media_session_fini(service);
		free(service);
		return 1;
	}
	while(!stopping)
		if(media_session_poll(service,50)<0&&errno!=EINTR)break;
	media_session_fini(service);
	free(service);
	return 0;
}

static void session_event(int bus,int subscription,const ipcbus_message*msg,
	void*private){
	test_events*events=private;
	const char*action,*path;
	size_t action_length,path_length;
	int64_t id;
	(void)bus;(void)subscription;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	action=ipcbus_view_string(ipcbus_view_get(msg->value,"action"),
		&action_length);
	path=ipcbus_view_string(ipcbus_view_get(msg->value,"path"),
		&path_length);
	if(!action||action_length>=sizeof(events->action))events->malformed=true;
	else strlcpy(events->action,action,sizeof(events->action));
	if(!path||path_length>=sizeof(events->path)||
	   !ipcbus_view_int(ipcbus_view_get(msg->value,"id"),&id)||id<=0)
		events->malformed=true;
	else{
		strlcpy(events->path,path,sizeof(events->path));
		events->id=id;
	}
	events->count++;
}

static bool wait_count(int bus,test_events*events,unsigned count,
	unsigned timeout_ms){
	for(unsigned elapsed=0;elapsed<timeout_ms&&events->count<count;
	    elapsed+=10)
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return false;
	return events->count>=count;
}

static void wait_quiet(int bus,unsigned timeout_ms){
	for(unsigned elapsed=0;elapsed<timeout_ms;elapsed+=10)
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return;
}

static int call_empty(int bus,const char*path,const char*name){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int status,r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,path,name,&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0)return errno=-status,-1;
	return 0;
}

static int wait_service(int bus){
	aux_mediasession_current current;
	for(unsigned i=0;i<200;i++){
		if(!aux_mediasession_current_get(bus,&current))return 0;
		usleep(10000);
	}
	return -1;
}

#ifdef MEDIA_SESSION_TEST
static int test_fail(int bus,unsigned value){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int status,r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_int(&writer,(int64_t)value);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,AUX_MEDIASESSION_PATH,"TestFail",
		&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0)return errno=-status,-1;
	return 0;
}
#endif

static int focus_create_stream(test_focus*focus,unsigned index){
	ipcbus_value*value;
	if(index>=TEST_FOCUS_COUNT)return errno=EINVAL,-1;
	snprintf(focus->paths[index],sizeof(focus->paths[index]),
		TEST_AUDIO_PREFIX "%u",index);
	if(!(value=ipcbus_value_string("inactive")))return -1;
	focus->props[index]=ipcbus_create_property(focus->bus,
		focus->paths[index],"Focus",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(!(value=ipcbus_value_int(0)))return -1;
	focus->owner_uid_props[index]=ipcbus_create_property(focus->bus,
		focus->paths[index],"OwnerUid",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(!(value=ipcbus_value_int(0)))return -1;
	focus->owner_bus_props[index]=ipcbus_create_property(focus->bus,
		focus->paths[index],"OwnerBus",IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(focus->props[index]<0||focus->owner_uid_props[index]<0||
	   focus->owner_bus_props[index]<0||
	   ipcbus_chmod(focus->props[index],0444)<0||
	   ipcbus_chmod(focus->owner_uid_props[index],0444)<0||
	   ipcbus_chmod(focus->owner_bus_props[index],0444)<0)return -1;
	return 0;
}

static int focus_init(test_focus*focus){
	memset(focus,0,sizeof(*focus));
	focus->bus=-1;
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++){
		focus->props[i]=-1;
		focus->owner_uid_props[i]=-1;
		focus->owner_bus_props[i]=-1;
	}
	focus->bus=ipcbus_create();
	if(focus->bus<0)return -1;
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++)
		if(focus_create_stream(focus,i))return -1;
	return 0;
}

static int focus_set(test_focus*focus,unsigned index,bool active){
	ipcbus_value*value;
	int r;
	if(index>=TEST_FOCUS_COUNT)return errno=EINVAL,-1;
	if(!(value=ipcbus_value_string(active?"active":"inactive")))return -1;
	r=ipcbus_property_set(focus->props[index],value);
	ipcbus_value_free(value);
	return r;
}

static int focus_set_owner(test_focus*focus,unsigned index,uid_t uid,
	uint64_t bus){
	ipcbus_value*value;
	int r;
	if(index>=TEST_FOCUS_COUNT)return errno=EINVAL,-1;
	if(!(value=ipcbus_value_int((int64_t)uid)))return -1;
	r=ipcbus_property_set(focus->owner_uid_props[index],value);
	ipcbus_value_free(value);
	if(r)return r;
	if(!(value=ipcbus_value_int((int64_t)bus)))return -1;
	r=ipcbus_property_set(focus->owner_bus_props[index],value);
	ipcbus_value_free(value);
	return r;
}

static void focus_fini(test_focus*focus){
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++)
		if(focus->owner_uid_props[i]>=0)
			ipcbus_close(focus->owner_uid_props[i]);
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++)
		if(focus->owner_bus_props[i]>=0)
			ipcbus_close(focus->owner_bus_props[i]);
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++)
		if(focus->props[i]>=0)ipcbus_close(focus->props[i]);
	if(focus->bus>=0)ipcbus_destroy(focus->bus);
}

static int raw_open(int bus,const char*audio,const aux_mediasession_info*info,
	int*lease,uint64_t*id,char*path,size_t path_size){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int pipefd[2]={-1,-1},error;
	int64_t number;
	int r;
	*lease=-1;
	if(pipe2(pipefd,O_CLOEXEC)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"lease");
	ipcbus_write_fd(&writer,pipefd[0]);
	ipcbus_write_key(&writer,"audio");
	ipcbus_write_string(&writer,audio);
	ipcbus_write_key(&writer,"title");
	ipcbus_write_string(&writer,info->title);
	ipcbus_write_key(&writer,"state");
	ipcbus_write_string(&writer,media_session_state_name(info->state));
	ipcbus_write_key(&writer,"actions");
	ipcbus_write_array_begin(&writer);
	for(uint32_t action=AUX_MEDIASESSION_ACTION_PLAY;action&
	   AUX_MEDIASESSION_ACTION_ALL;action<<=1)
		if(info->actions&action)
			ipcbus_write_string(&writer,media_session_action_name(action));
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,AUX_MEDIASESSION_PATH,"Create",&writer,
		&result);
	ipcbus_writer_fini(&writer);
	close(pipefd[0]);
	if(r<0){error=errno;goto fail;}
	if(result.status<0){error=-result.status;goto fail;}
	const char*created=ipcbus_view_string(ipcbus_view_get(result.value,
		"path"),NULL);
	if(!created||!*created||strlen(created)>=path_size||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"id"),&number)||number<=0){
		error=EPROTO;goto fail;
	}
	strlcpy(path,created,path_size);
	*id=(uint64_t)number;
	*lease=pipefd[1];
	ipcbus_result_release(bus,&result);
	return 0;
fail:
	ipcbus_result_release(bus,&result);
	*lease=pipefd[1];
	errno=error;
	return -1;
}

static bool lease_closed(int fd){
	char byte='x';
	return fd>=0&&write(fd,&byte,1)<0&&errno==EPIPE;
}

static int input_open(int bus,const char*object,char*path,size_t size){
	ipcbus_writer writer;
	ipcbus_result result={0};
	const char*created;
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,object,"Open",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	if(status<0){
		ipcbus_result_release(bus,&result);
		return errno=-status,-1;
	}
	created=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!created||!*created||strlen(created)>=size){
		ipcbus_result_release(bus,&result);
		return errno=EPROTO,-1;
	}
	strlcpy(path,created,size);
	ipcbus_result_release(bus,&result);
	return 0;
}

static int input_inject(int bus,const char*path,uint16_t code){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"events");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_int(&writer,EV_KEY);
	ipcbus_write_key(&writer,"code");ipcbus_write_int(&writer,code);
	ipcbus_write_key(&writer,"value");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_int(&writer,EV_SYN);
	ipcbus_write_key(&writer,"code");ipcbus_write_int(&writer,SYN_REPORT);
	ipcbus_write_key(&writer,"value");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,path,"Inject",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0)return errno=-status,-1;
	return 0;
}

static int input_grab(int bus,const char*path,bool grab){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"exclusive");ipcbus_write_bool(&writer,grab);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,path,"Grab",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0)return errno=-status,-1;
	return 0;
}

static int unauthorized_open(const char*object){
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(!child){
		int bus;
		char path[MEDIA_SESSION_INPUT_PATH_MAX];
		if(setgroups(0,NULL)||setgid(65534)||setuid(65534))_exit(2);
		if((bus=ipcbus_create())<0)_exit(3);
		if(!input_open(bus,object,path,sizeof(path)))_exit(1);
		_exit(errno==EACCES?0:1);
	}
	if(waitpid(child,&status,0)<0)return -1;
	return WIFEXITED(status)&&WEXITSTATUS(status)==0?0:-1;
}

static bool denied(int r,int error){return r<0&&errno==error;}

static bool foreign_denied(int bus,const char*path,
	const aux_mediasession_info*info,uint32_t action,child_report*report){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	media_session_info_write(&writer,info);
	r=ipcbus_write_property_writer(bus,path,"State",&writer);
	ipcbus_writer_fini(&writer);
	report->state_denied=denied(r,EACCES);
	r=call_empty(bus,path,"Close");
	report->close_denied=denied(r,EACCES);
	r=call_empty(bus,path,action==AUX_MEDIASESSION_ACTION_PAUSE?"Pause":
		action==AUX_MEDIASESSION_ACTION_NEXT?"Next":"Stop");
	report->action_denied=denied(r,EACCES);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,path);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,AUX_MEDIASESSION_PATH,"SetFocus",
		&writer,&result);
	ipcbus_writer_fini(&writer);
	if(!r&&result.status<0){errno=-result.status;r=-1;}
	ipcbus_result_release(bus,&result);
	report->focus_denied=denied(r,EACCES);
	return report->state_denied&&report->close_denied&&
		report->action_denied&&report->focus_denied;
}

static int drop_to(uid_t uid){
	return setgroups(0,NULL)||setgid(uid)||setuid(uid)?-1:0;
}

static int owner_child(uid_t uid,unsigned first,unsigned count,
	int extra_focus,int report_fd,test_focus*focus){
	aux_mediasession_info info;
	aux_mediasession*sessions=NULL;
	child_report report={0};
	int bus=-1,other=-1,extra_lease=-1;
	uint64_t extra_id;
	char extra_path[AUX_MEDIASESSION_PATH_MAX];
	struct sigaction proceed={.sa_handler=proceed_signal};
	struct sigaction release={.sa_handler=release_signal};
	sigemptyset(&proceed.sa_mask);
	sigemptyset(&release.sa_mask);
	sigaction(SIGUSR1,&proceed,NULL);
	sigaction(SIGUSR2,&release,NULL);
	if(drop_to(uid)){
		report.stage=-1;
		goto out;
	}
	aux_mediasession_info_init(&info,"Quota stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0){
		report.stage=-1;
		goto out;
	}
	report.stage=1;
	report.bus=ipcbus_bus_id(bus);
	(void)write(report_fd,&report,sizeof(report));
	while(!proceed_child)usleep(10000);
	if(!(sessions=calloc(count,sizeof(*sessions)))){
		report.stage=-1;
		goto out;
	}
	for(;report.opened<(int32_t)count;report.opened++)
		if(aux_mediasession_open(bus,focus->paths[first+report.opened],
		   &info,&sessions[report.opened])){
			printf("media session test: owner child %u open %d errno=%d\n",
				(unsigned)uid,report.opened,errno);
			break;
		}
	if(extra_focus>=0&&report.opened==(int32_t)count){
		if(raw_open(bus,focus->paths[extra_focus],&info,&extra_lease,
		   &extra_id,extra_path,sizeof(extra_path))<0){
			report.extra_error=errno;
			report.lease_closed=lease_closed(extra_lease);
			if(extra_lease>=0)close(extra_lease);
		}else{
			report.extra_error=0;
			close(extra_lease);
		}
	}
	if(report.opened>0){
		report.id=(int64_t)sessions[0].id;
		strlcpy(report.path,sessions[0].path,sizeof(report.path));
		strlcpy(report.audio,focus->paths[first],sizeof(report.audio));
		if((other=ipcbus_create())>=0)
			(void)foreign_denied(other,sessions[0].path,&info,
				AUX_MEDIASESSION_ACTION_PAUSE,&report);
	}
	report.stage=2;
out:
	(void)write(report_fd,&report,sizeof(report));
	if(report.stage==2)while(!release_child)usleep(10000);
	for(int32_t i=0;i<report.opened;i++)aux_mediasession_disconnect(&sessions[i]);
	free(sessions);
	if(other>=0)ipcbus_destroy(other);
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static int single_child(uid_t uid,unsigned focus_index,bool expect_fail,
	int report_fd,test_focus*focus){
	aux_mediasession_info info;
	child_report report={0};
	int bus=-1,lease=-1;
	uint64_t id;
	char path[AUX_MEDIASESSION_PATH_MAX];
	struct sigaction proceed={.sa_handler=proceed_signal};
	sigemptyset(&proceed.sa_mask);
	sigaction(SIGUSR1,&proceed,NULL);
	if(drop_to(uid)){
		report.stage=-1;
		goto out;
	}
	aux_mediasession_info_init(&info,"Quota stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0){
		report.stage=-1;
		goto out;
	}
	report.stage=1;
	report.bus=ipcbus_bus_id(bus);
	(void)write(report_fd,&report,sizeof(report));
	while(!proceed_child)usleep(10000);
	if(raw_open(bus,focus->paths[focus_index],&info,&lease,&id,path,
	   sizeof(path))<0){
		report.extra_error=errno;
		report.lease_closed=lease_closed(lease);
		if(lease>=0)close(lease);
	}else{
		report.extra_error=0;
		report.id=(int64_t)id;
		strlcpy(report.path,path,sizeof(report.path));
		close(lease);
	}
	if(expect_fail)report.opened=report.extra_error==ENOSPC&&report.lease_closed;
	else report.opened=report.extra_error==0;
	report.stage=2;
out:
	(void)write(report_fd,&report,sizeof(report));
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static int attacker_child(uid_t uid,const char*path,uint32_t action,
	int report_fd){
	child_report report={0};
	aux_mediasession_info info;
	int bus=-1;
	if(drop_to(uid))goto out;
	aux_mediasession_info_init(&info,"Attack",
		AUX_MEDIASESSION_STATE_PAUSED,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0)goto out;
	report.opened=foreign_denied(bus,path,&info,action,&report)?1:0;
out:
	(void)write(report_fd,&report,sizeof(report));
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static int stream_attacker_child(uid_t uid,const char*audio,int report_fd){
	aux_mediasession_info info;
	child_report report={0};
	int bus=-1,lease=-1;
	uint64_t id;
	char path[AUX_MEDIASESSION_PATH_MAX];
	if(drop_to(uid))goto out;
	aux_mediasession_info_init(&info,"Stream attack",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0)goto out;
	if(raw_open(bus,audio,&info,&lease,&id,path,sizeof(path))<0){
		report.extra_error=errno;
		report.lease_closed=lease_closed(lease);
		report.opened=report.extra_error==EACCES&&report.lease_closed;
		if(lease>=0)close(lease);
	}else close(lease);
out:
	(void)write(report_fd,&report,sizeof(report));
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static int victim_child(uid_t uid,unsigned focus_index,int report_fd,
	test_focus*focus){
	aux_mediasession_info info;
	aux_mediasession session;
	child_report report={0};
	struct sigaction proceed={.sa_handler=proceed_signal};
	struct sigaction release={.sa_handler=release_signal};
	int bus=-1;
	bool active=false;
	memset(&session,0,sizeof(session));
	session.lease=-1;
	sigemptyset(&proceed.sa_mask);
	sigemptyset(&release.sa_mask);
	sigaction(SIGUSR1,&proceed,NULL);
	sigaction(SIGUSR2,&release,NULL);
	if(drop_to(uid)){
		report.stage=-1;
		goto out;
	}
	aux_mediasession_info_init(&info,"Victim stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0){
		report.stage=-1;
		goto out;
	}
	report.stage=1;
	report.bus=ipcbus_bus_id(bus);
	strlcpy(report.audio,focus->paths[focus_index],sizeof(report.audio));
	(void)write(report_fd,&report,sizeof(report));
	while(!proceed_child)usleep(10000);
	if(aux_mediasession_open(bus,focus->paths[focus_index],&info,&session)){
		report.stage=-1;
		report.extra_error=errno;
		goto out;
	}
	active=true;
	report.stage=2;
	report.opened=1;
	report.id=(int64_t)session.id;
	strlcpy(report.path,session.path,sizeof(report.path));
out:
	(void)write(report_fd,&report,sizeof(report));
	if(active){
		while(!release_child)usleep(10000);
		aux_mediasession_disconnect(&session);
	}
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static int read_report(int fd,child_report*report){
	struct pollfd ready={.fd=fd,.events=POLLIN};
	size_t done=0;
	if(poll(&ready,1,10000)<=0)return -1;
	while(done<sizeof(*report)){
		ssize_t r=read(fd,(uint8_t*)report+done,sizeof(*report)-done);
		if(r<0&&errno==EINTR)continue;
		if(r<=0)return -1;
		done+=(size_t)r;
	}
	return 0;
}

static int read_string_property(int bus,const char*path,const char*name,
	char*out,size_t size){
	ipcbus_result result={0};
	const char*value;
	size_t length;
	if(ipcbus_read_property(bus,path,name,&result)<0)return -1;
	value=ipcbus_view_string(result.value,&length);
	if(!value||length>=size){
		ipcbus_result_release(bus,&result);
		return errno=EPROTO,-1;
	}
	memcpy(out,value,length);
	out[length]=0;
	ipcbus_result_release(bus,&result);
	return 0;
}

static int64_t input_scans;    // as of the last test_input_info()

static void test_input_retry(void){
	static media_session service;
	ipcbus_message lost={.type=IPCBUS_MSG_LOST};
	unsigned tries=0;
	media_session_input_scanned(&service,true,1000);
	check(service.next_input_scan==
		1000+MEDIA_SESSION_INPUT_RETRY_MS*1000000ULL,
		"a failed input scan is tried again soon");
	media_session_input_scanned(&service,false,2000);
	check(service.next_input_scan==UINT64_MAX&&!service.input_retry_ms,
		"a good input scan leaves nothing to wake for");
	while(tries<64){
		media_session_input_scanned(&service,true,0);
		if(service.next_input_scan==UINT64_MAX)break;
		tries++;
	}
	check(tries>1&&tries<64,"input scans that keep failing come to an end");
	media_session_input_collection_event(-1,-1,&lost,&service);
	check(!service.next_input_scan,"lost device changes start a scan");
}

static int test_input_info(int bus,unsigned*count,char*path,size_t size){
	ipcbus_writer writer;
	ipcbus_result result={0};
	const char*value;
	size_t length;
	int64_t number;
	int r,status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result.timeout_ms=2000;
	r=ipcbus_call_method_writer(bus,AUX_MEDIASESSION_PATH,"TestInput",
		&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	status=result.status;
	if(status<0){
		ipcbus_result_release(bus,&result);
		return errno=-status,-1;
	}
	value=ipcbus_view_string(ipcbus_view_get(result.value,"path"),&length);
	if(!value||length>=size||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"count"),&number)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"scans"),&input_scans)||
	   number<0){
		ipcbus_result_release(bus,&result);
		return errno=EPROTO,-1;
	}
	memcpy(path,value,length);
	path[length]=0;
	*count=(unsigned)number;
	ipcbus_result_release(bus,&result);
	return 0;
}

static int publish_owner_only(int bus,const char*path,uid_t uid,
	uint64_t owner_bus,int*uid_prop,int*bus_prop){
	ipcbus_value*value;
	*uid_prop=*bus_prop=-1;
	if(!(value=ipcbus_value_int((int64_t)uid)))return -1;
	*uid_prop=ipcbus_create_property(bus,path,"OwnerUid",
		IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(*uid_prop<0)return -1;
	if(!(value=ipcbus_value_int((int64_t)owner_bus)))return -1;
	*bus_prop=ipcbus_create_property(bus,path,"OwnerBus",
		IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(*bus_prop<0)return -1;
	if(ipcbus_chmod(*uid_prop,0444)<0||ipcbus_chmod(*bus_prop,0444)<0)
		return -1;
	return 0;
}

static int real_stream_open(int*out_bus,char*path,size_t size,int*out_lease){
	ipcbus_writer writer;
	ipcbus_result result={0};
	const void*data;
	size_t length=0;
	const char*created;
	int lease[2]={-1,-1},bus=-1,r;
	*out_bus=-1;
	*out_lease=-1;
	path[0]=0;
	if((bus=ipcbus_create())<0)goto fail;
	if(pipe2(lease,O_CLOEXEC)<0)goto fail;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"format");
	ipcbus_write_string(&writer,"s16le");
	ipcbus_write_key(&writer,"rate");
	ipcbus_write_int(&writer,48000);
	ipcbus_write_key(&writer,"channels");
	ipcbus_write_int(&writer,2);
	ipcbus_write_key(&writer,"period_frames");
	ipcbus_write_int(&writer,1024);
	ipcbus_write_key(&writer,"periods");
	ipcbus_write_int(&writer,4);
	ipcbus_write_key(&writer,"usage");
	ipcbus_write_string(&writer,"media");
	ipcbus_write_key(&writer,"content");
	ipcbus_write_string(&writer,"music");
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,"playback");
	ipcbus_write_key(&writer,"exclusive");
	ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"lease");
	ipcbus_write_fd(&writer,lease[0]);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	result.timeout_ms=2000;
	if(!r)r=ipcbus_call_method_writer(bus,"/system/audio",
		"OpenStream",&writer,&result);
	ipcbus_writer_fini(&writer);
	close(lease[0]);
	lease[0]=-1;
	if(r<0||result.status<0){
		if(result.status<0)errno=-result.status;
		goto fail;
	}
	created=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!created||!*created||strlen(created)>=size){
		errno=EPROTO;
		goto fail;
	}
	strlcpy(path,created,size);
	ipcbus_result_release(bus,&result);
	*out_bus=bus;
	*out_lease=lease[1];
	return 0;
fail:
	r=errno;
	ipcbus_result_release(bus>=0?bus:0,&result);
	if(lease[0]>=0)close(lease[0]);
	if(lease[1]>=0)close(lease[1]);
	if(bus>=0)ipcbus_destroy(bus);
	errno=r;
	return -1;
}

static __attribute__((noinline)) int test_lost(int control,int owner,
	int input,const char*input_path,test_focus*focus,pid_t service){
	static aux_mediasession session;
	static test_events events;
	aux_mediasession_info info;
	aux_mediasession_current current;
	char tracked[MEDIA_SESSION_INPUT_PATH_MAX]={0};
	char after[MEDIA_SESSION_INPUT_PATH_MAX]={0};
	unsigned count=0,before;
	int subscription=-1,result=1;
	memset(&session,0,sizeof(session));
	session.lease=-1;
	memset(&events,0,sizeof(events));
	check(!focus_set_owner(focus,38,0,ipcbus_bus_id(owner))&&
		!focus_set(focus,38,true),
		"the LOST test stream is owned by the caller and active");
	aux_mediasession_info_init(&info,"LOST stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if(aux_mediasession_open(owner,focus->paths[38],&info,&session)){
		printf("media session test: LOST session open errno=%d\n",errno);
		check(false,"the LOST test session opens");
		goto out;
	}
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==session.id,"the LOST test session is current");
	if((subscription=aux_mediasession_watch_events(owner,session.path,
	   session_event,&events))<0){
		check(false,"the LOST test subscribes to session events");
		goto out;
	}
	if(test_input_info(control,&count,tracked,sizeof(tracked))||!count){
		check(false,"the service tracks a media-key input session");
		goto out;
	}
	int64_t scans=input_scans;
	kill(service,SIGSTOP);
	for(unsigned i=0;i<300;i++)
		if(focus_set(focus,38,true)||
		   input_inject(input,input_path,KEY_PLAYPAUSE))break;
	kill(service,SIGCONT);
	usleep(1500000);
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==session.id,
		"lost focus events keep the current media session");
	check(!test_input_info(control,&count,after,sizeof(after))&&count==1&&
		!strcmp(tracked,after),
		"lost input events resync without opening another session");
	check(input_scans==scans,"key events do not make the service look for devices");
	wait_quiet(owner,500);
	before=events.count;
	check(!input_inject(input,input_path,KEY_NEXTSONG),
		"a media key is injected after the input resync");
	for(unsigned elapsed=0;elapsed<2000&&strcmp(events.action,"next");
	    elapsed+=10)
		if(ipcbus_poll(owner,10)<0&&errno!=EINTR)break;
	check(events.count>before&&!strcmp(events.action,"next"),
		"media keys still follow the focus after the input resync");
	result=0;
out:
	if(subscription>=0)ipcbus_close(subscription);
	aux_mediasession_disconnect(&session);
	usleep(200000);
	return result;
}

static __attribute__((noinline)) int test_real_audio(int control,int owner,
	int input,const char*input_path,test_focus*focus){
	static const char no_focus[]=
		"/system/audio/streams/media-session-test/no-focus";
	static aux_mediasession session;
	static test_events events;
	aux_mediasession_info info;
	aux_mediasession_current current;
	char audio[AUX_MEDIASESSION_AUDIO_MAX]={0};
	char state[32]={0};
	char probe[AUX_MEDIASESSION_PATH_MAX]={0};
	uint64_t id=0;
	int uid_prop=-1,bus_prop=-1;
	int bus=-1,lease=-1,subscription=-1,failed,result=1;
	(void)focus;
	memset(&session,0,sizeof(session));
	session.lease=-1;
	memset(&events,0,sizeof(events));
	for(unsigned i=0;i<300;i++){
		if(!real_stream_open(&bus,audio,sizeof(audio),&lease))break;
		usleep(100000);
	}
	if(bus<0){
		check(false,"a real audiod stream opens");
		goto out;
	}
	if(call_empty(bus,audio,"Start")){
		check(false,"the real audiod stream starts");
		goto out;
	}
	check(true,"the real audiod stream starts");
	for(unsigned i=0;i<200;i++){
		state[0]=0;
		if(!read_string_property(bus,audio,"Focus",state,sizeof(state))&&
		   !strcmp(state,"active"))break;
		usleep(10000);
	}
	check(!strcmp(state,"active"),
		"the real stream takes an active audio focus");
	aux_mediasession_info_init(&info,"Real stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if(aux_mediasession_open(bus,audio,&info,&session)){
		printf("media session test: real session open errno=%d\n",errno);
		check(false,"a media session binds the real audio stream");
		goto out;
	}
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==session.id,
		"the real focused stream becomes the current session");
	if((subscription=aux_mediasession_watch_events(bus,session.path,
	   session_event,&events))<0){
		check(false,"the real session owner subscribes to actions");
		goto out;
	}
	check(!input_inject(input,input_path,KEY_PLAYPAUSE),
		"a media key is injected for the real stream");
	check(wait_count(bus,&events,1,1500)&&!events.malformed&&
		!strcmp(events.action,"pause")&&events.id==(int64_t)session.id,
		"the media key action follows the real audio focus");
	if(call_empty(bus,audio,"CloseStream")){
		check(false,"the real audio stream closes");
		goto out;
	}
	check(true,"the real audio stream closes");
	close(lease);
	lease=-1;
	for(unsigned i=0;i<200;i++){
		if(!aux_mediasession_current_get(control,&current)&&
		   !current.present)break;
		usleep(10000);
	}
	check(!current.present,"the ended real stream releases its session");
	strlcpy(probe,session.path,sizeof(probe));
	failed=read_string_property(control,probe,"State",state,sizeof(state));
	check(failed<0&&errno==ENOENT,
		"the ended real stream session objects are gone");
	check(!publish_owner_only(owner,no_focus,0,ipcbus_bus_id(owner),
		&uid_prop,&bus_prop),
		"the test publishes an owner for a stream without focus");
	aux_mediasession_info_init(&info,"No focus",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	failed=raw_open(owner,no_focus,&info,&lease,&id,probe,sizeof(probe));
	check(failed<0&&errno==ENOENT&&lease_closed(lease),
		"binding a stream without Focus fails with ENOENT and closes the lease");
	if(lease>=0){close(lease);lease=-1;}
	if(uid_prop>=0){ipcbus_close(uid_prop);uid_prop=-1;}
	if(bus_prop>=0){ipcbus_close(bus_prop);bus_prop=-1;}
	result=0;
out:
	if(uid_prop>=0)ipcbus_close(uid_prop);
	if(bus_prop>=0)ipcbus_close(bus_prop);
	if(subscription>=0)ipcbus_close(subscription);
	if(lease>=0)close(lease);
	if(bus>=0)ipcbus_destroy(bus);
	aux_mediasession_disconnect(&session);
	return result;
}

static __attribute__((noinline)) pid_t start_owner(uid_t uid,unsigned first,
	unsigned count,
	int extra_focus,test_focus*focus,child_report*report){
	int report_pipe[2]={-1,-1};
	static child_report ready;
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)goto fail;
	child=fork();
	if(child<0)goto fail;
	if(!child){
		close(report_pipe[0]);
		owner_child(uid,first,count,extra_focus,report_pipe[1],focus);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],&ready)<0||ready.stage!=1||!ready.bus){
		printf("media session test: owner child %u report failed\n",(unsigned)uid);
		close(report_pipe[0]);
		kill(child,SIGKILL);
		(void)waitpid(child,NULL,0);
		return -1;
	}
	for(unsigned i=0;i<count;i++)
		if(focus_set_owner(focus,first+i,uid,ready.bus))goto fail_child;
	if(extra_focus>=0&&focus_set_owner(focus,(unsigned)extra_focus,uid,
	   ready.bus))goto fail_child;
	kill(child,SIGUSR1);
	if(read_report(report_pipe[0],report)<0||report->stage!=2){
		printf("media session test: owner child %u final report failed\n",
			(unsigned)uid);
		goto fail_child;
	}
	close(report_pipe[0]);
	return child;
fail_child:
	close(report_pipe[0]);
	kill(child,SIGKILL);
	(void)waitpid(child,NULL,0);
	return -1;
fail:
	if(report_pipe[0]>=0)close(report_pipe[0]);
	if(report_pipe[1]>=0)close(report_pipe[1]);
	return -1;
}

static __attribute__((noinline)) pid_t start_single(uid_t uid,
	unsigned focus_index,bool expect_fail,
	child_report*report,test_focus*focus){
	int report_pipe[2]={-1,-1};
	static child_report ready;
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){close(report_pipe[0]);close(report_pipe[1]);return -1;}
	if(!child){
		close(report_pipe[0]);
		single_child(uid,focus_index,expect_fail,report_pipe[1],focus);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],&ready)<0||ready.stage!=1||!ready.bus)
		goto fail_child;
	if(focus_set_owner(focus,focus_index,uid,ready.bus))goto fail_child;
	kill(child,SIGUSR1);
	if(read_report(report_pipe[0],report)<0||report->stage!=2)
		goto fail_child;
	close(report_pipe[0]);
	return child;
fail_child:
	close(report_pipe[0]);
	kill(child,SIGKILL);
	(void)waitpid(child,NULL,0);
	return -1;
}

static __attribute__((noinline)) pid_t start_stream_attacker(uid_t uid,
	const char*audio,
	child_report*report){
	int report_pipe[2]={-1,-1};
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){close(report_pipe[0]);close(report_pipe[1]);return -1;}
	if(!child){
		close(report_pipe[0]);
		stream_attacker_child(uid,audio,report_pipe[1]);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],report)<0){close(report_pipe[0]);return -1;}
	close(report_pipe[0]);
	return child;
}

static __attribute__((noinline)) pid_t start_victim(uid_t uid,
	unsigned active_index,
	unsigned inactive_index,test_focus*focus,int*report_fd){
	static child_report ready;
	int report_pipe[2]={-1,-1};
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){close(report_pipe[0]);close(report_pipe[1]);return -1;}
	if(!child){
		close(report_pipe[0]);
		victim_child(uid,active_index,report_pipe[1],focus);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],&ready)<0||ready.stage!=1||!ready.bus)
		goto fail;
	if(focus_set_owner(focus,active_index,uid,ready.bus)||
	   focus_set_owner(focus,inactive_index,uid,ready.bus))goto fail;
	*report_fd=report_pipe[0];
	return child;
fail:
	close(report_pipe[0]);
	kill(child,SIGKILL);
	(void)waitpid(child,NULL,0);
	return -1;
}

static __attribute__((noinline)) pid_t start_attacker(uid_t uid,
	const char*path,uint32_t action,
	child_report*report){
	int report_pipe[2]={-1,-1};
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){close(report_pipe[0]);close(report_pipe[1]);return -1;}
	if(!child){
		close(report_pipe[0]);
		attacker_child(uid,path,action,report_pipe[1]);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],report)<0){close(report_pipe[0]);return -1;}
	close(report_pipe[0]);
	return child;
}

static int lease_writer_child(uid_t uid,unsigned focus_index,int report_fd,
	test_focus*focus){
	aux_mediasession_info info;
	aux_mediasession session;
	child_report report={0};
	struct sigaction proceed={.sa_handler=proceed_signal};
	struct sigaction release={.sa_handler=release_signal};
	int bus=-1;
	memset(&session,0,sizeof(session));
	session.lease=-1;
	sigemptyset(&proceed.sa_mask);
	sigemptyset(&release.sa_mask);
	sigaction(SIGUSR1,&proceed,NULL);
	sigaction(SIGUSR2,&release,NULL);
	if(drop_to(uid)){
		report.stage=-1;
		goto out;
	}
	aux_mediasession_info_init(&info,"Lease stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if((bus=ipcbus_create())<0){
		report.stage=-1;
		goto out;
	}
	report.stage=1;
	report.bus=ipcbus_bus_id(bus);
	(void)write(report_fd,&report,sizeof(report));
	while(!proceed_child)usleep(10000);
	if(aux_mediasession_open(bus,focus->paths[focus_index],&info,&session)){
		report.stage=-1;
		report.extra_error=errno;
		goto out;
	}
	if(write(session.lease,"x",1)!=1){
		report.stage=-1;
		report.extra_error=errno;
		goto out;
	}
	report.stage=2;
	report.opened=1;
	report.id=(int64_t)session.id;
out:
	(void)write(report_fd,&report,sizeof(report));
	if(session.lease>=0){
		while(!release_child)usleep(10000);
		aux_mediasession_disconnect(&session);
	}
	if(bus>=0)ipcbus_destroy(bus);
	_exit(0);
}

static __attribute__((noinline)) pid_t start_lease_writer(uid_t uid,
	unsigned focus_index,test_focus*focus,child_report*report){
	int report_pipe[2]={-1,-1};
	static child_report ready;
	pid_t child;
	if(pipe2(report_pipe,O_CLOEXEC)<0)return -1;
	child=fork();
	if(child<0){
		close(report_pipe[0]);
		close(report_pipe[1]);
		return -1;
	}
	if(!child){
		close(report_pipe[0]);
		lease_writer_child(uid,focus_index,report_pipe[1],focus);
	}
	close(report_pipe[1]);
	if(read_report(report_pipe[0],&ready)<0||ready.stage!=1||!ready.bus)
		goto fail_child;
	if(focus_set_owner(focus,focus_index,uid,ready.bus))goto fail_child;
	kill(child,SIGUSR1);
	if(read_report(report_pipe[0],report)<0||report->stage!=2)
		goto fail_child;
	close(report_pipe[0]);
	return child;
fail_child:
	close(report_pipe[0]);
	kill(child,SIGKILL);
	(void)waitpid(child,NULL,0);
	return -1;
}

static __attribute__((noinline)) int service_cpu_ticks(pid_t pid,
	unsigned long long*out){
	char path[32],buffer[512],*end,*p;
	unsigned long long utime=0,stime=0,value;
	ssize_t length;
	int fd;
	if(!out)return -1;
	*out=0;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY))<0)return -1;
	length=read(fd,buffer,sizeof(buffer)-1);
	close(fd);
	if(length<=0)return -1;
	buffer[length]=0;
	if(!(end=strrchr(buffer,')')))return -1;
	p=end+1;
	while(*p==' ')p++;
	if(!*p)return -1;
	p++;
	for(int field=0;field<12;field++){
		while(*p==' ')p++;
		if(!*p)return -1;
		value=strtoull(p,&p,10);
		if(field==10)utime=value;
		else if(field==11)stime=value;
	}
	*out=utime+stime;
	return 0;
}

static int wait_child(pid_t child){
	int status;
	if(child<=0)return -1;
	for(unsigned i=0;i<1000;i++){
		pid_t got=waitpid(child,&status,WNOHANG);
		if(got==child)return WIFEXITED(status)&&WEXITSTATUS(status)==0?0:-1;
		if(got<0&&errno!=EINTR)return -1;
		usleep(10000);
	}
	printf("media session test: child %d did not exit\n",(int)child);
	kill(child,SIGKILL);
	(void)waitpid(child,&status,0);
	return -1;
}

static int run_test(void){
	static test_focus focus;
	static aux_mediasession_info info,paused;
	static aux_mediasession_current current;
	static aux_mediasession a,b,root[TEST_ROOT_SESSIONS];
	static test_events a_events,b_events;
	static child_report fill1,fill2,fill3,global,reuse,attack,victim_report;
	static char conflict_path[AUX_MEDIASESSION_PATH_MAX];
	static char probe_path[AUX_MEDIASESSION_PATH_MAX];
	int control=-1,owner=-1,other=-1,input=-1;
	int subscription_a=-1,subscription_b=-1;
	int lease=-1,status=errno,result=1;
	gid_t input_group=AUX_INPUT_GID;
	int first_conflict,second_conflict;
	static char object[MEDIA_SESSION_INPUT_OBJECT_MAX];
	static char input_path[MEDIA_SESSION_INPUT_PATH_MAX];
	int victim_fd=-1;
	static bool before_present;
	static uint64_t before_id;
	pid_t service=-1,child1=-1,child2=-1,child3=-1,child4=-1,attacker=-1;
	pid_t victim=-1;
	memset(focus.paths,0,sizeof(focus.paths));
	focus.bus=-1;
	for(unsigned i=0;i<TEST_FOCUS_COUNT;i++)focus.props[i]=-1;
	memset(&a,0,sizeof(a));memset(&b,0,sizeof(b));
	memset(root,0,sizeof(root));
	a.lease=b.lease=-1;
	for(unsigned i=0;i<TEST_ROOT_SESSIONS;i++)root[i].lease=-1;
	/* Before any bus is opened: one opened with other groups may not use the new one. */
	if(setgroups(1,&input_group)||setgid(input_group)){
		check(false,"the test obtains input-control authority");
		goto out;
	}
	if(focus_init(&focus)){
		check(false,"the test publishes audio focus streams");
		goto out;
	}
	if((control=ipcbus_create())<0||(owner=ipcbus_create())<0||
	   (other=ipcbus_create())<0||(input=ipcbus_create())<0)goto out;
	check(!focus_set_owner(&focus,1,0,ipcbus_bus_id(other)),
		"the test publishes a second stream owner");
	for(unsigned i=0;i<12;i++)
		if(i!=1&&focus_set_owner(&focus,i,0,ipcbus_bus_id(owner))){
			check(false,"the test publishes stream owner identities");
			goto out;
		}
	test_input_retry();
	if((service=fork())<0)goto out;
	if(!service)_exit(service_loop());
	if(wait_service(control)){
		check(false,"the media session service starts");
		goto out;
	}
	usleep(300000);
	if(media_session_input_object_find(control,object,sizeof(object))){
		check(false,"a media-key input device is available through /kernel/input");
		goto out;
	}
	if(input_open(input,object,input_path,sizeof(input_path))){
		check(false,"the test opens an authorized input session");
		goto out;
	}
	check(!unauthorized_open(object),
		"opening an input session without input authority is denied");
	check(!focus_set(&focus,0,true),"audio focus can be assigned to a stream");
	aux_mediasession_info_init(&info,"First stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if(aux_mediasession_open(owner,focus.paths[0],&info,&a)){
		check(false,"the owner registers a focused media session");
		goto out;
	}
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==a.id,"the audio-focused session becomes current");
	if((subscription_a=aux_mediasession_watch_events(owner,a.path,
	   session_event,&a_events))<0){
		check(false,"the owner subscribes to session events");
		goto out;
	}
	check(!input_inject(input,input_path,KEY_PLAYPAUSE),
		"inject KEY_PLAYPAUSE through an input session");
	check(wait_count(owner,&a_events,1,1500)&&!a_events.malformed&&
		!strcmp(a_events.action,"pause")&&a_events.id==(int64_t)a.id,
		"KEY_PLAYPAUSE reaches the audio-focused session");
	check(!input_inject(input,input_path,KEY_A),"inject a filtered key");
	wait_quiet(owner,200);
	check(a_events.count==1,"the input event mask drops non-media keys");
	check(!input_grab(input,input_path,true),"an input session grabs the device");
	check(!input_inject(input,input_path,KEY_PLAYPAUSE),
		"the grabbing session injects a media key");
	wait_quiet(owner,200);
	check(a_events.count==1,"an exclusive grab keeps media keys from other sessions");
	check(!input_grab(input,input_path,false),"the input grab is released");
	check(!input_inject(input,input_path,KEY_PLAYPAUSE),
		"media keys flow again after the grab is released");
	check(wait_count(owner,&a_events,2,1500)&&
		!strcmp(a_events.action,"pause"),"grab release restores media-key delivery");
	aux_mediasession_info_init(&paused,"First stream",
		AUX_MEDIASESSION_STATE_PAUSED,AUX_MEDIASESSION_ACTION_ALL);
	check(!aux_mediasession_update(owner,&a,&paused),
		"the owner updates its session state");
	aux_mediasession_info_init(&info,"Second stream",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	if(aux_mediasession_open(other,focus.paths[1],&info,&b)){
		check(false,"a playing session without audio focus registers");
		goto out;
	}
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==a.id,"a session without audio focus cannot steal media keys");
	check(aux_mediasession_set_focus(control,b.path)<0&&errno==EACCES,
		"SetFocus refuses a session without audio focus");
	if((subscription_b=aux_mediasession_watch_events(other,b.path,
	   session_event,&b_events))<0){
		check(false,"the second owner subscribes to session events");
		goto out;
	}
	check(!focus_set(&focus,1,true)&&!focus_set(&focus,0,false),
		"the test transfers audio focus");
	for(unsigned i=0;i<100;i++){
		if(!aux_mediasession_current_get(control,&current)&&current.present&&
		   current.id==b.id)break;
		usleep(10000);
	}
	check(current.present&&current.id==b.id,
		"audio-focus transfer moves the media-key target");
	check(!input_inject(input,input_path,KEY_STOPCD)&&
		wait_count(other,&b_events,1,1500)&&
		!strcmp(b_events.action,"stop"),"media keys follow transferred audio focus");
	wait_quiet(owner,150);
	check(a_events.count==2,"the previous audio-focus owner stops receiving keys");
	check(!focus_set(&focus,0,true)&&!focus_set(&focus,1,false),
		"the test transfers audio focus back");
	for(unsigned i=0;i<100;i++){
		if(!aux_mediasession_current_get(control,&current)&&current.present&&
		   current.id==a.id)break;
		usleep(10000);
	}
	check(current.present&&current.id==a.id,"audio focus returns to the first stream");
	aux_mediasession_disconnect(&a);
	aux_mediasession_disconnect(&b);
	if(subscription_a>=0){ipcbus_close(subscription_a);subscription_a=-1;}
	if(subscription_b>=0){ipcbus_close(subscription_b);subscription_b=-1;}
	for(unsigned i=0;i<100;i++){
		if(!aux_mediasession_current_get(control,&current)&&
		   !current.present)break;
		usleep(10000);
	}
	check(!current.present,"closed sessions release the current focus");
	check(!focus_set(&focus,38,false)&&!focus_set(&focus,39,true),
		"the victim stream pair has active and inactive focus");
	victim=start_victim(1001,39,38,&focus,&victim_fd);
	if(victim<0){
		check(false,"the victim stream owner starts");
		goto out;
	}
	if(!aux_mediasession_current_get(control,&current)){
		before_present=current.present;
		before_id=current.id;
	}else before_present=false;
	attacker=start_stream_attacker(1002,focus.paths[39],&attack);
	check(wait_child(attacker)==0&&attack.opened,
		"another uid cannot bind an active foreign stream");
	attacker=start_stream_attacker(1002,focus.paths[38],&attack);
	check(wait_child(attacker)==0&&attack.opened,
		"another uid cannot bind an inactive foreign stream");
	(void)aux_mediasession_current_get(control,&current);
	check(current.present==before_present&&
		(!current.present||current.id==before_id),
		"foreign stream binding attempts leave current focus unchanged");
	kill(victim,SIGUSR1);
	check(!read_report(victim_fd,&victim_report)&&victim_report.stage==2&&
		victim_report.opened,"the stream owner binds after failed attacks");
	check(!aux_mediasession_current_get(control,&current)&&current.present&&
		current.id==(uint64_t)victim_report.id,
		"the legitimate stream owner becomes current");
	kill(victim,SIGUSR2);
	check(wait_child(victim)==0,"the victim owner disconnects");
	victim=-1;
	close(victim_fd);victim_fd=-1;
	for(unsigned i=0;i<100;i++){
		if(!aux_mediasession_current_get(control,&current)&&
		   !current.present)break;
		usleep(10000);
	}
	check(!current.present,"the victim disconnect clears current focus");
	aux_mediasession_info_init(&info,"Conflict",
		AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
	first_conflict=a.id>b.id?(int)a.id+1:(int)b.id+1;
	snprintf(probe_path,sizeof(probe_path),AUX_MEDIASESSION_PATH "/%d",
		first_conflict);
	check(!test_fail(control,1),"the test arms a state-property failure");
	int failed_open=raw_open(owner,focus.paths[2],&info,&lease,&current.id,
		conflict_path,sizeof(conflict_path));
	int failed_errno=errno;
	check(failed_open<0&&failed_errno==EIO&&
		lease_closed(lease),"a state-property failure closes the lease");
	if(lease>=0){close(lease);lease=-1;}
	ipcbus_result probe={0};
	int probe_result=ipcbus_read_property(control,probe_path,"State",&probe);
	check(probe_result<0&&errno==ENOENT,"the failed state property is gone");
	if(probe_result>=0)ipcbus_result_release(control,&probe);
	second_conflict=first_conflict+1;
	snprintf(probe_path,sizeof(probe_path),AUX_MEDIASESSION_PATH "/%d",
		second_conflict);
	check(!test_fail(control,2),"the test arms an events-channel failure");
	failed_open=raw_open(owner,focus.paths[2],&info,&lease,&current.id,
		conflict_path,sizeof(conflict_path));
	failed_errno=errno;
	check(failed_open<0&&failed_errno==EIO&&
		lease_closed(lease),"a later channel failure cleans up earlier objects");
	if(lease>=0){close(lease);lease=-1;}
	memset(&probe,0,sizeof(probe));
	probe_result=ipcbus_read_property(control,probe_path,"State",&probe);
	check(probe_result<0&&errno==ENOENT,"a partial session leaves no state property");
	if(probe_result>=0)ipcbus_result_release(control,&probe);
	check(!test_fail(control,0),"the test disarms failure injection");
	failed_open=raw_open(owner,focus.paths[2],&info,&lease,&current.id,
		conflict_path,sizeof(conflict_path));
	failed_errno=errno;
	check(!failed_open&&lease>=0,
		"session capacity is reusable after failed construction");
	if(lease>=0){close(lease);lease=-1;}
	usleep(200000);
	for(unsigned i=0;i<39;i++)
		if(focus_set(&focus,i,true))break;
	for(unsigned i=0;i<TEST_ROOT_SESSIONS;i++){
		aux_mediasession_info_init(&info,"Quota root",
			AUX_MEDIASESSION_STATE_PLAYING,AUX_MEDIASESSION_ACTION_ALL);
		if(aux_mediasession_open(owner,focus.paths[3+i],&info,&root[i])){
			check(false,"root fills its session quota");
			goto out;
		}
	}
	check(raw_open(owner,focus.paths[11],&info,&lease,&current.id,
		conflict_path,sizeof(conflict_path))<0&&errno==ENOSPC&&
		lease_closed(lease),"the ninth session of one uid is refused and closed");
	if(lease>=0){close(lease);lease=-1;}
	if((child1=start_owner(1001,12,TEST_OWNER_SESSIONS,36,&focus,
	   &fill1))<0)goto out;
	check(fill1.opened==8&&fill1.extra_error==ENOSPC&&fill1.lease_closed&&
		fill1.state_denied&&fill1.close_denied&&fill1.action_denied&&
		fill1.focus_denied,"another uid meets quota and cross-bus authority");
	if((child2=start_owner(1002,20,TEST_OWNER_SESSIONS,-1,&focus,
	   &fill2))<0)goto out;
	if((child3=start_owner(1003,28,TEST_OWNER_SESSIONS,-1,&focus,
	   &fill3))<0)goto out;
	check(fill2.opened==8&&fill3.opened==8,"the global session table is filled");
	child4=start_single(1004,36,true,&global,&focus);
	check(wait_child(child4)==0&&global.opened,
		"the thirty-third session is refused globally and its lease closes");
	kill(child1,SIGUSR2);
	check(wait_child(child1)==0,"the first owner releases its sessions");
	child1=-1;
	usleep(300000);
	child4=start_single(1004,36,false,&reuse,&focus);
	check(wait_child(child4)==0&&reuse.opened,
		"released sessions make room for a new owner");
	attacker=start_attacker(1002,fill3.path,AUX_MEDIASESSION_ACTION_PAUSE,
		&attack);
	check(wait_child(attacker)==0&&attack.opened,
		"another uid cannot update, close, control or focus a session");
	if(child2>0){kill(child2,SIGUSR2);(void)wait_child(child2);child2=-1;}
	if(child3>0){kill(child3,SIGUSR2);(void)wait_child(child3);child3=-1;}
	for(unsigned i=0;i<TEST_ROOT_SESSIONS;i++){
		aux_mediasession_disconnect(&root[i]);
		root[i].lease=-1;
	}
	usleep(300000);
	(void)test_lost(control,owner,input,input_path,&focus,service);
	(void)test_real_audio(control,owner,input,input_path,&focus);
	{
		static child_report lease_report;
		unsigned long long before_cpu,after_cpu;
		pid_t lease_child;
		lease_child=start_lease_writer(1001,37,&focus,&lease_report);
		if(lease_child<0){
			check(false,"a non-root owner starts with a readable lease");
			goto out;
		}
		check(lease_report.opened,
			"a non-root owner opens a session with a readable lease");
		usleep(200000);
		if(service_cpu_ticks(service,&before_cpu)){
			check(false,"the lease test reads media-sessiond CPU time");
			goto out;
		}
		usleep(1000000);
		if(service_cpu_ticks(service,&after_cpu)){
			check(false,"the lease test reads media-sessiond CPU time");
			goto out;
		}
		check(after_cpu>=before_cpu&&after_cpu-before_cpu<50,
			"a readable lease does not make media-sessiond spin");
		kill(lease_child,SIGUSR2);
		check(wait_child(lease_child)==0,
			"the readable lease owner disconnects");
		usleep(200000);
	}
	result=0;
out:
	if(lease>=0)close(lease);
	if(victim_fd>=0)close(victim_fd);
	if(subscription_a>=0)ipcbus_close(subscription_a);
	if(subscription_b>=0)ipcbus_close(subscription_b);
	aux_mediasession_disconnect(&a);
	aux_mediasession_disconnect(&b);
	for(unsigned i=0;i<TEST_ROOT_SESSIONS;i++)
		aux_mediasession_disconnect(&root[i]);
	if(child1>0){kill(child1,SIGUSR2);wait_child(child1);}
	if(child2>0){kill(child2,SIGUSR2);wait_child(child2);}
	if(child3>0){kill(child3,SIGUSR2);wait_child(child3);}
	if(child4>0)wait_child(child4);
	if(attacker>0)wait_child(attacker);
	if(victim>0){kill(victim,SIGKILL);wait_child(victim);}
	if(service>0){kill(service,SIGTERM);wait_child(service);}
	focus_fini(&focus);
	if(input>=0)ipcbus_destroy(input);
	if(other>=0)ipcbus_destroy(other);
	if(owner>=0)ipcbus_destroy(owner);
	if(control>=0)ipcbus_destroy(control);
	errno=status;
	return result;
}

int main(void){
	struct sigaction ignore={.sa_handler=SIG_IGN};
	setvbuf(stdout,NULL,_IONBF,0);
	sigaction(SIGPIPE,&ignore,NULL);
	if(run_test()&&!failed)check(false,"the media session test completes");
	printf("media session self test: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
