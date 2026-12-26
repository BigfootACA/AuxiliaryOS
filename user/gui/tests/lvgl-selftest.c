/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/watch-ambient-lvgl.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-evdev.h>
#include<gui/lvgl-material.h>
#include<gui/wm-protocol.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<gui/utf8.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<sys/eventfd.h>
#include<unistd.h>
#include<sys/eventfd.h>
#include<lvgl.h>
#include<linux/input-event-codes.h>
#include<ipcbus.h>
#include"window-fake.h"
#include"../lvgl-accessibility.h"

static void mock_reset(void);

/* Long enough for a changed accessibility tree to come due. */
#define AUX_LV_TEST_SETTLE_MS 300

static window_fake mock;
static window_fake transient_parent_mock;
static window_fake transient_child_mock;
static window_fake transient_nested_mock;
static unsigned frame_requests;
static unsigned failures;
static unsigned button_clicks;
static unsigned document_drag_events;
static unsigned long_press_events;
static unsigned label_clicks;
static unsigned table_changes;
static unsigned nested_button_clicks;
static unsigned nested_button_release_events;
static unsigned nested_card_clicks;
static unsigned int table_focus_mutation_mode;
static unsigned observed_events;
static uint32_t observed_type;
static unsigned dialog_completions;
static unsigned dialog_destroys;
static aux_lv_dialog_response dialog_response;
static char dialog_text[64];
static unsigned nested_order;
static lv_obj_t*ambient_scene_anim_object;
static lv_obj_t*ambient_other_anim_object;
static int32_t ambient_scene_anim_value;
static int32_t ambient_other_anim_value;
static int32_t*ambient_nonobject_anim_value;

static int ambient_test_panel_power(void*opaque,bool on){
	bool*fail=opaque;
	if(!on&&fail&&*fail){errno=EIO;return -1;}
	return 0;
}

typedef struct ambient_owner_power_probe{
	uint32_t brightness;
	bool panel_on;
}ambient_owner_power_probe;

static int ambient_owner_get_brightness(void*opaque,uint32_t*level){
	ambient_owner_power_probe*probe=opaque;
	if(!probe||!level){errno=EINVAL;return -1;}
	*level=probe->brightness;
	return 0;
}

static int ambient_owner_set_brightness(void*opaque,uint32_t level){
	ambient_owner_power_probe*probe=opaque;
	if(!probe||level>100U){errno=EINVAL;return -1;}
	probe->brightness=level;
	return 0;
}

static int ambient_owner_set_panel(void*opaque,bool on){
	ambient_owner_power_probe*probe=opaque;
	if(!probe){errno=EINVAL;return -1;}
	probe->panel_on=on;
	return 0;
}

typedef struct ambient_ipc_reply{
	bool done;
	int status;
}ambient_ipc_reply;

static void ambient_ipc_done(
	int bus,int async,const ipcbus_message*message,void*opaque
){
	ambient_ipc_reply*reply=opaque;
	(void)bus;(void)async;
	reply->done=true;
	reply->status=message->error?-message->error:message->status;
}

static bool ambient_ipc_call(
	int owner,int client,const char*method,const ipcbus_value*args,
	ambient_ipc_reply*reply
){
	if(ipcbus_call_method_async(client,GUI_WATCH_AMBIENT_IPC_PATH,method,
		args,1000,ambient_ipc_done,reply)<0)return false;
	for(unsigned elapsed=0;elapsed<2000U&&!reply->done;elapsed++){
		(void)ipcbus_poll(owner,0);
		(void)ipcbus_poll(client,0);
		usleep(1000);
	}
	return reply->done;
}

static void ambient_state_watch(
	int bus,int watch,const ipcbus_message*message,void*opaque
){
	unsigned*events=opaque;
	(void)bus;(void)watch;(void)message;
	if(events)(*events)++;
}

static void mock_input_event(const struct window_event*event);
static void button_clicked(lv_event_t*event);
static void nested_button_clicked(lv_event_t*event);
static void nested_button_released(lv_event_t*event);
static void nested_card_clicked(lv_event_t*event);
static void document_dragged(lv_event_t*event);
static void long_pressed(lv_event_t*event);

static void ambient_animation_exec(void*opaque,int32_t value){
	if(opaque==ambient_scene_anim_object)ambient_scene_anim_value=value;
	if(opaque==ambient_other_anim_object)ambient_other_anim_value=value;
	if(opaque==ambient_nonobject_anim_value)*ambient_nonobject_anim_value=value;
}

static void ambient_scene_timer(lv_timer_t*timer){
	(void)timer;
}

static uint32_t ambient_region_hash(
	const window_fake*fake,uint32_t x,uint32_t y,uint32_t width,uint32_t height
){
	const uint32_t*pixels=(const uint32_t*)fake->pixels;
	size_t stride=(size_t)fake->info.stride/sizeof(*pixels);
	uint32_t hash=UINT32_C(2166136261);
	if(!pixels||x+width>fake->info.width||y+height>fake->info.height)return 0;
	for(uint32_t row=0;row<height;row++)
		for(uint32_t column=0;column<width;column++)
			hash=(hash^pixels[(y+row)*stride+x+column])*UINT32_C(16777619);
	return hash;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static __attribute__((noinline)) bool packed_accessibility_text_valid(const window_fake*fake){
	size_t end=0;
	for(size_t index=0;index<fake->accessibility_count;index++){
		const struct window_accessibility_node*node=&fake->accessibility_nodes[index];
		size_t node_end;
		if((size_t)node->name_offset+node->name_length>fake->accessibility_text_length||
			(size_t)node->value_offset+node->value_length>fake->accessibility_text_length||
			(size_t)node->description_offset+node->description_length>
			fake->accessibility_text_length)return false;
		node_end=(size_t)node->name_offset+node->name_length;
		if(node_end>end)end=node_end;
		node_end=(size_t)node->value_offset+node->value_length;
		if(node_end>end)end=node_end;
		node_end=(size_t)node->description_offset+node->description_length;
		if(node_end>end)end=node_end;
	}
	for(size_t offset=0;offset<end;){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(fake->accessibility_text+offset,end-offset,&used,&code)<0)return false;
		offset+=used;
	}
	return true;
}

static bool cmdline_has(const char*needle){
	char buffer[1024];
	int fd,length;
	if(!needle||(fd=open("/proc/cmdline",O_RDONLY))<0)return false;
	length=(int)read(fd,buffer,sizeof(buffer)-1U);
	close(fd);
	if(length<=0)return false;
	buffer[length]=0;
	return strstr(buffer,needle)!=NULL;
}

static void test_direct_evdev_wheel(
	aux_lv_window*window,lv_obj_t*scroll,int32_t expected_step
){
	struct input_event events[]={
		{.type=EV_REL,.code=REL_WHEEL,.value=-1},
		{.type=EV_REL,.code=REL_WHEEL_HI_RES,.value=-120},
		{.type=EV_SYN,.code=SYN_REPORT},
	};
	aux_lv_evdev input={
		.fd=-1,
		.width=320,
		.height=240,
		.pending_x=20,
		.pending_y=20,
		.has_rel=true,
	};
	int pipes[2],flags;
	ssize_t written;

	lv_obj_scroll_to_y(scroll,0,LV_ANIM_OFF);
	aux_lv_window_inject_pointer(window,20,20,false);
	if(pipe(pipes)<0){check(false,"direct evdev wheel test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev wheel test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev wheel test queues one input frame");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0]))&&
		lv_obj_get_scroll_y(scroll)==expected_step,
		"direct evdev prefers high-resolution wheel data without double scrolling");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
}

static void test_direct_evdev_key(aux_lv_window*window,lv_obj_t*textarea){
	struct input_event events[]={
		{.type=EV_KEY,.code=KEY_X,.value=1},
		{.type=EV_KEY,.code=KEY_X,.value=0},
	};
	aux_lv_evdev input={.fd=-1};
	int pipes[2],flags;
	ssize_t written;

	lv_group_focus_obj(textarea);
	if(pipe(pipes)<0){check(false,"direct evdev key test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev key test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev key test queues key events");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0]))&&
		strcmp(lv_textarea_get_text(textarea),"ABc!x")==0,
		"direct evdev routes keyboard input when no custom key handler is installed");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
}

static void test_watch_ambient_lvgl(void){
	static struct aux_lv_window_create options={
		.width=240,.height=240,.title="ambient",
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	static gui_watch_ambient_policy policy={
		.width=240,.height=240,.scene_width=80,.scene_height=24,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=4,.safe_inset_px=8,
	};
	static gui_watch_ambient_state state;
	gui_watch_ambient_state unconstrained_state;
	gui_watch_ambient_policy unconstrained_policy;
	static gui_watch_ambient_lvgl_binding binding;
	static gui_watch_ambient_event event;
	aux_lv_window*window;
	uint64_t generation;

	mock_reset();
	unconstrained_policy=policy;
	unconstrained_policy.scene_width=policy.width-policy.safe_inset_px*2U;
	unconstrained_policy.scene_height=policy.height-policy.safe_inset_px*2U;
	check(gui_watch_ambient_init(&unconstrained_state,&unconstrained_policy,0)<0,
		"ambient rejects a full-display scene with no burn-in movement range");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"ambient binds to an LVGL window");
	if(!window)return;
	check(gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_bind_lvgl(&state,&binding,window,NULL,NULL,NULL)==0,
		"ambient captures the LVGL window resource state");
	check(gui_watch_ambient_enter(&state)==0&&
		aux_lv_window_refresh_period(window)==policy.update_period_ms&&
		aux_lv_window_flush_damage_skipped(window)&&
		aux_lv_window_scene_timers_paused(window)&&!aux_lv_window_timers_paused()&&
		!aux_lv_window_input_enabled(window)&&
			!aux_lv_window_frame_authority(window),
		"ambient lowers refresh and stops ordinary LVGL work");
	{
		int result=gui_watch_ambient_tick(&state,
			gui_watch_ambient_generation(&state),0,&event);
		check(result==0&&event.update,
			"ambient tick reaches the LVGL renderer");
		check(mock.presents>1,"ambient renderer submits a full LVGL frame");
		check(mock.pixels&&((uint32_t*)mock.pixels)[0]==UINT32_C(0xff000000),
			"ambient renderer paints an opaque-black frame");
	}
	generation=gui_watch_ambient_generation(&state);
	check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
		generation,&event)==0&&!aux_lv_window_screen_on(window)&&
		!aux_lv_window_frame_authority(window),
		"LVGL screen-off revokes input and frame authority");
	generation=gui_watch_ambient_generation(&state);
	check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
		generation,&event)==0&&aux_lv_window_screen_on(window)&&
		!aux_lv_window_frame_authority(window),
		"LVGL screen-on restores the suspended ambient scene");
	generation=gui_watch_ambient_generation(&state);
	check(gui_watch_ambient_leave(&state,generation)==0&&
		aux_lv_window_refresh_period(window)==LV_DEF_REFR_PERIOD&&
		!aux_lv_window_flush_damage_skipped(window)&&
		!aux_lv_window_scene_timers_paused(window)&&!aux_lv_window_timers_paused()&&
		aux_lv_window_input_enabled(window),
		"leaving ambient restores the LVGL resource snapshot");
	aux_lv_window_destroy(window);
}

static void count_ambient_input(void*opaque,aux_lv_window*window,const struct window_event*event){
	unsigned*count=opaque;
	(void)window;
	if(event->type==WINDOW_EVENT_POINTER_BUTTON)(*count)++;
}

static void test_watch_ambient_owner(void){
	static unsigned ordinary_input;
	static struct aux_lv_window_create options={
		.width=240,.height=240,.title="ambient-owner",
		.ops=&window_fake_ops,.ops_opaque=&mock,
		.event_observer=count_ambient_input,.event_opaque=&ordinary_input,
	};
	static gui_watch_ambient_policy policy={
		.width=240,.height=240,.scene_width=80,.scene_height=24,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=4,.safe_inset_px=8,.ambient_brightness=12,
	};
	static gui_watch_ambient_state state;
	static gui_watch_ambient_lvgl_owner owner;
	static gui_watch_ambient_event event;
	aux_lv_window*window;
	static ipcbus_result result;
	bool active=false;
	int bus=-1,client=-1;

	mock_reset();
	bus=ipcbus_create();
	client=ipcbus_create();
	window=aux_lv_window_create(&options);
	check(window!=NULL,"ambient owner creates one serialized LVGL controller");
	if(!window)return;
	check(bus>=0&&client>=0&&gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,NULL,NULL,bus,geteuid())==0,
		"ambient owner binds power, input, poll and retirement observers");
	mock.presents=0;
	mock.last_present_full=false;
	errno=0;
	check(gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,NULL,NULL,bus,geteuid())<0&&errno==EBUSY,
		"a second owner start cannot replace the live owner");
	check(gui_watch_ambient_lvgl_owner_enter(&owner,100)==0&&
		gui_watch_ambient_active(&state)&&owner.next_deadline_ms>100&&
		mock.presents>0,"owner enters and drives the immediate ambient frame");
	check(ipcbus_read_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,&result)==0&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"active"),&active)&&active,
		"owner entry publishes the committed IPCBUS State property");
	ipcbus_result_release(client,&result);
	check(gui_watch_ambient_lvgl_owner_poll(&owner,60100)==0&&
		state.last_ms==60100&&state.next_update_ms>60100,
		"the owner deadline drives a later low-frequency frame");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=20,.input_code=BTN_LEFT,.input_value=1},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!gui_watch_ambient_active(&state),
		"the owner converts a real pointer event into a serialized wake");
	check(!ordinary_input,"the wake press never reaches the ordinary window observer");
	{
		bool pressed;
		aux_lv_window_get_pointer(window,NULL,NULL,&pressed);
		check(!pressed,"the wake press never reaches LVGL");
	}
	check(gui_watch_ambient_lvgl_owner_enter(&owner,70000)==0&&
		gui_watch_ambient_active(&state),"the owner can re-enter after a wake");
	check(gui_watch_ambient_lvgl_owner_signal(
		&owner,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,&event)==0&&
		state.suspended&&!aux_lv_window_screen_on(window),
		"screen-off wins over a queued owner wake and powers the panel down");
	check(gui_watch_ambient_lvgl_owner_stop(&owner)==0&&
		!aux_lv_window_screen_on(window)&&state.screen_off,
		"owner teardown while screen-off never revives the display");
	aux_lv_window_destroy(window);
	if(bus>=0)ipcbus_destroy(bus);
	if(client>=0)ipcbus_destroy(client);
}

static void test_watch_ambient_bus_owner(void){
	static struct aux_lv_window_create options={
		.width=200,.height=200,.title="ambient-bus-owner",
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	static gui_watch_ambient_policy policy={
		.width=200,.height=200,.scene_width=72,.scene_height=32,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=4,.safe_inset_px=8,.ambient_brightness=12,
	};
	gui_watch_ambient_state state;
	gui_watch_ambient_lvgl_owner owner={0};
	aux_lv_window*window;
	int bus=-1,client=-1,watch=-1;
	unsigned state_events=0;
	mock_reset();
	bus=ipcbus_create();
	client=ipcbus_create();
	window=aux_lv_window_create(&options);
	check(window&&bus>=0&&client>=0&&gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,NULL,NULL,bus,geteuid())==0,
		"bus owner creates one production-style LVGL owner");
	if(!window||bus<0||client<0)return;
	watch=ipcbus_watch_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,ambient_state_watch,&state_events);
	check(watch>=0,"bus owner watches State before transitions");
	{
		ambient_ipc_reply reply={0};
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_ENTER_METHOD,NULL,
			&reply)&&reply.status==0&&gui_watch_ambient_active(&state),
			"bus Enter drives owner entry");
	}
	{
		ipcbus_value*args=ipcbus_value_map();
		ambient_ipc_reply reply={0};
		ipcbus_value_set(args,"generation",ipcbus_value_int(
			(int64_t)gui_watch_ambient_generation(&state)));
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_SCREEN_OFF_METHOD,
			args,&reply)&&reply.status==0&&state.suspended,
			"bus ScreenOff suspends the owner");
		ipcbus_value_free(args);
	}
	{
		ipcbus_value*args=ipcbus_value_map();
		ambient_ipc_reply reply={0};
		ipcbus_value_set(args,"generation",ipcbus_value_int(
			(int64_t)gui_watch_ambient_generation(&state)));
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_SCREEN_ON_METHOD,
			args,&reply)&&reply.status==0&&!state.suspended,
			"bus ScreenOn resumes the owner");
		ipcbus_value_free(args);
	}
	{
		ambient_ipc_reply reply={0};
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_WAKE_METHOD,NULL,
			&reply)&&reply.status==0&&!gui_watch_ambient_active(&state),
			"bus Wake retires ambient on the LVGL owner thread");
	}
	{
		ambient_ipc_reply reply={0};
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_ENTER_METHOD,NULL,
			&reply)&&reply.status==0&&gui_watch_ambient_active(&state),
			"bus owner can re-enter after Wake");
	}
	{
		ipcbus_value*args=ipcbus_value_map();
		ambient_ipc_reply reply={0};
		ipcbus_value_set(args,"generation",ipcbus_value_int(
			(int64_t)gui_watch_ambient_generation(&state)));
		check(ambient_ipc_call(bus,client,GUI_WATCH_AMBIENT_LEAVE_METHOD,
			args,&reply)&&reply.status==0&&!gui_watch_ambient_active(&state),
			"bus Leave retires ambient");
		ipcbus_value_free(args);
	}
	(void)ipcbus_poll(client,0);
	check(state_events>=5,"bus transitions publish State watcher events");
	if(watch>=0)ipcbus_close(watch);
	check(gui_watch_ambient_lvgl_owner_stop(&owner)==0,
		"bus owner stops after State watcher coverage");
	aux_lv_window_destroy(window);
	ipcbus_destroy(bus);
	ipcbus_destroy(client);
}

