/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<misc/lv_area_private.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define EDITOR_FONT_PX 16U
/* The longest piece of a line drawn at once, past the right edge it is cut. */
#define EDITOR_LINE_BYTES 4096U

static void surface_dispatch(text_editor_surface*surface,gui_text_editor_action action){
	(void)gui_text_editor_dispatch(surface->editor,action,NULL);
	surface->changed(true,surface->opaque);
}

/* Where a column of a line falls: glyph advances, with tabs to the next stop. */
static int32_t surface_x_of(const text_editor_surface*surface,size_t line_start,size_t target){
	const gui_text_edit*document=&surface->editor->document;
	size_t offset=line_start,column=0;
	int32_t x=0;
	while(offset<target&&offset<document->length&&document->text[offset]!='\n'){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(document->text+offset,document->length-offset,&used,&code)<0)break;
		if(code=='\t'){
			size_t stop=TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
			x+=(int32_t)stop*surface->space_width;
		}else if(code!='\r')x+=lv_font_get_glyph_width(surface->font,code,0);
		column++;
		offset+=used;
	}
	return x;
}

/* The offset nearest a horizontal position within a line. */
static size_t surface_offset_at_x(const text_editor_surface*surface,size_t line_start,int32_t x){
	const gui_text_edit*document=&surface->editor->document;
	size_t offset=line_start,column=0;
	int32_t left=0;
	while(offset<document->length&&document->text[offset]!='\n'){
		size_t used;
		uint32_t code;
		int32_t width;
		if(gui_utf8_decode(document->text+offset,document->length-offset,&used,&code)<0)break;
		if(code=='\t')
			width=(int32_t)(TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS)*surface->space_width;
		else width=code=='\r'?0:lv_font_get_glyph_width(surface->font,code,0);
		if(x<left+width/2)break;
		left+=width;
		column++;
		offset+=used;
	}
	return offset;
}

static size_t surface_line_end(const text_editor_surface*surface,size_t start){
	const gui_text_edit*document=&surface->editor->document;
	const char*newline=start<document->length?
		memchr(document->text+start,'\n',document->length-start):NULL;
	return newline?(size_t)(newline-document->text):document->length;
}

/* The document offset under a point of the screen. */
static size_t surface_offset_at_point(const text_editor_surface*surface,const lv_point_t*point){
	gui_text_editor*editor=surface->editor;
	lv_area_t area;
	int32_t y,x;
	size_t line,start;
	lv_obj_get_coords(surface->obj,&area);
	y=point->y-area.y1+lv_obj_get_scroll_y(surface->obj);
	x=point->x-area.x1-surface->gutter-surface->text_pad+lv_obj_get_scroll_x(surface->obj);
	line=y<0?0:(size_t)(y/surface->line_height);
	if(line>=editor->line_count)line=editor->line_count?editor->line_count-1U:0;
	if(gui_text_editor_offset_at(editor,line,0,&start)<0)return editor->document.cursor;
	return surface_offset_at_x(surface,start,x);
}

static void surface_fill(lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,int32_t y2,lv_color_t color,lv_opa_t opa){
	lv_draw_rect_dsc_t rect;
	lv_area_t area={x1,y1,x2,y2};
	if(x2<x1||y2<y1)return;
	lv_draw_rect_dsc_init(&rect);
	rect.bg_color=color;
	rect.bg_opa=opa;
	lv_draw_rect(layer,&rect,&area);
}

static void surface_text(
	const text_editor_surface*surface,lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,
	const char*text,lv_color_t color,lv_text_align_t align
){
	lv_draw_label_dsc_t label;
	lv_area_t area={x1,y1,x2,y1+surface->line_height-1};
	lv_draw_label_dsc_init(&label);
	label.font=surface->font;
	label.color=color;
	label.text=text;
	/* The buffer is reused for the next line before the task draws. */
	label.text_local=1;
	label.align=align;
	label.flag=LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer,&label,&area);
}

