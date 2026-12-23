/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/lvgl-window.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<misc/lv_area_private.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/un.h>

/* FontAwesome glyphs the LVGL symbol set has no name for. */
#define EDITOR_ICON_UNDO "\xEF\x83\xA2"
#define EDITOR_ICON_REDO "\xEF\x80\x9E"
#define EDITOR_ICON_SEARCH "\xEF\x80\x82"

#define EDITOR_FONT_PX 16U
/* The longest piece of a line drawn at once, past the right edge it is cut. */
#define EDITOR_LINE_BYTES 4096U

typedef struct editor_ctx{
	gui_text_editor editor;
	lv_obj_t*screen;
	lv_obj_t*title;
	lv_obj_t*undo;
	lv_obj_t*redo;
	lv_obj_t*menu;
	lv_obj_t*document;
	lv_obj_t*extent;
	lv_obj_t*status;
	lv_obj_t*position;
	aux_lv_dialog*dialog;
	gui_text_editor_mode dialog_mode;
	const lv_font_t*font;
	int32_t line_height;
	int32_t space_width;
	int32_t gutter;
	int32_t text_pad;
	char socket_path[UNIX_PATH_MAX];
	uint32_t window_id;
	bool ime_visible;
	bool touch_input;
	bool dragging;
	uint32_t tap_time;
	lv_point_t tap_point;
	bool reveal;
	bool sync_pending;
	bool shift;
	bool control;
	bool alt;
	struct{
		aux_lv_dialog*dialog;
		lv_obj_t*items[8];
		lv_obj_t*close;
		gui_text_editor_action pending_action;
		bool pending_dispatch;
	}menu_state;
}editor_ctx;

static editor_ctx editor_main;

static void editor_sync(void*unused);
static void editor_menu_show(void);

gui_text_editor*editor_model(void){
	return &editor_main.editor;
}

/* Changes are drawn on the next timer pass, outside the event that made them. */
static void editor_schedule(bool reveal){
	editor_main.reveal|=reveal;
	if(editor_main.sync_pending)return;
	editor_main.sync_pending=true;
	lv_async_call(editor_sync,NULL);
}

static void editor_dispatch(gui_text_editor_action action){
	(void)gui_text_editor_dispatch(&editor_main.editor,action,NULL);
	editor_schedule(true);
}

/* Where a column of a line falls: glyph advances, with tabs to the next stop. */
static int32_t editor_x_of(size_t line_start,size_t target){
	const gui_text_edit*document=&editor_main.editor.document;
	size_t offset=line_start,column=0;
	int32_t x=0;
	while(offset<target&&offset<document->length&&document->text[offset]!='\n'){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(document->text+offset,document->length-offset,&used,&code)<0)break;
		if(code=='\t'){
			size_t stop=TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
			x+=(int32_t)stop*editor_main.space_width;
		}else if(code!='\r')x+=lv_font_get_glyph_width(editor_main.font,code,0);
		column++;
		offset+=used;
	}
	return x;
}

/* The offset nearest a horizontal position within a line. */
static size_t editor_offset_at_x(size_t line_start,int32_t x){
	const gui_text_edit*document=&editor_main.editor.document;
	size_t offset=line_start,column=0;
	int32_t left=0;
	while(offset<document->length&&document->text[offset]!='\n'){
		size_t used;
		uint32_t code;
		int32_t width;
		if(gui_utf8_decode(document->text+offset,document->length-offset,&used,&code)<0)break;
		if(code=='\t')
			width=(int32_t)(TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS)*editor_main.space_width;
		else width=code=='\r'?0:lv_font_get_glyph_width(editor_main.font,code,0);
		if(x<left+width/2)break;
		left+=width;
		column++;
		offset+=used;
	}
	return offset;
}

static size_t editor_line_end(size_t start){
	const gui_text_edit*document=&editor_main.editor.document;
	const char*newline=start<document->length?
		memchr(document->text+start,'\n',document->length-start):NULL;
	return newline?(size_t)(newline-document->text):document->length;
}

/* The document offset under a point of the screen. */
static size_t editor_offset_at_point(const lv_point_t*point){
	gui_text_editor*editor=&editor_main.editor;
	lv_area_t area;
	int32_t y,x;
	size_t line,start;
	lv_obj_get_coords(editor_main.document,&area);
	y=point->y-area.y1+lv_obj_get_scroll_y(editor_main.document);
	x=point->x-area.x1-editor_main.gutter-editor_main.text_pad+lv_obj_get_scroll_x(editor_main.document);
	line=y<0?0:(size_t)(y/editor_main.line_height);
	if(line>=editor->line_count)line=editor->line_count?editor->line_count-1U:0;
	if(gui_text_editor_offset_at(editor,line,0,&start)<0)return editor->document.cursor;
	return editor_offset_at_x(start,x);
}

static void editor_fill(lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,int32_t y2,lv_color_t color,lv_opa_t opa){
	lv_draw_rect_dsc_t rect;
	lv_area_t area={x1,y1,x2,y2};
	if(x2<x1||y2<y1)return;
	lv_draw_rect_dsc_init(&rect);
	rect.bg_color=color;
	rect.bg_opa=opa;
	lv_draw_rect(layer,&rect,&area);
}

