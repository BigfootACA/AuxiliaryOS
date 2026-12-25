/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<gui/bus.h>
#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<ipcbus.h>
#include<lvgl.h>
#include<linux/input-event-codes.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/pidfd.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#include"../../gui/tests/window-fake.h"

#define OUTPUT "/kernel/window/0"
#define MANAGER "/desktop/wm/0"
#define LOST_PULSES 132U

static unsigned checks,failures;

static bool check(bool ok,const char*what){
	checks++;
	if(!ok){
		failures++;
		printf("activity lifecycle: FAIL %s (errno=%d)\n",what,errno);
	}
	return ok;
}

static bool named_check(bool ok,const char*what){
	if(!check(ok,what))return false;
	printf("PASS: %s\n",what);
	return true;
}

static void args_begin(ipcbus_writer*args,const gui_window_client*client){
	ipcbus_writer_init(args,NULL,0);
	ipcbus_write_map_begin(args);
	ipcbus_write_key(args,"client");
	ipcbus_write_int(args,client->id);
}

static void arg_int(ipcbus_writer*args,const char*name,int64_t value){
	ipcbus_write_key(args,name);
	ipcbus_write_int(args,value);
}

static int call(const char*method,ipcbus_writer*args,int64_t*id,ipcbus_shm_ref*ref){
	ipcbus_result reply={0};
	int bus=gui_bus(),r;
	ipcbus_write_map_end(args);
	r=ipcbus_call_method_writer(bus,OUTPUT,method,args,&reply);
	ipcbus_writer_fini(args);
	if(r<0)return -errno;
	r=reply.status;
	if(!r&&id&&!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),id))r=-EPROTO;
	if(!r&&ref&&ipcbus_view_take_shm(ipcbus_view_get(reply.value,"pixels"),ref)<0)r=-EPROTO;
	ipcbus_result_release(bus,&reply);
	return r;
}

static int action(const gui_window_client*client,const char*method,ipcbus_shm_ref*ref){
	ipcbus_writer args;
	args_begin(&args,client);
	return call(method,&args,NULL,ref);
}

static int read_state(int bus,const char*path){
	ipcbus_result result={0};
	int64_t state;
	int r=ipcbus_read_property(bus,path,"Activity",&result);
	if(r<0)return -errno;
	r=result.status;
	if(!r)r=ipcbus_view_int(ipcbus_view_get(result.value,"state"),&state)||
		ipcbus_view_int(result.value,&state)?(int)state:-EPROTO;
	ipcbus_result_release(bus,&result);
	return r;
}

static int read_frame_generation(int bus,const char*path){
	ipcbus_result result={0};
	int64_t generation;
	int r=ipcbus_read_property(bus,path,"FrameClock",&result);
	if(r<0)return -errno;
	r=result.status;
	if(!r&&!ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation))r=-EPROTO;
	ipcbus_result_release(bus,&result);
	return r? r:(generation>0&&generation<=INT64_MAX?(int)generation:-EPROTO);
}

static void acknowledge_activity_events(gui_window_client*client){
	struct window_event event;
	for(;;){
		int r=gui_window_client_next_event(client,&event);
		if(r<=0)break;
		if(event.type==WINDOW_EVENT_ACTIVITY)(void)gui_window_client_ack_activity(client,&event);
	}
}

static bool wait_activity_drawable(gui_window_client*client){
	struct window_event event;
	for(unsigned i=0;i<200;i++){
		int r=gui_window_client_wait_event(client,&event,10);
		if(r<0&&errno!=EAGAIN&&errno!=ETIMEDOUT)return false;
		if(r>0&&event.type==WINDOW_EVENT_ACTIVITY&&
			gui_window_client_ack_activity(client,&event)<0)return false;
		if(window_activity_draws(client->activity))return true;
	}
	return false;
}

static bool wait_frame_opportunity(gui_window_client*client,uint64_t generation){
	struct window_event event;
	for(unsigned i=0;i<300;i++){
		int r=gui_window_client_wait_event(client,&event,10);
		if(r<0&&errno!=EAGAIN&&errno!=ETIMEDOUT)return false;
		if(r<=0)continue;
		if(event.type==WINDOW_EVENT_ACTIVITY){
			if(gui_window_client_ack_activity(client,&event)<0)return false;
			continue;
		}
		if(event.type==WINDOW_EVENT_FRAME_OPPORTUNITY)return event.frame==generation;
	}
	return false;
}

static bool wait_without_frame_opportunity(gui_window_client*client,int timeout_ms){
	struct window_event event;
	struct timespec start,now;
	uint64_t started,elapsed;
	int left,r;
	if(clock_gettime(CLOCK_MONOTONIC,&start)<0)return false;
	started=(uint64_t)start.tv_sec*1000U+(uint64_t)start.tv_nsec/1000000U;
	for(;;){
		if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return false;
		elapsed=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U-started;
		if(elapsed>=(uint64_t)timeout_ms)return true;
		left=timeout_ms-(int)elapsed;
		r=gui_window_client_wait_event(client,&event,left);
		if(r<0)return false;
		if(!r)return true;
		if(event.type==WINDOW_EVENT_FRAME_OPPORTUNITY)return false;
		if(event.type==WINDOW_EVENT_ACTIVITY&&gui_window_client_ack_activity(client,&event)<0)
			return false;
	}
}

static bool wait_state(const char*path,enum window_activity_state expected){
	for(unsigned i=0;i<300;i++){
		int state=read_state(gui_bus(),path);
		if(state<0||(unsigned)state==expected)return state>0;
		usleep(10000);
	}
	return false;
}

static bool manager_ready(void){
	for(unsigned i=0;i<300;i++){
		ipcbus_result listing={0};
		int bus=gui_bus();
		if(ipcbus_list(bus,MANAGER,&listing)==0){
			bool ready=false;
			for(size_t n=0;n<ipcbus_view_count(listing.value);n++){
				ipcbus_view entry=ipcbus_view_at(listing.value,n);
				const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
				if(name&&!strcmp(name,"Icon")){ready=true;break;}
			}
			ipcbus_result_release(bus,&listing);
			if(ready)return true;
		}
		usleep(10000);
	}
	return false;
}

