/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<string.h>

/* Long enough for a changed accessibility tree to come due. */
#define WINDOW_TEST_SETTLE_MS 300

static window_fake window_mock;
static text_editor_test_backend window_backend;
static int window_result;
static uint64_t window_menu_node;
static int32_t window_menu_x,window_menu_y;

static bool window_pointer_at(aux_lv_window*window,int32_t x,int32_t y);
static bool window_pointer_click(aux_lv_window*window,lv_obj_t*object);
static lv_obj_t*window_child_named(lv_obj_t*parent,const char*name);

static bool window_dialog_set_text(const char*text){
	lv_obj_t*input;
	if(!editor_dialog_display())return false;
	input=lv_group_get_focused(lv_group_get_default());
	if(!input||!lv_obj_has_class(input,&lv_textarea_class))return false;
	lv_textarea_set_text(input,text?:"");
	return true;
}

/* The host hands the editor every window event; the test window does as the host would. */
static void window_observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	(void)opaque,(void)window;
	window_result=editor_event(event,NULL);
}

static void window_key(aux_lv_window*window,uint16_t code){
	if(!window)return;
	struct window_event events[2]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
	};
	window_fake_events(&window_mock,events,2);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(1);
	aux_lv_timer_handler();
}

static void window_ctrl_shift_key(aux_lv_window*window,uint16_t code){
	if(!window)return;
	struct window_event events[6]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTCTRL,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTSHIFT,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTSHIFT,.input_value=0}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.window_id=aux_lv_window_id(window),
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTCTRL,.input_value=0}},
	};
	window_fake_events(&window_mock,events,6);
	(void)aux_lv_window_dispatch_input(window);
	aux_lv_tick(1);
	aux_lv_timer_handler();
}

static bool window_keyboard_focus_in(aux_lv_window*window){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN,
		.window_id=aux_lv_window_id(window),
	};
	window_fake_events(&window_mock,&event,1);
	return aux_lv_window_dispatch_input(window)==0;
}

