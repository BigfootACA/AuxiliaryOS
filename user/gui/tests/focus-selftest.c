/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<gui/lvgl-material.h>
#include<gui/shell-prefs.h>
#include<linux/input-event-codes.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<lvgl.h>
#include"window-fake.h"

#define TEST_WIDTH 320
#define TEST_HEIGHT 240

static window_fake mock;
static unsigned failures;
static unsigned checks;
static unsigned clicks[4];
static unsigned gamepad_events;
static int32_t gamepad_minimum;
static int32_t gamepad_maximum;
static int32_t gamepad_value;
static uint64_t gamepad_source_serial;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void clicked(lv_event_t*event){
	unsigned index=(unsigned)(uintptr_t)lv_event_get_user_data(event);
	if(index<sizeof(clicks)/sizeof(clicks[0]))clicks[index]++;
}

static lv_obj_t*button(
	lv_obj_t*parent,int32_t x,int32_t y,const char*text,unsigned index
){
	lv_obj_t*object=lv_button_create(parent);
	lv_obj_t*label;
	lv_obj_set_pos(object,x,y);
	lv_obj_set_size(object,100,40);
	lv_obj_add_event_cb(object,clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)index);
	label=lv_label_create(object);
	lv_label_set_text(label,text);
	lv_obj_center(label);
	return object;
}

static void input_key(aux_lv_window*window,uint16_t code,int32_t value){
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=value},
	},1);
	check(aux_lv_window_dispatch_input(window)==0,
		"the focus test dispatches a keyboard event");
}

static void press_key(aux_lv_window*window,uint16_t code){
	input_key(window,code,1);
	input_key(window,code,0);
}

static void gamepad_event(
	aux_lv_window*window,unsigned type,unsigned code,int value,
	int32_t minimum,int32_t maximum,uint64_t source_serial
){
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type==EV_SYN&&code==SYN_DROPPED?
			WINDOW_EVENT_GAMEPAD_RESET:WINDOW_EVENT_GAMEPAD,
		.input={
			.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,
			.input_type=type,.input_code=code,.input_value=value,
			.input_minimum=minimum,.input_maximum=maximum,
			.seat_serial=source_serial,
		},
	},1);
	check(aux_lv_window_dispatch_input(window)==0,
		"the focus test dispatches a gamepad event");
}

static void observe_gamepad(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	(void)opaque;(void)window;
	if(event->type==WINDOW_EVENT_GAMEPAD){
		gamepad_events++;
		gamepad_minimum=event->input.input_minimum;
		gamepad_maximum=event->input.input_maximum;
		gamepad_value=event->input.input_value;
		gamepad_source_serial=event->input.seat_serial;
	}
}

static void input_axis(aux_lv_window*window,uint16_t code,int32_t value){
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={.input_type=EV_REL,.input_code=code,.input_value=value},
	},1);
	check(aux_lv_window_dispatch_input(window)==0,
		"the focus test dispatches a pointer axis event");
}

