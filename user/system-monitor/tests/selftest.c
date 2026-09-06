/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../system-monitor-private.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>

#define MOCK_WINDOW_FD 81
#define MOCK_WIDTH 800U
#define MOCK_HEIGHT 600U
#define MOCK_PROCESS_CAPACITY 640U

typedef struct system_monitor_mock_backend system_monitor_mock_backend;
typedef struct system_monitor_mock_window system_monitor_mock_window;

struct system_monitor_mock_backend{
	system_monitor_snapshot samples[3];
	system_monitor_identity identity;
	size_t sample_count;
	size_t sample_index;
	uint64_t now_ms;
	pid_t signalled_pid;
	int signal_number;
	unsigned signals;
	int identity_error;
};

struct system_monitor_mock_window{
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	uint8_t pixels[MOCK_WIDTH*MOCK_HEIGHT*4];
	unsigned opens;
	unsigned closes;
	unsigned titles;
	unsigned creates;
	unsigned destroys;
	unsigned maps;
	unsigned unmaps;
	unsigned damages;
	unsigned presents;
	int damage_error;
	bool title_before_create;
};

static unsigned failures;
static system_monitor_mock_backend backend;
static system_monitor_process backend_processes[3][MOCK_PROCESS_CAPACITY];
static system_monitor_mock_window window_mock;
static system_monitor_app app;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static system_monitor_process mock_process(
	pid_t pid,pid_t ppid,const char*name,uint64_t start,
	uint64_t runtime,uint64_t rss,char state
){
	system_monitor_process process={
		.identity={.pid=pid,.start_ticks=start,.runtime_ticks=runtime},
		.ppid=ppid,
		.state=state,
		.rss_kib=rss,
	};
	strlcpy(process.identity.name,name,sizeof(process.identity.name));
	strlcpy(process.command,name,sizeof(process.command));
	return process;
}

static void mock_backend_reset(void){
	memset(&backend,0,sizeof(backend));
	for(size_t index=0;index<ARRAY_SIZE(backend.samples);index++){
		backend.samples[index].processes=backend_processes[index];
		backend.samples[index].process_capacity=MOCK_PROCESS_CAPACITY;
	}
	backend.sample_count=2,backend.now_ms=1000;
	backend.samples[0].captured_ms=1000;
	backend.samples[0].uptime_ms=60000;
	backend.samples[0].memory_total_kib=1000;
	backend.samples[0].memory_available_kib=600;
	backend.samples[0].cpu_total_ticks=1000;
	backend.samples[0].cpu_busy_ticks=400;
	backend.samples[0].self_pid=99;
	backend.samples[0].cpu_count=2;
	backend.samples[0].runnable=2;
	backend.samples[0].cpu_ticks_valid=true;
	backend.samples[0].process_count=3;
	backend.samples[0].processes[0]=mock_process(1,0,"init",1,20,100,'S');
	backend.samples[0].processes[1]=mock_process(10,1,"alpha",10,100,200,'R');
	backend.samples[0].processes[2]=mock_process(20,1,"beta",20,200,300,'R');
	{
		system_monitor_process*processes=backend.samples[1].processes;
		size_t capacity=backend.samples[1].process_capacity;
		backend.samples[1]=backend.samples[0];
		backend.samples[1].processes=processes;
		backend.samples[1].process_capacity=capacity;
		memcpy(processes,backend.samples[0].processes,
			backend.samples[0].process_count*sizeof(processes[0]));
	}
	backend.samples[1].captured_ms=2000;
	backend.samples[1].cpu_total_ticks=1100;
	backend.samples[1].cpu_busy_ticks=450;
	backend.samples[1].memory_available_kib=500;
	backend.samples[1].processes[1].identity.runtime_ticks=105;
	backend.samples[1].processes[2].identity.runtime_ticks=240;
	backend.identity=backend.samples[1].processes[2].identity;
}

