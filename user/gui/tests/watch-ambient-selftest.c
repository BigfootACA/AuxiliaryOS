/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-ambient.h>
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static gui_watch_ambient_policy policy(void){
	return (gui_watch_ambient_policy){
		.width=240,.height=240,.scene_width=80,.scene_height=24,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=5,.safe_inset_px=8,
	};
}

static int ambient_tick(gui_watch_ambient_state*state,uint64_t now_ms,
	gui_watch_ambient_event*event){
	return gui_watch_ambient_tick(state,gui_watch_ambient_generation(state),now_ms,event);
}

typedef struct resource_mock{
	gui_watch_ambient_resources resources;
	unsigned calls[12];
	unsigned fail_at;
	unsigned order;
	unsigned cancel_order;
	unsigned revoke_order;
	unsigned screen_off_order;
	unsigned frames;
	uint32_t background;
	bool fail_render;
	bool fail_restore;
	unsigned restores;
	unsigned brightness_calls;
	unsigned panel_calls;
	bool fail_brightness;
	bool fail_panel;
}resource_mock;

static int resource_change(resource_mock*mock,unsigned index,bool value){
	if(mock->fail_at==index+1U){errno=EIO;return -1;}
	mock->calls[index]++;
	switch(index){
	case 0:mock->resources.refresh_enabled=value;break;
	case 1:mock->resources.damage_skipped=value;break;
	case 2:mock->resources.timers_paused=value;break;
	case 3:mock->resources.animations_paused=value;break;
	case 4:mock->resources.gpu_held=value;break;
	case 5:mock->resources.input_enabled=value;break;
	case 6:	mock->resources.frame_authority=value;
		if(!value)mock->revoke_order=++mock->order;
		break;
	case 7:	mock->resources.screen_on=value;
		if(!value)mock->screen_off_order=++mock->order;
		break;
	default:errno=EINVAL;return -1;
	}
	return 0;
}

#define RESOURCE_HOOK(name,index) \
	static int name(void*opaque,bool value){return resource_change(opaque,index,value);}
RESOURCE_HOOK(refresh_hook,0)
RESOURCE_HOOK(damage_hook,1)
RESOURCE_HOOK(timers_hook,2)
RESOURCE_HOOK(animations_hook,3)
RESOURCE_HOOK(gpu_hook,4)
RESOURCE_HOOK(input_hook,5)
RESOURCE_HOOK(frame_authority_hook,6)
RESOURCE_HOOK(screen_hook,7)

static int refresh_period_hook(void*opaque,uint32_t period_ms){
	resource_mock*mock=opaque;
	if(mock->fail_at==9U){errno=EIO;return -1;}
	mock->calls[8]++;
	mock->resources.refresh_period_ms=period_ms;
	return 0;
}

static int get_brightness_hook(void*opaque,uint32_t*brightness){
	resource_mock*mock=opaque;
	if(!brightness){errno=EINVAL;return -1;}
	*brightness=mock->resources.brightness;
	return 0;
}

static int set_brightness_hook(void*opaque,uint32_t brightness){
	resource_mock*mock=opaque;
	if(mock->fail_brightness){errno=EIO;return -1;}
	mock->brightness_calls++;
	mock->resources.brightness=brightness;
	return 0;
}

static int panel_power_hook(void*opaque,bool on){
	resource_mock*mock=opaque;
	if(mock->fail_panel){errno=EIO;return -1;}
	mock->panel_calls++;
	mock->resources.panel_on=on;
	return 0;
}

static int cancel_pending_input_hook(void*opaque){
	resource_mock*mock=opaque;
	mock->cancel_order=++mock->order;
	return 0;
}

static int render_hook(void*opaque,const gui_watch_ambient_event*event,uint32_t background){
	resource_mock*mock=opaque;
	if(!event||(!event->update&&!event->moved)){errno=EINVAL;return -1;}
	if(mock->fail_render){errno=EIO;return -1;}
	mock->frames++;
	mock->background=background;
	return 0;
}