static void test_spatial_focus(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*first=button(screen,20,20,"One",0);
	lv_obj_t*second=button(screen,180,20,"Two",1);
	lv_obj_t*third=button(screen,20,90,"Three",2);
	lv_obj_t*fourth=button(screen,180,90,"Four",3);
	lv_obj_t*slider=lv_slider_create(screen);

	lv_obj_set_pos(slider,20,180);
	lv_obj_set_size(slider,280,20);
	lv_slider_set_range(slider,0,10);
	lv_slider_set_value(slider,5,LV_ANIM_OFF);
	lv_obj_update_layout(screen);

	lv_group_focus_obj(first);
	press_key(window,KEY_RIGHT);
	check(lv_group_get_focused(group)==second,
		"right moves focus to the control on the right");
	check(lv_obj_has_state(second,LV_STATE_FOCUS_KEY),
		"a key move marks the control as key focused");
	check(!lv_obj_has_state(first,LV_STATE_FOCUS_KEY),
		"the control left behind loses key focus");
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==fourth,
		"down moves focus to the control below");
	press_key(window,KEY_LEFT);
	check(lv_group_get_focused(group)==third,
		"left moves focus to the control on the left");
	press_key(window,KEY_UP);
	check(lv_group_get_focused(group)==first,
		"up moves focus to the control above");

	lv_group_focus_obj(fourth);
	press_key(window,KEY_TAB);
	check(lv_group_get_focused(group)==slider,
		"Tab moves focus to the next adjustable control");
	lv_group_focus_obj(slider);
	press_key(window,KEY_TAB);
	check(lv_group_get_focused(group)==first,
		"Tab wraps to the first control");
	input_key(window,KEY_LEFTSHIFT,1);
	press_key(window,KEY_TAB);
	input_key(window,KEY_LEFTSHIFT,0);
	check(lv_group_get_focused(group)==slider,
		"Shift+Tab wraps to the last control");

	lv_obj_add_state(second,LV_STATE_DISABLED);
	lv_group_focus_obj(first);
	press_key(window,KEY_RIGHT);
	check(lv_group_get_focused(group)==fourth,
		"directional focus skips a disabled control");
	lv_obj_remove_state(second,LV_STATE_DISABLED);

	lv_group_focus_obj(fourth);
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==slider,
		"direction navigation reaches an adjustable control");
	if(lv_group_get_focused(group)==slider){
		press_key(window,KEY_RIGHT);
		check(lv_slider_get_value(slider)==6,
			"right adjusts a focused slider instead of leaving it");
		check(lv_group_get_focused(group)==slider,
			"adjusting a slider keeps keyboard focus");
	}
}

static void test_gamepad_dpad_event(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*first=button(screen,20,20,"D-pad One",0);
	lv_obj_t*second=button(screen,20,80,"D-pad Two",1);
	lv_obj_t*third=button(screen,20,140,"D-pad Three",2);
	lv_obj_update_layout(screen);
	lv_group_focus_obj(first);
	gamepad_event(window,EV_KEY,BTN_DPAD_DOWN,1,0,0,33);
	check(lv_group_get_focused(group)==second,
		"a gamepad D-pad event moves focus exactly one control");
	gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,33);
	lv_obj_delete(first);
	lv_obj_delete(second);
	lv_obj_delete(third);
}

static void rotary(aux_lv_window*window,unsigned type,unsigned code,int32_t value){
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ROTARY,
		.input={.input_type=type,.input_code=code,.input_value=value},
	},1);
	check(aux_lv_window_dispatch_input(window)==0,"dispatch a rotary report");
}

static void test_rotary_focus(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*first=lv_obj_get_child(screen,0),*second=lv_obj_get_child(screen,1);
	lv_obj_t*fourth=lv_obj_get_child(screen,3);
	unsigned before=clicks[0];
	lv_group_focus_obj(first);
	lv_obj_add_state(second,LV_STATE_DISABLED);
	rotary(window,EV_REL,REL_DIAL,2);
	check(lv_group_get_focused(group)==fourth,"two detents skip the disabled control");
	rotary(window,EV_REL,REL_DIAL,-2);
	check(lv_group_get_focused(group)==first,"reverse detents retrace sequential focus");
	rotary(window,EV_ABS,REL_DIAL,1);
	rotary(window,EV_REL,REL_WHEEL,1);
	rotary(window,EV_REL,REL_DIAL,0);
	check(lv_group_get_focused(group)==first&&clicks[0]==before,
		"malformed and empty rotary events neither move focus nor activate");
	lv_obj_remove_state(second,LV_STATE_DISABLED);
}

