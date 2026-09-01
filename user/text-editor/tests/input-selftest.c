/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<string.h>

static text_editor_test_backend backend;
static gui_text_editor editor;
static uint8_t pixels[640*400*4];

static struct window_event input_event(
	uint32_t type,int64_t x,int64_t y,uint16_t code,int32_t value
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=1,
		.input={
			.local_x=x,
			.local_y=y,
			.input_type=type==WINDOW_EVENT_KEYBOARD_KEY||
				type==WINDOW_EVENT_POINTER_BUTTON?EV_KEY:
				type==WINDOW_EVENT_POINTER_AXIS?EV_REL:EV_ABS,
			.input_code=code,
			.input_value=value,
		},
	};
}

static int editor_event(struct window_event*event){
	return gui_text_editor_handle_window_event(
		&editor,event,640,400,gui_font_builtin()
	);
}

static int editor_key(uint16_t code,int32_t value){
	struct window_event event=input_event(
		WINDOW_EVENT_KEYBOARD_KEY,0,0,code,value
	);
	return editor_event(&event);
}

static int editor_touch(const gui_rect*frame,uint32_t slot){
	struct window_event event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,
		(int64_t)frame->x+frame->width/2U,
		(int64_t)frame->y+frame->height/2U,BTN_TOUCH,1
	);
	int result;
	event.input.slot=slot;
	result=editor_event(&event);
	if(result<0)return result;
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	return editor_event(&event);
}

static void setup_input(void){
	text_editor_test_backend_reset(&backend);
	text_editor_test_check(gui_text_editor_init(
		&editor,&text_editor_test_backend_ops,&backend
	)==0,"input fixture initializes the editor");
}

static size_t context_menu_index(gui_text_editor_action action){
	for(size_t index=0;index<text_editor_context_menu_control_count();index++)
		if(text_editor_context_menu_control_action(index)==action)return index;
	return SIZE_MAX;
}

static void test_routed_keyboard(void){
	struct window_event event;
	setup_input();
	event=input_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_A,1);
	event.flags=0;
	text_editor_test_check(editor_event(&event)==0&&!editor.document.length,
		"keyboard input without a routed target is ignored");
	event.flags=WINDOW_EVENT_HAS_TARGET,event.version++;
	errno=0;
	text_editor_test_check(editor_event(&event)<0&&errno==EPROTO,
		"routed input rejects a mismatched Window ABI version");
	text_editor_test_check(editor_key(KEY_A,1)>0&&editor_key(KEY_LEFTSHIFT,1)==0&&
		editor_key(KEY_B,1)>0&&editor_key(KEY_LEFTSHIFT,0)==0&&
		!strcmp(editor.document.text,"aB"),
		"keyboard mapping inserts printable text and tracks Shift state");
	text_editor_test_check(editor_key(KEY_LEFTCTRL,1)==0&&editor_key(KEY_Z,1)>0&&
		editor_key(KEY_LEFTCTRL,0)==0&&!strcmp(editor.document.text,"a"),
		"Ctrl+Z dispatches undo through the routed keyboard stream");
	event=input_event(WINDOW_EVENT_KEYBOARD_FOCUS_OUT,0,0,0,0);
	editor_key(KEY_LEFTCTRL,1);
	text_editor_test_check(editor_event(&event)>0&&!editor.control_pressed&&!editor.focused,
		"focus loss clears transient modifier and pointer state");
	gui_text_editor_destroy(&editor);
}

