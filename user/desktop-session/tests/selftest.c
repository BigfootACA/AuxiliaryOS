/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../session.h"
#include<errno.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/window.h>
#include<sys/wait.h>

#define SESSION_MANY_DISPLAYS 32U
#define SESSION_MOCK_CHILDREN \
	(SESSION_MANY_DISPLAYS*DESKTOP_SESSION_SERVICE_TYPE_COUNT+1U)
#define SESSION_MANY_INPUTS 64U
#define SESSION_MOCK_ARGUMENTS (32U+2U*SESSION_MANY_INPUTS)
#define SESSION_MOCK_TEXT_CAPACITY 128U
#define SESSION_LONG_INPUT_LENGTH 320U

typedef struct session_mock_child session_mock_child;
typedef struct session_mock session_mock;

extern unsigned desktop_session_output_selftest(void);
extern unsigned desktop_session_multimon_selftest(void);

struct session_mock_child{
	pid_t pid;
	int status;
	bool exited;
	bool reaped;
	bool descendants;
};

struct session_mock{
	uint64_t now;
	pid_t next_pid;
	session_mock_child children[SESSION_MOCK_CHILDREN];
	char paths[SESSION_MOCK_CHILDREN][SESSION_MOCK_TEXT_CAPACITY];
	enum desktop_session_service_id service_ids[SESSION_MOCK_CHILDREN];
	bool role_requests[SESSION_MOCK_CHILDREN];
	char arguments[SESSION_MOCK_CHILDREN][SESSION_MOCK_ARGUMENTS][
		SESSION_MOCK_TEXT_CAPACITY
	];
	size_t argument_counts[SESSION_MOCK_CHILDREN];
	size_t child_count;
	unsigned spawn_count;
	unsigned fail_spawns;
	unsigned signal_count;
	int signals[SESSION_MOCK_CHILDREN*4];
	pid_t signal_pids[SESSION_MOCK_CHILDREN*4];
	bool terminate_on_term;
	bool images_ready;
	unsigned ready_checks;
	/* The manager path that says it holds its output; empty for none. */
	char wm_ready_path[SESSION_MOCK_TEXT_CAPACITY];
	/* The process that made that object; 0 for whichever manager is asked. */
	pid_t wm_ready_maker;
	unsigned wm_ready_checks;
	unsigned touchpad_authorize_count;
	char touchpad_authorize_path[SESSION_MOCK_TEXT_CAPACITY];
	pid_t touchpad_authorize_pid;
	const char*touchpad_argv_pointer;
	unsigned shell_authorize_count;
	char shell_authorize_path[SESSION_MOCK_TEXT_CAPACITY];
	pid_t shell_authorize_pid;
	char first_shell_authorize_path[SESSION_MOCK_TEXT_CAPACITY];
	pid_t first_shell_authorize_pid;
	int shell_authorize_error;
	char delegated_roles[SESSION_MOCK_CHILDREN][SESSION_MOCK_TEXT_CAPACITY];
	char delegated_displays[SESSION_MOCK_CHILDREN][SESSION_MOCK_TEXT_CAPACITY];
	char delegated_args[SESSION_MOCK_CHILDREN][512];
	unsigned delegated_count;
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

static size_t mock_service_index(enum desktop_session_service_id service_id){
	for(size_t index=0;index<mock.child_count;index++)
		if(mock.service_ids[index]==service_id)return index;
	return SIZE_MAX;
}

static pid_t mock_spawn(
	void*opaque,const char*path,char*const argv[],
	enum desktop_session_service_id service_id
){
	session_mock*state=opaque;
	size_t index=state->child_count;
	if(state->fail_spawns){state->fail_spawns--;errno=EAGAIN;return -1;}
	if(index>=SESSION_MOCK_CHILDREN){errno=E2BIG;return -1;}
	state->children[index]=(session_mock_child){.pid=state->next_pid++};
	if(strlen(path)>=sizeof(state->paths[index])){errno=ENAMETOOLONG;return -1;}
	strcpy(state->paths[index],path);
	state->service_ids[index]=service_id;
	state->role_requests[index]=desktop_session_service_is_accessibility(service_id);
	while(argv[state->argument_counts[index]]){
		size_t argument=state->argument_counts[index];
		if(argument>=SESSION_MOCK_ARGUMENTS||
			strlen(argv[argument])>=sizeof(state->arguments[index][argument])){
			errno=E2BIG;
			return -1;
		}
		strcpy(state->arguments[index][argument],argv[argument]);
		if(!strcmp(argv[argument],"--touchpad-wm")&&
			argument+1<SESSION_MOCK_ARGUMENTS)
			state->touchpad_argv_pointer=argv[argument+1];
		state->argument_counts[index]++;
	}
	if(state->touchpad_argv_pointer){
		volatile unsigned char stack_overwrite[512];
		for(size_t byte=0;byte<sizeof(stack_overwrite);byte++)
			stack_overwrite[byte]=0xa5;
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

static int mock_signal_group(void*opaque,pid_t pid,int signal_number){
	session_mock*state=opaque;
	for(size_t index=0;index<state->child_count;index++)if(state->children[index].pid==pid){
		if(state->children[index].reaped&&!state->children[index].descendants)break;
		if(state->signal_count<sizeof(state->signals)/sizeof(state->signals[0])){
			state->signal_pids[state->signal_count]=pid;
			state->signals[state->signal_count++]=signal_number;
		}
		if(signal_number==SIGKILL||(
			signal_number==SIGTERM&&state->terminate_on_term
		)){
			state->children[index].descendants=false;
			if(!state->children[index].reaped)
				state->children[index].exited=true,state->children[index].status=signal_number;
		}
		return 0;
	}
	errno=ESRCH;
	return -1;
}

static int mock_authorize_touchpad(void*opaque,const char*path,pid_t shell){
	session_mock*state=opaque;
	state->touchpad_authorize_count++;
	state->touchpad_authorize_pid=shell;
	if(strlen(path)>=sizeof(state->touchpad_authorize_path)){errno=ENAMETOOLONG;return -1;}
	strcpy(state->touchpad_authorize_path,path);
	return 0;
}

static int mock_authorize_shell(void*opaque,const char*path,pid_t shell){
	session_mock*state=opaque;
	state->shell_authorize_count++;
	state->shell_authorize_pid=shell;
	if(strlen(path)>=sizeof(state->shell_authorize_path)){errno=ENAMETOOLONG;return -1;}
	strcpy(state->shell_authorize_path,path);
	if(state->shell_authorize_count==1){
		strcpy(state->first_shell_authorize_path,path);
		state->first_shell_authorize_pid=shell;
	}
	if(state->shell_authorize_error){errno=state->shell_authorize_error;return -1;}
	return 0;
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
	.signal_group=mock_signal_group,
};

static pid_t mock_spawn_delegated(
	void*opaque,const char*role,const char*display,char*const args[],uint64_t*handle
){
	session_mock*state=opaque;
	pid_t pid;
	char*line=state->delegated_args[state->delegated_count<SESSION_MOCK_CHILDREN?state->delegated_count:0];
	line[0]=0;
	for(size_t index=0;args[index];index++){
		if(strlen(line)+strlen(args[index])+2>sizeof(state->delegated_args[0])){errno=E2BIG;return -1;}
		strcat(line,args[index]);
		strcat(line," ");
	}
	if(state->delegated_count>=SESSION_MOCK_CHILDREN||
		strlen(role)>=SESSION_MOCK_TEXT_CAPACITY||
		strlen(display)>=SESSION_MOCK_TEXT_CAPACITY){errno=E2BIG;return -1;}
	pid=state->next_pid++;
	state->children[state->child_count++]=(session_mock_child){.pid=pid};
	strcpy(state->delegated_roles[state->delegated_count],role);
	strcpy(state->delegated_displays[state->delegated_count],display);
	state->delegated_count++;
	if(handle)*handle=(uint64_t)pid+1000U;
	return pid;
}

static int mock_signal_delegated(void*opaque,uint64_t handle,int signal_number){
	(void)opaque;(void)handle;(void)signal_number;
	return 0;
}

static const desktop_session_process_ops mock_process_delegated={
	.spawn_delegated=mock_spawn_delegated,
	.wait=mock_wait,
	.signal_group=mock_signal_group,
	.signal_delegated=mock_signal_delegated,
};

static bool mock_ready(void*opaque,enum desktop_session_service_id id){
	session_mock*state=opaque;
	state->ready_checks++;
	return id!=DESKTOP_SESSION_SERVICE_IMAGES||state->images_ready;
}

/* A backend that says when imaged serves. */
static const desktop_session_process_ops mock_process_ready={
	.spawn=mock_spawn,
	.wait=mock_wait,
	.signal_group=mock_signal_group,
	.ready=mock_ready,
};

static bool mock_wm_ready(void*opaque,const char*wm_path,pid_t pid){
	session_mock*state=opaque;
	state->wm_ready_checks++;
	return state->wm_ready_path[0]&&!strcmp(state->wm_ready_path,wm_path)&&
		(!state->wm_ready_maker||state->wm_ready_maker==pid);
}

/* A backend that says when each window manager holds its output. */
static const desktop_session_process_ops mock_process_wm={
	.spawn=mock_spawn,
	.wait=mock_wait,
	.signal_group=mock_signal_group,
	.wm_ready=mock_wm_ready,
};

static const desktop_session_process_ops mock_process_touchpad={
	.spawn=mock_spawn,
	.wait=mock_wait,
	.signal_group=mock_signal_group,
	.authorize_shell=mock_authorize_shell,
	.authorize_touchpad=mock_authorize_touchpad,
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

/* Fixtures leave imaged out so each test sees only the per-display services; test_image_daemon covers it. */
static void reset_options(desktop_session_options*value){
	desktop_session_options_destroy(value);
	desktop_session_options_init(value);
	value->no_images=true;
}

static int add_fixture_display(
	desktop_session_options*value,const char*text,unsigned id
){
	desktop_session_display*displays;
	char*end;
	unsigned long transport;
	size_t capacity=value->display_capacity?:4U;
	if(value->display_count==value->display_capacity){
		while(capacity<=value->display_count)capacity*=2U;
		displays=realloc(value->displays,capacity*sizeof(*displays));
		if(!displays)return -1;
		value->displays=displays,value->display_capacity=capacity;
	}
	if(strlen(text)>=sizeof(value->displays[0].text)){errno=ENAMETOOLONG;return -1;}
	errno=0;
	transport=strtoul(text,&end,10);
	if(errno||end==text||*end||transport>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	value->displays[value->display_count]=(desktop_session_display){
		.id=id,.transport_index=(unsigned)transport,.present=true};
	strcpy(value->displays[value->display_count].text,text);
	value->display_count++;
	return 0;
}

static int add_fixture_input(
	desktop_session_options*value,const char*path,
	unsigned display,bool display_bound
){
	desktop_session_input*inputs;
	size_t capacity=value->input_capacity?:8U;
	char*owned;
	if(!path||!path[0]){errno=EINVAL;return -1;}
	if(value->input_count==value->input_capacity){
		while(capacity<=value->input_count)capacity*=2U;
		inputs=realloc(value->inputs,capacity*sizeof(*inputs));
		if(!inputs)return -1;
		value->inputs=inputs,value->input_capacity=capacity;
	}
	if(!(owned=strdup(path)))return -1;
	value->inputs[value->input_count]=(desktop_session_input){
		.path=owned,
		.display_id=display,
		.display_bound=display_bound,
	};
	value->input_count++;
	return 0;
}

static int start_session(bool once,bool no_notifications,bool no_assistive){
	reset_options(&options);
	options.supervisor_pid=42;
	options.once=once;
	options.no_notifications=no_notifications;
	options.no_assistive=no_assistive;
	if(add_fixture_display(&options,"02",2)<0||
		add_fixture_display(&options,"7",7)<0)return -1;
	if(add_fixture_input(&options,"/dev/input/event3",0,false)<0)return -1;
	strcpy(options.mode,"mobile"),strcpy(options.theme,"light");
	options.mode_explicit=true,options.watch_shape_explicit=true,
		options.watch_input_explicit=true;
	mock_reset();
	if(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)<0)return -1;
	return desktop_session_start(&session);
}

static int stop_session(void){
	int result=desktop_session_shutdown(&session);
	desktop_session_destroy(&session);
	return result;
}

static void test_options(void){
	char*argv[]={
		(char*)"desktop-session",
		(char*)"--input=/dev/input/event0",
		(char*)"--input-display","43:/dev/input/event1",
		(char*)"--display","043",
		(char*)"--hinge-display","43:7:9",
		(char*)"--mode","desktop",
		(char*)"--theme=high-contrast",
		(char*)"--no-notifications",
		(char*)"--no-assistive",
		(char*)"--once",
		(char*)"--",
	};
	reset_options(&options);
	check(desktop_session_options_parse(
		(int)(sizeof(argv)/sizeof(argv[0])),argv,&options
	)==0&&options.display_count==1&&!strcmp(options.displays[0].text,"043")&&
		options.displays[0].id==43&&
		options.hinge_display==43&&!strcmp(options.hinge,"7")&&!strcmp(options.hinge_gap,"9")&&
		options.input_count==2&&!strcmp(options.inputs[0].path,"/dev/input/event0")&&
		!options.inputs[0].display_bound&&
		!strcmp(options.inputs[1].path,"43:/dev/input/event1")&&
		options.inputs[1].display_bound&&options.inputs[1].display_id==43&&
		!strcmp(options.mode,"desktop")&&!strcmp(options.theme,"high-contrast")&&
		options.no_notifications&&options.no_assistive&&options.once,
		"session parser accepts full-range displays, interspersed options, and --");
	{
		char*invalid[]={"desktop-session","--display","0","--hinge-display","1:0",NULL};
		check(desktop_session_options_parse(5,invalid,&options)<0&&errno==EINVAL,
			"a hinge cannot be assigned to an unselected output");
		invalid[4]="0:7:-1";
		check(desktop_session_options_parse(5,invalid,&options)<0&&errno==EINVAL,
			"a hinge gap cannot be negative");
	}
	{
		char*deferred[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"49:/dev/input/event1",NULL,
		};
		reset_options(&options);
		check(desktop_session_options_parse(3,deferred,&options)==0&&
			options.display_count==0&&options.input_count==1&&
			options.inputs[0].display_bound&&options.inputs[0].display_id==49,
			"session parser defers automatic output input binding validation");
	}
	{
		char*invalid[]={
			(char*)"desktop-session",(char*)"--display",(char*)"4294967295",NULL,
		};
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects the reserved all-ones output index");
	}
	{
		char*valid[]={(char*)"desktop-session",(char*)"--kiosk",(char*)"/bin/kiosk-app",NULL};
		char*invalid[]={(char*)"desktop-session",(char*)"--kiosk",(char*)"relative",NULL};
		reset_options(&options);
		check(desktop_session_options_parse(3,valid,&options)==0&&
			!strcmp(options.kiosk,"/bin/kiosk-app"),
			"session parser accepts an absolute kiosk program");
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects a relative kiosk program");
	}
	{
		char*valid[]={
			(char*)"desktop-session",(char*)"--bootmenu-default",
			(char*)"windows:sda7",(char*)"--bootmenu-timeout",(char*)"7",NULL,
		};
		char*invalid[]={
			(char*)"desktop-session",(char*)"--bootmenu-timeout",(char*)"3601",NULL,
		};
		reset_options(&options);
		check(desktop_session_options_parse(5,valid,&options)==0&&
			!strcmp(options.bootmenu_default,"windows:sda7")&&
			!strcmp(options.bootmenu_timeout,"7"),
			"session parser accepts the startup menu default and timeout");
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects a startup menu timeout above its bound");
	}
	{
		char*invalid[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"4294967295:/dev/input/event1",NULL,
		};
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
			"session parser rejects a bound input using the reserved output index");
	}
	{
		char*duplicate[]={
			(char*)"desktop-session",(char*)"--display",(char*)"2",
			(char*)"--display",(char*)"02",NULL,
		};
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(5,duplicate,&options)<0&&errno==EEXIST,
			"session parser rejects duplicate display devices");
	}
	{
		char*unmatched[]={
			(char*)"desktop-session",(char*)"--display",(char*)"1",
			(char*)"--input-display",(char*)"2:/dev/input/event1",NULL,
		};
		reset_options(&options);
		errno=0;
		check(desktop_session_options_parse(5,unmatched,&options)<0&&errno==EINVAL,
			"session parser rejects input bound to a disabled display");
	}
	{
		static char displays[SESSION_MANY_DISPLAYS][DESKTOP_SESSION_DISPLAY_TEXT_MAX];
		static char*many[2U*SESSION_MANY_DISPLAYS+2U];
		size_t argc=1;
		many[0]=(char*)"desktop-session";
		for(size_t index=0;index<SESSION_MANY_DISPLAYS;index++){
			(void)snprintf(displays[index],sizeof(displays[index]),"%zu",index);
			many[argc++]=(char*)"--display";
			many[argc++]=displays[index];
		}
		many[argc]=NULL;
		reset_options(&options);
		check(desktop_session_options_parse((int)argc,many,&options)==0&&
			options.display_count==SESSION_MANY_DISPLAYS&&
			options.display_capacity>=options.display_count&&
			options.displays[SESSION_MANY_DISPLAYS-1U].id==SESSION_MANY_DISPLAYS-1U,
			"session parser dynamically stores 32 displays");
	}
	{
		static char paths[SESSION_MANY_INPUTS][64];
		static char*many[2U*SESSION_MANY_INPUTS+2U];
		size_t argc=1;
		many[0]=(char*)"desktop-session";
		for(size_t index=0;index<SESSION_MANY_INPUTS;index++){
			(void)snprintf(paths[index],sizeof(paths[index]),"/dev/input/event%zu",index);
			many[argc++]=(char*)"--input";
			many[argc++]=paths[index];
		}
		many[argc]=NULL;
		reset_options(&options);
		check(desktop_session_options_parse((int)argc,many,&options)==0&&
			options.input_count==SESSION_MANY_INPUTS&&
			options.input_capacity>=options.input_count&&
			!strcmp(options.inputs[SESSION_MANY_INPUTS-1U].path,"/dev/input/event63"),
			"session parser grows beyond the former 32-input limit");
	}
	{
		char path[SESSION_LONG_INPUT_LENGTH];
		char*long_input[]={
			(char*)"desktop-session",(char*)"--input",path,NULL,
		};
		memset(path,'x',sizeof(path)-1U);
		memcpy(path,"/dev/input/by-path/",sizeof("/dev/input/by-path/")-1U);
		path[sizeof(path)-1U]='\0';
		reset_options(&options);
		check(desktop_session_options_parse(3,long_input,&options)==0&&
			options.input_count==1&&!strcmp(options.inputs[0].path,path),
			"session parser preserves input paths beyond the former 127-byte limit");
	}
}

static void test_display_modes(void){
	char*argv[]={"desktop-session","-d","49:mobile","-d","2:desktop","-d","7","-m","auto",
		"--no-image-daemon","--no-assistive","--no-notifications",NULL};
	char*invalid[]={"desktop-session","-d","0:unknown",NULL};
	char*duplicate[]={"desktop-session","-d","2:mobile","-d","02:desktop",NULL};
	reset_options(&options);
	check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
		"unknown display mode rejected");
	invalid[2]="0:";
	check(desktop_session_options_parse(3,invalid,&options)<0&&errno==EINVAL,
		"empty display mode rejected");
	check(desktop_session_options_parse(5,duplicate,&options)<0&&errno==EEXIST,
		"two modes cannot claim the same display");
	if(desktop_session_options_parse(12,argv,&options)<0){
		check(false,"session accepts different modes on two outputs");
		return;
	}
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==6&&
		!strcmp(mock.arguments[0][2],"49")&&!strcmp(mock.arguments[0][6],"mobile")&&
		!strcmp(mock.arguments[1][2],"49")&&!strcmp(mock.arguments[1][6],"mobile")&&
		!strcmp(mock.arguments[2][2],"2")&&!strcmp(mock.arguments[2][6],"desktop")&&
		!strcmp(mock.arguments[3][2],"2")&&!strcmp(mock.arguments[3][6],"desktop")&&
		!strcmp(mock.arguments[4][2],"7")&&!strcmp(mock.arguments[4][6],"auto")&&
		!strcmp(mock.arguments[5][2],"7")&&!strcmp(mock.arguments[5][6],"auto"),
		"shell and manager on each output receive the same local mode");
	stop_session();
}