static void test_activation(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*first=lv_obj_get_child(screen,0);
	lv_obj_t*fourth=lv_obj_get_child(screen,3);
	lv_obj_t*textarea;
	unsigned before;

	before=clicks[0];
	lv_group_focus_obj(first);
	press_key(window,KEY_ENTER);
	check(clicks[0]==before+1,
		"Enter activates the focused action");
	before=clicks[0];
	press_key(window,KEY_SPACE);
	check(clicks[0]==before+1,
		"Space activates the focused action");
	before=clicks[3];
	lv_group_focus_obj(fourth);
	press_key(window,BTN_SOUTH);
	check(clicks[3]==before+1,
		"a gamepad face button activates the focused action");
	before=clicks[0];
	lv_group_focus_obj(first);
	press_key(window,BTN_DPAD_RIGHT);
	check(lv_group_get_focused(group)==lv_obj_get_child(screen,1),
		"a gamepad D-pad moves focus");

	textarea=lv_textarea_create(screen);
	lv_textarea_set_one_line(textarea,true);
	lv_textarea_set_text(textarea,"text");
	lv_group_focus_obj(textarea);
	press_key(window,KEY_SPACE);
	check(strcmp(lv_textarea_get_text(textarea),"text ")==0,
		"Space types into a focused text field");
	check(lv_group_get_focused(group)==textarea,
		"typing a space keeps focus in the text field");
}

static void test_gamepad(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*first=lv_obj_get_child(screen,0);
	lv_obj_t*second=lv_obj_get_child(screen,1);
	lv_group_focus_obj(first);
	gamepad_events=0;
	gamepad_event(window,EV_ABS,ABS_X,10,-100,100,11);
	check(lv_group_get_focused(group)==first,
		"a proportional stick dead zone suppresses a small axis value");
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,11);
	check(lv_group_get_focused(group)==second,
		"a right stick-compatible left-axis value moves semantic focus");
	gamepad_event(window,EV_ABS,ABS_X,15,-100,100,11);
	check(lv_group_get_focused(group)==second,
		"stick hysteresis keeps a direction through a small return");
	gamepad_event(window,EV_ABS,ABS_X,0,-100,100,11);
	gamepad_event(window,EV_KEY,BTN_TL,1,0,0,11);
	gamepad_event(window,EV_KEY,BTN_TL,0,0,0,11);
	gamepad_event(window,EV_ABS,ABS_Z,255,0,255,11);
	check(lv_group_get_focused(group)==second,
		"shoulder buttons and trigger axes stay with the focused game");
	check(gamepad_minimum==0&&gamepad_maximum==255&&gamepad_value==255,
		"applications observe the trigger's positive descriptor range");
	check(gamepad_events==7,
		"all gamepad controls remain observable to the focused application");
	check(gamepad_source_serial==11,
		"applications retain the gamepad source identity");
	gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,11);

	lv_group_focus_obj(first);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,11);
	check(lv_group_get_focused(group)==second,
		"the first controller moves focus before lifecycle reset tests");
	lv_group_focus_obj(first);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,22);
	check(lv_group_get_focused(group)==second,
		"a second controller has independent axis state");
	lv_group_focus_obj(first);
	gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,11);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,22);
	check(lv_group_get_focused(group)==first,
		"resetting one controller leaves the other controller state intact");
	gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,22);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,11);
	check(lv_group_get_focused(group)==second,
		"resetting a controller permits its next held direction");
	lv_group_focus_obj(first);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,11);
	window_fake_events(&mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
	},1);
	check(aux_lv_window_dispatch_input(window)==0,"focus loss dispatches");
	lv_group_focus_obj(first);
	gamepad_event(window,EV_ABS,ABS_X,25,-100,100,11);
	check(lv_group_get_focused(group)==second,
		"focus loss neutralizes a held axis before focus returns");
	{
		unsigned before=clicks[0];
		lv_group_focus_obj(first);
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		gamepad_event(window,EV_KEY,BTN_TL,1,0,0,11);
		gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,11);
		check(clicks[0]==before&&!lv_obj_has_state(first,LV_STATE_PRESSED),
			"a gamepad reset drops the button it held without a click");
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		gamepad_event(window,EV_KEY,BTN_SOUTH,0,0,0,11);
		check(clicks[0]==before+1,
			"gamepad reset lets go of a held button after an unmapped press");
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		window_fake_events(&mock,&(struct window_event){
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
		},1);
		check(aux_lv_window_dispatch_input(window)==0&&clicks[0]==before+1,
			"focus loss does not click with a held gamepad button");
		gamepad_event(window,EV_KEY,BTN_SOUTH,0,0,0,11);
		check(clicks[0]==before+1,"a gamepad button let go after focus loss does not click");
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		gamepad_event(window,EV_KEY,BTN_SOUTH,0,0,0,11);
		check(clicks[0]==before+2,"a gamepad button clicks again after focus returns");
		check(aux_lv_window_set_secure_input(window,true)==0,"the window turns secure");
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		window_fake_events(&mock,&(struct window_event){
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GAMEPAD_RESET,.flags=WINDOW_EVENT_SYNTHETIC,
			.input={.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,.input_type=EV_SYN,.input_code=SYN_DROPPED,
				.seat_serial=11},
		},1);
		check(aux_lv_window_dispatch_input(window)==0&&clicks[0]==before+2&&
			!lv_obj_has_state(first,LV_STATE_PRESSED),
			"an injected reset lets go of a secure window's held button without a click");
		check(aux_lv_window_set_secure_input(window,false)==0,"the window turns back");
		mock.fail_method="SetSecureInput",mock.fail_errno=ENOMEM,mock.fail_count=1;
		check(aux_lv_window_set_secure_input(window,true)<0&&errno==ENOMEM,"securing a window can fail");
		for(int value=1;value>=0;value--){
			window_fake_events(&mock,&(struct window_event){
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GAMEPAD,.flags=WINDOW_EVENT_SYNTHETIC,
				.input={.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,.input_type=EV_KEY,.input_code=BTN_SOUTH,
					.input_value=value,.seat_serial=11},
			},1);
			check(aux_lv_window_dispatch_input(window)==0&&clicks[0]==before+2,
				"a window that could not be secured refuses injected input all the same");
		}
		check(aux_lv_window_set_secure_input(window,true)==0&&(mock.info.flags&WINDOW_CREATE_SECURE_INPUT),
			"securing the window again tells the kernel");
		mock.fail_method="SetSecureInput",mock.fail_errno=ENOMEM,mock.fail_count=1;
		check(aux_lv_window_set_secure_input(window,false)<0,"turning a secure window back can fail");
		gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
		gamepad_event(window,EV_KEY,BTN_SOUTH,0,0,0,11);
		check(clicks[0]==before+3,"real input reaches a secure window");
		check(aux_lv_window_set_secure_input(window,false)==0&&!(mock.info.flags&WINDOW_CREATE_SECURE_INPUT),
			"the window turns back in the end");
	}
	lv_obj_t*keyboard_probe=lv_textarea_create(screen);
	lv_textarea_set_one_line(keyboard_probe,true);
	lv_textarea_set_text(keyboard_probe,"");
	lv_group_focus_obj(keyboard_probe);
	input_key(window,KEY_LEFTSHIFT,1);
	gamepad_event(window,EV_SYN,SYN_DROPPED,0,0,0,11);
	input_key(window,KEY_A,1);
	input_key(window,KEY_A,0);
	input_key(window,KEY_LEFTSHIFT,0);
	check(strcmp(lv_textarea_get_text(keyboard_probe),"A")==0,
		"a gamepad reset does not release an unrelated keyboard modifier");
	lv_obj_delete(keyboard_probe);
}

