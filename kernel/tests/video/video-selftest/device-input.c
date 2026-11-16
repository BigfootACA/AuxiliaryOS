/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include<errno.h>
#include<stdlib.h>

static void window_device_test_client_init(
	window_client*client,window_device*windowdev,uint32_t id
){
	window_client_init(client,windowdev);
	client->window_id=id;
	client->has_window=true;
	client->listed=true;
	client->ui_budget_ns=0;
}

void test_window_device_input(void){
	window_device windowdev={0};
	window_client*target,*other;
	window_seat_event source={
		.serial=91,
		.type=WINDOW_SEAT_EVENT_POINTER_MOTION,
		.input={
			.timestamp_ms=1234,
			.sequence=5678,
			.type=EV_REL,
			.code=REL_X,
			.value=-3,
		},
		.source_id={
			.bustype=BUS_USB,
			.vendor=0x1234,
			.product=0x5678,
			.version=0x0102,
		},
		.target={
			.config={.id=701,.width=640,.height=480},
			.frame=47,
		},
		.source_kind=INPUT_DEVICE_MOUSE,
		.global_x=101,
		.global_y=202,
		.local_x=-7,
		.local_y=19,
		.region=WINDOW_HIT_BORDER_LEFT,
		.slot=UINT32_MAX,
		.has_source=true,
		.has_target=true,
	};
	struct window_event queued;
	unsigned newest;
	target=malloc(sizeof(*target));
	other=malloc(sizeof(*other));
	if(unlikely(!target||!other)){
		free(target);
		free(other);
		check(false,"window device input test allocates its window clients");
		return;
	}
	spinlock_init(&windowdev.clients_lock);
	window_device_test_client_init(target,&windowdev,701);
	window_device_test_client_init(other,&windowdev,702);
	target->next=other;
	windowdev.clients=target;
	window_device_seat_event(NULL,&source,&windowdev);
	queued=target->events[target->event_tail];
	check(
		target->event_count==1&&other->event_count==0&&
		queued.version==WINDOW_ABI_VERSION&&queued.type==WINDOW_EVENT_POINTER_MOTION&&
		queued.window_id==701&&queued.serial==1&&
		(queued.flags&(WINDOW_EVENT_HAS_SOURCE|WINDOW_EVENT_HAS_TARGET))==
			(WINDOW_EVENT_HAS_SOURCE|WINDOW_EVENT_HAS_TARGET)&&
		queued.input.timestamp_ms==1234&&queued.input.sequence==5678&&
		queued.input.local_x==-7&&queued.input.local_y==19&&
		queued.input.global_x==101&&queued.input.global_y==202&&
		queued.input.region==WINDOW_HIT_BORDER_LEFT&&queued.input.slot==UINT32_MAX&&
		queued.input.source_kind==INPUT_DEVICE_MOUSE&&queued.input.source_bustype==BUS_USB&&
		queued.input.source_vendor==0x1234&&queued.input.source_product==0x5678&&
		queued.input.source_version==0x0102&&queued.input.input_type==EV_REL&&
		queued.input.input_code==REL_X&&queued.input.input_value==-3&&
		queued.input.target_frame==47&&queued.input.seat_serial==91,
		"window device input events reach only their owning client with a complete immutable snapshot"
	);
	window_client_unbind_surface(target);
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==0,
		"an unbound window client stops receiving seat events before its surface is destroyed"
	);
	target->event_tail=target->event_count=0;
	window_client_bind_surface(target,701);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	other->manager=true;
	windowdev.manager=other;
	windowdev.manager_generation=7;
	source.type=WINDOW_SEAT_EVENT_POINTER_BUTTON;
	source.input.type=EV_KEY;
	source.input.code=BTN_LEFT;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==1&&
		target->events[target->event_tail].type==WINDOW_EVENT_POINTER_BUTTON&&
		other->events[other->event_tail].type==WINDOW_EVENT_POINTER_BUTTON&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		other->events[other->event_tail].input.region==WINDOW_HIT_BORDER_LEFT&&
		other->events[other->event_tail].input.input_code==BTN_LEFT&&
		other->events[other->event_tail].input.input_value==1&&
		other->events[other->event_tail].cookie==0,
		"border pointer presses reach both the owning window and manager global-input stream"
	);
	target->ui_budget_ns=1000000000U;
	target->ui_attachment=11;
	target->ui_state=WINDOW_UI_PROBE_IDLE;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==2&&target->events[target->event_tail].input.ui_expires_ns&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_UI_PROBE&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].ui.attachment==11&&
		other->event_count==2&&
		other->events[other->event_tail].type==WINDOW_EVENT_MANAGER_UI_PROGRESS&&
		other->events[other->event_tail].ui.attachment==11&&
		!other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.ui_expires_ns,
		"eligible input arms one retained UI probe after the input and tells the manager");
	target->event_tail=target->event_count=0;
	uint64_t retained_due=target->ui_due_ns;
	source.input.code=BTN_RIGHT;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==1&&
		target->events[target->event_tail].input.ui_expires_ns==retained_due,
		"independent input while pending retains the original absolute expiry");
	target->event_tail=target->event_count=0;
	source.input.code=BTN_LEFT;
	source.input.value=2;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==1&&!target->events[target->event_tail].input.ui_expires_ns,
		"key repeats do not extend or arm a UI probe");
	window_client_ui_cancel(target);
	check(target->ui_state==WINDOW_UI_PROBE_CANCELLED,
		"an independent input cancels the prior UI probe before its deadline");
	target->ui_state=WINDOW_UI_PROBE_PENDING;
	target->ui_due_ns=1;
	window_client_ui_cancel(target);
	check(target->ui_state==WINDOW_UI_PROBE_PENDING&&target->ui_due_ns==1,
		"focus and pointer loss after the deadline retain the pending UI probe");
	window_client_ui_revoke(target);
	check(target->ui_state==WINDOW_UI_PROBE_CANCELLED,
		"surface revocation clears a retained expired UI probe");
	/* A lost event channel must fail closed after the worker drains input. */
	target->ui_budget_ns=1000000000U;
	target->ui_state=WINDOW_UI_PROBE_PENDING;
	target->ui_due_ns=UINT64_MAX;
	target->event_tail=target->event_count=0;
	check(!ipcbus_kproperty_create_lazy(
		"/kernel/test-window-client","UiProbe",IPCBUS_PROP_READONLY,0444,
		NULL,window_client_ui_probe_read,target,&target->ui_probe_property),
		"the production fixture publishes an authoritative retained UiProbe property");
	target->ui_notify_pending=true;
	windowdev.events=NULL;
	window_client_queue_event_data(target,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
		.window_id=target->window_id,
	});
	check(queue_work(system_wq,&target->event_work),
		"event publication failure queues the retained probe worker");
	flush_work(&target->event_work);
	check(target->ui_state==WINDOW_UI_PROBE_PENDING&&
		target->ui_budget_ns==1000000000U&&target->ui_due_ns==UINT64_MAX,
		"failed event hint keeps the authoritative retained UI probe pending");
	ipcbus_kproperty_destroy(target->ui_probe_property);
	target->ui_probe_property=NULL;
	/* A retained-state publication failure closes this episode, then a
	 * subsequent eligible input may start a fresh one. */
	window_device_test_client_init(target,&windowdev,701);
	target->ui_monitor_budget_ns=1000000000U;
	target->ui_budget_ns=1000000000U;
	target->ui_state=WINDOW_UI_PROBE_PENDING;
	target->ui_due_ns=UINT64_MAX;
	target->ui_serial=41;
	target->ui_attachment=11;
	check(!ipcbus_kproperty_create_lazy(
		"/kernel/test-window-client","UiProbe",IPCBUS_PROP_READONLY,0444,
		NULL,window_client_ui_probe_read,target,&target->ui_probe_property),
		"the property-failure fixture publishes the retained UiProbe property");
	target->ui_notify_pending=true;
	target->ui_test_property_error=EIO;
	check(queue_work(system_wq,&target->event_work),
		"retained property failure queues the production event worker");
	flush_work(&target->event_work);
	check(target->ui_state==WINDOW_UI_PROBE_CANCELLED&&
		target->ui_budget_ns==0&&target->ui_due_ns==0,
		"failed retained property publication cancels and disables UI monitoring");
	target->ui_test_property_error=0;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_KEYBOARD_KEY;
	source.input.type=EV_KEY;
	source.input.code=KEY_A;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->ui_state==WINDOW_UI_PROBE_PENDING&&
		target->ui_budget_ns==1000000000U&&target->ui_due_ns!=0&&
		target->ui_serial!=41,
		"the next eligible input restores monitoring with a new probe after property failure");
	flush_work(&target->event_work);
	ipcbus_kproperty_destroy(target->ui_probe_property);
	target->ui_probe_property=NULL;
	window_device_test_client_init(target,&windowdev,701);
	window_device_test_client_init(other,&windowdev,702);
	target->next=other;
	windowdev.clients=target;
	other->manager=true;
	windowdev.manager=other;
	windowdev.manager_generation=7;
	target->ui_budget_ns=1000000000U;
	target->ui_state=WINDOW_UI_PROBE_IDLE;
	target->ui_attachment=11;
	target->ui_due_ns=0;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_TOUCH_DOWN;
	source.input.type=EV_ABS;
	source.input.code=ABS_MT_TRACKING_ID;
	source.input.value=6;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==2&&target->events[target->event_tail].input.ui_expires_ns&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_UI_PROBE,
		"touch down arms a UI probe independently of the transport event type");
	target->ui_budget_ns=0;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_POINTER_MOTION;
	source.input.type=EV_REL;
	source.input.code=REL_X;
	source.input.value=-3;
	window_device_seat_event(NULL,&source,&windowdev);
	source.local_x=40;
	source.local_y=18;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&target->events[target->event_tail].input.local_x==40&&
			target->events[target->event_tail].input.local_y==18&&
		other->event_count==1&&other->events[other->event_tail].input.local_x==40&&
			other->events[other->event_tail].input.local_y==18&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL),
		"consecutive pointer motion coalesces independently on the client and manager queues"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_TOUCH_DOWN;
	source.slot=3;
	source.source_kind=INPUT_DEVICE_TOUCHSCREEN;
	source.input.type=EV_KEY;
	source.input.code=BTN_TOUCH;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==1&&
		other->events[other->event_tail].type==WINDOW_EVENT_TOUCH_DOWN&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		other->events[other->event_tail].input.slot==3&&
		other->events[other->event_tail].input.source_kind==INPUT_DEVICE_TOUCHSCREEN,
		"touch contacts reach the manager global-input stream with their slot identity"
	);
	source.slot=4;
	source.input.sequence++;
	source.local_x=55;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==2&&other->event_count==2&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.slot==4&&
		other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.slot==4,
		"consecutive touch downs retain every contact on client and manager queues"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_TOUCH_MOTION;
	source.slot=3;
	source.input.sequence++;
	source.local_x=30;
	window_device_seat_event(NULL,&source,&windowdev);
	source.slot=4;
	source.input.sequence++;
	source.local_x=40;
	window_device_seat_event(NULL,&source,&windowdev);
	source.input.sequence++;
	source.local_x=45;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==2&&other->event_count==2&&
		target->events[target->event_tail].input.slot==3&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.slot==4&&
		target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.local_x==45&&
		other->events[other->event_tail].input.slot==3&&
		other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.slot==4&&
		other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].input.local_x==45,
		"touch motion coalesces only within the same contact"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;	target->activity=WINDOW_ACTIVITY_PAUSED;
	source.type=WINDOW_SEAT_EVENT_POINTER_MOTION;
	source.input.type=EV_REL;
	source.input.code=REL_X;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	source.type=WINDOW_SEAT_EVENT_TOUCH_DOWN;
	source.input.type=EV_KEY;
	source.input.code=BTN_TOUCH;
	source.input.value=1;
	source.slot=9;
	window_device_seat_event(NULL,&source,&windowdev);
	{
		bool paused_input_ok=target->event_count==0&&other->event_count==2&&
			(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
			other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_TOUCH_DOWN;
		check(paused_input_ok,
			"paused activity drops targeted pointer and touch input while manager keeps its global copy");
		if(paused_input_ok)log_debug(
			"PASS: paused activity drops targeted pointer and touch input while manager keeps its global copy");
	}
	target->activity=WINDOW_ACTIVITY_RESUMED;
	target->activity_revision=11;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_POINTER_BUTTON;
	source.input.type=EV_KEY;
	source.input.code=BTN_LEFT;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	{
		bool epoch_ok=target->event_count==1&&target->events[target->event_tail].cookie==11&&
		other->event_count==1&&other->events[other->event_tail].cookie==0;
		check(epoch_ok,
			"targeted input carries its activity epoch while the manager copy stays global");
		if(epoch_ok)log_debug(
			"PASS: targeted input carries its activity epoch while the manager copy stays global");
	}
	target->activity=WINDOW_ACTIVITY_PAUSED;
	target->activity_revision=12;
	window_client_drop_input_events(target);
	check(target->event_count==0,
		"pausing drops an already queued targeted input before resume");
	if(target->event_count==0)log_debug(
		"PASS: pausing drops an already queued targeted input before resume");
	target->event_tail=target->event_count=0;
	window_client_queue_event_data(target,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.window_id=701,
		.cookie=60,
	});
	window_client_drop_input_events(target);
	{
		bool action_ok=target->event_count==1&&
			target->events[target->event_tail].type==WINDOW_EVENT_ACCESSIBILITY_ACTION&&
			target->events[target->event_tail].cookie==60;
		check(action_ok,
			"accessibility action correlation cookies survive activity input purging");
		if(action_ok)log_debug(
			"PASS: accessibility action correlation cookies survive activity input purging");
	}
	target->activity=WINDOW_ACTIVITY_RESUMED;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	target->activity=WINDOW_ACTIVITY_PAUSED;
	source.type=WINDOW_SEAT_EVENT_STYLUS_CANCEL;
	target->ui_budget_ns=1000000000U;
	target->ui_state=WINDOW_UI_PROBE_PENDING;
	target->ui_due_ns=UINT64_MAX;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==1&&
		target->events[target->event_tail].type==WINDOW_EVENT_STYLUS_CANCEL&&
		target->ui_state==WINDOW_UI_PROBE_CANCELLED,
		"stylus cancel reaches a paused client and cancels its pending UI probe");
	{
		bool manager_cancel=false;
		for(unsigned index=0;index<other->event_count;index++){
			unsigned event_index=(other->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE;
			if(other->events[event_index].type==WINDOW_EVENT_STYLUS_CANCEL&&
				(other->events[event_index].flags&WINDOW_EVENT_GLOBAL))
				manager_cancel=true;
		}
		check(manager_cancel,
			"a stylus cancel reaches the manager global input stream");
	}

	target->activity=WINDOW_ACTIVITY_RESUMED;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	target->ui_budget_ns=0;
	target->ui_state=WINDOW_UI_PROBE_IDLE;
	target->ui_due_ns=0;
	source.type=WINDOW_SEAT_EVENT_STYLUS_DOWN;
	source.slot=7;
	source.source_kind=INPUT_DEVICE_TABLET;
	source.stylus_flags=WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE|WINDOW_STYLUS_ERASER;
	source.stylus_pressure=50000;
	source.stylus_tilt_x=12000;
	source.stylus_tilt_y=-8000;
	source.input.type=EV_KEY;
	source.input.code=BTN_TOUCH;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==1&&
		target->events[target->event_tail].type==WINDOW_EVENT_STYLUS_DOWN&&
		other->events[other->event_tail].type==WINDOW_EVENT_STYLUS_DOWN&&
		target->events[target->event_tail].stylus.slot==7&&
		target->events[target->event_tail].stylus.source_kind==INPUT_DEVICE_TABLET&&
		target->events[target->event_tail].stylus.flags==
			(WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE|WINDOW_STYLUS_ERASER)&&
		target->events[target->event_tail].stylus.pressure==50000&&
		target->events[target->event_tail].stylus.tilt_x==12000&&
		target->events[target->event_tail].stylus.tilt_y==-8000&&
		target->events[target->event_tail].stylus.target_frame==47,
		"stylus events preserve pressure, tilt, eraser state and remain distinct from touch"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&target->events[target->event_tail].type==WINDOW_EVENT_KEYBOARD_FOCUS_IN&&
		other->event_count==1&&other->events[other->event_tail].type==WINDOW_EVENT_KEYBOARD_FOCUS_IN&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		windowdev.manager_generation==7,
		"keyboard focus-in reaches both the focused window and manager global-input stream"
	);
	source.type=WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==2&&target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT&&
		other->event_count==2&&other->events[(other->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT&&
		windowdev.manager_generation==7,
		"keyboard focus-out reaches the manager without creating a redundant scene event"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.type=WINDOW_SEAT_EVENT_KEYBOARD_KEY;
	source.input.type=EV_KEY;
	source.input.code=KEY_A;
	source.input.value=1;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==1&&
		(target->events[target->event_tail].flags&WINDOW_EVENT_HAS_TARGET)&&
		target->events[target->event_tail].type==WINDOW_EVENT_KEYBOARD_KEY&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		other->events[other->event_tail].type==WINDOW_EVENT_KEYBOARD_KEY&&
		other->events[other->event_tail].input.input_code==KEY_A&&
		other->events[other->event_tail].input.input_value==1,
		"keyboard keys reach both the focused window and the manager global-input stream"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.input.type=EV_KEY;
	source.input.code=KEY_1;
	source.input.value=1;
	source.input.synthetic=true;
	target->secure_input=true;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==0&&other->event_count==0,
		"synthetic input is not delivered to a secure window or the manager");
	target->secure_input=false;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==1&&other->event_count==1&&
		(target->events[target->event_tail].flags&WINDOW_EVENT_SYNTHETIC)&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_SYNTHETIC),
		"synthetic input is marked when delivered to an ordinary window");
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.input.synthetic=false;
	target->secure_input=true;
	window_device_seat_event(NULL,&source,&windowdev);
	check(target->event_count==1&&other->event_count==1&&
		!(target->events[target->event_tail].flags&WINDOW_EVENT_SYNTHETIC),
		"physical input still reaches a secure window");
	target->secure_input=false;
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.input.code=KEY_A;
	source.has_target=false;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==0&&other->event_count==1&&
		(other->events[other->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		!(other->events[other->event_tail].flags&WINDOW_EVENT_HAS_TARGET)&&
		other->events[other->event_tail].type==WINDOW_EVENT_KEYBOARD_KEY&&
		other->events[other->event_tail].input.input_code==KEY_A,
		"unfocused keyboard keys reach only the manager global-input stream"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.has_target=true;
	source.type=WINDOW_SEAT_EVENT_DEVICE_INPUT;
	source.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD;
	source.input=(input_event_data){
		.timestamp_ms=4321,.sequence=91,.type=EV_KEY,.code=0x138,.value=2,
	};
	source.target_only=true;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&other->event_count==0&&
		target->events[target->event_tail].type==WINDOW_EVENT_DEVICE_INPUT&&
		(target->events[target->event_tail].flags&WINDOW_EVENT_HAS_SOURCE)&&
		(target->events[target->event_tail].flags&WINDOW_EVENT_HAS_TARGET)&&
		!(target->events[target->event_tail].flags&WINDOW_EVENT_GLOBAL)&&
		target->events[target->event_tail].input.source_kind==
			WINDOW_INPUT_SOURCE_GAMEPAD&&
		target->events[target->event_tail].input.input_code==0x138&&
		target->events[target->event_tail].input.input_value==2&&
		target->events[target->event_tail].input.sequence==91,
		"raw gamepad input reaches its focused window without a global replay"
	);
	target->event_tail=target->event_count=0;
	source.target_only=false;
	source.has_target=true;
	windowdev.manager=NULL;
	other->manager=false;
	target->event_tail=target->event_count=0;
	for(unsigned index=0;index<=WINDOW_EVENT_QUEUE_SIZE;index++){
		struct window_event event={
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_FRAME,
			.window_id=701,
			.frame=index,
		};
		window_client_queue_event_data(target,&event);
	}
	newest=(target->event_tail+target->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
	check(
		target->event_count==WINDOW_EVENT_QUEUE_SIZE&&
		target->events[target->event_tail].frame==1&&
		target->events[newest].frame==WINDOW_EVENT_QUEUE_SIZE&&
		(target->events[newest].flags&WINDOW_EVENT_OVERFLOW),
		"window event overflow drops the oldest entry and marks the first retained recovery event"
	);
	target->event_tail=target->event_count=0;
	{
		struct window_event commit={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		};
		struct window_event manager={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_MANAGER_CHANGED,
		};
		struct window_event border={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_MOTION,
			.input={.region=WINDOW_INPUT_REGION_BORDER_LEFT},
		};
		struct window_event reset={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,
			.gesture={.kind=WINDOW_SEAT_GESTURE_RESET},
		};
		window_client_queue_event_data(target,&commit);
		window_client_queue_event_data(target,&manager);
		window_client_queue_event_data(target,&border);
		window_client_queue_event_data(target,&reset);
		check(target->event_count==4&&
			target->events[target->event_tail].type==WINDOW_EVENT_COMMIT_DONE&&
			target->events[(target->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_MANAGER_CHANGED&&
			target->events[(target->event_tail+2U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_TOUCH_MOTION&&
			target->events[(target->event_tail+3U)%WINDOW_EVENT_QUEUE_SIZE].gesture.kind==WINDOW_SEAT_GESTURE_RESET,
			"a gesture reset is appended after queued commit, manager and border events");
		target->event_tail=target->event_count=0;
	}
	{
		struct window_event reset={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,
			.gesture={.kind=WINDOW_SEAT_GESTURE_RESET},
		};
		window_client_queue_event_data(target,&reset);
		for(unsigned index=0;index<WINDOW_EVENT_QUEUE_SIZE;index++){
			struct window_event event={
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME,
				.window_id=701,.frame=index,
			};
			window_client_queue_event_data(target,&event);
		}
		check(target->event_count==1&&
			target->events[target->event_tail].type==WINDOW_EVENT_GESTURE&&
			target->events[target->event_tail].gesture.kind==WINDOW_SEAT_GESTURE_RESET,
			"a queued gesture reset survives subsequent manager queue pressure");
	}
	/* Private gesture notices are single-cast to the stamped manager. */
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	other->manager=true;
	windowdev.manager=other;
	windowdev.gesture_generation=9;
	source=(window_seat_event){
		.serial=301,
		.type=WINDOW_SEAT_EVENT_GESTURE,
		.gesture=77,
		.gesture_generation=9,
		.gesture_owner=other,
		.gesture_kind=WINDOW_SEAT_GESTURE_BEGIN,
		.source_kind=INPUT_DEVICE_TOUCHSCREEN,
		.slot=2,
		.has_source=true,
	};
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==0&&other->event_count==1&&
		other->events[other->event_tail].type==WINDOW_EVENT_GESTURE&&
		other->events[other->event_tail].gesture.gesture==77,
		"a gesture notice reaches only the current stamped manager"
	);
	target->event_tail=target->event_count=0;
	other->event_tail=other->event_count=0;
	source.gesture_generation=8;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==0&&other->event_count==0,
		"a stale manager generation cannot receive a private gesture notice"
	);
	target->manager=true;
	other->manager=false;
	windowdev.manager=target;
	windowdev.gesture_generation=10;
	target->event_tail=target->event_count=0;
	source.gesture_owner=other;
	source.gesture_generation=9;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==0,
		"a replaced manager cannot receive its old gesture stream"
	);
	source.gesture_owner=target;
	source.gesture_generation=10;
	window_device_seat_event(NULL,&source,&windowdev);
	check(
		target->event_count==1&&target->events[target->event_tail].type==WINDOW_EVENT_GESTURE&&
		other->event_count==0,
		"the replacement manager receives only its own gesture generation"
	);
	free(target);
	free(other);
}