static bool mock_has_argument(size_t child,const char*name){
	for(size_t index=0;index<mock.argument_counts[child];index++)
		if(!strcmp(mock.arguments[child][index],name))return true;
	return false;
}

/* A shell told nothing follows its settings; what the command line asked for still reaches it. */
static void test_shell_settings_arguments(void){
	char*defaults[]={"desktop-session","-d","0","--no-image-daemon","--no-assistive",
		"--no-notifications",NULL};
	char*chosen[]={"desktop-session","-d","0:mobile","--watch-shape","round","--watch-input","buttons",
		"--no-image-daemon","--no-assistive","--no-notifications",NULL};
	size_t shell;
	reset_options(&options);
	mock_reset();
	check(desktop_session_options_parse(6,defaults,&options)==0&&
		desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&
		(shell=mock_service_index(DESKTOP_SESSION_SERVICE_SHELL))!=SIZE_MAX&&
		!mock_has_argument(shell,"--mode")&&!mock_has_argument(shell,"--watch-shape")&&
		!mock_has_argument(shell,"--watch-input"),
		"a default session leaves the shell's mode and watch options to its settings");
	stop_session();
	reset_options(&options);
	mock_reset();
	check(desktop_session_options_parse(10,chosen,&options)==0&&
		desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&
		(shell=mock_service_index(DESKTOP_SESSION_SERVICE_SHELL))!=SIZE_MAX&&
		mock_has_argument(shell,"--mode")&&mock_has_argument(shell,"mobile")&&
		mock_has_argument(shell,"round")&&mock_has_argument(shell,"buttons"),
		"a per-output mode and explicit watch options reach the shell");
	stop_session();
}

