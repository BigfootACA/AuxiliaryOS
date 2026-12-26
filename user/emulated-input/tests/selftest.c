/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../emulated-input-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<aux/permissions.h>
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include<task-role.h>

#ifndef EMULATED_INPUT_UI_EXIT_API
#define EMULATED_INPUT_UI_EXIT_API 0
extern bool emulated_input_ui_has_exit(
	const emulated_input_ui*ui
)__attribute__((weak));
#endif

#define TEST_FRAME_MAX 32U
/* The unit owns the real path, and a test serves its own. */
#define TEST_GESTURE_PATH "/system/emulated-input-selftest"
#define TEST_KEYBOARD_PATH "/system/emulated-input-selftest/keyboard"
#define TEST_SERVICE_BINARY "/kifs/bin/emulated-input-selftest"

struct fake_send{
	emulated_input_event events[TEST_FRAME_MAX];
	size_t count;
	unsigned failures;
	int failure;
};

struct recorder{
	emulated_input_event events[TEST_FRAME_MAX];
	bool synthetic[TEST_FRAME_MAX];
	size_t count;
};

static unsigned passed,failed;
static window_fake window_mock;
static unsigned observed_events;

static void check(bool condition,const char*message){
	if(condition)passed++;
	else{
		failed++;
		printf("FAIL: %s\n",message);
	}
}

static void observe_event(void*opaque,aux_lv_window*window,
	const struct window_event*event){
	(void)opaque;(void)window;(void)event;
	observed_events++;
}

static int fake_send(void*opaque,const emulated_input_event*events,size_t count){
	struct fake_send*fake=opaque;
	if(count>TEST_FRAME_MAX){
		errno=E2BIG;
		return -1;
	}
	memcpy(fake->events,events,count*sizeof(events[0]));
	fake->count=count;
	if(fake->failures){
		fake->failures--;
		errno=fake->failure?:EIO;
		return -1;
	}
	return 0;
}

static void fake_reset(struct fake_send*fake){
	memset(fake,0,sizeof(*fake));
}

static bool event_is(const struct fake_send*fake,size_t index,uint16_t type,
	uint16_t code,int32_t value){
	return index<fake->count&&fake->events[index].type==type&&
		fake->events[index].code==code&&fake->events[index].value==value;
}

static bool recorded_is(const struct recorder*recorder,size_t index,
	uint16_t type,uint16_t code,int32_t value){
	return index<recorder->count&&recorder->events[index].type==type&&
		recorder->events[index].code==code&&
		recorder->events[index].value==value;
}

static bool recorded_synthetic(const struct recorder*recorder,size_t index){
	return index<recorder->count&&recorder->synthetic[index];
}

static void test_model(void){
	struct fake_send fake;
	emulated_input_model model;
	fake_reset(&fake);
	emulated_input_model_init(&model,fake_send,&fake);
	check(!emulated_input_model_press_key(&model,KEY_A)&&fake.count==4&&
		event_is(&fake,0,EV_KEY,KEY_A,1)&&
		event_is(&fake,1,EV_SYN,SYN_REPORT,0)&&
		event_is(&fake,2,EV_KEY,KEY_A,0)&&
		event_is(&fake,3,EV_SYN,SYN_REPORT,0),
		"a key click injects a complete press and release frame");
	fake_reset(&fake);
	check(!emulated_input_model_set_modifier(&model,EMULATED_INPUT_CTRL,true)&&
		emulated_input_model_modifier_active(&model,EMULATED_INPUT_CTRL)&&
		fake.count==2&&event_is(&fake,0,EV_KEY,KEY_LEFTCTRL,1)&&
		event_is(&fake,1,EV_SYN,SYN_REPORT,0),
		"a modifier stays pressed until it is released");
	fake_reset(&fake);
	check(!emulated_input_model_press_key(&model,KEY_C)&&fake.count==4&&
		event_is(&fake,0,EV_KEY,KEY_C,1),
		"a key click uses the modifiers already held by the device");
	fake_reset(&fake);
	check(!emulated_input_model_release_modifiers(&model)&&fake.count==2&&
		event_is(&fake,0,EV_KEY,KEY_LEFTCTRL,0)&&
		event_is(&fake,1,EV_SYN,SYN_REPORT,0)&&
		!model.modifiers,"releasing modifiers returns the device to rest");
	fake_reset(&fake);
	fake.failures=1;
	fake.failure=EACCES;
	check(emulated_input_model_set_modifier(&model,EMULATED_INPUT_SHIFT,true)<0&&
		errno==EACCES&&!model.modifiers,
		"a refused modifier injection leaves the model unchanged");
	fake_reset(&fake);
	check(!emulated_input_model_set_modifier(&model,EMULATED_INPUT_SHIFT,true)&&
		!emulated_input_model_set_modifier(&model,EMULATED_INPUT_ALT,true)&&
		!emulated_input_model_release_modifiers(&model)&&fake.count==3,
		"releasing several modifiers emits each release in one frame");
}

static size_t find_key(const emulated_input_ui*ui,uint16_t code){
	for(size_t index=0;index<ui->key_count;index++)
		if(ui->keys[index].code==code)return index;
	return SIZE_MAX;
}

static size_t find_modifier(const emulated_input_ui*ui,uint32_t modifier){
	for(size_t index=0;index<ui->modifier_count;index++)
		if(ui->modifiers[index].modifier==modifier)return index;
	return SIZE_MAX;
}