static int attach_shell(gui_window_client*shell){
	gui_window_create_options options={
		.flags=WINDOW_CREATE_NO_INPUT|WINDOW_CREATE_NO_KEYBOARD_FOCUS,
		.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=16,.height=16,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	gui_window_info info;
	ipcbus_writer args;
	ipcbus_result reply={.timeout_ms=5000};
	pid_t self=getpid();
	int bus=gui_bus(),process,r;
	if(bus<0||(process=pidfd_open(self,0))<0)return -1;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	arg_int(&args,"tgid",self);
	ipcbus_write_key(&args,"process");
	ipcbus_write_fd(&args,process);
	ipcbus_write_map_end(&args);
	r=ipcbus_call_method_writer(bus,MANAGER,"AuthorizeShell",&args,&reply);
	if(r<0)r=-errno;
	else{
		r=reply.status;
		ipcbus_result_release(bus,&reply);
	}
	ipcbus_writer_fini(&args);
	close(process);
	if(r<0){errno=-r;return -1;}
	if(gui_window_client_open(shell,0)<0||gui_window_client_create(shell,&options,NULL)<0||
		gui_window_client_set_title(shell,"Desktop Shell")<0||
		gui_window_client_get_info(shell,&info)<0)return -1;
	return gui_wm_client_attach_shell(MANAGER,info.id,info.birth);
}

static int close_window(gui_window_client*client){
	gui_window_info info;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	return gui_wm_client_close(MANAGER,info.id,info.birth);
}

static int create_activity(const gui_window_client*client,int64_t*id){
	ipcbus_writer args;
	args_begin(&args,client);
	arg_int(&args,"width",420);
	arg_int(&args,"height",280);
	arg_int(&args,"format",WINDOW_FORMAT_BGRA8888);
	ipcbus_write_key(&args,"activity");
	ipcbus_write_bool(&args,true);
	return call("Create",&args,id,NULL);
}

static __attribute__((noinline)) void test_buffer(void){
	static gui_window_client client;
	static gui_window_create_options options = {
		.flags=WINDOW_CREATE_ACTIVITY,
		.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=420,.height=280,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	static ipcbus_shm_ref first = { .fd = -1 };
	static ipcbus_shm_ref second = { .fd = -1 };
	static ipcbus_shm_ref unexpected = { .fd = -1 };
	static ipcbus_writer args;
	static gui_window_info info;
	static char path[64];

	uint32_t id;
	int64_t recreated;
	int other,r;
	void*pixels=NULL;
	gui_window_client_init(&client);
	if(!check(gui_window_client_open(&client,0)==0,"open window client"))return;
	if(!check(gui_window_client_create(&client,&options,&id)==0,"create hidden activity"))goto out;
	snprintf(path,sizeof(path),OUTPUT "/clients/%u",client.id);
	check(read_state(gui_bus(),path)==WINDOW_ACTIVITY_CREATED,"created before it can draw");
	other=ipcbus_create();
	if(check(other>=0,"open a separate bus")){
		r=read_state(other,path);
		check(r==-EACCES||r==-ENOENT,"another bus cannot read activity state");
		ipcbus_destroy(other);
	}
	check(action(&client,"Buffer",&unexpected)==-EAGAIN,"created has no drawing buffer");
	if(unexpected.fd>=0)close(unexpected.fd),unexpected.fd=-1;
	if(!check(gui_window_client_get_info(&client,&info)==0&&info.birth,
		"read the live activity birth"))goto out;
	args_begin(&args,&client);
	arg_int(&args,"id",id);
	arg_int(&args,"birth",(int64_t)info.birth);
	ipcbus_write_key(&args,"action");
	ipcbus_write_string(&args,"activity");
	r=call("ManagerAction",&args,NULL,NULL);
	check(r==-EACCES||r==-EPERM,"only the manager can change lifecycle");
	check(gui_wm_client_show(MANAGER,(uint32_t)id)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"show resumes the focused activity");
	(void)wait_activity_drawable(&client);
	acknowledge_activity_events(&client);
	{
		uint64_t generation=0;
		int clock_generation=read_frame_generation(gui_bus(),path);
		if(clock_generation>0&&gui_window_client_request_frame(&client,0,91,0,&generation)==0){
			check(generation==(uint64_t)clock_generation,
				"RequestFrame accepts one kernel-clock-bound demand");
			check(gui_window_client_request_frame(&client,generation,92,0,NULL)<0&&errno==EALREADY,
				"a second demand cannot replace a pending opportunity");
			check(wait_frame_opportunity(&client,generation),
				"the targeted frame opportunity wakes the owning client");
			check(wait_without_frame_opportunity(&client,40),
				"a static activity has no periodic frame opportunity");
			printf("demand frame: one-shot opportunity and idle quiescence\n");
		}else{
			printf("demand frame: display clock unavailable; request stayed fail-closed\n");
		}
	}
	if(check(action(&client,"Buffer",&first)==0&&ipcbus_shm_map(&first,true,&pixels)==0,
		"acquire the foreground buffer"))memset(pixels,0x5a,first.size);
	check(action(&client,"Damage",NULL)==0&&action(&client,"Present",NULL)==0,"foreground submits frames");
	check(gui_wm_client_minimize(MANAGER,(uint32_t)id,0)==0&&wait_state(path,WINDOW_ACTIVITY_STOPPED),
		"minimize stops the activity");
	check(action(&client,"Buffer",&unexpected)==-EAGAIN,"stopped cannot acquire a buffer");
	if(unexpected.fd>=0)close(unexpected.fd);
	check(action(&client,"Damage",NULL)==-EAGAIN&&action(&client,"Present",NULL)==-EAGAIN,
		"stopped rejects damage and present despite an old mapping");
	args_begin(&args,&client);
	arg_int(&args,"argb",0xff);
	check(call("Blit2dFill",&args,NULL,NULL)==-EAGAIN&&action(&client,"Submit",NULL)==-EAGAIN,
		"stopped rejects window GPU work");
	check(gui_wm_client_activate(MANAGER,(uint32_t)id,0)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"restore resumes the activity");
	if(check(action(&client,"Buffer",&second)==0,"restore acquires a buffer")){
		void*new_pixels;
		if(check(ipcbus_shm_map(&second,true,&new_pixels)==0,"map restored buffer")){
			check(pixels&&*(unsigned char*)pixels==0x5a&&*(unsigned char*)new_pixels==0,
				"new buffer does not reuse the stopped mapping");
			ipcbus_shm_unmap(&second,new_pixels);
		}
	}
	check(close_window(&client)==0&&wait_state(path,WINDOW_ACTIVITY_DESTROYED),
		"close publishes destroyed");
	r=create_activity(&client,&recreated);
	if(r==0)printf("red observation: Create reused a destroyed client and Activity is %d\n",read_state(gui_bus(),path));
	check(r==-ESTALE&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED,
		"destroyed identity cannot return to created");
	if(r==-ESTALE){
		gui_window_client fresh;
		char fresh_path[64];
		gui_window_client_init(&fresh);
		if(check(gui_window_client_open(&fresh,0)==0&&fresh.id!=client.id&&create_activity(&fresh,&recreated)==0,
			"a fresh client can create its own activity")){
			snprintf(fresh_path,sizeof(fresh_path),OUTPUT "/clients/%u",fresh.id);
			check(read_state(gui_bus(),fresh_path)==WINDOW_ACTIVITY_CREATED&&
				read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED,"the two lifetimes have distinct properties");
		}
		gui_window_client_close(&fresh);
	}
out:
	if(pixels)ipcbus_shm_unmap(&first,pixels);
	if(first.fd>=0)close(first.fd);
	if(second.fd>=0)close(second.fd);
	gui_window_client_close(&client);
}

struct lv_activity{
	enum window_activity_state states[24];
	unsigned count,frames,ticks,inputs,pointer_inputs,touch_inputs;
	bool focused;
	lv_obj_t*screen;
};

static void observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	struct lv_activity*activity=opaque;
	(void)window;
	if(event->type==WINDOW_EVENT_ACTIVITY&&activity->count<sizeof(activity->states)/sizeof(activity->states[0]))
		activity->states[activity->count++]=event->activity.state;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_IN)activity->focused=true;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)activity->focused=false;
	if(event->type==WINDOW_EVENT_POINTER_MOTION||event->type==WINDOW_EVENT_POINTER_BUTTON||
		event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP){
		activity->inputs++;
		if(event->type>=WINDOW_EVENT_TOUCH_DOWN&&event->type<=WINDOW_EVENT_TOUCH_UP)
			activity->touch_inputs++;
		else activity->pointer_inputs++;
	}
}

static void presented(void*opaque,aux_lv_window*window,uint64_t frame){
	struct lv_activity*activity=opaque;
	(void)window,(void)frame;
	activity->frames++;
}

static void animate(lv_timer_t*timer){
	struct lv_activity*activity=lv_timer_get_user_data(timer);
	activity->ticks++;
	lv_obj_invalidate(activity->screen);
}

static bool settle(aux_lv_window*window,enum window_activity_state state){
	gui_window_client*client=aux_lv_window_client(window);
	for(unsigned i=0;i<100;i++){
		if(!aux_lv_window_alive(window))return client->activity==state;
		if(aux_lv_window_poll(window,30)<0)return false;
		if(client->activity==state&&(!window_activity_draws(state)||client->mapping))return true;
	}
	return false;
}