static void editor_text(
	lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,const char*text,lv_color_t color,lv_text_align_t align
){
	lv_draw_label_dsc_t label;
	lv_area_t area={x1,y1,x2,y1+editor_main.line_height-1};
	lv_draw_label_dsc_init(&label);
	label.font=editor_main.font;
	label.color=color;
	label.text=text;
	/* The buffer is reused for the next line before the task draws. */
	label.text_local=1;
	label.align=align;
	label.flag=LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer,&label,&area);
}

/* A line as it shows: tabs as spaces to their stops, up to the visible right edge. */
static void editor_visible_line(size_t start,size_t end,int32_t right,char*buffer,size_t size){
	const gui_text_edit*document=&editor_main.editor.document;
	size_t offset=start,column=0,used_bytes=0;
	int32_t x=0;
	while(offset<end&&x<=right&&used_bytes+8U<size){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(document->text+offset,end-offset,&used,&code)<0)break;
		if(code=='\t'){
			size_t stop=TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
			for(size_t space=0;space<stop;space++)buffer[used_bytes++]=' ';
			x+=(int32_t)stop*editor_main.space_width;
		}else if(code!='\r'){
			memcpy(buffer+used_bytes,document->text+offset,used);
			used_bytes+=used;
			x+=lv_font_get_glyph_width(editor_main.font,code,0);
		}
		column++;
		offset+=used;
	}
	buffer[used_bytes]=0;
}

/*
 * Only the lines in view are drawn: a gutter of numbers that stays put, and
 * the text, selection and cursor shifted by the horizontal scroll.
 */
static void editor_draw(lv_event_t*event){
	gui_text_editor*editor=&editor_main.editor;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_layer_t*layer=lv_event_get_layer(event);
	lv_area_t area,clip;
	int32_t scroll_x=lv_obj_get_scroll_x(editor_main.document);
	int32_t scroll_y=lv_obj_get_scroll_y(editor_main.document);
	int32_t text_x,width;
	size_t first,last,offset,selection_start,selection_end,cursor=editor->document.cursor;
	char*buffer=malloc(EDITOR_LINE_BYTES);
	char number[24];
	if(!buffer)return;
	lv_obj_get_coords(editor_main.document,&area);
	width=lv_area_get_width(&area);
	if(gui_text_edit_selection(&editor->document,&selection_start,&selection_end)<0)
		selection_start=selection_end=cursor;
	first=scroll_y>0?(size_t)(scroll_y/editor_main.line_height):0;
	last=first+(size_t)(lv_area_get_height(&area)/editor_main.line_height)+2U;
	if(last>editor->line_count)last=editor->line_count;
	if(first>=last||gui_text_editor_offset_at(editor,first,0,&offset)<0){
		free(buffer);
		return;
	}
	editor_fill(layer,area.x1,area.y1,area.x1+editor_main.gutter-1,area.y2,scheme->surface_container_low,LV_OPA_COVER);
	text_x=area.x1+editor_main.gutter+editor_main.text_pad-scroll_x;
	for(size_t line=first;line<last;line++){
		size_t end=editor_line_end(offset);
		int32_t y=area.y1+(int32_t)line*editor_main.line_height-scroll_y;
		bool cursor_line=cursor>=offset&&cursor<=end;
		snprintf(number,sizeof(number),"%zu",line+1U);
		editor_text(
			layer,area.x1,y,area.x1+editor_main.gutter-editor_main.text_pad,number,
			cursor_line?scheme->on_surface:scheme->outline,LV_TEXT_ALIGN_RIGHT
		);
		clip=layer->_clip_area;
		if(lv_area_intersect(
			&layer->_clip_area,&clip,
			&(lv_area_t){area.x1+editor_main.gutter,area.y1,area.x2,area.y2}
		)){
			if(cursor_line&&selection_start==selection_end)
				editor_fill(layer,area.x1+editor_main.gutter,y,area.x2,y+editor_main.line_height-1,scheme->surface_container,LV_OPA_COVER);
			if(selection_start<selection_end&&selection_start<=end&&selection_end>offset){
				size_t from=selection_start>offset?selection_start:offset;
				size_t to=selection_end<end?selection_end:end;
				int32_t right=text_x+editor_x_of(offset,to)-1;
				/* A selected line break shows as a space past the end. */
				if(selection_end>end)right+=editor_main.space_width;
				editor_fill(
					layer,text_x+editor_x_of(offset,from),y,right,y+editor_main.line_height-1,
					scheme->primary_container,LV_OPA_80
				);
			}
			editor_visible_line(offset,end,scroll_x+width,buffer,EDITOR_LINE_BYTES);
			if(buffer[0])editor_text(layer,text_x,y,text_x+width+scroll_x,buffer,scheme->on_surface,LV_TEXT_ALIGN_LEFT);
			if(cursor_line){
				int32_t x=text_x+editor_x_of(offset,cursor);
				editor_fill(layer,x,y+1,x+aux_m3_dp(2)-1,y+editor_main.line_height-2,scheme->primary,LV_OPA_COVER);
			}
		}
		layer->_clip_area=clip;
		offset=end+1U;
	}
	free(buffer);
}