static void test_prompts_and_confirmation(void){
	setup_input();
	memcpy(backend.load_data,"opened",7),backend.load_length=6;
	editor_key(KEY_LEFTCTRL,1);
	text_editor_test_check(editor_key(KEY_O,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_OPEN,"Ctrl+O opens the modal path input");
	editor_key(KEY_LEFTCTRL,0);
	editor_key(KEY_SLASH,1),editor_key(KEY_F,1),editor_key(KEY_I,1);
	editor_key(KEY_L,1),editor_key(KEY_E,1);
	text_editor_test_check(editor_key(KEY_ENTER,1)>0&&
		!strcmp(backend.loaded_path,"/file")&&!strcmp(editor.document.text,"opened"),
		"the path prompt accepts routed text and submits an open operation");
	editor_key(KEY_X,1);
	editor_key(KEY_LEFTCTRL,1);
	text_editor_test_check(editor_key(KEY_N,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD,
		"dirty keyboard new enters the unsaved confirmation state");
	editor_key(KEY_LEFTCTRL,0);
	text_editor_test_check(editor_key(KEY_ESC,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!strcmp(editor.document.text,"openedx"),
		"Escape cancels unsaved confirmation without changing the document");
	gui_text_editor_new_document(&editor);
	gui_text_editor_insert(&editor,"one one",7);
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_REPLACE,"one"
	)>0&&editor.mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH&&
		text_editor_prompt_set(&editor,"two",3)>=0,
		"replace prepares the replacement-value prompt"
	);
	editor_key(KEY_LEFTALT,1);
	text_editor_test_check(editor_key(KEY_A,1)>0&&editor_key(KEY_LEFTALT,0)==0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!strcmp(editor.document.text,"two two"),
		"Alt+A replaces every match through the prompt keyboard path");
	gui_text_editor_destroy(&editor);
}

static void test_recoverable_open_failure(void){
	setup_input();
	backend.load_error=EACCES;
	editor_key(KEY_LEFTCTRL,1);
	text_editor_test_check(editor_key(KEY_O,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_OPEN,
		"open failure fixture enters the path prompt");
	editor_key(KEY_LEFTCTRL,0);
	editor_key(KEY_SLASH,1),editor_key(KEY_B,1);
	editor_key(KEY_A,1),editor_key(KEY_D,1);
	errno=0;
	text_editor_test_check(editor_key(KEY_ENTER,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_OPEN&&editor.status_code==EACCES&&
		!strcmp(backend.loaded_path,"/bad")&&!editor.document.length,
		"recoverable open errors remain in the GUI event loop and preserve the document");
	text_editor_test_check(editor_key(KEY_ESC,1)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT,
		"a failed open prompt remains cancellable");
	gui_text_editor_destroy(&editor);
}

static void test_pointer_regions_and_toolbar(void){
	struct window_event event;
	text_editor_layout layout;
	gui_rect frame={0,0,640,400};
	setup_input();
	gui_text_editor_insert(&editor,"abc",3);
	gui_text_edit_set_selection(&editor.document,1,0);
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		TEXT_EDITOR_GUTTER_WIDTH+TEXT_EDITOR_TEXT_PADDING,
		TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+
			TEXT_EDITOR_TEXT_PADDING,
		BTN_LEFT,1
	);
	text_editor_test_check(editor_event(&event)>0&&
		!gui_text_edit_has_selection(&editor.document),
		"clicking the selected cursor position reports selection clearing");
	event.input.input_value=0;
	editor_event(&event);
	gui_text_editor_set_cursor(&editor,2,false);
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,100,TEXT_EDITOR_TOOLBAR_HEIGHT+2,
		BTN_LEFT,1
	);
	text_editor_test_check(editor_event(&event)==0&&editor.document.cursor==2&&
		!editor.pointer_down&&!editor.pointer_selecting,
		"path-bar clicks cannot reposition the document cursor");
	event.input.local_y=399;
	text_editor_test_check(editor_event(&event)==0&&editor.document.cursor==2&&
		!editor.pointer_down&&!editor.pointer_selecting,
		"status-bar clicks cannot reposition the document cursor");
	text_editor_test_check(text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&layout.toolbar_count==text_editor_toolbar_control_count(),
		"shared editor layout exposes every toolbar control at desktop size");
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		(int64_t)layout.toolbar_controls[1].x+1,
		(int64_t)layout.toolbar_controls[1].y+1,BTN_LEFT,1
	);
	text_editor_test_check(editor_event(&event)==0&&editor.pointer_down&&
		editor.pointer_toolbar&&editor.pointer_action==GUI_TEXT_EDITOR_ACTION_OPEN,
		"toolbar press records its pending action");
	event.input.input_value=0;
	text_editor_test_check(editor_event(&event)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_OPEN&&!editor.pointer_down&&
		!editor.pointer_toolbar&&!editor.pointer_selecting&&
		editor.pointer_action==(gui_text_editor_action)-1,
		"toolbar release clears transient pointer state before dispatch");
	gui_text_editor_destroy(&editor);
}

