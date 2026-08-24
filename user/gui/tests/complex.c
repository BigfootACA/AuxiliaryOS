/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/gui.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static uint8_t complex_pixels[320*200*4];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

typedef struct virtual_source virtual_source;

struct virtual_source{
	size_t calls;
	size_t last;
};

static int virtual_item(size_t index,gui_list_item*item,void*opaque){
	virtual_source*source=opaque;
	source->calls++,source->last=index;
	*item=(gui_list_item){
		.label=index&1?"Odd":"Even",
		.label_length=index&1?3:4,
		.value=index,
	};
	return 0;
}

static void test_virtual_list(void){
	virtual_source source={0};
	gui_canvas canvas;
	gui_theme theme;
	gui_list list;
	gui_input_event event={.type=GUI_INPUT_KEY,.key=KEY_DOWN,.pressed=true};
	size_t first=0,last=0;
	check(gui_list_init_virtual(&list,1000000,20,virtual_item,&source)==0&&source.calls==0,
		"virtual list initialization does not fetch its model");
	check(gui_list_set_viewport(&list,120,40)==0&&
		gui_scroll_to(&list.scroll,0,500000ULL*20)==0&&
		gui_list_visible_range(&list,&first,&last)==0&&first==500000&&last==500002,
		"virtual list reports an exact half-open visible range");
	memset(complex_pixels,0,sizeof(complex_pixels));
	gui_canvas_init(&canvas,complex_pixels,sizeof(complex_pixels),320,200,320*4,GUI_PIXEL_ARGB8888);
	gui_theme_default(&theme);
	source.calls=0;
	check(gui_list_draw(&canvas,&list,&(gui_rect){0,0,120,40},gui_font_builtin(),&theme)==0&&
		source.calls==2&&source.last==500001,
		"virtual list rendering fetches only visible rows");
	gui_canvas_set_clip(&canvas,&(gui_rect){0,0,120,20});
	source.calls=0;
	check(gui_list_draw(&canvas,&list,&(gui_rect){0,0,120,1000000},gui_font_builtin(),&theme)==0&&
		source.calls==1,"virtual list traversal is bounded by the effective canvas clip");
	gui_canvas_set_clip(&canvas,NULL);
	check(gui_list_handle_event(&list,&(gui_rect){0,0,120,40},&event)==1&&
		list.selected==0,"list keyboard navigation selects the first available row");
	event=(gui_input_event){.type=GUI_INPUT_SCROLL,.delta_y=20};
	check(gui_list_handle_event(&list,&(gui_rect){0,0,120,40},&event)==1&&
		list.scroll.offset_y==20,"list wheel input advances the shared scroll model");
}

static void test_scrollbar_input(void){
	gui_canvas canvas;
	gui_theme theme;
	gui_scroll_view view;
	gui_scrollbar_state state;
	gui_rect track={2,0,8,100},clip={0,0,12,80},saved;
	gui_input_event event={
		.type=GUI_INPUT_POINTER_DOWN,.position={5,95},.primary=true,
	};
	gui_scroll_init(&view);
	gui_scrollbar_state_init(&state);
	gui_scroll_set_extents(&view,20,1000,20,100);
	check(gui_scrollbar_handle_event(&view,&state,GUI_SCROLL_VERTICAL,&track,&event)==1&&
		state.dragging&&view.offset_y>700,
		"scrollbar track press starts a bounded jump drag");
	event.type=GUI_INPUT_POINTER_UP,event.position.y=99;
	check(gui_scrollbar_handle_event(&view,&state,GUI_SCROLL_VERTICAL,&track,&event)==1&&
		!state.dragging&&view.offset_y==900,
		"scrollbar release reaches the final vertical offset");
	event=(gui_input_event){.type=GUI_INPUT_TOUCH_DOWN,.position={5,20},.touch_slot=7};
	check(gui_scrollbar_handle_event(&view,&state,GUI_SCROLL_VERTICAL,&track,&event)==1&&
		state.touch_active,"scrollbar captures one touch slot");
	event=(gui_input_event){.type=GUI_INPUT_TOUCH_CANCEL,.touch_slot=8};
	check(gui_scrollbar_handle_event(&view,&state,GUI_SCROLL_VERTICAL,&track,&event)==0&&
		state.touch_active,"unrelated touch cancellation is ignored");
	event.touch_slot=7;
	check(gui_scrollbar_handle_event(&view,&state,GUI_SCROLL_VERTICAL,&track,&event)==1&&
		!state.touch_active&&!state.dragging,"matching touch cancellation releases the drag");
	memset(complex_pixels,0,sizeof(complex_pixels));
	gui_canvas_init(&canvas,complex_pixels,sizeof(complex_pixels),320,200,320*4,GUI_PIXEL_ARGB8888);
	gui_theme_default(&theme);
	gui_canvas_set_clip(&canvas,&clip);
	check(gui_scrollbar_draw(&canvas,&view,GUI_SCROLL_VERTICAL,&track,&theme,&state)==0&&
		canvas.damage_valid,"scrollbar renderer draws its track and thumb");
	gui_canvas_get_clip(&canvas,&saved);
	check(!memcmp(&saved,&clip,sizeof(saved)),"scrollbar renderer restores the caller clip");
}