static void test_transport_routes(void){
	reset_options(&options);
	/* Not once mode: these fixtures stop shells that ignore SIGTERM, which once mode reports. */
	options.no_images=true;
	options.no_notifications=true;
	options.no_assistive=true;
	strcpy(options.mode,"mobile");
	options.mode_explicit=true;
	check(add_fixture_display(&options,"0",UINT32_C(0x12345678))==0&&
		(desktop_session_display_transport(&options.displays[0])==0),
		"connector identity keeps transport index zero for service routing");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.argument_counts[0]>=5&&
		!strcmp(mock.arguments[0][2],"0")&&
		!strcmp(mock.arguments[0][4],"/desktop/wm/0"),
		"window manager argv uses transport zero while retaining connector identity");
	check(stop_session()==0,"transport zero direct fixture stops");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_delegated,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.delegated_count&&
		!strcmp(mock.delegated_displays[0],"0"),
		"delegated component launch uses transport zero");
	check(stop_session()==0,"transport zero delegated fixture stops");
	options.displays[0].transport_index=1;
	strcpy(options.displays[0].text,"1");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.argument_counts[0]>=5&&
		!strcmp(mock.arguments[0][2],"1")&&
		!strcmp(mock.arguments[0][4],"/desktop/wm/1"),
		"window manager rebuild follows a replugged transport index");
	check(stop_session()==0,"transport one direct fixture stops");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_delegated,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.delegated_count&&
		!strcmp(mock.delegated_displays[0],"1"),
		"delegated component launch follows transport one");
	check(strstr(mock.delegated_args[0],"--path /desktop/wm/1 ")&&
		!strstr(mock.delegated_args[0],"--display")&&!strstr(mock.delegated_args[0],"/bin/"),
		"a delegated component gets its options without the program or display");
	check(stop_session()==0,"transport one delegated fixture stops");
}

static int32_t mock_launch_method(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata){
	(void)bus,(void)call,(void)message,(void)userdata;
	return 0;
}

static bool launch_method_served(int bus,unsigned transport_index){
	ipcbus_result listing={0};
	char path[96];
	bool served;
	if(desktop_session_launch_path(path,sizeof(path),transport_index)<0||
		ipcbus_list(bus,path,&listing)<0)return false;
	served=listing.status>=0&&ipcbus_view_count(listing.value)>0;
	ipcbus_result_release(bus,&listing);
	return served;
}

/* Two displays trading output numbers must both keep a LaunchApp method. */
static void test_launch_methods_swap(void){
	desktop_session_display displays[]={
		{.id=10,.transport_index=80,.present=true},
		{.id=11,.transport_index=81,.present=true},
	};
	int bus=ipcbus_create();
	check(bus>=0,"set up a bus for the launch methods");
	if(bus<0)return;
	check(!desktop_session_publish_launch_methods(bus,displays,2,mock_launch_method)&&
		launch_method_served(bus,80)&&launch_method_served(bus,81),
		"each display serves LaunchApp at its output number");
	displays[0].transport_index=81,displays[1].transport_index=80;
	check(!desktop_session_publish_launch_methods(bus,displays,2,mock_launch_method)&&
		launch_method_served(bus,80)&&launch_method_served(bus,81),
		"two displays swap output numbers without a path conflict");
	displays[0].present=false;
	check(!desktop_session_publish_launch_methods(bus,displays,2,mock_launch_method)&&
		launch_method_served(bus,80)&&!launch_method_served(bus,81),
		"a display that went offline withdraws its method");
	desktop_session_launch_contexts_close();
	check(!launch_method_served(bus,80),"closing withdraws every method");
	(void)ipcbus_destroy(bus);
}

/* How often one shell's manager is asked over a long idle time. */
static unsigned authorize_asks(int error){
	reset_options(&options);
	options.supervisor_pid=42;
	options.no_notifications=true;
	options.no_assistive=true;
	options.no_images=true;
	mock_reset();
	mock.shell_authorize_error=error;
	bool started=add_fixture_display(&options,"0",0)==0&&desktop_session_init(
		&session,&options,&mock_process_touchpad,&mock_clock,&mock
	)==0&&desktop_session_start(&session)==0;
	for(unsigned i=0;started&&i<1200;i++,mock.now+=100)
		if(desktop_session_step(&session)<0)started=false;
	unsigned asks=started?mock.shell_authorize_count:0;
	stop_session();
	return asks;
}

