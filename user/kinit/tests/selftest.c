/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../supervisor.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>

#define KINIT_MOCK_SPAWNS 16U
#define KINIT_MOCK_WAITS 16U

typedef struct kinit_mock_wait kinit_mock_wait;
typedef struct kinit_mock kinit_mock;

struct kinit_mock_wait{
	pid_t pid;
	int status;
};

struct kinit_mock{
	uint64_t now;
	pid_t next_pid;
	char paths[KINIT_MOCK_SPAWNS][32];
	kinit_mock_wait waits[KINIT_MOCK_WAITS];
	unsigned spawn_count;
	unsigned fail_spawns;
	unsigned zero_spawns;
	unsigned wait_count;
	unsigned wait_index;
	unsigned wait_interrupts;
	int wait_error;
	int clock_error;
};

static kinit_mock mock;
static kinit_supervisor supervisor;
static unsigned failures;
static char*const getty_argv[]={"/sbin/getty","115200","console","linux",NULL};
static char*const desktop_argv[]={"/bin/desktop-session",NULL};

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static pid_t mock_spawn(void*opaque,const char*path,char*const argv[]){
	kinit_mock*state=opaque;
	unsigned index=state->spawn_count;
	(void)argv;
	if(state->fail_spawns){
		state->fail_spawns--,state->spawn_count++;
		errno=EAGAIN;
		return -1;
	}
	if(state->zero_spawns){
		state->zero_spawns--,state->spawn_count++;
		return 0;
	}
	if(index>=KINIT_MOCK_SPAWNS||strlen(path)>=sizeof(state->paths[index])){
		errno=E2BIG;
		return -1;
	}
	strcpy(state->paths[index],path);
	state->spawn_count++;
	return state->next_pid++;
}

static pid_t mock_wait(void*opaque,pid_t pid,int*status,int options){
	kinit_mock*state=opaque;
	(void)pid;
	check((options&WNOHANG)!=0,"supervisor reaping is nonblocking");
	if(state->wait_interrupts){state->wait_interrupts--;errno=EINTR;return -1;}
	if(state->wait_index<state->wait_count){
		kinit_mock_wait*entry=&state->waits[state->wait_index++];
		*status=entry->status;
		return entry->pid;
	}
	if(state->wait_error){errno=state->wait_error;state->wait_error=0;return -1;}
	errno=ECHILD;
	return -1;
}

static int mock_now(void*opaque,uint64_t*value){
	kinit_mock*state=opaque;
	if(state->clock_error){errno=state->clock_error;return -1;}
	*value=state->now;
	return 0;
}

static const kinit_supervisor_ops mock_ops={
	.spawn=mock_spawn,
	.wait=mock_wait,
	.now_ms=mock_now,
};

static void reset_supervisor(void){
	memset(&mock,0,sizeof(mock));
	mock.next_pid=100;
	check(kinit_supervisor_init(
		&supervisor,&mock_ops,&mock,getty_argv,desktop_argv
	)==0,"supervisor accepts a complete backend");
}

static void queue_wait(pid_t pid,int status){
	if(mock.wait_count>=KINIT_MOCK_WAITS){
		check(false,"mock wait queue has capacity");
		return;
	}
	mock.waits[mock.wait_count++]=(kinit_mock_wait){.pid=pid,.status=status};
}

static void test_initial_startup(void){
	kinit_supervisor_event event;
	reset_supervisor();
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		mock.spawn_count==2&&supervisor.getty.pid==100&&supervisor.desktop.pid==101&&
		!strcmp(mock.paths[0],"/sbin/getty")&&
		!strcmp(mock.paths[1],"/bin/desktop-session")&&
		(event.flags&(KINIT_EVENT_GETTY_STARTED|KINIT_EVENT_DESKTOP_STARTED))==
		(KINIT_EVENT_GETTY_STARTED|KINIT_EVENT_DESKTOP_STARTED),
		"available window device starts getty and desktop session");
}

static void test_desktop_discovery(void){
	kinit_supervisor_event event;
	reset_supervisor();
	check(kinit_supervisor_step(&supervisor,false,&event)==0&&
		mock.spawn_count==1&&supervisor.desktop.pid==0,
		"missing window device starts only getty");
	mock.now=25;
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		mock.spawn_count==2&&supervisor.desktop.pid==101,
		"desktop starts when the window device appears");
}

static void test_restart_delays(void){
	kinit_supervisor_event event;
	pid_t getty,desktop;
	reset_supervisor();
	(void)kinit_supervisor_step(&supervisor,true,&event);
	getty=supervisor.getty.pid,desktop=supervisor.desktop.pid;
	mock.now=200;
	queue_wait(getty,3<<8);
	queue_wait(desktop,7<<8);
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		supervisor.getty.pid==0&&supervisor.desktop.pid==0&&
		event.getty_status==3&&event.desktop_status==7,
		"service exits are reaped and decoded");
	mock.now=1199;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==2,"getty waits for its one-second restart delay");
	mock.now=1200;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==3&&supervisor.getty.pid==102,
		"getty restarts after one second");
	mock.now=5199;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==3,"desktop waits for its five-second restart delay");
	mock.now=5200;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==4&&supervisor.desktop.pid==103,
		"desktop restarts after five seconds");
}

static void test_adopted_children(void){
	kinit_supervisor_event event;
	reset_supervisor();
	(void)kinit_supervisor_step(&supervisor,true,&event);
	mock.wait_interrupts=1;
	queue_wait(900,0);
	queue_wait(901,SIGTERM);
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		event.adopted_reaped==2&&supervisor.getty.pid==100&&
		supervisor.desktop.pid==101,
		"interrupted waits resume and adopted children are fully reaped");
}

static void test_backend_failures(void){
	kinit_supervisor_event event;
	reset_supervisor();
	mock.fail_spawns=2;
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		(event.flags&(KINIT_EVENT_GETTY_START_FAILED|
		KINIT_EVENT_DESKTOP_START_FAILED))==
		(KINIT_EVENT_GETTY_START_FAILED|KINIT_EVENT_DESKTOP_START_FAILED)&&
		event.getty_error==EAGAIN&&event.desktop_error==EAGAIN,
		"spawn failures are reported for both managed services");
	mock.now=999;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==2,"failed services observe their retry deadlines");
	mock.now=1000;
	(void)kinit_supervisor_step(&supervisor,true,&event);
	check(mock.spawn_count==3&&supervisor.getty.pid==100,
		"getty recovers from a spawn failure");
	mock.wait_error=EIO;
	check(kinit_supervisor_step(&supervisor,true,&event)==0&&
		(event.flags&KINIT_EVENT_WAIT_FAILED)&&event.wait_error==EIO,
		"wait failures are reported without discarding service state");
	mock.clock_error=EIO,errno=0;
	check(kinit_supervisor_step(&supervisor,true,&event)<0&&errno==EIO,
		"clock failures propagate to the supervision loop");
	reset_supervisor();
	mock.zero_spawns=1,errno=ECHILD;
	check(kinit_supervisor_step(&supervisor,false,&event)==0&&
		event.getty_error==EAGAIN,
		"an invalid zero PID receives a stable spawn error");
}

int main(void){
	test_initial_startup();
	test_desktop_discovery();
	test_restart_delays();
	test_adopted_children();
	test_backend_failures();
	if(failures){
		printf("kinit supervisor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("kinit supervisor selftest: all checks passed");
	return 0;
}