static void mock_backend_fill_processes(size_t count){
	char name[SYSTEM_MONITOR_NAME_MAX];
	mock_backend_reset();
	if(count>MOCK_PROCESS_CAPACITY)count=MOCK_PROCESS_CAPACITY;
	for(size_t sample=0;sample<2;sample++){
		backend.samples[sample].process_count=count;
		for(size_t index=0;index<count;index++){
			(void)snprintf(name,sizeof(name),"process-%zu",index);
			backend.samples[sample].processes[index]=mock_process(
				(pid_t)(10+index),1,name,100+index,
				(index+1U)*(sample+1U),64U*(index+1U),'R'
			);
		}
	}
	backend.identity=backend.samples[1].processes[0].identity;
}

static void mock_backend_add_stable_sample(void){
	system_monitor_process*processes=backend.samples[2].processes;
	size_t capacity=backend.samples[2].process_capacity;
	backend.samples[1].memory_available_kib=50U*1024U;
	backend.samples[1].load_milli[0]=1234;
	backend.samples[1].load_milli[1]=2345;
	backend.samples[1].load_milli[2]=3456;
	backend.samples[1].load_valid=true;
	backend.samples[2]=backend.samples[1];
	backend.samples[2].processes=processes;
	backend.samples[2].process_capacity=capacity;
	memcpy(processes,backend.samples[1].processes,
		backend.samples[1].process_count*sizeof(processes[0]));
	backend.samples[2].captured_ms=3000;
	backend.samples[2].cpu_total_ticks=1200;
	backend.samples[2].cpu_busy_ticks=500;
	backend.samples[2].memory_available_kib++;
	backend.samples[2].load_milli[0]++;
	backend.samples[2].load_milli[1]++;
	backend.samples[2].load_milli[2]++;
	backend.samples[2].processes[1].identity.runtime_ticks=110;
	backend.samples[2].processes[2].identity.runtime_ticks=280;
	backend.sample_count=3;
}

static int mock_snapshot(void*opaque,system_monitor_snapshot*snapshot){
	system_monitor_mock_backend*state=opaque;
	if(state->sample_index>=state->sample_count){errno=EIO;return -1;}
	if(system_monitor_snapshot_copy(
		snapshot,&state->samples[state->sample_index++]
	)<0)return -1;
	state->now_ms=snapshot->captured_ms;
	return 0;
}

static int mock_identity(
	void*opaque,pid_t pid,system_monitor_identity*identity
){
	system_monitor_mock_backend*state=opaque;
	if(state->identity_error){errno=state->identity_error;return -1;}
	if(pid!=state->identity.pid){errno=ESRCH;return -1;}
	*identity=state->identity;
	return 0;
}

static int mock_signal(void*opaque,pid_t pid,int signal_number){
	system_monitor_mock_backend*state=opaque;
	state->signalled_pid=pid,state->signal_number=signal_number,state->signals++;
	return 0;
}

static int mock_now(void*opaque,uint64_t*milliseconds){
	system_monitor_mock_backend*state=opaque;
	*milliseconds=state->now_ms;
	return 0;
}

static const system_monitor_backend_ops mock_backend_ops={
	.snapshot=mock_snapshot,
	.identity=mock_identity,
	.send_signal=mock_signal,
	.now_ms=mock_now,
};

