/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Panel input binding (docs/design/panel-input-binding.md section 7.1): direct
 * sources follow their panel's output, keep a touch on its output until the
 * release, reset on lost events, grabs and removal of their output, and bind
 * outputs by identity.
 */

#define TAG "window-input-binding-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"

#define W 640U
#define H 480U
#define LOG 256

static unsigned passed,failed;
static uint8_t tree[4096] __attribute__((aligned(8)));
static fdt tree_handle=tree;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* What the worker delivered, in order. */
typedef struct delivered{
	input_dev*device;
	unsigned output;
	uint16_t type,code;
	int value;
	bool synthetic;
}delivered;
static delivered seen[LOG];
static volatile unsigned seen_count;

static void observer(input_dev*device,unsigned output,uint64_t serial,const input_event_data*event,bool synthetic){
	(void)serial;
	unsigned at=seen_count;
	if(at<LOG)seen[at]=(delivered){device,output,event->type,event->code,event->value,synthetic};
	seen_count=at+1;
}

static void settle(void){
	selftest_wait_while(!window_input_test_idle())task_msleep(2);
}

static unsigned count_to(input_dev*device,unsigned output,unsigned from){
	unsigned n=0;
	for(unsigned i=from;i<seen_count&&i<LOG;i++)if(seen[i].device==device&&seen[i].output==output&&!seen[i].synthetic)n++;
	return n;
}

static bool cancelled_on(input_dev*device,unsigned output,unsigned from){
	for(unsigned i=from;i<seen_count&&i<LOG;i++)
		if(seen[i].device==device&&seen[i].output==output&&seen[i].synthetic)return true;
	return false;
}

/* A fake output whose panel is a node of the fixture tree. */
typedef struct output_fixture{
	display_device display;
	device dev;
	void*pixels;
	bool up;
}output_fixture;

static int output_flush(device*dev,const area*dirty){(void)dev;(void)dirty;return 0;}
static const display_ops output_ops={.flush=output_flush};
static display_driver output_driver={
	.driver={.id="window-input-binding-selftest",.name="input binding self test",.type=DRIVER_DISPLAY},
	.ops=&output_ops,
};
static const display_mode output_mode={
	.width=W,.height=H,.stride=W*4U,.buffer_length=W*H*4U,.format=FORMAT_RGBA8888,
};

static int output_up(output_fixture*o,const char*panel){
	memset(&o->display,0,sizeof(o->display));
	o->dev=(device){.id="",.driver=&output_driver.driver,.data=o,.status=DEVICE_STARTED};
	snprintf(o->dev.id,sizeof(o->dev.id),"binding-%s",panel+1);
	spinlock_init(&o->dev.lock);
	spinlock_init(&o->dev.tx_lock);
	if(!o->pixels&&!(o->pixels=zalloc(output_mode.buffer_length)))return ENOMEM;
	o->display.panel=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,panel)};
	int r=display_device_init(&o->display,&o->dev,o->pixels,output_mode.buffer_length,&output_mode,1,0);
	if(!r)o->up=true;
	return r;
}

static void output_down(output_fixture*o){
	if(o->up)(void)display_device_unregister(&o->display);
	o->up=false;
}

/* The window output of a fixture, by index and serial. */
static bool output_identity(output_fixture*o,unsigned*index,uint64_t*serial){
	window_device*windowdev=window_device_acquire_display(&o->dev);
	if(!windowdev)return false;
	*index=windowdev->index,*serial=windowdev->serial;
	window_device_release_output(windowdev);
	return true;
}

/* A direct touch device lying on a panel of the fixture tree, or on none. */
static int touch_up(input_dev*touch,const char*name,const char*panel,device*owner){
	memset(touch,0,sizeof(*touch));
	touch->name=name;
	touch->kind=INPUT_DEVICE_TOUCHSCREEN;
	touch->dev=owner;
	if(panel)touch->panel_fdt=tree,touch->panel_node=fdt_path_offset(tree,panel);
	int r=input_set_capability(touch,EV_KEY,BTN_TOUCH);
	if(!r)r=input_mt_init_slots(touch,2,INPUT_MT_DIRECT);
	if(!r)r=input_set_abs_params(touch,ABS_MT_POSITION_X,0,W-1,0,0,0);
	if(!r)r=input_set_abs_params(touch,ABS_MT_POSITION_Y,0,H-1,0,0,0);
	if(!r)r=input_register_device(touch);
	return r;
}

