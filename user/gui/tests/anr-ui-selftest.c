/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<gui/bus.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<pthread.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

static unsigned failures;
static unsigned button_clicks;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool named_check(bool condition,const char*message){
	check(condition,message);
	if(condition)printf("PASS: %s\n",message);
	return condition;
}

static void button_clicked(lv_event_t*event){
	(void)event;
	button_clicks++;
}

static int dispatch_window(aux_lv_window*window){
	for(unsigned retry=0;retry<4;retry++)
		if(aux_lv_window_dispatch_input(window)<0)return -1;
	return 0;
}

static void pump_bus(unsigned count){
	for(unsigned retry=0;retry<count;retry++){
		(void)gui_bus_dispatch();
		usleep(1000);
	}
}

static uint64_t manager_focus_serial(gui_window_client*manager,uint32_t id){
	gui_window_manager_status status;
	if(gui_window_client_manager_status(manager,&status)<0||status.focused_id!=id)
		return 0;
	return status.focus_serial;
}

static int flood_manager_key(
	gui_window_client*manager,uint32_t window_id,uint64_t focus_serial,uint32_t code,
	bool pressed,uint64_t cookie
){
	ipcbus_writer args;
	int bus,r,saved;
	if(!manager||!manager->path[0]){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"client");
	ipcbus_write_int(&args,manager->id);
	ipcbus_write_key(&args,"action");
	ipcbus_write_string(&args,"injectKey");
	ipcbus_write_key(&args,"id");
	ipcbus_write_int(&args,window_id);
	ipcbus_write_key(&args,"focusSerial");
	ipcbus_write_int(&args,(int64_t)focus_serial);
	ipcbus_write_key(&args,"cookie");
	ipcbus_write_int(&args,(int64_t)cookie);
	ipcbus_write_key(&args,"code");
	ipcbus_write_int(&args,code);
	ipcbus_write_key(&args,"pressed");
	ipcbus_write_bool(&args,pressed);
	ipcbus_write_map_end(&args);
	if(args.error){saved=args.error;ipcbus_writer_fini(&args);errno=saved;return -1;}
	r=ipcbus_call_method_oneway_writer(bus,manager->path,"ManagerAction",&args);
	saved=errno;
	ipcbus_writer_fini(&args);
	errno=saved;
	return r;
}

typedef struct worker_checkpoint{
	gui_window_client*client;
	uint64_t attachment;
	uint64_t serial;
	int result;
	int error;
}worker_checkpoint;

static void*worker_checkpoint_call(void*opaque){
	worker_checkpoint*call=opaque;
	uint64_t revision;
	errno=0;
	call->result=gui_window_client_ui_checkpoint(
		call->client,call->attachment,call->serial,&revision
	);
	call->error=errno;
	return NULL;
}