static void test_ui(void){
	struct fake_send fake;
	emulated_input_model model;
	emulated_input_ui ui;
	struct aux_lv_window_create options={
		.width=640,
		.height=480,
		.title="Emulated Input",
		.fullscreen=true,
		.no_keyboard_focus = true,
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	size_t key,modifier;
	fake_reset(&fake);
	window_fake_init(&window_mock,640,480);
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open the emulated input window");
	check((window_mock.info.flags & WINDOW_CREATE_NO_KEYBOARD_FOCUS) != 0,
		"the emulated input window ignores keyboard focus");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	emulated_input_model_init(&model,fake_send,&fake);
	emulated_input_ui_init(&ui,&model,true,"Test Keyboard",0);
	emulated_input_ui_build(screen,&ui);
	lv_obj_invalidate(screen);
	lv_refr_now(lv_obj_get_display(screen));
	check(ui.key_count>=50&&
		ui.modifier_count==EMULATED_INPUT_UI_MODIFIER_MAX,
		"the window has modifier and key buttons");
	check(!EMULATED_INPUT_UI_EXIT_API||
		(emulated_input_ui_has_exit&&emulated_input_ui_has_exit(&ui)),
		"the emulated input window has an exit action");
	key=find_key(&ui,KEY_A);
	modifier=find_modifier(&ui,EMULATED_INPUT_CTRL);
	check(key!=SIZE_MAX&&modifier!=SIZE_MAX,"the Ctrl and A controls exist");
	if(key!=SIZE_MAX){
		fake_reset(&fake);
		lv_obj_send_event(ui.keys[key].object,LV_EVENT_CLICKED,NULL);
		check(fake.count==4&&event_is(&fake,0,EV_KEY,KEY_A,1)&&
			event_is(&fake,2,EV_KEY,KEY_A,0),
			"the A button sends its key frame");
	}
	if(modifier!=SIZE_MAX){
		fake_reset(&fake);
		lv_obj_add_state(ui.modifiers[modifier].object,LV_STATE_CHECKED);
		lv_obj_send_event(ui.modifiers[modifier].object,
			LV_EVENT_VALUE_CHANGED,NULL);
		check(fake.count==2&&event_is(&fake,0,EV_KEY,KEY_LEFTCTRL,1)&&
			emulated_input_model_modifier_active(&model,EMULATED_INPUT_CTRL),
			"the Ctrl chip presses Ctrl");
		fake_reset(&fake);
		check(!emulated_input_ui_release_modifiers(&ui)&&fake.count==2&&
			event_is(&fake,0,EV_KEY,KEY_LEFTCTRL,0),
			"the release action lifts every held modifier");
	}
	{
		size_t keys=ui.key_count;
		check(emulated_input_ui_activate_modifier(&ui,EMULATED_INPUT_CTRL,true)==0,
			"hold Ctrl over a rebuild");
		/* As the host rebuilds the page for a new theme. */
		lv_obj_clean(screen);
		emulated_input_ui_build(screen,&ui);
		check(ui.key_count==keys&&ui.modifier_count==EMULATED_INPUT_UI_MODIFIER_MAX,
			"a rebuilt keyboard has every key and modifier once");
		modifier=find_modifier(&ui,EMULATED_INPUT_CTRL);
		check(modifier!=SIZE_MAX&&
			lv_obj_has_state(ui.modifiers[modifier].object,LV_STATE_CHECKED),
			"and still shows the modifier that is held");
		check(!emulated_input_ui_release_modifiers(&ui),"let go of Ctrl");
	}
	if(EMULATED_INPUT_UI_EXIT_API&&emulated_input_ui_has_exit&&
		emulated_input_ui_has_exit(&ui)){
		lv_obj_send_event(ui.exit,LV_EVENT_CLICKED,NULL);
		check(emulated_input_ui_event(NULL,&ui)==AUX_LV_APP_EVENT_QUIT,
			"the exit action reaches the app host shutdown path");
	}
	emulated_input_ui_destroy(&ui);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	window_fake_init(&window_mock,640,480);
	options.secure_input=true;
	options.event_observer=observe_event;
	options.event_opaque=NULL;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a secure input window");
	if(window){
		struct window_event event={
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_KEYBOARD_KEY,
			.flags=WINDOW_EVENT_SYNTHETIC,
			.input={.input_code=KEY_A,.input_value=1},
		};
		window_fake_events(&window_mock,&event,1);
		check(aux_lv_window_dispatch_input(window)==0&&observed_events==0,
			"a secure window drops synthetic input before its observer");
		event.flags=0;
		window_fake_events(&window_mock,&event,1);
		check(aux_lv_window_dispatch_input(window)==0&&observed_events==1,
			"a secure window still receives physical input");
		check(aux_lv_window_set_secure_input(window,false)==0,
			"a window leaves secure input mode");
		event.flags=WINDOW_EVENT_SYNTHETIC;
		window_fake_events(&window_mock,&event,1);
		check(aux_lv_window_dispatch_input(window)==0&&observed_events==2,
			"an ordinary window accepts synthetic input again");
		aux_lv_window_destroy(window);
	}
	window_fake_fini(&window_mock);
}

static uint64_t now_ms(void){
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC,&time);
	return (uint64_t)time.tv_sec*1000U+(uint64_t)(time.tv_nsec/1000000);
}

static void record_event(int bus,int subscription,const ipcbus_message*message,
	void*opaque){
	struct recorder*recorder=opaque;
	int64_t type,code,value;
	bool synthetic=false;
	(void)bus;(void)subscription;
	if(message->type!=IPCBUS_MSG_EVENT||recorder->count>=TEST_FRAME_MAX)return;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"type"),&type)||
	   !ipcbus_view_int(ipcbus_view_get(message->value,"code"),&code)||
	   !ipcbus_view_int(ipcbus_view_get(message->value,"value"),&value)||
	   !ipcbus_view_bool(ipcbus_view_get(message->value,"synthetic"),&synthetic))return;
	recorder->events[recorder->count++]=(emulated_input_event){
		(uint16_t)type,(uint16_t)code,(int32_t)value};
	recorder->synthetic[recorder->count-1]=synthetic;
}

static int wait_events(int bus,struct recorder*recorder,size_t count){
	uint64_t deadline=now_ms()+2000;
	while(recorder->count<count&&now_ms()<deadline){
		if(ipcbus_poll(bus,10)<0&&errno!=EINTR)return -1;
	}
	if(recorder->count<count){
		errno=ETIMEDOUT;
		return -1;
	}
	return 0;
}

static int open_session(int bus,const char*device,char*path,size_t size){
	ipcbus_value*request=ipcbus_value_map();
	ipcbus_result result={0};
	const char*value;
	int error=0;
	int r;
	if(!request){
		errno=ENOMEM;
		return -1;
	}
	r=ipcbus_call_method(bus,device,"Open",request,&result);
	ipcbus_value_free(request);
	if(r<0)return -1;
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=result.status?result.status:EIO;
	value=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!error&&(!value||snprintf(path,size,"%s",value)<0||strlen(value)>=size))
		error=EBADMSG;
	ipcbus_result_release(bus,&result);
	if(error){
		errno=error;
		return -1;
	}
	return 0;
}

static int inject_raw(int bus,const char*path,
	const emulated_input_event*events,size_t count){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	r=ipcbus_write_map_begin(&writer);
	if(!r)r=ipcbus_write_key(&writer,"events");
	if(!r)r=ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<count&&!r;index++){
		if(!(r=ipcbus_write_map_begin(&writer)))r=ipcbus_write_key(&writer,"type");
		if(!r)r=ipcbus_write_int(&writer,events[index].type);
		if(!r)r=ipcbus_write_key(&writer,"code");
		if(!r)r=ipcbus_write_int(&writer,events[index].code);
		if(!r)r=ipcbus_write_key(&writer,"value");
		if(!r)r=ipcbus_write_int(&writer,events[index].value);
		if(!r)r=ipcbus_write_map_end(&writer);
	}
	if(!r)r=ipcbus_write_array_end(&writer);
	if(!r)r=ipcbus_write_map_end(&writer);
	if(!r)r=ipcbus_call_method_writer(bus,path,"Inject",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0)return -1;
	if(r){
		errno=r;
		return -1;
	}
	if(result.status<0)r=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)r=result.status?result.status:EIO;
	ipcbus_result_release(bus,&result);
	if(r){
		errno=r;
		return -1;
	}
	return 0;
}

static int denial_child(const char*device,const char*touch,
	const char*parent_session,bool drop_uid){
	emulated_input_client denied={.bus=-1};
	emulated_input_touch_caps touch_caps;
	emulated_input_event events[2]={
		{EV_KEY,KEY_A,1},{EV_SYN,SYN_REPORT,0},
	};
	int bus,result=0;
	if(drop_uid){
		if(setgroups(0,NULL)||setresgid(1234,1234,1234)||
		   setresuid(1234,1234,1234))return 64;
	}else if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)return 64;
	if(!emulated_input_client_open(&denied,device)||errno!=EACCES)result|=1;
	emulated_input_client_close(&denied);
	if(!emulated_input_client_open_touch(&denied,touch,&touch_caps)||
	   errno!=EACCES)result|=8;
	emulated_input_client_close(&denied);
	bus=ipcbus_create();
	if(bus<0)result|=4;
	else if(!inject_raw(bus,parent_session,events,2)||errno!=EACCES)result|=2;
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int ctrl_writer_child(const char*device,int ready){
	emulated_input_client client={.bus=-1};
	emulated_input_event events[2]={
		{EV_KEY,KEY_LEFTCTRL,1},{EV_SYN,SYN_REPORT,0},
	};
	if(emulated_input_client_open(&client,device)<0)return 2;
	if(emulated_input_client_send(&client,events,2)<0)return 3;
	if(write(ready,"R",1)!=1)return 4;
	close(ready);
	for(;;)pause();
}