static void test_authorize_retry(void){
	check(authorize_asks(0)==1,"an authorized shell is not authorized again");
	check(authorize_asks(EPERM)==1,"a refused authorization is not asked again");
	check(authorize_asks(ETIMEDOUT)==DESKTOP_SESSION_AUTHORIZE_ATTEMPTS,
		"an unanswered authorization is retried a bounded number of times");
}

static void test_argv_and_optional_service(void){
	size_t shell=SIZE_MAX;
	/* The kiosk option is forwarded only to the primary shell. */
	reset_options(&options);
	options.supervisor_pid=42;
	options.kiosk[0]='/';strcpy(options.kiosk,"/bin/kiosk-app");
	options.once=true;
	mock_reset();
	check(add_fixture_display(&options,"0",0)==0&&desktop_session_init(
		&session,&options,&mock_process,&mock_clock,&mock
	)==0&&desktop_session_start(&session)==0&&
	(shell=mock_service_index(DESKTOP_SESSION_SERVICE_SHELL))!=SIZE_MAX&&
		mock.argument_counts[shell]>0,
		"kiosk option starts the primary shell fixture");
	if(shell!=SIZE_MAX&&mock.argument_counts[shell]>0){
		bool found=false;
		for(size_t index=0;index<mock.argument_counts[shell];index++)
			if(!strcmp(mock.arguments[shell][index],"--kiosk")&&index+1<mock.argument_counts[shell]&&
				!strcmp(mock.arguments[shell][index+1],"/bin/kiosk-app"))found=true;
		check(found,"primary shell receives the kiosk program");
	}
	size_t manager=mock_service_index(DESKTOP_SESSION_SERVICE_WINDOW_MANAGER);
	if(manager!=SIZE_MAX){
		bool found=false,armed=false;
		for(size_t index=0;index<mock.argument_counts[manager];index++){
			if(!strcmp(mock.arguments[manager][index],"--kiosk"))found=true;
			if(!strcmp(mock.arguments[manager][index],"--kiosk-armed"))armed=true;
		}
		check(!found,"the window manager, which has no such option, gets no kiosk program");
		check(armed,"the window manager starts with its output covered");
	}
	(void)desktop_session_shutdown(&session);
	desktop_session_destroy(&session);
	check(start_session(false,false,false)==0&&mock.spawn_count==7,
		"session starts per-display services and one notification daemon");
	/* Without --dpi the manager and shell follow the density each display reports. */
	check(!strcmp(mock.paths[0],"/bin/desktopd")&&
		mock.argument_counts[0]==13&&!strcmp(mock.arguments[0][0],"/bin/window-manager")&&
		!strcmp(mock.arguments[0][1],"--display")&&!strcmp(mock.arguments[0][2],"02")&&
		!strcmp(mock.arguments[0][3],"--path")&&
		!strcmp(mock.arguments[0][4],"/desktop/wm/2"),
		"primary window manager serves at its display's bus path");
	check(!strcmp(mock.paths[1],"/bin/desktopd")&&
		mock.argument_counts[1]==3&&!strcmp(mock.arguments[1][0],"/bin/notificationd")&&
		!strcmp(mock.arguments[1][1],"--display")&&!strcmp(mock.arguments[1][2],"02"),
		"primary notification service receives its display");
	check(!strcmp(mock.paths[2],"/bin/desktopd")&&
		mock.role_requests[2]&&mock.argument_counts[2]==4&&
		!strcmp(mock.arguments[2][0],"/bin/assistive")&&
		!strcmp(mock.arguments[2][1],"--display")&&
		!strcmp(mock.arguments[2][2],"02")&&
		!strcmp(mock.arguments[2][3],"--print"),
		"primary assistive service claims its display accessibility owner");
	check(!strcmp(mock.paths[3],"/bin/desktopd")&&
		mock.argument_counts[3]==19&&!strcmp(mock.arguments[3][0],"/bin/desktop-shell")&&
		!strcmp(mock.arguments[3][1],"--display")&&!strcmp(mock.arguments[3][2],"02")&&
		!strcmp(mock.arguments[3][3],"--wm")&&
		!strcmp(mock.arguments[3][4],"/desktop/wm/2")&&
		!strcmp(mock.arguments[3][5],"--session-pid")&&
		!strcmp(mock.arguments[3][6],"42")&&
		!strcmp(mock.arguments[3][7],"--input")&&
		!strcmp(mock.arguments[3][8],"/dev/input/event3")&&
		!strcmp(mock.arguments[3][9],"--mode")&&!strcmp(mock.arguments[3][10],"mobile"),
		"primary desktop shell receives its display, manager, supervisor, and input");
	check(!strcmp(mock.paths[4],"/bin/desktopd")&&
		!strcmp(mock.arguments[4][2],"7")&&
		!strcmp(mock.arguments[4][4],"/desktop/wm/7")&&
		!strcmp(mock.paths[5],"/bin/desktopd")&&
		!strcmp(mock.arguments[5][2],"7")&&
		!strcmp(mock.paths[6],"/bin/desktopd")&&
		mock.argument_counts[6]==17&&
		!strcmp(mock.arguments[6][2],"7")&&
		!strcmp(mock.arguments[6][4],"/desktop/wm/7")&&
		!strcmp(mock.arguments[6][5],"--session-pid")&&
		!strcmp(mock.arguments[6][6],"42"),
		"secondary display services isolate their bus path and do not reopen unbound inputs");
	stop_session();
	reset_options(&options);
	options.supervisor_pid=42;
	options.no_notifications=true;
	options.no_assistive=true;
	options.touchpad_output_set=true;
	options.touchpad_output=7;
	check(add_fixture_display(&options,"0",0)==0&&
		add_fixture_display(&options,"7",7)==0,
		"cross-output touchpad fixture allocates its phone and desktop outputs");
	strcpy(options.mode,"mobile"),strcpy(options.theme,"light");
	mock_reset();
	check(desktop_session_init(
		&session,&options,&mock_process_touchpad,&mock_clock,&mock
	)==0&&desktop_session_start(&session)==0&&desktop_session_step(&session)==0&&
		mock.shell_authorize_count==2&&mock.touchpad_authorize_count==1&&
		!strcmp(mock.first_shell_authorize_path,"/desktop/wm/0")&&
		mock.first_shell_authorize_pid==session.services[1].pid&&
		!strcmp(mock.touchpad_authorize_path,"/desktop/wm/7")&&
		mock.touchpad_authorize_pid==session.services[1].pid&&
		!strcmp(session.services[1].touchpad_wm_path,"/desktop/wm/7")&&
		mock.touchpad_argv_pointer&&
		!strcmp(mock.touchpad_argv_pointer,"/desktop/wm/7"),
		"the supervisor authorizes the local and external WMs in one bind pass");
	check((mock.now+=500,desktop_session_step(&session)==0)&&
		mock.touchpad_authorize_count==1,
		"the supervisor does not duplicate the external WM grant");
	{
		bool found=false;
		for(size_t index=0;index<mock.argument_counts[1];index++)
			if(!strcmp(mock.arguments[1][index],"--touchpad-wm")&&index+1<mock.argument_counts[1]&&
				!strcmp(mock.arguments[1][index+1],"/desktop/wm/7"))found=true;
		check(found,"the primary shell receives the selected external WM route");
	}
	stop_session();
	reset_options(&options);
	options.supervisor_pid=42;
	options.no_notifications=true;
	options.no_assistive=true;
	options.touchpad_output_set=true;
	options.touchpad_output=7;
	check(add_fixture_display(&options,"7",7)==0&&
		add_fixture_display(&options,"0",0)==0&&
		add_fixture_input(&options,"/dev/input/event0",0,false)==0,
		"reversed cross-output fixture preserves explicit display order");
	strcpy(options.mode,"mobile"),strcpy(options.theme,"light");
	mock_reset();
	check(desktop_session_init(
		&session,&options,&mock_process_touchpad,&mock_clock,&mock
	)==0&&desktop_session_start(&session)==0&&desktop_session_step(&session)==0&&
		mock.shell_authorize_count==2&&mock.touchpad_authorize_count==1&&
		!strcmp(mock.first_shell_authorize_path,"/desktop/wm/7")&&
		mock.first_shell_authorize_pid==session.services[1].pid&&
		!strcmp(mock.touchpad_authorize_path,"/desktop/wm/7")&&
		mock.touchpad_authorize_pid==session.services[3].pid&&
		!session.services[1].touchpad_wm_path[0]&&
		!strcmp(session.services[3].touchpad_wm_path,"/desktop/wm/7"),
		"display IDs select the phone shell and external WM when options are reversed");
	check((mock.now+=500,desktop_session_step(&session)==0)&&
		mock.touchpad_authorize_count==1&&
		!strcmp(mock.touchpad_authorize_path,"/desktop/wm/7")&&
		mock.touchpad_authorize_pid==session.services[3].pid,
		"reversed display order does not duplicate the external WM grant");
	{
		bool shell7_route=false,shell7_input=false;
		bool shell0_route=false,shell0_input=false;
		for(size_t index=0;index<mock.argument_counts[1];index++)
			if(!strcmp(mock.arguments[1][index],"--touchpad-wm"))shell7_route=true;
			else if(!strcmp(mock.arguments[1][index],"/dev/input/event0"))shell7_input=true;
		for(size_t index=0;index<mock.argument_counts[3];index++)
			if(!strcmp(mock.arguments[3][index],"--touchpad-wm")&&
				index+1<mock.argument_counts[3]&&
				!strcmp(mock.arguments[3][index+1],"/desktop/wm/7"))shell0_route=true;
			else if(!strcmp(mock.arguments[3][index],"/dev/input/event0"))shell0_input=true;
		check(!shell7_route&&!shell7_input&&shell0_route&&shell0_input,
			"unbound input and external route both follow display ID zero when order is reversed");
	}
	stop_session();
	{
		static desktop_session_options bound;
		reset_options(&bound);
		check(add_fixture_display(&bound,"1",1)==0&&
			add_fixture_display(&bound,"49",49)==0,
			"bound input fixture allocates its displays");
		check(add_fixture_input(&bound,"49:/dev/input/event2",49,true)==0,
			"bound input fixture allocates its dynamic entry");
		strcpy(bound.mode,"desktop"),strcpy(bound.theme,"dark");
		memcpy(bound.hinge,"7",sizeof("7"));
		memcpy(bound.hinge_gap,"12",sizeof("12"));
		bound.hinge_display=49;
		bound.no_notifications=true;
		bound.no_assistive=true;
		mock_reset();
		bool started=desktop_session_init(
			&session,&bound,&mock_process,&mock_clock,&mock
		)==0&&desktop_session_start(&session)==0;
		bool high_manager=false,high_shell=false,bound_input=false;
		bool hinge=false,hinge_gap=false;
		for(size_t spawn=0;started&&spawn<mock.spawn_count;spawn++){
			bool display49=false,manager_path=false,input49=false;
			bool hinge49=false,hinge_gap49=false;
			for(size_t arg=0;arg+1<mock.argument_counts[spawn];arg++){
				const char*key=mock.arguments[spawn][arg];
				const char*value=mock.arguments[spawn][arg+1];
				if(!strcmp(key,"--display")&&!strcmp(value,"49"))display49=true;
				if(!strcmp(key,"--path")&&!strcmp(value,"/desktop/wm/49"))manager_path=true;
				if(!strcmp(key,"--hinge")&&!strcmp(value,"7"))hinge49=true;
				if(!strcmp(key,"--hinge-gap")&&!strcmp(value,"12"))hinge_gap49=true;
				if(!strcmp(key,"--input-display")&&
					!strcmp(value,"49:/dev/input/event2"))input49=true;
			}
			if(display49&&!strcmp(mock.arguments[spawn][0],"/bin/window-manager")&&
				manager_path){
				high_manager=true;
				hinge|=hinge49,hinge_gap|=hinge_gap49;
			}
			if(display49&&!strcmp(mock.arguments[spawn][0],"/bin/desktop-shell")&&
				input49)high_shell=true;
			bound_input|=input49;
		}
		check(started&&mock.spawn_count==4&&high_manager&&high_shell&&bound_input&&
			hinge&&hinge_gap,
			"session starts a high-index display and forwards its bound input");
		stop_session();
		desktop_session_options_destroy(&bound);
	}
	check(start_session(false,true,false)==0&&mock.spawn_count==6&&
		!strcmp(mock.paths[0],"/bin/desktopd")&&
		!strcmp(mock.paths[1],"/bin/desktopd")&&
		!strcmp(mock.paths[2],"/bin/desktopd")&&
		!strcmp(mock.paths[3],"/bin/desktopd")&&
		!strcmp(mock.paths[4],"/bin/desktopd")&&
		!strcmp(mock.paths[5],"/bin/desktopd"),
		"no-notifications disables the shared notification daemon");
	stop_session();
	check(start_session(false,true,true)==0&&mock.spawn_count==4&&
		!strcmp(mock.paths[0],"/bin/desktopd")&&
		!strcmp(mock.paths[1],"/bin/desktopd")&&
		!strcmp(mock.paths[2],"/bin/desktopd")&&
		!strcmp(mock.paths[3],"/bin/desktopd"),
		"disabled optional services leave one manager and shell per display");
	stop_session();
	reset_options(&options);
	options.no_notifications=true,options.no_assistive=true;
	mock_reset();
	errno=0;
	check(desktop_session_init(
		&session,&options,&mock_process,&mock_clock,&mock
	)<0&&errno==EINVAL,"session supervisor rejects an unresolved output set");
	reset_options(&options);
	options.once=true,options.no_notifications=true,options.no_assistive=true;
	for(size_t index=0;index<SESSION_MANY_DISPLAYS;index++){
		char display[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
		(void)snprintf(display,sizeof(display),"%zu",index);
		check(add_fixture_display(&options,display,(unsigned)index)==0,
			"full display fixture grows dynamically");
	}
	for(size_t index=0;index<SESSION_MANY_INPUTS;index++){
		char path[64];
		(void)snprintf(path,sizeof(path),"/dev/input/event%zu",index);
		check(add_fixture_input(&options,path,0,false)==0,
			"large input fixture grows dynamically");
	}
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&
		mock.spawn_count==SESSION_MANY_DISPLAYS*2U&&
		mock.argument_counts[1]==10U+2U*SESSION_MANY_INPUTS&&
		mock.argument_counts[SESSION_MANY_DISPLAYS*2U-1U]==10U&&
		!strcmp(mock.arguments[SESSION_MANY_DISPLAYS*2U-1U][4],"/desktop/wm/31"),
		"only the primary display receives the dynamically sized unbound input vector");
	stop_session();
}