/* Whether the window hears that it has the focus, or that it has lost it. */
static bool hears_focus(aux_lv_window*window,const struct lv_activity*activity,bool focused){
	for(unsigned i=0;i<100&&activity->focused!=focused;i++)
		if(aux_lv_window_poll(window,30)<0)return false;
	return activity->focused==focused;
}

static __attribute__((noinline)) void test_lvgl(void){
	static const enum window_activity_state expected[]={
		WINDOW_ACTIVITY_CREATED,WINDOW_ACTIVITY_STARTED,WINDOW_ACTIVITY_RESUMED,
		WINDOW_ACTIVITY_PAUSED,WINDOW_ACTIVITY_STOPPED,WINDOW_ACTIVITY_STARTED,
		WINDOW_ACTIVITY_RESUMED,WINDOW_ACTIVITY_PAUSED,WINDOW_ACTIVITY_STOPPED,
		WINDOW_ACTIVITY_DESTROYED,
	};
	struct lv_activity activity={0};
	struct aux_lv_window_create options={
		.x=70,.y=90,.width=360,.height=240,.title="Lifecycle",
		.decorated=true,.start_hidden=true,.activity=true,.partial_flush=true,
		.event_observer=observe,.event_opaque=&activity,
		.present_observer=presented,.present_opaque=&activity,
	};
	gui_window_create_options cover_opts={
		.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=550,.y=90,.width=300,.height=250,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	aux_lv_window*window=aux_lv_window_create(&options);
	gui_window_client cover,*client;
	lv_timer_t*timer=NULL;
	unsigned frames,ticks;
	char activity_path[64];
	int resumed_clock,paused_clock,resumed_again_clock;
	uint32_t id,cover_id;
	gui_window_client_init(&cover);
	if(!check(window!=NULL,"create LVGL activity"))return;
	client=aux_lv_window_client(window);
	id=aux_lv_window_id(window);
	snprintf(activity_path,sizeof(activity_path),OUTPUT "/clients/%u",client->id);
	activity.screen=aux_lv_window_screen(window);
	timer=lv_timer_create(animate,5,&activity);
	if(!check(timer!=NULL,"start visual timer"))goto out;
	check(!client->mapping&&client->buffer.fd<0,"LVGL created without a buffer");
	if(!check(gui_wm_client_show(MANAGER,id)==0&&settle(window,WINDOW_ACTIVITY_RESUMED)&&activity.frames>0,
		"LVGL shows and draws its first foreground frame"))goto out;
	named_check(hears_focus(window,&activity,true),"a window shown with the focus hears that it has it");
	resumed_clock=read_frame_generation(gui_bus(),activity_path);
	named_check(resumed_clock>0,"resumed activity publishes a frame clock generation");
	frames=activity.frames;
	if(!check(gui_window_client_open(&cover,0)==0&&gui_window_client_create(&cover,&cover_opts,&cover_id)==0&&
		gui_wm_client_show(MANAGER,cover_id)==0&&settle(window,WINDOW_ACTIVITY_PAUSED),
		"focus moves to another window while the first stays visible"))goto out;
	named_check(hears_focus(window,&activity,false),"a window paused for another hears that the focus is gone");
	paused_clock=read_frame_generation(gui_bus(),activity_path);
	named_check(paused_clock>0&&paused_clock!=resumed_clock,
		"pausing rotates the frame clock generation");
	{
		struct window_event input[]={
			{
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
				.flags=WINDOW_EVENT_HAS_TARGET,.window_id=id,
				.input={.input_type=EV_KEY,.input_code=BTN_LEFT,.input_value=1},
			},
			{
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_DOWN,
				.flags=WINDOW_EVENT_HAS_TARGET,.window_id=id,
				.input={.input_type=EV_ABS,.input_code=ABS_X,.input_value=40},
			},
		};
		unsigned paused_frames=activity.frames,paused_ticks=activity.ticks;
		unsigned paused_inputs=activity.inputs,paused_pointers=activity.pointer_inputs;
		unsigned paused_touches=activity.touch_inputs;
		gui_window_client_deliver(client,input,sizeof(input)/sizeof(input[0]));
		named_check(aux_lv_window_poll(window,80)==0&&client->mapping&&
			activity.inputs==paused_inputs&&activity.pointer_inputs==paused_pointers&&
			activity.touch_inputs==paused_touches&&activity.ticks==paused_ticks,
			"paused activity drops pointer and touch input and freezes its timer");
		{
			gui_rect redraw={0,0,client->info.width,client->info.height};
			named_check(aux_lv_window_refresh_rect(window,&redraw)==0&&activity.frames>paused_frames,
				"visible paused activity redraws on explicit demand");
		}
	}
	if(!check(gui_wm_client_show_fullscreen(MANAGER,cover_id)==0&&settle(window,WINDOW_ACTIVITY_STOPPED),
		"fully covered activity stops"))goto out;
	frames=activity.frames,ticks=activity.ticks;
	lv_obj_invalidate(activity.screen);
	for(unsigned i=0;i<4;i++)if(aux_lv_window_poll(window,40)<0)break;
	check(!client->mapping&&client->buffer.fd<0&&activity.frames==frames&&activity.ticks==ticks,
		"stopped LVGL releases its mapping and runs no visual timers or frames");
	if(!check(close_window(&cover)==0&&settle(window,WINDOW_ACTIVITY_RESUMED),
		"uncovered activity starts and resumes"))goto out;
	named_check(hears_focus(window,&activity,true),"a window that resumes with the focus hears that it has it again");
	resumed_again_clock=read_frame_generation(gui_bus(),activity_path);
	named_check(resumed_again_clock>0&&resumed_again_clock!=paused_clock,
		"resuming rotates the frame clock generation again");
	check(client->mapping&&client->buffer.fd>=0&&activity.frames>frames&&activity.ticks>ticks,
		"restart maps new storage and resumes visual work");
	check(close_window(client)==0&&settle(window,WINDOW_ACTIVITY_DESTROYED),
		"close reaches the LVGL observer");
	check(activity.count==sizeof(expected)/sizeof(expected[0])&&!memcmp(activity.states,expected,sizeof(expected)),
		"UI loop receives created, started, resumed, paused, stopped and destroyed in order");
out:
	if(timer)lv_timer_delete(timer);
	gui_window_client_close(&cover);
	aux_lv_window_destroy(window);
}

static void test_passive_cover(const gui_window_caps*caps){
	gui_window_client owner,cover;
	gui_window_create_options activity={
		.flags=WINDOW_CREATE_ACTIVITY,.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=420,.height=280,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	gui_window_create_options options={
		.flags=WINDOW_CREATE_NO_INPUT,.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,.width=caps->width,.height=caps->height,
		.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	gui_window_info info,behind;
	uint32_t id;
	char path[64];
	gui_window_client_init(&owner);
	gui_window_client_init(&cover);
	if(!check(gui_window_client_open(&owner,0)==0&&gui_window_client_create(&owner,&activity,&id)==0,
		"create an activity below a passive cover"))goto out;
	snprintf(path,sizeof(path),OUTPUT "/clients/%u",owner.id);
	if(!check(gui_wm_client_show_fullscreen(MANAGER,id)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"activity under test is resumed before the cover"))goto out;
	if(!check(gui_window_client_open(&cover,0)==0&&
		gui_window_client_set_title(&cover,"Pointer Cursor")==0&&gui_window_client_create(&cover,&options,NULL)==0&&
		gui_window_client_map(&cover)==0,"prepare an opaque passive cover"))goto out;
	memset(cover.mapping,0xff,cover.mapping_size);
	if(!check(gui_window_client_present(&cover,true,0,NULL)==0&&gui_window_client_set_visible(&cover,true,0)==0&&
		gui_window_client_restack(&cover,WINDOW_RESTACK_RAISE,0)==0&&gui_window_client_get_info(&cover,&info)==0&&
		gui_window_client_get_info(&owner,&behind)==0&&info.z>behind.z&&info.x==0&&info.y==0&&
		!info.border_width&&info.width==caps->width&&info.height==caps->height,
		"show the opaque borderless no-input cover"))goto out;
	if(!check(wait_state(path,WINDOW_ACTIVITY_STOPPED),"opaque no-input cover stops the activity")){
		printf("covered activity remained in state %d\n",read_state(gui_bus(),path));
		goto out;
	}
	check(gui_window_client_set_opacity(&cover,254,0)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"translucent passive cover lets the activity resume");
	check(gui_window_client_set_opacity(&cover,255,0)==0&&wait_state(path,WINDOW_ACTIVITY_STOPPED),
		"opaque passive cover stops it again");
	check(gui_window_client_restack(&cover,WINDOW_RESTACK_LOWER,0)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"lowering the passive cover restores drawing");
	check(gui_window_client_restack(&cover,WINDOW_RESTACK_RAISE,0)==0&&wait_state(path,WINDOW_ACTIVITY_STOPPED),
		"raising the passive cover stops drawing");
	check(gui_window_client_set_visible(&cover,false,0)==0&&wait_state(path,WINDOW_ACTIVITY_RESUMED),
		"hiding the passive cover restores drawing");
out:
	gui_window_client_close(&cover);
	gui_window_client_close(&owner);
}

static bool manager_activity(gui_window_client*manager,uint32_t id,bool visible,bool focused){
	for(unsigned attempt=0;attempt<32;attempt++){
		gui_window_manager_status status;
		if(gui_window_client_manager_status(manager,&status)==0&&
			gui_window_client_manager_activity(manager,id,status.generation,visible,focused)==0)
			return true;
		if(errno!=ENOBUFS)return false;
		{
			struct window_event event;
			while(gui_window_client_next_event(manager,&event)>0){}
		}
	}
	return false;
}

static unsigned consume_activity(
	gui_window_client*client,uint8_t*states,unsigned capacity,struct window_event*last
){
	struct window_event event;
	unsigned count=0;
	int ready;
	while((ready=gui_window_client_next_event(client,&event))>0){
		if(event.type!=WINDOW_EVENT_ACTIVITY)continue;
		if(count<capacity)states[count]=event.activity.state;
		count++;
		if(gui_window_client_ack_activity(client,&event)<0)return 0;
		if(last)*last=event;
	}
	return ready<0?0:count;
}

static void watch_loss(int bus,int watch,const ipcbus_message*message,void*data){
	(void)bus,(void)watch;
	if(message->type==IPCBUS_MSG_LOST)*(bool*)data=true;
}

static void overflow_activity(gui_window_client*client,uint32_t id){
	struct window_event frame={.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME,.window_id=id};
	for(unsigned i=0;i<64U&&gui_bus_dispatch()>0;i++){}
	for(unsigned i=0;i<GUI_WINDOW_EVENT_QUEUE+8U;i++)gui_window_client_deliver(client,&frame,1);
}

static int next_activity(gui_window_client*client,struct window_event*event){
	int r;
	while((r=gui_window_client_next_event(client,event))>0)
		if(event->type==WINDOW_EVENT_ACTIVITY)return r;
	return r;
}

static bool stale_ack(gui_window_client*client,const struct window_event*event){
	int r=gui_window_client_ack_activity(client,event);
	if(!r)printf("red observation: libgui accepted another acknowledgement for revision %llu\n",
		(unsigned long long)event->activity.revision);
	return r<0&&errno==ESTALE;
}

static void test_delivery(gui_window_client*manager,bool bus_loss,unsigned boundary){
	gui_window_client client;
	gui_window_create_options options={
		.flags=WINDOW_CREATE_ACTIVITY,.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=64,.height=64,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	uint8_t states[WINDOW_ACTIVITY_HISTORY];
	struct window_event last={0};
	char path[64];
	uint32_t id;
	int watch=-1;
	unsigned count,pulses=0;
	bool saw_loss=false,ordered;
	gui_window_client_init(&client);
	if(!check(gui_window_client_open(&client,0)==0&&gui_window_client_create(&client,&options,&id)==0&&
		gui_window_client_set_visible(&client,true,0)==0&&gui_window_client_manager_focus(manager,id,false,0)==0&&
		manager_activity(manager,id,true,true)&&consume_activity(&client,states,sizeof(states),NULL)==3&&
		gui_window_client_map(&client)==0,"prepare a resumed client with a live drawing buffer"))goto out;
	if(bus_loss){
		snprintf(path,sizeof(path),OUTPUT "/clients/%u",client.id);
		watch=ipcbus_watch_property(gui_bus(),path,"Activity",watch_loss,&saw_loss);
		if(!check(watch>=0,"subscribe a probe for real IPCBUS LOST"))goto out;
	}
	if(!check(manager_activity(manager,id,false,false),"queue pause and stop without dispatch"))goto out;
	if(bus_loss){
		gui_window_info info;
		unsigned i;
		bool sent=true;
		if(!check(gui_window_client_get_info(&client,&info)==0&&info.birth,
			"pin the activity identity for the notification flood"))goto out;
		manager->manager_target_id=id;
		manager->manager_target_birth=info.birth;
		/* A retry under pressure drains the probe too, so the flood goes on until the probe loses one. */
		while(sent&&pulses<(boundary?(WINDOW_ACTIVITY_HISTORY-2U)/2U:
			saw_loss?LOST_PULSES:(WINDOW_ACTIVITY_HISTORY-4U)/2U)){
			sent=manager_activity(manager,id,true,false)&&manager_activity(manager,id,false,false);
			if(sent)pulses++;
		}
		if(!check(sent,"send the entire notification flood"))goto out;
		if(boundary==2&&!check(manager_activity(manager,id,true,false),
			"publish exactly one transition beyond retained history"))goto out;
		for(i=0;i<64U&&gui_bus_dispatch()>0;i++){}
		check(saw_loss,"IPCBUS reports LOST for the full property subscription");
	}else{
		overflow_activity(&client,id);
		check(client.activity_lost,"the local event queue displaced lifecycle entries");
	}
	count=consume_activity(&client,states,sizeof(states),&last);
	if(boundary==2){
		check(count==1&&states[0]==WINDOW_ACTIVITY_STARTED&&(last.flags&WINDOW_EVENT_OVERFLOW)&&
			last.activity.revision==4U+WINDOW_ACTIVITY_HISTORY&&!client.mapping&&client.buffer.fd<0,
			"history one revision past capacity resets the drawing client");
		if(count==1)check(stale_ack(&client,&last),"the expired history reset can be acknowledged only once");
		goto out;
	}
	ordered=count==(boundary?WINDOW_ACTIVITY_HISTORY:2U+2U*pulses)&&
		states[0]==WINDOW_ACTIVITY_PAUSED&&states[1]==WINDOW_ACTIVITY_STOPPED;
	for(unsigned i=2;ordered&&i<count;i++)
		ordered=states[i]==(i%2?WINDOW_ACTIVITY_STOPPED:WINDOW_ACTIVITY_STARTED);
	if(!ordered)printf("red observation: %s yielded %u callbacks, first state %u\n",
		bus_loss?"bus LOST":"local overflow",count,count?(unsigned)states[0]:0U);
	check(ordered&&!client.mapping&&client.buffer.fd<0,
		boundary?"history at capacity replays every revision without a reset":
		bus_loss?"bus LOST replays pause and stop in order and releases the buffer":
			"local overflow replays pause and stop in order and releases the buffer");
	if(boundary&&ordered)check(last.activity.revision==3U+WINDOW_ACTIVITY_HISTORY&&
		!(last.flags&WINDOW_EVENT_OVERFLOW)&&stale_ack(&client,&last),
		"the last revision of a full replay has one completion receipt");
out:
	manager->manager_target_id=0;
	manager->manager_target_birth=0;
	if(watch>=0)ipcbus_close(watch);
	gui_window_client_close(&client);
}

static bool prepare_replay(gui_window_client*manager,gui_window_client*client,uint32_t*id){
	gui_window_create_options options={
		.flags=WINDOW_CREATE_ACTIVITY,.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=64,.height=64,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	uint8_t states[3];
	if(gui_window_client_open(client,0)<0||gui_window_client_create(client,&options,id)<0||
		gui_window_client_set_visible(client,true,0)<0||gui_window_client_manager_focus(manager,*id,false,0)<0||
		!manager_activity(manager,*id,true,true)||consume_activity(client,states,sizeof(states),NULL)!=3||
		gui_window_client_map(client)<0||!manager_activity(manager,*id,false,false)||
		!manager_activity(manager,*id,true,false))return false;
	overflow_activity(client,*id);
	return client->activity_lost;
}

static void test_replay_overlap(gui_window_client*manager){
	static const uint8_t expected[]={
		WINDOW_ACTIVITY_STOPPED,WINDOW_ACTIVITY_STARTED,WINDOW_ACTIVITY_STOPPED,
		WINDOW_ACTIVITY_STARTED,WINDOW_ACTIVITY_RESUMED,
	};
	gui_window_client client;
	struct window_event first,nested,event,stale;
	uint32_t id;
	int r;
	bool ordered=true;
	gui_window_client_init(&client);
	if(!check(prepare_replay(manager,&client,&id)&&next_activity(&client,&first)==1&&
		first.activity.revision==4&&first.activity.state==WINDOW_ACTIVITY_PAUSED,
		"deliver the first callback in a recovery snapshot"))goto out;
	if(!check(manager_activity(manager,id,false,false)&&manager_activity(manager,id,true,true),
		"publish a later snapshot before the first replay callback completes"))goto out;
	overflow_activity(&client,id);
	r=next_activity(&client,&nested);
	if(r>0)printf("red observation: nested recovery delivered revision %llu before revision 4 was acknowledged\n",
		(unsigned long long)nested.activity.revision);
	check(r==0,"reentrant dispatch cannot advance an unacknowledged replay");
	event=first;
	event.flags|=WINDOW_EVENT_OVERFLOW;
	check(stale_ack(&client,&event),"a replay callback cannot be acknowledged as a reset");
	if(!check(gui_window_client_ack_activity(&client,&first)==0,"complete the first replay callback"))goto out;
	check(stale_ack(&client,&first),"reject duplicate completion while the next replay is waiting");
	for(unsigned i=0;i<sizeof(expected);i++){
		if(!i&&r>0)event=nested;
		else if(next_activity(&client,&event)!=1){ordered=false;break;}
		if(event.activity.revision!=5U+i||event.activity.state!=expected[i]||
			(event.flags&WINDOW_EVENT_OVERFLOW)){
			ordered=false;
			break;
		}
		if(event.activity.revision==6U){
			check(client.activity_replay&&client.activity_replay_next==6U&&
				next_activity(&client,&nested)==0,
				"keep the replay buffer and cursor until its last callback is acknowledged");
			if(gui_window_client_ack_activity(&client,&event)<0||client.activity_replay){
				ordered=false;
				break;
			}
		}else{
			if(event.activity.revision==5U){
				stale=first;
				stale.activity.revision=event.activity.revision;
				stale.activity.state=event.activity.state;
				stale.flags=event.flags;
				check(stale_ack(&client,&stale),
					"reject a stale callback token with the current replay revision");
			}
			if(gui_window_client_ack_activity(&client,&event)<0){
				ordered=false;
				break;
			}
		}
	}
	check(ordered&&next_activity(&client,&event)==0&&client.activity==WINDOW_ACTIVITY_RESUMED,
		"the fixed replay endpoint hands off to the newer snapshot without gaps or duplicates");
	check(stale_ack(&client,&first),"reject completion after newer revisions were acknowledged");
out:
	gui_window_client_close(&client);
}

static void test_replay_hangup(gui_window_client*manager){
	gui_window_client client;
	struct window_event event;
	uint32_t id,previous;
	gui_window_client_init(&client);
	if(!check(prepare_replay(manager,&client,&id)&&next_activity(&client,&event)==1&&
		gui_window_client_ack_activity(&client,&event)==0,"leave a recovery snapshot partly consumed"))goto out;
	client.hangup=true,client.activity_lost=true;
	check(next_activity(&client,&event)==1&&event.activity.state==WINDOW_ACTIVITY_DESTROYED&&
		!event.activity.revision&&(event.flags&WINDOW_EVENT_OVERFLOW)&&!client.mapping&&client.buffer.fd<0,
		"output hangup cancels undelivered replay callbacks and releases the buffer");
	previous=client.id;
	check(gui_window_client_close(&client)==0&&!client.activity_replay&&gui_window_client_open(&client,0)==0&&
		client.id!=previous&&next_activity(&client,&event)==0,"close and reopen discard the old replay");
out:
	gui_window_client_close(&client);
}

struct replay_delivery_thread{
	gui_window_client*client;
	struct window_event event;
	pthread_mutex_t gate;
	pthread_cond_t ready;
	bool started;
};

static void*replay_delivery_worker(void*data){
	struct replay_delivery_thread*state=data;
	pthread_mutex_lock(&state->gate);
	state->started=true;
	pthread_cond_signal(&state->ready);
	pthread_mutex_unlock(&state->gate);
	gui_window_client_deliver(state->client,&state->event,1);
	return NULL;
}

static void test_replay_delivery_lock(gui_window_client*manager){
	gui_window_client client;
	struct window_event first;
	struct replay_delivery_thread state={0};
	pthread_t thread;
	uint32_t id;
	unsigned queued;
	uint64_t marker=UINT64_C(0x4d355452454144);
	bool joined=false;
	gui_window_client_init(&client);
	if(!check(client.activity_lock_ready&&prepare_replay(manager,&client,&id)&&
		next_activity(&client,&first)==1&&client.activity_replay,
		"prepare a replay buffer for the concurrent delivery test"))goto out;
	state.client=&client;
	state.event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME,.window_id=id,.cookie=marker,
	};
	pthread_mutex_init(&state.gate,NULL);
	pthread_cond_init(&state.ready,NULL);
	pthread_mutex_lock(&client.activity_lock);
	queued=client.event_count;
	if(!check(!pthread_create(&thread,NULL,replay_delivery_worker,&state),
		"start a concurrent event delivery")){
		pthread_mutex_unlock(&client.activity_lock);
		goto thread_out;
	}
	pthread_mutex_lock(&state.gate);
	while(!state.started)pthread_cond_wait(&state.ready,&state.gate);
	pthread_mutex_unlock(&state.gate);
	check(queued&&client.event_count==queued&&client.activity_replay&&
		client.events[(client.event_head+client.event_count-1U)%GUI_WINDOW_EVENT_QUEUE].cookie!=marker,
		"concurrent delivery cannot mutate a replay client while it is locked");
	pthread_mutex_unlock(&client.activity_lock);
	if(!pthread_join(thread,NULL))joined=true;
	check(joined&&queued&&client.event_count==queued&&client.activity_replay&&
		client.events[(client.event_head+client.event_count-1U)%GUI_WINDOW_EVENT_QUEUE].cookie==marker,
		"the blocked delivery is published after replay state is unlocked");
	gui_window_client_ack_activity(&client,&first);
thread_out:
	if(!joined&&state.started)pthread_join(thread,NULL);
	pthread_cond_destroy(&state.ready);
	pthread_mutex_destroy(&state.gate);
out:
	gui_window_client_close(&client);
}

struct activity_ack_transport{
	unsigned calls;
	bool fail_next;
};

static int activity_ack_transport_call(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	struct activity_ack_transport*transport=fake->hook_opaque;
	(void)args,(void)answer;
	if(strcmp(method,"AcknowledgeActivity"))return WINDOW_FAKE_UNHANDLED;
	if(transport)transport->calls++;
	if(transport&&transport->fail_next){
		transport->fail_next=false;
		errno=EIO;
		return -1;
	}
	return 0;
}

static void test_replay_ack_failure(void){
	static window_fake fake;
	static gui_window_client client;
	struct activity_ack_transport transport={0};
	struct window_event first,next;
	uint8_t snapshot[]={WINDOW_ACTIVITY_STARTED,WINDOW_ACTIVITY_RESUMED};
	uint8_t*replay;
	uint64_t pending_token,pending_generation,pending_revision,cursor,replay_start,replay_end;
	size_t replay_count;
	unsigned callbacks=0;
	bool opened=false;
	gui_window_client_init(&client);
	window_fake_init(&fake,64,64);
	if(!check(gui_window_client_set_ops(&client,&window_fake_ops,&fake)==0&&
		gui_window_client_open(&client,0)==0,"open a replay client on the ACK test transport"))goto out;
	opened=true;
	client.created=true;
	client.activity_window=17;
	client.activity=WINDOW_ACTIVITY_CREATED;
	client.activity_revision=3;
	client.activity_generation=9;
	replay=malloc(sizeof(snapshot));
	if(!check(replay!=NULL,"allocate a deterministic replay snapshot"))goto out;
	memcpy(replay,snapshot,sizeof(snapshot));
	client.activity_replay=replay;
	client.activity_replay_generation=client.activity_generation;
	client.activity_replay_start=4;
	client.activity_replay_next=4;
	client.activity_replay_end=5;
	client.activity_replay_count=sizeof(snapshot);
	fake.hook=activity_ack_transport_call;
	fake.hook_opaque=&transport;
	if(!check(gui_window_client_next_event(&client,&first)==1&&
		first.activity.revision==4&&first.activity.state==WINDOW_ACTIVITY_STARTED&&
		client.activity_pending,"issue exactly one replay callback before its ACK"))goto out;
	callbacks++;
	pending_token=client.activity_pending_token;
	pending_generation=client.activity_pending_generation;
	pending_revision=client.activity_revision;
	cursor=client.activity_replay_next;
	replay_start=client.activity_replay_start;
	replay_end=client.activity_replay_end;
	replay_count=client.activity_replay_count;
	transport.fail_next=true;
	errno=0;
	check(gui_window_client_ack_activity(&client,&first)<0&&errno==EIO&&
		client.activity_pending&&client.activity_pending_token==pending_token&&
		client.activity_pending_generation==pending_generation&&
		client.activity_revision==pending_revision&&client.activity_replay_next==cursor&&
		client.activity_replay&&client.activity_replay_start==replay_start&&
		client.activity_replay_end==replay_end&&client.activity_replay_count==replay_count&&
		!memcmp(client.activity_replay,snapshot,sizeof(snapshot))&&client.event_count==0,
		"a failed ACK keeps the pending token, generation, revision and replay cursor");
	check(gui_window_client_next_event(&client,&next)==0&&callbacks==1&&
		client.activity_pending_token==pending_token&&client.activity_replay_next==cursor&&
		!memcmp(client.activity_replay,snapshot,sizeof(snapshot)),
		"a failed ACK cannot issue a second callback or advance replay");
	check(transport.calls==1&&gui_window_client_ack_activity(&client,&first)==0&&
		!client.activity_pending&&client.activity_replay_next==cursor+1&&transport.calls==2,
		"the same callback can complete after the transport recovers");
	if(check(gui_window_client_next_event(&client,&next)==1&&next.activity.revision==5&&
		next.activity.state==WINDOW_ACTIVITY_RESUMED,"replay resumes with the next deterministic callback")){
		callbacks++;
		check(gui_window_client_ack_activity(&client,&next)==0&&!client.activity_replay&&
			callbacks==2,"the final ACK advances once and clears the replay snapshot");
	}
out:
	if(opened)gui_window_client_close(&client);
	else free(client.activity_replay);
	window_fake_fini(&fake);
}

struct frame_fake_clock{
	uint64_t generation;
	unsigned requests,cancels;
};

static int frame_fake_clock_call(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	struct frame_fake_clock*clock=fake->hook_opaque;
	int64_t generation=0;
	if(!strcmp(method,"RequestFrame")){
		if(!window_fake_arg_int(args,"generation",&generation)||generation<=0){errno=EINVAL;return -1;}
		clock->generation=(uint64_t)generation;
		clock->requests++;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		if(!writer){errno=ENOMEM;return -1;}
		ipcbus_write_key(writer,"generation");
		ipcbus_write_int(writer,generation);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"CancelFrame")){clock->cancels++;return 0;}
	return WINDOW_FAKE_UNHANDLED;
}

static void test_frame_demand_fake_clock(void){
	static window_fake fake;
	gui_window_client client;
	struct frame_fake_clock clock={0};
	gui_window_create_options options={
		.width=64,.height=64,.format=WINDOW_FORMAT_ARGB8888,
	};
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.flags=WINDOW_EVENT_HAS_TARGET,.frame=7,
	};
	uint32_t id;
	int r;
	window_fake_init(&fake,64,64);
	fake.hook=frame_fake_clock_call,fake.hook_opaque=&clock;
	gui_window_client_init(&client);
	if(!check(gui_window_client_set_ops(&client,&window_fake_ops,&fake)==0&&
		gui_window_client_open(&client,0)==0&&
		gui_window_client_create(&client,&options,&id)==0,
		"open a deterministic fake-clock frame client"))goto out;
	if(!named_check(gui_window_client_request_frame(&client,7,11,0,NULL)==0&&client.frame_pending,
		"fake clock accepts the first one-shot demand"))goto out;
	named_check(gui_window_client_cancel_frame(&client,99)==0&&client.frame_pending&&clock.cancels==1,
		"a mismatched cancel cannot clear a newer frame demand");
	named_check(gui_window_client_cancel_frame(&client,11)==0&&!client.frame_pending,
		"the accepted frame cookie can be canceled");
	named_check(gui_window_client_request_frame(&client,7,22,0,NULL)==0&&client.frame_pending,
		"a new demand is accepted after cancellation");
	event.cookie=11;
	gui_window_client_deliver(&client,&event,1);
	r=gui_window_client_next_event(&client,&event);
	named_check(r==0&&client.frame_pending,
		"a stale grant cannot complete the newer cookie");
	event.cookie=22;
	gui_window_client_deliver(&client,&event,1);
	r=gui_window_client_next_event(&client,&event);
	named_check(r==1&&!client.frame_pending&&event.cookie==22,
		"the matching grant completes exactly the current demand");
	named_check(gui_window_client_request_frame(&client,7,31,0,NULL)==0&&client.frame_pending,
		"fake clock arms a demand before a mode change");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.flags=WINDOW_EVENT_HAS_TARGET|WINDOW_EVENT_FRAME_CLOCK_CHANGED,.window_id=id,
		.frame=8,.cookie=31,
	};
	gui_window_client_deliver(&client,&event,1);
	r=gui_window_client_next_event(&client,&event);
	named_check(r==1&&!client.frame_pending&&client.frame_clock_generation==8,
		"clock invalidation wakes the client and clears its pending demand");
	named_check(gui_window_client_request_frame(&client,8,32,0,NULL)==0&&client.frame_pending,
		"the client retries a demand with the new clock generation");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.flags=WINDOW_EVENT_HAS_TARGET,.window_id=id,.frame=8,.cookie=32,
	};
	gui_window_client_deliver(&client,&event,1);
	r=gui_window_client_next_event(&client,&event);
	named_check(r==1&&!client.frame_pending&&event.cookie==32,
		"the retried demand completes after clock recovery");
	printf("demand frame fake clock: stale token and invalidation recovery\n");
out:
	gui_window_client_close(&client);
	window_fake_fini(&fake);
}