static bool session_keys_up(int bus,const char*path){
	ipcbus_result result={0};
	bool up=false;
	if(ipcbus_read_property(bus,path,"State",&result)>=0&&result.status>=0&&
	   !(result.flags&IPCBUS_MSGF_ERROR)){
		ipcbus_view keys=ipcbus_view_get(result.value,"keys");
		up=keys.at&&ipcbus_view_type(keys)==IPCBUS_TYPE_MAP&&
			ipcbus_view_count(keys)==0;
	}
	ipcbus_result_release(bus,&result);
	return up;
}

static const emulated_input_touch_caps mt_caps={
	.multitouch=true,.has_slot=true,.has_tracking_id=true,.has_touch_key=true,
	.x_min=0,.x_max=1079,.y_min=0,.y_max=2399,.slot_max=1,.tracking_max=65535,
};

static const emulated_input_touch_caps st_caps={
	.x_min=0,.x_max=32767,.y_min=0,.y_max=32767,
};

static bool events_are(const emulated_input_event*events,int count,
	const emulated_input_event*expected,int wanted){
	return count==wanted&&!memcmp(events,expected,(size_t)wanted*sizeof(*events));
}

static void test_gesture_expansion(void){
	static emulated_input_step steps[EMULATED_INPUT_STEP_MAX];
	int count;
	int32_t x1,y1,x2,y2,x,y;
	unsigned ms;
	bool monotone=true,frames=true;
	int32_t last_x,last_y;
	count=emulated_input_expand_tap(steps,EMULATED_INPUT_STEP_MAX,100,200);
	check(count==3&&steps[0].op==EMULATED_INPUT_OP_DOWN&&
		steps[0].x==100&&steps[0].y==200&&
		steps[1].op==EMULATED_INPUT_OP_WAIT&&steps[1].ms==EMULATED_INPUT_TAP_MS&&
		steps[2].op==EMULATED_INPUT_OP_UP,
		"a tap is a down, a short hold and an up");
	errno=0;
	check(emulated_input_expand_tap(steps,2,1,1)<0&&errno==E2BIG,
		"a tap that does not fit the step buffer is refused");
	count=emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,
		100,1000,500,200,320);
	check(count==42&&steps[0].op==EMULATED_INPUT_OP_DOWN&&
		steps[0].x==100&&steps[0].y==1000&&
		steps[count-1].op==EMULATED_INPUT_OP_UP,
		"a 320 ms swipe is a down, twenty paced moves and an up");
	last_x=steps[0].x;last_y=steps[0].y;
	for(int index=1;index<count-1;index++){
		bool wait=index%2==1;
		if(wait){
			frames=frames&&steps[index].op==EMULATED_INPUT_OP_WAIT&&
				steps[index].ms==EMULATED_INPUT_FRAME_MS;
			continue;
		}
		frames=frames&&steps[index].op==EMULATED_INPUT_OP_MOVE;
		monotone=monotone&&steps[index].x>=last_x&&steps[index].y<=last_y;
		last_x=steps[index].x;last_y=steps[index].y;
	}
	check(frames,"every swipe move follows one 16 ms frame wait");
	check(monotone&&last_x==500&&last_y==200,
		"swipe coordinates are monotone and end on the target");
	count=emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,5,5,5,5,16);
	check(count==4&&steps[2].op==EMULATED_INPUT_OP_MOVE&&steps[2].x==5,
		"the shortest swipe has one move");
	count=emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,0,0,9,9,
		EMULATED_INPUT_SWIPE_MAX_MS);
	check(count==(int)(2+2*(EMULATED_INPUT_SWIPE_MAX_MS/EMULATED_INPUT_FRAME_MS))&&
		(unsigned)count<=EMULATED_INPUT_STEP_MAX,
		"the longest swipe fits the step buffer");
	errno=0;
	check(emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,0,0,1,1,15)<0&&
		errno==EINVAL&&
		emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,0,0,1,1,
		EMULATED_INPUT_SWIPE_MAX_MS+1)<0,
		"a swipe outside 16..10000 ms is refused");
	check(!emulated_input_parse_tap("100,200",&x,&y)&&x==100&&y==200,
		"--tap parses X,Y");
	check(emulated_input_parse_tap("100",&x,&y)<0&&
		emulated_input_parse_tap("1,2,3",&x,&y)<0&&
		emulated_input_parse_tap("a,b",&x,&y)<0&&
		emulated_input_parse_tap("1,",&x,&y)<0&&
		emulated_input_parse_tap(",2",&x,&y)<0&&
		emulated_input_parse_tap("1,,2",&x,&y)<0&&
		emulated_input_parse_tap("1.5,2",&x,&y)<0&&
		emulated_input_parse_tap("1, 2",&x,&y)<0&&
		emulated_input_parse_tap("99999999999,2",&x,&y)<0&&
		emulated_input_parse_tap("",&x,&y)<0&&
		emulated_input_parse_tap(NULL,&x,&y)<0,
		"--tap refuses anything but two integers");
	check(!emulated_input_parse_swipe("1,2,3,4",&x1,&y1,&x2,&y2,&ms)&&
		x1==1&&y1==2&&x2==3&&y2==4&&ms==EMULATED_INPUT_SWIPE_DEFAULT_MS&&
		!emulated_input_parse_swipe("1,2,3,4,500",&x1,&y1,&x2,&y2,&ms)&&
		ms==500,"--swipe parses four numbers and an optional duration");
	check(emulated_input_parse_swipe("1,2,3",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("1,2,3,4,5,6",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("1,2,3,4,0",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("1,2,3,4,10001",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("1,2,3,x",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("1,2,3,4,",&x1,&y1,&x2,&y2,&ms)<0&&
		emulated_input_parse_swipe("",&x1,&y1,&x2,&y2,&ms)<0,
		"--swipe refuses bad counts, numbers and durations");
}

static void test_gesture_frames(void){
	emulated_input_touch_state state;
	emulated_input_event events[EMULATED_INPUT_STEP_EVENTS_MAX];
	emulated_input_step down={.op=EMULATED_INPUT_OP_DOWN,.x=540,.y=1200};
	emulated_input_step move={.op=EMULATED_INPUT_OP_MOVE,.x=560,.y=1100};
	emulated_input_step up={.op=EMULATED_INPUT_OP_UP};
	emulated_input_step wait={.op=EMULATED_INPUT_OP_WAIT,.ms=16};
	const emulated_input_event down_mt[]={
		{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,0},
		{EV_ABS,ABS_MT_POSITION_X,540},{EV_ABS,ABS_MT_POSITION_Y,1200},
		{EV_KEY,BTN_TOUCH,1},{EV_SYN,SYN_REPORT,0},
	};
	const emulated_input_event move_mt[]={
		{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_POSITION_X,560},{EV_ABS,ABS_MT_POSITION_Y,1100},
		{EV_SYN,SYN_REPORT,0},
	};
	const emulated_input_event up_mt[]={
		{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,-1},{EV_KEY,BTN_TOUCH,0},
		{EV_SYN,SYN_REPORT,0},
	};
	const emulated_input_event down_st[]={
		{EV_ABS,ABS_X,540},{EV_ABS,ABS_Y,1200},{EV_SYN,SYN_REPORT,0},
	};
	int count;
	emulated_input_touch_state_init(&state);
	count=emulated_input_step_events(&mt_caps,&state,&down,events,8);
	check(events_are(events,count,down_mt,6),
		"a multitouch down is slot, tracking id, position, BTN_TOUCH and SYN_REPORT");
	count=emulated_input_step_events(&mt_caps,&state,&move,events,8);
	check(events_are(events,count,move_mt,4),
		"a multitouch move names its slot, then the position and SYN_REPORT");
	count=emulated_input_step_events(&mt_caps,&state,&wait,events,8);
	check(count==0,"a wait carries no events");
	count=emulated_input_step_events(&mt_caps,&state,&up,events,8);
	check(events_are(events,count,up_mt,4),
		"a multitouch up lifts the tracking id and BTN_TOUCH");
	count=emulated_input_step_events(&mt_caps,&state,&down,events,8);
	check(count==6&&events[1].code==ABS_MT_TRACKING_ID&&events[1].value==1,
		"the next touch gets the next tracking id");
	errno=0;
	check(emulated_input_step_events(&mt_caps,&state,&down,events,8)<0&&
		errno==EINVAL,"a second down on a held slot is refused");
	emulated_input_touch_state_init(&state);
	errno=0;
	check(emulated_input_step_events(&mt_caps,&state,&move,events,8)<0&&
		errno==EINVAL&&emulated_input_step_events(&mt_caps,&state,&up,events,8)<0,
		"a move or up without a down is refused");
	down.x=1080;
	errno=0;
	check(emulated_input_step_events(&mt_caps,&state,&down,events,8)<0&&
		errno==EINVAL,"a point outside the device's axes is refused, not clamped");
	down.x=540;down.slot=2;
	check(emulated_input_step_events(&mt_caps,&state,&down,events,8)<0,
		"a slot beyond the device's slots is refused");
	emulated_input_touch_state_init(&state);
	down.slot=0;
	count=emulated_input_step_events(&st_caps,&state,&down,events,8);
	check(events_are(events,count,down_st,3),
		"a single touch down without BTN_TOUCH is the position and SYN_REPORT");
}

static void test_rate_limit(const char*device){
	emulated_input_event events[65];
	char path[EMULATED_INPUT_PATH_MAX]={0};
	char invalid_path[EMULATED_INPUT_PATH_MAX]={0};
	bool burst=true,limited=false;
	int bus=ipcbus_create(),invalid_bus=-1;
	for(size_t index=0;index<sizeof(events)/sizeof(events[0]);index++)
		events[index]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	check(bus>=0,"create a bus for injection limits");
	if(bus<0)return;
	check(!open_session(bus,device,path,sizeof(path)),
		"open an injection limit session");
	if(!path[0])goto out;
	invalid_bus=ipcbus_create();
	check(invalid_bus>=0,"create a bus for invalid event validation");
	if(invalid_bus>=0){
		check(!open_session(invalid_bus,device,invalid_path,sizeof(invalid_path)),
			"open a session for invalid event validation");
		if(invalid_path[0]){
			events[0]=(emulated_input_event){EV_REL,REL_X,1};
			errno=0;
			check(inject_raw(invalid_bus,invalid_path,events,1)<0&&errno==EINVAL,
				"a keyboard injection session rejects non-key event types");
		}
		ipcbus_destroy(invalid_bus);
		invalid_bus=-1;
	}
	for (size_t index = 0; index < ARRAY_SIZE(events); index++) {
		events[index] = (emulated_input_event) {
			.type = EV_SYN, .code = SYN_REPORT, .value = 0,
		};
	}
	check(inject_raw(bus,path,events,sizeof(events)/sizeof(events[0]))<0&&errno==E2BIG,
		"one Inject carries at most 64 events");
	for(unsigned index=0;index<8&&burst;index++)
		if(inject_raw(bus,path,events,64)<0)burst=false;
	check(burst,"the initial injection burst is accepted");
	for(unsigned index=0;index<16&&!limited;index++)
		if(inject_raw(bus,path,events,64)<0)limited=errno==EAGAIN;
	check(limited,"injection rate above the sustained limit is refused");
out:
	if(invalid_bus>=0)ipcbus_destroy(invalid_bus);
	ipcbus_destroy(bus);
}

struct touch_found{
	char path[EMULATED_INPUT_PATH_MAX];
	emulated_input_touch_caps caps;
};

static void remember_touch(void*opaque,const char*path,const char*name,
	const emulated_input_touch_caps*caps){
	struct touch_found*found=opaque;
	(void)name;
	if(found->path[0])return;
	snprintf(found->path,sizeof(found->path),"%s",path);
	found->caps=*caps;
}

/* Who asks for a gesture: a root shell, root with no role, a plain user, or this process's own service. */
enum gesture_caller{GESTURE_ADMIN,GESTURE_NONE,GESTURE_USER,GESTURE_SERVICE};

/* The request to the service object as the process at hand is, and the errno it fails with. */
static int gesture_call_status(const emulated_input_gesture_request*request){
	char message[128]={0};
	if(!emulated_input_gesture_call(request,message,sizeof(message)))return 0;
	return errno>0&&errno<255?errno:254;
}

/*
 * The admin role takes hold at an exec, and an admin root keeps it through
 * the next, so a root shell is this image again, which then asks.
 */
static int gesture_exec_admin(const emulated_input_gesture_request*request){
	char numbers[7][16];
	char*args[]={
		(char*)TEST_SERVICE_BINARY,(char*)"--gesture-caller",
		(char*)(request->service?request->service:""),
		(char*)(request->device?request->device:""),
		numbers[0],numbers[1],numbers[2],numbers[3],numbers[4],numbers[5],
		numbers[6],NULL,
	};
	snprintf(numbers[0],sizeof(numbers[0]),"%d",request->swipe);
	snprintf(numbers[1],sizeof(numbers[1]),"%d",request->x1);
	snprintf(numbers[2],sizeof(numbers[2]),"%d",request->y1);
	snprintf(numbers[3],sizeof(numbers[3]),"%d",request->x2);
	snprintf(numbers[4],sizeof(numbers[4]),"%d",request->y2);
	snprintf(numbers[5],sizeof(numbers[5]),"%u",request->ms);
	snprintf(numbers[6],sizeof(numbers[6]),"%u",request->wait_ms);
	execv(args[0],args);
	return 253;
}

static int gesture_caller_main(char**argv){
	emulated_input_gesture_request request={
		.service=argv[2][0]?argv[2]:NULL,.device=argv[3][0]?argv[3]:NULL,
		.swipe=atoi(argv[4]),.x1=atoi(argv[5]),.y1=atoi(argv[6]),
		.x2=atoi(argv[7]),.y2=atoi(argv[8]),
		.ms=(unsigned)strtoul(argv[9],NULL,10),
		.wait_ms=(unsigned)strtoul(argv[10],NULL,10),
	};
	return gesture_call_status(&request);
}

/* The request to the service object, from a child that is who asks. */
static int gesture_child(const emulated_input_gesture_request*request,
	enum gesture_caller who){
	switch(who){
		case GESTURE_ADMIN:
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0)<0)return 255;
			return gesture_exec_admin(request);
		case GESTURE_NONE:
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0)return 255;
			break;
		case GESTURE_USER:
			if(setgroups(0,NULL)||setresgid(1234,1234,1234)||
			   setresuid(1234,1234,1234))return 255;
			break;
		case GESTURE_SERVICE:break;
	}
	return gesture_call_status(request);
}

/* The errno a request fails with from such a process, 0 when it works. */
static int gesture_from(const emulated_input_gesture_request*request,
	enum gesture_caller who){
	int status=0;
	pid_t child=fork();
	if(child==0)_exit(gesture_child(request,who));
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

struct abort_state{
	unsigned left;
};

static bool alive_while_left(void*opaque){
	struct abort_state*state=opaque;
	if(!state->left)return false;
	state->left--;
	return true;
}

static bool device_gone(int bus,const char*path){
	ipcbus_result result={0};
	bool gone=ipcbus_read_property(bus,path,"Info",&result)<0||
		result.status<0||(result.flags&IPCBUS_MSGF_ERROR);
	ipcbus_result_release(bus,&result);
	return gone;
}

static void test_gesture_authorization(void){
	ipcbus_message root={.uid=0,.caps=~UINT64_C(0)};
	ipcbus_message other=root;
	const char*env=EMULATED_INPUT_CALLERS_ENV;
	setenv(env,"apphost-input-test,emulated-input",1);
	root.role=AUX_ROLE_NONE;
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"root with no role may not script touch, as a service that dropped its role may not");
	root.role=AUX_ROLE_ADMIN;
	check(ipcbus_peer_admin_or_unit(&root,env),
		"a root shell with the admin role may script touch");
	root.caps&=~(UINT64_C(1)<<CAP_SYS_ADMIN);
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"the admin role without CAP_SYS_ADMIN may not");
	root.caps=~UINT64_C(0);
	root.role=AUX_ROLE_SERVICE;
	root.role_unit="emulated-input";
	check(ipcbus_peer_admin_or_unit(&root,env),
		"the service of a listed unit may script touch");
	root.role_unit="apphost-input-test";
	check(ipcbus_peer_admin_or_unit(&root,env),
		"and so may another unit the list names");
	/* Root with every capability is not what makes a service one of them. */
	root.role_unit="confd";
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"the service of an unlisted unit that keeps its role may not, whatever it holds");
	root.role_unit="emulated";
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"the start of a listed unit's name is no unit of the list");
	root.role_unit="";
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"a service without a unit may not");
	root.role_unit=NULL;
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"nor one whose unit the message does not carry");
	root.role_unit="emulated-input";
	unsetenv(env);
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"no service may when its unit file declares no list");
	setenv(env,"",1);
	check(!ipcbus_peer_admin_or_unit(&root,env),
		"nor when the list is empty");
	setenv(env,"emulated-input",1);
	other=root;
	other.role=AUX_ROLE_MANAGER;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"the manager role may not, even under a listed unit");
	other.role=AUX_ROLE_ACCESSIBILITY;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"nor may the accessibility role");
	other=root;
	other.role=AUX_ROLE_ADMIN;
	other.uid=1234;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"no uid but root may as a shell");
	other=root;
	other.role=AUX_ROLE_ADMIN;
	other.ruid=1234;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"a non-root real uid may not retain the admin check");
	other.uid=2000;
	other.role=AUX_ROLE_ADMIN;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"not even the ADB shell uid, with the admin role");
	other.role=AUX_ROLE_SERVICE;
	check(!ipcbus_peer_admin_or_unit(&other,env),
		"nor as a service");
	unsetenv(env);
}

