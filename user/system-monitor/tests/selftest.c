/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../system-monitor-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<display/lv_display_private.h>
#include<misc/lv_area_private.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define MOCK_WIDTH 800U
#define MOCK_HEIGHT 600U
#define MOCK_PROCESS_CAPACITY 640U
/* Long enough for a changed accessibility tree to come due. */
#define MOCK_SETTLE_MS 300

typedef struct system_monitor_mock_backend system_monitor_mock_backend;

struct system_monitor_mock_backend{
	system_monitor_snapshot samples[3];
	system_monitor_identity identity;
	size_t sample_count;
	size_t sample_index;
	uint64_t now_ms;
	pid_t signalled_pid;
	uint64_t signalled_start;
	int signal_number;
	int signal_error;
	unsigned signals;
	bool repeat_last;
	int identity_error;
};

static unsigned failures;
static system_monitor_mock_backend backend;
static system_monitor_process backend_processes[3][MOCK_PROCESS_CAPACITY];
static window_fake window_mock;
static unsigned chart_draws;

static void chart_draw_event(lv_event_t*event){
	if(lv_event_get_code(event)==LV_EVENT_DRAW_MAIN)chart_draws++;
}

static lv_obj_t*find_chart(lv_obj_t*obj){
	uint32_t count;
	if(lv_obj_check_type(obj,&lv_chart_class))return obj;
	count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*found=find_chart(lv_obj_get_child(obj,(int32_t)index));
		if(found)return found;
	}
	return NULL;
}

static bool chart_invalidated(lv_display_t*display,lv_obj_t*chart){
	lv_area_t chart_area,intersection;
	int32_t width,height,intersection_width,intersection_height;
	if(!display||!chart)return false;
	lv_obj_get_coords(chart,&chart_area);
	width=chart_area.x2-chart_area.x1+1;
	height=chart_area.y2-chart_area.y1+1;
	for(uint32_t index=0;index<display->inv_p;index++)
		if(lv_area_intersect(&intersection,&chart_area,&display->inv_areas[index])){
			intersection_width=intersection.x2-intersection.x1+1;
			intersection_height=intersection.y2-intersection.y1+1;
			if(intersection_width>=width-2&&intersection_height>=height-2)return true;
		}
	return false;
}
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
	return process;
}