static void test_late_display(void){
	pid_t primary;
	size_t services;
	unsigned spawns;
	check(start_session(false,false,false)==0,"late output fixture starts its session");
	primary=session.services[0].pid;
	services=session.service_count;
	spawns=mock.spawn_count;
	check(desktop_session_display_add(&options,"1",1)==0&&
		desktop_session_update_displays(&session)==0&&
		desktop_session_step(&session)==0&&session.service_count==services+3&&
		mock.spawn_count==spawns+3&&session.services[0].pid==primary&&
		!strcmp(mock.arguments[spawns][0],"/bin/window-manager")&&
		!strcmp(mock.arguments[spawns][2],"1")&&
		!strcmp(mock.arguments[spawns][4],"/desktop/wm/1")&&
		!strcmp(mock.arguments[spawns+2][0],"/bin/desktop-shell"),
		"a late output starts its manager, assistive and shell without restarting shared services");
	check(desktop_session_update_displays(&session)==0&&
		desktop_session_step(&session)==0&&mock.spawn_count==spawns+3,
		"replayed output notifications do not start duplicate services");
	for(unsigned id=8;id<12;id++){
		char text[16];
		(void)snprintf(text,sizeof(text),"%u",id);
		check(desktop_session_display_add(&options,text,id)==0&&
			desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0,
			"late outputs grow display and service storage while children are running");
	}
	check(session.services[0].pid==primary&&session.display_count==options.display_count,
		"growing the service list preserves the original children");
	stop_session();
}

static int removal_outputs(void*opaque,unsigned*outputs,size_t capacity){
	unsigned count=*(unsigned*)opaque;
	for(unsigned index=0;index<count&&index<capacity;index++)outputs[index]=index;
	return (int)count;
}