static void test_gesture(void){
	struct touch_found found={0};
	struct recorder recorder={0};
	emulated_input_client client={.bus=-1};
	emulated_input_touch_caps caps;
	static emulated_input_step steps[EMULATED_INPUT_STEP_MAX];
	emulated_input_gesture_request tap={.service=TEST_GESTURE_PATH};
	emulated_input_gesture_request swipe={.service=TEST_GESTURE_PATH,.swipe=true,
		.ms=80};
	emulated_input_gesture_request bad={.service=TEST_GESTURE_PATH,.x1=INT32_MAX};
	char session[EMULATED_INPUT_PATH_MAX]={0};
	struct abort_state abort_state={.left=2};
	size_t tap_events;
	int reader=-1,subscription=-1,count;
	/* A caller that came before the service did waits for it; one that may not, does not. */
	{
		emulated_input_gesture_request early={.service=TEST_GESTURE_PATH,.x1=1,.y1=1};
		emulated_input_gesture_request patient=early;
		struct timespec before,after;
		long took;
		pid_t waiter;
		int waiter_status=-1;
		patient.wait_ms=5000;
		clock_gettime(CLOCK_MONOTONIC,&before);
		check(gesture_from(&early,GESTURE_ADMIN)==ENOENT,
			"without the service a gesture fails with ENOENT at once");
		clock_gettime(CLOCK_MONOTONIC,&after);
		took=(long)(after.tv_sec-before.tv_sec)*1000L+
			(after.tv_nsec-before.tv_nsec)/1000000L;
		check(took<1000,"and does not wait when it was not asked to");
		waiter=fork();
		if(waiter==0)_exit(gesture_child(&patient,GESTURE_ADMIN));
		usleep(500000);
		check(emulated_input_gesture_server_start(TEST_GESTURE_PATH,-1)==0,
			"the service publishes its Gesture method");
		if(waiter>0&&waitpid(waiter,&waiter_status,0)==waiter&&
		   WIFEXITED(waiter_status))waiter_status=WEXITSTATUS(waiter_status);
		else waiter_status=-1;
		check(waiter_status==0,
			"a caller waiting with --wait is served once the service is up");
	}
	{
		/* Asleep until a call comes: no timer wakes it, as it once did ten times a second. */
		unsigned before=emulated_input_gesture_server_wakeups();
		usleep(600000);
		check(emulated_input_gesture_server_wakeups()-before<=1,
			"an idle gesture server is woken by no timer");
	}
	(void)emulated_input_list_touch(remember_touch,&found,false);
	check(found.path[0],"a touch capable input device is listed");
	if(!found.path[0])goto out;
	tap.device=swipe.device=bad.device=found.path;
	check(emulated_input_client_open_touch(&client,found.path,&caps)==0&&
		client.virtual_device[0]&&strcmp(client.virtual_device,found.path)&&
		caps.x_max==found.caps.x_max&&caps.y_max==found.caps.y_max,
		"a gesture client gets a virtual device with the real ranges");
	if(!client.opened)goto out;
	{
		/* A process owns four virtual devices, however many buses it opens them on. */
		static emulated_input_client more[4];
		emulated_input_touch_caps more_caps;
		unsigned made=0;
		int refused=0;
		for(unsigned index=0;index<ARRAY_SIZE(more);index++){
			more[index]=(emulated_input_client){.bus=-1};
			if(!emulated_input_client_open_touch(&more[index],found.path,&more_caps))
				made++;
			else refused=errno;
		}
		check(made==3&&refused==EBUSY,
			"one process holds at most four virtual devices over any number of buses");
		for(unsigned index=0;index<ARRAY_SIZE(more);index++)
			emulated_input_client_close(&more[index]);
	}
	reader=ipcbus_create();
	if(reader<0||open_session(reader,client.virtual_device,session,
	   sizeof(session))<0){
		check(false,"open a reader session on the virtual touch device");
		goto out;
	}
	subscription=ipcbus_subscribe(reader,session,"Events",record_event,&recorder);
	check(subscription>=0,"subscribe to the virtual touch device");
	if(subscription<0)goto out;
	/* down: [slot, id], X, Y, [BTN_TOUCH], SYN; up: [id], [BTN_TOUCH], SYN */
	tap_events=caps.multitouch?caps.has_touch_key?9:7:caps.has_touch_key?6:4;
	count=emulated_input_expand_tap(steps,EMULATED_INPUT_STEP_MAX,
		caps.x_max/2,caps.y_max/2);
	check(count==3&&!emulated_input_gesture_run(&client,&caps,steps,(size_t)count,
		NULL,NULL)&&!wait_events(reader,&recorder,tap_events)&&
		recorded_is(&recorder,caps.multitouch?2:0,EV_ABS,
		caps.multitouch?ABS_MT_POSITION_X:ABS_X,caps.x_max/2)&&
		recorded_synthetic(&recorder,0)&&
		recorded_is(&recorder,tap_events-1,EV_SYN,SYN_REPORT,0),
		"a tap on the virtual device reaches a reader as synthetic frames");
	steps[0]=(emulated_input_step){.op=EMULATED_INPUT_OP_WAIT,.ms=10001};
	errno=0;
	check(emulated_input_gesture_run(&client,&caps,steps,1,NULL,NULL)<0&&
		errno==EINVAL,"one wait over the cap is refused");
	steps[0]=(emulated_input_step){.op=EMULATED_INPUT_OP_WAIT,.ms=6000};
	steps[1]=steps[0];
	errno=0;
	check(emulated_input_gesture_run(&client,&caps,steps,2,NULL,NULL)<0&&
		errno==EINVAL,"waits that add up past 10 s are refused up front");
	/* A caller that goes away mid gesture: stop and lift at once. */
	memset(&recorder,0,sizeof(recorder));
	count=emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,0,0,
		caps.x_max/2,caps.y_max/2,1000);
	errno=0;
	check(count>0&&emulated_input_gesture_run(&client,&caps,steps,(size_t)count,
		alive_while_left,&abort_state)<0&&errno==ECANCELED,
		"a gesture stops when its caller is gone");
	emulated_input_client_close(&client);
	/* The lift itself is seen by the kernel test's handler; a reader on a
	 * device that is going away may not live to hear it. */
	check(!wait_events(reader,&recorder,caps.multitouch?5:3)&&
		recorded_synthetic(&recorder,0),
		"the held finger's down frame reached the reader before the abort");
	check(device_gone(reader,client.virtual_device),
		"the virtual device is gone with its client");
	tap.x1=found.caps.x_max/2;tap.y1=found.caps.y_max/2;
	check(gesture_from(&tap,GESTURE_ADMIN)==0,
		"a tap through the service method works for a root shell with the admin role");
	swipe.x2=found.caps.x_max/2;swipe.y2=found.caps.y_max/2;
	check(gesture_from(&swipe,GESTURE_ADMIN)==0,
		"a swipe through the service method works for a root shell with the admin role");
	check(gesture_from(&bad,GESTURE_ADMIN)==EINVAL,
		"a point outside the device's axes is refused");
	check(gesture_from(&tap,GESTURE_USER)==EACCES,
		"a non-root caller is refused by the method's permission");
	check(gesture_from(&tap,GESTURE_NONE)==EACCES,
		"root with no role is refused by the service, as a service that dropped its role is");
	/* A failed gesture does not end the service, and back-to-back ones all work. */
	{
		unsigned good=0;
		pid_t first,second;
		int first_status=-1,second_status=-1;
		for(unsigned index=0;index<12;index++)
			good+=gesture_from(index%4==3?&bad:&tap,GESTURE_ADMIN)==
				(index%4==3?EINVAL:0);
		check(good==12,"twelve gestures in a row, some failing, are all answered");
		/* Two callers at once are served one after the other. */
		first=fork();
		if(first==0)_exit(gesture_child(&swipe,GESTURE_ADMIN));
		second=fork();
		if(second==0)_exit(gesture_child(&tap,GESTURE_ADMIN));
		if(first>0&&waitpid(first,&first_status,0)==first&&WIFEXITED(first_status))
			first_status=WEXITSTATUS(first_status);
		else first_status=-1;
		if(second>0&&waitpid(second,&second_status,0)==second&&
		   WIFEXITED(second_status))second_status=WEXITSTATUS(second_status);
		else second_status=-1;
		check(first_status==0&&second_status==0,
			"two callers at once both get their gesture");
		check(gesture_from(&tap,GESTURE_ADMIN)==0,
			"the service still answers after all of them");
	}
	/* This process is the service of its unit, as any other would be: the unit file's list decides. */
	setenv(EMULATED_INPUT_CALLERS_ENV,"emulated-input",1);
	check(gesture_from(&tap,GESTURE_SERVICE)==0,
		"a service of a listed unit may script touch");
	setenv(EMULATED_INPUT_CALLERS_ENV,"confd",1);
	check(gesture_from(&tap,GESTURE_SERVICE)==EACCES,
		"the same service is refused once its unit is not listed");
	unsetenv(EMULATED_INPUT_CALLERS_ENV);
	check(gesture_from(&tap,GESTURE_SERVICE)==EACCES,
		"and when its unit file lists none");