typedef struct menu_result menu_result;

struct menu_result{
	unsigned calls;
	size_t index;
	gui_menu_close_reason reason;
};

static void menu_action(
	gui_menu*menu,size_t index,const gui_menu_item*item,
	gui_menu_close_reason reason,void*opaque
){
	menu_result*result=opaque;
	(void)menu;
	if(reason==GUI_MENU_ACTIVATED&&item)result->index=index;
	else result->index=GUI_MENU_NO_INDEX;
	result->calls++,result->reason=reason;
}

static void test_menu(void){
	static const gui_menu_item items[]={
		{.label="Open",.label_length=4},
		{.label="Unavailable",.label_length=11,.flags=GUI_MENU_ITEM_DISABLED},
		{.flags=GUI_MENU_ITEM_SEPARATOR},
		{.label="Save",.label_length=4,.detail="Ctrl+S",.detail_length=6,.flags=GUI_MENU_ITEM_CHECKED},
		{.label="Close",.label_length=5},
	};
	gui_canvas canvas;
	gui_theme theme;
	gui_menu menu;
	menu_result result={0};
	gui_rect bounds={0,0,128,80},anchor={120,70,8,8},clip={4,4,100,60},saved;
	gui_input_event event={.type=GUI_INPUT_KEY,.key=KEY_DOWN,.pressed=true};
	gui_theme_default(&theme);
	check(gui_menu_init(&menu,items,sizeof(items)/sizeof(items[0]),20)==0,
		"popup menu initializes caller-owned items");
	menu.action=menu_action,menu.opaque=&result;
	check(gui_menu_open(&menu,&anchor,&bounds,NULL,&theme)==0&&menu.open&&
		menu.frame.x>=bounds.x&&menu.frame.y>=bounds.y&&
		(uint64_t)menu.frame.x+menu.frame.width<=(uint64_t)bounds.x+bounds.width&&
		(uint64_t)menu.frame.y+menu.frame.height<=(uint64_t)bounds.y+bounds.height&&
		menu.list.selected==0,"popup menu flips and clamps around its anchor");
	check(gui_menu_handle_event(&menu,&event)==1&&menu.list.selected==3,
		"menu keyboard navigation skips unavailable rows");
	event.key=KEY_ENTER;
	check(gui_menu_handle_event(&menu,&event)==1&&!menu.open&&result.calls==1&&
		result.reason==GUI_MENU_ACTIVATED&&result.index==3,
		"menu activation closes before invoking its callback");
	gui_menu_open(&menu,&anchor,&bounds,NULL,&theme);
	event=(gui_input_event){.type=GUI_INPUT_POINTER_DOWN,.position={0,0},.primary=true};
	check(gui_menu_handle_event(&menu,&event)==1&&!menu.open&&result.calls==2&&
		result.reason==GUI_MENU_DISMISSED,"outside pointer press dismisses an open menu");
	gui_menu_open(&menu,&anchor,&bounds,NULL,&theme);
	memset(complex_pixels,0,sizeof(complex_pixels));
	gui_canvas_init(&canvas,complex_pixels,sizeof(complex_pixels),320,200,320*4,GUI_PIXEL_ARGB8888);
	gui_canvas_set_clip(&canvas,&clip);
	check(gui_menu_draw(&canvas,&menu,NULL,&theme)==0&&canvas.damage_valid,
		"popup menu draws through the clipped list renderer");
	gui_canvas_get_clip(&canvas,&saved);
	check(!memcmp(&saved,&clip,sizeof(saved)),"popup menu drawing restores the caller clip");
	event=(gui_input_event){.type=GUI_INPUT_TOUCH_DOWN,
		.position={menu.frame.x+4,menu.frame.y+4},.touch_slot=12};
	check(gui_menu_handle_event(&menu,&event)==1&&menu.touch_active,
		"menu captures a touch contact on an available row");
	event=(gui_input_event){.type=GUI_INPUT_TOUCH_CANCEL,.touch_slot=11};
	check(gui_menu_handle_event(&menu,&event)==0&&menu.touch_active,
		"menu ignores cancellation from another touch slot");
	event.touch_slot=12;
	check(gui_menu_handle_event(&menu,&event)==1&&!menu.touch_active,
		"menu releases the matching cancelled touch contact");
	{
		gui_menu empty;
		check(gui_menu_init(&empty,NULL,0,20)==0&&
			gui_menu_open(&empty,&anchor,&bounds,NULL,&theme)==0&&!empty.open,
			"empty popup menu remains closed without manufacturing an item");
	}
	{
		virtual_source source={0};
		gui_menu virtual_menu;
		check(gui_menu_init_virtual(&virtual_menu,1000000,20,virtual_item,&source)==0&&
			gui_menu_open(&virtual_menu,&anchor,&bounds,NULL,&theme)==0&&source.calls==1,
			"virtual popup sizing does not scan its complete data source");
	}
}

