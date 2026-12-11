/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../emulated-input-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>

#ifndef EMULATED_INPUT_UI_EXIT_API
#define EMULATED_INPUT_UI_EXIT_API 0
extern bool emulated_input_ui_has_exit(
	const emulated_input_ui*ui
)__attribute__((weak));
#endif

#define TEST_FRAME_MAX 32U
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

static int denial_child(const char*device,const char*parent_session,bool drop_uid){
	emulated_input_client denied={.bus=-1};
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
	child=fork();
	if(child==0)_exit(denial_child(client.device,client.session,false));
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"a root process without the input service role is refused open and inject");
	child=fork();
	if(child==0)_exit(denial_child(client.device,client.session,true));
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"a uid outside the input permission is refused both open and inject");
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

static bool service_role_active(void){
	char line[256];
	FILE*status=fopen("/proc/self/status","r");
	if(!status)return false;
	while(fgets(line,sizeof(line),status))
		if(!strncmp(line,"AuxRole:",8)&&strstr(line,"service")&&
		   strstr(line,"emulated-input")){
			fclose(status);
			return true;
		}
	fclose(status);
	return false;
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
	if(argc>1&&!strcmp(argv[1],"--service")){
		if(!service_role_active()){
			printf("emulated-input selftest: service role was not installed\n");
			return 1;
		}
	}else{
		char*arguments[]={(char*)"emulated-input-selftest","--service",NULL};
		if (!start_emulated_input_unit()) {
			printf("emulated-input selftest: esysmgr Start failed\n");
			return 1;
		}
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
	(void)gui_i18n_set_locale("en");
	test_model();
	test_ui();
	test_injection();
	if(failed){
		printf("emulated-input selftest: %u passed, %u failed\n",passed,failed);
		return 1;
	}
	printf("emulated-input selftest: %u passed, 0 failed\n",passed);
	return 0;
}