/* Scroll just enough to show the cursor. */
static void editor_reveal(void){
	gui_text_editor*editor=&editor_main.editor;
	size_t line,column,start;
	int32_t x,y,view_w,view_h,scroll_x,scroll_y;
	if(gui_text_editor_cursor_position(editor,&line,&column)<0||
		gui_text_editor_offset_at(editor,line,0,&start)<0)return;
	lv_obj_update_layout(editor_main.document);
	y=(int32_t)line*editor_main.line_height;
	x=editor_x_of(start,editor->document.cursor)+editor_main.text_pad;
	view_w=lv_obj_get_content_width(editor_main.document)-editor_main.gutter;
	view_h=lv_obj_get_content_height(editor_main.document);
	scroll_x=lv_obj_get_scroll_x(editor_main.document);
	scroll_y=lv_obj_get_scroll_y(editor_main.document);
	if(y<scroll_y)scroll_y=y;
	else if(y+editor_main.line_height>scroll_y+view_h)scroll_y=y+editor_main.line_height-view_h;
	if(x<scroll_x+editor_main.text_pad)scroll_x=x-editor_main.text_pad*4;
	else if(x+editor_main.text_pad>scroll_x+view_w)scroll_x=x-view_w+editor_main.text_pad*4;
	if(scroll_x<0)scroll_x=0;
	if(scroll_y<0)scroll_y=0;
	lv_obj_scroll_to(editor_main.document,scroll_x,scroll_y,LV_ANIM_OFF);
}

static void editor_set_cursor_at(bool extend){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	(void)gui_text_editor_set_cursor(&editor_main.editor,editor_offset_at_point(&point),extend);
	editor_schedule(false);
}

/* The word under the finger, which then drags out the selection as a mouse does. */
static void editor_select_word_at(void){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	(void)gui_text_edit_select_word(&editor_main.editor.document,editor_offset_at_point(&point));
	editor_main.editor.preferred_column_valid=false;
	editor_schedule(false);
}

/* A second tap soon after and close to the first one. */
static bool editor_double_tap(void){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	uint32_t now=lv_tick_get(),last=editor_main.tap_time;
	bool twice;
	if(!indev)return false;
	lv_indev_get_point(indev,&point);
	twice=last&&now-last<=300U&&
		LV_ABS(point.x-editor_main.tap_point.x)<=editor_main.line_height&&
		LV_ABS(point.y-editor_main.tap_point.y)<=editor_main.line_height;
	editor_main.tap_time=twice?0:now,editor_main.tap_point=point;
	return twice;
}

/*
 * A mouse drag selects, so the document stops scrolling under it while a
 * button is down. As on Android, a finger drag scrolls and a tap places the
 * cursor; a long press or a double tap selects a word, and a long press
 * then drags the selection out.
 */
static void editor_pointer(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev=lv_indev_active();
	/* Enter on the keypad presses the focused object too; only a pointer places the cursor. */
	if(!indev||lv_indev_get_type(indev)!=LV_INDEV_TYPE_POINTER)return;
	switch(code){
	case LV_EVENT_PRESSED:
		lv_group_focus_obj(editor_main.document);
		if(editor_main.touch_input)break;
		lv_obj_remove_flag(editor_main.document,LV_OBJ_FLAG_SCROLLABLE);
		editor_main.dragging=true;
		editor_set_cursor_at(editor_main.shift);
		break;
	case LV_EVENT_LONG_PRESSED:
		if(!editor_main.touch_input||editor_main.dragging)break;
		lv_obj_remove_flag(editor_main.document,LV_OBJ_FLAG_SCROLLABLE);
		editor_main.dragging=true;
		editor_select_word_at();
		break;
	case LV_EVENT_PRESSING:
		if(editor_main.dragging)editor_set_cursor_at(true);
		break;
	case LV_EVENT_SHORT_CLICKED:
		if(!editor_main.touch_input)break;
		if(editor_double_tap())editor_select_word_at();
		else editor_set_cursor_at(false);
		break;
	case LV_EVENT_RELEASED:
	case LV_EVENT_PRESS_LOST:
		if(!editor_main.dragging)break;
		editor_main.dragging=false;
		lv_obj_add_flag(editor_main.document,LV_OBJ_FLAG_SCROLLABLE);
		break;
	default:break;
	}
}

static void editor_insert(const char*text,size_t length){
	(void)gui_text_editor_insert(&editor_main.editor,text,length);
	editor_schedule(true);
}

/* A new line keeps the indentation of the one it splits. */
static void editor_newline(void){
	const gui_text_edit*document=&editor_main.editor.document;
	size_t start=document->cursor,indent=0;
	char*text;
	while(start&&document->text[start-1]!='\n')start--;
	while(start+indent<document->cursor&&
		(document->text[start+indent]==' '||document->text[start+indent]=='\t'))indent++;
	if(!(text=malloc(indent+1U)))return;
	text[0]='\n';
	memcpy(text+1,document->text+start,indent);
	editor_insert(text,indent+1U);
	free(text);
}

