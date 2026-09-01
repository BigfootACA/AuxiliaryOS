/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static int file_manager_draw_text(
	gui_canvas*canvas,const gui_font*font,const gui_rect*clip,
	gui_point origin,const char*text,gui_color color
){
	gui_rect saved,intersection;
	int result=0;
	if(!text||!text[0])return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(gui_rect_intersect(&saved,clip,&intersection)){
		if(gui_canvas_set_clip(canvas,&intersection)<0)return -1;
		result=gui_font_draw(
			canvas,origin,font,text,strlen(text),color,GUI_COLOR_TRANSPARENT
		);
	}
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int file_manager_draw_button(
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
		frame->x+(int32_t)((frame->width>size.width?(frame->width-size.width)/2:0)),
		frame->y+(int32_t)((frame->height>size.height?(frame->height-size.height)/2:0)),
	};
	return file_manager_draw_text(canvas,font,frame,origin,label,foreground);
}

static int file_manager_draw_toolbar(
	gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	for(size_t index=0;index<layout->toolbar_count;index++){
		const file_manager_control*control=file_manager_toolbar_control(index);
		if(file_manager_draw_button(
			canvas,font,theme,&layout->toolbar_controls[index],
			gui_i18n_tr(control->label),file_manager_control_selected(manager,control)
		)<0)return -1;
	}
	return 0;
}

static int file_manager_draw_action_menu(
	gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	if(!manager->actions_menu_visible)return 0;
	if(gui_canvas_fill_rect(canvas,&layout->action_menu,theme->surface_alt)<0||
		gui_canvas_stroke_rect(
			canvas,&layout->action_menu,theme->border_width?:1,theme->focus
		)<0)return -1;
	for(size_t index=0;index<layout->action_menu_count;index++){
		const file_manager_control*control=file_manager_action_menu_control(index);
		if(file_manager_draw_button(
			canvas,font,theme,&layout->action_menu_controls[index],
			gui_i18n_tr(control->label),manager->actions_menu_focus==index||
				file_manager_control_selected(manager,control)
		)<0)return -1;
	}
	return 0;
}

static int file_manager_draw_path(
	const gui_file_manager*manager,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	gui_point origin={
		frame->x+(int32_t)theme->padding,
		frame->y+(int32_t)((frame->height>font->glyph_height?
			(frame->height-font->glyph_height)/2:0)),
	};
	if(gui_canvas_fill_rect(canvas,frame,theme->surface)<0||
		gui_canvas_stroke_rect(canvas,frame,theme->border_width?:1,theme->border)<0)
		return -1;
	return file_manager_draw_text(
		canvas,font,frame,origin,manager->current_path,theme->foreground
	);
}

static const char*file_manager_type_name(gui_file_manager_entry_type type){
	switch(type){
	case GUI_FILE_MANAGER_ENTRY_FILE:return "File";
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:return "Folder";
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:return "Link";
	case GUI_FILE_MANAGER_ENTRY_DEVICE:return "Device";
	case GUI_FILE_MANAGER_ENTRY_FIFO:return "FIFO";
	case GUI_FILE_MANAGER_ENTRY_SOCKET:return "Socket";
	case GUI_FILE_MANAGER_ENTRY_UNKNOWN:return "Unknown";
	}
	return "Unknown";
}

static void file_manager_format_size(uint64_t size,char*text,size_t length){
	static const char units[]="BKMGTPE";
	unsigned unit=0;
	uint64_t value=size,remainder=0;
	while(value>=1024&&unit+1<sizeof(units)-1){
		remainder=value%1024,value/=1024,unit++;
	}
	if(!unit)snprintf(text,length,"%llu B",(unsigned long long)value);
	else snprintf(text,length,"%llu.%u %ciB",(unsigned long long)value,
		(unsigned)((remainder*10)/1024),units[unit]);
}

static int file_manager_draw_entry_icon(
	gui_canvas*canvas,const gui_rect*frame,gui_file_manager_entry_type type,
	const gui_theme*theme
){
	gui_rect body={frame->x,frame->y+4,20,14};
	gui_color color=type==GUI_FILE_MANAGER_ENTRY_DIRECTORY?
		GUI_COLOR(244,190,68,255):GUI_COLOR(132,180,226,255);
	if(type==GUI_FILE_MANAGER_ENTRY_DIRECTORY){
		gui_rect tab={frame->x+2,frame->y,9,6};
		if(gui_canvas_fill_rect(canvas,&tab,color)<0)return -1;
	}
	if(gui_canvas_fill_rect(canvas,&body,color)<0)return -1;
	return gui_canvas_stroke_rect(canvas,&body,1,theme->border);
}