static void test_model_refresh_and_view(void){
	static system_monitor_model model;
	const system_monitor_process*selected;
	char long_filter[257];
	mock_backend_reset();
	check(system_monitor_model_init(
		&model,&mock_backend_ops,&backend,1000
	)==0,"model initializes with an injectable backend");
	check(system_monitor_model_refresh(&model,true)==1&&model.view_count==3,
		"first snapshot creates a process view");
	check(system_monitor_model_refresh(&model,true)==1&&
		model.cpu_basis_points==5000,"CPU utilization uses snapshot deltas");
	selected=system_monitor_model_selected(&model);
	check(selected&&selected->identity.pid==20&&selected->cpu_basis_points==8000,
		"default CPU sort puts the busiest process first");
	check(system_monitor_model_set_filter(&model,"ALP")==1&&model.view_count==1&&
		system_monitor_model_selected(&model)->identity.pid==10,
		"filtering is case insensitive and preserves a usable selection");
	memset(long_filter,'x',sizeof(long_filter)-1U),long_filter[sizeof(long_filter)-1U]=0;
	check(system_monitor_model_set_filter(&model,long_filter)==1&&
		model.filter_length==sizeof(long_filter)-1U&&
		model.filter_capacity>=sizeof(long_filter)&&!strcmp(model.filter,long_filter)&&
		!model.view_count,
		"process filtering retains input beyond the former fixed storage bound");
	errno=0;
	check(system_monitor_model_append_filter(&model,'\n')<0&&errno==EILSEQ&&
		model.filter_length==sizeof(long_filter)-1U&&!strcmp(model.filter,long_filter),
		"invalid keyboard filter input preserves the complete installed value");
	check(system_monitor_model_set_filter(&model,"")==1&&model.view_count==3,
		"clearing the filter restores all processes");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
		system_monitor_model_selected(&model)->identity.pid==20,
		"sorting preserves the selected process identity");
	check(system_monitor_model_set_visible_rows(&model,1)==1&&
		system_monitor_model_select(&model,0)==1&&
		system_monitor_model_select(&model,2)==1&&model.first_visible==2,
		"selection movement reveals rows through the bounded viewport");
	check(system_monitor_model_toggle_pause(&model)==1&&model.paused&&
		system_monitor_model_refresh(&model,false)==0,
		"pause suppresses automatic refresh without discarding data");
	model.paused=false,backend.now_ms=3000;
	errno=0;
	check(system_monitor_model_refresh(&model,false)<0&&errno==EIO&&
		model.valid&&model.refresh_generation==2&&model.snapshot.captured_ms==2000&&
		model.next_refresh_ms==4000&&strstr(model.error,"snapshot failed"),
		"snapshot failure preserves data and schedules a bounded retry");
	system_monitor_model_destroy(&model);
	check(!model.snapshot.processes&&!model.pending.processes&&!model.history&&!model.view&&
		!model.filter&&!model.filter_length&&!model.filter_capacity,
		"model destruction releases process and filter storage");
}

static void test_dynamic_process_storage(void){
	static system_monitor_model model;
	mock_backend_fill_processes(MOCK_PROCESS_CAPACITY);
	check(system_monitor_model_init(
		&model,&mock_backend_ops,&backend,1000
	)==0&&system_monitor_model_refresh(&model,true)==1&&
		model.snapshot.process_count==MOCK_PROCESS_CAPACITY&&
		model.view_count==MOCK_PROCESS_CAPACITY&&
		model.history_count==MOCK_PROCESS_CAPACITY&&
		model.snapshot.process_capacity>=MOCK_PROCESS_CAPACITY&&
		model.view_capacity>=MOCK_PROCESS_CAPACITY&&
		model.history_capacity>=MOCK_PROCESS_CAPACITY,
		"process snapshots, history, and views grow beyond the former 512-entry limit");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
		model.snapshot.processes[model.view[0]].identity.pid==10&&
		model.snapshot.processes[model.view[MOCK_PROCESS_CAPACITY-1U]].identity.pid==649,
		"large dynamic process views remain completely sortable");
	system_monitor_model_destroy(&model);
}