struct ack_observer{
	gui_window_client*manager;
	bool stopped_before_ack;
};

static int read_manager_window(gui_window_client*manager,uint32_t id,gui_window_manager_window*info){
	return gui_window_client_manager_window(manager,WINDOW_QUERY_BY_ID,0,id,0,info);
}

static void observe_ack(void*opaque,aux_lv_window*window,const struct window_event*event){
	struct ack_observer*observer=opaque;
	gui_window_manager_window info;
	gui_window_client*client=aux_lv_window_client(window);
	if(event->type!=WINDOW_EVENT_ACTIVITY||event->activity.state!=WINDOW_ACTIVITY_STOPPED)return;
	observer->stopped_before_ack=!client->mapping&&client->buffer.fd<0&&
		read_manager_window(observer->manager,event->window_id,&info)==0&&
		info.activity_client==client->id&&info.activity_ack+1==event->activity.revision;
}

static int call_ack(int bus,const gui_window_client*client,uint64_t revision){
	ipcbus_writer args;
	ipcbus_result result={0};
	int r;
	args_begin(&args,client);
	arg_int(&args,"revision",(int64_t)revision);
	ipcbus_write_map_end(&args);
	r=ipcbus_call_method_writer(bus,OUTPUT,"AcknowledgeActivity",&args,&result)<0?-errno:result.status;
	ipcbus_writer_fini(&args);
	ipcbus_result_release(bus,&result);
	return r;
}