static void test_touch_modal_controls(void){
	struct window_event event;
	text_editor_layout layout;
	gui_rect frame={0,0,640,400};
	setup_input();
	memcpy(backend.load_data,"opened",7),backend.load_length=6;
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_OPEN,NULL
	)>0&&gui_text_edit_set_text(&editor.prompt,"/file",5)>=0&&
		text_editor_layout_build(
			&editor,&frame,gui_font_builtin(),&layout
		)==0,"touch prompt fixture exposes its field and dialog controls");
	event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,layout.dialog_field.x+4,
		layout.dialog_field.y+4,BTN_TOUCH,1
	);
	event.input.slot=7;
	text_editor_test_check(editor_event(&event)>=0&&editor.prompt.cursor==0&&
		editor.touch_active,"touching the prompt field places its editing cursor");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	text_editor_test_check(editor_event(&event)>=0&&!editor.touch_active,
		"releasing the prompt field clears the active touch contact");
	gui_text_edit_set_selection(&editor.prompt,5,5);
	text_editor_test_check(editor_touch(&layout.dialog_primary,8)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&
		!strcmp(backend.loaded_path,"/file")&&!strcmp(editor.document.text,"opened"),
		"the prompt primary button submits the current path by touch");
	gui_text_editor_insert(&editor,"x",1);
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_NEW,NULL
	)>0&&editor.mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&
		text_editor_layout_build(
			&editor,&frame,gui_font_builtin(),&layout
		)==0&&editor_touch(&layout.dialog_cancel,9)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!strcmp(editor.document.text,"openedx"),
		"the confirmation Cancel button preserves a dirty document");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_NEW,NULL
	)>0&&text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&editor_touch(&layout.dialog_secondary,10)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!editor.document.length,
		"the confirmation Discard button completes the pending new document action");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_OPEN,NULL
	)>0&&text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&editor_touch(&layout.dialog_cancel,11)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT,
		"the prompt Cancel button returns touch users to the document");
	gui_text_editor_insert(&editor,"one one",7);
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_REPLACE,"one"
	)>0&&text_editor_prompt_set(&editor,"two",3)>=0&&text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&layout.dialog_secondary.width&&editor_touch(&layout.dialog_secondary,12)>0&&
		editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!strcmp(editor.document.text,"two two"),
		"the replacement prompt exposes replace-all to touch users");
	gui_text_editor_destroy(&editor);
}

static void test_context_menu(void){
	struct window_event event;
	text_editor_layout layout;
	gui_canvas canvas;
	gui_theme theme;
	gui_rect frame={0,0,640,400};
	size_t copy=context_menu_index(GUI_TEXT_EDITOR_ACTION_COPY);
	size_t select_all=context_menu_index(GUI_TEXT_EDITOR_ACTION_SELECT_ALL);
	size_t start,end;
	int64_t text_x=TEXT_EDITOR_GUTTER_WIDTH+TEXT_EDITOR_TEXT_PADDING;
	int64_t text_y=TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+
		TEXT_EDITOR_TEXT_PADDING;
	setup_input();
	gui_text_editor_insert(&editor,"alpha beta",10);
	gui_text_edit_set_selection(&editor.document,0,5);
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		text_x+2*(int64_t)gui_font_builtin()->advance,text_y,
		BTN_RIGHT,1
	);
	text_editor_test_check(editor_event(&event)>0&&editor.context_menu_visible&&
		gui_text_edit_selection(&editor.document,&start,&end)==0&&
		start==0&&end==5,
		"right-clicking inside a selection opens the edit menu without collapsing it");
	text_editor_test_check(text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&layout.context_menu_count==text_editor_context_menu_control_count()&&
		layout.context_menu.x>=frame.x&&layout.context_menu.y>=frame.y&&
		(int64_t)layout.context_menu.x+layout.context_menu.width<=frame.width&&
		(int64_t)layout.context_menu.y+layout.context_menu.height<=frame.height,
		"the shared layout exposes every context item inside the window bounds");
	gui_theme_default(&theme);
	text_editor_test_check(gui_canvas_init(
		&canvas,pixels,sizeof(pixels),640,400,640*4,GUI_PIXEL_ARGB8888
	)==0&&gui_text_editor_render(
		&editor,&canvas,&frame,gui_font_builtin(),&theme
	)==0,"the editor renders its focused and disabled context-menu entries");
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		layout.context_menu_controls[copy].x+4,
		layout.context_menu_controls[copy].y+4,BTN_LEFT,1
	);
	text_editor_test_check(editor_event(&event)>0&&editor.pointer_down&&
		editor.context_menu_focus==copy,
		"pressing an enabled context item records its activation target");
	event.input.input_value=0;
	text_editor_test_check(editor_event(&event)>0&&!editor.context_menu_visible&&
		backend.clipboard_length==5&&!memcmp(backend.clipboard_data,"alpha",5),
		"releasing Copy dispatches through the system clipboard path and closes the menu");
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		text_x+7*(int64_t)gui_font_builtin()->advance,text_y,
		BTN_RIGHT,1
	);
	text_editor_test_check(editor_event(&event)>0&&editor.context_menu_visible&&
		editor.document.cursor==7&&!gui_text_edit_has_selection(&editor.document),
		"right-clicking outside a selection moves the caret before opening the menu");
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,0,0,BTN_LEFT,1);
	text_editor_test_check(editor_event(&event)>0&&!editor.context_menu_visible,
		"clicking outside the context menu dismisses it without editing the document");
	text_editor_context_menu_open(&editor,INT32_MAX,INT32_MAX,SIZE_MAX);
	text_editor_test_check(text_editor_layout_build(
		&editor,&frame,gui_font_builtin(),&layout
	)==0&&(int64_t)layout.context_menu.x+layout.context_menu.width<=frame.width&&
		(int64_t)layout.context_menu.y+layout.context_menu.height<=frame.height,
		"context-menu geometry clamps extreme anchors to the visible frame");
	text_editor_context_menu_close(&editor);
	text_editor_test_check(editor_key(KEY_MENU,1)>0&&editor.context_menu_visible,
		"the Menu key opens the context menu at the document caret");
	text_editor_test_check(editor_key(KEY_END,1)>0&&
		editor.context_menu_focus==select_all&&editor_key(KEY_ENTER,1)>0&&
		!editor.context_menu_visible&&gui_text_edit_has_selection(&editor.document),
		"keyboard navigation activates Select all and returns focus to the document");
	editor_key(KEY_LEFTSHIFT,1);
	text_editor_test_check(editor_key(KEY_F10,1)>0&&editor.context_menu_visible,
		"Shift+F10 provides the conventional alternate context-menu binding");
	editor_key(KEY_LEFTSHIFT,0);
	text_editor_test_check(editor_key(KEY_ESC,1)>0&&!editor.context_menu_visible,
		"Escape dismisses a keyboard-opened context menu");
	gui_text_editor_destroy(&editor);
}