static void test_signal_confirmation(void){
	static system_monitor_model model;
	mock_backend_reset();
	check(system_monitor_model_init(
		&model,&mock_backend_ops,&backend,1000
	)==0&&system_monitor_model_refresh(&model,true)==1,
		"signal model has a snapshot");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
		system_monitor_model_select(&model,0)==1,
		"PID sort exposes protected init first");
	errno=0;
	check(system_monitor_model_request_signal(
		&model,SYSTEM_MONITOR_CONFIRM_KILL
	)<0&&errno==EPERM,"PID 1 cannot enter signal confirmation");
	check(system_monitor_model_select(&model,2)==1&&
		system_monitor_model_request_signal(
			&model,SYSTEM_MONITOR_CONFIRM_KILL
	)==1,"KILL requires an explicit confirmation state");
	backend.identity.start_ticks++;
	errno=0;
	check(system_monitor_model_confirm_signal(&model)<0&&errno==EAGAIN&&
		backend.signals==0,"PID reuse cancels rather than signalling a new process");
	backend.identity.start_ticks--;
	check(system_monitor_model_request_signal(
		&model,SYSTEM_MONITOR_CONFIRM_TERM
	)==1&&system_monitor_model_confirm_signal(&model)==1&&
		backend.signalled_pid==20&&backend.signal_number==SIGTERM,
		"confirmed TERM revalidates identity and reaches the backend once");
	system_monitor_model_destroy(&model);
}

static void test_confirmation_refresh_lifecycle(void){
	static system_monitor_model model;
	mock_backend_reset();
	backend.samples[1].process_count=2;
	check(system_monitor_model_init(
		&model,&mock_backend_ops,&backend,1000
	)==0&&system_monitor_model_refresh(&model,true)==1,
		"confirmation lifecycle has an initial snapshot");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
		system_monitor_model_select(&model,2)>=0&&
		system_monitor_model_request_signal(
			&model,SYSTEM_MONITOR_CONFIRM_TERM
	)==1,"confirmation tracks the selected process identity");
	check(system_monitor_model_refresh(&model,true)==1&&
		model.confirmation==SYSTEM_MONITOR_CONFIRM_NONE&&backend.signals==0,
		"refresh clears confirmation when its process disappears");
	system_monitor_model_destroy(&model);
}

static void mock_window_reset(void){
	memset(&window_mock,0,sizeof(window_mock));
	window_mock.caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
			WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|
			WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
		.output_index=0,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
		.width=MOCK_WIDTH,
		.height=MOCK_HEIGHT,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
	};
}

static int mock_window_open(void*opaque,const char*path,int flags){
	system_monitor_mock_window*state=opaque;
	if(strcmp(path,"/dev/window0")||(flags&(O_RDWR|O_CLOEXEC))!=(O_RDWR|O_CLOEXEC)){
		errno=EINVAL;
		return -1;
	}
	state->opens++;
	return MOCK_WINDOW_FD;
}

static int mock_window_close(void*opaque,int fd){
	system_monitor_mock_window*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	state->closes++;
	return 0;
}

static int mock_window_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	system_monitor_mock_window*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:*(struct window_ioctl_caps*)value=state->caps;return 0;
	case WINDOW_IOC_SET_TITLE:
		state->titles++;
		state->title_before_create=state->creates==0&&
			!strcmp(((struct window_ioctl_title*)value)->title,"System Monitor");
		return 0;
	case WINDOW_IOC_CREATE:{
		struct window_ioctl_create*request=value;
		request->id=31,state->creates++;
		state->info=(struct window_ioctl_info){
			.version=WINDOW_ABI_VERSION,
			.id=request->id,
			.width=request->width,
			.height=request->height,
			.format=request->format,
			.stride=(uint64_t)request->width*4,
			.buffer_size=(uint64_t)request->width*request->height*4,
			.map_size=(uint64_t)request->width*request->height*4,
		};
		return 0;
	}
	case WINDOW_IOC_GET_INFO:*(struct window_ioctl_info*)value=state->info;return 0;
	case WINDOW_IOC_DAMAGE:
		state->damages++;
		if(state->damage_error){
			errno=state->damage_error;
			state->damage_error=0;
			return -1;
		}
		return 0;
	case WINDOW_IOC_PRESENT:state->presents++;return 0;
	case WINDOW_IOC_DESTROY:state->destroys++;return 0;
	default:errno=ENOTTY;return -1;
	}
}

static void*mock_window_map(void*opaque,int fd,size_t length){
	system_monitor_mock_window*state=opaque;
	if(fd!=MOCK_WINDOW_FD||length>sizeof(state->pixels)){errno=ENOMEM;return MAP_FAILED;}
	state->maps++;
	return state->pixels;
}