static bool wait_ack(gui_window_client*manager,const gui_window_client*client,uint64_t revision){
	struct window_event event;
	for(unsigned i=0;i<GUI_WINDOW_EVENT_QUEUE+32U;i++){
		int r=gui_window_client_wait_event(manager,&event,20);
		if(r<0)return false;
		if(r>0&&event.type==WINDOW_EVENT_MANAGER_ACTIVITY_ACK&&
			event.activity.client==client->id&&event.activity.revision==revision)return true;
	}
	return false;
}

static void test_ack(gui_window_client*manager){
	struct ack_observer observer={.manager=manager};
	struct aux_lv_window_create options={
		.width=64,.height=64,.start_hidden=true,.activity=true,
		.event_observer=observe_ack,.event_opaque=&observer,
	};
	aux_lv_window*window=aux_lv_window_create(&options);
	gui_window_client*client;
	gui_window_manager_window info;
	uint32_t id;
	uint64_t revision;
	int other,r;
	if(!check(window!=NULL,"create an activity using LVGL acknowledgements"))return;
	client=aux_lv_window_client(window),id=aux_lv_window_id(window);
	if(!check(gui_window_client_set_visible(client,true,0)==0&&
		gui_window_client_manager_focus(manager,id,false,0)==0&&manager_activity(manager,id,true,true)&&
		settle(window,WINDOW_ACTIVITY_RESUMED),"acknowledgement fixture is drawing"))goto out;
	if(!check(manager_activity(manager,id,false,false)&&settle(window,WINDOW_ACTIVITY_STOPPED)&&
		read_manager_window(manager,id,&info)==0,"manager can read the stopped activity receipt"))goto out;
	revision=info.activity_revision;
	check(observer.stopped_before_ack&&info.activity_ack==revision,
		"LVGL acknowledges only after release and the callback");
	check(wait_ack(manager,client,revision),"manager receives the stopped acknowledgement");
	check(call_ack(gui_bus(),client,revision)==0,"duplicate acknowledgement is idempotent");
	check(call_ack(gui_bus(),client,revision-1)==-ESTALE,"late acknowledgement is rejected");
	check(call_ack(gui_bus(),client,revision+1)==-ESTALE,"unissued acknowledgement is rejected");
	other=ipcbus_create();
	if(check(other>=0,"open a separate bus for an acknowledgement")){
		r=call_ack(other,client,revision);
		check(r==-ENOENT||r==-EACCES,"another bus cannot acknowledge this activity");
		ipcbus_destroy(other);
	}
	check(gui_window_client_destroy(client)==0&&settle(window,WINDOW_ACTIVITY_DESTROYED)&&
		wait_ack(manager,client,revision+1),"manager receives the destroyed acknowledgement for the original client");
out:
	aux_lv_window_destroy(window);
}