static void test_output_removal(void){
	const desktop_session_output_ops listing={.list=removal_outputs};
	unsigned count=2,signals;
	pid_t primary,images,notifications;
	reset_options(&options);
	options.no_images=false;
	mock_reset();
	check(desktop_session_display_add(&options,"0",0)==0&&
		desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==5,
		"removal fixture starts a healthy desktop and shared services");
	images=session.services[0].pid;
	primary=session.services[1].pid;
	notifications=session.services[2].pid;
	check(desktop_session_refresh_displays(&options,&listing,&count)==0&&
		desktop_session_update_displays(&session)==0,"late output is discovered before spawn");
	count=1;
	check(desktop_session_refresh_displays(&options,&listing,&count)==0&&
		desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0&&
		mock.spawn_count==5&&!session.services[5].enabled,
		"removing an output before open prevents its children from starting");
	for(unsigned attempt=0;attempt<4;attempt++){
		mock.now+=1000;
		check(desktop_session_step(&session)==0&&!session.stopping&&mock.spawn_count==5,
			"an absent output cannot spend restart budget or stop healthy desktops");
	}
	count=2;
	check(desktop_session_refresh_displays(&options,&listing,&count)==0&&
		desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0&&
		mock.spawn_count==8&&options.display_count==2&&session.services[5].running,
		"readding an output reactivates its stable service slots");
	signals=mock.signal_count;
	count=1;
	check(desktop_session_refresh_displays(&options,&listing,&count)==0&&
		desktop_session_update_displays(&session)==0&&mock.signal_count==signals+3,
		"removal terminates only the output's three process groups");
	count=2;
	check(desktop_session_refresh_displays(&options,&listing,&count)==0&&
		desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0&&
		mock.spawn_count==8,"readd waits for retiring children to exit");
	mock.now+=DESKTOP_SESSION_STOP_GRACE_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==8&&
		desktop_session_step(&session)==0&&mock.spawn_count==11&&
		!session.stopping&&!session.services[5].restart_count,
		"retirement kills stalled children and reaps them before fresh starts");
	check(session.services[0].pid==images&&session.services[1].pid==primary&&
		session.services[2].pid==notifications,"healthy manager and shared children keep their PIDs");
	for(unsigned index=signals;index<mock.signal_count;index++)
		check(mock.signal_pids[index]!=primary&&mock.signal_pids[index]!=images&&
			mock.signal_pids[index]!=notifications,"retirement never signals healthy or shared groups");
	primary=session.services[5].pid;
	options.displays[0].present=false;
	check(desktop_session_update_displays(&session)==0&&
		session.services[2].retired&&session.services[5].pid==primary&&
		session.services[0].pid==images&&!session.services[0].retired&&!session.stopping,
		"losing the primary retires its bound notification service and preserves other outputs and imaged");
	stop_session();
}

static int relayout_outputs(void*opaque,unsigned*outputs,uint64_t*generations,size_t capacity){
	const uint64_t*generation=opaque;
	if(capacity){
		outputs[0]=0;
		if(generations)generations[0]=*generation;
	}
	return 1;
}

static void test_output_relayout(void){
	const desktop_session_output_ops listing={.list_generations=relayout_outputs};
	uint64_t generation=5;
	unsigned signals;
	pid_t images,notifications;
	reset_options(&options);
	options.no_images=false;
	mock_reset();
	check(desktop_session_display_add(&options,"0",0)==0&&
		desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==5,
		"relayout fixture starts one output and the shared services");
	images=session.services[0].pid;
	notifications=session.services[2].pid;
	signals=mock.signal_count;
	check(desktop_session_refresh_displays(&options,&listing,&generation)==0&&
		desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0&&
		mock.signal_count==signals&&options.displays[0].generation_known&&
		options.displays[0].generation==5,
		"the first listed generation is recorded without restarting anything");
	check(desktop_session_refresh_displays(&options,&listing,&generation)==0&&
		desktop_session_update_displays(&session)==0&&desktop_session_step(&session)==0&&
		mock.signal_count==signals&&mock.spawn_count==5,
		"an unchanged generation keeps every service running");
	generation=6;
	/* The primary output's notifications are laid out on it too, as for its removal. */
	check(desktop_session_refresh_displays(&options,&listing,&generation)==0&&
		desktop_session_update_displays(&session)==0&&mock.signal_count==signals+4&&
		!options.displays[0].relayout,
		"a new generation retires the output's four process groups once");
	for(unsigned index=signals;index<mock.signal_count;index++)
		check(mock.signal_pids[index]!=images,"relayout never signals imaged");
	mock.now+=DESKTOP_SESSION_STOP_GRACE_MS;
	check(desktop_session_step(&session)==0&&desktop_session_step(&session)==0&&
		mock.spawn_count==9&&!session.stopping&&
		session.services[0].pid==images&&session.services[2].pid!=notifications,
		"the output's services start again at the new size while imaged keeps its PID");
	stop_session();
}

static int relayout_snapshot(void*opaque,desktop_session_output*outputs,size_t capacity){
	if(capacity)outputs[0]=*(const desktop_session_output*)opaque;
	return 1;
}

/* Services restart for a new size, rotation or attachment, and not for a new mode alone. */
static void test_output_rotation_relayout(void){
	const desktop_session_output_ops listing={.snapshot=relayout_snapshot};
	desktop_session_output output={.key="rotated",.attach_generation=1,.attachment=1,.present=true};
	reset_options(&options);
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		options.display_count==1&&options.displays[0].attach_generation==1&&
		!options.displays[0].relayout,
		"a first snapshot adds the output, which needs no relayout");
	output.geometry.width=1024,output.geometry.height=768;
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		!options.displays[0].relayout,"the first size listed needs no relayout");
	/* A new refresh rate advances the generation at the same size and attachment. */
	output.attach_generation=2;
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		!options.displays[0].relayout,"a new refresh rate needs no relayout");
	options.displays[0].relayout=false;
	output.rotation=180;
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		options.displays[0].relayout,"a half turn needs relayout at the same size");
	options.displays[0].relayout=false;
	output.rotation=90,output.geometry.width=768,output.geometry.height=1024;
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		options.displays[0].relayout,"a turned size on the same attachment needs relayout");
	options.displays[0].relayout=false;
	desktop_session_output unsized=output;
	unsized.rotation=0,unsized.geometry.width=0,unsized.geometry.height=0;
	check(desktop_session_refresh_displays(&options,&listing,&unsized)==0&&
		!options.displays[0].relayout&&options.displays[0].geometry.width==768,
		"a snapshot without a size keeps the last one");
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		!options.displays[0].relayout,"the same size coming back needs no relayout");
	output.attachment=2;
	check(desktop_session_refresh_displays(&options,&listing,&output)==0&&
		options.displays[0].relayout,"a new attachment of a known output needs relayout");
}

static void test_image_daemon(void){
	char*with[]={(char*)"desktop-session",(char*)"--display","0",NULL};
	char*without[]={(char*)"desktop-session",(char*)"--display","0",(char*)"--no-image-daemon",NULL};
	reset_options(&options);
	check(desktop_session_options_parse(3,with,&options)==0&&!options.no_images,
		"the session starts imaged by default");
	check(desktop_session_options_parse(4,without,&options)==0&&options.no_images,
		"--no-image-daemon leaves imaged out");
	reset_options(&options);
	options.no_images=false,options.no_notifications=true,options.no_assistive=true;
	check(add_fixture_display(&options,"0",0)==0&&add_fixture_display(&options,"1",1)==0,
		"image daemon fixture allocates its displays");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==5&&
		!strcmp(mock.paths[0],"/bin/desktopd")&&mock.argument_counts[0]==1&&
		!strcmp(mock.arguments[0][0],"/bin/imaged")&&
		!strcmp(mock.paths[1],"/bin/desktopd")&&
		!strcmp(mock.paths[2],"/bin/desktopd")&&
		!strcmp(mock.paths[3],"/bin/desktopd")&&
		!strcmp(mock.paths[4],"/bin/desktopd"),
		"one imaged starts before every display's manager and shell");
	stop_session();
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_ready,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==1&&!strcmp(mock.paths[0],"/bin/desktopd"),
		"the managers and shells wait while imaged is not serving yet");
	mock.now+=100U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==1,"they keep waiting until it serves");
	mock.images_ready=true,mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==5&&
		!strcmp(mock.paths[1],"/bin/desktopd")&&!strcmp(mock.paths[2],"/bin/desktopd"),
		"they start as soon as imaged serves");
	stop_session();
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_ready,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==1,"a silent imaged fixture starts it alone");
	mock.now+=DESKTOP_SESSION_IMAGES_WAIT_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==5,
		"the desktop starts without imaged once it has had its time");
	stop_session();
}