typedef struct dialog_result_state dialog_result_state;

struct dialog_result_state{
	unsigned calls;
	gui_dialog_result result;
	size_t index;
};

static void dialog_callback(
	gui_dialog*dialog,gui_dialog_result result,size_t index,
	const gui_dialog_button*button,void*opaque
){
	dialog_result_state*state=opaque;
	(void)dialog;
	(void)button;
	state->calls++,state->result=result,state->index=index;
}

static void test_dialog(void){
	static const gui_dialog_button buttons[]={
		{.label="Delete",.label_length=6,.flags=GUI_DIALOG_BUTTON_DEFAULT|GUI_DIALOG_BUTTON_DESTRUCTIVE},
		{.label="Disabled",.label_length=8,.flags=GUI_DIALOG_BUTTON_DISABLED},
		{.label="Cancel",.label_length=6,.flags=GUI_DIALOG_BUTTON_CANCEL},
	};
	gui_canvas canvas;
	gui_theme theme;
	gui_dialog dialog;
	dialog_result_state result={0};
	gui_rect bounds={20,10,260,160},clip={8,8,280,180},saved,button;
	gui_color pixel;
	gui_input_event event={.type=GUI_INPUT_KEY,.key=KEY_TAB,.pressed=true};
	gui_theme_default(&theme);
	check(gui_dialog_init(&dialog,"Remove file",11,"This action cannot be undone.",27,
		buttons,sizeof(buttons)/sizeof(buttons[0]))==0,"modal dialog initializes bounded content");
	dialog.callback=dialog_callback,dialog.opaque=&result;
	check(gui_dialog_open(&dialog,&bounds,NULL,&theme)==0&&dialog.open&&dialog.focused==0&&
		dialog.frame.x>=bounds.x&&dialog.frame.y>=bounds.y,
		"modal dialog centers in its parent and focuses the default action");
	check(gui_dialog_handle_event(&dialog,&event)==1&&dialog.focused==2,
		"dialog focus traversal skips disabled actions");
	event.modifiers=GUI_INPUT_MOD_SHIFT;
	check(gui_dialog_handle_event(&dialog,&event)==1&&dialog.focused==0,
		"shift-tab reverses dialog focus traversal");
	event=(gui_input_event){.type=GUI_INPUT_KEY,.key=KEY_ESC,.pressed=true};
	check(gui_dialog_handle_event(&dialog,&event)==1&&!dialog.open&&result.calls==1&&
		result.result==GUI_DIALOG_CANCELLED&&result.index==2,
		"escape activates the available cancel action");
	check(gui_dialog_activate(&dialog,0)==0&&result.calls==1,
		"closed dialog cannot activate a stale action");
	gui_dialog_open(&dialog,&bounds,NULL,&theme);
	check(gui_dialog_button_frame(&dialog,0,&button)==0&&!gui_rect_empty(&button),
		"dialog exposes stable action hit-test geometry");
	event=(gui_input_event){.type=GUI_INPUT_POINTER_DOWN,
		.position={button.x+(int32_t)button.width/2,button.y+(int32_t)button.height/2},.primary=true};
	check(gui_dialog_handle_event(&dialog,&event)==1&&dialog.pointer_pressed,
		"dialog captures a primary button press");
	event.type=GUI_INPUT_POINTER_UP;
	check(gui_dialog_handle_event(&dialog,&event)==1&&!dialog.open&&result.calls==2&&
		result.result==GUI_DIALOG_ACCEPTED&&result.index==0,
		"dialog pointer release activates the pressed action");
	gui_dialog_open(&dialog,&bounds,NULL,&theme);
	memset(complex_pixels,0,sizeof(complex_pixels));
	gui_canvas_init(&canvas,complex_pixels,sizeof(complex_pixels),320,200,320*4,GUI_PIXEL_ARGB8888);
	gui_canvas_set_clip(&canvas,&clip);
	check(gui_dialog_draw(&canvas,&dialog,NULL,&theme)==0&&canvas.damage_valid,
		"modal dialog draws its overlay, content, and focus ring");
	gui_canvas_get_clip(&canvas,&saved);
	check(!memcmp(&saved,&clip,sizeof(saved)),"modal dialog drawing restores the caller clip");
	check(gui_canvas_get_pixel(&canvas,9,9,&pixel)==0&&pixel.alpha==0,
		"modal overlay stays inside the supplied parent bounds");
	check(gui_dialog_layout(&dialog,&(gui_rect){2,2,12,8},NULL,&theme)==0&&
		dialog.frame.width<=12&&dialog.frame.height<=8&&
		gui_dialog_draw(&canvas,&dialog,NULL,&theme)==0,
		"dialog remains clipped and drawable in an extremely small parent");
}

unsigned gui_complex_selftest(void){
	test_virtual_list();
	test_scrollbar_input();
	test_menu();
	test_dialog();
	return failures;
}