static void test_invalid_transitions(gui_window_client*manager){
	gui_window_client client;
	gui_window_create_options options={
		.flags=WINDOW_CREATE_ACTIVITY,.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=64,.height=64,.format=WINDOW_FORMAT_BGRA8888,.opacity=255,
	};
	gui_window_manager_status status;
	struct window_event event,received;
	ipcbus_writer args;
	ipcbus_shm_ref buffer={.fd=-1};
	uint32_t id;
	char path[64];
	uint64_t destroyed_revision=0;
	int r,buffer_result,damage_result,present_result,submit_result,blit_result;
	gui_window_client_init(&client);
	if(!check(gui_window_client_open(&client,0)==0&&gui_window_client_create(&client,&options,&id)==0&&
		next_activity(&client,&event)==1&&event.activity.revision==1&&
		gui_window_client_ack_activity(&client,&event)==0,"observe and acknowledge the created state"))goto out;
	snprintf(path,sizeof(path),OUTPUT "/clients/%u",client.id);
	if(check(gui_window_client_manager_status(manager,&status)==0,
		"read the manager generation for transition negatives")){
		r=gui_window_client_manager_activity(manager,id,status.generation,false,true);
		check(r<0&&errno==EINVAL&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_CREATED,
			"reject a focused hidden target without changing its Activity state");
	}
	event.activity.state=WINDOW_ACTIVITY_RESUMED;
	event.activity.revision++;
	gui_window_client_deliver(&client,&event,1);
	r=next_activity(&client,&received);
	if(r>0)printf("red observation: libgui delivered state %u directly after Created\n",received.activity.state);
	check(r==0&&client.activity==WINDOW_ACTIVITY_CREATED&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_CREATED,
		"reject a consecutive revision that skips the required Started transition");

	if(!check(gui_window_client_set_visible(&client,true,0)==0&&
		gui_window_client_manager_focus(manager,id,false,0)==0&&manager_activity(manager,id,true,true)&&
		action(&client,"Buffer",&buffer)==0&&action(&client,"Present",NULL)==0,
		"verify a live manager can resume the activity and it can present"))goto out;
	if(!check(action(&client,"Destroy",NULL)==0&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED&&
		gui_window_client_manager_status(manager,&status)==0,"keep the destroyed identity for negative requests"))goto out;
	while(next_activity(&client,&received)>0){
		if(gui_window_client_ack_activity(&client,&received)<0)break;
		if(received.activity.state==WINDOW_ACTIVITY_DESTROYED)break;
	}
	{
		static const enum window_activity_state forbidden[]={
			WINDOW_ACTIVITY_CREATED,WINDOW_ACTIVITY_STARTED,WINDOW_ACTIVITY_RESUMED,
		};
		destroyed_revision=client.activity_revision;
		const uint64_t destroyed_token=client.activity_event_token;
		unsigned callbacks=0;
		for(size_t i=0;i<sizeof(forbidden)/sizeof(forbidden[0]);i++){
			unsigned queued=client.event_count;
			event=(struct window_event){
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,
				.window_id=client.activity_window,.flags=WINDOW_EVENT_HAS_TARGET,
				.activity={.revision=destroyed_revision+1,.state=forbidden[i],.client=client.id},
			};
			gui_window_client_deliver(&client,&event,1);
			r=next_activity(&client,&received);
			if(r>0)callbacks++;
			check(r==0&&client.activity==WINDOW_ACTIVITY_DESTROYED&&
				client.activity_revision==destroyed_revision&&
				client.activity_event_token==destroyed_token&&!client.activity_pending&&
				client.event_count==queued,
				"destroyed Activity rejects every forged post-terminal state transition");
		}
		check(callbacks==0,"destroyed Activity emits no callbacks for rejected transitions");
	}
	if(check(gui_window_client_manager_status(manager,&status)==0,
		"read a fresh manager generation after destruction")){
		r=gui_window_client_manager_activity(manager,id,status.generation,true,true);
		check(r<0&&errno==ENOENT&&client.activity==WINDOW_ACTIVITY_DESTROYED&&
			client.activity_revision==destroyed_revision&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED,
			"a fresh-generation manager request cannot leave DESTROYED");
	}
	buffer_result=action(&client,"Buffer",NULL);
	damage_result=action(&client,"Damage",NULL);
	present_result=action(&client,"Present",NULL);
	submit_result=action(&client,"Submit",NULL);
	check(buffer_result<0&&damage_result<0&&present_result<0&&submit_result<0&&
		client.activity==WINDOW_ACTIVITY_DESTROYED&&client.activity_revision==destroyed_revision&&
		read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED,
		"destroyed activity rejects every drawing operation even while the owner keeps the last buffer fd");
	args_begin(&args,&client);
	arg_int(&args,"argb",0xff00ff00);
	blit_result=call("Blit2dFill",&args,NULL,NULL);
	check(blit_result<0&&client.activity==WINDOW_ACTIVITY_DESTROYED&&
		client.activity_revision==destroyed_revision&&read_state(gui_bus(),path)==WINDOW_ACTIVITY_DESTROYED,
		"destroyed activity rejects GPU drawing too");
out:
	if(buffer.fd>=0)close(buffer.fd);
	gui_window_client_close(&client);
}