/* A line as it shows: tabs as spaces to their stops, up to the visible right edge. */
static void surface_visible_line(
	const text_editor_surface*surface,size_t start,size_t end,int32_t right,char*buffer,size_t size
){
	const gui_text_edit*document=&surface->editor->document;
	size_t offset=start,column=0,used_bytes=0;
	int32_t x=0;
	while(offset<end&&x<=right&&used_bytes+8U<size){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(document->text+offset,end-offset,&used,&code)<0)break;
		if(code=='\t'){
			size_t stop=TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
			for(size_t space=0;space<stop;space++)buffer[used_bytes++]=' ';
			x+=(int32_t)stop*surface->space_width;
		}else if(code!='\r'){
			memcpy(buffer+used_bytes,document->text+offset,used);
			used_bytes+=used;
			x+=lv_font_get_glyph_width(surface->font,code,0);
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
static void surface_draw(lv_event_t*event){
	text_editor_surface*surface=lv_event_get_user_data(event);
	gui_text_editor*editor=surface->editor;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_layer_t*layer=lv_event_get_layer(event);
	lv_obj_t*obj=lv_event_get_target(event);
	lv_area_t area,clip;
	int32_t scroll_x=lv_obj_get_scroll_x(obj);
	int32_t scroll_y=lv_obj_get_scroll_y(obj);
	int32_t text_x,width;
	size_t first,last,offset,selection_start,selection_end,cursor=editor->document.cursor;
	char*buffer=malloc(EDITOR_LINE_BYTES);
	char number[24];
	if(!buffer)return;
	lv_obj_get_coords(obj,&area);
	width=lv_area_get_width(&area);
	if(gui_text_edit_selection(&editor->document,&selection_start,&selection_end)<0)
		selection_start=selection_end=cursor;
	first=scroll_y>0?(size_t)(scroll_y/surface->line_height):0;
	last=first+(size_t)(lv_area_get_height(&area)/surface->line_height)+2U;
	if(last>editor->line_count)last=editor->line_count;
	if(first>=last||gui_text_editor_offset_at(editor,first,0,&offset)<0){
		free(buffer);
		return;
	}
	surface_fill(layer,area.x1,area.y1,area.x1+surface->gutter-1,area.y2,scheme->surface_container_low,LV_OPA_COVER);
	text_x=area.x1+surface->gutter+surface->text_pad-scroll_x;
	for(size_t line=first;line<last;line++){
		size_t end=surface_line_end(surface,offset);
		int32_t y=area.y1+(int32_t)line*surface->line_height-scroll_y;
		bool cursor_line=cursor>=offset&&cursor<=end;
		snprintf(number,sizeof(number),"%zu",line+1U);
		surface_text(
			surface,layer,area.x1,y,area.x1+surface->gutter-surface->text_pad,number,
			cursor_line?scheme->on_surface:scheme->outline,LV_TEXT_ALIGN_RIGHT
		);
		clip=layer->_clip_area;
		if(lv_area_intersect(
			&layer->_clip_area,&clip,
			&(lv_area_t){area.x1+surface->gutter,area.y1,area.x2,area.y2}
		)){
			if(cursor_line&&selection_start==selection_end)
				surface_fill(
					layer,area.x1+surface->gutter,y,area.x2,y+surface->line_height-1,
					scheme->surface_container,LV_OPA_COVER
				);
			if(selection_start<selection_end&&selection_start<=end&&selection_end>offset){
				size_t from=selection_start>offset?selection_start:offset;
				size_t to=selection_end<end?selection_end:end;
				int32_t right=text_x+surface_x_of(surface,offset,to)-1;
				/* A selected line break shows as a space past the end. */
				if(selection_end>end)right+=surface->space_width;
				surface_fill(
					layer,text_x+surface_x_of(surface,offset,from),y,right,y+surface->line_height-1,
					scheme->primary_container,LV_OPA_80
				);
			}
			surface_visible_line(surface,offset,end,scroll_x+width,buffer,EDITOR_LINE_BYTES);
			if(buffer[0])surface_text(
				surface,layer,text_x,y,text_x+width+scroll_x,buffer,scheme->on_surface,LV_TEXT_ALIGN_LEFT
			);
			if(cursor_line){
				int32_t x=text_x+surface_x_of(surface,offset,cursor);
				surface_fill(layer,x,y+1,x+aux_m3_dp(2)-1,y+surface->line_height-2,scheme->primary,LV_OPA_COVER);
			}
		}
		layer->_clip_area=clip;
		offset=end+1U;
	}
	free(buffer);
}

/* Scroll just enough to show the cursor. */
static void surface_reveal(text_editor_surface*surface){
	gui_text_editor*editor=surface->editor;
	size_t line,column,start;
	int32_t x,y,view_w,view_h,scroll_x,scroll_y;
	if(gui_text_editor_cursor_position(editor,&line,&column)<0||
		gui_text_editor_offset_at(editor,line,0,&start)<0)return;
	lv_obj_update_layout(surface->obj);
	y=(int32_t)line*surface->line_height;
	x=surface_x_of(surface,start,editor->document.cursor)+surface->text_pad;
	view_w=lv_obj_get_content_width(surface->obj)-surface->gutter;
	view_h=lv_obj_get_content_height(surface->obj);
	scroll_x=lv_obj_get_scroll_x(surface->obj);
	scroll_y=lv_obj_get_scroll_y(surface->obj);
	if(y<scroll_y)scroll_y=y;
	else if(y+surface->line_height>scroll_y+view_h)scroll_y=y+surface->line_height-view_h;
	if(x<scroll_x+surface->text_pad)scroll_x=x-surface->text_pad*4;
	else if(x+surface->text_pad>scroll_x+view_w)scroll_x=x-view_w+surface->text_pad*4;
	if(scroll_x<0)scroll_x=0;
	if(scroll_y<0)scroll_y=0;
	lv_obj_scroll_to(surface->obj,scroll_x,scroll_y,LV_ANIM_OFF);
}

static void surface_set_cursor_at(text_editor_surface*surface,bool extend){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	(void)gui_text_editor_set_cursor(surface->editor,surface_offset_at_point(surface,&point),extend);
	surface->changed(false,surface->opaque);
}

/* The word under the finger, which then drags out the selection as a mouse does. */
static void surface_select_word_at(text_editor_surface*surface){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	(void)gui_text_edit_select_word(&surface->editor->document,surface_offset_at_point(surface,&point));
	surface->editor->preferred_column_valid=false;
	surface->changed(false,surface->opaque);
}

/* A second tap soon after and close to the first one. */
static bool surface_double_tap(text_editor_surface*surface){
	lv_point_t point;
	lv_indev_t*indev=lv_indev_active();
	uint32_t now=lv_tick_get(),last=surface->tap_time;
	bool twice;
	if(!indev)return false;
	lv_indev_get_point(indev,&point);
	twice=last&&now-last<=300U&&
		LV_ABS(point.x-surface->tap_point.x)<=surface->line_height&&
		LV_ABS(point.y-surface->tap_point.y)<=surface->line_height;
	surface->tap_time=twice?0:now,surface->tap_point=point;
	return twice;
}

/*
 * A mouse drag selects, so the document stops scrolling under it while a
 * button is down. As on Android, a finger drag scrolls and a tap places the
 * cursor; a long press or a double tap selects a word, and a long press
 * then drags the selection out.
 */
static void surface_pointer(lv_event_t*event){
	text_editor_surface*surface=lv_event_get_user_data(event);
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev=lv_indev_active();
	/* Enter on the keypad presses the focused object too; only a pointer places the cursor. */
	if(!indev||lv_indev_get_type(indev)!=LV_INDEV_TYPE_POINTER)return;
	switch(code){
	case LV_EVENT_PRESSED:
		lv_group_focus_obj(surface->obj);
		if(surface->touch_input)break;
		lv_obj_remove_flag(surface->obj,LV_OBJ_FLAG_SCROLLABLE);
		surface->dragging=true;
		surface_set_cursor_at(surface,surface->shift);
		break;
	case LV_EVENT_LONG_PRESSED:
		if(!surface->touch_input||surface->dragging)break;
		lv_obj_remove_flag(surface->obj,LV_OBJ_FLAG_SCROLLABLE);
		surface->dragging=true;
		surface_select_word_at(surface);
		break;
	case LV_EVENT_PRESSING:
		if(surface->dragging)surface_set_cursor_at(surface,true);
		break;
	case LV_EVENT_SHORT_CLICKED:
		if(!surface->touch_input)break;
		if(surface_double_tap(surface))surface_select_word_at(surface);
		else surface_set_cursor_at(surface,false);
		break;
	case LV_EVENT_RELEASED:
	case LV_EVENT_PRESS_LOST:
		if(!surface->dragging)break;
		surface->dragging=false;
		lv_obj_add_flag(surface->obj,LV_OBJ_FLAG_SCROLLABLE);
		break;
	default:break;
	}
}

static void surface_insert(text_editor_surface*surface,const char*text,size_t length){
	(void)gui_text_editor_insert(surface->editor,text,length);
	surface->changed(true,surface->opaque);
}

/* A new line keeps the indentation of the one it splits. */
static void surface_newline(text_editor_surface*surface){
	const gui_text_edit*document=&surface->editor->document;
	size_t start=document->cursor,indent=0;
	char*text;
	while(start&&document->text[start-1]!='\n')start--;
	while(start+indent<document->cursor&&
		(document->text[start+indent]==' '||document->text[start+indent]=='\t'))indent++;
	if(!(text=malloc(indent+1U)))return;
	text[0]='\n';
	memcpy(text+1,document->text+start,indent);
	surface_insert(surface,text,indent+1U);
	free(text);
}

static size_t surface_encode(uint32_t code,char text[4]){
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
static void surface_key(lv_event_t*event){
	text_editor_surface*surface=lv_event_get_user_data(event);
	gui_text_editor*editor=surface->editor;
	uint32_t key=lv_event_get_key(event);
	bool word=surface->control,extend=surface->shift;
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
		if(key<' '||key==0x7fU||key>0x10ffffU||surface->control||surface->alt)return;
		{
			char text[4];
			surface_insert(surface,text,surface_encode(key,text));
		}
		return;
	}
	surface->changed(true,surface->opaque);
}

static void surface_scrolled(lv_event_t*event){
	lv_obj_invalidate(lv_event_get_target(event));
}

static void surface_deleted(lv_event_t*event){
	text_editor_surface*surface=lv_event_get_user_data(event);
	if(surface->obj==lv_event_get_target(event))surface->obj=surface->extent=NULL;
}

int text_editor_surface_init(text_editor_surface*surface,gui_text_editor*editor,unsigned output){
	if(gui_wm_client_path(output,surface->socket_path,sizeof(surface->socket_path))<0)return -1;
	surface->window_id=WINDOW_UAPI_ID_AUTO;
	surface->editor=editor;
	return 0;
}

lv_obj_t*text_editor_surface_create(text_editor_surface*surface,lv_obj_t*parent){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*obj=lv_obj_create(parent);
	if(!obj)return NULL;
	surface->obj=obj;
	surface->dragging=false;
	surface->font=aux_lv_font_mono_px(EDITOR_FONT_PX);
	surface->line_height=lv_font_get_line_height(surface->font)+aux_m3_dp(4);
	surface->space_width=lv_font_get_glyph_width(surface->font,' ',0)?:1;
	surface->text_pad=aux_m3_dp(12);
	lv_obj_set_style_bg_color(obj,scheme->surface,0);
	lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
	lv_obj_set_style_border_side(obj,LV_BORDER_SIDE_TOP,0);
	lv_obj_set_style_border_width(obj,1,0);
	lv_obj_set_style_border_color(obj,scheme->outline_variant,0);
	lv_obj_set_scrollbar_mode(obj,LV_SCROLLBAR_MODE_ACTIVE);
	lv_obj_add_event_cb(obj,surface_draw,LV_EVENT_DRAW_MAIN,surface);
	lv_obj_add_event_cb(obj,surface_scrolled,LV_EVENT_SCROLL,surface);
	lv_obj_add_event_cb(obj,surface_pointer,LV_EVENT_ALL,surface);
	lv_obj_add_event_cb(obj,surface_key,LV_EVENT_KEY,surface);
	lv_obj_add_event_cb(obj,surface_deleted,LV_EVENT_DELETE,surface);
	lv_group_add_obj(lv_group_get_default(),obj);
	(void)aux_lv_set_accessible_name(obj,_("Document"));
	surface->extent=lv_obj_create(obj);
	lv_obj_remove_flag(surface->extent,LV_OBJ_FLAG_CLICKABLE);
	return obj;
}

void text_editor_surface_refresh(text_editor_surface*surface,bool reveal){
	gui_text_editor*editor=surface->editor;
	size_t digits=1;
	if(!surface->obj)return;
	for(size_t count=editor->line_count;count>=10U;count/=10U)digits++;
	surface->gutter=(int32_t)(digits+1U)*lv_font_get_glyph_width(surface->font,'0',0)+surface->text_pad*2;
	/* The extent gives the scroll range; the text is drawn, not laid out. */
	lv_obj_set_size(
		surface->extent,
		surface->gutter+surface->text_pad*2+(int32_t)(editor->max_columns+1U)*surface->space_width,
		(int32_t)editor->line_count*surface->line_height+surface->line_height
	);
	if(reveal)surface_reveal(surface);
	lv_obj_invalidate(surface->obj);
}

void text_editor_surface_sync_ime(text_editor_surface*surface){
	const gui_text_editor*editor=surface->editor;
	bool requested=editor->focused&&!editor->quit_requested&&
		editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&surface->window_id!=WINDOW_UAPI_ID_AUTO;
	if(requested==surface->ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(surface->socket_path,surface->window_id);
	else (void)gui_wm_client_ime_hide(surface->socket_path,surface->window_id);
	surface->ime_visible=requested;
}

void text_editor_surface_release(text_editor_surface*surface){
	if(surface->ime_visible)(void)gui_wm_client_ime_hide(surface->socket_path,surface->window_id);
	surface->ime_visible=false;
}

static void surface_track_modifier(text_editor_surface*surface,uint16_t code,bool down){
	switch(code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:surface->shift=down;break;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:surface->control=down;break;
	case KEY_LEFTALT:case KEY_RIGHTALT:surface->alt=down;break;
	default:break;
	}
}

static void surface_page(text_editor_surface*surface,int direction){
	int32_t rows=lv_obj_get_content_height(surface->obj)/(surface->line_height?:1);
	for(int32_t row=1;row<rows;row++)
		(void)gui_text_editor_move_vertical(surface->editor,direction,surface->shift);
	surface->changed(true,surface->opaque);
}

/* Keys the window handles itself: shortcuts, and those LVGL keeps for focus. */
static void surface_window_key(text_editor_surface*surface,uint16_t code){
	gui_text_editor*editor=surface->editor;
	lv_group_t*group;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT){
		if(code==KEY_ESC){
			(void)text_editor_activate_control(editor,TEXT_EDITOR_DIALOG_CANCEL);
			surface->changed(false,surface->opaque);
		}
		return;
	}
	if(surface->control){
		switch(code){
		case KEY_I:
			group=lv_group_get_default();
			if(surface->shift&&group&&
				lv_group_get_focused(group)==surface->obj)
				surface_insert(surface,"\t",1);
			break;
		case KEY_N:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_NEW);break;
		case KEY_O:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_OPEN);break;
		case KEY_S:surface_dispatch(surface,surface->shift?GUI_TEXT_EDITOR_ACTION_SAVE_AS:GUI_TEXT_EDITOR_ACTION_SAVE);break;
		case KEY_Z:surface_dispatch(surface,surface->shift?GUI_TEXT_EDITOR_ACTION_REDO:GUI_TEXT_EDITOR_ACTION_UNDO);break;
		case KEY_Y:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_REDO);break;
		case KEY_X:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_CUT);break;
		case KEY_C:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_COPY);break;
		case KEY_V:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_PASTE);break;
		case KEY_A:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_SELECT_ALL);break;
		case KEY_F:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_FIND);break;
		case KEY_H:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_REPLACE);break;
		case KEY_G:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_FIND_NEXT);break;
		case KEY_Q:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_QUIT);break;
		default:break;
		}
		return;
	}
	group=lv_group_get_default();
	if(!group||lv_group_get_focused(group)!=surface->obj)return;
	switch(code){
	case KEY_ENTER:case KEY_KPENTER:surface_newline(surface);break;
	case KEY_PAGEUP:surface_page(surface,-1);break;
	case KEY_PAGEDOWN:surface_page(surface,1);break;
	case KEY_F3:surface_dispatch(surface,GUI_TEXT_EDITOR_ACTION_FIND_NEXT);break;
	default:break;
	}
}