static int restore_scene_hook(void*opaque){
	resource_mock*mock=opaque;
	if(mock->fail_restore){errno=EIO;return -1;}
	mock->restores++;
	return 0;
}

static gui_watch_ambient_hooks hooks(void){
	return (gui_watch_ambient_hooks){
		.refresh=refresh_hook,.damage=damage_hook,.timers=timers_hook,
		.animations=animations_hook,.gpu=gpu_hook,.input=input_hook,
		.frame_authority=frame_authority_hook,
		.cancel_pending_input=cancel_pending_input_hook,.screen=screen_hook,
		.refresh_period=refresh_period_hook,
		.get_brightness=get_brightness_hook,.set_brightness=set_brightness_hook,
		.panel_power=panel_power_hook,
		.render=render_hook,
		.restore_scene=restore_scene_hook,
	};
}

typedef struct ipc_reply{
	bool done;
	int status;
}ipc_reply;

static void property_event(int bus,int sub,const ipcbus_message*message,void*opaque){
	unsigned*events=opaque;
	(void)bus;(void)sub;(void)message;
	if(events)(*events)++;
}

static void method_reply(int bus,int async,const ipcbus_message*message,void*opaque){
	ipc_reply*reply=opaque;
	(void)bus;(void)async;
	reply->done=true;
	reply->status=message->error?-message->error:message->status;
}

static bool ipc_call(int owner,int client,const char*method,
	const ipcbus_value*args,ipc_reply*reply){
	int call=ipcbus_call_method_async(client,GUI_WATCH_AMBIENT_IPC_PATH,
		method,args,1000,method_reply,reply);
	if(call<0)return false;
	for(unsigned elapsed=0;elapsed<2000U&&!reply->done;elapsed++){
		(void)ipcbus_poll(owner,0);
		(void)ipcbus_poll(client,0);
		usleep(1000);
	}
	return reply->done;
}

static void test_schedule(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_event event;
	gui_watch_ambient_policy configured=policy();
	resource_mock mock={.resources={
		.refresh_enabled=true,.gpu_held=true,.input_enabled=true,.screen_on=true,
		.frame_authority=true,.panel_on=true,.brightness=100U,.refresh_period_ms=16U,
	}};
	gui_watch_ambient_hooks bound_hooks=hooks();
	check(gui_watch_ambient_init(&state,&configured,1000)==0&&
		gui_watch_ambient_bind(&state,&bound_hooks,&mock)==0&&
		gui_watch_ambient_set_resources(&state,&mock.resources)==0&&
		gui_watch_ambient_enter(&state)==0,
		"ambient policy accepts and enters a bounded low-rate scene");
	check(ambient_tick(&state,1000,&event)==0&&event.update&&event.moved&&
		gui_watch_ambient_position_valid(&state,event.x,event.y),
		"the first tick emits a frame and a burn-in-safe position");
	check(mock.frames==1&&mock.background==UINT32_C(0xff000000),
		"the active ambient generation renders an opaque-black frame");
	check(ambient_tick(&state,59999,&event)==0&&!event.update&&!event.moved,
		"ambient coalesces work before its update deadline");
	check(ambient_tick(&state,61000,&event)==0&&event.update&&!event.moved,
		"the clock update remains bounded to the configured period");
	check(ambient_tick(&state,121000,&event)==0&&event.update&&event.moved&&
		gui_watch_ambient_position_valid(&state,event.x,event.y),
		"burn-in movement occurs only on its slower deadline and stays bounded");
	mock.fail_render=true;
	errno=0;
	check(ambient_tick(&state,181000,&event)<0&&errno==EIO&&
		state.next_update_ms==181000&&state.last_ms==121000,
		"a failed ambient frame does not consume its update deadline");
	mock.fail_render=false;
	check(ambient_tick(&state,181000,&event)==0&&event.update,
		"the failed ambient frame retries at the same deadline");
}