static __attribute__((noinline)) void test_manager_controls(void){
	static gui_window_client manager;
	static gui_window_client client;
	gui_window_manager_status status;
	int64_t id;
	int r;
	gui_window_client_init(&manager);
	gui_window_client_init(&client);
	if(!check(gui_window_client_open(&manager,0)==0&&gui_window_client_manager_claim(&manager,&status)==0,
		"claim window manager authority for direct lifecycle tests"))goto out;
	if(check(gui_window_client_open(&client,0)==0&&create_activity(&client,&id)==0&&
		gui_window_client_manager_status(&manager,&status)==0,"create a hidden target for a manager action")){
		r=gui_window_client_manager_activity(&manager,(uint32_t)id,status.generation,true,false);
		if(!r)printf("red observation: manager started a hidden target\n");
		check(r<0&&errno==EAGAIN,"reject a manager request to start a hidden activity");
	}
	gui_window_client_close(&client);
	test_ack(&manager);
	test_delivery(&manager,false,0);
	test_delivery(&manager,true,0);
	test_delivery(&manager,true,1);
	test_delivery(&manager,true,2);
	test_replay_overlap(&manager);
	test_replay_hangup(&manager);
	test_replay_delivery_lock(&manager);
	test_replay_ack_failure();
	test_frame_demand_fake_clock();
	test_invalid_transitions(&manager);
out:
	gui_window_client_close(&manager);
}