static void touch_down(input_dev*touch,int id){
	input_event(touch,EV_ABS,ABS_MT_SLOT,0);
	input_event(touch,EV_ABS,ABS_MT_TRACKING_ID,id);
	input_event(touch,EV_ABS,ABS_MT_POSITION_X,10+id);
	input_event(touch,EV_ABS,ABS_MT_POSITION_Y,20);
	input_event(touch,EV_KEY,BTN_TOUCH,1);
	input_event(touch,EV_SYN,SYN_REPORT,0);
	settle();
}

static void touch_move(input_dev*touch,int x){
	input_event(touch,EV_ABS,ABS_MT_POSITION_X,x);
	input_event(touch,EV_SYN,SYN_REPORT,0);
	settle();
}

static void touch_up_contact(input_dev*touch){
	input_event(touch,EV_ABS,ABS_MT_SLOT,0);
	input_event(touch,EV_ABS,ABS_MT_TRACKING_ID,-1);
	input_event(touch,EV_KEY,BTN_TOUCH,0);
	input_event(touch,EV_SYN,SYN_REPORT,0);
	settle();
}

static window_input_binding_info binding(input_dev*touch){
	window_input_binding_info info={0};
	(void)window_input_test_binding(touch,&info);
	return info;
}

static void build_tree(void){
	fdt_create_empty_tree(tree,sizeof(tree));
	fdt_setprop_u32(tree,fdt_add_subnode(tree,0,"panel-a"),"phandle",1);
	fdt_add_subnode(tree,0,"panel-b");
	fdt_add_subnode(tree,0,"panel-c");
	int n=fdt_add_subnode(tree,0,"touch-invalid");
	fdt_setprop_u32(tree,n,"panel",0x99);
	/* A touch node naming panel A by phandle, as a downstream DT does. */
	n=fdt_add_subnode(tree,0,"touch-a");
	fdt_setprop_u32(tree,n,"panel",1);
	fdt_setprop_u32(tree,fdt_path_offset(tree,"/panel-b"),"phandle",2);
	n=fdt_add_subnode(tree,0,"touch-b");
	fdt_setprop_u32(tree,n,"panel",2);
}

/* Acts in the middle of one delivery: a grab on a down, or a rebind on a release. */
static input_dev*hook_device;
static input_handler*hook_grabber;
static int hook_mode;
static unsigned hook_index;
static uint64_t hook_serial;
static bool hook_fired;

static void delivery_hook(input_dev*dev,const input_event_data*event){
	if(dev!=hook_device||hook_fired||event->type!=EV_ABS||event->code!=ABS_MT_TRACKING_ID)return;
	if(hook_mode==1&&event->value>=0){
		hook_fired=true;
		(void)input_grab_device(dev,hook_grabber);
	}else if(hook_mode==2&&event->value<0){
		hook_fired=true;
		(void)window_input_bind_direct(dev,hook_index,hook_serial);
	}
}

static bool grab_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;(void)data;
	return false;
}
static void grab_sink(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;(void)data;
}