static void test_negative(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_event event;
	gui_watch_ambient_policy configured=policy();
	configured.update_period_ms=999;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects an update period faster than one hertz");
	configured=policy();
	configured.movement_period_ms=59999;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects movement more frequent than scene updates");
	configured=policy();
	configured.scene_width=240;
	configured.safe_inset_px=1;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects a scene without a safe placement range");
	configured=policy();
	check(gui_watch_ambient_init(&state,&configured,100)==0,
		"ambient accepts a valid policy after rejected configurations");
	errno=0;
	{
		resource_mock mock={.resources={
			.refresh_enabled=true,.gpu_held=true,.input_enabled=true,.screen_on=true,
			.frame_authority=true,.panel_on=true,.brightness=100U,.refresh_period_ms=16U,
		}};
		gui_watch_ambient_hooks bound_hooks=hooks();
		check(gui_watch_ambient_bind(&state,&bound_hooks,&mock)==0&&
			gui_watch_ambient_set_resources(&state,&mock.resources)==0&&
			gui_watch_ambient_enter(&state)==0,
			"ambient starts a generation for stale-clock validation");
		errno=0;
		check(ambient_tick(&state,99,&event)<0&&errno==ESTALE,
			"ambient rejects a clock moving backwards");
	}
	check(gui_watch_ambient_background_argb()==UINT32_C(0xff000000),
		"ambient exposes an opaque black background");
	check(!gui_watch_ambient_position_valid(NULL,0,0),
		"ambient rejects position checks without state");
}