static int file_manager_draw_list_header(
	const gui_file_manager*manager,gui_canvas*canvas,
	const file_manager_layout*layout,const gui_font*font,const gui_theme*theme
){
	char label[64];
	gui_rect header={
		layout->content.x,layout->content.y,layout->content.width,
		layout->content.height<FILE_MANAGER_HEADER_HEIGHT?
			layout->content.height:FILE_MANAGER_HEADER_HEIGHT,
	};
	if(gui_canvas_fill_rect(canvas,&header,theme->surface_alt)<0)return -1;
	for(size_t index=0;index<layout->list_header_count;index++){
		gui_file_manager_sort_field field=(gui_file_manager_sort_field)index;
		const char*text=gui_i18n_tr(file_manager_sort_label(field));
		gui_color color=theme->muted;
		if(manager->model.sort_field==field){
			snprintf(
				label,sizeof(label),"%s %c",text,
				manager->model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING?'^':'v'
			);
			text=label,color=theme->foreground;
		}
		if(file_manager_draw_text(
			canvas,font,&layout->list_header_controls[index],
			(gui_point){layout->list_header_controls[index].x+8,header.y+8},text,color
		)<0)return -1;
	}
	return 0;
}

static int file_manager_draw_list_row(
	gui_canvas*canvas,const gui_rect*row,const gui_file_manager_entry*entry,
	const gui_font*font,const gui_theme*theme
){
	const uint32_t size_width=100,type_width=80,modified_width=132;
	gui_color background=entry->selected?theme->accent:theme->surface;
	gui_color foreground=entry->selected?theme->accent_text:theme->foreground;
	gui_rect icon={row->x+8,row->y+5,20,18};
	gui_rect name={row->x+36,row->y,row->width,row->height};
	gui_rect size=*row,type=*row,modified=*row;
	char size_text[32],modified_text[32];
	if(row->width>size_width+type_width+modified_width+36){
		name.width=row->width-size_width-type_width-modified_width-36;
		size.x=row->x+(int32_t)(row->width-size_width-type_width-modified_width);
		size.width=size_width;
		type.x=size.x+(int32_t)size.width,type.width=type_width;
		modified.x=type.x+(int32_t)type.width,modified.width=modified_width;
	}
	if(gui_canvas_fill_rect(canvas,row,background)<0||
		file_manager_draw_entry_icon(canvas,&icon,entry->type,theme)<0)return -1;
	file_manager_format_size(entry->size,size_text,sizeof(size_text));
	snprintf(modified_text,sizeof(modified_text),"%lld",(long long)entry->modified);
	if(file_manager_draw_text(canvas,font,&name,(gui_point){name.x,name.y+10},
		entry->name,foreground)<0)return -1;
	if(file_manager_draw_text(canvas,font,&size,(gui_point){size.x+8,size.y+10},
		size_text,foreground)<0)return -1;
	if(file_manager_draw_text(canvas,font,&type,(gui_point){type.x+8,type.y+10},
		file_manager_type_name(entry->type),foreground)<0)return -1;
	return file_manager_draw_text(canvas,font,&modified,
		(gui_point){modified.x+8,modified.y+10},modified_text,foreground);
}

static int file_manager_draw_list(
	gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	const gui_rect*frame=&layout->content;
	uint32_t header_height=frame->height<FILE_MANAGER_HEADER_HEIGHT?
		frame->height:FILE_MANAGER_HEADER_HEIGHT;
	gui_rect body={frame->x,frame->y+(int32_t)header_height,
		frame->width,frame->height-header_height};
	uint64_t content_height,first,remainder;
	int64_t y,bottom;
	if(manager->model.count>UINT64_MAX/FILE_MANAGER_ROW_HEIGHT){errno=EOVERFLOW;return -1;}
	content_height=(uint64_t)manager->model.count*FILE_MANAGER_ROW_HEIGHT;
	if(gui_scroll_set_extents(&manager->model.scroll,body.width,content_height,
		body.width,body.height)<0||file_manager_draw_list_header(
		manager,canvas,layout,font,theme
	)<0)return -1;
	first=manager->model.scroll.offset_y/FILE_MANAGER_ROW_HEIGHT;
	remainder=manager->model.scroll.offset_y%FILE_MANAGER_ROW_HEIGHT;
	y=(int64_t)body.y-(int64_t)remainder;
	bottom=(int64_t)body.y+body.height;
	for(uint64_t index=first;index<manager->model.count&&y<bottom;
		index++,y+=FILE_MANAGER_ROW_HEIGHT){
		gui_rect row={body.x,(int32_t)y,body.width,FILE_MANAGER_ROW_HEIGHT};
		if(file_manager_draw_list_row(
			canvas,&row,&manager->model.entries[index],font,theme
		)<0)return -1;
	}
	return 0;
}

