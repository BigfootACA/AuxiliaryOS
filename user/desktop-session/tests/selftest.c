/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../session.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>

#define SESSION_MOCK_CHILDREN DESKTOP_SESSION_MAX_SERVICES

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

static int start_session(bool once,bool no_notifications,bool no_assistive){
	desktop_session_options_init(&options);
	options.once=once;
	options.no_notifications=no_notifications;
	options.no_assistive=no_assistive;
	strcpy(options.displays[0],"02"),options.display_count=1;
	options.display_ids[0]=2;
	strcpy(options.displays[1],"7"),options.display_count=2;
	options.display_ids[1]=7;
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
		(char*)"--input-display","2:/dev/input/event1",
		(char*)"--display","03",
		(char*)"--mode","desktop",
		(char*)"--theme=high-contrast",
		(char*)"--no-notifications",
		(char*)"--no-assistive",
		(char*)"--once",
		(char*)"--",
	};
	check(desktop_session_options_parse(
		(int)(sizeof(argv)/sizeof(argv[0])),argv,&options
	)==0&&options.display_count==1&&!strcmp(options.displays[0],"03")&&
		options.input_count==2&&!strcmp(options.inputs[0],"/dev/input/event0")&&
		!options.input_display_bound[0]&&
		!strcmp(options.inputs[1],"2:/dev/input/event1")&&
		options.input_display_bound[1]&&options.input_display_ids[1]==2&&
		!strcmp(options.mode,"desktop")&&!strcmp(options.theme,"high-contrast")&&
		options.no_notifications&&options.no_assistive&&options.once,
		"session parser accepts interspersed long options and --");
	{
		char*invalid[]={(char*)"desktop-session",(char*)"--display","99",NULL};
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects an out-of-range display");
	}
	{
		char*duplicate[]={
			(char*)"desktop-session",(char*)"--display",(char*)"2",
			(char*)"--display",(char*)"02",NULL,
		};
		errno=0;
		check(desktop_session_options_parse(5,duplicate,&options)<0&&errno==EEXIST,
			"session parser rejects duplicate display devices");
	}
	{
		char*unmatched[]={
			(char*)"desktop-session",(char*)"--display",(char*)"1",
			(char*)"--input-display",(char*)"2:/dev/input/event1",NULL,
		};
		errno=0;
		check(desktop_session_options_parse(5,unmatched,&options)<0&&errno==EINVAL,
			"session parser rejects input bound to a disabled display");
	}
}