static void test_focus_visibility(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*list=lv_obj_create(screen);
	lv_obj_t*rows[8];
	int32_t bottom;
	lv_obj_set_pos(list,20,20);
	lv_obj_set_size(list,280,120);
	lv_obj_set_scroll_dir(list,LV_DIR_VER);
	for(unsigned index=0;index<8;index++){
		rows[index]=button(list,20,(int32_t)index*40,"Row",0);
		(void)rows[index];
	}
	lv_obj_update_layout(screen);
	lv_group_focus_obj(rows[0]);
	for(unsigned index=1;index<8;index++)press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==rows[7],
		"directional focus reaches a row below the visible list area");
	check(lv_obj_get_scroll_y(list)>0,
		"moving focus scrolls a list to keep the target visible");
	bottom=lv_obj_get_scroll_y(list);
	input_axis(window,REL_WHEEL,1);
	check(lv_obj_get_scroll_y(list)<bottom,
		"rotary input scrolls the list around the focused row");
	check(lv_group_get_focused(group)==rows[7],
		"rotary scrolling does not change the focused row");
	rotary(window,EV_REL,REL_DIAL,1);
	check(lv_obj_get_scroll_y(list)==bottom&&lv_group_get_focused(group)==rows[7],
		"positive dial motion scrolls the focused list down without changing focus");
	rotary(window,EV_REL,REL_DIAL,-1);
	check(lv_obj_get_scroll_y(list)<bottom&&lv_group_get_focused(group)==rows[7],
		"negative dial motion scrolls the focused list back up");
}