static int file_manager_draw_grid_tile(
	gui_canvas*canvas,const gui_rect*tile,const gui_file_manager_entry*entry,
	const gui_font*font,const gui_theme*theme
){
	gui_rect icon={tile->x+(int32_t)((tile->width-20)/2),tile->y+10,20,18};
	gui_rect label={tile->x+4,tile->y+38,tile->width-8,tile->height-42};
	gui_color background=entry->selected?theme->accent:theme->surface;
	gui_color foreground=entry->selected?theme->accent_text:theme->foreground;
	if(gui_canvas_fill_rect(canvas,tile,background)<0||
		file_manager_draw_entry_icon(canvas,&icon,entry->type,theme)<0)return -1;
	return file_manager_draw_text(canvas,font,&label,
		(gui_point){label.x,label.y},entry->name,foreground);
}

static int file_manager_draw_grid(
	gui_file_manager*manager,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	uint64_t columns=frame->width/FILE_MANAGER_TILE_WIDTH;
	uint64_t rows,content_height,first_row,remainder,index;
	int64_t y,bottom;
	if(!columns)columns=1;
	rows=manager->model.count/columns+(manager->model.count%columns!=0);
	if(rows>UINT64_MAX/FILE_MANAGER_TILE_HEIGHT){errno=EOVERFLOW;return -1;}
	content_height=rows*FILE_MANAGER_TILE_HEIGHT;
	if(gui_scroll_set_extents(&manager->model.scroll,frame->width,content_height,
		frame->width,frame->height)<0)return -1;
	first_row=manager->model.scroll.offset_y/FILE_MANAGER_TILE_HEIGHT;
	remainder=manager->model.scroll.offset_y%FILE_MANAGER_TILE_HEIGHT;
	y=(int64_t)frame->y-(int64_t)remainder;
	bottom=(int64_t)frame->y+frame->height;
	index=first_row*columns;
	while(index<manager->model.count&&y<bottom){
		for(uint64_t column=0;column<columns&&index<manager->model.count;
			column++,index++){
			uint64_t left=(uint64_t)frame->x+column*FILE_MANAGER_TILE_WIDTH;
			gui_rect tile={
				(int32_t)left,(int32_t)y,FILE_MANAGER_TILE_WIDTH,
				FILE_MANAGER_TILE_HEIGHT,
			};
			if(file_manager_draw_grid_tile(
				canvas,&tile,&manager->model.entries[index],font,theme
			)<0)return -1;
		}
		y+=FILE_MANAGER_TILE_HEIGHT;
	}
	return 0;
}

static int file_manager_draw_status(
	const gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	static const char*glyphs[]={"<",">"};
	char text[128];
	gui_rect label=layout->status;
	int result;
	snprintf(text,sizeof(text),"%zu items  %zu selected  page %llu",
		manager->model.count,manager->model.selected_count,
		(unsigned long long)(manager->model.page_start/
		GUI_FILE_MANAGER_PAGE_CAPACITY+1));
	if(layout->page_control_count)
		label.width=(uint32_t)(layout->page_controls[0].x-layout->status.x);
	if(gui_canvas_fill_rect(canvas,&layout->status,theme->surface_alt)<0||
		file_manager_draw_text(canvas,font,&label,
			(gui_point){label.x+8,label.y+8},text,theme->muted
		)<0)return -1;
	for(size_t index=0;index<layout->page_control_count;index++){
		result=file_manager_draw_button(
			canvas,font,theme,&layout->page_controls[index],glyphs[index],false
		);
		if(result<0)return result;
	}
	return 0;
}