static bool find_terminal(pid_t pid,struct wm_window_info*window){
	struct wm_window_info windows[8];
	size_t count=0;
	if(gui_wm_client_scene_tasks(MANAGER,windows,sizeof(windows)/sizeof(windows[0]),&count)<0)return false;
	for(size_t i=0;i<count&&i<sizeof(windows)/sizeof(windows[0]);i++)
		if(windows[i].owner_pid==pid){*window=windows[i];return true;}
	return false;
}

static bool wait_terminal_frame(pid_t pid,struct wm_window_info*window,uint64_t after){
	for(unsigned i=0;i<2000;i++){
		if(find_terminal(pid,window)&&(window->flags&WINDOW_STATE_VISIBLE)&&window->frame>after)return true;
		usleep(10000);
	}
	return false;
}

static bool wait_terminal_hidden(pid_t pid,struct wm_window_info*window){
	for(unsigned i=0;i<300;i++){
		if(find_terminal(pid,window)&&!(window->flags&WINDOW_STATE_VISIBLE))return true;
		usleep(10000);
	}
	return false;
}

static void test_terminal(void){
	struct wm_window_info window;
	pid_t pid=fork();
	uint32_t id;
	uint64_t stopped_frame;
	if(!pid){
		char*argv[]={"terminal","--","/usr/bin/activity-lifecycle-selftest","emit",NULL};
		execv("/usr/bin/terminal",argv);
		_exit(127);
	}
	if(!check(pid>0,"start a terminal with ongoing PTY output"))return;
	if(!check(wait_terminal_frame(pid,&window,0),"terminal renders while visible"))goto out;
	id=window.id;
	if(!check(gui_wm_client_minimize(MANAGER,id,window.birth)==0&&wait_terminal_hidden(pid,&window),
		"terminal becomes hidden"))goto out;
	stopped_frame=window.frame;
	usleep(250000);
	check(find_terminal(pid,&window)&&window.frame==stopped_frame,
		"hidden terminal submits no frames while its PTY produces output");
	check(gui_wm_client_activate(MANAGER,id,window.birth)==0&&wait_terminal_frame(pid,&window,stopped_frame),
		"terminal renders again after restore");
out:
	kill(pid,SIGTERM);
	while(waitpid(pid,NULL,0)<0&&errno==EINTR){}
}

static int run_tests(void){
	pid_t manager;
	static gui_window_caps caps;
	static gui_window_client shell;
	gui_window_client_init(&shell);
	for(unsigned i=0;i<300&&gui_window_output_caps(0,&caps)<0;i++)usleep(10000);
	manager=fork();
	if(!manager){
		char*argv[]={"desktopd","window-manager","--mode","desktop",NULL};
		execv("/usr/bin/desktopd",argv);
		_exit(127);
	}
	if(check(manager>0,"start desktopd window manager")){
		if(check(manager_ready(),"window manager ready")&&
			check(attach_shell(&shell)==0,"attach the trusted shell fixture")){
			test_buffer();
			test_lvgl();
			test_passive_cover(&caps);
			test_terminal();
		}
		gui_window_client_close(&shell);
		kill(manager,SIGTERM);
		while(waitpid(manager,NULL,0)<0&&errno==EINTR){}
		test_manager_controls();
	}
	printf("activity lifecycle: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}

int main(int argc,char**argv){
	pid_t worker,waited;
	int status;
	setvbuf(stdout,NULL,_IONBF,0);
	if(argc==2&&!strcmp(argv[1],"emit")){
		for(unsigned i=0;i<600;i++){
			printf("terminal update %u\n",i);
			usleep(50000);
		}
		return 0;
	}
	/* The rdinit process is PID 1. WM needs a live supervisor above PID 1. */
	if((worker=fork())<0){perror("activity lifecycle: fork");return 1;}
	if(!worker)_exit(run_tests());
	do waited=waitpid(worker,&status,0);while(waited<0&&errno==EINTR);
	return waited==worker&&WIFEXITED(status)?WEXITSTATUS(status):1;
}