static void test_watch_ambient_animation_scope(void){
	static struct aux_lv_window_create first_options={
		.width=160,.height=160,.title="ambient-animation",
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	static struct aux_lv_window_create second_options={
		.width=160,.height=160,.title="other-animation",
		.ops=&window_fake_ops,.ops_opaque=&transient_parent_mock,
	};
	static lv_anim_t first_animation,second_animation;
	lv_anim_t*nonobject_animation;
	lv_timer_t*scene_timer=NULL;
	aux_lv_window*first,*second;
	lv_obj_t*first_object,*second_object;
	lv_obj_t*bar;
	int32_t first_before,second_before;
	int32_t nonobject_value=0,nonobject_before;

	mock_reset();
	window_fake_init(&transient_parent_mock,160,160);
	first=aux_lv_window_create(&first_options);
	second=aux_lv_window_create(&second_options);
	check(first&&second,"ambient animation scope creates two LVGL windows");
	if(!first||!second)goto out;
	first_object=lv_obj_create(aux_lv_window_screen(first));
	second_object=lv_obj_create(aux_lv_window_screen(second));
	bar=lv_bar_create(aux_lv_window_screen(first));
	lv_obj_set_pos(bar,0,0);
	lv_obj_set_size(bar,80,12);
	lv_obj_set_style_bg_color(bar,lv_color_hex(UINT32_C(0xff202020)),LV_PART_MAIN);
	lv_obj_set_style_bg_color(bar,lv_color_hex(UINT32_C(0xffff0000)),LV_PART_INDICATOR);
	lv_obj_set_style_anim_duration(bar,500,0);
	lv_bar_set_value(bar, 100, LV_ANIM_OFF);
	ambient_scene_anim_object=first_object;
	ambient_other_anim_object=second_object;
	ambient_scene_anim_value=ambient_other_anim_value=0;
	ambient_nonobject_anim_value=&nonobject_value;
	scene_timer=lv_timer_create(ambient_scene_timer,10,NULL);
	check(scene_timer&&aux_lv_window_register_scene_timer(first,scene_timer)==0,
		"ambient registers a real scene timer");
	lv_anim_init(&first_animation);
	lv_anim_set_var(&first_animation,first_object);
	lv_anim_set_exec_cb(&first_animation,ambient_animation_exec);
	lv_anim_set_values(&first_animation,0,100);
	lv_anim_set_duration(&first_animation,5000);
	lv_anim_set_display(&first_animation, aux_lv_window_display(first));
	lv_anim_start(&first_animation);
	lv_anim_init(&second_animation);
	lv_anim_set_var(&second_animation,second_object);
	lv_anim_set_exec_cb(&second_animation,ambient_animation_exec);
	lv_anim_set_values(&second_animation,0,100);
	lv_anim_set_duration(&second_animation,5000);
	lv_anim_set_display(&second_animation, aux_lv_window_display(second));
	lv_anim_start(&second_animation);
	lv_anim_t nonobject_template;
	lv_anim_init(&nonobject_template);
	lv_anim_set_var(&nonobject_template,&nonobject_value);
	lv_anim_set_exec_cb(&nonobject_template,ambient_animation_exec);
	lv_anim_set_values(&nonobject_template,0,100);
	lv_anim_set_duration(&nonobject_template,5000);
	lv_anim_set_display(&nonobject_template,aux_lv_window_display(first));
	nonobject_animation=lv_anim_start(&nonobject_template);
	check(nonobject_animation&&aux_lv_window_register_scene_animation(first,
		nonobject_animation)==0,"ambient registers a non-object LVGL animation");
	aux_lv_tick(500);
	lv_anim_refr_now();
	lv_refr_now((lv_display_t*)aux_lv_window_display(first));
	first_before=ambient_scene_anim_value;
	second_before=ambient_other_anim_value;
	nonobject_before=nonobject_value;
	check(aux_lv_window_set_scene_timers_paused(first,true)==0,
		"ambient pauses the registered scene timer");
	check(lv_timer_get_paused(scene_timer),
		"a scene timer is paused while ambient owns the scene");
	check(aux_lv_window_set_scene_timers_paused(first,false)==0,
		"ambient resumes the registered scene timer");
	check(!lv_timer_get_paused(scene_timer),
		"a scene timer resumes when ambient leaves the scene");
	lv_bar_set_value(bar,0,LV_ANIM_ON);
	lv_refr_now((lv_display_t*)aux_lv_window_display(first));
	uint32_t bar_before=ambient_region_hash(&mock,0,0,80,12);
	first_before=ambient_scene_anim_value;
	nonobject_before=nonobject_value;
	second_before=ambient_other_anim_value;
	check(aux_lv_window_set_scene_animations_paused(first,true)==0,
		"ambient pauses generic LVGL animations for its window");
	aux_lv_tick(200);
	lv_anim_refr_now();
	lv_refr_now((lv_display_t*)aux_lv_window_display(first));
	check(ambient_scene_anim_value==first_before,
		"ambient object animation stays frozen");
	check(nonobject_value==nonobject_before,
		"ambient non-object animation stays frozen");
	check(ambient_other_anim_value>second_before,
		"a second window keeps animating while ambient is paused");
	check(ambient_region_hash(&mock,0,0,80,12)==bar_before,
		"an automatically owned bar animation stays frozen");
	check(aux_lv_window_set_scene_animations_paused(first,false)==0,
		"ambient resumes generic LVGL animations without a time jump");
	aux_lv_tick(100);
	lv_anim_refr_now();
	check(ambient_scene_anim_value>first_before,
		"the paused animation resumes from its saved timeline");
	lv_anim_delete_all();
out:
	if(first)aux_lv_window_destroy(first);
	if(second)aux_lv_window_destroy(second);
	if(scene_timer)lv_timer_delete(scene_timer);
	window_fake_fini(&transient_parent_mock);
	ambient_scene_anim_object=NULL;
	ambient_other_anim_object=NULL;
	ambient_nonobject_anim_value=NULL;
}

static void test_watch_ambient_retire_failure(void){
	static struct aux_lv_window_create options={
		.width=160,.height=160,.title="ambient-retire",
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	static gui_watch_ambient_policy policy={
		.width=160,.height=160,.scene_width=64,.scene_height=32,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=4,.safe_inset_px=8,.ambient_brightness=12,
	};
	gui_watch_ambient_state state;
	gui_watch_ambient_lvgl_owner owner={0};
	aux_lv_window*window;
	bool fail_panel=true;
	mock_reset();
	window=aux_lv_window_create(&options);
	check(window!=NULL,"retire failure test creates its window");
	if(!window)return;
	check(gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,ambient_test_panel_power,&fail_panel,-1,
			(uid_t)-1)==0&&
		gui_watch_ambient_lvgl_owner_enter(&owner,10)==0,
		"retire failure test enters an owned ambient scene");
	state.force_pending=true;
	aux_lv_window_destroy(window);
	check(state.force_pending&&owner.window==NULL&&owner.binding.window==NULL,
		"retirement detaches a failed owner before releasing its window");
	fail_panel=false;
	check(gui_watch_ambient_lvgl_owner_stop(&owner)==0&&!state.force_pending,
		"a detached retirement failure can retry fail-safe teardown");
}

static void test_watch_ambient_owner_stop_restore(void){
	static struct aux_lv_window_create options={
		.width=160,.height=160,.title="ambient-stop-restore",
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	static gui_watch_ambient_policy policy={
		.width=160,.height=160,.scene_width=64,.scene_height=32,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=4,.safe_inset_px=8,.ambient_brightness=16,
	};
	gui_watch_ambient_state state;
	gui_watch_ambient_lvgl_owner owner={0};
	ambient_owner_power_probe power={.brightness=73,.panel_on=true};
	aux_lv_window*window;
	gui_watch_ambient_event event;
	int bus=-1;
	mock_reset();
	bus=ipcbus_create();
	window=aux_lv_window_create(&options);
	check(window!=NULL&&bus>=0,"ordinary ambient teardown test creates its window");
	if(!window)return;
	check(gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,ambient_owner_set_panel,&power,bus,
			geteuid())==0&&
		gui_watch_ambient_lvgl_set_power_hooks(&owner.binding,
			ambient_owner_get_brightness,ambient_owner_set_brightness,
			ambient_owner_set_panel,&power)==0&&
		gui_watch_ambient_lvgl_owner_enter(&owner,10)==0&&
		power.brightness==16&&power.panel_on,
		"ordinary ambient teardown test enters with dimmed panel resources");
	check(gui_watch_ambient_lvgl_owner_stop(&owner)==0,
		"normal LVGL owner stop completes resource restoration");
	check(power.brightness==73&&state.resources.brightness==73,
		"normal LVGL owner stop restores saved brightness");
	check(power.panel_on&&state.resources.panel_on&&state.resources.screen_on,
		"normal LVGL owner stop restores panel power");
	check(gui_watch_ambient_init(&state,&policy,0)==0&&
		gui_watch_ambient_lvgl_owner_start(
			&owner,&state,window,NULL,ambient_owner_set_panel,&power,bus,
			geteuid())==0&&
		gui_watch_ambient_lvgl_set_power_hooks(&owner.binding,
			ambient_owner_get_brightness,ambient_owner_set_brightness,
			ambient_owner_set_panel,&power)==0&&
		gui_watch_ambient_lvgl_owner_enter(&owner,20)==0&&
		gui_watch_ambient_lvgl_owner_signal(
			&owner,GUI_WATCH_AMBIENT_SIGNAL_LOCK,&event)==0&&state.locked&&
			power.brightness==16&&power.panel_on,
		"locked ambient teardown test enters with dimmed panel resources");
	check(gui_watch_ambient_lvgl_owner_stop(&owner)==0,
		"locked LVGL owner stop completes resource restoration");
	check(power.brightness==73&&state.resources.brightness==73,
		"locked LVGL owner stop restores saved brightness");
	check(power.panel_on&&state.resources.panel_on&&state.resources.screen_on,
		"locked LVGL owner stop restores panel power");
	aux_lv_window_destroy(window);
	if(bus>=0)ipcbus_destroy(bus);
}

static __attribute__((noinline)) void test_direct_evdev_pointer(
	aux_lv_window*window
){
	struct input_event events[]={
		{.type=EV_REL,.code=REL_X,.value=10},
		{.type=EV_REL,.code=REL_Y,.value=10},
		{.type=EV_SYN,.code=SYN_REPORT},
	};
	struct input_event fractional[11]={0};
	aux_lv_evdev input={
		.fd=-1,
		.width=320,
		.height=240,
		.pending_x=20,
		.pending_y=20,
		.has_rel=true,
	};
	int pipes[2],flags,x=0,y=0;
	ssize_t written;

	if(pipe(pipes)<0){check(false,"direct evdev pointer test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev pointer test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	aux_lv_evdev_set_pointer_scale(&input,200);
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev pointer test queues one input frame");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0])),
		"direct evdev pointer test consumes the input frame");
	aux_lv_window_get_pointer(window,&x,&y,NULL);
	check(x==40&&y==40,"200 percent pointer speed doubles relative motion");
	aux_lv_evdev_set_pointer_scale(&input,50);
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev pointer test queues a second frame");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0])),
		"direct evdev pointer test consumes the second frame");
	aux_lv_window_get_pointer(window,&x,&y,NULL);
	check(x==45&&y==45,"50 percent pointer speed halves relative motion");
	for(size_t index=0;index<10;index++)fractional[index]=(struct input_event){
		.type=EV_REL,.code=REL_X,.value=1,
	};
	fractional[10]=(struct input_event){.type=EV_SYN,.code=SYN_REPORT};
	aux_lv_evdev_set_pointer_scale(&input,110);
	written=write(pipes[1],fractional,sizeof(fractional));
	check(written==(ssize_t)sizeof(fractional),
		"direct evdev pointer test queues fractional motion");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(fractional)/sizeof(fractional[0])),
		"direct evdev pointer test consumes fractional motion");
	aux_lv_window_get_pointer(window,&x,&y,NULL);
	check(x==56&&y==45,"fractional pointer speeds accumulate sub-pixel motion");
	aux_lv_evdev_set_pointer_scale(&input,1);
	check(input.pointer_scale==20,"pointer speed clamps at the minimum");
	aux_lv_evdev_set_pointer_scale(&input,500);
	check(input.pointer_scale==200,"pointer speed clamps at the maximum");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
}

static __attribute__((noinline)) void test_direct_evdev_drag(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*card=lv_obj_create(screen);
	struct input_event tap[]={
		{.type=EV_KEY,.code=BTN_LEFT,.value=1},
		{.type=EV_SYN,.code=SYN_REPORT},
		{.type=EV_KEY,.code=BTN_LEFT,.value=0},
		{.type=EV_SYN,.code=SYN_REPORT},
	};
	struct input_event events[]={
		{.type=EV_KEY,.code=BTN_LEFT,.value=1},
		{.type=EV_SYN,.code=SYN_REPORT},
		{.type=EV_REL,.code=REL_X,.value=-150},
		{.type=EV_REL,.code=REL_Y,.value=-110},
		{.type=EV_SYN,.code=SYN_REPORT},
		{.type=EV_REL,.code=REL_X,.value=150},
		{.type=EV_REL,.code=REL_Y,.value=110},
		{.type=EV_SYN,.code=SYN_REPORT},
		{.type=EV_KEY,.code=BTN_LEFT,.value=0},
		{.type=EV_SYN,.code=SYN_REPORT},
	};
	aux_lv_evdev input={
		.fd=-1,.width=320,.height=240,.pending_x=160,.pending_y=120,
		.has_rel=true,
	};
	int pipes[2],flags;
	int32_t click_x,click_y;
	ssize_t written;
	unsigned before=button_clicks;

	if(!card){
		check(false,"direct evdev drag test creates a click-only card");
		return;
	}
	lv_obj_set_pos(card,220,160);
	lv_obj_set_size(card,80,50);
	lv_obj_add_event_cb(card,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	input.pending_x=240;
	input.pending_y=180;
	aux_lv_window_inject_pointer(window,240,180,false);
	if(pipe(pipes)<0){check(false,"direct evdev drag test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev drag test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	written=write(pipes[1],tap,sizeof(tap));
	check(written==(ssize_t)sizeof(tap),
		"direct evdev drag test queues a simple tap");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(tap)/sizeof(tap[0]))&&
		button_clicks==before+1&&
		aux_lv_window_take_click(window,&click_x,&click_y)&&
		click_x==240&&click_y==180,
		"direct evdev taps activate the control through the production path");
	before=button_clicks;
	aux_lv_window_inject_pointer(window,240,180,false);
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),
		"direct evdev drag test queues a press, motion, and release");
	check(aux_lv_evdev_poll(&input,window)==
		(int)(sizeof(events)/sizeof(events[0]))&&button_clicks==before&&
		!aux_lv_window_take_click(window,&click_x,&click_y),
		"direct evdev motion cancels a control release");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
	lv_obj_delete(card);
}

static __attribute__((noinline)) void test_editable_drag(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*slider=lv_slider_create(screen);
	int32_t before;
	unsigned clicks;
	if(!slider){check(false,"editable drag test creates a slider");return;}
	lv_obj_set_pos(slider,8,160);
	lv_obj_set_size(slider,120,20);
	lv_slider_set_value(slider,0,LV_ANIM_OFF);
	lv_obj_add_event_cb(slider,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	before=lv_slider_get_value(slider);
	clicks=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=12,.local_y=170,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=110,.local_y=170},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=110,.local_y=170,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(lv_slider_get_value(slider)>before&&button_clicks==clicks,
		"slider dragging remains active past the click slop");
	lv_obj_delete(slider);
}

static __attribute__((noinline)) void test_drag_return_cancel(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*slider=lv_slider_create(screen);
	unsigned before=button_clicks;
	if(!slider){
		check(false,"drag return test creates a slider");
		return;
	}
	lv_obj_set_pos(slider,8,160);
	lv_obj_set_size(slider,120,20);
	lv_slider_set_value(slider,0,LV_ANIM_OFF);
	lv_obj_add_event_cb(slider,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=12,.local_y=170,.input_code=BTN_LEFT,.input_value=1},
	});
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=110,.local_y=170},
	});
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=12,.local_y=170},
	});
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=12,.local_y=170,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
		"a slider drag away and back does not click on release");
	lv_obj_delete(slider);
}

static __attribute__((noinline)) void test_scroll_drag(
	aux_lv_window*window,lv_obj_t*scroll
){
	lv_obj_t*content=lv_obj_get_child(scroll,0);
	lv_obj_t*row=lv_button_create(content);
	int32_t before=lv_obj_get_scroll_y(scroll);
	unsigned clicks=button_clicks;
	if(!row){
		check(false,"scroll drag test creates a click-only child");
		return;
	}
	lv_obj_set_pos(row,8,8);
	lv_obj_set_size(row,100,80);
	lv_obj_add_flag(row,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_add_event_cb(row,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(scroll);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=80,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=20,.local_y=20},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=20,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(lv_obj_get_scroll_y(scroll)>before&&button_clicks==clicks,
		"scrollable content keeps scrolling past the click slop");
	lv_obj_scroll_to_y(scroll,before,LV_ANIM_OFF);
	clicks=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=20,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=180,.local_y=20},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=20,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==clicks,
		"a cross-axis drag does not click a locked row in a scroller");
	lv_obj_delete(row);
}

static __attribute__((noinline)) void test_horizontal_scroll_axis(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*scroll=lv_obj_create(screen);
	lv_obj_t*content;
	lv_obj_t*row;
	unsigned before=button_clicks;
	if(!scroll){
		check(false,"horizontal scroll test creates a scroller");
		return;
	}
	lv_obj_set_pos(scroll,8,120);
	lv_obj_set_size(scroll,120,40);
	lv_obj_set_style_pad_all(scroll,0,0);
	lv_obj_set_scroll_dir(scroll,LV_DIR_HOR);
	content=lv_obj_create(scroll);
	lv_obj_set_size(content,360,40);
	row=lv_button_create(content);
	if(!row){
		check(false,"horizontal scroll test creates a click-only row");
		lv_obj_delete(scroll);
		return;
	}
	lv_obj_set_pos(row,8,0);
	lv_obj_set_size(row,100,40);
	lv_obj_add_flag(row,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_add_event_cb(row,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=140,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=20,.local_y=200},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=140,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==before,
		"vertical drag cancels a click in a horizontal scroller");
	lv_obj_delete(scroll);
}

static __attribute__((noinline)) void test_deleted_press_watch(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*old=lv_obj_create(screen);
	lv_obj_t*slider=lv_slider_create(screen);
	unsigned clicks;
	if(!old||!slider){
		check(false,"press watch test creates its controls");
		if(old)lv_obj_delete(old);
		if(slider)lv_obj_delete(slider);
		return;
	}
	lv_obj_set_pos(old,8,160);
	lv_obj_set_size(old,100,30);
	lv_obj_set_pos(slider,8,200);
	lv_obj_set_size(slider,120,20);
	lv_slider_set_value(slider,0,LV_ANIM_OFF);
	lv_obj_update_layout(screen);
	clicks=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=16,.local_y=210,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	lv_obj_delete(slider);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=110,.local_y=210},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=110,.local_y=210,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==clicks,
		"active-delete regression remains covered");
	lv_obj_delete(old);
}

static void button_clicked(lv_event_t*event){
	(void)event;
	button_clicks++;
}

static void document_dragged(lv_event_t*event){
	if(lv_event_get_code(event)==LV_EVENT_PRESSING)document_drag_events++;
}

static void long_pressed(lv_event_t*event){
	if(lv_event_get_code(event)==LV_EVENT_LONG_PRESSED||
		lv_event_get_code(event)==LV_EVENT_LONG_PRESSED_REPEAT)
		long_press_events++;
}

static __attribute__((noinline)) void test_document_drag(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*document=lv_obj_create(screen);
	unsigned clicks;
	if(!document){
		check(false,"text editor document drag test creates a document");
		return;
	}
	lv_obj_set_pos(document,8,120);
	lv_obj_set_size(document,140,40);
	lv_obj_add_event_cb(document,document_dragged,LV_EVENT_PRESSING,NULL);
	lv_obj_add_event_cb(document,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	document_drag_events=0;
	clicks=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=16,.local_y=140,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=120,.local_y=140},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=120,.local_y=140,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(document_drag_events>0&&button_clicks==clicks,
		"text editor document PRESSING keeps drag selection active");
	lv_obj_delete(document);
}

static __attribute__((noinline)) void test_arc_drag(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*arc=lv_arc_create(screen);
	int32_t before;
	unsigned clicks;
	if(!arc){
		check(false,"arc drag test creates an arc");
		return;
	}
	lv_obj_set_pos(arc,220,120);
	lv_obj_set_size(arc,70,70);
	lv_arc_set_range(arc,0,100);
	lv_arc_set_value(arc,0);
	lv_obj_add_event_cb(arc,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	before=lv_arc_get_value(arc);
	clicks=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=255,.local_y=125,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(100);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=285,.local_y=155},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=285,.local_y=155,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(lv_arc_get_value(arc)!=before&&button_clicks==clicks,
		"arc PRESSING keeps the knob drag active");
	lv_obj_delete(arc);
}

static __attribute__((noinline)) void test_dropdown_drag_cancel(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*dropdown=lv_dropdown_create(screen);
	if(!dropdown){
		check(false,"dropdown drag test creates a dropdown");
		return;
	}
	lv_dropdown_set_options_static(dropdown,"One\nTwo\nThree");
	lv_obj_set_pos(dropdown,8,200);
	lv_obj_set_size(dropdown,100,30);
	lv_obj_update_layout(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=215,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=200,.local_y=215},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=200,.local_y=215,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(!lv_dropdown_is_open(dropdown),
		"dragging off an editable dropdown does not open its list");
	lv_obj_delete(dropdown);
}

static __attribute__((noinline)) void test_nested_press_target_cancel(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*card=lv_obj_create(screen);
	lv_obj_t*close;
	if(!card){
		check(false,"nested press target test creates a card");
		return;
	}
	lv_obj_set_pos(card,220,160);
	lv_obj_set_size(card,90,60);
	lv_obj_remove_flag(card,LV_OBJ_FLAG_SCROLLABLE);
	close=lv_button_create(card);
	if(!close){
		check(false,"nested press target test creates a close button");
		lv_obj_delete(card);
		return;
	}
	lv_obj_set_pos(close,5,5);
	lv_obj_set_size(close,12,12);
	lv_obj_remove_flag(close,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_add_event_cb(close,nested_button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_add_event_cb(close,nested_button_released,LV_EVENT_RELEASED,NULL);
	lv_obj_add_event_cb(card,nested_card_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_CANCEL,
	});
	(void)aux_lv_window_dispatch_input(window);
	nested_button_clicks=0;
	nested_button_release_events=0;
	nested_card_clicks=0;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=245,.local_y=185,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=253,.local_y=193},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=253,.local_y=193,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(nested_button_clicks==0,
		"nested close does not click after a within-slop retarget");
	check(nested_card_clicks==0,
		"nested card does not click after a within-slop retarget");
	lv_obj_delete(card);
}

static __attribute__((noinline)) void test_screen_scroll_drag(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*key=lv_button_create(screen);
	lv_obj_t*overflow=lv_obj_create(screen);
	int32_t before;
	if(!key||!overflow){
		check(false,"screen scroll test creates its controls");
		if(key)lv_obj_delete(key);
		if(overflow)lv_obj_delete(overflow);
		return;
	}
	lv_obj_add_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(screen,LV_DIR_VER);
	lv_obj_set_pos(key,8,170);
	lv_obj_set_size(key,80,30);
	lv_obj_add_flag(key,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_add_event_cb(key,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_set_pos(overflow,8,300);
	lv_obj_set_size(overflow,20,20);
	lv_obj_update_layout(screen);
	before=lv_obj_get_scroll_y(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=185,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=20,.local_y=80},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=80,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(lv_obj_get_scroll_y(screen)>before,
		"a screen-level scroller keeps scrolling past the click slop");
	lv_obj_scroll_to_y(screen,before,LV_ANIM_OFF);
	before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=185,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=180,.local_y=185},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=20,.local_y=185,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==before,
		"a cross-axis drag does not click a locked key on a screen scroller");
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_delete(key);
	lv_obj_delete(overflow);
}

static __attribute__((noinline)) void test_long_press_and_repress(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*button=lv_button_create(screen);
	unsigned before;
	if(!button){
		check(false,"long press test creates a button");
		return;
	}
	lv_obj_set_pos(button,150,170);
	lv_obj_set_size(button,100,40);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_add_event_cb(button,long_pressed,LV_EVENT_LONG_PRESSED,NULL);
	lv_obj_add_event_cb(button,long_pressed,LV_EVENT_LONG_PRESSED_REPEAT,NULL);
	lv_obj_update_layout(screen);
	long_press_events=0;
	before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=170,.local_y=190,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(500);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=170,.local_y=190},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=170,.local_y=190,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(long_press_events>0,"a long press event fires while held");
	check(button_clicks==before,"a long press does not click on release");
	long_press_events=0;
	before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_STYLUS_DOWN,
		.stylus={.local_x=170,.local_y=190,.slot=17,
			.flags=WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE},
	});
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(500);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_STYLUS_MOTION,
		.stylus={.local_x=170,.local_y=190,.slot=17,
			.flags=WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_STYLUS_UP,
		.stylus={.local_x=170,.local_y=190,.slot=17},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(long_press_events>0,"a stylus long press event fires while held");
	check(button_clicks==before,
		"a stylus long press releases without also activating a click");
	lv_obj_delete(button);
	before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=10,.local_y=10},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=10,.local_y=10,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==before+1,
		"a fresh press works after a cancelled press");
}

/* A finger that keeps still sends nothing, and one that only takes its time still clicks. */
static __attribute__((noinline)) void test_still_press(
	aux_lv_window*window,lv_obj_t*screen
){
	struct window_event press={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=170,.local_y=190,.input_code=BTN_LEFT,.input_value=1},
	};
	struct window_event release=press;
	lv_obj_t*button=lv_button_create(screen);
	unsigned before=button_clicks;
	release.input.input_value=0;
	lv_obj_set_pos(button,150,170);
	lv_obj_set_size(button,100,40);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	mock_input_event(&press);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(500);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=171,.local_y=191},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&release);
	(void)aux_lv_window_dispatch_input(window);
	check(button_clicks==before+1,"a slow click counts where nothing takes a long press");
	before=button_clicks;
	lv_obj_add_event_cb(button,long_pressed,LV_EVENT_LONG_PRESSED,NULL);
	lv_obj_add_event_cb(button,long_pressed,LV_EVENT_LONG_PRESSED_REPEAT,NULL);
	long_press_events=0;
	mock_input_event(&press);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(390);
	(void)aux_lv_timer_handler();
	check(!long_press_events,"a press is not long before its time");
	aux_lv_tick(20);
	(void)aux_lv_timer_handler();
	check(long_press_events==1,"a long press needs no event but the press");
	aux_lv_tick(110);
	(void)aux_lv_timer_handler();
	check(long_press_events==2,"and repeats as long as it is held");
	mock_input_event(&release);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(500);
	(void)aux_lv_timer_handler();
	check(long_press_events==2&&button_clicks==before,"it ends with the release, and does not click");
	lv_obj_delete(button);
}

