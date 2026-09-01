/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<inttypes.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>

static int text_editor_draw_text(
	gui_canvas*canvas,const gui_font*font,const gui_rect*clip,
	gui_point origin,const char*text,size_t length,gui_color color
){
	gui_rect saved,intersection;
	int result=0;
	if(!length)return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(gui_rect_intersect(&saved,clip,&intersection)){
		if(gui_canvas_set_clip(canvas,&intersection)<0)return -1;
		result=gui_font_draw(
			canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
		);
	}
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int text_editor_draw_button(
	gui_canvas*canvas,const gui_font*font,const gui_theme*theme,
	const gui_rect*frame,const char*label,bool active
){
	gui_color background=active?theme->accent:theme->surface_alt;
	gui_color foreground=active?theme->accent_text:theme->foreground;
	gui_size size={0};
	gui_point origin;
	if(gui_canvas_fill_rect(canvas,frame,background)<0||
		gui_canvas_stroke_rect(canvas,frame,theme->border_width?:1,theme->border)<0||
		gui_font_measure(font,label,strlen(label),&size)<0)return -1;
	origin=(gui_point){
		.x=frame->x+(int32_t)(frame->width>size.width?
			(frame->width-size.width)/2:0),
		.y=frame->y+(int32_t)(frame->height>size.height?
			(frame->height-size.height)/2:0),
	};
	return text_editor_draw_text(
		canvas,font,frame,origin,label,strlen(label),foreground
	);
}

static int text_editor_draw_toolbar(
	const gui_text_editor*editor,gui_canvas*canvas,const text_editor_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	if(gui_canvas_fill_rect(canvas,&layout->toolbar,theme->surface)<0)return -1;
	for(size_t index=0;index<layout->toolbar_count;index++){
		const char*label=text_editor_toolbar_control_label(index);
		gui_text_editor_action action=text_editor_toolbar_control_action(index);
		bool active=(action==GUI_TEXT_EDITOR_ACTION_UNDO||
			action==GUI_TEXT_EDITOR_ACTION_REDO)&&
			text_editor_toolbar_control_enabled(editor,index);
		if(text_editor_draw_button(
			canvas,font,theme,&layout->toolbar_controls[index],label,active
		)<0)return -1;
	}
	return 0;
}

static int text_editor_draw_context_menu(
	const gui_text_editor*editor,gui_canvas*canvas,const text_editor_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	if(!editor->context_menu_visible)return 0;
	if(gui_canvas_fill_rect(canvas,&layout->context_menu,theme->surface_alt)<0||
		gui_canvas_stroke_rect(
			canvas,&layout->context_menu,theme->border_width?:1,theme->focus
		)<0)return -1;
	for(size_t index=0;index<layout->context_menu_count;index++){
		const gui_rect*item=&layout->context_menu_controls[index];
		const char*label=text_editor_context_menu_control_label(index);
		bool enabled=text_editor_context_menu_control_enabled(editor,index);
		bool focused=enabled&&editor->context_menu_focus==index;
		gui_color background=focused?theme->accent:theme->surface_alt;
		gui_color foreground=focused?theme->accent_text:
			enabled?theme->foreground:theme->muted;
		gui_point origin={
			.x=item->x+10,
			.y=item->y+(int32_t)(item->height>font->glyph_height?
				(item->height-font->glyph_height)/2U:0),
		};
		if(gui_canvas_fill_rect(canvas,item,background)<0||
			text_editor_draw_text(
				canvas,font,item,origin,label,strlen(label),foreground
			)<0)return -1;
	}
	return 0;
}

static int text_editor_draw_path(
	const gui_text_editor*editor,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	const char*path=editor->path[0]?editor->path:"Untitled";
	gui_point origin={
		.x=frame->x+8,
		.y=frame->y+(int32_t)(frame->height>font->glyph_height?
			(frame->height-font->glyph_height)/2:0),
	};
	if(gui_canvas_fill_rect(canvas,frame,theme->surface_alt)<0||
		gui_canvas_stroke_rect(canvas,frame,theme->border_width?:1,theme->border)<0)
		return -1;
	if(gui_text_editor_modified(editor)){
		if(text_editor_draw_text(
			canvas,font,frame,origin,"* ",2,theme->accent
		)<0)return -1;
		origin.x+=(int32_t)(font->advance*2U);
	}
	return text_editor_draw_text(
		canvas,font,frame,origin,path,strlen(path),theme->foreground
	);
}

static uint32_t text_editor_line_height(const gui_font*font){
	uint32_t height=(uint32_t)font->glyph_height+font->line_gap;
	return height?:1;
}

static size_t text_editor_glyph_columns(uint32_t code,size_t column){
	if(code=='\t')return TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
	return 1;
}

static bool text_editor_visible_x(int64_t x,uint64_t width,const gui_rect*frame){
	int64_t right=(int64_t)frame->x+frame->width;
	return width<=INT64_MAX&&x<right&&x+(int64_t)width>frame->x;
}

static int text_editor_draw_glyph(
	gui_canvas*canvas,const gui_font*font,const gui_theme*theme,
	const gui_rect*body,int64_t x,int32_t y,const char*text,size_t length,
	size_t columns,bool selected
){
	uint64_t pixel_width=(uint64_t)columns*font->advance;
	gui_color foreground=selected?theme->accent_text:theme->foreground;
	if(!text_editor_visible_x(x,pixel_width,body)||x<INT32_MIN||x>INT32_MAX)return 0;
	if(selected){
		gui_rect highlight={
			.x=(int32_t)x,
			.y=y,
			.width=pixel_width>UINT32_MAX?UINT32_MAX:(uint32_t)pixel_width,
			.height=text_editor_line_height(font),
		};
		if(gui_canvas_fill_rect(canvas,&highlight,theme->accent)<0)return -1;
	}
	if(length==1&&text[0]=='\t')return 0;
	return text_editor_draw_text(
		canvas,font,body,(gui_point){(int32_t)x,y},text,length,foreground
	);
}

static int text_editor_draw_line(
	const gui_text_editor*editor,gui_canvas*canvas,const gui_rect*body,
	const gui_font*font,const gui_theme*theme,size_t line,size_t*offset,
	int32_t y,size_t selection_start,size_t selection_end
){
	char number[24];
	size_t position=*offset,column=0;
	int64_t text_left=(int64_t)body->x+TEXT_EDITOR_GUTTER_WIDTH+
		TEXT_EDITOR_TEXT_PADDING-(int64_t)editor->scroll.offset_x;
	gui_rect gutter={body->x,y,TEXT_EDITOR_GUTTER_WIDTH,text_editor_line_height(font)};
	int length=snprintf(number,sizeof(number),"%zu",line+1);
	if(gui_canvas_fill_rect(canvas,&gutter,theme->surface_alt)<0)return -1;
	if(length>0&&text_editor_draw_text(
		canvas,font,&gutter,
		(gui_point){gutter.x+4,gutter.y},number,(size_t)length,theme->muted
	)<0)return -1;
	while(position<editor->document.length&&editor->document.text[position]!='\n'){
		size_t used,columns;
		uint32_t code;
		int64_t x;
		bool selected;
		if(gui_utf8_decode(
			editor->document.text+position,editor->document.length-position,
			&used,&code
		)<0)return -1;
		columns=text_editor_glyph_columns(code,column);
		x=text_left+(int64_t)((uint64_t)column*font->advance);
		selected=position<selection_end&&position+used>selection_start;
		if(text_editor_draw_glyph(
			canvas,font,theme,body,x,y,editor->document.text+position,
			used,columns,selected
		)<0)return -1;
		position+=used,column+=columns;
	}
	if(position<editor->document.length&&editor->document.text[position]=='\n'){
		if(position>=selection_start&&position<selection_end){
			int64_t x=text_left+(int64_t)((uint64_t)column*font->advance);
			if(text_editor_draw_glyph(
				canvas,font,theme,body,x,y," ",1,1,true
			)<0)return -1;
		}
		position++;
	}
	if(editor->focused&&editor->mode==GUI_TEXT_EDITOR_MODE_EDIT&&
		editor->document.cursor>=*offset&&
		(editor->document.cursor<position||
		(position==editor->document.length&&editor->document.cursor==position))){
		size_t cursor=*offset,cursor_column=0;
		while(cursor<editor->document.cursor&&editor->document.text[cursor]!='\n'){
			size_t used;
			uint32_t code;
			if(gui_utf8_decode(
				editor->document.text+cursor,editor->document.length-cursor,
				&used,&code
			)<0)return -1;
			cursor_column+=text_editor_glyph_columns(code,cursor_column);
			cursor+=used;
		}
		{
			int64_t x=text_left+(int64_t)((uint64_t)cursor_column*font->advance);
			if(text_editor_visible_x(x,2,body)&&x>=INT32_MIN&&x<=INT32_MAX){
				gui_rect caret={(int32_t)x,y,2,text_editor_line_height(font)};
				if(gui_canvas_fill_rect(canvas,&caret,theme->focus)<0)return -1;
			}
		}
	}
	*offset=position;
	return 0;
}

static int text_editor_draw_document(
	gui_text_editor*editor,gui_canvas*canvas,const gui_rect*body,
	const gui_font*font,const gui_theme*theme
){
	uint32_t line_height=text_editor_line_height(font);
	uint64_t content_width=(uint64_t)editor->max_columns*font->advance+
		TEXT_EDITOR_TEXT_PADDING*2U;
	uint64_t content_height=(uint64_t)editor->line_count*line_height+
		TEXT_EDITOR_TEXT_PADDING*2U;
	size_t first_line,offset,selection_start,selection_end,line;
	uint64_t remainder;
	int64_t y;
	int64_t bottom=(int64_t)body->y+body->height;
	if(gui_scroll_set_extents(
		&editor->scroll,content_width,content_height,
		body->width>TEXT_EDITOR_GUTTER_WIDTH?
		body->width-TEXT_EDITOR_GUTTER_WIDTH:1,body->height
	)<0||gui_text_edit_selection(
		&editor->document,&selection_start,&selection_end
	)<0)return -1;
	first_line=(size_t)(editor->scroll.offset_y/line_height);
	line=first_line;
	remainder=editor->scroll.offset_y%line_height;
	y=(int64_t)body->y+TEXT_EDITOR_TEXT_PADDING-(int64_t)remainder;
	if(gui_text_editor_offset_at(editor,first_line,0,&offset)<0)return -1;
	if(gui_canvas_fill_rect(canvas,body,theme->background)<0)return -1;
	while(line<editor->line_count&&y<bottom){
		if(y+(int64_t)line_height>body->y&&text_editor_draw_line(
			editor,canvas,body,font,theme,line,&offset,(int32_t)y,
			selection_start,selection_end
		)<0)return -1;
		else if(y+(int64_t)line_height<=body->y){
			while(offset<editor->document.length&&editor->document.text[offset++]!='\n');
		}
		line++,y+=line_height;
	}
	return 0;
}

static int text_editor_draw_status(
	const gui_text_editor*editor,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	char text[GUI_TEXT_EDITOR_STATUS_MAX+96];
	size_t line=0,column=0;
	(void)gui_text_editor_cursor_position(editor,&line,&column);
	snprintf(text,sizeof(text),"%zu:%zu  %zu bytes%s  %s",
		line+1,column+1,editor->document.length,
		gui_text_editor_modified(editor)?"  Modified":"",editor->status);
	if(gui_canvas_fill_rect(canvas,frame,theme->surface_alt)<0)return -1;
	return text_editor_draw_text(
		canvas,font,frame,(gui_point){frame->x+8,frame->y+7},
		text,strlen(text),editor->status_code?GUI_COLOR(218,76,76,255):theme->muted
	);
}

static int text_editor_draw_prompt(
	const gui_text_editor*editor,gui_canvas*canvas,const text_editor_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	const char*label=text_editor_prompt_label(editor->mode);
	const char*primary=text_editor_dialog_primary_label(editor->mode);
	const gui_rect*field=&layout->dialog_field;
	size_t start,end,cursor_column,columns;
	uint32_t inner_width=field->width>8U?field->width-8U:1U;
	columns=font->advance?inner_width/font->advance:1U;
	text_editor_prompt_view(editor,columns,&start,&end,&cursor_column);
	if(gui_canvas_fill_rect(canvas,&layout->dialog,theme->surface_alt)<0||
		gui_canvas_stroke_rect(
			canvas,&layout->dialog,theme->border_width?:1,theme->focus
		)<0||
		text_editor_draw_text(
			canvas,font,&layout->dialog,
			(gui_point){layout->dialog.x+12,layout->dialog.y+12},
			label,strlen(label),theme->foreground
		)<0||gui_canvas_fill_rect(canvas,field,theme->background)<0||
		gui_canvas_stroke_rect(
			canvas,field,theme->border_width?:1,theme->border
		)<0)return -1;
	if(text_editor_draw_text(
		canvas,font,field,
		(gui_point){field->x+4,field->y+7},
		editor->prompt.text+start,end-start,theme->foreground
	)<0)return -1;
	{
		int64_t x=(int64_t)field->x+4+(int64_t)((uint64_t)cursor_column*font->advance);
		if(x>=field->x&&x<(int64_t)field->x+field->width){
			gui_rect caret={(int32_t)x,field->y+4,2,field->height>8?field->height-8:1};
			if(gui_canvas_fill_rect(canvas,&caret,theme->focus)<0)return -1;
		}
	}
	if(text_editor_draw_button(
		canvas,font,theme,&layout->dialog_cancel,"Cancel",false
	)<0)return -1;
	if(editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH&&text_editor_draw_button(
		canvas,font,theme,&layout->dialog_secondary,"All",false
	)<0)return -1;
	return text_editor_draw_button(
		canvas,font,theme,&layout->dialog_primary,primary,true
	);
}

static int text_editor_draw_confirmation(
	gui_canvas*canvas,const text_editor_layout*layout,const gui_font*font,
	const gui_theme*theme
){
	if(gui_canvas_fill_rect(canvas,&layout->dialog,theme->surface_alt)<0||
		gui_canvas_stroke_rect(
			canvas,&layout->dialog,theme->border_width?:1,theme->focus
		)<0||
		text_editor_draw_text(
			canvas,font,&layout->dialog,
			(gui_point){layout->dialog.x+14,layout->dialog.y+16},
			"Unsaved changes",15,theme->foreground
		)<0||text_editor_draw_text(
			canvas,font,&layout->dialog,
			(gui_point){layout->dialog.x+14,layout->dialog.y+40},
			"Save changes before continuing?",31,theme->muted
		)<0||text_editor_draw_button(
			canvas,font,theme,&layout->dialog_cancel,"Cancel",false
		)<0||text_editor_draw_button(
			canvas,font,theme,&layout->dialog_secondary,"Discard",false
		)<0)return -1;
	return text_editor_draw_button(
		canvas,font,theme,&layout->dialog_primary,"Save",true
	);
}

int gui_text_editor_render(
	gui_text_editor*editor,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	text_editor_layout layout;
	gui_rect saved,clip;
	int result=0;
	if(!editor||!gui_canvas_valid(canvas)||!frame||!theme||
		frame->width<240||frame->height<160){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	if(!font||(!font->glyph&&!font->rasterize)||!font->glyph_width||
		!font->glyph_height||!font->advance){errno=EINVAL;return -1;}
	if(text_editor_layout_build(editor,frame,font,&layout)<0)return -1;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,frame,theme->background)<0||
		text_editor_draw_toolbar(editor,canvas,&layout,font,theme)<0||
		text_editor_draw_path(editor,canvas,&layout.path,font,theme)<0||
		text_editor_draw_document(editor,canvas,&layout.body,font,theme)<0||
		text_editor_draw_status(editor,canvas,&layout.status,font,theme)<0){
		result=-1;
		goto out;
	}
	if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
		result=text_editor_draw_confirmation(canvas,&layout,font,theme);
	else if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)
		result=text_editor_draw_prompt(editor,canvas,&layout,font,theme);
	else result=text_editor_draw_context_menu(
		editor,canvas,&layout,font,theme
	);
out:
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