static void test_window_manager_gate(void){
	reset_options(&options);
	options.no_notifications=true,options.no_assistive=true;
	check(add_fixture_display(&options,"0",0)==0,
		"window manager gate fixture allocates its display");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_wm,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==1&&
		mock.service_ids[0]==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,
		"the shell waits while its window manager does not hold the output yet");
	mock.now+=100U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==1&&mock.wm_ready_checks>0,
		"it keeps waiting until the manager says so");
	strcpy(mock.wm_ready_path,"/desktop/wm/0"),mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==2&&
		mock.service_ids[1]==DESKTOP_SESSION_SERVICE_SHELL,
		"it starts as soon as the manager holds the output");
	/* A manager started again says again that it holds the output: a shell restarted meanwhile waits. */
	mark_exit(session.services[0].pid,1);
	mark_exit(session.services[1].pid,0);
	mock.wm_ready_path[0]='\0';
	check(desktop_session_step(&session)==0&&mock.spawn_count==2,
		"a manager and a shell that both exit leave their restarts pending");
	mock.now+=DESKTOP_SESSION_RESTART_BASE_MS+1U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3&&
		mock.service_ids[2]==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,
		"the restarted shell waits for the restarted manager to hold the output");
	strcpy(mock.wm_ready_path,"/desktop/wm/0"),mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==4&&
		mock.service_ids[3]==DESKTOP_SESSION_SERVICE_SHELL,
		"and starts once the new manager does");
	stop_session();
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_wm,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==1,
		"a silent manager fixture starts it alone");
	/* The manager gives up taking the output by WM_OPEN_BUDGET_MS; no sooner is it given up on. */
	mock.now+=WM_OPEN_BUDGET_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==1,
		"the shell still waits while the manager may yet be taking the output");
	mock.now+=DESKTOP_SESSION_WM_WAIT_MS-WM_OPEN_BUDGET_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==2,
		"the shell starts without the manager's word once it has had its time");
	stop_session();
	/* A manager's restart still to come holds the clients, whatever it said before. */
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_wm,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==1,
		"a manager that will crash twice starts alone");
	strcpy(mock.wm_ready_path,"/desktop/wm/0"),mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==2&&
		session.services[0].ready,"the shell starts, and the manager is ready");
	mark_exit(session.services[0].pid,1);
	mock.wm_ready_path[0]='\0',mock.now+=10U;
	check(desktop_session_step(&session)==0&&!session.services[0].ready&&
		mock.spawn_count==2,"a manager that exits is no longer ready");
	mock.now+=DESKTOP_SESSION_RESTART_BASE_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3,
		"the first restart brings the manager back");
	/* Its second restart is slower than the shell's first one. */
	mark_exit(session.services[0].pid,1);
	mark_exit(session.services[1].pid,0);
	mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3,
		"both restarts are pending");
	mock.now+=DESKTOP_SESSION_RESTART_BASE_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3,
		"the shell, due first, still waits for a manager that is to come back");
	mock.now+=DESKTOP_SESSION_RESTART_BASE_MS;
	check(desktop_session_step(&session)==0&&mock.spawn_count==4&&
		mock.service_ids[3]==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,
		"the manager comes back, and the shell still waits for its word");
	mock.wm_ready_maker=mock.children[3].pid+1000;
	strcpy(mock.wm_ready_path,"/desktop/wm/0"),mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==4&&
		!session.services[0].ready,
		"an object another process made at the ready path is not the manager's word");
	mock.wm_ready_maker=mock.children[3].pid,mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==5&&
		mock.service_ids[4]==DESKTOP_SESSION_SERVICE_SHELL,
		"the manager's own object releases the shell");
	stop_session();
	reset_options(&options);
	options.no_notifications=true,options.no_assistive=true;
	check(add_fixture_display(&options,"0",0)==0&&add_fixture_display(&options,"1",1)==0,
		"two display gate fixture allocates its displays");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process_wm,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==2,
		"only the managers start while neither holds its output");
	strcpy(mock.wm_ready_path,"/desktop/wm/1"),mock.now+=10U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3&&
		mock.service_ids[2]==DESKTOP_SESSION_SERVICE_SHELL&&
		!strcmp(mock.arguments[2][2],"1"),
		"a display's shell starts when its own manager holds the output, not another's");
	stop_session();
}

/*
 * The listing of a real bus: the ready object counts for the process that made
 * it, and for no other, whatever the path says.
 */
static void test_wm_ready_on_real_bus(void){
	ipcbus_value*word=ipcbus_value_bool(true);
	int bus=ipcbus_create(),mine=-1;
	int made[2]={-1,-1},release[2]={-1,-1};
	pid_t child=-1;
	char byte=0;
	check(word&&bus>=0&&pipe(made)==0&&pipe(release)==0,
		"set up a bus and a manager process to publish on it");
	if(!word||bus<0||made[0]<0||release[0]<0)goto out;
	child=fork();
	if(child==0){
		int own=ipcbus_create();
		if(own<0||ipcbus_set_mode(own,0400)<0||
		   ipcbus_create_property(own,"/desktop/wm/71/ready","State",
		   IPCBUS_PROP_READONLY,word,NULL,NULL)<0)_exit(1);
		if(write(made[1],&byte,1)!=1)_exit(2);
		/* It holds the object until told to let go. */
		(void)read(release[0],&byte,1);
		_exit(0);
	}
	check(child>0&&read(made[0],&byte,1)==1,"the manager process publishes its ready object");
	if(child<=0)goto out;
	mine=ipcbus_create_property(bus,"/desktop/wm/70/ready","State",IPCBUS_PROP_READONLY,
		word,NULL,NULL);
	check(mine>=0,"another process publishes an object at another manager's path");
	check(desktop_session_wm_ready_on_bus(bus,"/desktop/wm/71",child),
		"an object the manager's own process made is its word");
	check(!desktop_session_wm_ready_on_bus(bus,"/desktop/wm/71",getpid()),
		"it is nobody else's word, though it is listed there");
	check(!desktop_session_wm_ready_on_bus(bus,"/desktop/wm/70",child),
		"an object some other process made at the path is not the manager's word");
	check(desktop_session_wm_ready_on_bus(bus,"/desktop/wm/70",getpid()),
		"and is its maker's, as the listing says");
	check(!desktop_session_wm_ready_on_bus(bus,"/desktop/wm/72",child),
		"no object at a path is no word");
out:
	if(release[1]>=0)(void)write(release[1],&byte,1);
	if(child>0)(void)waitpid(child,NULL,0);
	for(unsigned index=0;index<2;index++){
		if(made[index]>=0)close(made[index]);
		if(release[index]>=0)close(release[index]);
	}
	if(bus>=0)ipcbus_destroy(bus);
	if(word)ipcbus_value_free(word);
}

/*
 * Whether the unit file of unit sets env to a comma separated list that
 * names listed: the one place a unit's name and the list that admits it are
 * written down apart.
 */
static bool unit_file_lists(const char*unit,const char*env,const char*listed){
	static const char*const prefixes[]={
		"/kifs/etc/esysmgr/units/","/etc/esysmgr/units/","/usr/lib/esysmgr/units/",
	};
	static char text[8192];
	char path[160];
	size_t length=0,key=strlen(env),want=strlen(listed);
	const char*line=text;
	FILE*file=NULL;
	for(size_t index=0;index<sizeof(prefixes)/sizeof(prefixes[0])&&!file;index++){
		if(snprintf(path,sizeof(path),"%s%s.yaml",prefixes[index],unit)<(int)sizeof(path))
			file=fopen(path,"r");
	}
	if(!file)return false;
	length=fread(text,1,sizeof(text)-1,file);
	fclose(file);
	text[length]=0;
	while(line){
		const char*value=line+strspn(line," \t");
		if(!strncmp(value,env,key)&&value[key]==':'){
			value+=key+1;
			value+=strspn(value," \t");
			while(*value&&*value!='\n'){
				size_t span=strcspn(value,",\n"),end=span;
				while(end&&(value[end-1]==' '||value[end-1]=='\t'||value[end-1]=='\r'))end--;
				if(end==want&&!memcmp(value,listed,want))return true;
				value+=span;
				if(*value==',')value+=1+strspn(value+1," \t");
			}
			return false;
		}
		line=strchr(line,'\n');
		if(line)line++;
	}
	return false;
}

/*
 * The shell the session starts is a service of one unit, and the manager
 * admits that unit by the list its own unit file declares: if either name
 * moves without the other, the shell's input is refused without a sound.
 */
static void test_wm_input_callers_unit_files(void){
	check(unit_file_lists("desktop-session",WM_INPUT_CALLERS_ENV,DESKTOP_SESSION_SHELL_UNIT),
		"the session's unit file lists the unit its shell runs as");
	check(unit_file_lists("handheld-shell-smoke-wm",WM_INPUT_CALLERS_ENV,DESKTOP_SESSION_SHELL_UNIT)&&
		unit_file_lists("handheld-shell-smoke-wm",WM_INPUT_CALLERS_ENV,"handheld-shell-smoke-desktop")&&
		unit_file_lists("handheld-shell-smoke-wm",WM_INPUT_CALLERS_ENV,"handheld-shell-smoke-mobile"),
		"the smoke manager's unit file lists the units of the shells it serves");
	check(!unit_file_lists("desktop-session",WM_INPUT_CALLERS_ENV,"desktop")&&
		!unit_file_lists("desktop-session",WM_INPUT_CALLERS_ENV,"confd"),
		"and a name that is only part of one, or another unit's, is not listed");
}

static void test_spawn_identity(void){
	char*forged[]={(char*)"/bin/assistive",NULL};
	mock_reset();
	check(mock_spawn(&mock,"/bin/desktopd",forged,
		DESKTOP_SESSION_SERVICE_SHELL)>0&&
		!mock.role_requests[0],
		"a forged assistive argv never grants a non-assistive service role");
	mock_reset();
	check(mock_spawn(&mock,"/bin/desktopd",forged,
		DESKTOP_SESSION_SERVICE_ASSISTIVE)>0&&mock.role_requests[0],
		"the trusted assistive service id requests the accessibility role");
}