static __attribute__((noinline)) void test_click_slop(aux_lv_window*window){
	unsigned before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=165,.local_y=125},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=165,.local_y=125,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before+1,
		"pointer jitter inside the scaled click slop still activates once");
	before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=178,.local_y=120},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=178,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
		"a baseline drag past the click slop cancels activation");
	aux_lv_window_set_dpi(window,320);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=178,.local_y=120},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=178,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before+1,
		"high-DPI click slop scales with the display density");
	aux_lv_window_set_dpi(window,130);
}

static __attribute__((noinline)) void test_pointer_drag_cancel(aux_lv_window*window){
	unsigned before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=10,.local_y=10},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=10,.local_y=10,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
		"pointer motion outside a control cancels its release activation");
}

static __attribute__((noinline)) void test_generic_drag_cancel(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_obj_t*card=lv_obj_create(screen);
	unsigned before=button_clicks;
	if(!card){
		check(false,"generic drag test creates a click-only card");
		return;
	}
	lv_obj_set_pos(card,220,160);
	lv_obj_set_size(card,80,50);
	lv_obj_add_event_cb(card,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=240,.local_y=180,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.input={.local_x=300,.local_y=180},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=240,.local_y=180,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
		"a generic click-only object cancels a drag-away and return");
	lv_obj_delete(card);
}

static __attribute__((noinline)) void test_touch_drag_cancel(aux_lv_window*window){
	unsigned before=button_clicks;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=10,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_MOTION,
		.input={.local_x=10,.local_y=10,.slot=10},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=10,.local_y=10,.slot=10,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
		"touch motion outside a control cancels its release activation");
}

static void label_clicked(lv_event_t*event){
	(void)event;
	label_clicks++;
}

static void table_changed(lv_event_t*event){
	(void)event;
	table_changes++;
}

static void nested_button_clicked(lv_event_t*event){
	(void)event;
	nested_button_clicks++;
}

static void nested_button_released(lv_event_t*event){
	(void)event;
	nested_button_release_events++;
}

static void nested_card_clicked(lv_event_t*event){
	(void)event;
	nested_card_clicks++;
}

static void table_focus_mutation(lv_event_t*event){
	lv_obj_t*table=lv_event_get_current_target(event);
	if(table_focus_mutation_mode==1)lv_table_set_row_cnt(table,1);
	else if(table_focus_mutation_mode==2)lv_obj_delete(table);
}

static void dialog_done(void*opaque,aux_lv_dialog_response response,const char*text){
	(void)opaque;
	dialog_completions++;
	dialog_response=response;
	snprintf(dialog_text,sizeof(dialog_text),"%s",text?text:"");
}

static void dialog_destroy(void*opaque){
	(void)opaque;
	dialog_destroys++;
}

static void nested_done(void*opaque,aux_lv_dialog_response response,const char*text){
	(void)text;
	check(response==AUX_LV_DIALOG_CANCEL,"owner teardown cancels each nested response");
	nested_order=nested_order*10U+(unsigned)(uintptr_t)opaque;
}

#define VLIST_ROWS 200U
#define VLIST_ROW_HEIGHT 40
#define VLIST_PAD 2

static int32_t vlist_height(size_t index,void*opaque){
	(void)index,(void)opaque;
	return VLIST_ROW_HEIGHT;
}

static lv_obj_t*vlist_row(lv_obj_t*parent,size_t index,void*opaque){
	lv_obj_t*row=lv_obj_create(parent);
	(void)opaque;
	lv_obj_set_user_data(row,(void*)(uintptr_t)(index+1));
	return row;
}

static lv_obj_t*vlist_find(lv_obj_t*list,size_t index){
	for(int32_t i=0;i<lv_obj_get_child_count(list);i++){
		lv_obj_t*row=lv_obj_get_child(list,i);
		if((size_t)(uintptr_t)lv_obj_get_user_data(row)==index+1)return row;
	}
	return NULL;
}

static bool vlist_range(lv_obj_t*list,int32_t content){
	int32_t remaining=lv_obj_get_scroll_y(list)+lv_obj_get_scroll_bottom(list);
	int32_t expected=content-lv_obj_get_content_height(list);
	return remaining>=expected-1&&remaining<=expected+1;
}

static void test_virtual_list(lv_obj_t*screen){
	lv_obj_t*list=lv_obj_create(screen);
	aux_m3_vlist*state;
	int32_t position=VLIST_ROWS*VLIST_ROW_HEIGHT+(VLIST_ROWS-1)*VLIST_PAD;
	lv_obj_set_pos(list,8,8);
	lv_obj_set_size(list,200,200);
	lv_obj_set_style_pad_all(list,0,0);
	lv_obj_set_style_pad_row(list,VLIST_PAD,0);
	state=aux_m3_vlist_create(list,VLIST_ROWS,vlist_height,vlist_row,NULL);
	lv_obj_update_layout(list);
	check(state!=NULL&&lv_obj_get_child_count(list)<VLIST_ROWS/4&&
		vlist_range(list,position),
		"virtual list keeps its scroll range while materializing one viewport");
	check(vlist_find(list,0)&&!vlist_find(list,VLIST_ROWS-1),
		"virtual list starts at the first logical row");
	lv_obj_scroll_to_y(list,100*(VLIST_ROW_HEIGHT+VLIST_PAD),LV_ANIM_OFF);
	lv_obj_update_layout(list);
	{
		lv_obj_t*row=vlist_find(list,100);
		int32_t scroll=lv_obj_get_scroll_y(list);
		check(row&&lv_obj_get_y(row)==100*(VLIST_ROW_HEIGHT+VLIST_PAD)&&
			lv_obj_get_y(row)+VLIST_ROW_HEIGHT>scroll&&lv_obj_get_y(row)<scroll+200,
			"virtual list keeps a middle row at its logical offset and visible");
	}
	check(!vlist_find(list,0),"virtual list recycles rows that leave its window");
	lv_obj_scroll_to_y(list,INT32_MAX,LV_ANIM_OFF);
	lv_obj_update_layout(list);
	{
		lv_obj_t*row=vlist_find(list,VLIST_ROWS-1);
		check(row&&lv_obj_get_y(row)==(VLIST_ROWS-1)*(VLIST_ROW_HEIGHT+VLIST_PAD)&&
			vlist_range(list,position),
			"virtual list reaches the last row without moving its scroll range");
	}
	lv_obj_scroll_to_y(list,0,LV_ANIM_OFF);
	lv_obj_update_layout(list);
	check(vlist_find(list,0)&&!vlist_find(list,VLIST_ROWS-1),
		"virtual list restores the first row after scrolling back");
	check(aux_m3_vlist_set_count(state,SIZE_MAX)<0&&errno==EOVERFLOW&&
		vlist_find(list,0)&&vlist_range(list,position),
		"a failed resize preserves the virtual list and its scroll range");
	lv_obj_set_height(list,80);
	lv_obj_update_layout(list);
	check(!aux_m3_vlist_update(state,6)&&!vlist_find(list,6)&&vlist_find(list,0),
		"updating a row that a smaller list no longer shows drops it");
	aux_m3_vlist_destroy(state);
	lv_obj_delete(list);
}

typedef struct recycler_fixture{
	size_t count;
	unsigned creates,binds,unbinds,destroys;
	unsigned lookups,measures;
	uint64_t last_ticket,last_key;
	bool zero_key,duplicate_key,variable,fail_bind,fail_create;
	lv_obj_t*scroll;
	bool kept;
	/* Binds of a row that was bound already, which is unbound once all the same. */
	unsigned updates;
}recycler_fixture;

static uint64_t recycler_key(size_t index,void*opaque){
	recycler_fixture*fixture=opaque;
	if(fixture->zero_key&&index==0)return 0;
	if(fixture->duplicate_key&&index<2)return 1;
	return (uint64_t)index+1U;
}

static int recycler_find(uint64_t key,size_t*index,void*opaque){
	recycler_fixture*fixture=opaque;
	fixture->lookups++;
	if(!key||key>(uint64_t)fixture->count)return -(errno=ENOENT);
	if(fixture->duplicate_key&&key==1)return 0;
	if(index)*index=(size_t)key-1U;
	return 0;
}

static int32_t recycler_measure(size_t index,uint64_t key,void*opaque){
	recycler_fixture*fixture=opaque;
	(void)key;
	fixture->measures++;
	return fixture->variable?(index&1U?64:32):40;
}

static lv_obj_t*recycler_create(lv_obj_t*parent,void*opaque){
	recycler_fixture*fixture=opaque;
	if(fixture->fail_create)return NULL;
	lv_obj_t*holder=lv_obj_create(parent);
	if(holder)fixture->creates++;
	return holder;
}

static int recycler_bind(
	lv_obj_t*holder,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	recycler_fixture*fixture=opaque;
	(void)holder,(void)index;
	fixture->binds++,fixture->last_key=key,fixture->last_ticket=ticket;
	if(fixture->fail_bind)return -(errno=EIO);
	if(fixture->scroll){
		lv_obj_t*list=fixture->scroll;
		fixture->scroll=NULL;
		lv_obj_scroll_to_y(list,4000,LV_ANIM_OFF);
		fixture->kept=aux_m3_recycler_ticket_valid(holder,ticket);
	}
	return 0;
}

static void recycler_unbind(
	lv_obj_t*holder,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	recycler_fixture*fixture=opaque;
	(void)holder,(void)index,(void)key,(void)ticket;
	fixture->unbinds++;
}

static void recycler_destroy(lv_obj_t*holder,void*opaque){
	recycler_fixture*fixture=opaque;
	(void)holder;
	fixture->destroys++;
}

typedef struct accessibility_recycler_fixture{
	unsigned activations;
}accessibility_recycler_fixture;

static void mock_reset(void);
static const struct window_accessibility_node*published_node(
	const char*name,uint32_t role
);
static void dispatch_window_key(aux_lv_window*window,uint16_t code,int32_t value);

static void accessibility_recycler_clicked(lv_event_t*event){
	accessibility_recycler_fixture*fixture=lv_event_get_user_data(event);
	if(fixture)fixture->activations++;
}

static lv_obj_t*accessibility_recycler_create(lv_obj_t*parent,void*opaque){
	lv_obj_t*holder=lv_button_create(parent);
	if(!holder)return NULL;
	lv_label_set_text(lv_label_create(holder),"");
	lv_obj_add_event_cb(holder,accessibility_recycler_clicked,LV_EVENT_CLICKED,opaque);
	lv_obj_set_height(holder,40);
	return holder;
}

static int accessibility_recycler_bind(
	lv_obj_t*holder,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	char text[32];
	(void)key,(void)ticket,(void)opaque;
	snprintf(text,sizeof(text),"row-%zu",index);
	lv_label_set_text(lv_obj_get_child(holder,0),text);
	return 0;
}

static void accessibility_recycler_unbind(
	lv_obj_t*holder,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	(void)holder,(void)index,(void)key,(void)ticket,(void)opaque;
}

static void accessibility_recycler_destroy(lv_obj_t*holder,void*opaque){
	(void)holder,(void)opaque;
}

static uint64_t accessibility_recycler_key(size_t index,void*opaque){
	(void)opaque;
	return (uint64_t)index+1U;
}

static int accessibility_recycler_find(uint64_t key,size_t*index,void*opaque){
	(void)opaque;
	if(!key||key>100U){errno=ENOENT;return -1;}
	if(index)*index=(size_t)key-1U;
	return 0;
}

static __attribute__((noinline)) void test_accessibility_recycler_rebind(void){
	struct aux_lv_window_create options={
		.width=320,
		.height=240,
		.title="Recycler accessibility",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	accessibility_recycler_fixture fixture={0};
	aux_m3_recycler_model model={
		.count=100,.epoch=1,.revision=1,.min_height=40,
		.estimate_height=40,.max_height=40,.layout_revision=1,
		.key_at=accessibility_recycler_key,.find=accessibility_recycler_find,
		.create=accessibility_recycler_create,.bind=accessibility_recycler_bind,
		.unbind=accessibility_recycler_unbind,.destroy=accessibility_recycler_destroy,
		.opaque=&fixture,
	};
	const struct window_accessibility_node*node;
	aux_lv_window*window;
	aux_m3_recycler*state;
	lv_obj_t*screen,*list;
	uint64_t old_generation,old_id;

	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"an accessibility recycler window is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	list=lv_obj_create(screen);
	lv_obj_set_pos(list,8,8);
	lv_obj_set_size(list,280,80);
	lv_obj_set_style_pad_all(list,0,0);
	lv_obj_update_layout(screen);
	state=aux_m3_recycler_create(list,&model);
	lv_obj_update_layout(screen);
	check(state!=NULL&&aux_lv_window_present(window)==0&&mock.accessibility_sets==1,
		"an accessibility recycler publishes its initial snapshot");
	node=published_node("row-0",GUI_ACCESSIBILITY_ROLE_BUTTON);
	old_generation=mock.accessibility_sets;
	old_id=node?node->id:0;
	check(node!=NULL,"the initial recycler row is named in the accessibility snapshot");
	check(state&&aux_m3_recycler_scroll_to_key(state,50,0)==0,
		"scrolling the recycler rebinds its visible holders");
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	window_fake_accessibility_action_generation(
		&mock,old_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0,old_generation
	);
	check(aux_lv_window_dispatch_input(window)==0&&fixture.activations==0,
		"an old legal generation cannot activate a rebound holder after a non-publishing read");
	if(state)aux_m3_recycler_destroy(state);
	lv_obj_delete(list);
	aux_lv_window_destroy(window);
}

static lv_obj_t*recycler_holder(lv_obj_t*object,uint64_t key){
	for(int32_t i=0;i<lv_obj_get_child_count(object);i++){
		lv_obj_t*holder=lv_obj_get_child(object,i);
		uint64_t current;
		if(aux_m3_recycler_item(holder,NULL,&current,NULL)==0&&current==key)return holder;
	}
	return NULL;
}

static bool recycler_has_key(lv_obj_t*object,uint64_t key){
	return recycler_holder(object,key)!=NULL;
}

static bool recycler_has_ticket(lv_obj_t*object,uint64_t ticket){
	for(int32_t i=0;i<lv_obj_get_child_count(object);i++){
		lv_obj_t*holder=lv_obj_get_child(object,i);
		if(aux_m3_recycler_ticket_valid(holder,ticket))return true;
	}
	return false;
}

static aux_m3_recycler_model recycler_model(recycler_fixture*fixture){
	return (aux_m3_recycler_model){
		.count=fixture->count,.epoch=1,.revision=1,
		.min_height=fixture->variable?32:40,
		.estimate_height=fixture->variable?40:40,
		.max_height=fixture->variable?64:40,
		.gap=0,.layout_revision=1,
		.key_at=recycler_key,.find=recycler_find,
		.measure=fixture->variable?recycler_measure:NULL,
		.create=recycler_create,.bind=recycler_bind,.unbind=recycler_unbind,
		.destroy=recycler_destroy,.opaque=fixture,
	};
}

static __attribute__((noinline)) void test_recycler(lv_obj_t*screen){
	recycler_fixture fixture={.count=100000};
	recycler_fixture bad={0};
	aux_m3_recycler_model model=recycler_model(&fixture),changed;
	aux_m3_recycler*state;
	lv_obj_t*list;
	unsigned created;
	uint64_t old_ticket=0;
	int saved;

	list=lv_obj_create(screen);
	lv_obj_set_pos(list,8,220);
	lv_obj_set_size(list,200,200);
	lv_obj_set_style_pad_all(list,0,0);
	state=aux_m3_recycler_create(list,&model);
	lv_obj_update_layout(list);
	check(state&&aux_m3_recycler_holder_count(state)<=128&&
		aux_m3_recycler_bound_count(state)<=aux_m3_recycler_holder_count(state),
		"recycler bounds holders independently of a 100000 item model");
	check(state&&recycler_has_key(list,1)&&!recycler_has_key(list,100000),
		"recycler binds the initial viewport by stable key");
	if(state&&lv_obj_get_child_count(list)>0)
		(void)aux_m3_recycler_item(lv_obj_get_child(list,0),NULL,NULL,&old_ticket);
	created=fixture.creates;
	check(state&&aux_m3_recycler_scroll_to_key(state,50000,0)==0&&
		recycler_has_key(list,50000)&&fixture.creates==created&&fixture.destroys==0,
		"a distant ID jump rebinds the pool without visiting intermediate rows");
	check(old_ticket&&!recycler_has_ticket(list,old_ticket),
		"a retired holder ticket cannot authorize a late result");
	check(state&&aux_m3_recycler_scroll_to_key(state,1,0)==0&&
		recycler_has_key(list,1)&&fixture.creates==created,
		"returning to an anchor reuses the same holders");
	if(state){
		fixture.scroll=list,fixture.updates++;
		check(aux_m3_recycler_update(state,0)==0&&fixture.kept&&
			recycler_has_key(list,101)&&!recycler_has_key(list,1),
			"a scroll within bind waits until the row is bound");
		(void)aux_m3_recycler_scroll_to_key(state,1,0);
	}
	if(state&&lv_obj_get_child_count(list)>0){
		lv_obj_t*holder=lv_obj_get_child(list,0);
		lv_obj_add_state(holder,LV_STATE_CHECKED|LV_STATE_FOCUSED|LV_STATE_PRESSED|
			LV_STATE_USER_1);
		(void)aux_m3_recycler_scroll_to_key(state,50000,0);
		check(!lv_obj_has_state(holder,LV_STATE_CHECKED|LV_STATE_FOCUSED|
			LV_STATE_PRESSED|LV_STATE_USER_1),
			"recycled holders clear focus and interaction state");
	}
	if(state&&aux_m3_recycler_scroll_to_key(state,1,0)==0){
		lv_group_t*group=lv_group_create();
		lv_obj_t*holder=recycler_holder(list,3);
		uint64_t before=0,after=0,key=0;
		if(holder){
			lv_obj_remove_flag(holder,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
			lv_group_add_obj(group,holder);
			lv_group_focus_obj(holder);
			(void)aux_m3_recycler_item(holder,NULL,NULL,&before);
		}
		changed=model,changed.revision=2;
		check(holder&&aux_m3_recycler_set_model(state,&changed)==0&&
			aux_m3_recycler_item(holder,NULL,&key,&after)==0&&key==3&&after!=before&&
			lv_group_get_focused(group)==holder&&!lv_obj_has_flag(holder,LV_OBJ_FLAG_HIDDEN),
			"a refresh keeps the focus on the same row under a new ticket");
		check(aux_m3_recycler_scroll_to_key(state,50000,0)==0&&holder&&
			!lv_obj_get_group(holder)&&!lv_group_get_focused(group),
			"a focused row that leaves the view gives the focus up");
		lv_group_delete(group);
	}

	fixture.count=128,fixture.variable=true;
	changed=recycler_model(&fixture),changed.epoch=2,changed.revision=2;
	check(state&&aux_m3_recycler_set_model(state,&changed)==0&&
		aux_m3_recycler_holder_count(state)<=128&&recycler_has_key(list,1),
		"a new revision rebinds fixed slots with measured variable heights");
	if(state){
		(void)aux_m3_recycler_scroll_to_key(state,128,0);
		check(recycler_has_key(list,128),"measuring row heights recomputes the end range");
	}
	if(state){
		bad=(recycler_fixture){.count=128,.variable=true,.fail_bind=true};
		aux_m3_recycler_model failed=recycler_model(&bad);
		failed.epoch=3,failed.revision=3;
		errno=0;
		int failed_result=aux_m3_recycler_set_model(state,&failed),failed_errno=errno;
		check(failed_result<0&&failed_errno==EIO&&recycler_has_key(list,128),
			"a failed model replacement restores the old visible snapshot");
	}
	if(state){
		/* A failed bind may have used the replacement adapter for one holder. */
		aux_m3_recycler_destroy(state);
		check(fixture.destroys+bad.destroys==fixture.creates&&
			fixture.unbinds+bad.unbinds+fixture.updates==fixture.binds+bad.binds,
			"each recycler bind is unbound once and each holder is destroyed once");
	}
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=1000};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	state=aux_m3_recycler_create(list,&model);
	unsigned small_creates=fixture.creates,small_measures=fixture.measures;
	if(state)aux_m3_recycler_destroy(state);
	lv_obj_delete(list);
	fixture=(recycler_fixture){.count=100000};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	state=aux_m3_recycler_create(list,&model);
	check(state&&fixture.creates==small_creates&&fixture.measures==small_measures,
		"100000 rows keep the same holder and measurement resource bound as 1000");
	printf("recycler resources: 1000 creates=%u measures=%u; 100000 creates=%u measures=%u\n",
		small_creates,small_measures,fixture.creates,fixture.measures);
	if(state)aux_m3_recycler_destroy(state);
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=SIZE_MAX};
	model=recycler_model(&fixture),model.count=SIZE_MAX;
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	errno=0,state=aux_m3_recycler_create(list,&model),saved=errno;
	check(!state&&saved==EOVERFLOW,"SIZE_MAX model fails before the policy count limit");
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=1000000};
	model=recycler_model(&fixture),model.min_height=1,model.estimate_height=1,model.max_height=1;
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	errno=0,state=aux_m3_recycler_create(list,&model),saved=errno;
	check(!state&&saved==E2BIG,"a viewport needing more than 128 holders fails cleanly");
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=16,.zero_key=true};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	errno=0,state=aux_m3_recycler_create(list,&model),saved=errno;
	check(!state&&saved==EINVAL,"a zero stable ID rejects the model without a partial viewport");
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=16,.duplicate_key=true};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	errno=0,state=aux_m3_recycler_create(list,&model),saved=errno;
	check(!state&&saved==EEXIST,"duplicate stable IDs reject the model");
	lv_obj_delete(list);

	fixture=(recycler_fixture){.count=64};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	state=aux_m3_recycler_create(list,&model);
	if(state){
		unsigned creates_before=fixture.creates;
		lv_obj_delete(list);
		check(fixture.destroys==creates_before&&fixture.unbinds==fixture.binds,
			"deleting the parent tears down holders before late callbacks can run");
		aux_m3_recycler_destroy(state);
	}else check(false,"parent deletion fixture creates a recycler");

	fixture=(recycler_fixture){.count=100,.fail_create=true};
	model=recycler_model(&fixture);
	list=lv_obj_create(screen),lv_obj_set_size(list,200,200),lv_obj_update_layout(list);
	errno=0,state=aux_m3_recycler_create(list,&model),saved=errno;
	check(!state&&saved==ENOMEM&&lv_obj_get_child_count(list)==0,
		"a failed holder create removes the provisional tail and leaves no partial list");
	lv_obj_delete(list);
}