static void test_pointer_touch_and_scroll(void){
	struct window_event event;
	gui_canvas canvas;
	gui_theme theme;
	gui_rect frame={0,0,640,400};
	uint64_t before;
	uint32_t line_height;
	char lines[256];
	size_t length=0,cursor;
	setup_input();
	for(unsigned line=0;line<80;line++)lines[length++]='x',lines[length++]='\n';
	gui_text_editor_insert(&editor,lines,length);
	line_height=(uint32_t)gui_font_builtin()->glyph_height+
		gui_font_builtin()->line_gap;
	if(!line_height)line_height=1;
	gui_theme_default(&theme);
	text_editor_test_check(gui_canvas_init(
		&canvas,pixels,sizeof(pixels),640,400,640*4,GUI_PIXEL_ARGB8888
	)==0&&gui_text_editor_render(
		&editor,&canvas,&frame,gui_font_builtin(),&theme
	)==0,"editor renders its toolbar, document, status, selection, and caret");
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,
		TEXT_EDITOR_GUTTER_WIDTH+TEXT_EDITOR_TEXT_PADDING+1,
		TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+
			TEXT_EDITOR_TEXT_PADDING+1,
		BTN_LEFT,1
	);
	text_editor_test_check(editor_event(&event)>=0&&editor.document.cursor<=1,
		"pointer hit testing places the cursor in the visible document line");
	event.type=WINDOW_EVENT_POINTER_MOTION;
	event.input.input_type=EV_ABS;
	event.input.local_x+=gui_font_builtin()->advance;
	text_editor_test_check(editor_event(&event)>=0&&
		gui_text_edit_has_selection(&editor.document),
		"pointer drag extends a text selection from its stable anchor");
	event.type=WINDOW_EVENT_POINTER_BUTTON,event.input.input_type=EV_KEY;
	event.input.input_value=0;
	text_editor_test_check(editor_event(&event)>=0&&!editor.pointer_selecting,
		"primary-button release completes pointer selection");
	event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,TEXT_EDITOR_GUTTER_WIDTH+8,
		TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+8,BTN_TOUCH,1
	);
	event.input.slot=4;
	cursor=editor.document.cursor;
	text_editor_test_check(editor_event(&event)>0&&editor.touch_active&&
		editor.touch_scroll_candidate&&!editor.pointer_selecting&&
		editor.document.cursor==cursor,
		"document touch down defers caret placement until the gesture is known");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.slot=5,event.input.input_value=0;
	text_editor_test_check(editor_event(&event)==0&&editor.touch_active,
		"a different touch slot cannot release the active contact");
	event.input.slot=4;
	text_editor_test_check(editor_event(&event)>=0&&!editor.touch_active&&
		editor.document.cursor==0,
		"the matching stationary touch places the document caret");
	cursor=editor.document.cursor;
	gui_scroll_to(&editor.scroll,0,0);
	before=editor.scroll.offset_y;
	event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,TEXT_EDITOR_GUTTER_WIDTH+80,
		TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+220,
		BTN_TOUCH,1
	);
	event.input.slot=6;
	text_editor_test_check(editor_event(&event)>0&&editor.touch_active&&
		editor.touch_scroll_candidate&&editor.document.cursor==cursor,
		"a document drag starts as a pending touch tap");
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.input_value=0;
	event.input.local_y-=line_height*3U+
		TEXT_EDITOR_TOUCH_SCROLL_THRESHOLD;
	text_editor_test_check(editor_event(&event)>0&&editor.touch_scrolling&&
		!editor.pointer_down&&!editor.pointer_selecting&&
		editor.scroll.offset_y>before&&editor.document.cursor==cursor&&
		!gui_text_edit_has_selection(&editor.document),
		"an upward touch drag scrolls without moving or extending the caret");
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.slot=7;
	text_editor_test_check(editor_event(&event)==0&&editor.touch_active,
		"an unrelated slot cannot cancel document scrolling");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.slot=6;
	text_editor_test_check(editor_event(&event)>0&&!editor.touch_active&&
		!editor.touch_scrolling&&editor.document.cursor==cursor,
		"the owning release ends scrolling without placing the caret");
	event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,TEXT_EDITOR_GUTTER_WIDTH+80,
		TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+220,
		BTN_TOUCH,1
	);
	event.input.slot=8;
	text_editor_test_check(editor_event(&event)>0&&editor.touch_active,
		"overflow fixture starts a document touch gesture");
	event.type=WINDOW_EVENT_TOUCH_MOTION;
	event.flags|=WINDOW_EVENT_OVERFLOW;
	event.input.local_y-=TEXT_EDITOR_TOUCH_SCROLL_THRESHOLD;
	text_editor_test_check(editor_event(&event)==0&&!editor.touch_active&&
		!editor.touch_scrolling&&!editor.pointer_down&&!editor.pointer_selecting,
		"event overflow clears all document touch-scroll state before dispatch");
	gui_scroll_to(&editor.scroll,0,gui_scroll_max_offset(
		&editor.scroll,GUI_SCROLL_VERTICAL
	));
	before=editor.scroll.offset_y;
	event=input_event(WINDOW_EVENT_POINTER_AXIS,100,100,REL_WHEEL,1);
	text_editor_test_check(editor_event(&event)>0&&editor.scroll.offset_y<before,
		"wheel input scrolls the bounded document viewport");
	gui_scroll_to(&editor.scroll,0,gui_scroll_max_offset(
		&editor.scroll,GUI_SCROLL_VERTICAL
	));
	before=editor.scroll.offset_y;
	event.input.input_code=REL_WHEEL_HI_RES,event.input.input_value=60;
	text_editor_test_check(editor_event(&event)==0&&editor.scroll.offset_y==before&&
		editor.wheel_input.vertical_remainder==60,
		"partial high-resolution wheel input does not over-scroll the document");
	text_editor_test_check(editor_event(&event)>0&&editor.scroll.offset_y<before&&
		!editor.wheel_input.vertical_remainder,
		"two high-resolution half-detents scroll the document once");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_FIND,NULL
	)>0,"find opens a modal prompt for scroll isolation");
	before=editor.scroll.offset_y;
	text_editor_test_check(editor_event(&event)==0&&editor.scroll.offset_y==before,
		"wheel input cannot move the document behind a modal prompt");
	gui_text_editor_dispatch(&editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL);
	gui_text_edit_set_selection(&editor.document,0,editor.document.length);
	text_editor_test_check(gui_text_editor_delete(&editor,false)>0&&
		gui_text_editor_render(
			&editor,&canvas,&frame,gui_font_builtin(),&theme
		)==0&&editor.scroll.offset_y==0,
		"rendering clamps stale scrolling after the document becomes shorter");
	gui_text_editor_destroy(&editor);
}

void text_editor_input_selftest(void){
	test_routed_keyboard();
	test_prompts_and_confirmation();
	test_recoverable_open_failure();
	test_pointer_regions_and_toolbar();
	test_touch_modal_controls();
	test_context_menu();
	test_pointer_touch_and_scroll();
}