static int mock_window_unmap(void*opaque,void*address,size_t length){
	system_monitor_mock_window*state=opaque;
	(void)length;
	if(address!=state->pixels){errno=EINVAL;return -1;}
	state->unmaps++;
	return 0;
}

static ssize_t mock_window_read(
	void*opaque,int fd,void*buffer,size_t length
){
	(void)opaque,(void)buffer,(void)length;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	errno=EAGAIN;
	return -1;
}

static int mock_window_wait(void*opaque,int fd,int timeout_ms){
	(void)opaque,(void)timeout_ms;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	return 0;
}

static const gui_window_client_ops mock_window_ops={
	.open=mock_window_open,
	.close=mock_window_close,
	.ioctl=mock_window_ioctl,
	.map=mock_window_map,
	.unmap=mock_window_unmap,
	.read=mock_window_read,
	.wait=mock_window_wait,
};

static void test_output_indices(void){
	system_monitor_config config={
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.interval_ms=1000,
		.output=WINDOW_OUTPUT_INDEX_MAX,
	};

	mock_backend_reset();
	memset(&app,0,sizeof(app));
	check(
		system_monitor_app_init(&app,&config)==0&&app.output==WINDOW_OUTPUT_INDEX_MAX,
		"application accepts the maximum usable output index"
	);
	check(system_monitor_app_destroy(&app)==0,"unopen application destroys after output validation");
	config.output=UINT32_MAX;
	errno=0;
	check(
		system_monitor_app_init(&app,&config)<0&&errno==EINVAL,
		"application rejects the reserved output index sentinel"
	);
}

static void test_layout_and_directed_input(void){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.window_id=31,
		.input={.input_type=EV_KEY,.input_code=KEY_P,.input_value=1},
	};
	const gui_accessibility_node*summary;
	const gui_accessibility_node*process;
	mock_backend_fill_processes(MOCK_PROCESS_CAPACITY),mock_window_reset();
	memset(&app,0,sizeof(app));
	check(system_monitor_app_init(&app,&(system_monitor_config){
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.interval_ms=1000,
	})==0&&system_monitor_app_open(&app)==0,
		"application opens through injected window and proc backends");
	check(window_mock.title_before_create&&window_mock.creates==1&&
		window_mock.presents==1,"window title is set before create and first frame is presented");
	check(system_monitor_accessibility_build(
		&app.accessibility,&app
	)==0&&app.model.view_count==MOCK_PROCESS_CAPACITY&&
		app.accessibility.tree.count>=18&&
		app.accessibility.tree.count<=WINDOW_ACCESSIBILITY_NODE_MAX,
		"accessibility publishes a bounded viewport for a large process model");
	summary=gui_accessibility_find(
		&app.accessibility.tree,SYSTEM_MONITOR_ACCESSIBILITY_SUMMARY_ID
	);
	process=gui_accessibility_find(
		&app.accessibility.tree,SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE
	);
	check(summary&&summary->value&&strstr(summary->value,"processes")&&
		process&&process->role==GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
		"summary and process nodes expose live monitor data");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	check(system_monitor_handle_event(&app,&event)==1&&
		app.accessibility.focused_id==SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE,
		"accessibility focus selects a process row");
	check(system_monitor_layout_compute(
		&app.layout,360,640,&app.theme
	)==0&&app.layout.narrow&&app.layout.pause_button.width>0,
		"narrow layout keeps touch-accessible actions");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.window_id=31,
		.input={.input_type=EV_KEY,.input_code=KEY_P,.input_value=1},
	};
	check(system_monitor_handle_event(&app,&event)==0&&!app.model.paused,
		"undirected keyboard events are ignored");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
	check(system_monitor_handle_event(&app,&event)==0&&app.model.focused,
		"undirected focus events cannot change application focus");
	event.flags=WINDOW_EVENT_HAS_TARGET;
	check(system_monitor_handle_event(&app,&event)==1&&!app.model.focused,
		"directed focus loss resets application input state");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	check(system_monitor_handle_event(&app,&event)==1&&app.model.focused,
		"directed focus gain restores keyboard input");
	event.type=WINDOW_EVENT_KEYBOARD_KEY;
	check(system_monitor_handle_event(&app,&event)==1&&app.model.paused,
		"directed keyboard input reaches the focused model");
	check(system_monitor_app_destroy(&app)==0&&window_mock.destroys==1&&
		window_mock.closes==1,"application closes its window lifecycle exactly once");
}