static bool window_press(aux_lv_window*window,const char*name){
	if(!strcmp(name,"Menu"))
		return window_pointer_at(window,window_menu_x,window_menu_y);
	if(editor_dialog_display()){
		lv_display_t*display=editor_dialog_display();
		aux_lv_window*target=aux_lv_window_for_display(display);
		(void)aux_lv_window_poll(target,WINDOW_TEST_SETTLE_MS);
		lv_obj_t*item=window_child_named(lv_display_get_screen_active(display),name);
		return item&&window_pointer_click(target,item);
	}
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	aux_lv_window*target=window;
	uint64_t id=!strcmp(name,"Menu")?window_menu_node:node?node->id:0;
	if(!id)return false;
	window_fake_accessibility_action(&window_mock,id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(target)==0&&aux_lv_window_poll(target,WINDOW_TEST_SETTLE_MS)==0;
}

static bool window_replace_action(
	aux_lv_window*window,const char*find,const char*replacement,const char*action
){
	return window_press(window,"Replace")&&window_dialog_set_text(find)&&
		window_press(window,"Next")&&window_dialog_set_text(replacement)&&
		window_press(window,action);
}

static bool window_pointer_at(aux_lv_window*window,int32_t x,int32_t y){
	if(!window)return false;
	struct window_event press={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.window_id=aux_lv_window_id(window),
		.input={.local_x=x,.local_y=y,.global_x=x,.global_y=y,.input_code=BTN_LEFT,.input_value=1},
	},release={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.window_id=aux_lv_window_id(window),
		.input={.local_x=x,.local_y=y,.global_x=x,.global_y=y,.input_code=BTN_LEFT,.input_value=0},
	};
	gui_window_client_deliver(aux_lv_window_client(window),&press,1);
	if(aux_lv_window_dispatch_input(window)<0)return false;
	gui_window_client_deliver(aux_lv_window_client(window),&release,1);
	if(aux_lv_window_dispatch_input(window)<0)return false;
	aux_lv_timer_handler();
	return aux_lv_window_poll(editor_window(),WINDOW_TEST_SETTLE_MS)==0;
}

static bool window_pointer_click(aux_lv_window*window,lv_obj_t*object){
	lv_area_t area;
	if(!object)return false;
	lv_obj_get_coords(object,&area);
	return window_pointer_at(window,(area.x1+area.x2)/2,(area.y1+area.y2)/2);
}

static lv_obj_t*window_child_named_recursive(lv_obj_t*parent,const char*name,unsigned depth){
	if(!parent||depth>16U)return NULL;
	for(size_t i=0;i<lv_obj_get_child_count(parent);i++){
		lv_obj_t*child=lv_obj_get_child(parent,(int32_t)i);
		lv_obj_t*label=lv_obj_get_child_count(child)?lv_obj_get_child(child,0):NULL;
		if(label&&lv_obj_has_class(label,&lv_label_class)&&
			lv_label_get_text(label)&&!strcmp(lv_label_get_text(label),name))
			return child;
		lv_obj_t*found=window_child_named_recursive(child,name,depth+1U);
		if(found)return found;
	}
	return NULL;
}

static lv_obj_t*window_child_named(lv_obj_t*parent,const char*name){
	return window_child_named_recursive(parent,name,0U);
}

static bool window_menu_pointer_action(const char*name){
	lv_display_t*display=editor_menu_display();
	lv_obj_t*item;
	aux_lv_window*menu_window;
	if(!display)return false;
	item=window_child_named(lv_display_get_screen_active(display),name);
	menu_window=item?aux_lv_window_for_display(lv_obj_get_display(item)):NULL;
	if(!item||!menu_window)return false;
	/* The menu is taller than a small display, and scrolls there. */
	lv_obj_scroll_to_view_recursive(item,LV_ANIM_OFF);
	return window_pointer_click(menu_window,item);
}

/* The LVGL window over the mock backend: its buttons, typing, undo, and a save through the prompt. */
void text_editor_window_selftest(void){
	struct aux_lv_window_create options={
		.width=1024,
		.height=768,
		.title="Text Editor",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
		.event_observer=window_observe,
	};
	static const char*const buttons[]={"New","Open","Save","Save As","Undo","Redo","Find","Replace","Document","Menu"};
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
	const struct window_accessibility_node*menu_node=window_fake_accessibility_find(
		&window_mock,"Menu",WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	window_menu_node=menu_node?menu_node->id:0;
	if(menu_node){
		window_menu_x=(int32_t)(menu_node->x+menu_node->width/2);
		window_menu_y=(int32_t)(menu_node->y+menu_node->height/2);
	}
	{
		lv_obj_t*menu=editor_menu_button();
		lv_obj_t*document=lv_group_get_focused(lv_group_get_default());
		(void)gui_text_edit_insert(&editor->document,"hi",2);
		gui_text_edit_set_selection(&editor->document,0,2);
		editor_sync_now();
		char unchanged_text[4]={0};
		size_t unchanged_length;
		size_t length=editor->document.length;
		bool reached=false;
		text_editor_test_check(document!=NULL,"document widget has initial group focus");
		text_editor_test_check(window_keyboard_focus_in(window)&&editor->focused&&
			lv_group_get_focused(lv_group_get_default())==document,
			"KEYBOARD_FOCUS_IN focuses the document");
		gui_text_edit_set_selection(&editor->document,2,2);
		window_ctrl_shift_key(window,KEY_I);
		text_editor_test_check(editor->document.length==3&&
			!memcmp(editor->document.text,"hi\t",3),
			"Ctrl+Shift+I inserts one tab at the focused document cursor");
		length=editor->document.length;
		for(unsigned attempt=0;menu&&attempt<16U;attempt++){
			if(lv_group_get_focused(lv_group_get_default())==menu){reached=true;break;}
			window_key(window,KEY_TAB);
		}
		if(menu&&lv_group_get_focused(lv_group_get_default())==menu)reached=true;
		text_editor_test_check(reached,"Tab reaches Menu from the focused document");
		text_editor_test_check(editor->document.length==length,
			"Tab navigation does not edit the document");
		unchanged_length=editor->document.length;
		memcpy(unchanged_text,editor->document.text,unchanged_length);
		window_ctrl_shift_key(window,KEY_I);
		text_editor_test_check(editor->document.length==unchanged_length&&
			!memcmp(editor->document.text,unchanged_text,unchanged_length),
			"Ctrl+Shift+I does not edit the document outside document focus");
		window_key(window,KEY_ENTER);
		text_editor_test_check(editor_menu_display()!=NULL,
			"Enter opens Menu from keyboard focus");
		text_editor_test_check(editor->document.length==length,
			"Enter opening Menu does not edit the document");
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,"hi",2);
		gui_text_edit_set_selection(&editor->document,0,2);
		editor_sync_now();
		length=editor->document.length;
		text_editor_test_check(window_menu_pointer_action("Copy selected"),
			"Copy is selectable after keyboard Menu activation");
		text_editor_test_check(!editor_menu_display(),"keyboard-opened Menu closes after Copy");
		text_editor_test_check(window_backend.clipboard_sets==1&&
			window_backend.clipboard_length==2&&!memcmp(window_backend.clipboard_data,"hi",2),
			"keyboard-opened Menu Copy copies the selection");
		text_editor_test_check(lv_group_get_focused(lv_group_get_default())==document,
			"closing keyboard-opened Menu restores document focus after Copy");
		if(lv_group_get_focused(lv_group_get_default())!=document)
			lv_group_focus_obj(document);
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,"hi",2);
		gui_text_edit_set_selection(&editor->document,0,2);
		editor_sync_now();
		length=editor->document.length;
		reached=false;
		for(unsigned attempt=0;menu&&attempt<16U;attempt++){
			if(lv_group_get_focused(lv_group_get_default())==menu){reached=true;break;}
			window_key(window,KEY_TAB);
		}
		if(menu&&lv_group_get_focused(lv_group_get_default())==menu)reached=true;
		text_editor_test_check(reached,"Tab reaches Menu before Space activation");
		text_editor_test_check(editor->document.length==length,
			"Tab navigation before Space does not edit the document");
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,"hi",2);
		gui_text_edit_set_selection(&editor->document,0,2);
		editor_sync_now();
		length=editor->document.length;
		window_key(window,KEY_SPACE);
		text_editor_test_check(editor_menu_display()!=NULL,"Space activates Menu");
		text_editor_test_check(editor->document.length==length,
			"Space activation does not edit the document");
		text_editor_test_check(window_menu_pointer_action("Paste"),
			"Paste is selectable after keyboard Menu activation");
		text_editor_test_check(!editor_menu_display(),"keyboard-opened Menu closes after Paste");
		text_editor_test_check(window_backend.clipboard_gets==1,
			"keyboard-opened Menu Paste reads the clipboard");
		text_editor_test_check(editor->document.length==length&&
			!memcmp(editor->document.text,"hi",2),
			"keyboard-opened Menu Paste restores the selected text");
		text_editor_test_check(lv_group_get_focused(lv_group_get_default())==document,
			"closing keyboard-opened Menu restores document focus after Paste");
		(void)gui_text_editor_new_document(editor);
		lv_group_focus_obj(document);
		editor_sync_now();
	}
	window_key(window,KEY_H);
	window_key(window,KEY_I);
	window_key(window,KEY_ENTER);
	text_editor_test_check(editor->document.length==3&&!memcmp(editor->document.text,"hi\n",3)&&
		gui_text_editor_modified(editor),"typing goes into the document, Enter too");
	editor_sync_now();
	text_editor_test_check(aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0&&window_press(window,"Undo")&&
		editor->document.length==2&&!memcmp(editor->document.text,"hi",2),
		"the undo button takes back the last edit");
	gui_text_edit_set_selection(&editor->document,0,2);
	text_editor_test_check(menu_node&&window_pointer_at(window,window_menu_x,window_menu_y)&&
		editor_menu_display()!=NULL,"a real pointer opens the menu button");
	{
		lv_display_t*display=editor_menu_display();
		lv_obj_t*copy=display?window_child_named(
			lv_display_get_screen_active(display),"Copy selected"
		):NULL;
		lv_obj_t*cut=display?window_child_named(
			lv_display_get_screen_active(display),"Cut selected"
		):NULL;
		text_editor_test_check(copy&&cut,
			"the menu exposes the reference copy and cut labels");
		text_editor_test_check(copy&&window_menu_pointer_action("Copy selected"),
			"the menu item is opened by a real pointer press");
		aux_lv_timer_handler();
		text_editor_test_check(window_backend.clipboard_sets==2&&
			window_backend.clipboard_length==2&&!memcmp(window_backend.clipboard_data,"hi",2),
			"Copy selected copies the active selection");
	}
	{
		text_editor_test_check(window_press(window,"Menu"),"reopen the menu after copying");
		lv_display_t*display=editor_menu_display();
		lv_obj_t*cut=display?window_child_named(
			lv_display_get_screen_active(display),"Cut selected"
		):NULL;
		text_editor_test_check(cut&&window_backend.clipboard_sets==2,
			"the menu exposes the reference cut label");
		text_editor_test_check(cut&&window_menu_pointer_action("Cut selected"),
			"the cut item is opened by a real pointer press");
		aux_lv_timer_handler();
	}
	text_editor_test_check(editor->document.length==0&&
		window_backend.clipboard_sets==3&&
		window_backend.clipboard_length==2&&!memcmp(window_backend.clipboard_data,"hi",2),
		"Cut selected cuts the active selection into the clipboard");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Close"),"the menu exposes a close action");
	text_editor_test_check(editor->document.length==0&&
		window_backend.clipboard_sets==3,"closing the menu does not dispatch an action");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Save as")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_SAVE_AS,
		"the save-as menu action opens its prompt after closing the menu");
	text_editor_test_check(!editor_menu_display()&&editor_dialog_display()!=NULL,
		"the prompt does not overlap the closed menu");
	text_editor_test_check(window_press(window,"Cancel")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_EDIT,
		"the save-as prompt can be cancelled");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Search")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_FIND,
		"the search menu action opens its prompt");
	text_editor_test_check(window_press(window,"Cancel"),
		"the search prompt can be cancelled");
	{
		static const char replacement_document[]="one one";
		char*overlong=malloc(GUI_TEXT_EDITOR_DOCUMENT_MAX+2U);
		bool overlong_ready=overlong!=NULL;
		if(overlong_ready){
			memset(overlong,'x',GUI_TEXT_EDITOR_DOCUMENT_MAX+1U);
			overlong[GUI_TEXT_EDITOR_DOCUMENT_MAX+1U]=0;
		}
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,replacement_document,sizeof(replacement_document)-1U);
		editor_sync_now();
		text_editor_test_check(window_replace_action(window,"one","two","Replace all")&&
			editor->document.length==7U&&!memcmp(editor->document.text,"two two",7),
			"Replace all uses the replacement entered in its input dialog");
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,replacement_document,sizeof(replacement_document)-1U);
		editor_sync_now();
		text_editor_test_check(window_replace_action(window,"one","two","Replace")&&
			editor->document.length==7U&&!memcmp(editor->document.text,"two one",7),
			"Replace stores the replacement before the Replace all dialog");
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,replacement_document,sizeof(replacement_document)-1U);
		editor_sync_now();
		text_editor_test_check(window_replace_action(window,"one","","Replace all")&&
			editor->document.length==1U&&editor->document.text[0]==' ',
			"Replace all accepts an empty replacement entered in its input dialog");
		(void)gui_text_editor_new_document(editor);
		(void)gui_text_editor_insert(editor,replacement_document,sizeof(replacement_document)-1U);
		editor_sync_now();
		text_editor_test_check(overlong_ready&&
			window_replace_action(window,"one",overlong,"Replace all")&&
			editor->document.length==sizeof(replacement_document)-1U&&
			!memcmp(editor->document.text,replacement_document,sizeof(replacement_document)-1U),
			"an overlong Replace all input leaves the document unchanged");
		free(overlong);
	}
	struct window_event quit_events[]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTCTRL,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=KEY_Q,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=KEY_Q,.input_value=0}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=KEY_LEFTCTRL,.input_value=0}},
	};
	window_fake_events(&window_mock,quit_events,sizeof(quit_events)/sizeof(quit_events[0]));
	(void)aux_lv_window_dispatch_input(window);
	(void)aux_lv_window_poll(window,0);
	text_editor_test_check(gui_text_editor_modified(editor)&&
		editor->pending==GUI_TEXT_EDITOR_PENDING_QUIT,
		"Ctrl+Q requests quit confirmation for dirty text");
	text_editor_test_check(window_press(window,"Cancel")&&
		editor->pending==GUI_TEXT_EDITOR_PENDING_NONE,
		"dirty quit confirmation can be cancelled");
	gui_text_edit_set_selection(&editor->document,0,editor->document.length);
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Paste")&&window_backend.clipboard_gets==2&&
		editor->document.length==2&&!memcmp(editor->document.text,"hi",2),
		"Paste restores the clipboard through the menu");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("New file")&&
		editor->pending==GUI_TEXT_EDITOR_PENDING_NEW&&
		editor_dialog_display()!=NULL,"New file asks before discarding changes");
	text_editor_test_check(window_press(window,"Cancel")&&
		editor->pending==GUI_TEXT_EDITOR_PENDING_NONE,
		"new-file confirmation can be cancelled");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Open file")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_OPEN&&editor_dialog_display()!=NULL,
		"Open file opens its prompt through the menu");
	text_editor_test_check(window_press(window,"Cancel")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_EDIT,"the open prompt can be cancelled");
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Save")&&
		editor->mode==GUI_TEXT_EDITOR_MODE_SAVE_AS&&editor_dialog_display()!=NULL,
		"Save asks for a path for an untitled document");
	window_key(window,KEY_A);
	window_key(window,KEY_ENTER);
	(void)aux_lv_window_poll(window,0);
	text_editor_test_check(window_backend.save_count==1&&
		!strcmp(window_backend.saved_path,"a")&&window_backend.saved_length==2&&
		!memcmp(window_backend.saved_data,"hi",2)&&
		editor->mode==GUI_TEXT_EDITOR_MODE_EDIT&&!gui_text_editor_modified(editor),
		"the save prompt writes the document to its chosen path");
	window_backend.save_error=EIO;
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Save")&&window_backend.save_count==2&&
		editor->status_code==EIO&&strstr(editor->status,"save failed")&&
		!editor_menu_display(),"a failed menu save leaves its error visible");
	window_backend.save_error=0;
	window_backend.load_error=ENOENT;
	text_editor_test_check(window_press(window,"Menu")&&
		window_menu_pointer_action("Open file")&&editor_dialog_display()!=NULL,
		"open the menu prompt for a failing load");
	window_key(window,KEY_ENTER);
	(void)aux_lv_window_poll(window,0);
	text_editor_test_check(window_backend.load_count==1&&editor->status_code==ENOENT&&
		strstr(editor->status,"open failed")&&editor->mode==GUI_TEXT_EDITOR_MODE_EDIT&&
		!editor_dialog_display()&&editor->document.length==2&&
		!memcmp(editor->document.text,"hi",2),
		"a failed menu open preserves the document and exposes its error");
	{
		window_fake_events(&window_mock,quit_events,
			sizeof(quit_events)/sizeof(quit_events[0]));
		(void)aux_lv_window_dispatch_input(window);
		text_editor_test_check(!gui_text_editor_modified(editor)&&
			window_result==AUX_LV_APP_EVENT_QUIT,
			"Ctrl+Q closes a saved document");
	}
	editor_ui_destroy();
	text_editor_test_check(!editor_model()->document.text,
		"editor teardown releases the document");
	aux_lv_window_destroy(window);
	text_editor_test_check(!window_mock.live_windows,"the editor window closes");
	window_fake_fini(&window_mock);
}