static void mock_backend_reset(void){
	memset(&backend,0,sizeof(backend));
	for(size_t index=0;index<sizeof(backend.samples)/sizeof(backend.samples[0]);index++){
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
		processes[0]=backend.samples[0].processes[1];
		processes[1]=backend.samples[0].processes[2];
		processes[2]=backend.samples[0].processes[0];
	}
	backend.samples[1].captured_ms=2000;
	backend.samples[1].cpu_total_ticks=1100;
	backend.samples[1].cpu_busy_ticks=450;
	backend.samples[1].memory_available_kib=500;
	backend.samples[1].processes[0].identity.runtime_ticks=105;
	backend.samples[1].processes[1].identity.runtime_ticks=240;
	backend.identity=backend.samples[1].processes[1].identity;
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

static int mock_snapshot(void*opaque,system_monitor_snapshot*snapshot){
	system_monitor_mock_backend*state=opaque;
	if(state->sample_index>=state->sample_count&&!state->repeat_last){errno=EIO;return -1;}
	if(system_monitor_snapshot_copy(
		snapshot,&state->samples[state->sample_index<state->sample_count?
		state->sample_index++:state->sample_count-1U]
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

static int mock_signal(
	void*opaque,const system_monitor_identity*identity,int signal_number
){
	system_monitor_mock_backend*state=opaque;
	if(state->signal_error){errno=state->signal_error;return -1;}
	state->signalled_pid=identity->pid,state->signalled_start=identity->start_ticks;
	state->signal_number=signal_number,state->signals++;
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

static void test_proc_backend_fields(void){
	system_monitor_snapshot snapshot={0};
	const system_monitor_process*self=NULL;
	int result=system_monitor_proc_backend.snapshot(NULL,&snapshot);
	check(result==0,"proc backend takes a live IPCBus snapshot");
	if(result==0)for(size_t index=0;index<snapshot.process_count;index++)
		if(snapshot.processes[index].identity.pid==getpid()){
			self=&snapshot.processes[index];
			break;
		}
	check(self!=NULL,"proc backend keeps the caller in its process list");
	if(self){
		check(self->identity.start_ticks>0,
			"proc backend reports Identity.start_ns in start_ticks");
		check(self->identity.runtime_ticks!=UINT64_MAX,
			"proc backend reports bounded Accounting.runtime_ns ticks");
		check(self->state!='?',"proc backend maps State to a process state");
		check(self->rss_kib>0,"proc backend reports Accounting.rss_bytes");
	}
	system_monitor_snapshot_destroy(&snapshot);
}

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
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
		system_monitor_model_set_filter(&model,"ALP")==1&&model.view_count==1&&
		model.view[0]==1&&system_monitor_model_set_filter(&model,"")==1&&
		model.view_count==3&&model.view[0]==1&&model.view[1]==0&&model.view[2]==2&&
		system_monitor_model_select(&model,2)==1,
		"filtering immediately after startup preserves snapshot row order");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_CPU)==1&&
		system_monitor_model_refresh(&model,true)==1&&
		model.cpu_basis_points==5000,"CPU utilization uses snapshot deltas");
	check(system_monitor_model_set_filter(&model,"A")==1&&
		model.view_count==2&&model.view[0]==1&&model.view[1]==0&&
		system_monitor_model_set_filter(&model,"")==1&&model.view_count==3&&
		model.view[0]==1&&model.view[1]==0&&model.view[2]==2,
		"filtering after a reordered refresh preserves snapshot identity order");
	selected=system_monitor_model_selected(&model);
	check(selected&&selected->identity.pid==20&&selected->cpu_basis_points==8000,
		"default CPU sort puts the busiest process first");
	backend.repeat_last=true;
	backend.samples[1].processes[0].identity.runtime_ticks=400;
	backend.samples[1].captured_ms=3000;
	backend.samples[1].cpu_total_ticks=1200;
	backend.samples[1].cpu_busy_ticks=500;
	check(system_monitor_model_refresh(&model,false)==1&&model.view_count>1&&
		model.view[0]==0&&model.snapshot.processes[model.view[0]].identity.pid==10,
		"automatic refresh reorders processes by their new CPU usage");
	backend.repeat_last=false;
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1,
		"a filter starts from a deliberately ordered process view");
	check(system_monitor_model_set_filter(&model,"BET")==1&&model.view_count==1&&
		model.view[0]==1&&system_monitor_model_selected(&model)->identity.pid==20,
		"filtering is case insensitive and preserves a usable selection");
	check(system_monitor_model_set_filter(&model,"")==1&&model.view_count==3&&
		model.view[0]==1&&model.view[1]==0&&model.view[2]==2,
		"clearing a filter preserves the current row order");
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
	check(system_monitor_model_set_filter(&model,"BET")==1&&model.view_count==1&&
		model.view[0]==1&&system_monitor_model_selected(&model)->identity.pid==20,
		"a long filter can be replaced without losing the selected process");
	check(system_monitor_model_set_filter(&model,"")==1&&model.view_count==3&&
		model.view[0]==1&&model.view[1]==0&&model.view[2]==2,
		"clearing a replaced filter keeps the current row order");
	check(system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_CPU)==1&&
		system_monitor_model_set_sort(&model,SYSTEM_MONITOR_SORT_PID)==1&&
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
		model.valid&&model.refresh_generation==3&&model.snapshot.captured_ms==3000&&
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
		backend.signalled_pid==20&&backend.signalled_start==20&&
		backend.signal_number==SIGTERM,
		"confirmed TERM revalidates identity and reaches the backend once");
	backend.signal_error=EAGAIN,errno=0;
	check(system_monitor_model_request_signal(
		&model,SYSTEM_MONITOR_CONFIRM_TERM
	)==1&&system_monitor_model_confirm_signal(&model)<0&&errno==EAGAIN&&
		backend.signals==1&&strstr(model.error,"Process changed"),
		"a pid reused before delivery is reported and not signalled");
	system_monitor_model_destroy(&model);
}