static void test_input_method_lifecycle(void){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=31,
		.input={.input_type=EV_KEY,.input_code=KEY_SLASH,.input_value=1},
	};
	const gui_accessibility_node*filter;
	bool typed=true;
	mock_backend_reset(),mock_window_reset();
	memset(&app,0,sizeof(app));
	check(system_monitor_app_init(&app,&(system_monitor_config){
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.interval_ms=1000,
	})==0&&system_monitor_app_open(&app)==0,
		"input-method fixture opens through injected backends");
	check(!system_monitor_input_wants_ime(&app),
		"a focused monitor without filter editing does not request the input method");
	check(system_monitor_handle_event(&app,&event)==1&&app.filter_editing&&
		system_monitor_input_wants_ime(&app),
		"directed slash editing requests the input method");
	event.input.input_code=KEY_A;
	for(size_t index=0;index<96;index++)
		if(system_monitor_handle_event(&app,&event)!=1)typed=false;
	check(typed&&app.model.filter_length==96&&app.model.filter_capacity>=97&&
		strlen(app.model.filter)==96,
		"keyboard editing grows the process filter beyond its former limit");
	check(system_monitor_render(&app)==0,
		"a dynamically grown process filter renders without truncation storage");
	check(system_monitor_accessibility_build(&app.accessibility,&app)==0,
		"accessibility rebuilds after the process filter grows");
	filter=gui_accessibility_find(
		&app.accessibility.tree,SYSTEM_MONITOR_ACCESSIBILITY_FILTER_ID
	);
	check(filter&&filter->value!=app.model.filter&&filter->value_length==96&&
		!strcmp(filter->value,app.model.filter),
		"accessibility publishes the complete dynamically grown process filter");
	event.input.input_code=KEY_BACKSPACE;
	check(system_monitor_handle_event(&app,&event)==1&&app.model.filter_length==95,
		"keyboard backspace edits a dynamically grown process filter");
	check(system_monitor_model_set_filter(&app.model,"")==1,
		"keyboard filter fixture restores the complete process view");
	event.input.input_code=KEY_SLASH;
	check(system_monitor_model_request_signal(
		&app.model,SYSTEM_MONITOR_CONFIRM_TERM
	)==1&&!system_monitor_input_wants_ime(&app),
		"signal confirmation suppresses filter input without discarding its state");
	check(system_monitor_model_cancel_signal(&app.model)==1&&
		system_monitor_input_wants_ime(&app),
		"closing confirmation restores the active filter input request");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
	check(system_monitor_handle_event(&app,&event)==1&&!app.filter_editing&&
		!system_monitor_input_wants_ime(&app),
		"focus loss ends filter editing and hides the input method");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	check(system_monitor_handle_event(&app,&event)==1,
		"focus returns before another filter-editing session");
	event.type=WINDOW_EVENT_KEYBOARD_KEY;
	check(system_monitor_handle_event(&app,&event)==1&&
		system_monitor_input_wants_ime(&app),
		"filter editing can request the input method again after focus returns");
	event.type=WINDOW_EVENT_DESTROYED;
	check(system_monitor_handle_event(&app,&event)==0&&!app.running&&
		!app.window_alive&&!system_monitor_input_wants_ime(&app),
		"window destruction clears an outstanding input method request");
	check(system_monitor_app_destroy(&app)==0,
		"input-method fixture closes its application lifecycle");
}