static void test_argv_and_optional_service(void){
	check(start_session(false,false,false)==0&&mock.spawn_count==7,
		"session starts per-display services and one notification daemon");
	check(!strcmp(mock.paths[0],"/bin/window-manager")&&
		mock.argument_counts[0]==11&&!strcmp(mock.arguments[0][0],"/bin/window-manager")&&
		!strcmp(mock.arguments[0][1],"--display")&&!strcmp(mock.arguments[0][2],"02")&&
		!strcmp(mock.arguments[0][3],"--socket")&&
		!strcmp(mock.arguments[0][4],"/tmp/wm.sock"),
		"primary window manager receives the default socket");
	check(!strcmp(mock.paths[1],"/bin/notificationd")&&
		mock.argument_counts[1]==3&&!strcmp(mock.arguments[1][0],"/bin/notificationd")&&
		!strcmp(mock.arguments[1][1],"--display")&&!strcmp(mock.arguments[1][2],"02"),
		"primary notification service receives its display");
	check(!strcmp(mock.paths[2],"/bin/assistive")&&
		mock.argument_counts[2]==3&&!strcmp(mock.arguments[2][0],"/bin/assistive")&&
		!strcmp(mock.arguments[2][1],"--display")&&!strcmp(mock.arguments[2][2],"02"),
		"primary assistive service claims its display accessibility owner");
	check(!strcmp(mock.paths[3],"/bin/desktop-shell")&&
		mock.argument_counts[3]==15&&!strcmp(mock.arguments[3][0],"/bin/desktop-shell")&&
		!strcmp(mock.arguments[3][1],"--display")&&!strcmp(mock.arguments[3][2],"02")&&
		!strcmp(mock.arguments[3][3],"--socket")&&
		!strcmp(mock.arguments[3][4],"/tmp/wm.sock")&&
		!strcmp(mock.arguments[3][5],"--input")&&
		!strcmp(mock.arguments[3][6],"/dev/input/event3")&&
		!strcmp(mock.arguments[3][7],"--mode")&&!strcmp(mock.arguments[3][8],"mobile"),
		"primary desktop shell receives its display, socket, and input");
	check(!strcmp(mock.paths[4],"/bin/window-manager")&&
		!strcmp(mock.arguments[4][2],"7")&&
		!strcmp(mock.arguments[4][4],"/tmp/wm.sock.7")&&
		!strcmp(mock.paths[5],"/bin/assistive")&&
		!strcmp(mock.arguments[5][2],"7")&&
		!strcmp(mock.paths[6],"/bin/desktop-shell")&&
		!strcmp(mock.arguments[6][2],"7")&&
		!strcmp(mock.arguments[6][4],"/tmp/wm.sock.7"),
		"secondary display services use an isolated window-manager socket");
	desktop_session_shutdown(&session);
	{
		static desktop_session_options bound;
		desktop_session_options_init(&bound);
		strcpy(bound.displays[0],"1"),bound.display_count=1;
		bound.display_ids[0]=1;
		strcpy(bound.displays[1],"2"),bound.display_count=2;
		bound.display_ids[1]=2;
		strcpy(bound.inputs[0],"2:/dev/input/event2"),bound.input_count=1;
		bound.input_display_bound[0]=true;
		bound.input_display_ids[0]=2;
		strcpy(bound.mode,"desktop"),strcpy(bound.theme,"dark");
		bound.no_notifications=true;
		bound.no_assistive=true;
		mock_reset();
		check(desktop_session_init(&session,&bound,&mock_process,&mock_clock,&mock)==0&&
			desktop_session_start(&session)==0&&mock.spawn_count==4&&
			!strcmp(mock.paths[0],"/bin/window-manager")&&
			mock.argument_counts[1]==13&&mock.argument_counts[3]==15&&
			!strcmp(mock.arguments[3][5],"--input-display")&&
			!strcmp(mock.arguments[3][6],"2:/dev/input/event2"),
			"session forwards display-bound input only to the matching shell");
		desktop_session_shutdown(&session);
	}
	check(start_session(false,true,false)==0&&mock.spawn_count==6&&
		!strcmp(mock.paths[0],"/bin/window-manager")&&
		!strcmp(mock.paths[1],"/bin/assistive")&&
		!strcmp(mock.paths[2],"/bin/desktop-shell")&&
		!strcmp(mock.paths[3],"/bin/window-manager")&&
		!strcmp(mock.paths[4],"/bin/assistive")&&
		!strcmp(mock.paths[5],"/bin/desktop-shell"),
		"no-notifications disables the shared notification daemon");
	desktop_session_shutdown(&session);
	check(start_session(false,true,true)==0&&mock.spawn_count==4&&
		!strcmp(mock.paths[0],"/bin/window-manager")&&
		!strcmp(mock.paths[1],"/bin/desktop-shell")&&
		!strcmp(mock.paths[2],"/bin/window-manager")&&
		!strcmp(mock.paths[3],"/bin/desktop-shell"),
		"disabled optional services leave one manager and shell per display");
	desktop_session_shutdown(&session);
	desktop_session_options_init(&options);
	options.no_notifications=true,options.no_assistive=true;
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==2&&
		!strcmp(mock.arguments[0][2],"0")&&!strcmp(mock.arguments[1][2],"0")&&
		!strcmp(mock.arguments[0][4],"/tmp/wm.sock")&&
		!strcmp(mock.arguments[1][4],"/tmp/wm.sock"),
		"omitting display creates one default output zero service pair");
	desktop_session_shutdown(&session);
	desktop_session_options_init(&options);
	options.once=true,options.no_notifications=true,options.no_assistive=true;
	for(size_t index=0;index<DESKTOP_SESSION_MAX_DISPLAYS;index++){
		(void)snprintf(options.displays[index],sizeof(options.displays[index]),"%zu",index);
		options.display_ids[index]=(unsigned)index;
	}
	options.display_count=DESKTOP_SESSION_MAX_DISPLAYS;
	for(size_t index=0;index<DESKTOP_SESSION_MAX_INPUTS;index++)
		(void)snprintf(options.inputs[index],sizeof(options.inputs[index]),"/dev/input/event%zu",index);
	options.input_count=DESKTOP_SESSION_MAX_INPUTS;
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&
		mock.spawn_count==DESKTOP_SESSION_MAX_DISPLAYS*2U&&
		mock.argument_counts[1]==78&&
		!strcmp(mock.arguments[DESKTOP_SESSION_MAX_DISPLAYS*2U-1U][4],"/tmp/wm.sock.15"),
		"maximum displays and inputs fit per-output child argument vectors");
	desktop_session_shutdown(&session);
}