out:
	if(subscription>=0)ipcbus_close(subscription);
	if(reader>=0)ipcbus_destroy(reader);
	emulated_input_client_close(&client);
	emulated_input_gesture_server_stop();
}

static void test_injection(void){
	emulated_input_client client={.bus=-1};
	emulated_input_model model;
	struct recorder recorder={0};
	char reader_path[EMULATED_INPUT_PATH_MAX];
	int reader=-1,subscription=-1,status=0;
	pid_t child;
	emulated_input_model_init(&model,emulated_input_client_send,&client);
	for(unsigned attempt=0;attempt<50;attempt++){
		if(!emulated_input_client_open(&client,NULL))break;
		if(errno!=ENODEV)break;
		usleep(100000);
	}
	check(client.opened,"open a keyboard through the input service");
	if(!client.opened)goto out;
	check(!strncmp(client.device,EMULATED_INPUT_DEVICE_PREFIX,
		strlen(EMULATED_INPUT_DEVICE_PREFIX))&&
		!strncmp(client.session,EMULATED_INPUT_DEVICE_PREFIX,
		strlen(EMULATED_INPUT_DEVICE_PREFIX))&&
		strstr(client.session,"/session/")&&!strstr(client.device,"/dev/"),
		"the client uses only keyboard objects under /kernel/input");
	reader=ipcbus_create();
	check(reader>=0,"create a second input bus");
	if(reader<0)goto out;
	if(open_session(reader,client.device,reader_path,sizeof(reader_path))<0){
		check(false,"open a reader session on the same keyboard");
		goto out;
	}
	subscription=ipcbus_subscribe(reader,reader_path,"Events",record_event,
		&recorder);
	check(subscription>=0,"subscribe to the reader session");
	if(subscription<0)goto out;
	check(!emulated_input_model_press_key(&model,KEY_A)&&
		!wait_events(reader,&recorder,4)&&
		recorded_is(&recorder,0,EV_KEY,KEY_A,1)&&
		recorded_is(&recorder,2,EV_KEY,KEY_A,0),
		"the input service delivers an injected key to another session");
	memset(&recorder,0,sizeof(recorder));
	check(!emulated_input_model_set_modifier(&model,EMULATED_INPUT_CTRL,true)&&
		!wait_events(reader,&recorder,2)&&
		recorded_is(&recorder,0,EV_KEY,KEY_LEFTCTRL,1),
		"a modifier press reaches the reader session");
	memset(&recorder,0,sizeof(recorder));
	check(!emulated_input_model_press_key(&model,KEY_C)&&
		!wait_events(reader,&recorder,4)&&
		recorded_is(&recorder,0,EV_KEY,KEY_C,1),
		"a modified key reaches the reader session");
	memset(&recorder,0,sizeof(recorder));
	check(!emulated_input_model_release_modifiers(&model)&&
		!wait_events(reader,&recorder,2)&&
		recorded_is(&recorder,0,EV_KEY,KEY_LEFTCTRL,0),
		"the modifier release reaches the reader session");
	{
		struct touch_found touch={0};
		(void)emulated_input_list_touch(remember_touch,&touch,false);
		child=fork();
		if(child==0)_exit(denial_child(client.device,touch.path,client.session,false));
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			!WEXITSTATUS(status),
			"a root process without the input service role is refused open, CreateVirtual and inject");
		child=fork();
		if(child==0)_exit(denial_child(client.device,touch.path,client.session,true));
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
			!WEXITSTATUS(status),
			"a uid outside the input permission is refused open, CreateVirtual and inject");
	}
	{
		int ready[2];
		char marker=0;
		bool started=false;
		if(pipe(ready)==0){
			child=fork();
			if(child==0){
				close(ready[0]);
				_exit(ctrl_writer_child(client.device,ready[1]));
			}
			close(ready[1]);
			if(child>0)started=read(ready[0],&marker,1)==1&&marker=='R';
			close(ready[0]);
		}else child=-1;
		if(!started){
			check(false,"start a process holding Ctrl through the input service");
			if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		}else{
			memset(&recorder,0,sizeof(recorder));
			check(!wait_events(reader,&recorder,2)&&
				recorded_is(&recorder,0,EV_KEY,KEY_LEFTCTRL,1)&&
				recorded_synthetic(&recorder,0),
				"the child Ctrl press is marked synthetic");
			memset(&recorder,0,sizeof(recorder));
			check(kill(child,SIGKILL)==0&&waitpid(child,&status,0)==child&&
				WIFSIGNALED(status)&&!wait_events(reader,&recorder,2)&&
				recorded_is(&recorder,0,EV_KEY,KEY_LEFTCTRL,0)&&
				recorded_is(&recorder,1,EV_SYN,SYN_REPORT,0)&&
				recorded_synthetic(&recorder,0)&&
				session_keys_up(reader,reader_path),
				"SIGKILL releases the dead session's held keys");
		}
	}
	test_rate_limit(client.device);