/* The button of that name in a dialog's own window. */
static lv_obj_t*dialog_button(lv_obj_t*object,const char*name){
	uint32_t count=object?lv_obj_get_child_count(object):0;
	if(object&&lv_obj_check_type(object,&lv_label_class)&&
		!strcmp(lv_label_get_text(object),name)&&
		lv_obj_check_type(lv_obj_get_parent(object),&lv_button_class))
		return lv_obj_get_parent(object);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*button=dialog_button(lv_obj_get_child(object,(int32_t)index),name);
		if(button)return button;
	}
	return NULL;
}

static bool answer_dialog(const lv_display_t*parent,const char*name){
	for(lv_display_t*display=lv_display_get_next(NULL);display;display=lv_display_get_next(display)){
		lv_obj_t*button=display==parent?NULL:
			dialog_button(lv_display_get_screen_active(display),name);
		if(!button)continue;
		lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
		aux_lv_tick(33);
		aux_lv_timer_handler();
		return true;
	}
	return false;
}

/* Takes over memory that was just freed, whichever of these sizes it had, and tells whether anyone writes to it. */
static bool refresh_leaves_freed_memory(void){
	enum{SIZES=9,EACH=32};
	static const unsigned char zero[64+(SIZES-1)*16];
	unsigned char*blocks[SIZES][EACH];
	bool clean=true;
	for(size_t size=0;size<SIZES;size++)
		for(size_t index=0;index<EACH;index++)
			if(!(blocks[size][index]=calloc(1,64+size*16)))abort();
	sysmon_sync_now();
	for(size_t size=0;size<SIZES;size++)
		for(size_t index=0;index<EACH;index++){
			if(memcmp(blocks[size][index],zero,64+size*16))clean=false;
			else free(blocks[size][index]);
		}
	return clean;
}

static void test_confirmation_refresh_lifecycle(void){
	static system_monitor_model model;
	mock_backend_reset();
	backend.samples[1].process_count=1;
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

/* Activates the button a screen reader knows by name; false when there is none. */
static bool press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0;
}

static bool accessibility_has_prefix(const char*prefix,uint32_t role){
	size_t length=strlen(prefix);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(node->role!=role||node->name_length<length||
			memcmp(window_mock.accessibility_text+node->name_offset,prefix,length))continue;
		return true;
	}
	return false;
}

static void type_key(aux_lv_window*window,uint16_t code){
	struct window_event events[2]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
	};
	window_fake_events(&window_mock,events,2);
	(void)aux_lv_window_dispatch_input(window);
}

static int window_key(uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return sysmon_event(&event,NULL);
}