static size_t editor_encode(uint32_t code,char text[4]){
	if(code<0x80U){
		text[0]=(char)code;
		return 1;
	}
	if(code<0x800U){
		text[0]=(char)(0xc0U|code>>6);
		text[1]=(char)(0x80U|(code&0x3fU));
		return 2;
	}
	if(code<0x10000U){
		text[0]=(char)(0xe0U|code>>12);
		text[1]=(char)(0x80U|(code>>6&0x3fU));
		text[2]=(char)(0x80U|(code&0x3fU));
		return 3;
	}
	text[0]=(char)(0xf0U|code>>18);
	text[1]=(char)(0x80U|(code>>12&0x3fU));
	text[2]=(char)(0x80U|(code>>6&0x3fU));
	text[3]=(char)(0x80U|(code&0x3fU));
	return 4;
}

/* Keys LVGL hands the focused document: movement, deletion and typed characters. */
static void editor_key(lv_event_t*event){
	gui_text_editor*editor=&editor_main.editor;
	uint32_t key=lv_event_get_key(event);
	bool word=editor_main.control,extend=editor_main.shift;
	switch(key){
	case LV_KEY_LEFT:(void)gui_text_editor_move(editor,word?GUI_TEXT_MOVE_PREVIOUS_WORD:GUI_TEXT_MOVE_PREVIOUS,extend);break;
	case LV_KEY_RIGHT:(void)gui_text_editor_move(editor,word?GUI_TEXT_MOVE_NEXT_WORD:GUI_TEXT_MOVE_NEXT,extend);break;
	case LV_KEY_UP:(void)gui_text_editor_move_vertical(editor,-1,extend);break;
	case LV_KEY_DOWN:(void)gui_text_editor_move_vertical(editor,1,extend);break;
	case LV_KEY_HOME:(void)gui_text_editor_move(editor,word?GUI_TEXT_MOVE_DOCUMENT_START:GUI_TEXT_MOVE_LINE_START,extend);break;
	case LV_KEY_END:(void)gui_text_editor_move(editor,word?GUI_TEXT_MOVE_DOCUMENT_END:GUI_TEXT_MOVE_LINE_END,extend);break;
	case LV_KEY_BACKSPACE:(void)gui_text_editor_delete(editor,true);break;
	case LV_KEY_DEL:(void)gui_text_editor_delete(editor,false);break;
	default:
		if(key<' '||key==0x7fU||key>0x10ffffU||editor_main.control||editor_main.alt)return;
		{
			char text[4];
			editor_insert(text,editor_encode(key,text));
		}
		return;
	}
	editor_schedule(true);
}

static void editor_action_clicked(lv_event_t*event){
	if(lv_event_get_target(event)==editor_main.menu){
		editor_menu_show();
		return;
	}
	editor_dispatch((gui_text_editor_action)(uintptr_t)lv_event_get_user_data(event));
}

static void editor_menu_item_clicked(lv_event_t*event){
	gui_text_editor_action action=
		(gui_text_editor_action)(uintptr_t)lv_event_get_user_data(event);
	aux_lv_dialog*dialog=editor_main.menu_state.dialog;
	editor_main.menu_state.pending_action=action;
	editor_main.menu_state.pending_dispatch=true;
	if(dialog)(void)aux_lv_dialog_complete(dialog,AUX_LV_DIALOG_ACCEPT);
}

static void editor_menu_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	(void)opaque;
	(void)text;
	editor_main.menu_state.dialog=NULL;
	memset(editor_main.menu_state.items,0,sizeof(editor_main.menu_state.items));
	editor_main.menu_state.close=NULL;
	if(editor_main.document)lv_group_focus_obj(editor_main.document);
	if(response==AUX_LV_DIALOG_ACCEPT&&editor_main.menu_state.pending_dispatch){
		gui_text_editor_action action=editor_main.menu_state.pending_action;
		editor_main.menu_state.pending_dispatch=false;
		editor_dispatch(action);
	}else editor_main.menu_state.pending_dispatch=false;
}

static void editor_menu_build(lv_obj_t*content,void*opaque){
	static const struct{
		const char*label;
		gui_text_editor_action action;
	}items[]={
		{"Copy selected",GUI_TEXT_EDITOR_ACTION_COPY},
		{"Cut selected",GUI_TEXT_EDITOR_ACTION_CUT},
		{"Paste",GUI_TEXT_EDITOR_ACTION_PASTE},
		{"Open file",GUI_TEXT_EDITOR_ACTION_OPEN},
		{"New file",GUI_TEXT_EDITOR_ACTION_NEW},
		{"Save",GUI_TEXT_EDITOR_ACTION_SAVE},
		{"Save as",GUI_TEXT_EDITOR_ACTION_SAVE_AS},
		{"Search",GUI_TEXT_EDITOR_ACTION_FIND},
	};
	(void)opaque;
	lv_obj_t*list=lv_obj_create(content);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	for(size_t i=0;i<sizeof(items)/sizeof(items[0]);i++){
		editor_main.menu_state.items[i]=aux_m3_button(
			list,AUX_M3_BUTTON_TEXT,NULL,_(items[i].label)
		);
		lv_obj_add_event_cb(
			editor_main.menu_state.items[i],editor_menu_item_clicked,LV_EVENT_CLICKED,
			(void*)(uintptr_t)items[i].action
		);
		lv_obj_set_width(editor_main.menu_state.items[i],LV_PCT(100));
		lv_group_add_obj(lv_group_get_default(),editor_main.menu_state.items[i]);
	}
	editor_main.menu_state.close=aux_m3_button(
		content,AUX_M3_BUTTON_TEXT,NULL,_("Close")
	);
	lv_obj_set_width(editor_main.menu_state.close,LV_PCT(100));
	lv_obj_add_event_cb(
		editor_main.menu_state.close,editor_menu_item_clicked,LV_EVENT_CLICKED,
		(void*)(uintptr_t)GUI_TEXT_EDITOR_ACTION_CANCEL
	);
	lv_group_add_obj(lv_group_get_default(),editor_main.menu_state.close);
	lv_group_focus_obj(editor_main.menu_state.items[0]);
}