out:
	if(subscription>=0)ipcbus_close(subscription);
	if(reader>=0)ipcbus_destroy(reader);
	(void)emulated_input_model_release_modifiers(&model);
	emulated_input_client_close(&client);
}

static int keyboard_ready=-1;

static void keyboard_up(void){
	(void)!write(keyboard_ready,"R",1);
}

static bool keyboard_count(void*opaque,const char*device,const char*name){
	(void)name;
	(*(unsigned*)opaque)+=!strncmp(device,EMULATED_INPUT_DEVICE_PREFIX,
		strlen(EMULATED_INPUT_DEVICE_PREFIX));
	return false;
}

/*
 * An application of the input group: neither root nor a service, so it reaches
 * a keyboard by the service alone. It leaves holding Ctrl.
 */
static int keyboard_app_child(int ready,bool member){
	static const uint16_t refused[]={0,KEY_SYSRQ,KEY_POWER,KEY_SLEEP,KEY_RESTART,BTN_LEFT,BTN_TOUCH};
	emulated_input_keyboard keyboard,second,more[EMULATED_INPUT_KEYBOARD_UID_MAX];
	gid_t group=AUX_INPUT_GID;
	unsigned count=0,opened=0,pressed=0;
	int result=0;
	if(setgroups(member?1:0,&group)||setresgid(1234,1234,1234)||setresuid(1234,1234,1234))return 255;
	if(!member){
		if(!emulated_input_keyboard_each(TEST_KEYBOARD_PATH,keyboard_count,&count)||errno!=EACCES)return 1;
		return !emulated_input_keyboard_open(&keyboard,TEST_KEYBOARD_PATH,NULL)||errno!=EACCES?2:0;
	}
	if(emulated_input_keyboard_each(TEST_KEYBOARD_PATH,keyboard_count,&count)<0||!count)return 254;
	if(!emulated_input_keyboard_open(&keyboard,TEST_KEYBOARD_PATH,"/kernel/input/none")||errno!=ENODEV)result|=1;
	if(emulated_input_keyboard_open(&keyboard,TEST_KEYBOARD_PATH,NULL)<0)return 253;
	for(size_t index=0;index<ARRAY_SIZE(refused);index++)
		if(!emulated_input_keyboard_tap(&keyboard,refused[index])||errno!=EINVAL)result|=2;
	/* Another keyboard of the same user is not this one: it holds nothing to lift. */
	if(emulated_input_keyboard_open(&second,TEST_KEYBOARD_PATH,keyboard.device)<0)return 252;
	if(emulated_input_keyboard_tap(&keyboard,KEY_A)<0||
		emulated_input_keyboard_key(&keyboard,KEY_LEFTCTRL,true)<0||
		emulated_input_keyboard_key(&second,KEY_LEFTCTRL,false)<0)result|=4;
	emulated_input_keyboard_close(&second);
	for(size_t index=0;index<ARRAY_SIZE(more);index++)
		if(!emulated_input_keyboard_open(&more[index],TEST_KEYBOARD_PATH,NULL))opened++;
	if(opened!=EMULATED_INPUT_KEYBOARD_UID_MAX-1)result|=8;
	for(size_t index=0;index<ARRAY_SIZE(more);index++)emulated_input_keyboard_close(&more[index]);
	while(pressed<EMULATED_INPUT_KEYBOARD_RATE*4&&!emulated_input_keyboard_tap(&keyboard,KEY_VOLUMEUP))pressed++;
	if(pressed==EMULATED_INPUT_KEYBOARD_RATE*4||errno!=EAGAIN)result|=16;
	if(write(ready,&result,sizeof(result))!=sizeof(result))return 251;
	for(;;)pause();
}