/* Renders the window and reads the pixel just inside the bottom edge of row. */
static bool ring_inside_bottom(aux_lv_window*window,lv_obj_t*row){
	lv_area_t area;
	uint32_t pixel,ring;
	int32_t x,y;
	lv_obj_get_coords(row,&area);
	x=(area.x1+area.x2)/2;
	y=area.y2-1;
	lv_refr_now(aux_lv_window_display(window));
	if(!mock.pixels||x<0||y<0||x>=TEST_WIDTH||y>=TEST_HEIGHT)
		return false;
	pixel=((const uint32_t*)mock.pixels)[(size_t)y*TEST_WIDTH+(size_t)x]&0xffffffU;
	ring=lv_color_to_u32(lv_obj_get_style_outline_color(row,LV_PART_MAIN))&0xffffffU;
	return pixel==ring;
}

/*
 * A full-width row's key focus ring sits inside it: outside, the list clips
 * it and the next row paints over its lower edge.
 */
static void test_material_row_ring(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*list,*drawer,*rows[3],*items[3];
	/* Rows earlier cases left on the screen would join the focus order. */
	lv_obj_clean(screen);
	aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_LIGHT);
	list=aux_m3_list(screen);
	lv_obj_set_size(list,TEST_WIDTH,TEST_HEIGHT);
	for(unsigned index=0;index<3;index++)
	{
		rows[index]=aux_m3_list_item(list,NULL,"Row",NULL);
		/* As in an app, the click handler makes the row a control. */
		lv_obj_add_event_cb(rows[index],clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)UINT32_MAX);
	}
	lv_obj_update_layout(screen);
	lv_group_focus_obj(rows[0]);
	press_key(window,KEY_TAB);
	check(lv_group_get_focused(group)==rows[1]&&lv_obj_has_state(rows[1],LV_STATE_FOCUS_KEY),
		"Tab moves key focus to the next list row");
	check(ring_inside_bottom(window,rows[1]),
		"a key-focused list row shows its ring where the next row cannot cover it");
	lv_obj_delete(list);
	drawer=aux_m3_nav_drawer(screen);
	lv_obj_set_size(drawer,TEST_WIDTH,TEST_HEIGHT);
	for(unsigned index=0;index<3;index++)
	{
		items[index]=aux_m3_nav_drawer_item(drawer,NULL,"Item");
		lv_obj_add_event_cb(items[index],clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)UINT32_MAX);
	}
	lv_obj_update_layout(screen);
	lv_group_focus_obj(items[0]);
	press_key(window,KEY_TAB);
	check(lv_group_get_focused(group)==items[1]&&lv_obj_has_state(items[1],LV_STATE_FOCUS_KEY),
		"Tab moves key focus to the next drawer row");
	check(ring_inside_bottom(window,items[1]),
		"a key-focused drawer row shows its ring inside its own bounds");
	lv_obj_delete(drawer);
}

/* Arrow focus into a table lands on a row, which the theme draws only for key focus. */
static void test_table_key_focus(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*above,*table;
	lv_obj_clean(screen);
	above=button(screen,20,10,"Above",0);
	table=lv_table_create(screen);
	lv_obj_set_pos(table,20,60);
	lv_table_set_row_count(table,3);
	lv_table_set_column_count(table,1);
	for(uint32_t row=0;row<3;row++)lv_table_set_cell_value(table,row,0,"Cell");
	lv_group_add_obj(group,table);
	lv_obj_update_layout(screen);
	lv_group_focus_obj(above);
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==table&&lv_obj_has_state(table,LV_STATE_FOCUS_KEY),
		"an arrow into a table marks the table as key focused");
	lv_obj_delete(table);
	lv_obj_delete(above);
}