static void mock_reset(void);
static void dispatch_window_key(aux_lv_window*window,uint16_t code,int32_t value);

static unsigned switch_changes;

static const struct window_accessibility_node*published_node(const char*name,uint32_t role){
	return window_fake_accessibility_find(&mock,name,role);
}

static void switch_changed(lv_event_t*event){
	(void)event;
	switch_changes++;
}

static void accessibility_action(aux_lv_window*window,uint64_t id,uint32_t action,int64_t value){
	window_fake_accessibility_action(&mock,id,action,value);
	(void)aux_lv_window_dispatch_input(window);
}

static void endless_animation(void*object,int32_t value){
	(void)object;
	(void)value;
}

/* An LVGL window that says nothing of itself is read by its objects, and acted on through them. */
static __attribute__((noinline)) void test_accessibility_bridge(void){
	struct aux_lv_window_create options={
		.width=320,
		.height=400,
		.title="Bridge",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	const struct window_accessibility_node*node;
	uint64_t save_id=0,wifi_id=0,slider_id=0;
	unsigned clicks=button_clicks,trees;
	aux_lv_window*window;
	lv_obj_t*screen,*button,*row,*toggle,*slider,*label;
	lv_anim_t endless;

	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"an accessible LVGL window is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),LV_SYMBOL_SAVE " Save");
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),LV_SYMBOL_CLOSE);
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),"\xC3\x97");
	check(aux_lv_set_accessible_name(button,"Multiply")==0,"an object takes a name to be read by");
	row=lv_obj_create(screen);
	lv_obj_set_size(row,280,60);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_label_set_text(lv_label_create(row),"Wi-Fi");
	toggle=lv_switch_create(row);
	lv_obj_add_event_cb(toggle,switch_changed,LV_EVENT_VALUE_CHANGED,NULL);
	slider=lv_slider_create(screen);
	lv_slider_set_range(slider,0,10);
	lv_slider_set_value(slider,3,LV_ANIM_OFF);
	label=lv_label_create(screen);
	lv_label_set_text(label,"Network");
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),"Hidden");
	lv_obj_add_flag(button,LV_OBJ_FLAG_HIDDEN);
	lv_obj_update_layout(screen);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&mock.accessibility_sets==1&&
		published_node("Bridge",GUI_ACCESSIBILITY_ROLE_WINDOW)==&mock.accessibility_nodes[0],
		"an LVGL window publishes its tree under a window node after its first frame");
	if((node=published_node("Save",GUI_ACCESSIBILITY_ROLE_BUTTON)))save_id=node->id;
	if((node=published_node("Wi-Fi",GUI_ACCESSIBILITY_ROLE_CHECKBOX)))wifi_id=node->id;
	check(save_id&&published_node("Close",GUI_ACCESSIBILITY_ROLE_BUTTON)&&wifi_id&&
		published_node("Network",GUI_ACCESSIBILITY_ROLE_LABEL)&&
		published_node("Multiply",GUI_ACCESSIBILITY_ROLE_BUTTON)&&
		!published_node("Save",GUI_ACCESSIBILITY_ROLE_LABEL)&&
		!published_node("Hidden",GUI_ACCESSIBILITY_ROLE_BUTTON),
		"buttons take their name, label or icon, a switch the text beside it, hidden objects stay out");
	for(size_t index=0;index<mock.accessibility_count;index++)
		if(mock.accessibility_nodes[index].role==GUI_ACCESSIBILITY_ROLE_SLIDER){
			node=&mock.accessibility_nodes[index];
			slider_id=node->id;
			check((node->flags&WINDOW_ACCESSIBILITY_NODE_NUMERIC)&&node->value_now==3&&
				node->value_maximum==10&&node->value_step==1,
				"a slider is published with its range and value");
		}
	check(slider_id!=0,"a slider becomes a node");
	accessibility_action(window,save_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(button_clicks==clicks+1,"activating a button node clicks the LVGL button");
	{
		unsigned before=button_clicks;
		window_fake_accessibility_action_generation(&mock,save_id,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0,0);
		check(aux_lv_window_dispatch_input(window)==0&&button_clicks==before,
			"an action from an invalidated accessibility snapshot cannot activate a rebound holder");
	}
	accessibility_action(window,wifi_id,WINDOW_ACCESSIBILITY_ACTION_TOGGLE,0);
	check(lv_obj_has_state(toggle,LV_STATE_CHECKED)&&switch_changes==1,
		"toggling a switch node flips the switch and tells its listeners");
	accessibility_action(window,slider_id,WINDOW_ACCESSIBILITY_ACTION_INCREMENT,0);
	check(lv_slider_get_value(slider)==4,"incrementing a slider node moves the slider a step");
	accessibility_action(window,UINT64_C(0x5150),WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(button_clicks==clicks+1,"an action on a node the tree does not have does nothing");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&mock.accessibility_sets==2&&
		(node=published_node("Wi-Fi",GUI_ACCESSIBILITY_ROLE_CHECKBOX))&&
		(node->state&GUI_ACCESSIBILITY_STATE_CHECKED),
		"what an action changed is published again once the period has passed");
	trees=mock.accessibility_sets;
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&mock.accessibility_sets==trees,
		"an unchanged tree is not published again");
	clicks=button_clicks;
	check(aux_lv_window_present_full(window)==0&&aux_lv_window_present_full(window)==0,
		"two frames in a row go out with the tree unchanged");
	accessibility_action(window,save_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(button_clicks==clicks+1&&mock.accessibility_sets==trees,
		"an action right after a frame that changed nothing works on the tree it was made for");
	clicks=button_clicks;
	lv_slider_set_value(slider,8,LV_ANIM_OFF);
	check(aux_lv_window_present_full(window)==0,"a frame with another tree goes out");
	window_fake_accessibility_action_generation(&mock,save_id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0,trees);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==clicks&&
		mock.accessibility_sets==trees+1U,
		"an action made for the tree before that frame is refused and the new tree published");
	/* Like the cursor of a focused field, which blinks for as long as the field is focused. */
	lv_anim_init(&endless);
	lv_anim_set_var(&endless,screen);
	lv_anim_set_exec_cb(&endless,endless_animation);
	lv_anim_set_duration(&endless,100);
	lv_anim_set_repeat_count(&endless,LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&endless);
	lv_label_set_text(label,"Offline");
	check(aux_lv_window_poll(window,1000)==0&&lv_anim_count_running()>0&&
		published_node("Offline",GUI_ACCESSIBILITY_ROLE_LABEL),
		"a change is published while an animation that never ends is running");
	lv_anim_delete(screen,endless_animation);
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_accessibility_containers(void){
	struct aux_lv_window_create options={
		.width=320,
		.height=400,
		.title="Details",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	const struct window_accessibility_node*group_node,*list_node,*node;
	aux_lv_window*window;
	lv_obj_t*screen,*group,*list,*button;

	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"a window with nested information is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	group=lv_obj_create(screen);
	lv_obj_remove_flag(group,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(group,280,300);
	lv_obj_set_flex_flow(group,LV_FLEX_FLOW_COLUMN);
	(void)aux_lv_set_accessible_name(group,"Summary");
	lv_label_set_text(lv_label_create(group),"Network status");
	list=lv_obj_create(group);
	lv_obj_set_size(list,240,180);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	(void)aux_lv_set_accessible_name(list,"Connections");
	lv_label_set_text(lv_label_create(list),"Connected to eth0");
	button=lv_button_create(list);
	lv_label_set_text(lv_label_create(button),"Disconnect");
	lv_obj_update_layout(screen);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0,"nested information is presented");
	group_node=published_node("Summary",GUI_ACCESSIBILITY_ROLE_GROUP);
	list_node=published_node("Connections",GUI_ACCESSIBILITY_ROLE_LIST);
	check(group_node&&list_node&&list_node->parent_id==group_node->id,
		"structural containers retain their hierarchy");
	node=published_node("Network status",GUI_ACCESSIBILITY_ROLE_LABEL);
	check(node&&group_node&&node->parent_id==group_node->id,
		"a group publishes its informational labels");
	node=published_node("Connected to eth0",GUI_ACCESSIBILITY_ROLE_LABEL);
	check(node&&list_node&&node->parent_id==list_node->id,
		"a scrollable list publishes its informational labels");
	check(published_node("Disconnect",GUI_ACCESSIBILITY_ROLE_BUTTON)&&
		!published_node("Disconnect",GUI_ACCESSIBILITY_ROLE_LABEL),
		"a button still consumes its label as its accessible name");
	aux_lv_window_destroy(window);
}

/* These fixtures pin the two stage-1 regressions in the old LVGL collector. */
static __attribute__((noinline)) void test_accessibility_stage1_red(void){
	struct aux_lv_window_create options={
		.width=320,
		.height=240,
		.title="Stage one",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	const struct window_accessibility_node*node;
	aux_lv_window*window;
	lv_obj_t*screen,*button,*hidden,*sentinel,*label,*first,*second,*child;
	unsigned before;
	uint64_t child_id;
	bool leaked=false;

	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	label_clicks=0;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"stage-one regression window is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),"Visible action");
	hidden=lv_obj_create(button);
	lv_obj_add_flag(hidden,LV_OBJ_FLAG_HIDDEN);
	sentinel=lv_label_create(hidden);
	lv_label_set_text(sentinel,"hidden sentinel");
	label=lv_label_create(screen);
	lv_label_set_text(label,"Actionless");
	lv_obj_add_event_cb(label,label_clicked,LV_EVENT_CLICKED,NULL);
	first=lv_obj_create(screen);
	second=lv_obj_create(screen);
	lv_obj_set_size(first,280,100);
	lv_obj_set_size(second,280,100);
	lv_label_set_text(lv_label_create(second),"Second parent");
	child=lv_button_create(first);
	lv_label_set_text(lv_label_create(child),"Reparent");
	lv_obj_set_pos(first,8,8);
	lv_obj_set_pos(second,8,8);
	lv_obj_set_pos(child,20,80);
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0&&mock.accessibility_sets==1,
		"stage-one regression tree is published");
	for(size_t index=0;index<mock.accessibility_count;index++){
		node=&mock.accessibility_nodes[index];
		if(node->role==WINDOW_ACCESSIBILITY_ROLE_BUTTON&&node->name_length&&
			node->name_offset+node->name_length<=sizeof(mock.accessibility_text)&&
			strstr(mock.accessibility_text+node->name_offset,"hidden sentinel"))leaked=true;
	}
	check(!leaked,"a hidden container does not lend its label to a visible button");
	node=window_fake_accessibility_find(&mock,"Actionless",WINDOW_ACCESSIBILITY_ROLE_LABEL);
	check(node!=NULL,"the actionless label is published");
	if(node){
		window_fake_accessibility_action(
			&mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
		);
		check(aux_lv_window_dispatch_input(window)==0&&label_clicks==0,
			"an action not advertised by a node does not reach its object");
	}
	node=window_fake_accessibility_find(&mock,"Reparent",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	child_id=node?node->id:0;
	uint64_t old_parent=node?node->parent_id:0;
	before=mock.accessibility_sets;
	if(lv_obj_is_valid(child)&&lv_obj_is_valid(second)){
		lv_obj_set_parent(child,second);
		lv_obj_set_pos(child,20,80);
		lv_obj_update_layout(screen);
	}
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		aux_lv_window_present_full(window)==0,
		"same-frame reparent presents");
	node=window_fake_accessibility_find(&mock,"Reparent",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	check(mock.accessibility_sets==before+1,"same-frame reparent publishes a new snapshot");
	check(child_id&&node&&node->id==child_id&&node->parent_id!=old_parent,
		"same-frame reparent changes the published parent");
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_accessibility_stage1_semantics(void){
	struct aux_lv_window_create options={
		.width=360,
		.height=480,
		.title="Stage one semantics",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	static char label255[256],label256[257];
	const struct window_accessibility_node*node;
	aux_lv_window*window;
	lv_obj_t*screen,*button,*decorative,*fake,*stale,*replacement,*table;
	lv_obj_t*outer,*inner,*empty_clickable,*no_handler,*second_table,*outside;
	lv_obj_t*fanout,*control_fanout,*password_field,*terminal;
	uint64_t old_id,old_row_id,shape_row_id,old_generation,inner_id,focus_row_id;
	uint32_t selected_row,selected_column;
	aux_lv_accessibility*direct_accessibility;
	static char root_title[WINDOW_TITLE_MAX];
	unsigned before,clicks;

	mock_reset();
	mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	table_changes=0;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"stage-one semantic window is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	button=lv_button_create(screen);
	lv_label_set_text(lv_label_create(button),"Original");
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	outer=lv_button_create(screen);
	lv_label_set_text(lv_label_create(outer),"Outer");
	inner=lv_button_create(outer);
	lv_label_set_text(lv_label_create(inner),"Inner");
	lv_obj_add_event_cb(inner,nested_button_clicked,LV_EVENT_CLICKED,NULL);
	empty_clickable=lv_obj_create(screen);
	lv_obj_add_flag(empty_clickable,LV_OBJ_FLAG_CLICKABLE);
	no_handler=lv_button_create(screen);
	errno=0;
	check(aux_lv_set_accessible_role(empty_clickable,GUI_ACCESSIBILITY_ROLE_IMAGE)<0&&errno==EINVAL,
		"a clickable object cannot be declared a decorative image");
	errno=0;
	check(aux_lv_set_accessible_role(no_handler,GUI_ACCESSIBILITY_ROLE_MENU_ITEM)<0&&errno==EINVAL,
		"a button without an activate handler cannot become a menu item");
	decorative=lv_obj_create(screen);
	lv_obj_set_size(decorative,40,40);
	lv_obj_remove_flag(decorative,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_CLICK_FOCUSABLE);
	check(aux_lv_set_accessible_name(decorative,"Logo")==0&&
		aux_lv_set_accessible_role(decorative,GUI_ACCESSIBILITY_ROLE_IMAGE)==0,
		"a named decorative object accepts the image role");
	check(aux_lv_set_accessible_role(lv_obj_create(screen),GUI_ACCESSIBILITY_ROLE_LIST)==0,
		"a container takes the list role before it has rows");
	terminal=lv_obj_create(screen);
	lv_obj_remove_flag(terminal,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(lv_label_create(terminal),"$ ls");
	check(aux_lv_set_accessible_name(terminal,"Output")==0&&
		aux_lv_set_accessible_role(terminal,GUI_ACCESSIBILITY_ROLE_TERMINAL)==0,
		"a drawn container accepts the terminal role");
	fake=lv_label_create(screen);
	lv_label_set_text(fake,"Fake slider");
	errno=0;
	check(aux_lv_set_accessible_role(fake,GUI_ACCESSIBILITY_ROLE_SLIDER)<0&&errno==EINVAL,
		"a role override cannot invent slider behavior");
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"stage-one semantic tree is published");
	check(window_fake_accessibility_find(&mock,"Logo",WINDOW_ACCESSIBILITY_ROLE_IMAGE)!=NULL,
		"the named image is published with no actions");
	node=window_fake_accessibility_find(&mock,"Output",WINDOW_ACCESSIBILITY_ROLE_TERMINAL);
	check(node&&node->value_length==4&&
		!memcmp(mock.accessibility_text+node->value_offset,"$ ls",4)&&
		!window_fake_accessibility_find(&mock,"$ ls",WINDOW_ACCESSIBILITY_ROLE_LABEL),
		"a terminal reads the text of its label as its value");
	check(window_fake_accessibility_find(&mock,"Outer",WINDOW_ACCESSIBILITY_ROLE_BUTTON)!=NULL&&
		window_fake_accessibility_find(&mock,"Outer Inner",WINDOW_ACCESSIBILITY_ROLE_BUTTON)==NULL,
		"a parent control does not collect a nested control label");
	node=window_fake_accessibility_find(&mock,"Original",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	old_id=node?node->id:0;
	check(old_id!=0,"the original button has a stable semantic ID");
	check(aux_lv_set_accessible_name(button,"Renamed")==0,"metadata-only rename succeeds");
	before=mock.accessibility_sets;
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&mock.accessibility_sets==before+1&&
		window_fake_accessibility_find(&mock,"Renamed",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a metadata-only rename wakes and republishes the tree");
	check(aux_lv_set_accessible_role(button,GUI_ACCESSIBILITY_ROLE_BUTTON)==0,
		"an explicit native role override is accepted");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		(node=window_fake_accessibility_find(&mock,"Renamed",WINDOW_ACCESSIBILITY_ROLE_BUTTON))&&
		node->actions==(
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE)),
		"a role override does not add actions");
	check(aux_lv_set_accessible_role(button,GUI_ACCESSIBILITY_ROLE_MENU_ITEM)==0,
		"a button can be presented as a menu item");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		window_fake_accessibility_find(&mock,"Renamed",GUI_ACCESSIBILITY_ROLE_MENU_ITEM),
		"the menu item role keeps the button actions");
	node=window_fake_accessibility_find(&mock,"Renamed",GUI_ACCESSIBILITY_ROLE_MENU_ITEM);
	old_id=node?node->id:0;
	lv_group_remove_obj(button);
	window_fake_accessibility_action(&mock,old_id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
	check(aux_lv_window_dispatch_input(window)==0&&
		lv_group_get_focused(lv_group_get_default())==button,
		"a focus action adds an ungrouped control to the window group");
	{
		aux_lv_accessibility*isolated=aux_lv_accessibility_create("isolated");
		uint64_t isolated_generation=0;
		const struct window_accessibility_node*isolated_node;
		struct window_event isolated_event={0};
		check(isolated&&aux_lv_accessibility_sync(
			isolated,screen,aux_lv_window_client(window),true)>0&&
			(isolated_node=window_fake_accessibility_find(
				&mock,"Renamed",GUI_ACCESSIBILITY_ROLE_MENU_ITEM)),
			"an isolated accessibility publisher prepares the no-group focus case");
		if(isolated)isolated_generation=mock.accessibility_sets;
		lv_group_remove_obj(button);
		if(isolated&&isolated_node){
			isolated_event.version=WINDOW_ABI_VERSION;
			isolated_event.type=WINDOW_EVENT_ACCESSIBILITY_ACTION;
			isolated_event.accessibility=(struct window_event_accessibility){
				.snapshot_generation=isolated_generation,
				.node_id=isolated_node->id,
				.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
			};
			errno=0;
			check(aux_lv_accessibility_perform(
				isolated,screen,NULL,&isolated_event
			)<0&&errno==ENOTSUP,
				"a focus action without an object or window group fails explicitly");
		}
		lv_group_add_obj(lv_group_get_default(),button);
		aux_lv_accessibility_destroy(isolated);
	}
	old_generation=mock.accessibility_sets;
	check(aux_lv_set_accessible_name(button,"Generation changed")==0,
		"a metadata change creates a stale-action fixture");
	clicks=button_clicks;
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		window_fake_accessibility_find(&mock,"Generation changed",GUI_ACCESSIBILITY_ROLE_MENU_ITEM),
		"the changed generation is published before stale dispatch");
	window_fake_accessibility_action_generation(
		&mock,old_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0,old_generation
	);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==clicks,
		"an action from an old snapshot generation is rejected");
	inner_id=0;
	for(size_t index=0;index<mock.accessibility_count;index++)
		if(mock.accessibility_nodes[index].role==GUI_ACCESSIBILITY_ROLE_BUTTON&&
			mock.accessibility_nodes[index].name_length&&
			!memcmp(mock.accessibility_text+mock.accessibility_nodes[index].name_offset,
				"Inner",5U))inner_id=mock.accessibility_nodes[index].id;
	old_generation=mock.accessibility_sets;
	nested_button_clicks=0;
	lv_obj_add_flag(outer,LV_OBJ_FLAG_HIDDEN);
	window_fake_accessibility_action_generation(
		&mock,inner_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0,old_generation
	);
	check(aux_lv_window_dispatch_input(window)==0&&!nested_button_clicks,
		"an action under a hidden ancestor is rejected");
	lv_obj_remove_flag(outer,LV_OBJ_FLAG_HIDDEN);
	memset(label255,'x',252U);
	memcpy(label255+252U,"\xe2\x82\xac",3U);
	label255[sizeof(label255)-1U]=0;
	memset(label256,'y',sizeof(label256)-1U),label256[sizeof(label256)-1U]=0;
	check(aux_lv_set_accessible_name(button,label255)==0,"a 255-byte label is accepted");
	errno=0;
	check(aux_lv_set_accessible_name(button,label256)<0&&errno==E2BIG,
		"a 256-byte label is rejected");
	errno=0;
	check(aux_lv_set_accessible_name(button,"\xc3")<0&&errno==EILSEQ,
		"a truncated UTF-8 label is rejected");
	stale=lv_button_create(screen);
	lv_label_set_text(lv_label_create(stale),"Stale");
	lv_obj_add_event_cb(stale,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the stale action fixture is published");
	node=window_fake_accessibility_find(&mock,"Stale",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	old_id=node?node->id:0;
	clicks=button_clicks;
	lv_obj_delete(stale);
	replacement=lv_button_create(screen);
	lv_label_set_text(lv_label_create(replacement),"Stale");
	lv_obj_add_event_cb(replacement,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(screen);
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		(node=window_fake_accessibility_find(&mock,"Stale",WINDOW_ACCESSIBILITY_ROLE_BUTTON))&&
		node->id!=old_id,"deleting and rebuilding a control changes its ID");
	window_fake_accessibility_action(&mock,old_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==clicks,
		"an action for a deleted control has no callback");
	table=lv_table_create(screen);
	lv_obj_set_size(table,300,120);
	lv_table_set_col_cnt(table,1);
	lv_table_set_row_cnt(table,2);
	lv_table_set_cell_value(table,0,0,"One");
	lv_table_set_cell_value(table,1,0,"Two");
	lv_obj_add_event_cb(table,table_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_update_layout(screen);
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
		"the table action fixture is published");
	node=window_fake_accessibility_find(&mock,"One",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM);
	old_row_id=node?node->id:0;
	lv_table_set_cell_value(table,0,0,"Two");
	lv_table_set_cell_value(table,1,0,"One");
	table_changes=0;
	window_fake_accessibility_action(&mock,old_row_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(aux_lv_window_dispatch_input(window)==0&&!table_changes,
		"an action is rejected when table contents changed before a reread");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		(node=window_fake_accessibility_find(&mock,"One",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM))&&
		node->id!=old_row_id,"reordering table rows changes their IDs");
	/* Keep the same cell stream while changing only the table shape. */
	lv_table_set_col_cnt(table,1);
	lv_table_set_row_cnt(table,1);
	lv_table_set_cell_value(table,0,0,"Shape");
	lv_obj_update_layout(screen);
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
			(node=window_fake_accessibility_find(&mock,"Shape",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM)),
			"the shape baseline row is published");
	shape_row_id=node?node->id:0;
	lv_table_set_col_cnt(table,2);
	lv_table_set_row_cnt(table,1);
	lv_table_set_cell_value(table,0,0,"Shape");
	lv_table_set_cell_value(table,0,1,"");
	lv_obj_update_layout(screen);
	table_changes=0;
	window_fake_accessibility_action(&mock,shape_row_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(aux_lv_window_dispatch_input(window)==0&&!table_changes,
		"an action from the old table shape is rejected before reread");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
			(node=window_fake_accessibility_find(&mock,"Shape",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM))&&
			node->id!=shape_row_id,
			"changing only table shape changes the same row ID");
	old_row_id=node?node->id:old_row_id;
	table_changes=0;
	lv_obj_delete(table);
	table=lv_table_create(screen);
	lv_obj_set_size(table,300,120);
	lv_table_set_col_cnt(table,1);
	lv_table_set_row_cnt(table,1);
	lv_table_set_cell_value(table,0,0,"One");
	lv_obj_add_event_cb(table,table_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the rebuilt table frame is presented");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		(node=window_fake_accessibility_find(&mock,"One",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM))&&
		node->id!=old_row_id,
		"deleting and rebuilding a table changes its row IDs");
	window_fake_accessibility_action(&mock,old_row_id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	check(aux_lv_window_dispatch_input(window)==0&&!table_changes,
		"an action for a deleted table row has no callback");
	lv_table_set_row_cnt(table,100);
	for(uint32_t row=0;row<100;row++){
		char row_name[32];
		snprintf(row_name,sizeof(row_name),"Row %u",row);
		lv_table_set_cell_value(table,row,0,row_name);
	}
	lv_obj_set_height(table,120);
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the table focus frame is presented");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
		"the table focus fixture is published");
	node=window_fake_accessibility_find(&mock,"Row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM);
	focus_row_id=node?node->id:0;
	check(focus_row_id&&node->actions&GUI_ACCESSIBILITY_ACTION_BIT(
		GUI_ACCESSIBILITY_ACTION_FOCUS),"a distant table row advertises focus");
	window_fake_accessibility_action(&mock,focus_row_id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
	check(aux_lv_window_dispatch_input(window)==0,"the table focus action is dispatched");
	lv_table_get_selected_cell(table,&selected_row,&selected_column);
	check(selected_row==50&&
		selected_column==0&&lv_obj_get_scroll_y(table)>0,
		"focusing a table row selects and scrolls that row into view");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		(node=window_fake_accessibility_find(&mock,"Row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM))&&
		(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED),
		"the focused table row is marked focused in the next tree");
	{
		lv_obj_t*mutation_table=lv_table_create(screen);
		lv_obj_set_size(mutation_table,300,120);
		lv_table_set_col_cnt(mutation_table,1);
		lv_table_set_row_cnt(mutation_table,100);
		for(uint32_t row=0;row<100;row++){
			char row_name[32];
			snprintf(row_name,sizeof(row_name),"Mutate row %u",row);
			lv_table_set_cell_value(mutation_table,row,0,row_name);
		}
		lv_obj_add_event_cb(mutation_table,table_focus_mutation,LV_EVENT_FOCUSED,NULL);
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"the table focus mutation fixture is published");
		node=window_fake_accessibility_find(&mock,"Mutate row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM);
		table_focus_mutation_mode=1;
		if(node)window_fake_accessibility_action(&mock,node->id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
		check(aux_lv_window_dispatch_input(window)==0&&lv_obj_is_valid(mutation_table),
			"a focus callback shrinking a table is rejected without stale row access");
		table_focus_mutation_mode=0;
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
			!window_fake_accessibility_find(&mock,"Mutate row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM),
			"a shrunken table rereads without its removed row");
		lv_obj_delete(mutation_table);
	}
	{
		lv_obj_t*deleted_table=lv_table_create(screen);
		lv_obj_set_size(deleted_table,300,120);
		lv_table_set_col_cnt(deleted_table,1);
		lv_table_set_row_cnt(deleted_table,100);
		for(uint32_t row=0;row<100;row++){
			char row_name[32];
			snprintf(row_name,sizeof(row_name),"Delete row %u",row);
			lv_table_set_cell_value(deleted_table,row,0,row_name);
		}
		lv_obj_add_event_cb(deleted_table,table_focus_mutation,LV_EVENT_FOCUSED,NULL);
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"the table focus deletion fixture is published");
		node=window_fake_accessibility_find(&mock,"Delete row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM);
		table_focus_mutation_mode=2;
		if(node)window_fake_accessibility_action(&mock,node->id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
		check(aux_lv_window_dispatch_input(window)==0&&!lv_obj_is_valid(deleted_table),
			"a focus callback deleting a table leaves no dangling access");
		table_focus_mutation_mode=0;
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
			!window_fake_accessibility_find(&mock,"Delete row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM),
			"a deleted table rereads without its stale rows");
	}
	{
		second_table=lv_table_create(screen);
		outside=lv_button_create(screen);
		uint64_t second_row_id=0;
		lv_obj_set_size(second_table,300,120);
		lv_table_set_col_cnt(second_table,1);
		lv_table_set_row_cnt(second_table,1);
		lv_table_set_cell_value(second_table,0,0,"Other table");
		lv_obj_set_size(outside,120,40);
		lv_label_set_text(lv_label_create(outside),"Outside");
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"the multiple-table focus fixture is published");
		for(size_t index=0;index<mock.accessibility_count;index++)
			if(mock.accessibility_nodes[index].role==WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM&&
				mock.accessibility_nodes[index].name_length&&
				!memcmp(mock.accessibility_text+mock.accessibility_nodes[index].name_offset,
					"Other table",11U))second_row_id=mock.accessibility_nodes[index].id;
		check(second_row_id!=0,"the second table row is published");
		window_fake_accessibility_action(&mock,second_row_id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
		check(aux_lv_window_dispatch_input(window)==0,"the second table row focus is dispatched");
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"the second table focus frame is published");
		{
			unsigned int focused=0;
			for(size_t index=0;index<mock.accessibility_count;index++)
				if(mock.accessibility_nodes[index].state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)focused++;
			check(focused==1,
				"only one table row is focused after focusing a second table");
		}
		lv_group_add_obj(lv_group_get_default(),outside);
		lv_group_focus_obj(outside);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"focus can leave the table through the LVGL group");
		{
			unsigned int focused=0,row_focused=0;
			const struct window_accessibility_node*outside_node=
				window_fake_accessibility_find(&mock,"Outside",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
			for(size_t index=0;index<mock.accessibility_count;index++)
				if(mock.accessibility_nodes[index].state&WINDOW_ACCESSIBILITY_STATE_FOCUSED){
					focused++;
					if(mock.accessibility_nodes[index].role==WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM)
						row_focused++;
				}
			check(focused==1&&row_focused==0&&outside_node&&
				(outside_node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED),
				"a table row is not left focused after Tab moves outside");
		}
	}
	{
		/* Hide the earlier controls so spatial navigation stays in this fixture. */
		lv_obj_add_flag(button,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(outer,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(inner,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(decorative,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(fake,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(stale,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(replacement,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(table,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(second_table,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(outside,LV_OBJ_FLAG_HIDDEN);
		lv_obj_t*scroller=lv_obj_create(screen);
		lv_obj_t*scroll_table=lv_table_create(scroller);
		lv_obj_set_size(scroller,300,120);
		lv_obj_add_flag(scroller,LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_size(scroll_table,300,120);
		lv_obj_set_pos(scroll_table,0,180);
		lv_table_set_col_cnt(scroll_table,1);
		lv_table_set_row_cnt(scroll_table,100);
		for(uint32_t row=0;row<100;row++){
			char row_name[32];
			snprintf(row_name,sizeof(row_name),"Move row %u",row);
			lv_table_set_cell_value(scroll_table,row,0,row_name);
		}
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
			"the keyboard table focus fixture is published");
		node=window_fake_accessibility_find(&mock,"Move row 0",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM);
		check(node!=NULL,"the keyboard table first row is published");
		if(node)window_fake_accessibility_action(&mock,node->id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0);
		check(aux_lv_window_dispatch_input(window)==0,
			"the keyboard table first row focus is dispatched");
		lv_obj_scroll_to_y(scroller,0,LV_ANIM_OFF);
		lv_obj_scroll_to_y(scroll_table,0,LV_ANIM_OFF);
		for(unsigned int row=0;row<50U;row++){
			dispatch_window_key(window,KEY_TAB,1);
			dispatch_window_key(window,KEY_TAB,0);
		}
		{
			uint32_t row,column;
			lv_table_get_selected_cell(scroll_table,&row,&column);
			check(row==50U&&column==0&&lv_obj_get_scroll_y(scroll_table)>0&&
				lv_obj_get_scroll_y(scroller)>0,
				"Tab focus keeps the selected table row and outer scroller in view");
		}
		{
			const struct window_accessibility_node*row50=window_fake_accessibility_find(
				&mock,"Move row 50",WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM
			);
			check(row50!=NULL,"the direction table distant row is published");
			if(row50)window_fake_accessibility_action(
				&mock,row50->id,WINDOW_ACCESSIBILITY_ACTION_FOCUS,0
			);
		}
		check(aux_lv_window_dispatch_input(window)==0,
			"the direction table distant row focus is dispatched");
		lv_obj_scroll_to_y(scroll_table,0,LV_ANIM_OFF);
		lv_obj_scroll_to_y(scroller,0,LV_ANIM_OFF);
		dispatch_window_key(window,KEY_DOWN,1);
		dispatch_window_key(window,KEY_DOWN,0);
		{
			uint32_t row,column;
			lv_table_get_selected_cell(scroll_table,&row,&column);
			check(row==51U&&column==0&&lv_obj_get_scroll_y(scroll_table)>0&&
				lv_obj_get_scroll_y(scroller)>0,
				"direction focus keeps the selected table row and outer scroller in view");
		}
		lv_obj_delete(scroller);
		lv_obj_remove_flag(button,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(outer,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(inner,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(decorative,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(fake,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(stale,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(replacement,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(table,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(second_table,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(outside,LV_OBJ_FLAG_HIDDEN);
	}
	check(aux_lv_set_accessible_name(button,"Retry")==0,"a retry metadata update is accepted");
	before=mock.accessibility_sets;
	mock.fail_method="AccessibilitySet";
	mock.fail_errno=EAGAIN;
	mock.fail_count=UINT_MAX;
	(void)aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS);
	check(mock.accessibility_sets==before&&
		!window_fake_accessibility_find(&mock,"Retry",GUI_ACCESSIBILITY_ROLE_MENU_ITEM),
		"a failed accessibility publish keeps the previous snapshot");
	mock.fail_method=NULL;
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		mock.accessibility_sets==before+1&&
		window_fake_accessibility_find(&mock,"Retry",GUI_ACCESSIBILITY_ROLE_MENU_ITEM),
		"a failed accessibility publish is retried without another frame");
	{
		lv_obj_t*deep=screen;
		for(unsigned depth=0;depth<70U;depth++){
			deep=lv_obj_create(deep);
			lv_obj_set_size(deep,120,120);
		}
		lv_label_set_text(lv_label_create(lv_button_create(deep)),"Deep");
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
			!window_fake_accessibility_find(&mock,"Deep",GUI_ACCESSIBILITY_ROLE_BUTTON),
			"an over-deep accessibility branch is dropped");
	}
	{
		static char placeholder[4098];
		const struct window_accessibility_node*field=NULL;
		memset(placeholder,'x',4095U);
		memcpy(placeholder+4095U,"\xc3\xa9",2U);
		placeholder[4097U]=0;
		lv_textarea_set_placeholder_text(lv_textarea_create(screen),placeholder);
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,"a long UTF-8 field is published");
		for(size_t index=0;index<mock.accessibility_count;index++)
			if(mock.accessibility_nodes[index].role==GUI_ACCESSIBILITY_ROLE_TEXT_FIELD&&
				mock.accessibility_nodes[index].name_length>=4095U){
				field=&mock.accessibility_nodes[index];
				break;
			}
		check(field&&field->name_length==4095U&&
			mock.accessibility_text[field->name_offset+field->name_length-1U]=='x',
			"automatic UTF-8 truncation stops at a code-point boundary");
	}
	password_field=lv_textarea_create(screen);
	lv_obj_set_size(password_field,180,40);
	lv_textarea_set_password_mode(password_field,true);
	{
		char*password=malloc(5002U);
		if(password){
			memset(password,'p',5001U),password[5001U]=0;
			lv_textarea_set_text(password_field,password);
			free(password);
		}
	}
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the password budget frame is presented");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		!window_fake_accessibility_find(&mock,"Text field",WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD),
		"an over-budget password length scan drops its branch");
	fanout=lv_button_create(screen);
	lv_obj_set_size(fanout,120,40);
	check(aux_lv_set_accessible_name(fanout,"Hidden fanout")==0,
		"a hidden-label fanout gets a semantic name");
	for(unsigned index=0;index<4100U;index++){
		lv_obj_t*hidden=lv_label_create(fanout);
		lv_label_set_text(hidden,"hidden sentinel");
		lv_obj_add_flag(hidden,LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the hidden fanout frame is presented");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		!window_fake_accessibility_find(&mock,"Hidden fanout",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a label fanout beyond the shared work budget drops its branch");
	lv_obj_delete(fanout);
	lv_obj_update_layout(screen);
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,
		"the hidden fanout fixture is removed before the control fanout test");
	control_fanout=lv_button_create(screen);
	lv_obj_set_size(control_fanout,120,40);
	check(aux_lv_set_accessible_name(control_fanout,"Control fanout")==0,
		"a control fanout gets a semantic name");
	for(unsigned index=0;index<4100U;index++)(void)lv_button_create(control_fanout);
	lv_obj_update_layout(screen);
	check(aux_lv_window_present_full(window)==0,"the control fanout frame is presented");
	check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0&&
		!window_fake_accessibility_find(&mock,"Control fanout",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a nested-control fanout consumes the shared work budget");
	{
		static char budget_label[256];
		unsigned anonymous=0;
		memset(budget_label,'b',sizeof(budget_label)-1U);
		budget_label[sizeof(budget_label)-1U]=0;
		for(unsigned index=0;index<500U;index++){
			lv_obj_t*budget_button=lv_button_create(screen);
			lv_label_set_text(lv_label_create(budget_button),budget_label);
		}
		lv_obj_update_layout(screen);
		check(aux_lv_window_poll(window,AUX_LV_TEST_SETTLE_MS)==0,"the text budget fixture is read");
		for(size_t index=0;index<mock.accessibility_count;index++)
			if(mock.accessibility_nodes[index].actions&&!mock.accessibility_nodes[index].name_length)anonymous++;
		check(!anonymous,"the text budget never publishes an unnamed action node");
	}
	check(packed_accessibility_text_valid(&mock),
		"every packed accessibility text span is valid UTF-8");
	memset(root_title,'r',sizeof(root_title)-2U);
	root_title[sizeof(root_title)-2U]=0xe2;
	root_title[sizeof(root_title)-1U]=0;
	direct_accessibility=aux_lv_accessibility_create(root_title);
	check(direct_accessibility!=NULL,"a direct accessibility producer accepts a bounded title");
	if(direct_accessibility){
		int direct_result=aux_lv_accessibility_sync(
			direct_accessibility,screen,aux_lv_window_client(window),true)==1&&
			packed_accessibility_text_valid(&mock);
		check(direct_result,
			"root title truncation leaves the packed text pool valid UTF-8");
		check(mock.accessibility_count&&mock.accessibility_nodes[0].name_length==
			sizeof(root_title)-2U,"root title truncation stops before an incomplete code point");
		aux_lv_accessibility_destroy(direct_accessibility);
	}
	aux_lv_window_destroy(window);
	{
		struct aux_lv_window_create no_group_options={
			.width=320,.height=240,.title="no-group-focus",
			.disable_keypad=true,.ops=&window_fake_ops,.ops_opaque=&mock,
		};
		aux_lv_window*no_group_window;
		const struct window_accessibility_node*no_group_node;
		mock_reset();
		mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
		no_group_window=aux_lv_window_create(&no_group_options);
		check(no_group_window!=NULL,"a no-group accessibility window is created");
		if(no_group_window){
			lv_obj_t*no_group_screen=aux_lv_window_screen(no_group_window);
			lv_obj_t*no_group_button=lv_button_create(no_group_screen);
			lv_label_set_text(lv_label_create(no_group_button),"No group");
			lv_obj_update_layout(no_group_screen);
			check(aux_lv_window_present_full(no_group_window)==0,
				"the no-group focus fixture is published");
			no_group_node=window_fake_accessibility_find(
				&mock,"No group",WINDOW_ACCESSIBILITY_ROLE_BUTTON
			);
			check(no_group_node&&!(no_group_node->actions&GUI_ACCESSIBILITY_ACTION_BIT(
				WINDOW_ACCESSIBILITY_ACTION_FOCUS)),
				"a window without a group does not advertise focus");
			aux_lv_window_destroy(no_group_window);
		}
	}
}

static void observe_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	unsigned*count=opaque;
	(void)window;
	(*count)++;
	observed_type=event->type;
}

static void mock_input_event(const struct window_event*event){
	window_fake_events(&mock,event,1);
}

static void mock_input(uint32_t type,uint32_t flags,int64_t local_x,int64_t local_y,
	uint32_t slot,uint32_t input_type,uint32_t input_code,int32_t input_value){
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=type,.flags=flags,
		.input={
			.local_x=local_x,.local_y=local_y,.slot=slot,
			.input_type=(uint16_t)input_type,
			.input_code=(uint16_t)input_code,.input_value=input_value,
		},
	});
}

static void mock_input_simple(uint32_t type){
	mock_input_event(&(struct window_event){.version=WINDOW_ABI_VERSION,.type=type});
}

/* Events the fake output delivered that the window has not read yet. */
static bool mock_event_pending(void){
	return mock.listener&&gui_window_client_has_events(mock.listener);
}

/* An output as the kernel's virtual display offers it: rows padded past their pixels. */
static void mock_reset(void){
	window_fake_fini(&mock);
	window_fake_init(&mock,1024,768);
	mock.caps.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS;
	mock.caps.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888);
	mock.create_id=42;
	mock.stride_pad=16;
}

static void test_volume_keys_need_opt_in(void){
	struct aux_lv_window_create options={
		.width=320,.height=240,.title="lvgl-volume-scope",
		.start_hidden=true,.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	aux_lv_window*window=aux_lv_window_create(&options);
	lv_group_t*group;
	lv_obj_t*first,*second;
	if(!window){check(false,"create a window without volume-key mapping");return;}
	lv_obj_t*screen=aux_lv_window_screen(window);
	group=lv_group_get_default();
	first=lv_button_create(screen);
	second=lv_button_create(screen);
	lv_group_add_obj(group,first);
	lv_group_add_obj(group,second);
	lv_group_focus_obj(first);
	aux_lv_window_inject_key(window,KEY_VOLUMEDOWN,1);
	check(lv_group_get_focused(group)==first,
		"volume keys leave ordinary LVGL windows unchanged without opt-in");
	aux_lv_window_inject_key(window,KEY_VOLUMEDOWN,0);
	aux_lv_window_destroy(window);
}

typedef struct present_observer_test{
	unsigned calls;
	uint64_t frame;
	bool destroy;
}present_observer_test;

static void present_observer(void*opaque,aux_lv_window*window,uint64_t frame){
	present_observer_test*state=opaque;
	state->calls++;
	state->frame=frame;
	if(state->destroy)aux_lv_window_destroy(window);
}

static aux_lv_window*present_observer_window(present_observer_test*state,bool full){
	struct aux_lv_window_create options={
		.width=320,
		.height=240,
		.title="present-observer",
		.start_hidden=true,
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
		.present_observer=present_observer,
		.present_opaque=state,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	if(full)mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	else mock.caps.features&=~(unsigned)WINDOW_FEATURE_ACCESSIBILITY;
	window=aux_lv_window_create(&options);
	if(!window)return NULL;
	screen=aux_lv_window_screen(window);
	lv_label_set_text(lv_label_create(screen),"Frame");
	lv_obj_update_layout(screen);
	if(full){
		lv_obj_invalidate(screen);
		lv_refr_now(lv_obj_get_display(screen));
	}else{
		aux_lv_tick(33);
		aux_lv_timer_handler();
	}
	return window;
}

static void test_direct_frame(void){
	struct aux_lv_window_create options={
		.width=64,.height=96,.title="Direct frame",
		.ops=&window_fake_ops,.ops_opaque=&mock,
		.start_hidden=true,.no_input=true,.disable_cursor=true,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	bool painted=true;
	mock_reset();
	mock.stride_pad=0;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"a tightly packed hidden window is created");
	if(!window)return;
	screen=aux_lv_window_screen(window);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x123456),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_refr_now(lv_obj_get_display(screen));
	for(size_t index=0;index<(size_t)options.width*options.height;index++)
		if(((const uint32_t*)mock.pixels)[index]!=0xff123456U)painted=false;
	check(painted&&mock.damages==1,
		"a direct first frame paints the whole window with one damage call");
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_render_paths(void){
	for(unsigned partial=0;partial<2;partial++){
		struct aux_lv_window_create options={
			.width=64,.height=96,.title="Render paths",.ops=&window_fake_ops,
			.ops_opaque=&mock,.start_hidden=true,.no_input=true,.disable_cursor=true,
			.transparent=true,.partial_flush=partial!=0,
		};
		aux_lv_window*window;
		lv_obj_t*screen,*tile;
		lv_display_t*display;
		mock_reset();
		mock.stride_pad=0;
		window=aux_lv_window_create(&options);
		check(window!=NULL,"create each direct/partial render path");
		if(!window)continue;
		check(!aux_lv_window_client(window)->eink_output->enabled,
			"partial_flush does not enable output E-ink policy");
		screen=aux_lv_window_screen(window);
		display=lv_obj_get_display(screen);
		lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
		tile=lv_obj_create(screen);
		lv_obj_remove_style_all(tile);
		lv_obj_set_pos(tile,4,6);
		lv_obj_set_size(tile,8,10);
		lv_obj_set_style_bg_color(tile,lv_color_hex(0xff0000),0);
		lv_obj_set_style_bg_opa(tile,128,0);
		lv_refr_now(display);
		{
			uint32_t pixel=((uint32_t*)mock.pixels)[8*64+6];
			check((pixel>>24)>=127&&(pixel>>24)<=129&&(pixel&0xffffffU)==0xff0000U&&
				!((uint32_t*)mock.pixels)[0],
				"alpha pixels and transparent surroundings survive both paths");
		}
		lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
		lv_obj_set_style_bg_color(screen,lv_color_hex(0x0000ff),0);
		lv_refr_now(display);
		{
			uint32_t pixel=((uint32_t*)mock.pixels)[8*64+6];
			check((pixel>>24)==255&&((pixel>>16)&255)>=127&&
				((pixel>>16)&255)<=129&&(pixel&255)>=126&&(pixel&255)<=128,
				"half-transparent red composes over opaque blue in both paths");
		}
		lv_obj_set_style_bg_color(screen,lv_color_hex(0x123456),0);
		lv_obj_set_style_bg_opa(tile,LV_OPA_COVER,0);
		lv_refr_now(display);
		for(unsigned rotation=0;rotation<4;rotation++){
			unsigned before;
			uint32_t dx=6,dy=8;
			lv_display_set_rotation(display,(lv_display_rotation_t)rotation);
			lv_refr_now(display);
			before=mock.damages;
			lv_obj_set_style_bg_color(tile,
				lv_color_hex(rotation%2?0x00ff00:0x0000ff),0);
			lv_refr_now(display);
			if(rotation==1){dx=8;dy=96-6-1;
			}else if(rotation==2){dx=64-6-1;dy=96-8-1;
			}else if(rotation==3){dx=64-8-1;dy=6;}
			check(((uint32_t*)mock.pixels)[dy*64+dx]==
				(rotation%2?0xff00ff00U:0xff0000ffU)&&
				((uint32_t*)mock.pixels)[48*64+32]==0xff123456U,
				"rotated dirty pixels use physical coordinates and preserve unchanged pixels");
			check(mock.damages>before&&mock.last_damage.x<=dx&&mock.last_damage.y<=dy&&
				mock.last_damage.x+mock.last_damage.width>dx&&
				mock.last_damage.y+mock.last_damage.height>dy&&
				mock.last_damage.width<64&&mock.last_damage.height<96,
				"partial invalidation reports bounded rotated damage");
		}
		lv_display_set_rotation(display,LV_DISPLAY_ROTATION_0);
		for(unsigned step=0;step<4;step++){
			uint32_t width=68+step*4,height=100+step*4;
			mock.stride_pad=step%2?0:16;
			check(aux_lv_window_resize(window,width,height,step+1)==0,
				"resize switches between padded and packed window mappings");
			check((lv_display_get_buf_active(display)->data==
				gui_window_client_pixels(aux_lv_window_client(window)))==
				!partial&&(partial||lv_display_get_buf_active(display)->header.stride==mock.info.stride),
				"unrotated resizes retain direct buffers and their real stride");
			check(((uint32_t*)mock.pixels)[
				(height/2)*(width+mock.stride_pad/4)+width/2]==0xff123456U,
				"resized buffers retain the correct stride and rendered pixels");
		}
		lv_display_set_rotation(display,LV_DISPLAY_ROTATION_90);
		check(aux_lv_window_resize(window,92,124,9)==0&&
			lv_display_get_horizontal_resolution(display)==124&&
			lv_display_get_vertical_resolution(display)==92&&
			lv_display_get_buf_active(display)->data!=
			gui_window_client_pixels(aux_lv_window_client(window)),
			"rotated resize updates logical dimensions and keeps a separate draw buffer");
		aux_lv_window_destroy(window);
	}
}

static void test_present_observer_lifetime(void){
	present_observer_test incremental={.destroy=true},full={.destroy=true},poll={.destroy=true};
	aux_lv_window*window;

	mock_reset();
	window=present_observer_window(&incremental,false);
	check(window!=NULL,"a window for the incremental present observer is created");
	if(window)check(aux_lv_window_present(window)==AUX_LV_WINDOW_DESTROYED&&
		incremental.calls==1&&incremental.frame&&mock.closes==1,
		"an incremental present observer can destroy its window without later use");

	mock_reset();
	window=present_observer_window(&full,true);
	check(window!=NULL,"a window for the full present observer is created");
	if(window)check(aux_lv_window_present_full(window)==AUX_LV_WINDOW_DESTROYED&&
		full.calls==1&&full.frame&&mock.closes==1&&mock.accessibility_sets==1,
		"a full present publishes accessibility before its observer destroys the window");

	mock_reset();
	window=present_observer_window(&poll,false);
	check(window!=NULL,"a window for the polling present observer is created");
	if(window)check(aux_lv_window_poll(window,100)==AUX_LV_WINDOW_DESTROYED&&
		poll.calls==1&&poll.frame&&mock.closes==1,
		"poll stops without using a window destroyed by its present observer");
}

static void test_present_timeouts(void){
	present_observer_test state={0};
	aux_lv_window*window;
	lv_obj_t*screen;
	unsigned attempts,completed;
	int result=0,error=0;
	bool recovered=true;

	mock_reset();
	window=present_observer_window(&state,true);
	check(window!=NULL,"a window for presentation recovery is created");
	if(!window)return;
	mock.fail_method="Present";
	mock.fail_errno=ETIMEDOUT;
	check(aux_lv_window_present_full(window)==0&&aux_lv_window_alive(window)&&!state.calls,
		"an initial full presentation timeout leaves the window alive without a completion");
	check(aux_lv_window_poll(window,0)==0&&state.calls==1&&mock.last_present_full,
		"poll retries the initial timed-out frame with a full upload");
	screen=aux_lv_window_screen(window);
	for(unsigned index=0;index<16;index++){
		lv_obj_invalidate(screen);
		lv_refr_now(lv_obj_get_display(screen));
		completed=state.calls;
		mock.fail_method="Present";
		mock.fail_errno=ETIMEDOUT;
		if(aux_lv_window_poll(window,0)!=0||state.calls!=completed)recovered=false;
		if(aux_lv_window_poll(window,0)!=0||state.calls!=completed+1||
			!mock.last_present_full)recovered=false;
	}
	check(recovered&&aux_lv_window_alive(window),
		"isolated Present timeouts recover and successful frames reset the failure streak");
	lv_obj_invalidate(screen);
	lv_refr_now(lv_obj_get_display(screen));
	mock.fail_method="Present";
	mock.fail_errno=ENODEV;
	errno=0;
	result=aux_lv_window_poll(window,0);
	check(result<0&&errno==ENODEV,"a missing display remains an immediate fatal presentation error");
	aux_lv_window_destroy(window);

	mock_reset();
	state=(present_observer_test){0};
	window=present_observer_window(&state,false);
	check(window!=NULL,"a window for persistent presentation failure is created");
	if(!window)return;
	for(attempts=0;attempts<32;attempts++){
		mock.fail_method="Present";
		mock.fail_errno=ETIMEDOUT;
		errno=0;
		result=aux_lv_window_poll(window,0);
		error=errno;
		if(result<0)break;
		mock.fail_method="Present";
		mock.fail_errno=EAGAIN;
		check(aux_lv_window_poll(window,0)==0,"a busy mapping defers the retained frame");
	}
	check(attempts>0&&attempts<32&&result<0&&error==ETIMEDOUT&&!state.calls,
		"persistent Present timeouts stop within a bound despite intervening deferrals");
	aux_lv_window_destroy(window);
}

#define AUX_LV_TEST_IDLE_TIMER_MS 50

static unsigned idle_timer_runs;

static void idle_timer(lv_timer_t*timer){
	(void)timer;
	idle_timer_runs++;
}

/* An active app host polls with -1: it waits for the next timer, never returns without waiting. */
static __attribute__((noinline)) void test_active_poll_waits(void){
	present_observer_test state={0};
	aux_lv_window*window;
	gui_window_client*client;
	lv_timer_t*timer;
	unsigned waits;

	mock_reset();
	window=present_observer_window(&state,true);
	check(window!=NULL,"a window for the active wait is created");
	if(!window)return;
	client=aux_lv_window_client(window);
	client->activity=WINDOW_ACTIVITY_RESUMED;
	timer=lv_timer_create(idle_timer,AUX_LV_TEST_IDLE_TIMER_MS,NULL);
	/* Settle the first frame so the measured poll has nothing to present. */
	check(aux_lv_window_poll(window,0)==0,"an active window settles its first frame");
	lv_timer_ready(timer);
	idle_timer_runs=0;
	waits=mock.waits;
	check(aux_lv_window_poll(window,-1)==0&&idle_timer_runs==1,
		"an active poll still runs a due timer");
	/* Event checks poll with no timeout; only the last wait blocks, until the timer. */
	check(mock.waits>waits&&mock.wait_timeout_ms>0&&
		mock.wait_timeout_ms<=AUX_LV_TEST_IDLE_TIMER_MS,
		"an idle active poll ends in a wait for its next timer instead of spinning");
	lv_timer_delete(timer);
	aux_lv_window_destroy(window);
}

/* A layout marked dirty with nothing to draw is no reason to ask for frame after frame. */
static __attribute__((noinline)) void test_active_layout_settles(void){
	present_observer_test state={0};
	aux_lv_window*window;
	lv_timer_t*timer;

	mock_reset();
	window=present_observer_window(&state,true);
	check(window!=NULL,"a window for the layout wait is created");
	if(!window)return;
	aux_lv_window_client(window)->activity=WINDOW_ACTIVITY_RESUMED;
	timer=lv_timer_create(idle_timer,AUX_LV_TEST_IDLE_TIMER_MS*10,NULL);
	check(aux_lv_window_poll(window,0)==0,"a window with a layout settles its first frame");
	lv_obj_mark_layout_as_dirty(aux_lv_window_screen(window));
	check(aux_lv_window_poll(window,-1)==0&&
		mock.wait_timeout_ms>AUX_LV_TEST_IDLE_TIMER_MS,
		"a layout without anything to draw does not wake the window for every frame");
	lv_timer_delete(timer);
	aux_lv_window_destroy(window);
}

/* Turns the loop of an active window until it waits for its timer alone; the frames it drew, or -1. */
static int active_window_frames(aux_lv_window*window,const window_fake*fake){
	lv_timer_t*refr=lv_display_get_refr_timer(lv_obj_get_display(aux_lv_window_screen(window)));
	unsigned before=fake->presents;
	for(unsigned turn=0;turn<400;turn++){
		if(aux_lv_window_poll(window,-1)!=0)return -1;
		if(!lv_anim_count_running()&&lv_timer_get_paused(refr)&&
			fake->wait_timeout_ms>AUX_LV_TEST_IDLE_TIMER_MS)
			return (int)(fake->presents-before);
		usleep(5000);
	}
	fprintf(stderr,"active window: %u animations, refresh %s, timeout %d\n",
		(unsigned)lv_anim_count_running(),lv_timer_get_paused(refr)?"paused":"running",
		fake->wait_timeout_ms);
	return -1;
}

static void settle_animate(void*object,int32_t value){
	lv_obj_set_style_pad_left(object,value,0);
}

/* lv_obj_get_x() leaves out the padding that moves the object. */
static int32_t object_left(const lv_obj_t*object){
	lv_area_t area;
	lv_obj_get_coords(object,&area);
	return area.x1;
}

/* What a layout does draw still comes out, and the window is quiet after it. */
static __attribute__((noinline)) void test_active_layout_draws(void){
	present_observer_test state={0};
	aux_lv_window*window;
	lv_obj_t*screen,*label,*list,*other;
	lv_timer_t*timer;
	lv_anim_t animation;
	int32_t x;

	mock_reset();
	window=present_observer_window(&state,true);
	check(window!=NULL,"a window for the layout changes is created");
	if(!window)return;
	aux_lv_window_client(window)->activity=WINDOW_ACTIVITY_RESUMED;
	screen=aux_lv_window_screen(window);
	label=lv_obj_get_child(screen,0);
	timer=lv_timer_create(idle_timer,AUX_LV_TEST_IDLE_TIMER_MS*10,NULL);
	check(active_window_frames(window,&mock)>=0,"the window settles before it changes");

	x=object_left(label)-lv_obj_get_style_pad_left(screen,LV_PART_MAIN);
	lv_obj_set_style_pad_left(screen,24,0);
	check(active_window_frames(window,&mock)>0&&object_left(label)==x+24,
		"a style that only moves the layout is drawn, then the window is quiet");

	lv_anim_init(&animation);
	lv_anim_set_var(&animation,screen);
	lv_anim_set_exec_cb(&animation,settle_animate);
	lv_anim_set_values(&animation,24,64);
	lv_anim_set_duration(&animation,120);
	lv_anim_start(&animation);
	check(active_window_frames(window,&mock)>1&&object_left(label)==x+64,
		"an animation that only moves the layout is drawn to its end, then quiet");

	list=lv_obj_create(screen);
	lv_obj_set_size(list,120,60);
	lv_obj_set_y(lv_label_create(list),400);
	check(active_window_frames(window,&mock)>0,"a list to scroll is drawn");
	lv_obj_scroll_to_y(list,100,LV_ANIM_ON);
	check(active_window_frames(window,&mock)>1&&lv_obj_get_scroll_y(list)==100,
		"a scroll is drawn to its end, then the window is quiet");

	other=lv_obj_create(NULL);
	lv_screen_load_anim(other,LV_SCR_LOAD_ANIM_MOVE_LEFT,120,0,false);
	check(aux_lv_window_poll(window,-1)==0&&
		lv_display_get_screen_prev(lv_obj_get_display(other))==screen,
		"a screen change keeps the previous screen while it moves");
	lv_obj_mark_layout_as_dirty(screen);
	check(active_window_frames(window,&mock)>1&&
		!lv_display_get_screen_prev(lv_obj_get_display(other))&&lv_screen_active()==other,
		"a dirty previous screen neither stops the change nor keeps the window awake");
	lv_screen_load(screen);
	lv_obj_delete(other);
	lv_timer_delete(timer);
	aux_lv_window_destroy(window);
}

/* Each window settles its own display; the other's frames are not lost to it. */
static __attribute__((noinline)) void test_active_layouts_settle_apart(void){
	present_observer_test state={0};
	struct aux_lv_window_create options={
		.width=160,.height=120,.title="settle-apart",.start_hidden=true,
		.ops=&window_fake_ops,.ops_opaque=&transient_child_mock,
	};
	aux_lv_window*first,*second=NULL;
	lv_timer_t*timer;

	mock_reset();
	window_fake_fini(&transient_child_mock);
	window_fake_init(&transient_child_mock,1024,768);
	transient_child_mock.caps=mock.caps;
	transient_child_mock.create_id=43;
	first=present_observer_window(&state,true);
	if(first)second=aux_lv_window_create(&options);
	check(first&&second,"two windows for the layout wait are created");
	if(!first||!second)goto out;
	aux_lv_window_client(first)->activity=WINDOW_ACTIVITY_RESUMED;
	aux_lv_window_client(second)->activity=WINDOW_ACTIVITY_RESUMED;
	timer=lv_timer_create(idle_timer,AUX_LV_TEST_IDLE_TIMER_MS*10,NULL);
	lv_label_set_text(lv_label_create(aux_lv_window_screen(second)),"Second");
	check(active_window_frames(first,&mock)>=0&&
		active_window_frames(second,&transient_child_mock)>=0,
		"both windows settle their first frame");
	lv_obj_mark_layout_as_dirty(aux_lv_window_screen(first));
	lv_obj_set_style_pad_left(aux_lv_window_screen(second),24,0);
	check(active_window_frames(first,&mock)==0,
		"the window with nothing to draw is quiet without a frame");
	check(active_window_frames(second,&transient_child_mock)>0,
		"and leaves the other window's change for it to draw");
	lv_timer_delete(timer);
	out:
	if(second)aux_lv_window_destroy(second);
	if(first)aux_lv_window_destroy(first);
}

/* The fd ends the wait of a window whose transport can wait for it, and no other takes one. */
static __attribute__((noinline)) void test_wake_fd_transport(void){
	present_observer_test state={0};
	gui_window_client_ops deaf=window_fake_ops;
	aux_lv_window*window;
	gui_window_client*client;
	unsigned waits;
	int fd=eventfd(0,EFD_CLOEXEC);

	mock_reset();
	window=present_observer_window(&state,false);
	check(fd>=0&&window,"a window and an fd to wake it are created");
	if(fd<0||!window)goto out;
	check(aux_lv_window_poll(window,0)==0,"the window to wake settles its first frame");
	/* The fake never sleeps: a poll that missed the fd would go round until its time is up. */
	waits=mock.waits;
	check(aux_lv_window_set_wake_fd(window,fd)==0&&eventfd_write(fd,1)==0&&
		aux_lv_window_poll(window,200)==0&&mock.waits-waits<16,
		"a ready wake fd ends the wait before its time");
	client=aux_lv_window_client(window);
	check(aux_lv_window_set_wake_fd(window,-1)==0,"a window can stop waiting for its fd");
	deaf.wait_wake=NULL;
	client->ops=&deaf;
	errno=0;
	check(aux_lv_window_set_wake_fd(window,fd)<0&&errno==ENOTSUP&&
		aux_lv_window_set_wake_fd(window,-1)==0,
		"a window whose transport knows no other fd refuses one");
	client->ops=&window_fake_ops;
	out:
	if(window)aux_lv_window_destroy(window);
	if(fd>=0)(void)close(fd);
}

static int idle_wait_hook(window_fake*fake,int timeout_ms){
	if(!timeout_ms)return 0;
	fake->wait_hook=NULL;
	fake->hook_opaque=(void*)(intptr_t)timeout_ms;
	window_fake_events(fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_DESTROYED,.window_id=fake->info.id,
	},1);
	return 1;
}

/* The waits that can block, without the empty looks for events in between. */
typedef struct{
	unsigned waits;
	int timeout_ms;
}paused_wait;

static int paused_wait_hook(window_fake*fake,int timeout_ms){
	paused_wait*seen=fake->hook_opaque;
	if(!timeout_ms)return 0;
	seen->waits++;
	seen->timeout_ms=timeout_ms;
	/* A window with an activity state ends by that state; a lost service ends it without a bus to ask. */
	fake->listener->hangup=true;
	return 1;
}

static __attribute__((noinline)) void test_idle_poll_has_no_periodic_wakeup(void){
	present_observer_test state={0};
	aux_lv_window*window;
	int result;
	mock_reset();
	window=present_observer_window(&state,false);
	check(window!=NULL,"a window for the idle wait is created");
	if(!window)return;
	check(aux_lv_window_poll(window,0)==0,"an idle window settles its first frame");
	mock.hook_opaque=NULL;
	mock.wait_hook=idle_wait_hook;
	result=aux_lv_window_poll(window,-1);
	if(result!=0||(intptr_t)mock.hook_opaque!=-1)
		fprintf(stderr,"idle window wait timeout: %d\n",(int)(intptr_t)mock.hook_opaque);
	check(result==0&&(intptr_t)mock.hook_opaque==-1,
		"an idle boot window waits for an event without a periodic wakeup");
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_paused_poll_waits_without_wakeup(void){
	present_observer_test state={0};
	aux_lv_window*window;
	paused_wait seen={0};
	int result;
	mock_reset();
	window=present_observer_window(&state,false);
	check(window!=NULL,"a window for the paused wait is created");
	if(!window)return;
	check(aux_lv_window_poll(window,0)==0,"a paused window settles its first frame");
	aux_lv_window_client(window)->activity=WINDOW_ACTIVITY_PAUSED;
	mock.hook_opaque=&seen;
	mock.wait_hook=paused_wait_hook;
	result=aux_lv_window_poll(window,-1);
	mock.wait_hook=NULL;
	mock.hook_opaque=NULL;
	if(result!=0||seen.waits!=1||seen.timeout_ms!=-1)
		fprintf(stderr,"paused window: result %d, %u waits, timeout %d\n",result,seen.waits,seen.timeout_ms);
	check(result==0&&seen.waits==1&&seen.timeout_ms==-1,
		"a paused window waits indefinitely and wakes once for its event");
	aux_lv_window_destroy(window);
}

typedef struct{
	int fd;
	unsigned reads;
}wake_reader;

static int wake_read(void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms){
	wake_reader*reader=opaque;
	eventfd_t count;
	(void)window,(void)now_ms,(void)next_ms;
	if(eventfd_read(reader->fd,&count)==0)reader->reads++;
	return 0;
}

/* Out of sight a window has no surface; what stays ready then keeps its app running for nothing. */
static __attribute__((noinline)) void test_stopped_poll_reads_wake_fd(void){
	present_observer_test state={0};
	wake_reader reader={.fd=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK)};
	gui_window_client*client;
	aux_lv_window*window;
	int result;
	mock_reset();
	window=present_observer_window(&state,false);
	check(window&&reader.fd>=0,"a window for the stopped wait is created");
	if(!window||reader.fd<0)goto out;
	client=aux_lv_window_client(window);
	check(aux_lv_window_poll(window,0)==0,"a window to stop settles its first frame");
	client->activity=WINDOW_ACTIVITY_STOPPED;
	check(gui_window_client_unmap(client)==0&&
		aux_lv_window_set_poll_observer(window,wake_read,&reader)==0&&
		aux_lv_window_set_wake_fd(window,reader.fd)==0,"a stopped window waits on a wake fd");
	(void)eventfd_write(reader.fd,1);
	result=aux_lv_window_poll(window,1);
	check(result==0&&reader.reads==1&&poll(&(struct pollfd){.fd=reader.fd,.events=POLLIN},1,0)==0,
		"the owner reads the wake fd of a window without a surface");
	client->activity=0;
out:
	if(window)aux_lv_window_destroy(window);
	if(reader.fd>=0)(void)close(reader.fd);
}

static int destroying_poll(void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms){
	(void)now_ms,(void)next_ms;
	++*(unsigned*)opaque;
	aux_lv_window_destroy(window);
	return 0;
}

/* The owner may close its window from the turn of the loop, with a surface or without. */
static __attribute__((noinline)) void test_poll_observer_lifetime(void){
	for(unsigned stopped=0;stopped<2U;stopped++){
		present_observer_test state={0};
		aux_lv_window*window;
		unsigned calls=0;
		mock_reset();
		window=present_observer_window(&state,false);
		check(window!=NULL,"a window for the destroying poll observer is created");
		if(!window)return;
		check(aux_lv_window_poll(window,0)==0,"a window to destroy settles its first frame");
		if(stopped){
			aux_lv_window_client(window)->activity=WINDOW_ACTIVITY_STOPPED;
			check(gui_window_client_unmap(aux_lv_window_client(window))==0,
				"the window to destroy goes out of sight");
		}
		check(aux_lv_window_set_poll_observer(window,destroying_poll,&calls)==0&&
			aux_lv_window_poll(window,1)==AUX_LV_WINDOW_DESTROYED&&
			calls==1&&mock.closes==1,
			"poll stops without using a window destroyed by its poll observer");
	}
}

static int accept_activity(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	(void)fake,(void)args,(void)answer;
	return strcmp(method,"AcknowledgeActivity")?WINDOW_FAKE_UNHANDLED:0;
}

static int terminal_wait_hook(window_fake*fake,int timeout_ms){
	gui_window_client*client=fake->listener;
	if(!timeout_ms)return 0;
	fake->wait_hook=NULL;
	window_fake_events(fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,.window_id=client->activity_window,
		.activity={
			.client=client->id,.revision=client->activity_revision+1,
			.state=WINDOW_ACTIVITY_DESTROYED,
		},
	},1);
	return 1;
}

/* Only the wait of its transport brings the events of a window without a surface. */
static __attribute__((noinline)) void test_stopped_poll_waits_by_transport(void){
	present_observer_test state={0};
	int fd=eventfd(1,EFD_CLOEXEC|EFD_NONBLOCK);
	gui_window_client*client;
	aux_lv_window*window;
	mock_reset();
	window=present_observer_window(&state,false);
	check(window&&fd>=0,"a window for the wait out of sight is created");
	if(!window||fd<0)goto out;
	client=aux_lv_window_client(window);
	check(aux_lv_window_poll(window,0)==0,"a window to put out of sight settles its first frame");
	client->activity=WINDOW_ACTIVITY_STOPPED;
	client->activity_revision=1;
	mock.hook=accept_activity;
	mock.wait_hook=terminal_wait_hook;
	check(gui_window_client_unmap(client)==0&&aux_lv_window_set_wake_fd(window,fd)==0&&
		aux_lv_window_poll(window,5)==0&&!aux_lv_window_alive(window)&&
		client->activity==WINDOW_ACTIVITY_DESTROYED,
		"a window out of sight hears its end beside a ready wake fd");
	mock.hook=NULL,mock.wait_hook=NULL;
out:
	if(window)aux_lv_window_destroy(window);
	if(fd>=0)(void)close(fd);
}

/* A frame request the output does not answer in time is retried, not fatal to the app. */
static __attribute__((noinline)) void test_frame_request_timeout(void){
	present_observer_test state={0};
	aux_lv_window*window;
	lv_timer_t*timer;

	mock_reset();
	window=present_observer_window(&state,true);
	check(window!=NULL,"a window for the frame request timeout is created");
	if(!window)return;
	aux_lv_window_client(window)->activity=WINDOW_ACTIVITY_RESUMED;
	timer=lv_timer_create(idle_timer,AUX_LV_TEST_IDLE_TIMER_MS,NULL);
	check(aux_lv_window_poll(window,0)==0,"a window with a timer settles its first frame");
	mock.fail_method="RequestFrame";
	mock.fail_errno=ETIMEDOUT;
	check(aux_lv_window_poll(window,0)==0&&aux_lv_window_alive(window)&&!mock.fail_method,
		"a timed-out frame request leaves the poll and the window working");
	check(aux_lv_window_poll(window,0)==0,"the poll after a frame request timeout succeeds");
	lv_timer_delete(timer);
}

static void test_shared_pending_present(void){
	struct aux_lv_window_create options={
		.width=64,.height=64,.title="shared-pending",
		.start_hidden=true,.eink_policy=true,
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	aux_lv_window*window;
	gui_window_client*client;
	struct window_event event;
	mock_reset();
	mock.caps.eink=true;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"an LVGL E-ink window is created for a shared pending output");
	if(!window)return;
	client=aux_lv_window_client(window);
	check(aux_lv_window_present_full(window)==0&&client->eink_output->state.pending&&
		client->eink_output->state.pending_cookie!=0
#ifdef GUI_EINK_PROVIDER_GENERATION
		&&client->eink_output->state.pending_generation!=0
#endif
		,
		"the LVGL production path leaves the first output Present in flight");
	errno=0;
	check(aux_lv_window_present_full(window)==0&&
		client->eink_output->state.pending,
		"LVGL defers shared-output EBUSY while preserving the pending frame");
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.frame=mock.pending_frame,
	},1);
	check(gui_window_client_next_event(client,&event)==1&&
		!client->eink_output->state.pending&&aux_lv_window_present_full(window)==0,
		"LVGL retries the deferred Present after provider completion");
	aux_lv_window_destroy(window);
}

static void dispatch_window_key(aux_lv_window*window,uint16_t code,int32_t value){
	/* As the kernel seat does: Caps Lock presses toggle the lock state every key carries. */
	static uint32_t locks;
	if(code==KEY_CAPSLOCK&&value==1)locks^=WINDOW_LOCK_CAPS;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_code=code,.input_value=value,.locks=locks},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch accepts a keyboard event");
}

static void test_transparent_window(void){
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=320,
		.height=240,
		.title="lvgl-transparent-selftest",
		.disable_keypad=true,
		.start_hidden=true,
		.transparent=true,
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	bool clear=true;

	mock_reset();
	/* Pixels left in the buffer the window is about to get. */
	if(window_fake_reserve(&mock,(size_t)240*(320*4+16)+4096)==0)memset(mock.pixels,0xff,mock.pixels_size);
	window=aux_lv_window_create(&options);
	if(window)for(size_t index=0;index<(size_t)mock.info.buffer_size;index++)
		if(mock.pixels[index]){clear=false;break;}
	check(window&&mock.info.opacity==UINT8_MAX-1U&&clear&&!mock.presents,
		"transparent LVGL windows preserve pixel alpha before their first frame");
	if(window){
		screen=aux_lv_window_screen(window);
		lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
		memset(mock.pixels,0xff,mock.pixels_size);
		mock.info.generation++;
		mock_input_event(&(struct window_event){
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_CONFIGURE,
			.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
			.width=mock.info.width,
			.height=mock.info.height,
		});
		clear=aux_lv_window_dispatch_input(window)==0;
		for(size_t index=0;clear&&index<(size_t)mock.info.buffer_size;index++)
			if(mock.pixels[index])clear=false;
		check(clear,"transparent LVGL windows clear replacement mappings before redraw");
	}
	aux_lv_window_destroy(window);
}

/* A window of one colour says so after each frame, which ends what was said before. */
static __attribute__((noinline)) void test_solid_window(void){
	static const uint32_t black=0xff000000;
	struct aux_lv_window_create options={
		.width=320,.height=240,.title="lvgl-solid-selftest",
		.disable_keypad=true,.disable_cursor=true,
		.ops=&window_fake_ops,.ops_opaque=&mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	mock_reset();
	if(!(window=aux_lv_window_create(&options))){check(false,"create a window of one colour");return;}
	screen=aux_lv_window_screen(window);
	lv_obj_set_style_bg_color(screen,lv_color_black(),0);
	lv_refr_now(aux_lv_window_display(window));
	check(aux_lv_window_needs_present(window)&&aux_lv_window_set_solid(window,&black)==0&&!mock.solids,
		"a colour is not declared before its frame is out");
	check(aux_lv_window_present(window)==0&&mock.solids==1&&mock.solid&&mock.solid_argb==black,
		"a colour is declared with its frame");
	lv_obj_invalidate(screen);
	lv_refr_now(aux_lv_window_display(window));
	check(aux_lv_window_present(window)==0&&mock.solids==2&&mock.solid,
		"another frame in the same buffer is declared again");
	check(aux_lv_window_present(window)==0&&mock.solids==2,"nothing new to present declares nothing");
	window_fake_set_size(&mock,300,200);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&aux_lv_window_present(window)==0&&
		mock.solids==3&&mock.solid,"a new buffer is declared again");
	check(aux_lv_window_set_solid(window,NULL)==0&&mock.solids==4&&!mock.solid&&
		aux_lv_window_set_solid(window,NULL)==0&&mock.solids==4,"a colour is taken back once");
	/* A kernel without it, and one that refuses it for this window. */
	static const int refusals[]={ENOENT,ENOTSUP};
	for(unsigned i=0;i<2;i++){
		mock.fail_method="SetSolid",mock.fail_errno=refusals[i];
		check(aux_lv_window_set_solid(window,&black)==0&&!mock.solid,"a colour not taken is no failure");
		unsigned solids=mock.solids;
		lv_obj_invalidate(screen);
		lv_refr_now(aux_lv_window_display(window));
		check(aux_lv_window_present(window)==0&&mock.solids==solids&&!mock.solid,"and is not asked again");
	}
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_modal_transient_window(void){
	struct aux_lv_window_create parent_options={
		.width=320,.height=240,.title="transient-parent",
		.ops=&window_fake_ops,.ops_opaque=&transient_parent_mock,
	};
	struct aux_lv_window_create child_options={
		.width=120,.height=80,.title="transient-child",
		.ops=&window_fake_ops,.ops_opaque=&transient_child_mock,
	};
	aux_lv_window*parent,*child;
	aux_lv_dialog*dialog;
	lv_obj_t*button,*child_button;
	lv_group_t*parent_group;
	unsigned before=button_clicks;
	struct window_event events[]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
			.input={.local_x=30,.local_y=30,.input_code=BTN_LEFT,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
			.input={.local_x=30,.local_y=30,.input_code=BTN_LEFT,.input_value=0}},
	};
	window_fake_init(&transient_parent_mock,320,240);
	window_fake_init(&transient_child_mock,320,240);
	parent=aux_lv_window_create(&parent_options);
	child=aux_lv_window_create(&child_options);
	check(parent&&child,"create independent transient test windows");
	if(!parent||!child)goto out;
	aux_lv_window_become_default(parent);
	button=lv_button_create(aux_lv_window_screen(parent));
	lv_obj_set_pos(button,20,20);
	lv_obj_set_size(button,80,50);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	aux_lv_window_become_default(child);
	child_button=lv_button_create(aux_lv_window_screen(child));
	lv_obj_set_pos(child_button,20,20);
	lv_obj_set_size(child_button,80,50);
	lv_obj_add_event_cb(child_button,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_update_layout(aux_lv_window_screen(parent));
	lv_obj_update_layout(aux_lv_window_screen(child));
	check(aux_lv_window_set_transient(child,parent,true)==0,
		"attach a modal transient to its parent");
	check(!aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CUSTOM,
	},NULL,NULL)&&errno==EINVAL,"custom dialogs require a content builder");
	check(!aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_PROGRESS,
	},NULL,NULL)&&errno==EINVAL,"progress dialogs require a nonzero maximum");
	window_fake_events(&transient_parent_mock,events,2);
	check(aux_lv_window_poll(parent,0)==0&&button_clicks==before,
		"modal transient input is blocked from its parent");
	window_fake_events(&transient_child_mock,events,2);
	check(aux_lv_window_dispatch_input(parent)==0&&button_clicks==before+1,
		"parent dispatch routes input to its transient child");
	check(aux_lv_window_set_transient(child,NULL,false)==0,
		"clear the modal transient relation");
	window_fake_events(&transient_parent_mock,events,2);
	check(aux_lv_window_poll(parent,0)==0&&button_clicks==before+2,
		"parent input resumes after a modal transient closes");
	parent_group=lv_obj_get_group(button);
	dialog_completions=0,dialog_text[0]=0;
	transient_parent_mock.created=false;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CONFIRM,.title="Confirm",.accept_label="Apply",
		.cancel_label="Cancel",
	},dialog_done,NULL);
	check(dialog&&aux_lv_dialog_window(dialog),
		"common dialog creates an owned transient window");
	if(dialog){
		lv_obj_t*content=aux_lv_dialog_content(dialog);
		lv_obj_t*panel=content?lv_obj_get_parent(content):NULL;
		lv_obj_t*footer=panel?lv_obj_get_child(panel,-1):NULL;
		lv_obj_t*accept=footer?lv_obj_get_child(footer,-1):NULL;
		check(aux_lv_window_set_transient(aux_lv_dialog_window(dialog),parent,true)==0,
			"common dialog remains modal to its owner");
		check(lv_group_get_focused(lv_group_get_default())==accept,
			"common dialog focuses its primary action");
		if(accept)lv_obj_send_event(accept,LV_EVENT_CLICKED,NULL);
		check(aux_lv_window_poll(parent,0)==0&&dialog_completions==1&&
			dialog_response==AUX_LV_DIALOG_ACCEPT,
			"accept completes a dialog callback exactly once");
		check(lv_display_get_default()==aux_lv_window_display(parent)&&
			lv_group_get_default()==parent_group,
			"closing a dialog restores its parent's display and focus group");
	}
	transient_parent_mock.created=false;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_INPUT,.title="Input",.initial_text="initial",
	},dialog_done,NULL);
	check(dialog&&aux_lv_dialog_input(dialog),"input dialog creates a text field");
	if(dialog){
		lv_textarea_set_text(aux_lv_dialog_input(dialog),"typed value");
		lv_obj_send_event(aux_lv_dialog_input(dialog),LV_EVENT_READY,NULL);
		check(aux_lv_window_poll(parent,0)==0&&dialog_completions==2&&
			dialog_response==AUX_LV_DIALOG_ACCEPT&&
			!strcmp(dialog_text,"typed value"),
			"input dialog returns a copy of its accepted text");
	}
	transient_parent_mock.created=false;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_MESSAGE,.title="Message",.cancellable=true,
	},dialog_done,NULL);
	check(dialog!=NULL,"message dialog opens for keyboard cancellation");
	if(dialog){
		struct window_event escape={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_code=KEY_ESC,.input_value=1},
		};
		window_fake_events(&transient_parent_mock,&escape,1);
		check(aux_lv_window_poll(parent,0)==0&&dialog_completions==3&&
			dialog_response==AUX_LV_DIALOG_CANCEL,
			"Escape cancels a dialog through its owner event loop");
	}
	transient_parent_mock.created=false;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_MESSAGE,.title="Notice",
	},NULL,NULL);
	check(dialog!=NULL,"message dialog opens without a completion callback");
	if(dialog){
		unsigned closes=transient_parent_mock.closes;
		lv_obj_t*content=aux_lv_dialog_content(dialog);
		lv_obj_t*panel=content?lv_obj_get_parent(content):NULL;
		lv_obj_t*footer=panel?lv_obj_get_child(panel,-1):NULL;
		lv_obj_t*accept=footer?lv_obj_get_child(footer,-1):NULL;
		check(accept!=NULL,"message dialog exposes its default action");
		if(accept)lv_obj_send_event(accept,LV_EVENT_CLICKED,NULL);
		check(aux_lv_window_poll(parent,0)==0,
			"message action dispatches through the owner event loop");
		check(transient_parent_mock.closes==closes+1,
			"a message action closes its window without a callback");
		check(dialog_completions==3,
			"a callback-free message does not call a completion handler");
	}
	transient_parent_mock.created=false;
	dialog_destroys=0;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CONFIRM,.title="Pending",
		.destroy=dialog_destroy,
	},dialog_done,NULL);
	check(dialog!=NULL,"a pending dialog opens before owner teardown");
	if(dialog){
		lv_obj_t*content=aux_lv_dialog_content(dialog);
		lv_obj_t*panel=content?lv_obj_get_parent(content):NULL;
		lv_obj_t*footer=panel?lv_obj_get_child(panel,-1):NULL;
		lv_obj_t*accept=footer?lv_obj_get_child(footer,-1):NULL;
		check(accept!=NULL,"a pending dialog exposes its accept action");
		if(accept)lv_obj_send_event(accept,LV_EVENT_CLICKED,NULL);
		check(dialog_completions==3&&dialog_destroys==0,
			"dialog completion waits for its queued asynchronous callback");
	}
	transient_parent_mock.created=false;
	dialog=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_MESSAGE,.title="Close pending",
		.destroy=dialog_destroy,
	},dialog_done,NULL);
	check(dialog!=NULL,"a dialog opens before deferred close");
	if(dialog)aux_lv_dialog_close(dialog);
	check(aux_lv_window_set_transient(child,parent,true)==0,
		"restore the transient relation for parent cleanup");
	aux_lv_window_destroy(parent);
	parent=NULL,child=NULL;
	(void)lv_timer_handler();
	check(dialog_completions==4&&dialog_response==AUX_LV_DIALOG_CANCEL&&dialog_destroys==2,
		"owner teardown cancels queued work and preserves callback-free close");
	check(transient_parent_mock.closes>=4&&transient_child_mock.closes==1,
		"destroying a parent destroys its transient children");
	parent=aux_lv_window_create(&parent_options);
	check(parent!=NULL,"reopen an owner for nested modal dialogs");
	if(parent){
		aux_lv_window_become_default(parent);
		unsigned completions=dialog_completions;
		transient_parent_mock.created=false;
		aux_lv_dialog*outer=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CONFIRM,.title="Outer",
		},dialog_done,NULL);
		aux_lv_dialog*inner=outer?aux_lv_dialog_show(
			aux_lv_dialog_window(outer),&(struct aux_lv_dialog_options){
				.kind=AUX_LV_DIALOG_CONFIRM,.title="Inner",
			},dialog_done,NULL
		):NULL;
		check(outer&&inner,"nested modal dialogs attach to the preceding dialog");
		if(inner){
			check(lv_display_get_default()==aux_lv_window_display(aux_lv_dialog_window(inner)),
				"the deepest nested dialog owns keyboard focus");
			check(aux_lv_dialog_complete(inner,AUX_LV_DIALOG_ACCEPT)==0&&
				aux_lv_window_poll(parent,0)==0&&dialog_completions==completions+1,
				"the owner event loop dispatches nested dialog completion");
			check(lv_display_get_default()==aux_lv_window_display(aux_lv_dialog_window(outer)),
				"nested completion restores focus to its dialog parent");
		}
		if(outer)aux_lv_dialog_close(outer);
		aux_lv_window_destroy(parent);
		parent=NULL;
		(void)lv_timer_handler();
		check(transient_parent_mock.live_windows==0,
			"closing an outer dialog destroys its nested transient windows");
	}
	parent=aux_lv_window_create(&parent_options);
	check(parent!=NULL,"reopen an owner for close-versus-complete coverage");
	if(parent){
		transient_parent_mock.created=false;
		unsigned completions=dialog_completions;
		unsigned destroys=dialog_destroys;
		aux_lv_dialog*pending=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_MESSAGE,.title="Close wins",.destroy=dialog_destroy,
		},dialog_done,NULL);
		check(pending&&aux_lv_dialog_complete(pending,AUX_LV_DIALOG_ACCEPT)==0,
			"queue a completion before an explicit close");
		aux_lv_dialog_close(pending);
		check(aux_lv_window_poll(parent,0)==0&&dialog_completions==completions&&
			dialog_destroys==destroys+1,
			"close cancels queued completion and runs destruction once");
		aux_lv_window_destroy(parent);
		parent=NULL;
	}
	parent=aux_lv_window_create(&parent_options);
	if(parent){
		unsigned destroys=dialog_destroys;
		aux_lv_dialog*outer=aux_lv_dialog_show(parent,&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CONFIRM,.title="Pending outer",.destroy=dialog_destroy,
		},nested_done,(void*)(uintptr_t)2);
		aux_lv_dialog*inner=outer?aux_lv_dialog_show(aux_lv_dialog_window(outer),
			&(struct aux_lv_dialog_options){
				.kind=AUX_LV_DIALOG_CONFIRM,.title="Pending inner",.destroy=dialog_destroy,
			},nested_done,(void*)(uintptr_t)1):NULL;
		check(outer&&inner,"nested pending dialogs open before owner teardown");
		if(outer)(void)aux_lv_dialog_complete(outer,AUX_LV_DIALOG_ACCEPT);
		if(inner)(void)aux_lv_dialog_complete(inner,AUX_LV_DIALOG_ACCEPT);
		nested_order=0;
		aux_lv_window_destroy(parent),parent=NULL;
		(void)lv_timer_handler();
		check(nested_order==12&&dialog_destroys==destroys+2,
			"nested teardown cancels queued callbacks in child-before-parent order");
		check(!transient_parent_mock.live_windows,"nested teardown releases all windows");
	}
