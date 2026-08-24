/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../session.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>

#define SESSION_MOCK_CHILDREN 16U

typedef struct session_mock_child session_mock_child;
typedef struct session_mock session_mock;

struct session_mock_child{
	pid_t pid;
	int status;
	bool exited;
	bool reaped;
};

struct session_mock{
	uint64_t now;
	pid_t next_pid;
	session_mock_child children[SESSION_MOCK_CHILDREN];
	char paths[SESSION_MOCK_CHILDREN][DESKTOP_SESSION_INPUT_MAX];
	char arguments[SESSION_MOCK_CHILDREN][DESKTOP_SESSION_MAX_CHILD_ARGS][
		DESKTOP_SESSION_INPUT_MAX
	];
	size_t argument_counts[SESSION_MOCK_CHILDREN];
	size_t child_count;
	unsigned spawn_count;
	unsigned fail_spawns;
	unsigned signal_count;
	int signals[SESSION_MOCK_CHILDREN*4];
	pid_t signal_pids[SESSION_MOCK_CHILDREN*4];
	bool terminate_on_term;
};

static session_mock mock;
static desktop_session_options options;
static desktop_session session;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void mock_reset(void){
	memset(&mock,0,sizeof(mock));
	mock.next_pid=100;
}

static pid_t mock_spawn(void*opaque,const char*path,char*const argv[]){
	session_mock*state=opaque;
	size_t index=state->child_count;
	if(state->fail_spawns){state->fail_spawns--;errno=EAGAIN;return -1;}
	if(index>=SESSION_MOCK_CHILDREN){errno=E2BIG;return -1;}
	state->children[index]=(session_mock_child){.pid=state->next_pid++};
	if(strlen(path)>=sizeof(state->paths[index])){errno=ENAMETOOLONG;return -1;}
	strcpy(state->paths[index],path);
	while(argv[state->argument_counts[index]]){
		size_t argument=state->argument_counts[index];
		if(argument>=DESKTOP_SESSION_MAX_CHILD_ARGS||
			strlen(argv[argument])>=sizeof(state->arguments[index][argument])){
			errno=E2BIG;
			return -1;
		}
		strcpy(state->arguments[index][argument],argv[argument]);
		state->argument_counts[index]++;
	}
	state->child_count++,state->spawn_count++;
	return state->children[index].pid;
}

static pid_t mock_wait(void*opaque,pid_t requested,int*status,int options_value){
	session_mock*state=opaque;
	(void)requested;
	for(size_t index=0;index<state->child_count;index++)
		if(state->children[index].exited&&!state->children[index].reaped){
			state->children[index].reaped=true;
			if(status)*status=state->children[index].status;
			return state->children[index].pid;
		}
	for(size_t index=0;index<state->child_count;index++)
		if(!state->children[index].reaped){
			if(options_value&WNOHANG)return 0;
			if(status)*status=state->children[index].status;
			state->children[index].reaped=true;
			return state->children[index].pid;
		}
	errno=ECHILD;
	return -1;
}

static int mock_signal(void*opaque,pid_t pid,int signal_number){
	session_mock*state=opaque;
	if(state->signal_count<sizeof(state->signals)/sizeof(state->signals[0])){
		state->signal_pids[state->signal_count]=pid;
		state->signals[state->signal_count++]=signal_number;
	}
	for(size_t index=0;index<state->child_count;index++)if(
		state->children[index].pid==pid&&!state->children[index].reaped
	){
		if(signal_number==SIGKILL||(
			signal_number==SIGTERM&&state->terminate_on_term
		))state->children[index].exited=true,state->children[index].status=signal_number;
		return 0;
	}
	errno=ESRCH;
	return -1;
}

static int mock_now(void*opaque,uint64_t*value){
	session_mock*state=opaque;
	*value=state->now;
	return 0;
}

static int mock_sleep(void*opaque,unsigned milliseconds){
	session_mock*state=opaque;
	state->now+=milliseconds;
	return 0;
}

static const desktop_session_process_ops mock_process={
	.spawn=mock_spawn,
	.wait=mock_wait,
	.signal=mock_signal,
};

static const desktop_session_clock_ops mock_clock={
	.now_ms=mock_now,
	.sleep_ms=mock_sleep,
};

static void mark_exit(pid_t pid,int status){
	for(size_t index=0;index<mock.child_count;index++)if(mock.children[index].pid==pid){
		mock.children[index].exited=true,mock.children[index].status=status<<8;
		return;
	}
}

static int start_session(bool once,bool no_notifications){
	desktop_session_options_init(&options);
	options.once=once,options.no_notifications=no_notifications;
	strcpy(options.displays[0],"02"),options.display_count=1;
	strcpy(options.displays[1],"7"),options.display_count=2;
	strcpy(options.inputs[0],"/dev/input/event3"),options.input_count=1;
	strcpy(options.mode,"mobile"),strcpy(options.theme,"light");
	mock_reset();
	if(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)<0)return -1;
	return desktop_session_start(&session);
}

static void test_options(void){
	char*argv[]={
		(char*)"desktop-session",
		(char*)"--input=/dev/input/event0",
		(char*)"--display","03",
		(char*)"--mode","desktop",
		(char*)"--theme=high-contrast",
		(char*)"--no-notifications",
		(char*)"--once",
		(char*)"--",
	};
	check(desktop_session_options_parse(
		(int)(sizeof(argv)/sizeof(argv[0])),argv,&options
	)==0&&options.display_count==1&&!strcmp(options.displays[0],"03")&&
		options.input_count==1&&!strcmp(options.inputs[0],"/dev/input/event0")&&
		!strcmp(options.mode,"desktop")&&!strcmp(options.theme,"high-contrast")&&
		options.no_notifications&&options.once,
		"session parser accepts interspersed long options and --");
	{
		char*invalid[]={(char*)"desktop-session",(char*)"--display","99",NULL};
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects an out-of-range display");
	}
}