static void test_lifecycle(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_event event;
	gui_watch_ambient_policy configured=policy();
	resource_mock mock={.resources={
		.refresh_enabled=true,.damage_skipped=false,.timers_paused=false,
		.animations_paused=false,.gpu_held=true,.input_enabled=true,.screen_on=true,
		.frame_authority=true,.panel_on=true,.brightness=100U,.refresh_period_ms=16U,
	}};
	gui_watch_ambient_hooks bound_hooks=hooks();
	gui_watch_ambient_resources before=mock.resources;
	check(gui_watch_ambient_init(&state,&configured,0)==0&&
		gui_watch_ambient_bind(&state,&bound_hooks,&mock)==0,
		"ambient binds one serialized resource authority");
	check(gui_watch_ambient_set_resources(&state,&before)==0,
		"ambient records the pre-transition resource state");
	check(gui_watch_ambient_enter(&state)==0&&gui_watch_ambient_active(&state)&&
		mock.resources.refresh_enabled&&mock.resources.damage_skipped&&
		mock.resources.timers_paused&&mock.resources.animations_paused&&
		!mock.resources.gpu_held&&!mock.resources.input_enabled&&
		!mock.resources.frame_authority&&mock.resources.refresh_period_ms>=
			GUI_WATCH_AMBIENT_MIN_UPDATE_MS,
		"enter suppresses refresh, damage, timers, animation, GPU and input");
	check(mock.resources.brightness==state.policy.ambient_brightness&&
		mock.resources.panel_on&&mock.brightness_calls==1,
		"enter applies the ambient backlight level while keeping panel power on");
	check(gui_watch_ambient_enter(&state)==0&&mock.calls[8]==1,
		"duplicate enter is idempotent without repeating resource changes");
	check(ambient_tick(&state,0,&event)==0&&event.update&&event.generation==
		gui_watch_ambient_generation(&state),"ambient emits its first low-rate frame");
	{
		uint64_t generation=gui_watch_ambient_generation(&state);
		mock.cancel_order=mock.revoke_order=mock.screen_off_order=0;
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
			generation,&event)==0&&state.suspended&&!state.resources.screen_on&&
			!state.resources.input_enabled&&!state.resources.frame_authority&&
			mock.cancel_order<mock.screen_off_order&&
			(!mock.revoke_order||mock.revoke_order<mock.screen_off_order),
			"screen-off cancels input and frame authority before display stop");
		generation=gui_watch_ambient_generation(&state);
		errno=0;
		check(gui_watch_ambient_leave(&state,generation)<0&&errno==EBUSY&&
			!state.resources.screen_on&&!state.resources.panel_on,
			"ordinary Leave cannot revive a screen owned by the power service");
		errno=0;
		check(ambient_tick(&state,2000,&event)<0&&errno==ESTALE,
			"a suspended generation cannot submit a late ambient frame");
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_TOUCH,
			generation,&event)<0&&errno==ESTALE,"late wake cannot win after screen-off");
		generation=gui_watch_ambient_generation(&state);
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
			generation,&event)==0&&!state.suspended&&state.resources.screen_on&&
			!state.resources.frame_authority,
			"screen-on resumes the suspended ambient generation");
		generation=gui_watch_ambient_generation(&state);
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION,
			generation,&event)==0&&event.wake&&!gui_watch_ambient_active(&state),
			"notification wake retires ambient exactly once");
		errno=0;
		check(gui_watch_ambient_leave(&state,generation)<0&&errno==ESTALE,
			"a Leave from the retired generation loses the wake race");
	}
	check(memcmp(&mock.resources,&before,sizeof(before))==0,
		"wake restores every pre-ambient resource exactly");
	check(mock.resources.brightness==before.brightness&&mock.resources.panel_on,
		"wake restores the saved backlight and panel power state");
	check(mock.restores==1,"wake restores the previous scene model");
	check(gui_watch_ambient_leave(&state,gui_watch_ambient_generation(&state))==0,
		"duplicate leave is idempotent");
	check(gui_watch_ambient_enter(&state)==0,"ambient can be entered again after wake");
	{
		uint64_t generation=gui_watch_ambient_generation(&state);
		uint64_t stale_generation=generation;
		check(gui_watch_ambient_leave(&state,generation)==0&&
			gui_watch_ambient_enter(&state)==0,
			"a new owner generation re-arms an immediate ambient session");
		generation=gui_watch_ambient_generation(&state);
		errno=0;
		check(gui_watch_ambient_tick(&state,stale_generation,1000,&event)<0&&errno==ESTALE,
			"a queued tick from the previous session cannot mutate the new session");
		mock.fail_restore=true;
		errno=0;
		check(gui_watch_ambient_leave(&state,generation)<0&&errno==EIO&&
			gui_watch_ambient_active(&state)&&mock.resources.timers_paused&&
			!mock.resources.gpu_held,
			"a failed scene restore rolls resources back to ambient ownership");
		mock.fail_restore=false;
		check(gui_watch_ambient_leave(&state,generation)==0,
			"a failed scene restore can be retried with the same generation");
	}
	check(gui_watch_ambient_enter(&state)==0,"ambient can be re-entered after rollback");
	{
		uint64_t generation=gui_watch_ambient_generation(&state);
		mock.cancel_order=mock.revoke_order=mock.screen_off_order=0;
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_LOCK,
			generation,&event)==0&&state.locked&&!state.active&&
			!state.resources.input_enabled&&!state.resources.frame_authority&&
			(!mock.revoke_order||mock.cancel_order<mock.revoke_order),
			"lock cancels input and revokes the ambient frame before handoff");
		errno=0;
		check(ambient_tick(&state,200000,&event)<0&&errno==ESTALE,
			"a locked generation cannot submit a late ambient frame");
		errno=0;
		check(gui_watch_ambient_leave(&state,gui_watch_ambient_generation(&state))<0&&
			errno==EACCES,"a locked ambient scene cannot restore its old input authority");
		generation=gui_watch_ambient_generation(&state);
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
			generation,&event)==0&&state.locked&&state.screen_off,
			"screen-off is serialized while the lock owns the display");
		generation=gui_watch_ambient_generation(&state);
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
			generation,&event)==0&&state.locked&&!state.screen_off&&
			!state.resources.frame_authority,
			"screen-on restores the lock-owned state without reviving ambient");
		generation=gui_watch_ambient_generation(&state);
		check(gui_watch_ambient_signal(&state,GUI_WATCH_AMBIENT_SIGNAL_UNLOCK,
			generation,&event)==0&&!state.locked&&!state.active&&
			memcmp(&state.resources,&before,sizeof(before))==0,
			"unlock restores the exact pre-ambient resource snapshot");
	}
	mock.resources.screen_on=false;
	check(gui_watch_ambient_set_resources(&state,&mock.resources)==0,
		"ambient accepts a screen-off snapshot while inactive");
	errno=0;
	check(gui_watch_ambient_enter(&state)<0&&errno==EBUSY,
		"ambient cannot start without screen and frame authority");
	mock.resources=before;
	check(gui_watch_ambient_set_resources(&state,&before)==0,
		"ambient restores the inactive resource baseline");
	mock.fail_at=3;
	check(gui_watch_ambient_enter(&state)<0&&errno==EIO&&!gui_watch_ambient_active(&state)&&
		memcmp(&mock.resources,&before,sizeof(before))==0,
		"a failed enter rolls back already changed resources");
	mock.fail_at=0;
	mock.fail_brightness=true;
	check(gui_watch_ambient_enter(&state)<0&&errno==EIO&&!gui_watch_ambient_active(&state)&&
		memcmp(&mock.resources,&before,sizeof(before))==0,
		"a backlight failure rolls back the complete low-power transaction");
	mock.fail_brightness=false;
	check(gui_watch_ambient_enter(&state)==0,"ambient starts before forced teardown failure");
	mock.fail_at=2;
	errno=0;
	check(gui_watch_ambient_force_stop(&state)<0&&errno==EIO&&
		gui_watch_ambient_active(&state)&&state.force_pending,
		"forced teardown keeps a retryable active state when a resource setter fails");
	mock.fail_at=0;
	check(gui_watch_ambient_force_stop(&state)==0&&!gui_watch_ambient_active(&state)&&
		!state.force_pending&&!mock.resources.panel_on,
		"forced teardown retries and leaves the panel powered down");
}