out:
	if(parent)aux_lv_window_destroy(parent);
	if(child)aux_lv_window_destroy(child);
	window_fake_fini(&transient_parent_mock);
	window_fake_fini(&transient_child_mock);
}

static int count_frame_requests(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	(void)fake,(void)args,(void)answer;
	if(strcmp(method,"RequestFrame"))return WINDOW_FAKE_UNHANDLED;
	frame_requests++;
	errno=EAGAIN;
	return -1;
}

static void nested_dialog_event(aux_lv_window*parent,uint32_t type,uint32_t flags){
	struct window_event event={.version=WINDOW_ABI_VERSION,.type=type,.flags=flags};
	window_fake_events(&transient_nested_mock,&event,1);
	check(aux_lv_window_dispatch_input(parent)==0,"a nested dialog event is dispatched");
}

/* A wait of at most an animation step means the window runs. */
static bool window_steps(const aux_lv_window*window){
	return aux_lv_window_wait_limit(window,1000)<=50;
}

static __attribute__((noinline)) void test_paused_transient_focus(void){
	struct aux_lv_window_create options={
		.width=320,.height=240,.title="paused-parent",
		.ops=&window_fake_ops,.ops_opaque=&transient_parent_mock,
	};
	aux_lv_window*parent,*child=NULL,*nested=NULL;
	gui_window_client*client;
	lv_obj_t*label;
	lv_anim_t endless;
	window_fake_init(&transient_parent_mock,320,240);
	window_fake_init(&transient_child_mock,320,240);
	window_fake_init(&transient_nested_mock,320,240);
	transient_parent_mock.hook=count_frame_requests;
	parent=aux_lv_window_create(&options);
	options.ops_opaque=&transient_child_mock;
	child=aux_lv_window_create(&options);
	options.ops_opaque=&transient_nested_mock;
	nested=aux_lv_window_create(&options);
	check(parent&&child&&nested&&aux_lv_window_set_transient(child,parent,true)==0&&
		aux_lv_window_set_transient(nested,child,true)==0,"create a nested dialog chain");
	if(!parent||!child||!nested)goto out;
	label=lv_label_create(aux_lv_window_screen(parent));
	lv_anim_init(&endless);
	lv_anim_set_var(&endless,label);
	lv_anim_set_exec_cb(&endless,endless_animation);
	lv_anim_set_duration(&endless,100);
	lv_anim_set_repeat_count(&endless,LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&endless);
	check(aux_lv_window_poll(parent,0)==0,"settle the parent before pausing it");
	client=aux_lv_window_client(parent);
	client->activity=WINDOW_ACTIVITY_PAUSED;
	check(!window_steps(parent),"a paused parent does not wake for an animation");
	nested_dialog_event(parent,WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(window_steps(parent),"a focused nested dialog runs its paused parent");
	nested_dialog_event(parent,WINDOW_EVENT_KEYBOARD_FOCUS_OUT,0);
	check(!window_steps(parent),"the parent pauses again when the dialog loses the focus");
	transient_nested_mock.info.focused=true;
	nested_dialog_event(parent,WINDOW_EVENT_KEYBOARD_RESET,WINDOW_EVENT_OVERFLOW);
	check(window_steps(parent),"a lost focus-in is recovered from the window state");
	transient_nested_mock.info.focused=false;
	nested_dialog_event(parent,WINDOW_EVENT_KEYBOARD_RESET,WINDOW_EVENT_OVERFLOW);
	check(!window_steps(parent),"a lost focus-out is recovered from the window state");
	lv_obj_invalidate(label);
	frame_requests=0;
	check(aux_lv_window_poll(parent,0)==0&&aux_lv_window_schedule_frame(parent)==0&&
		!frame_requests,"a paused parent asks for no frame");
	transient_nested_mock.info.focused=true;
	nested_dialog_event(parent,WINDOW_EVENT_KEYBOARD_RESET,WINDOW_EVENT_OVERFLOW);
	check(aux_lv_window_poll(parent,0)==0&&frame_requests,"a running parent asks for frames again");
	lv_anim_delete(label,endless_animation);
	client->activity=0;
out:
	if(parent)aux_lv_window_destroy(parent);
	else{
		if(nested)aux_lv_window_destroy(nested);
		if(child)aux_lv_window_destroy(child);
	}
	window_fake_fini(&transient_parent_mock);
	window_fake_fini(&transient_child_mock);
	window_fake_fini(&transient_nested_mock);
}

static __attribute__((noinline)) void test_external_resize_recovery(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_display_t*display=lv_obj_get_display(screen);
	lv_timer_t*refresh=lv_display_get_refr_timer(display);
	unsigned presents=mock.presents;
	if(refresh)lv_timer_pause(refresh);
	mock.info.height=170;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock.info.generation++;
	mock.fail_method="Damage",mock.fail_errno=EINVAL;
	check(aux_lv_window_refresh_rect(
		window,&(gui_rect){0,0,1,1}
	)==0&&aux_lv_window_client(window)->mapping_stale&&
		mock.presents==presents,
		"LVGL retains a frame when damage discovers an external resize");
	check(aux_lv_window_poll(window,0)==0&&
		!aux_lv_window_client(window)->mapping_stale&&
		mock.unmaps==4&&mock.presents==presents+1,
		"LVGL remaps and redraws while its refresh timer is paused");
}

static __attribute__((noinline)) void test_configure_lifecycle(
	aux_lv_window*window,lv_obj_t*screen,const struct aux_lv_window_create*options
){
	mock.info.x=28;
	mock.info.y=36;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.x=28,
		.y=36,
		.width=320,
		.height=240,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmaps==0,
		"move-only configure preserves the active LVGL mapping");
	mock.info.border_width=4;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.x=28,
		.y=36,
		.width=320,
		.height=240,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmaps==0,
		"border and state configure preserves the active LVGL mapping");
	mock.info.width=300;
	mock.info.height=200;
	mock.info.stride=300U*sizeof(uint32_t)+16U;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmaps==1,
		"LVGL configure commits a validated replacement mapping");
	aux_lv_window_inject_pointer(window,1000,1000,false);
	{
		int32_t x=0,y=0;
		aux_lv_window_get_pointer(window,&x,&y,NULL);
		check(x==299&&y==199,"LVGL configure commits the new input bounds");
	}
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmaps==2,
		"same-size configure still remaps a replaced staging buffer");
	mock.info.width=280;
	mock.info.height=180;
	mock.info.stride=280U*sizeof(uint32_t)+16U;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmaps==3,
		"LVGL configure uses authoritative geometry when queued dimensions are stale");
	aux_lv_window_inject_pointer(window,1000,1000,false);
	{
		int32_t x=0,y=0;
		aux_lv_window_get_pointer(window,&x,&y,NULL);
		check(x==279&&y==179,"authoritative configure geometry updates input bounds");
	}
	test_external_resize_recovery(window,screen);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_DESTROYED,
	});
	check(aux_lv_window_poll(window,50)==0&&!mock_event_pending()&&mock.created&&
		!aux_lv_window_client(window)->created,
		"LVGL poll stops cleanly after an external window destroy event");
	aux_lv_window_destroy(window);
	check(mock.unmaps==5,
		"LVGL destroy releases the mapping after an external destroy event");
	mock_reset();
	window=aux_lv_window_create(options);
	check(window!=NULL,"LVGL creates a second window for configure failure coverage");
	if(window){
		mock.info.width=280;
		mock.info.height=180;
		mock.info.stride=280U*sizeof(uint32_t)+16U;
		mock.info.buffer_size=mock.info.stride*mock.info.height;
		mock.fail_map=true;
		mock_input_event(&(struct window_event){
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_CONFIGURE,
			.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
			.width=280,
			.height=180,
		});
		errno=0;
		check(aux_lv_window_dispatch_input(window)<0&&errno==ENOMEM&&mock.unmaps==1,
			"LVGL configure propagates a replacement mapping failure");
		check(aux_lv_window_present(window)<0&&errno==EINVAL,
			"LVGL disables rendering after a failed configure transaction");
		aux_lv_window_destroy(window);
		check(mock.unmaps==1,"LVGL does not reuse the invalidated mapping after failure");
	}
}