static int run_tests(void){
	static output_fixture a,b;
	static input_dev early,late,orphan,plain,invalid,phandle;
	static device invalid_owner,phandle_owner;
	static input_handler grabber={.event=grab_sink,.consume=grab_event};
	unsigned ia=0,ib=0,from;
	uint64_t sa=0,sb=0,old_serial;
	window_input_binding_info info;
	passed=failed=0;
	seen_count=0;
	build_tree();
	window_input_test_set_observer(observer);

	/* Order and absence. */
	check(!touch_up(&early,"early","/panel-a",NULL),"a device on panel A registers before any output");
	check(!output_up(&a,"/panel-a")&&!output_up(&b,"/panel-b"),"bring up the outputs of panels A and B");
	check(output_identity(&a,&ia,&sa)&&output_identity(&b,&ib,&sb)&&ia!=ib&&sa!=sb,"the two outputs have distinct identities");
	check(!touch_up(&late,"late","/panel-b",NULL),"a device on panel B registers after the outputs");
	settle();
	info=binding(&early);
	check(info.kind==WINDOW_INPUT_BIND_PANEL&&info.target_index==ia&&info.target_serial==sa&&info.current_index==ia,
		"the device registered first follows its panel to its output");
	info=binding(&late);
	check(info.kind==WINDOW_INPUT_BIND_PANEL&&info.target_index==ib&&info.current_index==ib,
		"the device registered last follows its panel to its output");
	check(!touch_up(&orphan,"orphan","/panel-c",NULL),"a device on a panel without an output registers");
	info=binding(&orphan);
	check(info.kind==WINDOW_INPUT_BIND_PANEL&&info.target_index==UINT_MAX,"a device whose output does not exist is waiting");
	from=seen_count;
	touch_down(&orphan,1);
	touch_up_contact(&orphan);
	check(seen_count==from,"a waiting device's frames go nowhere");
	invalid_owner=(device){.id="touch-invalid"};
	invalid_owner.of=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,"/touch-invalid")};
	check(!touch_up(&invalid,"invalid",NULL,&invalid_owner),"a device with an unresolvable panel registers");
	info=binding(&invalid);
	check(info.kind==WINDOW_INPUT_BIND_INVALID&&info.target_index==UINT_MAX,"an unresolvable panel is invalid and has no target");
	from=seen_count;
	touch_down(&invalid,1);
	touch_up_contact(&invalid);
	check(seen_count==from,"an invalid device's frames go nowhere");
	/* The input core resolves the panel phandle itself; the window layer matches it to the output. */
	phandle_owner=(device){.id="touch-a"};
	phandle_owner.of=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,"/touch-a")};
	check(!touch_up(&phandle,"phandle",NULL,&phandle_owner),"a device whose DT node names panel A registers");
	check(phandle.panel_fdt==tree&&phandle.panel_node==fdt_path_offset(tree,"/panel-a"),
		"the input core records the panel's tree and node from the phandle");
	info=binding(&phandle);
	check(info.kind==WINDOW_INPUT_BIND_PANEL&&info.target_index==ia&&info.target_serial==sa,
		"a device naming its panel by phandle follows it to its output");
	check(!touch_up(&plain,"plain",NULL,NULL),"a device on no panel registers");
	info=binding(&plain);
	check(info.kind==WINDOW_INPUT_BIND_NONE&&info.target_index!=UINT_MAX,"a device on no panel goes to the first output");

	/* A touch reaches its panel's output only. */
	from=seen_count;
	touch_down(&early,1);
	check(count_to(&early,ia,from)>0&&!count_to(&early,ib,from),"a touch on panel A reaches output A only");
	check(binding(&early).down==1,"one contact is down on current");
	touch_up_contact(&early);
	check(binding(&early).down==0,"the release brings down back to 0");

	/* A client binding mid-touch: the touch finishes where it started. */
	touch_down(&early,2);
	check(!window_input_bind_direct(&early,ib,sb),"BindInput moves panel A's device to output B");
	info=binding(&early);
	check(info.kind==WINDOW_INPUT_BIND_CLIENT&&info.target_index==ib&&info.current_index==ia&&info.down==1,
		"mid-touch the target changes but current stays: pending");
	from=seen_count;
	touch_move(&early,30);
	touch_up_contact(&early);
	check(count_to(&early,ia,from)>0&&!count_to(&early,ib,from),"the rest of the touch, its release included, stays on A");
	info=binding(&early);
	check(info.current_index==ib&&info.down==0,"after the release current becomes the target");
	from=seen_count;
	touch_down(&early,3);
	touch_up_contact(&early);
	check(count_to(&early,ib,from)>0&&!count_to(&early,ia,from),"the next touch goes to the new target");
	check(window_input_bind_direct(&early,ib,sb+1000)==ESTALE,"BindInput with another serial fails with ESTALE");
	check(window_input_bind_direct(&early,UINT_MAX-1,0)==ENODEV,"BindInput to an unknown index fails with ENODEV");
	check(!window_input_unbind_direct(&early)&&binding(&early).kind==WINDOW_INPUT_BIND_PANEL&&
		binding(&early).target_index==ia,"UnbindInput returns the source to its panel");
	check(window_input_unbind_direct(&early)==ENOENT,"UnbindInput without a client binding is ENOENT");

	/* A rotation keeps the output's serial. */
	check(!display_set_rotation_override(&a.dev,true,90),"rotate output A");
	check(output_identity(&a,&ia,&old_serial)&&old_serial==sa&&!window_input_bind_direct(&early,ia,sa),
		"a rotated output keeps its serial and BindInput with it succeeds");
	(void)display_set_rotation_override(&a.dev,false,0);
	(void)window_input_unbind_direct(&early);

	/* A lost event while a finger is down: the old seat gets a release. */
	touch_down(&early,4);
	from=seen_count;
	input_event(&early,EV_SYN,SYN_DROPPED,0);
	settle();
	check(cancelled_on(&early,ia,from)&&binding(&early).down==0,"SYN_DROPPED cancels the contact on current and down is 0");
	touch_up_contact(&early);

	/* A grab: the contacts are cancelled; after the release the next touch goes to the target. */
	check(!input_register_handler(&grabber),"register a grabbing handler");
	touch_down(&early,5);
	uint64_t publishes=window_input_test_publishes();
	from=seen_count;
	check(!input_grab_device(&early,&grabber),"another handler grabs the device");
	settle();
	check(cancelled_on(&early,ia,from)&&binding(&early).grabbed&&binding(&early).down==0,
		"a grab cancels the contact on current and shows grabbed");
	from=seen_count;
	touch_move(&early,40);
	touch_up_contact(&early);
	check(seen_count==from,"events dispatched while grabbed reach no output");
	check(!input_release_device(&early,&grabber),"the grab ends");
	settle();
	check(!binding(&early).grabbed&&window_input_test_publishes()>=publishes+2,
		"the grab and its release are each published");
	from=seen_count;
	touch_down(&early,6);
	touch_up_contact(&early);
	check(count_to(&early,ia,from)>0,"after the grab the next touch goes to the target");

	/* Nine grab edges while the worker is held: the window ring keeps eight. */
	{
		uint64_t dropped=binding(&early).dropped_grab_edges,published=window_input_test_publishes();
		window_input_test_hold(true);
		for(int i=0;i<9;i++){
			if(i%2==0)(void)input_grab_device(&early,&grabber);
			else (void)input_release_device(&early,&grabber);
		}
		window_input_test_hold(false);
		settle();
		info=binding(&early);
		check(info.dropped_grab_edges==dropped+1,"nine edges while the worker is held drop one, and it is counted");
		check(info.grabbed==(early.grab!=NULL)&&window_input_test_publishes()>=published+8,
			"the eight kept edges are each published, and the last state matches the device");
		if(early.grab)(void)input_release_device(&early,&grabber);
		settle();
	}
	input_unregister_handler(&grabber);

	/* BindInput and UnbindInput through the bus leave the device's references as they were. */
	{
		input_record record={0};
		static uint8_t reply[1024] __attribute__((aligned(8)));
		size_t reply_length=0;
		int status=0;
		static ipcbus_writer writer;
		const void*data=NULL;
		size_t length=0;
		unsigned users=early.users;
		(void)input_endpoint_record_get(early.endpoint,&record);
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"input");
		ipcbus_write_int(&writer,(int64_t)record.id);
		ipcbus_write_key(&writer,"output");
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"index");
		ipcbus_write_int(&writer,ib);
		ipcbus_write_key(&writer,"serial");
		ipcbus_write_int(&writer,(int64_t)sb);
		ipcbus_write_map_end(&writer);
		ipcbus_write_map_end(&writer);
		int r=ipcbus_writer_finish(&writer,&data,&length);
		if(!r)r=ipcbus_kconn_call(NULL,"/kernel/window","BindInput",data,length,reply,sizeof(reply),&reply_length,&status,1000);
		ipcbus_writer_fini(&writer);
		check(!r&&!status&&binding(&early).target_index==ib&&early.users==users,
			"BindInput on the bus binds and leaves the device's references balanced");
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"input");
		ipcbus_write_int(&writer,(int64_t)record.id);
		ipcbus_write_map_end(&writer);
		r=ipcbus_writer_finish(&writer,&data,&length);
		if(!r)r=ipcbus_kconn_call(NULL,"/kernel/window","UnbindInput",data,length,reply,sizeof(reply),&reply_length,&status,1000);
		ipcbus_writer_fini(&writer);
		check(!r&&!status&&binding(&early).target_index==ia&&early.users==users,
			"UnbindInput on the bus unbinds and leaves the device's references balanced");
		settle();
	}

	/*
	 * A grab arriving while a down is being delivered: the seat already has the
	 * down, so the next reset releases it on that output.
	 */
	check(!input_register_handler(&grabber),"register the grabbing handler for the delivery cases");
	hook_device=&early,hook_grabber=&grabber,hook_mode=1,hook_fired=false;
	window_input_test_set_delivery_hook(delivery_hook);
	from=seen_count;
	/*
	 * The report starts with the down itself, as multitouch reports do when
	 * the slot does not change: nothing else holds the report open.
	 */
	input_event(&early,EV_ABS,ABS_MT_TRACKING_ID,9);
	input_event(&early,EV_ABS,ABS_MT_POSITION_X,19);
	input_event(&early,EV_KEY,BTN_TOUCH,1);
	input_event(&early,EV_SYN,SYN_REPORT,0);
	settle();
	info=binding(&early);
	check(hook_fired&&cancelled_on(&early,ia,from)&&info.down==0&&info.grabbed,
		"a grab during the delivery of a down releases that down on its output");
	if(early.grab)(void)input_release_device(&early,&grabber);
	settle();
	touch_up_contact(&early);

	/*
	 * A rebind arriving while a release is being delivered: the release finishes
	 * on its output, and the new target's state starts clean.
	 */
	touch_down(&early,10);
	hook_mode=2,hook_index=ib,hook_serial=sb,hook_fired=false;
	from=seen_count;
	touch_up_contact(&early);
	info=binding(&early);
	check(hook_fired&&count_to(&early,ia,from)>0&&!count_to(&early,ib,from)&&info.current_index==ib&&info.down==0,
		"a rebind during the delivery of a release lets it finish on its output");
	from=seen_count;
	input_event(&early,EV_ABS,ABS_MT_SLOT,0);
	input_event(&early,EV_ABS,ABS_MT_TRACKING_ID,11);
	input_event(&early,EV_KEY,BTN_TOUCH,1);
	input_event(&early,EV_SYN,SYN_REPORT,0);
	settle();
	check(count_to(&early,ib,from)>0&&binding(&early).down==1,
		"the next down is recorded on the new target, not cleared by the release");
	touch_up_contact(&early);
	window_input_test_set_delivery_hook(NULL);
	(void)window_input_unbind_direct(&early);
	settle();
	input_unregister_handler(&grabber);

	/* Removing current with a contact down: a reset, and nothing reaches the next target. */
	touch_down(&late,7);
	output_down(&b);
	settle();
	info=binding(&late);
	check(info.current_index==UINT_MAX&&info.target_index==UINT_MAX&&info.down==0,
		"removing current ends the touch and the source waits");
	from=seen_count;
	touch_move(&late,50);
	touch_up_contact(&late);
	check(seen_count==from,"frames after current is removed go nowhere");

	/* The output comes back with the same index but a new serial. */
	check(!output_up(&b,"/panel-b"),"bring output B up again");
	unsigned ib2=0;
	uint64_t sb2=0;
	check(output_identity(&b,&ib2,&sb2)&&sb2!=sb,"the new output B has a new serial");
	settle();
	check(binding(&late).target_index==ib2&&binding(&late).target_serial==sb2,"panel B's device follows the new output");
	check(window_input_bind_direct(&early,ib2,sb)==ESTALE||ib2!=ib,"the old serial at a reused index fails with ESTALE");

	/* A client binding ends when its output is removed. */
	check(!window_input_bind_direct(&plain,ib2,sb2),"bind the plain device to output B");
	output_down(&b);
	settle();
	info=binding(&plain);
	check(info.kind==WINDOW_INPUT_BIND_NONE&&info.target_index==ia,"the client binding ended with its output");

	window_input_test_set_observer(NULL);
	input_unregister_device(&early);
	input_unregister_device(&late);
	input_unregister_device(&orphan);
	input_unregister_device(&plain);
	input_unregister_device(&invalid);
	input_unregister_device(&phandle);
	/* The same device registered again reads its node again. */
	phandle_owner.of.node=fdt_path_offset(tree,"/touch-b");
	check(!input_register_device(&phandle)&&phandle.panel_fdt==tree&&
		phandle.panel_node==fdt_path_offset(tree,"/panel-b"),
		"a device registered again follows the panel its node names now, not the one before");
	input_unregister_device(&phandle);
	check(!phandle.panel_fdt,"unregistering drops the panel the input core resolved");
	check(!input_register_device(&early)&&early.panel_node==fdt_path_offset(tree,"/panel-a"),
		"a panel the caller set survives registering again");
	input_unregister_device(&early);
	output_down(&a);
	free(a.pixels);
	free(b.pixels);
	log_info("input binding self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(window_input_binding,"window-input-binding",
	"direct input bound to its panel's output",run_tests,SELFTEST_DEFAULT);