static void test_ipc_contract(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_policy configured=policy();
	resource_mock mock={.resources={
		.refresh_enabled=true,.gpu_held=true,.input_enabled=true,.screen_on=true,
		.frame_authority=true,.panel_on=true,.brightness=100U,.refresh_period_ms=16U,
	}};
	gui_watch_ambient_hooks bound_hooks=hooks();
	gui_watch_ambient_ipc server={
		.bus=-1,.state_property=-1,.events_channel=-1,.enter_method=-1,.leave_method=-1,
	};
	ipcbus_result result={0};
	ipcbus_value*value;
	ipc_reply reply={0};
	gui_watch_ambient_event event;
	gui_watch_ambient_event queued_event;
	int owner=-1,client=-1,watch=-1,channel=-1;
	int64_t generation=0;
	bool active=false;
	unsigned state_events=0,channel_events=0;
	unsigned channel_events_before_state=0;
	owner=ipcbus_create();
	client=ipcbus_create();
	check(owner>=0&&client>=0&&gui_watch_ambient_init(&state,&configured,0)==0&&
		gui_watch_ambient_bind(&state,&bound_hooks,&mock)==0&&
		gui_watch_ambient_set_resources(&state,&mock.resources)==0&&
		gui_watch_ambient_ipc_start(&server,owner,&state,getuid())==0,
		"ambient publishes a scoped IPCBUS service");
	check(server.state_property>=0&&server.enter_method>=0&&server.leave_method>=0&&
		server.wake_method>=0&&server.screen_off_method>=0&&server.screen_on_method>=0&&
		server.events_channel>=0,"ambient exposes distinct property methods and channel");
	{
		uid_t owner_uid=(uid_t)-1;
		mode_t property_mode=0,method_mode=0,channel_mode=0;
		check(ipcbus_get_perm(server.state_property,&owner_uid,NULL,&property_mode,NULL,NULL)==0&&
			ipcbus_get_perm(server.enter_method,NULL,NULL,&method_mode,NULL,NULL)==0&&
			ipcbus_get_perm(server.events_channel,NULL,NULL,&channel_mode,NULL,NULL)==0&&
			owner_uid==getuid()&&(property_mode&0777)==0400&&
			(method_mode&0777)==0700&&(channel_mode&0777)==0400,
			"ambient IPC objects grant read-only state and event access to the service uid");
	}
	if(geteuid()==0){
		pid_t child=fork();
		if(!child){
			int peer;
			ipcbus_result denied={0};
			bool property_denied,method_denied,channel_denied;
			if(setgid(65534)<0||setuid(65534)<0)_exit(2);
			peer=ipcbus_create();
			if(peer<0)_exit(2);
			property_denied=ipcbus_read_property(peer,GUI_WATCH_AMBIENT_IPC_PATH,
				GUI_WATCH_AMBIENT_STATE_PROPERTY,&denied)<0&&errno==EACCES;
			method_denied=ipcbus_call_method(peer,GUI_WATCH_AMBIENT_IPC_PATH,
				GUI_WATCH_AMBIENT_ENTER_METHOD,NULL,&denied)<0&&errno==EACCES;
			channel_denied=ipcbus_subscribe(peer,GUI_WATCH_AMBIENT_IPC_PATH,
				GUI_WATCH_AMBIENT_EVENTS_CHANNEL,property_event,NULL)<0&&errno==EACCES;
			(void)ipcbus_destroy(peer);
			_exit(property_denied&&method_denied&&channel_denied?0:3);
		}
		int status=0;
		check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
			"unauthorized IPCBUS peers cannot read state, call actions or subscribe to events");
	}else check(false,"ambient IPC authorization test runs as the service owner");
	watch=ipcbus_watch_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,property_event,&state_events);
	check(watch>=0,"ambient state is watched as a property");
	channel=ipcbus_subscribe(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_EVENTS_CHANNEL,property_event,&channel_events);
	check(channel>=0,"wake and frame opportunities use a channel");
	(void)ipcbus_poll(client,0);
	check(ipcbus_read_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,&result)==0&&
		ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"active"),&active)&&
		!active,"ambient state property is read-only and structured");
	ipcbus_result_release(client,&result);
	value=ipcbus_value_int(1);
	check(value&&ipcbus_write_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,value)<0&&errno==EACCES,
		"clients cannot write ambient state properties");
	ipcbus_value_free(value);
	value=ipcbus_value_map();
	check(value&&ipc_call(owner,client,GUI_WATCH_AMBIENT_ENTER_METHOD,value,&reply)&&
		reply.status==0&&gui_watch_ambient_active(&state),
		"authorized Enter is an action method");
	ipcbus_value_free(value);
	(void)ipcbus_poll(client,0);
	check(state_events>0,"committed ambient state changes notify property watchers");
	check(ipcbus_read_property(client,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,&result)==0&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"active"),&active)&&active&&
		ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation),
		"state property exposes the committed active generation");
	ipcbus_result_release(client,&result);
	event=(gui_watch_ambient_event){.generation=(uint64_t)generation,.update=true};
	queued_event=event;
	check(gui_watch_ambient_ipc_frame(&server,&event)==0,"frame opportunity is emitted on Events");
	(void)ipcbus_poll(client,0);
	check(channel_events>0,"frame opportunity reaches channel subscribers");
	channel_events_before_state=channel_events;
	mock.cancel_order=mock.revoke_order=mock.screen_off_order=0;
	check(gui_watch_ambient_ipc_signal(&server,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
		(uint64_t)generation,&event)==0&&state.suspended&&
			!state.resources.screen_on&&!state.resources.frame_authority&&
			mock.cancel_order<mock.screen_off_order&&
			(!mock.revoke_order||mock.revoke_order<mock.screen_off_order),
		"screen-off cancels input and revokes frame authority before stopping display");
	check(channel_events==channel_events_before_state,
		"screen state changes use the property watch, not the Events channel");
	errno=0;
	check(gui_watch_ambient_ipc_frame(&server,&queued_event)<0&&errno==ESTALE,
		"a frame queued before screen-off cannot publish after its generation retires");
	check(gui_watch_ambient_ipc_signal(&server,GUI_WATCH_AMBIENT_SIGNAL_TOUCH,
		(uint64_t)generation,&event)<0&&errno==ESTALE,
		"a touch carrying the retired generation loses the screen-off race");
	generation=gui_watch_ambient_generation(&state);
	check(gui_watch_ambient_ipc_signal(&server,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
			(uint64_t)generation,&event)==0&&!state.suspended&&state.resources.screen_on&&
			!state.resources.frame_authority&&channel_events==channel_events_before_state,
		"screen-on commits through State without duplicating an Events notification");
	{
		ipcbus_value*leave=ipcbus_value_map();
		ipcbus_value_set(leave,"generation",
			ipcbus_value_int((int64_t)gui_watch_ambient_generation(&state)));
		reply=(ipc_reply){0};
		check(leave&&ipc_call(owner,client,GUI_WATCH_AMBIENT_LEAVE_METHOD,leave,&reply)&&
			reply.status==0&&!gui_watch_ambient_active(&state),
			"authorized Leave restores and retires the current generation");
		ipcbus_value_free(leave);
	}
	check(memcmp(&state.resources,&mock.resources,sizeof(mock.resources))==0,
		"IPCBUS exit restores the saved display and input resource state");
	if(channel>=0)(void)ipcbus_close(channel);
	if(watch>=0)(void)ipcbus_close(watch);
	gui_watch_ambient_ipc_stop(&server);
	if(owner>=0)(void)ipcbus_destroy(owner);
	if(client>=0)(void)ipcbus_destroy(client);
}