static void test_external_resize_recovery(void){
	unsigned presents;
	mock_backend_reset(),mock_window_reset();
	memset(&app,0,sizeof(app));
	check(system_monitor_app_init(&app,&(system_monitor_config){
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.interval_ms=1000,
	})==0&&system_monitor_app_open(&app)==0,
		"external-resize fixture opens and presents its initial frame");
	presents=window_mock.presents;
	window_mock.info.height=500;
	window_mock.info.buffer_size=window_mock.info.stride*window_mock.info.height;
	window_mock.info.map_size=window_mock.info.buffer_size;
	window_mock.info.generation++;
	window_mock.damage_error=EINVAL;
	app.model.dirty=true;
	check(system_monitor_render(&app)==0&&app.running&&app.model.dirty&&
		app.window.mapping_stale&&window_mock.presents==presents,
		"damage detects a manager resize and retains the pending frame");
	check(system_monitor_app_step(&app,0)==1&&app.running&&
		!app.window.mapping_stale&&!app.model.dirty&&app.canvas.height==500&&
		window_mock.maps==2&&window_mock.unmaps==1&&
		window_mock.presents==presents+1,
		"the next step remaps and presents without waiting for a configure event");
	check(system_monitor_app_destroy(&app)==0,
		"external-resize fixture releases its window resources");
}

static void test_unchanged_refresh_skips_presentation(void){
	unsigned damages,presents;
	mock_backend_reset(),mock_backend_add_stable_sample(),mock_window_reset();
	memset(&app,0,sizeof(app));
	check(system_monitor_app_init(&app,&(system_monitor_config){
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.interval_ms=1000,
	})==0&&system_monitor_app_open(&app)==0,
		"incremental-render fixture opens and presents its initial frame");
	backend.now_ms=2000;
	check(system_monitor_app_step(&app,0)==1&&window_mock.presents==2,
		"a changed monitor snapshot presents an updated frame");
	damages=window_mock.damages,presents=window_mock.presents;
	backend.now_ms=3000;
	check(system_monitor_app_step(&app,0)==1&&
		window_mock.damages==damages&&window_mock.presents==presents,
		"an unchanged visible snapshot avoids redundant damage and presentation");
	check(system_monitor_app_destroy(&app)==0,
		"incremental-render fixture releases its render cache and window");
}

static struct window_event touch_event(
	uint32_t type,int64_t x,int64_t y,uint32_t slot
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=31,
		.input={
			.local_x=x,
			.local_y=y,
			.slot=slot,
			.input_type=EV_ABS,
			.input_code=BTN_TOUCH,
			.input_value=type==WINDOW_EVENT_TOUCH_DOWN,
		},
	};
}