/* What the keyboard service sends with here: a press of B arrives and fails all the same. */
extern int emulated_input_test_send(void*opaque,const emulated_input_event*events,size_t count);

int emulated_input_test_send(void*opaque,const emulated_input_event*events,size_t count){
	int result=emulated_input_client_send(opaque,events,count);
	if(result||events[0].type!=EV_KEY||events[0].code!=KEY_B||!events[0].value)return result;
	errno=EIO;
	return -1;
}

static int keyboard_failure_child(void){
	emulated_input_keyboard keyboard;
	gid_t group=AUX_INPUT_GID;
	if(setgroups(1,&group)||setresgid(1235,1235,1235)||setresuid(1235,1235,1235))return 255;
	if(emulated_input_keyboard_open(&keyboard,TEST_KEYBOARD_PATH,NULL)<0)return 254;
	if(!emulated_input_keyboard_key(&keyboard,KEY_B,true)||errno!=EIO)return 1;
	return !emulated_input_keyboard_tap(&keyboard,KEY_A)||errno!=ENOTCONN?2:0;
}

static void test_keyboard_failure(int reader,struct recorder*recorder){
	int status=-1;
	pid_t app;
	while(ipcbus_poll(reader,50)>0);
	recorder->count=0;
	if(!(app=fork()))_exit(keyboard_failure_child());
	check(app>0&&waitpid(app,&status,0)==app&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a press that fails closes the keyboard");
	check(!wait_events(reader,recorder,4)&&recorded_is(recorder,0,EV_KEY,KEY_B,1)&&
		recorded_is(recorder,2,EV_KEY,KEY_B,0),"a key whose press failed does not stay down");
}

static void test_keyboard_service(void){
	emulated_input_client client={.bus=-1};
	struct recorder recorder={0};
	char reader_path[EMULATED_INPUT_PATH_MAX];
	int up[2]={-1,-1},ready[2]={-1,-1},reader=-1,result=-1,status=0;
	pid_t server=-1,app=-1;
	char marker=0;
	check(emulated_input_keyboard_code(KEY_ENTER)&&emulated_input_keyboard_code(KEY_LEFTMETA)&&
		!emulated_input_keyboard_code(KEY_POWER)&&!emulated_input_keyboard_code(-1)&&
		!emulated_input_keyboard_code(INT64_MAX),"only the keys of a keyboard are taken");
	if(pipe(up)||pipe(ready)){check(false,"create the keyboard service pipes");goto out;}
	if(!(server=fork())){
		keyboard_ready=up[1];
		(void)emulated_input_keyboard_serve(TEST_KEYBOARD_PATH,-1,keyboard_up);
		_exit(1);
	}
	close(up[1]);up[1]=-1;
	check(server>0&&read(up[0],&marker,1)==1,"the keyboard service comes up");
	if(!marker)goto out;
	app=fork();
	if(!app)_exit(keyboard_app_child(-1,false));
	check(app>0&&waitpid(app,&status,0)==app&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a user outside the input group is refused by the keyboard service");
	app=-1;
	if(emulated_input_client_open(&client,NULL)<0||(reader=ipcbus_create())<0||
		open_session(reader,client.device,reader_path,sizeof(reader_path))<0||
		ipcbus_subscribe(reader,reader_path,"Events",record_event,&recorder)<0){
		check(false,"read the keyboard the service drives");
		goto out;
	}
	if(!(app=fork()))_exit(keyboard_app_child(ready[1],true));
	close(ready[1]);ready[1]=-1;
	check(app>0&&read(ready[0],&result,sizeof(result))==sizeof(result)&&!result,
		"the service checks devices, keys, the number of keyboards and the rate");
	check(!wait_events(reader,&recorder,6)&&recorded_is(&recorder,0,EV_KEY,KEY_A,1)&&
		recorded_is(&recorder,2,EV_KEY,KEY_A,0)&&recorded_is(&recorder,4,EV_KEY,KEY_LEFTCTRL,1)&&
		recorded_synthetic(&recorder,0),"keys sent through the service reach a reader as synthetic");
	check(!session_keys_up(reader,reader_path),"a held key stays down while its application lives");
	if(app>0){
		(void)kill(app,SIGKILL);
		(void)waitpid(app,&status,0);
		app=-1;
		for(unsigned attempt=0;attempt<200&&!session_keys_up(reader,reader_path);attempt++)
			(void)ipcbus_poll(reader,10);
		check(session_keys_up(reader,reader_path),"the service lifts the keys of an application that is gone");
	}
	test_keyboard_failure(reader,&recorder);
out:
	if(app>0){(void)kill(app,SIGKILL);(void)waitpid(app,NULL,0);}
	if(server>0){(void)kill(server,SIGKILL);(void)waitpid(server,NULL,0);}
	for(unsigned index=0;index<2;index++){
		if(up[index]>=0)close(up[index]);
		if(ready[index]>=0)close(ready[index]);
	}
	if(reader>=0)ipcbus_destroy(reader);
	emulated_input_client_close(&client);
}

static bool service_role_active(const char*unit){
	char role_unit[64];
	return task_role(getpid())==TASK_ROLE_SERVICE&&
		!task_role_unit(getpid(),role_unit,sizeof(role_unit))&&
		!strcmp(role_unit,unit);
}

/*
 * Run by esysmgr as the service of another unit, as root: a service that is
 * not the input service may neither open a device nor make a virtual one, nor
 * ask the gesture service for one, whatever else it may do as root.
 */
static int denied_service_main(const char*unit){
	emulated_input_client client={.bus=-1};
	emulated_input_touch_caps caps;
	/*
	 * A swipe too short to be one: the service parses it before it opens any
	 * device, so past the check it answers EINVAL, and the kernel's own refusal
	 * of this unit to open one cannot stand for the check.
	 */
	emulated_input_gesture_request bad={.service=TEST_GESTURE_PATH,.swipe=true};
	int result=0,gesture,dropped;
	if(!unit||strcmp(unit,"emulated-input")==0||!service_role_active(unit)||
	   getuid()){
		printf("emulated-input selftest: the role of another service was not installed\n");
		return 64;
	}
	if(!emulated_input_client_open(&client,NULL)||errno!=EACCES)result|=1;
	emulated_input_client_close(&client);
	if(!emulated_input_client_open_touch(&client,NULL,&caps)||errno!=EACCES)
		result|=2;
	emulated_input_client_close(&client);
	/* The service answers from this process; the asker keeps its role, and so its unit. */
	setenv(EMULATED_INPUT_CALLERS_ENV,"emulated-input",1);
	if(emulated_input_gesture_server_start(TEST_GESTURE_PATH,-1)<0){
		printf("emulated-input selftest: cannot serve Gesture: %s\n",strerror(errno));
		return 64;
	}
	gesture=gesture_from(&bad,GESTURE_SERVICE);
	/* The same service once it drops its role is root with none, which is no administrator either. */
	dropped=gesture_from(&bad,GESTURE_NONE);
	emulated_input_gesture_server_stop();
	if(gesture!=EACCES)result|=4;
	if(dropped!=EACCES)result|=8;
	printf("emulated-input selftest: service %s: open %s, CreateVirtual %s, Gesture %s, once its role is dropped %s\n",
		unit,result&1?"admitted":"refused",result&2?"admitted":"refused",
		result&4?"admitted":"refused",result&8?"admitted":"refused");
	return result;
}

static bool start_emulated_input_unit(void)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result result = { 0 };
	int bus, r;
	bool started = false;

	if (!args)
		return false;
	bus = ipcbus_create();
	if (bus < 0) {
		ipcbus_value_free(args);
		return false;
	}
	ipcbus_value_set(args, "name", ipcbus_value_string("emulated-input"));
	r = ipcbus_call_method(bus, "/system/esysmgr", "Start", args, &result);
	started = r >= 0 && result.status >= 0 &&
		!(result.flags & IPCBUS_MSGF_ERROR);
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	if (started) {
		args = ipcbus_value_map();
		if (args) {
			ipcbus_value_set(args, "name",
				ipcbus_value_string("emulated-input"));
			(void)ipcbus_call_method(bus, "/system/esysmgr", "Stop", args,
				&result);
			ipcbus_result_release(bus, &result);
			ipcbus_value_free(args);
		}
	}
	ipcbus_destroy(bus);
	return started;
}

int main(int argc,char**argv){
	if(argc>1&&!strcmp(argv[1],"--denied"))
		return denied_service_main(argc>2?argv[2]:NULL);
	if(argc==11&&!strcmp(argv[1],"--gesture-caller"))
		return gesture_caller_main(argv);
	if(argc>1&&!strcmp(argv[1],"--service")){
		if(!service_role_active("emulated-input")){
			printf("emulated-input selftest: service role was not installed\n");
			return 1;
		}
	}else{
		char*arguments[]={(char*)"emulated-input-selftest","--service",NULL};
		if (!start_emulated_input_unit()) {
			printf("emulated-input selftest: esysmgr Start failed\n");
			return 1;
		}
		/*
		 * esysmgr gave this process its role, and with it the admin grant the
		 * callers of its root shells take their role from: asking for the
		 * role again would end the grant, so it stays as it is.
		 */
		if(!service_role_active("emulated-input")){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,"emulated-input",0,0)<0){
				printf("emulated-input selftest: cannot request its service role: %s\n",
					strerror(errno));
				return 1;
			}
			execv(TEST_SERVICE_BINARY,arguments);
			printf("emulated-input selftest: cannot execute %s: %s\n",
				TEST_SERVICE_BINARY,strerror(errno));
			return 1;
		}
	}
	(void)gui_i18n_set_locale("en");
	test_model();
	test_ui();
	test_injection();
	test_keyboard_service();
	test_gesture_expansion();
	test_gesture_frames();
	test_gesture_authorization();
	test_gesture();
	if(failed){
		printf("emulated-input selftest: %u passed, %u failed\n",passed,failed);
		return 1;
	}
	printf("emulated-input selftest: %u passed, 0 failed\n",passed);
	return 0;
}
