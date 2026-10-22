/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<string.h>

/* Long enough for a changed accessibility tree to come due. */
#define WINDOW_TEST_SETTLE_MS 300

static window_fake window_mock;
static text_editor_test_backend window_backend;
static int window_result;

/* The host hands the editor every window event; the test window does as the host would. */
static void window_observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	(void)opaque,(void)window;
	window_result=editor_event(event,NULL);
}

static void window_key(aux_lv_window*window,uint16_t code){
	struct window_event events[2]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
	};
	window_fake_events(&window_mock,events,2);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(1);
	aux_lv_timer_handler();
}

static bool window_press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0;
}

/* The LVGL window over the mock backend: its buttons, typing, undo, and a save through the prompt. */
void text_editor_window_selftest(void){
	struct aux_lv_window_create options={
		.width=800,
		.height=600,
		.title="Text Editor",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
		.event_observer=window_observe,
	};
	static const char*const buttons[]={"New","Open","Save","Save As","Undo","Redo","Find","Replace","Document"};
	gui_text_editor*editor=editor_model();
	aux_lv_window*window;
	lv_obj_t*screen;
	bool named=true;
	text_editor_test_backend_reset(&window_backend);
	window_fake_init(&window_mock,800,600);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	text_editor_test_check(
		editor_ui_init(&text_editor_test_backend_ops,&window_backend,0)==0,
		"the editor window readies its document over the mock backend"
	);
	text_editor_test_check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	text_editor_test_check(window!=NULL,"open an editor window");
	if(!window){
		editor_ui_destroy();
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	editor_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	text_editor_test_check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1,
		"the first frame publishes the window");
	for(size_t index=0;index<sizeof(buttons)/sizeof(buttons[0]);index++)
		if(!window_fake_accessibility_find(&window_mock,buttons[index],WINDOW_ACCESSIBILITY_ROLE_BUTTON))named=false;
	text_editor_test_check(named,"each icon button is read by what it does");
	window_key(window,KEY_H);
	window_key(window,KEY_I);
	window_key(window,KEY_ENTER);
	text_editor_test_check(editor->document.length==3&&!memcmp(editor->document.text,"hi\n",3)&&
		gui_text_editor_modified(editor),"typing goes into the document, Enter too");
	editor_sync_now();
	text_editor_test_check(aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0&&window_press(window,"Undo")&&
		editor->document.length==2&&!memcmp(editor->document.text,"hi",2),
		"the undo button takes back the last edit");
	text_editor_test_check(window_press(window,"Save")&&editor->mode==GUI_TEXT_EDITOR_MODE_SAVE_AS&&
		window_fake_accessibility_find(&window_mock,"Cancel",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"saving a document without a path asks for one");
	window_key(window,KEY_A);
	window_key(window,KEY_ENTER);
	text_editor_test_check(window_backend.save_count==1&&!strcmp(window_backend.saved_path,"a")&&
		window_backend.saved_length==2&&!memcmp(window_backend.saved_data,"hi",2)&&
		editor->mode==GUI_TEXT_EDITOR_MODE_EDIT&&!gui_text_editor_modified(editor),
		"the prompt's path is where the document is saved");
	window_key(window,KEY_LEFTCTRL);
	{
		struct window_event events[2]={
			{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
				.input={.input_type=EV_KEY,.input_code=KEY_LEFTCTRL,.input_value=1}},
			{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
				.input={.input_type=EV_KEY,.input_code=KEY_Q,.input_value=1}},
		};
		window_fake_events(&window_mock,events,2);
		(void)aux_lv_window_dispatch_input(window);
	}
	text_editor_test_check(window_result==AUX_LV_APP_EVENT_QUIT,"control and Q quit a saved document");
	editor_ui_destroy();
	aux_lv_window_destroy(window);
	text_editor_test_check(window_mock.closes==1,"the window closes once");
	window_fake_fini(&window_mock);
}