/* The LVGL window over a model of mock processes: what it publishes, and what its controls do. */
static void test_window(void){
	struct aux_lv_window_create options={
		.width=MOCK_WIDTH,
		.height=MOCK_HEIGHT,
		.title="System Monitor",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	system_monitor_model*model=sysmon_model();
	aux_lv_window*window;
	lv_obj_t*screen,*chart;
	lv_display_t*display;
	mock_backend_fill_processes(24);
	window_fake_init(&window_mock,MOCK_WIDTH,MOCK_HEIGHT);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(system_monitor_model_init(model,&mock_backend_ops,&backend,1000)==0&&
		system_monitor_model_refresh(model,true)==1,"the window's model has a snapshot");
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a system monitor window");
	if(!window){
		system_monitor_model_destroy(model);
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	sysmon_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	chart=find_chart(screen);
	display=lv_obj_get_display(screen);
	check(chart!=NULL,"the first frame creates a chart object");
	(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1&&
		window_fake_accessibility_find(&window_mock,"Process filter",WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD)&&
		window_fake_accessibility_find(&window_mock,"Pause",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Refresh",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Terminate",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Kill",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the first frame publishes the toolbar, the filter and the process actions");
	display->inv_p=0;
	chart_draws=0;
	if(chart)lv_obj_add_event_cb(chart,chart_draw_event,LV_EVENT_DRAW_MAIN,NULL);
	backend.repeat_last=true;
	strlcpy(backend.samples[1].processes[23].identity.name,
		"process-23-updated",sizeof(backend.samples[1].processes[23].identity.name));
	check(system_monitor_model_refresh(model,true)==1,
		"a changed process sample reaches the window model");
	sysmon_sync_now();
	check(!chart_invalidated(display,chart),
		"the chart defers an intermediate changed sample");
	(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessibility_has_prefix("process-23-updated",
		WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM)&&
		!accessibility_has_prefix("process-23,",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM),
		"accessibility rows stay synchronized outside the viewport");
	for(unsigned sample=0;sample<3;sample++){
		display->inv_p=0;
		chart_draws=0;
		check(system_monitor_model_refresh(model,true)==1,
			"a repeated process sample advances the chart generation");
		sysmon_sync_now();
		if(sample<2){
			check(!chart_invalidated(display,chart),
				"the chart stays invalidation-free before its coalescing boundary");
		}else check(chart_invalidated(display,chart),
			"the coalescing boundary invalidates the chart");
		(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
	}
	check(chart_draws>0,"the coalescing boundary draws the pending chart change");
	display->inv_p=0;
	chart_draws=0;
	backend.samples[1].captured_ms=4000;
	backend.samples[1].cpu_total_ticks=1300;
	backend.samples[1].cpu_busy_ticks=650;
	display->inv_p=0;
	chart_draws=0;
	check(system_monitor_model_refresh(model,true)==1,
		"a post-boundary sample reaches the window model");
	sysmon_sync_now();
	check(!chart_invalidated(display,chart),
		"a post-boundary chart sample remains pending");
	(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(press(window,"Pause")&&model->paused,"the pause button pauses refreshing");
	display->inv_p=0;
	chart_draws=0;
	sysmon_sync_now();
	check(chart_invalidated(display,chart),"pausing invalidates the pending chart sample");
	(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(chart_draws>0,"pausing draws the pending chart sample");
	check(press(window,"Resume")&&!model->paused,"the pause button resumes refreshing");
	/* The filter matches names and PIDs: process-23, and process-13 whose PID is 23. */
	type_key(window,KEY_2);
	type_key(window,KEY_3);
	check(model->filter_length==2&&model->view_count==2,"typing goes to the process filter");
	sysmon_sync_now();
	check(aux_lv_window_poll(window,MOCK_SETTLE_MS)==0,"the filtered table is drawn");
	{
		const struct window_accessibility_node*rows[2]={NULL,NULL};
		size_t found=0;
		for(size_t index=0;index<window_mock.accessibility_count&&found<2;index++)
			if(window_mock.accessibility_nodes[index].role==WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM&&
				window_mock.accessibility_nodes[index].name_length>8&&
				!memcmp(window_mock.accessibility_text+window_mock.accessibility_nodes[index].name_offset,"process-",8))
				rows[found++]=&window_mock.accessibility_nodes[index];
		check(found==2,"each process row is published as a list item read by its cells");
		if(found==2){
			window_fake_accessibility_action(&window_mock,rows[1]->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
			(void)aux_lv_window_dispatch_input(window);
		}
		check(model->selected_view==1,"activating a row selects its process");
	}
	check(window_key(KEY_DELETE)==AUX_LV_APP_EVENT_NONE&&model->confirmation==SYSTEM_MONITOR_CONFIRM_TERM,
		"delete asks to terminate the selected process");
	sysmon_sync_now();
	check(window_key(KEY_ESC)==AUX_LV_APP_EVENT_NONE&&
		model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE&&!backend.signals,
		"escape cancels the confirmation without signalling");
	sysmon_sync_now();
	check(window_key(KEY_ESC)==AUX_LV_APP_EVENT_NONE&&!model->filter_length&&model->view_count==24,
		"escape clears the filter");
	/* An answered dialog is gone, and must not be closed once more. */
	for(unsigned round=0;round<3;round++){
		check(window_key(KEY_DELETE)==AUX_LV_APP_EVENT_NONE&&
			model->confirmation==SYSTEM_MONITOR_CONFIRM_TERM,"ask to terminate again");
		sysmon_sync_now();
		check(answer_dialog(display,"Cancel")&&
			model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE&&!backend.signals,
			"the dialog's own Cancel answers the question");
		check(refresh_leaves_freed_memory(),"the refresh does not touch the dialog that is gone");
		aux_lv_timer_handler();
		check(window_mock.live_windows==1,"and leaves only the main window");
	}
	check(window_key(KEY_DELETE)==AUX_LV_APP_EVENT_NONE&&
		model->confirmation==SYSTEM_MONITOR_CONFIRM_TERM,
		"a second terminate request opens a dialog for teardown");
	sysmon_sync_now();
	sysmon_teardown();
	aux_lv_timer_handler();
	aux_lv_window_destroy(window);
	system_monitor_model_destroy(model);
	check(window_mock.closes==window_mock.creates&&!window_mock.live_windows,
		"the main window and its transient dialog close");
	window_fake_fini(&window_mock);
}

static lv_obj_t*first_button(lv_obj_t*obj){
	uint32_t count;
	if(!obj)return NULL;
	if(lv_obj_check_type(obj,&lv_button_class))return obj;
	count=lv_obj_get_child_count(obj);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*button=first_button(lv_obj_get_child(obj,(int32_t)index));
		if(button)return button;
	}
	return NULL;
}

/* System Monitor deliberately keeps its app-bar actions out of keyboard focus. */
static void test_handheld_app_bar_focus(void){
	struct aux_lv_window_create options={
		.width=800,.height=600,
		.title="System Monitor handheld app bar",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	system_monitor_model*model=sysmon_model();
	aux_lv_window*window;
	lv_display_t*display;
	lv_obj_t*screen,*panel,*overflow,*top,*child,*pause;
	lv_group_t*group;
	mock_backend_fill_processes(1);
	window_fake_init(&window_mock,800,600);
	window_mock.caps.form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	window_mock.caps.width_mm=160;
	window_mock.caps.height_mm=90;
	check(system_monitor_model_init(model,&mock_backend_ops,&backend,1000)==0&&
		system_monitor_model_refresh(model,true)==1,
		"handheld System Monitor app-bar fixture has a process snapshot");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"handheld System Monitor opens its window");
	if(!window){
		system_monitor_model_destroy(model);
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	sysmon_build(screen,NULL);
	display=lv_obj_get_display(screen);
	group=lv_group_get_default();
	top=lv_display_get_layer_top(display);
	panel=NULL;
	overflow=NULL;
	for(int32_t index=0;index<lv_obj_get_child_count(top);index++){
		child=lv_obj_get_child(top,index);
		if(lv_obj_has_flag(child,LV_OBJ_FLAG_HIDDEN)&&
			!lv_obj_check_type(child,&lv_button_class)&&lv_obj_get_child_count(child))
			panel=child;
		if(lv_obj_check_type(child,&lv_button_class))
			overflow=child;
	}
	pause=first_button(panel);
	check(overflow&&panel&&pause&&lv_obj_get_group(pause)!=group,
		"System Monitor app-bar actions start outside handheld focus");
	if(overflow){
		lv_obj_send_event(overflow,LV_EVENT_CLICKED,NULL);
		check(!lv_obj_has_flag(panel,LV_OBJ_FLAG_HIDDEN)&&
			lv_obj_get_group(pause)!=group,
			"System Monitor app-bar opt-outs stay out of focus in the open tray");
	}
	sysmon_teardown();
	aux_lv_window_destroy(window);
	system_monitor_model_destroy(model);
	window_fake_fini(&window_mock);
}

int main(void){
	test_proc_backend_fields();
	test_model_refresh_and_view();
	test_dynamic_process_storage();
	test_signal_confirmation();
	test_confirmation_refresh_lifecycle();
	test_window();
	test_handheld_app_bar_focus();
	if(failures){
		printf("system-monitor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("system-monitor selftest: all tests passed");
	return 0;
}