static void editor_menu_show(void){
	if(editor_main.menu_state.dialog)return;
	editor_main.menu_state.dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=_("Menu"),.width=aux_m3_dp(360),
			.build=editor_menu_build,.build_opaque=NULL,
		},editor_menu_done,NULL
	);
}

lv_display_t*editor_menu_display(void){
	return editor_main.menu_state.dialog?
		aux_lv_window_display(aux_lv_dialog_window(editor_main.menu_state.dialog)):NULL;
}

lv_obj_t*editor_menu_button(void){
	return editor_main.menu;
}

lv_display_t*editor_dialog_display(void){
	return editor_main.dialog?
		aux_lv_window_display(aux_lv_dialog_window(editor_main.dialog)):NULL;
}

aux_lv_window*editor_window(void){
	return aux_lv_window_for_display(lv_obj_get_display(editor_main.screen));
}

static void editor_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	text_editor_dialog_control control=TEXT_EDITOR_DIALOG_CANCEL;
	(void)opaque;
	if(response==AUX_LV_DIALOG_ACCEPT){
		control=TEXT_EDITOR_DIALOG_PRIMARY;
		if(editor_main.editor.mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&
			(!text||text_editor_prompt_set(&editor_main.editor,text,strlen(text))<0))
			control=TEXT_EDITOR_DIALOG_CANCEL;
	}else if(response==AUX_LV_DIALOG_SECONDARY){
		control=TEXT_EDITOR_DIALOG_SECONDARY;
		if(editor_main.editor.mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH&&
			(!text||text_editor_prompt_set(&editor_main.editor,text,strlen(text))<0))
			control=TEXT_EDITOR_DIALOG_CANCEL;
	}
	editor_main.dialog=NULL;
	if(text_editor_activate_control(&editor_main.editor,control)<0&&
		editor_main.editor.mode!=GUI_TEXT_EDITOR_MODE_EDIT)
		(void)gui_text_editor_dispatch(&editor_main.editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL);
	editor_schedule(true);
}

static const char*editor_name(void){
	const char*path=editor_main.editor.path;
	const char*name=strrchr(path,'/');
	if(!path[0])return _("Untitled");
	return name&&name[1]?name+1:path;
}

/* Prompts are the model's mode; the dialog follows it. */
static void editor_draw_dialog(void){
	gui_text_editor*editor=&editor_main.editor;
	const char*secondary=text_editor_dialog_secondary_label(editor->mode);
	if(editor->mode==editor_main.dialog_mode)return;
	if(editor_main.dialog){
		aux_lv_dialog_close(editor_main.dialog);
		editor_main.dialog=NULL;
	}
	editor_main.dialog_mode=editor->mode;
	if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT){
		lv_group_focus_obj(editor_main.document);
		return;
	}
	if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
		editor_main.dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CONFIRM,.title=_("Save changes?"),
			.message=editor_name(),
			.cancel_label=_("Cancel"),.accept_label=_("Save"),
			.secondary_label=_("Discard"),
		},editor_dialog_done,NULL
		);
	else{
		editor_main.dialog=aux_lv_dialog_show(
			aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
			&(struct aux_lv_dialog_options){
				.kind=AUX_LV_DIALOG_INPUT,
				.title=_(text_editor_prompt_label(editor->mode)),
				.cancel_label=_("Cancel"),
				.accept_label=_(text_editor_dialog_primary_label(editor->mode)),
				.secondary_label=secondary[0]?_(secondary):NULL,
				.initial_text=editor->prompt.text,
			},editor_dialog_done,NULL
		);
	}
}