int main(void){
	gui_window_client manager={0},peer={0};
	aux_lv_window*window=NULL;
	lv_obj_t*button=NULL;
	gui_window_ui_probe first={0},second={0},after={0};
	gui_window_ui_probe cancelled={0},lost={0};
	uint64_t lost_serial=0;
	uint64_t focus_serial=0;
	worker_checkpoint worker={0};
	pthread_t thread;
	uint32_t id=0;
	bool manager_claimed=false,thread_started=false;

	gui_window_client_init(&manager);
	check(gui_window_client_open(&manager,0)==0,
		"production ANR test opens a manager client on the real window bus");
	if(!gui_window_client_is_open(&manager))goto out;
	if(gui_window_client_manager_claim(&manager,NULL)==0)manager_claimed=true;
	check(manager_claimed,"production ANR test claims the real output manager role");
	window=aux_lv_window_create(&(struct aux_lv_window_create){
		.output=0,.width=96,.height=64,.title="ANR production",
		.decorated=false,.own_accessibility=false,.monitor_ui=true,
	});
	check(window!=NULL,"production ANR test creates a real LVGL window");
	if(!window)goto out;
	id=aux_lv_window_id(window);
	button=lv_button_create(aux_lv_window_screen(window));
	check(button!=NULL,"production ANR test creates a focused LVGL input");
	if(!button)goto out;
	lv_obj_set_size(button,80,40);
	lv_obj_update_layout(aux_lv_window_screen(window));
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	lv_group_focus_obj(button);
	check(gui_window_client_manager_focus(&manager,id,true,1)==0,
		"production ANR test focuses the real client before injecting input");
	focus_serial=manager_focus_serial(&manager,id);
	check(focus_serial!=0,"manager returns the focus serial for injected input");

	gui_window_client_init(&peer);
	check(gui_window_client_open(&peer,0)==0,
		"production ANR test opens a second client on the same bus");
	if(!gui_window_client_is_open(&peer))goto out;
	check(gui_window_client_create(&peer,&(gui_window_create_options){
		.id=WINDOW_UAPI_ID_AUTO,.width=32,.height=32,
		.format=WINDOW_FORMAT_ARGB8888,.opacity=UINT8_MAX,
	},NULL)==0,"production ANR test creates the second real client");
	if(!peer.created)goto out;

	check(gui_window_client_manager_inject_key(
		&manager,id,focus_serial,KEY_ENTER,true,2
	)==0&&dispatch_window(window)==0,
		"production ANR test dispatches a held key and its probe");
	check(gui_window_client_ui_probe(aux_lv_window_client(window),&first)==0&&
		first.state==WINDOW_UI_PROBE_PENDING&&first.serial!=0,
		"production ANR test reads the pending probe from its bound client");
	check(gui_window_client_ui_probe(&peer,&second)==0&&
		second.state==WINDOW_UI_PROBE_IDLE&&second.attachment!=first.attachment,
		"same-bus clients keep independent retained probe state");

	worker=(worker_checkpoint){
		.client=aux_lv_window_client(window),.attachment=first.attachment,.serial=first.serial,
	};
	if(pthread_create(&thread,NULL,worker_checkpoint_call,&worker)==0)thread_started=true;
	check(thread_started,"production ANR test starts a worker checkpoint attempt");
	if(thread_started)pthread_join(thread,NULL);
	check(worker.result<0&&worker.error==EACCES,
		"a worker thread cannot acknowledge the UI leader's probe");

	check(gui_window_client_manager_inject_key(&manager,id,focus_serial,KEY_ENTER,false,3)==0&&
		dispatch_window(window)==0,
		"production ANR test releases the held key before visibility cancellation");
	check(gui_window_client_manager_set_visible(&manager,id,false,4)==0&&
		gui_window_client_ui_probe(aux_lv_window_client(window),&cancelled)==0&&
		cancelled.state==WINDOW_UI_PROBE_CANCELLED&&cancelled.serial==first.serial,
		"manager visibility loss cancels a live probe before its deadline");
	check(gui_window_client_manager_set_visible(&manager,id,true,5)==0,
		"manager visibility restore succeeds after probe cancellation");
	check(gui_window_client_manager_focus(&manager,id,true,6)==0,
		"manager refocuses the window before fresh input");
	focus_serial=manager_focus_serial(&manager,id);
	check(gui_window_client_manager_inject_key(&manager,id,focus_serial,KEY_F1,true,7)==0&&
		dispatch_window(window)==0&&
		gui_window_client_ui_probe(aux_lv_window_client(window),&first)==0&&
		first.state==WINDOW_UI_PROBE_PENDING,
		"a fresh visible input arms a new retained probe");

	{
		int checkpoint_r=dispatch_window(window)==0?aux_lv_window_checkpoint(window):-1;
		check(checkpoint_r==0,
			"the common LVGL loop acknowledges the real probe");
	}
	check(gui_window_client_ui_checkpoint(
		aux_lv_window_client(window),first.attachment,first.serial,NULL)==0,
		"the UI thread acknowledges the exact production probe ticket");
	check(gui_window_client_ui_probe(aux_lv_window_client(window),&after)==0&&
		after.state==WINDOW_UI_PROBE_ACKED&&after.serial==first.serial&&
		after.revision==first.revision,
		"the real client retains the acknowledged serial and revision");

	aux_lv_window_inject_key(window,KEY_ENTER,0);
	check(aux_lv_timer_handler()>=0&&button_clicks==1,
		"ordinary probe publication does not cancel held keyboard input");

	/* Hold the queue full while the retained property stays unchanged. */
	check(gui_window_client_manager_inject_key(&manager,id,focus_serial,KEY_F1,true,90)==0&&
		dispatch_window(window)==0&&
		gui_window_client_ui_probe(aux_lv_window_client(window),&lost)==0&&
		lost.state==WINDOW_UI_PROBE_PENDING,
		"the real bus arms a probe before the event queue is overrun");
	lost_serial=lost.serial;
	aux_lv_window_inject_pointer(window,12,12,true);
	{
		bool pressed=false;
		aux_lv_window_get_pointer(window,NULL,NULL,&pressed);
		check(pressed,"the production ANR test holds a pointer during event loss");
	}
	for(unsigned index=0;index<16384;index++){
		if(flood_manager_key(
			&manager,id,focus_serial,KEY_F1+(index%8),false,100+index)<0)break;
	}
	pump_bus(256);
	check(aux_lv_window_client(window)->ui_probe_changed&&
		aux_lv_window_client(window)->ui_event_lost,
		"the real IPCBUS subscription reports a lost window event batch");
	check(gui_window_client_ui_probe(aux_lv_window_client(window),&lost)==0&&
		lost.state==WINDOW_UI_PROBE_PENDING&&lost.serial==lost_serial,
		"the retained UiProbe property resynchronizes the lost batch");
	check(dispatch_window(window)==0,
		"the LVGL loop dispatches the real LOST overflow marker");
	{
		bool pressed=true;
		aux_lv_window_get_pointer(window,NULL,NULL,&pressed);
		named_check(!pressed,
			"the LVGL overflow marker releases a held pointer before checkpoint");
	}
	check(aux_lv_window_checkpoint(window)==0,
		"the LVGL loop checkpoints after real LOST resync");
	{
		bool pressed=true;
		aux_lv_window_get_pointer(window,NULL,NULL,&pressed);
		named_check(!pressed,
			"the LVGL loop releases a held pointer after real LOST resync");
	}
	button_clicks=0;
	check(gui_window_client_manager_focus(&manager,id,true,300)==0,
		"the production ANR test refocuses its input for a held key");
	focus_serial=manager_focus_serial(&manager,id);
	check(gui_window_client_manager_inject_key(
		&manager,id,focus_serial,KEY_ENTER,true,301
	)==0,
		"the production ANR test holds Enter while its probe is published");
	for(unsigned int attempt=0;
		attempt<32&&!lv_obj_has_state(button,LV_STATE_PRESSED);attempt++){
		pump_bus(1);
		if(dispatch_window(window)<0)
			break;
	}
	check(lv_obj_has_state(button,LV_STATE_PRESSED),
		"the held Enter reaches the focused control before its checkpoint");
	aux_lv_window_client(window)->ui_probe_changed=true;
	check(aux_lv_window_checkpoint(window)==0,
		"the LVGL loop checkpoints an ordinary probe publication");
	check(gui_window_client_manager_inject_key(&manager,id,focus_serial,KEY_ENTER,false,302)==0,
		"the production ANR test releases Enter after the checkpoint");
	for(unsigned int attempt=0;attempt<32&&!button_clicks;attempt++){
		pump_bus(1);
		if(dispatch_window(window)<0)
			break;
	}
	check(button_clicks==1,
		"an ordinary probe publication does not cancel a held key");
	puts("anr-ui-progress: production probe checkpoint passed");

out:
	if(peer.created)(void)gui_window_client_destroy(&peer);
	if(gui_window_client_is_open(&peer))(void)gui_window_client_close(&peer);
	if(window)aux_lv_window_destroy(window);
	if(manager_claimed)(void)gui_window_client_manager_release(&manager);
	if(gui_window_client_is_open(&manager))(void)gui_window_client_close(&manager);
	aux_lv_deinit();
	if(failures){
		printf("%u production ANR selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-anr-ui-selftest passed");
	return 0;
}