static int file_manager_draw_dialog(
	const gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	gui_point text_origin;
	gui_size cursor_size={0};
	const char*accept_label="OK";
	char title[96]="File operation",detail[GUI_FILE_MANAGER_NAME_MAX+64];
	if(!manager->confirmation.visible&&!manager->error.visible&&
		!manager->prompt.visible)return 0;
	if(gui_canvas_fill_rect(canvas,&layout->dialog,theme->surface_alt)<0||
		gui_canvas_stroke_rect(
			canvas,&layout->dialog,theme->border_width?:1,theme->focus
		)<0)
		return -1;
	if(manager->prompt.visible){
		switch(manager->prompt.action){
		case GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY:
			strlcpy(title,"Create folder",sizeof(title));
			accept_label="Create";
			break;
		case GUI_FILE_MANAGER_PROMPT_RENAME:
			strlcpy(title,"Rename",sizeof(title));
			accept_label="Rename";
			break;
		case GUI_FILE_MANAGER_PROMPT_COPY:
			strlcpy(title,"Copy to",sizeof(title));
			accept_label="Copy";
			break;
		case GUI_FILE_MANAGER_PROMPT_MOVE:
			strlcpy(title,"Move to",sizeof(title));
			accept_label="Move";
			break;
		case GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION:
			strlcpy(title,"Open location",sizeof(title));
			accept_label="Open";
			break;
		}
	}else if(manager->error.visible){
		snprintf(title,sizeof(title),"%s failed (%d)",
			manager->error.operation,manager->error.code);
		strlcpy(detail,manager->error.path,sizeof(detail));
	}else{
		snprintf(title,sizeof(title),"Delete %zu selected item%s?",
			manager->confirmation.count,manager->confirmation.count==1?"":"s");
		strlcpy(detail,"This action cannot be undone.",sizeof(detail));
		accept_label="Delete";
	}
	if(file_manager_draw_text(canvas,font,&layout->dialog,
		(gui_point){layout->dialog.x+12,layout->dialog.y+14},
		gui_i18n_tr(title),theme->foreground)<0)return -1;
	if(manager->prompt.visible){
		if(gui_canvas_fill_rect(canvas,&layout->dialog_field,theme->surface)<0||
			gui_canvas_stroke_rect(
				canvas,&layout->dialog_field,theme->border_width?:1,theme->focus
			)<0)return -1;
		text_origin=(gui_point){layout->dialog_field.x+8,layout->dialog_field.y+8};
		if(gui_font_measure(
			font,manager->prompt.edit.text,manager->prompt.edit.cursor,&cursor_size
		)<0)return -1;
		if(cursor_size.width+16>layout->dialog_field.width)
			text_origin.x-=(int32_t)(cursor_size.width+16-layout->dialog_field.width);
		if(file_manager_draw_text(
			canvas,font,&layout->dialog_field,text_origin,manager->prompt.edit.text,
			theme->foreground
		)<0)return -1;
		{
			gui_rect cursor={
				text_origin.x+(int32_t)cursor_size.width,
				text_origin.y,
				1,
				font->glyph_height,
			};
			if(gui_canvas_fill_rect(canvas,&cursor,theme->foreground)<0)return -1;
		}
	}else if(file_manager_draw_text(canvas,font,&layout->dialog,
		(gui_point){layout->dialog.x+12,layout->dialog.y+34},
		detail,theme->muted)<0)return -1;
	if(!manager->error.visible&&file_manager_draw_button(
		canvas,font,theme,&layout->dialog_cancel,gui_i18n_tr("Cancel"),false
	)<0)return -1;
	return file_manager_draw_button(
		canvas,font,theme,&layout->dialog_accept,gui_i18n_tr(accept_label),
		!manager->error.visible
	);
}

int gui_file_manager_render(
	gui_file_manager*manager,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	file_manager_layout layout;
	gui_rect saved,clip;
	int result=0;
	if(!manager||!gui_canvas_valid(canvas)||!frame||!theme||
		frame->width<240||frame->height<160){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	if(!font||(!font->glyph&&!font->rasterize)||!font->glyph_width||
		!font->glyph_height||!font->advance){errno=EINVAL;return -1;}
	if(file_manager_layout_build(manager,frame,&layout)<0)return -1;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,frame,theme->background)<0||
		file_manager_draw_toolbar(manager,canvas,&layout,font,theme)<0||
		file_manager_draw_path(manager,canvas,&layout.path,font,theme)<0){result=-1;goto out;}
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST)
		result=file_manager_draw_list(manager,canvas,&layout,font,theme);
	else result=file_manager_draw_grid(manager,canvas,&layout.content,font,theme);
	if(result<0||file_manager_draw_status(
		manager,canvas,&layout,font,theme
	)<0||file_manager_draw_action_menu(
		manager,canvas,&layout,font,theme
	)<0||file_manager_draw_dialog(
		manager,canvas,&layout,font,theme
	)<0)result=-1;
out:
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