static void test_ipc_screenoff_teardown(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_policy configured=policy();
	resource_mock mock={.resources={
		.refresh_enabled=true,.gpu_held=true,.input_enabled=true,.screen_on=true,
		.frame_authority=true,.panel_on=true,.brightness=100U,.refresh_period_ms=16U,
	}};
	gui_watch_ambient_hooks bound_hooks=hooks();
	gui_watch_ambient_ipc server={
		.bus=-1,.state_property=-1,.events_channel=-1,.enter_method=-1,.leave_method=-1,
	};
	gui_watch_ambient_event event;
	int bus=ipcbus_create();
	uint64_t generation;
	check(bus>=0&&gui_watch_ambient_init(&state,&configured,0)==0&&
		gui_watch_ambient_bind(&state,&bound_hooks,&mock)==0&&
		gui_watch_ambient_set_resources(&state,&mock.resources)==0&&
		gui_watch_ambient_ipc_start(&server,bus,&state,getuid())==0&&
		gui_watch_ambient_enter(&state)==0,
		"IPC owner starts an ambient generation before teardown");
	generation=gui_watch_ambient_generation(&state);
	check(gui_watch_ambient_ipc_signal(&server,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
		generation,&event)==0&&state.suspended&&!mock.resources.screen_on&&
		!mock.resources.panel_on,"IPC screen-off commits the power-off state");
	gui_watch_ambient_ipc_stop(&server);
	check(!state.active&&state.screen_off&&!mock.resources.screen_on&&
		!mock.resources.panel_on,
		"IPC teardown uses forced stop without turning the screen back on");
	check(gui_watch_ambient_unbind(&state)==0,"IPC teardown releases the owner binding");
	if(bus>=0)(void)ipcbus_destroy(bus);
}

int main(void){
	test_schedule();
	test_negative();
	test_lifecycle();
	test_ipc_contract();
	test_ipc_screenoff_teardown();
	if(failures){
		printf("gui watch ambient selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("gui watch ambient selftest: all checks passed");
	return 0;
}