/* A remote or a gamepad types with the keyboard a window draws for its field. */
static void test_field_keyboard(aux_lv_window*window,lv_group_t*group){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_t*above,*field,*keyboard,*below;
	unsigned before=clicks[1];
	lv_obj_clean(screen);
	above=button(screen,20,0,"Above",0);
	field=lv_textarea_create(screen);
	lv_obj_set_pos(field,20,45);
	lv_obj_set_width(field,280);
	lv_textarea_set_one_line(field,true);
	keyboard=lv_keyboard_create(screen);
	lv_keyboard_set_mode(keyboard,LV_KEYBOARD_MODE_NUMBER);
	lv_keyboard_set_textarea(keyboard,field);
	lv_obj_set_size(keyboard,280,90);
	lv_obj_align(keyboard,LV_ALIGN_TOP_LEFT,20,100);
	below=button(screen,20,195,"Below",1);
	lv_obj_update_layout(screen);
	lv_group_focus_obj(above);
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==field,"a field with a keyboard takes the focus before the keyboard");
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==keyboard&&lv_obj_has_state(keyboard,LV_STATE_FOCUS_KEY)&&
		lv_keyboard_get_selected_button(keyboard)==0,"down leads from the field to the first key");
	press_key(window,KEY_ENTER);
	press_key(window,KEY_RIGHT);
	press_key(window,KEY_ENTER);
	press_key(window,KEY_DOWN);
	gamepad_event(window,EV_KEY,BTN_SOUTH,1,0,0,11);
	gamepad_event(window,EV_KEY,BTN_SOUTH,0,0,0,11);
	check(!strcmp(lv_textarea_get_text(field),"125")&&lv_group_get_focused(group)==keyboard,
		"enter and a gamepad's button type the chosen key");
	gamepad_event(window,EV_KEY,BTN_DPAD_UP,1,0,0,11);
	gamepad_event(window,EV_KEY,BTN_DPAD_UP,0,0,0,11);
	check(lv_group_get_focused(group)==keyboard,"up stays among the keys while there is a row above");
	press_key(window,KEY_UP);
	check(lv_group_get_focused(group)==field,"up from the first row leads back to the field");
	press_key(window,KEY_UP);
	check(lv_group_get_focused(group)==above,"up leaves the field");
	press_key(window,KEY_DOWN);
	for(unsigned row=0;row<5;row++)press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==below,"down from the last row leaves the keyboard");
	check(!strcmp(lv_textarea_get_text(field),"125")&&clicks[1]==before,"moving about types and clicks nothing");
	lv_obj_delete(keyboard);
	lv_group_focus_obj(field);
	press_key(window,KEY_DOWN);
	check(lv_group_get_focused(group)==field,"a field without a keyboard keeps up and down");
	lv_obj_clean(screen);
}

int main(void){
	aux_lv_window*window;
	lv_group_t*group;
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=TEST_WIDTH,
		.height=TEST_HEIGHT,
		.title="ff-focus-buttons",
		.ops=&window_fake_ops,
		.ops_opaque=&mock,
		.event_observer=observe_gamepad,
	};

	window_fake_init(&mock,TEST_WIDTH,TEST_HEIGHT);
	check(aux_lv_init()==0,"LVGL initializes for focus navigation");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"the focus test window is created");
	if(!window){
		window_fake_fini(&mock);
		printf("ff-focus-buttons: %u passed, %u failed\n",checks-failures,failures);
		return 1;
	}
	group=lv_group_get_default();
	check(group!=NULL,"the window owns a focus group");
	if(group){
		test_gamepad_dpad_event(window,group);
		test_spatial_focus(window,group);
		test_rotary_focus(window,group);
		test_gamepad(window,group);
		test_activation(window,group);
		test_material_row_ring(window,group);
		test_table_key_focus(window,group);
		test_field_keyboard(window,group);
	}
	if(group)test_focus_visibility(window,group);
	aux_lv_window_destroy(window);
	window_fake_fini(&mock);
	printf("ff-focus-buttons: %u passed, %u failed\n",checks-failures,failures);
	return failures?1:0;
}