static void editor_sync_ime(void){
	gui_text_editor*editor=&editor_main.editor;
	bool requested=editor->focused&&!editor->quit_requested&&
		editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&editor_main.window_id!=WINDOW_UAPI_ID_AUTO;
	if(requested==editor_main.ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(editor_main.socket_path,editor_main.window_id);
	else (void)gui_wm_client_ime_hide(editor_main.socket_path,editor_main.window_id);
	editor_main.ime_visible=requested;
}

static void editor_set_enabled(lv_obj_t*button,bool enabled){
	if(enabled)lv_obj_remove_state(button,LV_STATE_DISABLED);
	else lv_obj_add_state(button,LV_STATE_DISABLED);
}

static void editor_sync(void*unused){
	gui_text_editor*editor=&editor_main.editor;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	size_t line=0,column=0,digits=1;
	char text[64];
	(void)unused;
	editor_main.sync_pending=false;
	if(!editor_main.screen)return;
	lv_label_set_text_fmt(
		editor_main.title,"%s%s",editor_name(),gui_text_editor_modified(editor)?" \xE2\x80\xA2":""
	);
	editor_set_enabled(editor_main.undo,editor->history.index>0);
	editor_set_enabled(editor_main.redo,editor->history.index<editor->history.count);
	for(size_t count=editor->line_count;count>=10U;count/=10U)digits++;
	editor_main.gutter=(int32_t)(digits+1U)*lv_font_get_glyph_width(editor_main.font,'0',0)+editor_main.text_pad*2;
	/* The extent gives the scroll range; the text is drawn, not laid out. */
	lv_obj_set_size(
		editor_main.extent,
		editor_main.gutter+editor_main.text_pad*2+(int32_t)(editor->max_columns+1U)*editor_main.space_width,
		(int32_t)editor->line_count*editor_main.line_height+editor_main.line_height
	);
	if(editor->status[0]){
		lv_label_set_text(editor_main.status,editor->status);
		lv_obj_set_style_text_color(
			editor_main.status,editor->status_code?scheme->error:scheme->on_surface_variant,0
		);
	}else{
		lv_label_set_text(editor_main.status,editor->path[0]?editor->path:"");
		lv_obj_set_style_text_color(editor_main.status,scheme->on_surface_variant,0);
	}
	if(gui_text_editor_cursor_position(editor,&line,&column)==0){
		snprintf(text,sizeof(text),"%s %zu, %s %zu",_("Ln"),line+1U,_("Col"),column+1U);
		lv_label_set_text(editor_main.position,text);
	}
	if(editor_main.reveal)editor_reveal();
	editor_main.reveal=false;
	lv_obj_invalidate(editor_main.document);
	editor_draw_dialog();
	editor_sync_ime();
}

static void editor_scrolled(lv_event_t*event){
	(void)event;
	lv_obj_invalidate(editor_main.document);
}

/* The icons say nothing to a screen reader: each button is named for what it does. */
static lv_obj_t*editor_bar_action(lv_obj_t*bar,const char*icon,gui_text_editor_action action,const char*name){
	lv_obj_t*button=aux_m3_app_bar_action(bar,icon,NULL);
	aux_m3_app_bar_remove_focus(button);
	lv_obj_add_event_cb(button,editor_action_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)action);
	(void)aux_lv_set_accessible_name(button,_(name));
	return button;
}

/* The document surface is shared by the native window and XML packages. */
lv_obj_t*editor_surface_build(lv_obj_t*parent,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	(void)opaque;
	if(!parent)return NULL;
	editor_main.screen=parent;
	editor_main.font=aux_lv_font_mono_px(EDITOR_FONT_PX);
	editor_main.line_height=lv_font_get_line_height(editor_main.font)+aux_m3_dp(4);
	editor_main.space_width=lv_font_get_glyph_width(editor_main.font,' ',0)?:1;
	editor_main.text_pad=aux_m3_dp(12);
	editor_main.document=lv_obj_create(parent);
	lv_obj_set_width(editor_main.document,LV_PCT(100));
	lv_obj_set_flex_grow(editor_main.document,1);
	lv_obj_set_style_bg_color(editor_main.document,scheme->surface,0);
	lv_obj_set_style_bg_opa(editor_main.document,LV_OPA_COVER,0);
	lv_obj_set_style_border_side(editor_main.document,LV_BORDER_SIDE_TOP,0);
	lv_obj_set_style_border_width(editor_main.document,1,0);
	lv_obj_set_style_border_color(editor_main.document,scheme->outline_variant,0);
	lv_obj_set_scrollbar_mode(editor_main.document,LV_SCROLLBAR_MODE_ACTIVE);
	lv_obj_add_event_cb(editor_main.document,editor_draw,LV_EVENT_DRAW_MAIN,NULL);
	lv_obj_add_event_cb(editor_main.document,editor_scrolled,LV_EVENT_SCROLL,NULL);
	lv_obj_add_event_cb(editor_main.document,editor_pointer,LV_EVENT_ALL,NULL);
	lv_obj_add_event_cb(editor_main.document,editor_key,LV_EVENT_KEY,NULL);
	lv_group_add_obj(lv_group_get_default(),editor_main.document);
	(void)aux_lv_set_accessible_name(editor_main.document,_("Document"));
	editor_main.extent=lv_obj_create(editor_main.document);
	lv_obj_remove_flag(editor_main.extent,LV_OBJ_FLAG_CLICKABLE);
	return editor_main.document;
}