static void test_touch_scrolling(void){
	struct window_event event;
	int64_t x,y;
	size_t selected,first;
	mock_backend_fill_processes(24),mock_window_reset();
	memset(&app,0,sizeof(app));
	check(system_monitor_app_init(&app,&(system_monitor_config){
		.backend=&mock_backend_ops,
		.backend_opaque=&backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.interval_ms=1000,
	})==0&&system_monitor_app_open(&app)==0&&
		app.model.view_count>app.model.visible_rows,
		"touch fixture opens a process list larger than its viewport");
	(void)system_monitor_model_select(&app.model,0);
	x=(int64_t)app.layout.table_body.x+8;
	y=(int64_t)app.layout.table_body.y+app.layout.row_height*2U+
		app.layout.row_height/2U;
	event=touch_event(WINDOW_EVENT_TOUCH_DOWN,x,y,7);
	check(system_monitor_handle_event(&app,&event)==1&&app.touch_active&&
		app.pointer_down&&app.model.selected_view==0,
		"touch down defers row selection until the gesture is known to be a tap");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	check(system_monitor_handle_event(&app,&event)==1&&!app.touch_active&&
		app.model.selected_view==2,"a stationary touch selects its process row");
	selected=app.model.selected_view,first=app.model.first_visible;
	y=(int64_t)app.layout.table_body.y+app.layout.table_body.height-
		app.layout.row_height/2U;
	event=touch_event(WINDOW_EVENT_TOUCH_DOWN,x,y,8);
	system_monitor_handle_event(&app,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.input_value=0;
	event.input.local_y-=app.layout.row_height*3U+SYSTEM_MONITOR_TOUCH_SCROLL_THRESHOLD;
	check(system_monitor_handle_event(&app,&event)==1&&app.touch_scrolling&&
		!app.pointer_down&&app.model.first_visible>=first+3&&
		app.model.selected_view==selected,
		"an upward touch drag scrolls rows without changing process selection");
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.slot=9;
	check(system_monitor_handle_event(&app,&event)==0&&app.touch_active,
		"a non-owning slot cannot cancel an active scroll gesture");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.slot=8;
	check(system_monitor_handle_event(&app,&event)==1&&!app.touch_active&&
		!app.touch_scrolling,"the owning slot ends scrolling without activating a row");
	event=touch_event(WINDOW_EVENT_TOUCH_DOWN,x,y,10);
	system_monitor_handle_event(&app,&event);
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.slot=11,event.input.input_value=0;
	check(system_monitor_handle_event(&app,&event)==0&&app.touch_active,
		"a non-owning cancellation leaves a pending touch tap intact");
	event.input.slot=10;
	check(system_monitor_handle_event(&app,&event)==1&&!app.touch_active&&
		!app.pointer_down,"the owning cancellation clears pending touch state");
	first=app.model.first_visible;
	x=(int64_t)app.layout.pause_button.x+app.layout.pause_button.width/2U;
	y=(int64_t)app.layout.pause_button.y+app.layout.pause_button.height/2U;
	event=touch_event(WINDOW_EVENT_TOUCH_DOWN,x,y,11);
	system_monitor_handle_event(&app,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.input_value=0;
	event.input.local_y-=app.layout.row_height*3U;
	check(system_monitor_handle_event(&app,&event)==0&&!app.touch_scrolling&&
		app.model.first_visible==first,
		"a toolbar drag cannot be reinterpreted as process-list scrolling");
	event.type=WINDOW_EVENT_TOUCH_CANCEL;
	system_monitor_handle_event(&app,&event);
	x=(int64_t)app.layout.table_body.x+8;
	y=(int64_t)app.layout.table_body.y+app.layout.table_body.height-
		app.layout.row_height/2U;
	event=touch_event(WINDOW_EVENT_TOUCH_DOWN,x,y,12);
	system_monitor_handle_event(&app,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.flags|=WINDOW_EVENT_OVERFLOW;
	event.input.local_y-=app.layout.row_height;
	check(system_monitor_handle_event(&app,&event)==0&&!app.touch_active&&
		!app.touch_scrolling&&!app.pointer_down,
		"event overflow clears every touch-scroll state before motion dispatch");
	if(app.model.first_visible<3)
		(void)system_monitor_model_scroll(&app.model,3);
	first=app.model.first_visible;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=31,
		.input={
			.input_type=EV_REL,
			.input_code=REL_WHEEL_HI_RES,
			.input_value=60,
		},
	};
	check(system_monitor_handle_event(&app,&event)==0&&
		app.model.first_visible==first&&app.wheel_input.vertical_remainder==60,
		"partial high-resolution wheel input does not skip process rows");
	check(system_monitor_handle_event(&app,&event)==1&&
		app.model.first_visible+3==first&&!app.wheel_input.vertical_remainder,
		"two high-resolution half-detents scroll the process list once");
	check(system_monitor_app_destroy(&app)==0,
		"touch fixture closes its application lifecycle");
}

int main(void){
	test_model_refresh_and_view();
	test_dynamic_process_storage();
	test_signal_confirmation();
	test_confirmation_refresh_lifecycle();
	test_output_indices();
	test_layout_and_directed_input();
	test_input_method_lifecycle();
	test_external_resize_recovery();
	test_unchanged_refresh_skips_presentation();
	test_touch_scrolling();
	if(failures){
		printf("system-monitor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("system-monitor selftest: all tests passed");
	return 0;
}
