/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/lvgl-evdev.h>
#include<gui/lvgl-material.h>
#include<gui/wm-protocol.h>
#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<lvgl.h>
#include<linux/input-event-codes.h>
#include"window-fake.h"

/* Long enough for a changed accessibility tree to come due. */
#define AUX_LV_TEST_SETTLE_MS 300

static window_fake mock;
static unsigned failures;
static unsigned button_clicks;
static unsigned observed_events;
static uint32_t observed_type;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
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

static void button_clicked(lv_event_t*event){
	(void)event;
	button_clicks++;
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
	aux_m3_vlist_destroy(state);
	lv_obj_delete(list);
}

static void mock_reset(void);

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
	aux_lv_window_destroy(window);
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

int main(void){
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
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch accepts a pointer press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_CANCEL,
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch accepts a pointer cancellation");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending()&&button_clicks==0,
		"cancelled pointer presses do not activate a stale LVGL control");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==1,
		"a fresh pointer press still activates the LVGL control");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_LEAVE,
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==1,
		"pointer leave cancels a pressed LVGL control without activation");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=4,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=10,.local_y=10,.slot=5,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_CANCEL,
		.input={.local_x=10,.local_y=10,.slot=5,.input_code=BTN_TOUCH},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=4,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==2,
		"secondary touch slots do not cancel the active LVGL press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=7,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_MOTION,
		.flags=WINDOW_EVENT_OVERFLOW,
		.input={.local_x=160,.local_y=120,.slot=7},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=7,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==2,
		"overflow cancels an incomplete LVGL touch press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=8,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=8,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==3,
		"a fresh LVGL touch press works after overflow recovery");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_CANCEL,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==3,
		"touch cancellation suppresses activation from the matching slot");
	group=lv_obj_get_group(button);
	check(group&&lv_obj_get_group(textarea)==group,
		"interactive LVGL controls join the window input group");
	lv_group_focus_obj(button);
	dispatch_window_key(window,KEY_ENTER,1);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==4,"keyboard Enter activates the focused LVGL button");
	dispatch_window_key(window,KEY_ENTER,1);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_RESET,
	});
	(void)aux_lv_window_dispatch_input(window);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==4,"keyboard reset cancels a held Enter without activation");
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	check(lv_group_get_focused(group)==textarea,"Tab focuses the next LVGL control");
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
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_RESET,
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending(),
		"LVGL dispatch releases keypad modifiers on keyboard reset");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_WHEEL,.input_value=-1,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock_event_pending()&&
		(wheel_step=lv_obj_get_scroll_y(scroll))>0,
		"window pointer wheel scrolls the LVGL object under the pointer");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_WHEEL_HI_RES,.input_value=120,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_y(scroll)==0,
		"high-resolution window wheel input uses Linux 120-unit detents");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_HWHEEL,.input_value=-1,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_x(scroll)>0,
		"horizontal window wheel input scrolls the LVGL object under the pointer");
	test_direct_evdev_wheel(window,scroll,wheel_step);
	test_configure_lifecycle(window,screen,&options);
	test_transparent_window();
	test_accessibility_bridge();
	test_present_observer_lifetime();
	if(failures){
		printf("%u lvgl selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-lvgl-selftest passed");
	return 0;
}