void editor_surface_sync(void){
	gui_text_editor*editor=&editor_main.editor;
	if(!editor_main.document||!editor_main.extent)return;
	{
		size_t digits=1;
		for(size_t count=editor->line_count;count>=10U;count/=10U)digits++;
		editor_main.gutter=(int32_t)(digits+1U)*lv_font_get_glyph_width(editor_main.font,'0',0)+editor_main.text_pad*2;
	}
	lv_obj_set_size(editor_main.extent,
		editor_main.gutter+editor_main.text_pad*2+(int32_t)(editor->max_columns+1U)*editor_main.space_width,
		(int32_t)editor->line_count*editor_main.line_height+editor_main.line_height);
	lv_obj_invalidate(editor_main.document);
}

void editor_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*bar,*status;
	(void)opaque;
	editor_main.screen=screen;
	/* A rebuild cleans the screen, but a dialog lives on the top layer. */
	if(editor_main.dialog)aux_lv_dialog_close(editor_main.dialog);
	editor_main.dialog=NULL;
	if(editor_main.menu_state.dialog)aux_lv_dialog_close(editor_main.menu_state.dialog);
	editor_main.menu_state.dialog=NULL;
	editor_main.dialog_mode=GUI_TEXT_EDITOR_MODE_EDIT;
	editor_main.font=aux_lv_font_mono_px(EDITOR_FONT_PX);
	editor_main.line_height=lv_font_get_line_height(editor_main.font)+aux_m3_dp(4);
	editor_main.space_width=lv_font_get_glyph_width(editor_main.font,' ',0)?:1;
	editor_main.text_pad=aux_m3_dp(12);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);

	bar=aux_m3_app_bar(screen,NULL,"");
	editor_main.title=aux_m3_app_bar_title(bar);
	(void)editor_bar_action(bar,LV_SYMBOL_FILE,GUI_TEXT_EDITOR_ACTION_NEW,N_("New"));
	(void)editor_bar_action(bar,LV_SYMBOL_DIRECTORY,GUI_TEXT_EDITOR_ACTION_OPEN,N_("Open"));
	(void)editor_bar_action(bar,LV_SYMBOL_SAVE,GUI_TEXT_EDITOR_ACTION_SAVE,N_("Save"));
	(void)editor_bar_action(bar,LV_SYMBOL_EDIT,GUI_TEXT_EDITOR_ACTION_SAVE_AS,N_("Save As"));
	editor_main.undo=editor_bar_action(bar,EDITOR_ICON_UNDO,GUI_TEXT_EDITOR_ACTION_UNDO,N_("Undo"));
	editor_main.redo=editor_bar_action(bar,EDITOR_ICON_REDO,GUI_TEXT_EDITOR_ACTION_REDO,N_("Redo"));
	editor_main.menu=editor_bar_action(bar,LV_SYMBOL_LIST,GUI_TEXT_EDITOR_ACTION_COPY,N_("Menu"));
	lv_obj_add_flag(editor_main.menu,LV_OBJ_FLAG_CLICKABLE);
	lv_group_add_obj(lv_group_get_default(),editor_main.menu);
	(void)editor_bar_action(bar,EDITOR_ICON_SEARCH,GUI_TEXT_EDITOR_ACTION_FIND,N_("Find"));
	(void)editor_bar_action(bar,LV_SYMBOL_SHUFFLE,GUI_TEXT_EDITOR_ACTION_REPLACE,N_("Replace"));

	(void)editor_surface_build(screen,NULL);

	status=lv_obj_create(screen);
	lv_obj_set_size(status,LV_PCT(100),aux_m3_dp(32));
	lv_obj_set_style_bg_color(status,scheme->surface_container,0);
	lv_obj_set_style_bg_opa(status,LV_OPA_COVER,0);
	lv_obj_set_style_pad_hor(status,aux_m3_dp(16),0);
	lv_obj_set_style_pad_column(status,aux_m3_dp(16),0);
	lv_obj_set_flex_flow(status,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(status,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(status,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(status,LV_OBJ_FLAG_CLICKABLE);
	editor_main.status=aux_m3_text(status,AUX_M3_TEXT_BODY_SMALL,"");
	lv_label_set_long_mode(editor_main.status,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(editor_main.status,1);
	editor_main.position=aux_m3_text(status,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(editor_main.position);
	lv_group_focus_obj(editor_main.document);
	editor_main.reveal=true;
	editor_sync(NULL);
}

static void editor_track_modifier(uint16_t code,bool down){
	switch(code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:editor_main.shift=down;break;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:editor_main.control=down;break;
	case KEY_LEFTALT:case KEY_RIGHTALT:editor_main.alt=down;break;
	default:break;
	}
}

static void editor_page(int direction){
	int32_t rows=lv_obj_get_content_height(editor_main.document)/(editor_main.line_height?:1);
	for(int32_t row=1;row<rows;row++)
		(void)gui_text_editor_move_vertical(&editor_main.editor,direction,editor_main.shift);
	editor_schedule(true);
}

/* Keys the window handles itself: shortcuts, and those LVGL keeps for focus. */
static void editor_window_key(uint16_t code){
	gui_text_editor*editor=&editor_main.editor;
	lv_group_t*group;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT){
		if(code==KEY_ESC){
			(void)text_editor_activate_control(editor,TEXT_EDITOR_DIALOG_CANCEL);
			editor_schedule(false);
		}
		return;
	}
	if(editor_main.control){
		switch(code){
		case KEY_I:
			group=lv_group_get_default();
			if(editor_main.shift&&group&&
				lv_group_get_focused(group)==editor_main.document)
				editor_insert("\t",1);
			break;
		case KEY_N:editor_dispatch(GUI_TEXT_EDITOR_ACTION_NEW);break;
		case KEY_O:editor_dispatch(GUI_TEXT_EDITOR_ACTION_OPEN);break;
		case KEY_S:editor_dispatch(editor_main.shift?GUI_TEXT_EDITOR_ACTION_SAVE_AS:GUI_TEXT_EDITOR_ACTION_SAVE);break;
		case KEY_Z:editor_dispatch(editor_main.shift?GUI_TEXT_EDITOR_ACTION_REDO:GUI_TEXT_EDITOR_ACTION_UNDO);break;
		case KEY_Y:editor_dispatch(GUI_TEXT_EDITOR_ACTION_REDO);break;
		case KEY_X:editor_dispatch(GUI_TEXT_EDITOR_ACTION_CUT);break;
		case KEY_C:editor_dispatch(GUI_TEXT_EDITOR_ACTION_COPY);break;
		case KEY_V:editor_dispatch(GUI_TEXT_EDITOR_ACTION_PASTE);break;
		case KEY_A:editor_dispatch(GUI_TEXT_EDITOR_ACTION_SELECT_ALL);break;
		case KEY_F:editor_dispatch(GUI_TEXT_EDITOR_ACTION_FIND);break;
		case KEY_H:editor_dispatch(GUI_TEXT_EDITOR_ACTION_REPLACE);break;
		case KEY_G:editor_dispatch(GUI_TEXT_EDITOR_ACTION_FIND_NEXT);break;
		case KEY_Q:editor_dispatch(GUI_TEXT_EDITOR_ACTION_QUIT);break;
		default:break;
		}
		return;
	}
	group=lv_group_get_default();
	if(!group||lv_group_get_focused(group)!=editor_main.document)return;
	switch(code){
	case KEY_ENTER:case KEY_KPENTER:editor_newline();break;
	case KEY_PAGEUP:editor_page(-1);break;
	case KEY_PAGEDOWN:editor_page(1);break;
	case KEY_F3:editor_dispatch(GUI_TEXT_EDITOR_ACTION_FIND_NEXT);break;
	default:break;
	}
}

int editor_event(const struct window_event*event,void*opaque){
	gui_text_editor*editor=&editor_main.editor;
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)editor_main.window_id=event->window_id;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN:editor_main.touch_input=true;break;
	case WINDOW_EVENT_POINTER_BUTTON:editor_main.touch_input=false;break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		editor->focused=true;
		editor_sync_ime();
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		editor->focused=false;
		editor_main.shift=editor_main.control=editor_main.alt=false;
		editor_sync_ime();
		break;
	case WINDOW_EVENT_DESTROYED:return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(event->input.input_type!=EV_KEY)break;
		editor_track_modifier(event->input.input_code,event->input.input_value!=0);
		if(event->input.input_value&&editor->focused)editor_window_key(event->input.input_code);
		break;
	default:break;
	}
	return editor->quit_requested?AUX_LV_APP_EVENT_QUIT:AUX_LV_APP_EVENT_NONE;
}

int editor_open_initial(const char*path){
	gui_text_editor*editor=&editor_main.editor;
	if(!path)return 0;
	if(gui_text_editor_open_document(editor,path)>=0)return 0;
	if(errno!=ENOENT)return -1;
	/* A new file: the first save creates it. */
	if(strnlen(path,sizeof(editor->path))>=sizeof(editor->path)){errno=ENAMETOOLONG;return -1;}
	strlcpy(editor->path,path,sizeof(editor->path));
	return 0;
}

int editor_ui_init(const gui_text_editor_backend_ops*backend,void*opaque,unsigned output){
	memset(&editor_main,0,sizeof(editor_main));
	if(gui_wm_client_path(output,editor_main.socket_path,sizeof(editor_main.socket_path))<0)return -1;
	editor_main.window_id=WINDOW_UAPI_ID_AUTO;
	return gui_text_editor_init(&editor_main.editor,backend,opaque);
}

void editor_ui_destroy(void){
	if(editor_main.ime_visible)(void)gui_wm_client_ime_hide(editor_main.socket_path,editor_main.window_id);
	editor_main.ime_visible=false;
	if(editor_main.menu_state.dialog)aux_lv_dialog_close(editor_main.menu_state.dialog);
	editor_main.menu_state.dialog=NULL;
	if(editor_main.sync_pending)(void)lv_async_call_cancel(editor_sync,NULL);
	editor_main.sync_pending=false;
	editor_main.screen=NULL;
	editor_main.dialog=NULL;
	(void)gui_text_editor_destroy(&editor_main.editor);
}

void editor_sync_now(void){
	if(editor_main.sync_pending)(void)lv_async_call_cancel(editor_sync,NULL);
	editor_sync(NULL);
}