static void test_argv_and_optional_service(void){
	check(start_session(false,false)==0&&mock.spawn_count==2,
		"session starts both managed services");
	check(!strcmp(mock.paths[0],"/bin/notificationd")&&
		mock.argument_counts[0]==3&&!strcmp(mock.arguments[0][0],"/bin/notificationd")&&
		!strcmp(mock.arguments[0][1],"--display")&&!strcmp(mock.arguments[0][2],"02"),
		"notification service receives bounded display argv entries");
	check(!strcmp(mock.paths[1],"/bin/desktop-shell")&&
		mock.argument_counts[1]==11&&!strcmp(mock.arguments[1][0],"/bin/desktop-shell")&&
		!strcmp(mock.arguments[1][1],"--display")&&!strcmp(mock.arguments[1][2],"02")&&
		!strcmp(mock.arguments[1][3],"--display")&&!strcmp(mock.arguments[1][4],"7")&&
		!strcmp(mock.arguments[1][5],"--input")&&
		!strcmp(mock.arguments[1][6],"/dev/input/event3")&&
		!strcmp(mock.arguments[1][7],"--mode")&&!strcmp(mock.arguments[1][8],"mobile"),
		"desktop shell receives repeatable options without concatenating argv");
	check(start_session(false,true)==0&&mock.spawn_count==1&&
		!strcmp(mock.paths[0],"/bin/desktop-shell"),
		"no-notifications disables only notificationd");
	desktop_session_shutdown(&session);
	desktop_session_options_init(&options);
	options.once=true,options.no_notifications=true;
	for(size_t index=0;index<DESKTOP_SESSION_MAX_DISPLAYS;index++)
		(void)snprintf(options.displays[index],sizeof(options.displays[index]),"%zu",index);
	options.display_count=DESKTOP_SESSION_MAX_DISPLAYS;
	for(size_t index=0;index<DESKTOP_SESSION_MAX_INPUTS;index++)
		(void)snprintf(options.inputs[index],sizeof(options.inputs[index]),"/dev/input/event%zu",index);
	options.input_count=DESKTOP_SESSION_MAX_INPUTS;
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.argument_counts[0]==
		DESKTOP_SESSION_MAX_CHILD_ARGS-1,
		"the complete display and input option set fits in the child argv");
	desktop_session_shutdown(&session);
}

static void test_restart_limit(void){
	pid_t shell_pid;
	check(start_session(false,true)==0&&mock.spawn_count==1,"restart fixture starts shell");
	shell_pid=mock.children[0].pid;
	for(unsigned restart=0;restart<DESKTOP_SESSION_RESTART_LIMIT;restart++){
		mark_exit(shell_pid,1);
		check(desktop_session_step(&session)==0&&!session.stopping,
			"unexpected service exit schedules a delayed restart");
		mock.now=session.services[DESKTOP_SESSION_SERVICE_SHELL].next_restart;
		check(desktop_session_step(&session)==0&&!session.stopping,
			"restart waits for the bounded backoff deadline");
		shell_pid=mock.children[mock.child_count-1].pid;
	}
	mark_exit(shell_pid,1);
	check(desktop_session_step(&session)==0&&session.stopping&&session.services[
		DESKTOP_SESSION_SERVICE_SHELL
	].failed&&mock.spawn_count==DESKTOP_SESSION_RESTART_LIMIT+1,
		"restart budget stops a repeated crash loop");
	desktop_session_shutdown(&session);
}

static void test_signals_and_once(void){
	check(start_session(false,false)==0,"signal fixture starts services");
	desktop_session_request_stop(&session,SIGHUP);
	check(session.stopping&&mock.signal_count==2&&mock.signals[0]==SIGHUP&&
		mock.signals[1]==SIGHUP,"shutdown signals are forwarded to every child");
	check(desktop_session_shutdown(&session)==0&&mock.signal_count==4&&
		mock.signals[2]==SIGKILL&&mock.signals[3]==SIGKILL,
		"shutdown kills and reaps every remaining child deterministically");
	check(mock.now==DESKTOP_SESSION_STOP_GRACE_MS,
		"shutdown allows a bounded grace period before SIGKILL");
	check(start_session(false,false)==0,"graceful shutdown fixture starts services");
	mock.terminate_on_term=true;
	desktop_session_request_stop(&session,SIGTERM);
	check(desktop_session_shutdown(&session)==0&&mock.signal_count==2,
		"children exiting on SIGTERM are reaped without SIGKILL");
	check(start_session(true,true)==0,"once fixture starts shell");
	mark_exit(mock.children[0].pid,7);
	check(desktop_session_step(&session)==0&&session.stopping&&session.result==7&&
		mock.spawn_count==1,"once mode does not respawn the shell");
	check(desktop_session_shutdown(&session)==7,"once mode preserves shell exit status");
}

int main(void){
	test_options();
	test_argv_and_optional_service();
	test_restart_limit();
	test_signals_and_once();
	if(failures){
		printf("desktop-session selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-session selftest: all checks passed");
	return 0;
}