static volatile sig_atomic_t probe_resize;
static volatile sig_atomic_t probe_show;

static void probe_signal(int number){
	if(number==SIGUSR1)probe_resize=1;
	else probe_show=1;
}

static void probe_done(void*opaque,aux_lv_dialog_response response,const char*text){
	aux_lv_dialog**handle=opaque;
	(void)text;
	*handle=NULL;
	printf("dialog probe response=%d\n",response);
	fflush(stdout);
}

static void probe_window(const char*name,aux_lv_window*window,gui_window_info*last){
	gui_window_info info;
	if(!window||gui_window_client_get_info(aux_lv_window_client(window),&info)<0)return;
	if(info.id==last->id&&info.x==last->x&&info.y==last->y&&info.width==last->width&&
		info.height==last->height&&info.z==last->z&&info.focused==last->focused)return;
	printf("DIALOG_WINDOW %s %u %lld %lld %u %u %d %u\n",name,info.id,
		(long long)info.x,(long long)info.y,info.width,info.height,info.z,info.focused?2U:0U);
	*last=info;
}

static __attribute__((noinline)) int test_desktop_dialogs(void){
	aux_lv_window*owner;
	aux_lv_dialog*outer=NULL,*inner=NULL;
	unsigned stage=0;
	unsigned previous_count=0;
	gui_window_info last[3]={0};
	if(aux_lv_init()<0)return 1;
	owner=aux_lv_window_create(&(struct aux_lv_window_create){
		.width=420,.height=500,.title="Dialog probe owner",.decorated=true,
	});
	if(!owner)return 1;
	aux_m3_theme_init(aux_lv_window_display(owner),SHELL_PREFS_THEME_LIGHT);
	if(aux_lv_window_present_full(owner)<0||aux_lv_window_poll(owner,500)<0)goto out;
	outer=aux_lv_dialog_show(owner,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CONFIRM,.title="Dialog probe outer",
		.message="Outer modal dialog",
	},probe_done,&outer);
	if(!outer)goto out;
	inner=aux_lv_dialog_show(aux_lv_dialog_window(outer),&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CONFIRM,.title="Dialog probe inner",
		.message="Inner modal dialog",
	},probe_done,&inner);
	if(!inner)goto out;
	(void)signal(SIGUSR1,probe_signal);
	(void)signal(SIGUSR2,probe_signal);
	puts("dialog probe ready"),fflush(stdout);
	while(aux_lv_window_alive(owner)){
		if(probe_show){
			probe_show=0;
			if(gui_wm_client_show(WM_BUS_PATH,aux_lv_window_id(owner))<0)goto out;
		}
		if(probe_resize){
			probe_resize=0;
			stage++;
			if(aux_lv_window_resize(owner,stage%2?600:420,stage%2?360:500,stage)<0)goto out;
			printf("dialog probe resized=%u\n",stage),fflush(stdout);
		}
		if(aux_lv_window_poll(owner,50)<0)goto out;
		probe_window("owner",owner,&last[0]);
		probe_window("outer",aux_lv_dialog_window(outer),&last[1]);
		probe_window("inner",aux_lv_dialog_window(inner),&last[2]);
		unsigned count=1U+(outer!=NULL)+(inner!=NULL);
		if(count!=previous_count)printf("DIALOG_COUNT %u\n",count),previous_count=count;
		fflush(stdout);
	}