void text_editor_surface_event(text_editor_surface*surface,const struct window_event*event){
	gui_text_editor*editor=surface->editor;
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)surface->window_id=event->window_id;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN:surface->touch_input=true;break;
	case WINDOW_EVENT_POINTER_BUTTON:surface->touch_input=false;break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		editor->focused=true;
		text_editor_surface_sync_ime(surface);
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		editor->focused=false;
		surface->shift=surface->control=surface->alt=false;
		text_editor_surface_sync_ime(surface);
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(event->input.input_type!=EV_KEY)break;
		surface_track_modifier(surface,event->input.input_code,event->input.input_value!=0);
		if(event->input.input_value&&editor->focused)surface_window_key(surface,event->input.input_code);
		break;
	default:break;
	}
}

void text_editor_answer(
	gui_text_editor*editor,text_editor_dialog_control control,const char*text
){
	bool uses_text=control==TEXT_EDITOR_DIALOG_PRIMARY?editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:
		control==TEXT_EDITOR_DIALOG_SECONDARY&&editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH;
	/* Without the text the user typed, the button would act on an older one. */
	if(uses_text&&(!text||text_editor_prompt_set(editor,text,strlen(text))<0))control=TEXT_EDITOR_DIALOG_CANCEL;
	if(text_editor_activate_control(editor,control)<0&&editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)
		(void)gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL);
}

const char*text_editor_name(const gui_text_editor*editor){
	const char*path=editor->path;
	const char*name=strrchr(path,'/');
	if(!path[0])return _("Untitled");
	return name&&name[1]?name+1:path;
}

void text_editor_position(gui_text_editor*editor,char*buffer,size_t size){
	size_t line=0,column=0;
	if(gui_text_editor_cursor_position(editor,&line,&column)<0){
		buffer[0]=0;
		return;
	}
	snprintf(buffer,size,"%s %zu, %s %zu",_("Ln"),line+1U,_("Col"),column+1U);
}

int text_editor_open_path(gui_text_editor*editor,const char*path){
	if(gui_text_editor_open_document(editor,path)>=0)return 0;
	if(errno!=ENOENT)return -1;
	/* A new file: the first save creates it. */
	if(strnlen(path,sizeof(editor->path))>=sizeof(editor->path)){errno=ENAMETOOLONG;return -1;}
	strlcpy(editor->path,path,sizeof(editor->path));
	return 0;
}