static void test_bootmenu_resources(void){
	char path[]="/tmp/desktop-session-menu-XXXXXX";
	int descriptor=mkstemp(path);
	check(descriptor>=0,"create readable boot menu app fixture");
	if(descriptor<0)return;
	close(descriptor);
	reset_options(&options);
	options.bootmenu=true;
	desktop_session_check_bootmenu(&options,path);
	check(options.bootmenu,"a readable boot menu app preserves menu startup");
	check(!unlink(path),"remove boot menu app fixture");
	desktop_session_check_bootmenu(&options,path);
	check(!options.bootmenu,"a missing boot menu app selects the desktop");
	desktop_session_check_bootmenu(&options,path);
	check(!options.bootmenu,"the missing app is handled only once");
	options.no_images=true,options.no_notifications=true,options.no_assistive=true;
	check(!add_fixture_display(&options,"0",0),"allocate fallback display");
	mock_reset();
	check(!desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)&&
		!desktop_session_start(&session)&&mock.spawn_count==2&&
		!strcmp(mock.arguments[0][0],"/bin/window-manager")&&
		!strcmp(mock.arguments[1][0],"/bin/desktop-shell"),
		"missing boot menu resources start the manager and shell immediately");
	stop_session();
}

static void test_bootmenu(void){
	char*argv[]={(char*)"desktop-session",(char*)"--display","0",(char*)"--bootmenu",NULL};
	pid_t menu;
	reset_options(&options);
	check(desktop_session_options_parse(4,argv,&options)==0&&options.bootmenu,"--bootmenu asks for the boot menu");
	reset_options(&options);
	options.bootmenu=true,options.no_notifications=true,options.no_assistive=true;
	check(add_fixture_display(&options,"0",0)==0&&add_fixture_display(&options,"1",1)==0,
		"boot menu fixture allocates its displays");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==3&&
		!strcmp(mock.paths[0],"/bin/desktopd")&&
		!strcmp(mock.paths[1],"/bin/bootmenu")&&mock.argument_counts[1]==4&&
		!strcmp(mock.arguments[1][1],"--startup")&&!strcmp(mock.arguments[1][3],"0")&&
		!strcmp(mock.paths[2],"/bin/desktopd"),
		"the boot menu starts on the first display and the shells wait");
	menu=mock.children[1].pid;
	mock.now+=10000U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==3,"the shells keep waiting while the menu runs");
	mark_exit(menu,1);
	check(desktop_session_step(&session)==0&&mock.spawn_count==5&&
		!strcmp(mock.paths[3],"/bin/desktopd")&&!strcmp(mock.paths[4],"/bin/desktopd"),
		"the shells start once the menu exits, whatever its status");
	mock.now+=10000U;
	check(desktop_session_step(&session)==0&&mock.spawn_count==5&&!session.stopping,
		"the boot menu is not restarted");
	stop_session();
	reset_options(&options);
	options.bootmenu=true,options.no_notifications=true,options.no_assistive=true;
	strcpy(options.bootmenu_default,"windows:sda7");
	strcpy(options.bootmenu_timeout,"7");
	check(add_fixture_display(&options,"0",0)==0&&add_fixture_display(&options,"1",1)==0,
		"configured boot menu fixture allocates its displays");
	mock_reset();
	check(desktop_session_init(&session,&options,&mock_process,&mock_clock,&mock)==0&&
		desktop_session_start(&session)==0&&mock.spawn_count==3&&
		mock.argument_counts[1]==8&&
		!strcmp(mock.arguments[1][4],"--default")&&
		!strcmp(mock.arguments[1][5],"windows:sda7")&&
		!strcmp(mock.arguments[1][6],"--timeout")&&
		!strcmp(mock.arguments[1][7],"7"),
		"the startup menu receives its configured default and timeout");
	stop_session();
}

static void test_restart_limit(void){
	desktop_session_service*shell;
	pid_t shell_pid;
	check(start_session(false,true,true)==0,"overflow fixture starts shells");
	shell=&session.services[1];
	mock.now=UINT64_MAX-50U;
	mark_exit(mock.children[1].pid,1);
	check(desktop_session_step(&session)==0&&shell->next_restart==UINT64_MAX,
		"restart deadline saturates at the monotonic clock limit");
	stop_session();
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
	stop_session();
}

static void test_signals_and_once(void){
	check(start_session(false,true,true)==0,"process-group cleanup fixture starts services");
	mock.children[1].descendants=true;
	mark_exit(mock.children[1].pid,1);
	check(desktop_session_step(&session)==0&&mock.signal_count==1&&
		mock.signals[0]==SIGKILL&&mock.signal_pids[0]==mock.children[1].pid&&
		!mock.children[1].descendants,
		"reaping a service leader kills descendants left in its process group");
	stop_session();
	check(start_session(false,false,false)==0,"signal fixture starts services");
	desktop_session_request_stop(&session,SIGHUP);
	check(session.stopping&&mock.signal_count==7&&mock.signals[0]==SIGHUP&&
		mock.signals[6]==SIGHUP&&mock.signal_pids[0]==mock.children[0].pid&&
		mock.signal_pids[6]==mock.children[6].pid,
		"shutdown signals every service group through its leader");
	check(stop_session()==0&&mock.signal_count==14&&
		mock.signals[7]==SIGKILL&&mock.signals[13]==SIGKILL,
		"shutdown kills and reaps every remaining child deterministically");
	check(mock.now==DESKTOP_SESSION_STOP_GRACE_MS,
		"shutdown allows a bounded grace period before SIGKILL");
	check(start_session(false,false,false)==0,"graceful shutdown fixture starts services");
	mock.terminate_on_term=true;
	desktop_session_request_stop(&session,SIGTERM);
	check(stop_session()==0&&mock.signal_count==7,
		"children exiting on SIGTERM are reaped without SIGKILL");
	check(start_session(true,true,true)==0,"once fixture starts shell");
	mock.children[3].reaped=true;
	session.services[3].pid=0;
	session.services[3].running=false;
	session.services[3].restart_count=1;
	session.services[3].next_restart=DESKTOP_SESSION_RESTART_BASE_MS;
	mark_exit(mock.children[1].pid,7);
	check(desktop_session_step(&session)==0&&!session.stopping&&session.result==7&&
		mock.spawn_count==4,"once mode waits for a pending output shell");
	mock.now=session.services[3].next_restart;
	check(desktop_session_step(&session)==0&&!session.stopping&&
		session.services[3].running&&mock.spawn_count==5,
		"once mode starts a pending output shell at its restart deadline");
	mark_exit(session.services[3].pid,0);
	check(desktop_session_step(&session)==0&&session.stopping&&session.result==7&&
		mock.spawn_count==5,"once mode stops after the final display shell exits");
	check(stop_session()==7,"once mode preserves shell exit status");
}

static void test_window_validation_fail_closed(void){
	check(start_session(false,true,true)==0,"validation fixture starts a desktop session");
	session.window_validation_backend=false;
	errno=0;
	check(desktop_session_validate_window(&session,0,1,100)<0&&errno==ENOTSUP,
		"window registration fails closed when the validated window backend is absent");
	stop_session();
}

static void test_delegated_channel_loss(void){
	check(start_session(false,true,true)==0,"delegated channel-loss fixture starts services");
	if(session.service_count>=2){
		session.services[0].delegated=true;
		session.services[0].handle=101;
		session.services[1].delegated=true;
		session.services[1].handle=102;
	}
	check(!desktop_session_delegated_lost(&session)&&session.stopping&&session.result&&
		!session.services[0].running&&!session.services[0].enabled&&session.services[0].failed&&
		!session.services[1].running&&!session.services[1].enabled&&session.services[1].failed,
		"a lost delegated event stream fails closed and forgets delegated children");
	stop_session();
}

int main(void){
	test_options();
	failures+=desktop_session_output_selftest();
	failures+=desktop_session_multimon_selftest();
	test_argv_and_optional_service();
	test_display_modes();
	test_shell_settings_arguments();
	test_transport_routes();
	test_launch_methods_swap();
	test_authorize_retry();
	test_late_display();
	test_output_removal();
	test_output_relayout();
	test_output_rotation_relayout();
	test_image_daemon();
	test_window_manager_gate();
	test_wm_ready_on_real_bus();
	test_wm_input_callers_unit_files();
	test_spawn_identity();
	test_bootmenu();
	test_bootmenu_resources();
	test_restart_limit();
	test_signals_and_once();
	test_window_validation_fail_closed();
	test_delegated_channel_loss();
	desktop_session_destroy(&session);
	desktop_session_options_destroy(&options);
	if(failures){
		printf("desktop-session selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-session selftest: all checks passed");
	return 0;
}