out:
	aux_lv_window_destroy(owner);
	return 0;
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--desktop-probe"))return test_desktop_dialogs();
	if(cmdline_has("gui_lvgl_volume_only")){
		mock_reset();
		test_volume_keys_need_opt_in();
		printf("gui-lvgl-volume-selftest %s\n",failures?"failed":"passed");
		aux_lv_deinit();
		return failures?1:0;
	}
	if(cmdline_has("gui_lvgl_eink_only")){
		mock_reset();
		test_shared_pending_present();
		printf("gui-lvgl-eink-selftest %s\n",failures?"failed":"passed");
		return failures?1:0;
	}
	aux_lv_window*window;
	lv_obj_t*screen;
	lv_obj_t*button;
	lv_obj_t*textarea;
	lv_obj_t*scroll;
	lv_obj_t*scroll_content;
	lv_group_t*group;
	int32_t wheel_step=0;
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=320,
		.height=240,
		.title="lvgl-selftest",
		.decorated=true,
		.map_volume_keys=true,
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
		.event_observer=observe_window_event,
		.event_opaque=&observed_events,
	};

	mock_reset();
	check(aux_lv_init()==0,"lvgl initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL&&aux_lv_window_id(window)==42&&mock.created&&
		mock.info.border_width==WM_BORDER_WIDTH,
		"aux_lv_window creates the requested standard decoration border");
	screen=aux_lv_window_screen(window);
	check(screen!=NULL,"active LVGL screen is available");
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	button=lv_button_create(screen);
	lv_obj_center(button);
	lv_obj_set_size(button,120,40);
	lv_obj_t*label=lv_label_create(button);
	lv_label_set_text(label,"OK");
	lv_obj_center(label);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	textarea=lv_textarea_create(screen);
	lv_obj_set_pos(textarea,150,8);
	lv_obj_set_size(textarea,150,70);
	scroll=lv_obj_create(screen);
	lv_obj_set_pos(scroll,8,8);
	lv_obj_set_size(scroll,120,100);
	lv_obj_set_scroll_dir(scroll,LV_DIR_ALL);
	scroll_content=lv_obj_create(scroll);
	lv_obj_set_size(scroll_content,360,360);
	test_virtual_list(screen);
	test_recycler(screen);
	lv_obj_update_layout(screen);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&mock.presents>=1,
		"LVGL flush path damages and presents through window-client");
	if(window){
		bool padding_clean=true;
		size_t stride=(size_t)(mock.info.stride/sizeof(uint32_t));
		const uint32_t*pixels=(const uint32_t*)mock.pixels;
		for(size_t row=0;row<mock.info.height;row++)
			if(pixels[row*stride+mock.info.width]!=0xff1e2430U)
				padding_clean=false;
		check(padding_clean,"LVGL partial flush preserves padded framebuffer columns");
	}
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={.node_id=7,.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE},
	});
	check(aux_lv_window_dispatch_input(window)==0&&observed_events==1&&
		observed_type==WINDOW_EVENT_ACCESSIBILITY_ACTION,
		"LVGL exposes non-input window events to the application observer");
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,1);
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch accepts a pointer press");
	mock_input_simple(WINDOW_EVENT_POINTER_CANCEL);
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch accepts a pointer cancellation");
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,0);
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending()&&button_clicks==0,
		"cancelled pointer presses do not activate a stale LVGL control");
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==1,
		"a fresh pointer press still activates the LVGL control");
	test_click_slop(window);
	test_pointer_drag_cancel(window);
	test_generic_drag_cancel(window,screen);
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input_simple(WINDOW_EVENT_POINTER_LEAVE);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_POINTER_BUTTON,0,160,120,0,0,BTN_LEFT,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==3,
		"pointer leave cancels a pressed LVGL control without activation");
	mock_input(WINDOW_EVENT_TOUCH_DOWN,0,160,120,4,0,BTN_TOUCH,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_DOWN,0,10,10,5,0,BTN_TOUCH,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_CANCEL,0,10,10,5,0,BTN_TOUCH,0);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_UP,0,160,120,4,0,BTN_TOUCH,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==4,
		"secondary touch slots do not cancel the active LVGL press");
	mock_input(WINDOW_EVENT_TOUCH_DOWN,0,160,120,7,0,BTN_TOUCH,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_MOTION,WINDOW_EVENT_OVERFLOW,160,120,7,0,0,0);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_UP,0,160,120,7,0,BTN_TOUCH,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==4,
		"overflow cancels an incomplete LVGL touch press");
	mock_input(WINDOW_EVENT_TOUCH_DOWN,0,160,120,8,0,BTN_TOUCH,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_UP,0,160,120,8,0,BTN_TOUCH,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==5,
		"a fresh LVGL touch press works after overflow recovery");
	test_touch_drag_cancel(window);
	mock_input(WINDOW_EVENT_TOUCH_DOWN,0,160,120,9,0,BTN_TOUCH,1);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_CANCEL,0,160,120,9,0,BTN_TOUCH,0);
	(void)aux_lv_window_dispatch_input(window);
	mock_input(WINDOW_EVENT_TOUCH_UP,0,160,120,9,0,BTN_TOUCH,0);
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==5,
		"touch cancellation suppresses activation from the matching slot");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_STYLUS_DOWN,
		.stylus={.local_x=160,.local_y=120,.slot=10,
			.flags=WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_STYLUS_CANCEL,
		.stylus={.local_x=160,.local_y=120,.slot=10,
			.flags=WINDOW_STYLUS_IN_RANGE},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_STYLUS_UP,
		.stylus={.local_x=160,.local_y=120,.slot=10},
	});
	check(aux_lv_window_dispatch_input(window) == 0 && button_clicks == 5,
		"stylus cancellation releases the LVGL press without activation");
	group=lv_obj_get_group(button);
	check(group&&lv_obj_get_group(textarea)==group,
		"interactive LVGL controls join the window input group");
	lv_group_focus_obj(button);
	dispatch_window_key(window,KEY_ENTER,1);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==6,"keyboard Enter activates the focused LVGL button");
	dispatch_window_key(window,KEY_ENTER,1);
	mock_input_simple(WINDOW_EVENT_KEYBOARD_RESET);
	(void)aux_lv_window_dispatch_input(window);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==6,"keyboard reset cancels a held Enter without activation");
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	check(lv_group_get_focused(group)==textarea,"Tab focuses the next LVGL control");
	dispatch_window_key(window,KEY_VOLUMEDOWN,1);
	dispatch_window_key(window,KEY_VOLUMEDOWN,0);
	check(lv_group_get_focused(group)==button,"volume down focuses the next LVGL control");
	dispatch_window_key(window,KEY_VOLUMEUP,1);
	dispatch_window_key(window,KEY_VOLUMEUP,0);
	check(lv_group_get_focused(group)==textarea,"volume up focuses the previous LVGL control");
	check(aux_lv_window_set_map_volume_keys(window,false)==0,"a window gives the volume keys back");
	dispatch_window_key(window,KEY_VOLUMEDOWN,1);
	dispatch_window_key(window,KEY_VOLUMEDOWN,0);
	check(lv_group_get_focused(group)==textarea,"volume down leaves the focus once unmapped");
	check(aux_lv_window_set_map_volume_keys(window,true)==0,"a window takes the volume keys again");
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	check(lv_group_get_focused(group)==button,"Shift+Tab focuses the previous LVGL control");
	lv_group_focus_obj(textarea);
	lv_textarea_set_text(textarea,"");
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_A,1);
	dispatch_window_key(window,KEY_A,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	dispatch_window_key(window,KEY_CAPSLOCK,1);
	dispatch_window_key(window,KEY_CAPSLOCK,0);
	dispatch_window_key(window,KEY_B,1);
	dispatch_window_key(window,KEY_B,0);
	dispatch_window_key(window,KEY_RIGHTSHIFT,1);
	dispatch_window_key(window,KEY_C,1);
	dispatch_window_key(window,KEY_C,0);
	dispatch_window_key(window,KEY_RIGHTSHIFT,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_1,1);
	dispatch_window_key(window,KEY_1,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	check(strcmp(lv_textarea_get_text(textarea),"ABc!")==0,
		"Linux QWERTY mapping applies Shift, Caps Lock, and shifted punctuation");
	dispatch_window_key(window,KEY_CAPSLOCK,1);
	dispatch_window_key(window,KEY_CAPSLOCK,0);
	test_direct_evdev_key(window,textarea);
	test_direct_evdev_pointer(window);
	test_direct_evdev_drag(window,screen);
	test_editable_drag(window,screen);
	test_drag_return_cancel(window,screen);
	test_scroll_drag(window,scroll);
	test_document_drag(window,screen);
	test_arc_drag(window,screen);
	test_dropdown_drag_cancel(window,screen);
	test_nested_press_target_cancel(window,screen);
	test_screen_scroll_drag(window,screen);
	test_long_press_and_repress(window,screen);
	test_still_press(window,screen);
	test_horizontal_scroll_axis(window,screen);
	test_deleted_press_watch(window,screen);
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	mock_input_simple(WINDOW_EVENT_KEYBOARD_RESET);
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch releases keypad modifiers on keyboard reset");
	mock_input(WINDOW_EVENT_POINTER_AXIS,0,20,20,0,EV_REL,REL_WHEEL,-1);
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending()&&
		(wheel_step=lv_obj_get_scroll_y(scroll))>0,
		"window pointer wheel scrolls the LVGL object under the pointer");
	mock_input(WINDOW_EVENT_POINTER_AXIS,0,20,20,0,EV_REL,REL_WHEEL_HI_RES,120);
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_y(scroll)==0,
		"high-resolution window wheel input uses Linux 120-unit detents");
	mock_input(WINDOW_EVENT_POINTER_AXIS,0,20,20,0,EV_REL,REL_HWHEEL,-1);
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_x(scroll)>0,
		"horizontal window wheel input scrolls the LVGL object under the pointer");
	test_direct_evdev_wheel(window,scroll,wheel_step);
	test_configure_lifecycle(window,screen,&options);
	test_transparent_window();
	test_solid_window();
	test_modal_transient_window();
	test_paused_transient_focus();
	test_accessibility_bridge();
	test_accessibility_recycler_rebind();
	test_accessibility_containers();
	test_accessibility_stage1_red();
	test_accessibility_stage1_semantics();
	test_present_observer_lifetime();
	test_present_timeouts();
	test_active_poll_waits();
	test_active_layout_settles();
	test_active_layout_draws();
	test_active_layouts_settle_apart();
	test_wake_fd_transport();
	test_idle_poll_has_no_periodic_wakeup();
	test_paused_poll_waits_without_wakeup();
	test_stopped_poll_reads_wake_fd();
	test_poll_observer_lifetime();
	test_stopped_poll_waits_by_transport();
	test_frame_request_timeout();
	test_shared_pending_present();
	test_direct_frame();
	test_render_paths();
	test_watch_ambient_lvgl();
	test_watch_ambient_owner();
	test_watch_ambient_bus_owner();
	test_watch_ambient_retire_failure();
	test_watch_ambient_owner_stop_restore();
	test_watch_ambient_animation_scope();
	if(failures){
		printf("%u lvgl selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-lvgl-selftest passed");
	return 0;
}