static void test_restart_limit(void){
	desktop_session_service*shell;
	pid_t shell_pid;
	check(start_session(false,true,true)==0&&mock.spawn_count==4,"restart fixture starts shells");
	shell=&session.services[1];
	shell_pid=mock.children[1].pid;
	for(unsigned restart=0;restart<DESKTOP_SESSION_RESTART_LIMIT;restart++){
		mark_exit(shell_pid,1);
		check(desktop_session_step(&session)==0&&!session.stopping,
			"unexpected service exit schedules a delayed restart");
		mock.now=shell->next_restart;
		check(desktop_session_step(&session)==0&&!session.stopping,
			"restart waits for the bounded backoff deadline");
		shell_pid=mock.children[mock.child_count-1].pid;
	}
	mark_exit(shell_pid,1);
	check(desktop_session_step(&session)==0&&session.stopping&&shell->failed&&
		mock.spawn_count==DESKTOP_SESSION_RESTART_LIMIT+4,
		"restart budget stops a repeated crash loop");
	desktop_session_shutdown(&session);
}

static void test_signals_and_once(void){
	check(start_session(false,false,false)==0,"signal fixture starts services");
	desktop_session_request_stop(&session,SIGHUP);
	check(session.stopping&&mock.signal_count==7&&mock.signals[0]==SIGHUP&&
		mock.signals[6]==SIGHUP,
		"shutdown signals are forwarded to every child");
	check(desktop_session_shutdown(&session)==0&&mock.signal_count==14&&
		mock.signals[7]==SIGKILL&&mock.signals[13]==SIGKILL,
		"shutdown kills and reaps every remaining child deterministically");
	check(mock.now==DESKTOP_SESSION_STOP_GRACE_MS,
		"shutdown allows a bounded grace period before SIGKILL");
	check(start_session(false,false,false)==0,"graceful shutdown fixture starts services");
	mock.terminate_on_term=true;
	desktop_session_request_stop(&session,SIGTERM);
	check(desktop_session_shutdown(&session)==0&&mock.signal_count==7,
		"children exiting on SIGTERM are reaped without SIGKILL");
	check(start_session(true,true,true)==0,"once fixture starts shell");
	session.services[3].running=false;
	mark_exit(mock.children[1].pid,7);
	check(desktop_session_step(&session)==0&&!session.stopping&&session.result==7&&
		mock.spawn_count==4,"once mode waits for a pending output shell");
	session.services[3].running=true;
	mark_exit(mock.children[3].pid,0);
	check(desktop_session_step(&session)==0&&session.stopping&&session.result==7&&
		mock.spawn_count==4,"once mode stops after the final display shell exits");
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
