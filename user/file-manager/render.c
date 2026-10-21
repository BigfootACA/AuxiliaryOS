/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/icon-client.h>
#include<gui/i18n.h>
#include<gui/style.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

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

/*
 * Chrome is drawn with the shared style so buttons, bars and rows match the
 * other applications; only file contents stay in the fixed-width face.
 */
static const gui_font*file_manager_chrome_font(const gui_font*fallback){
	const gui_font*ui=gui_style_current()->ui;
	return ui?:fallback;
}

static int file_manager_draw_button(
	gui_canvas*canvas,const gui_font*font,const gui_theme*theme,
	const gui_rect*frame,const char*label,bool active
){
	(void)font;
	(void)theme;
	return gui_style_button(
		canvas,gui_style_current(),frame,label,
		active?GUI_STYLE_ACTIVE:GUI_STYLE_NORMAL
	);
}

static int file_manager_draw_toolbar(
	gui_file_manager*manager,gui_canvas*canvas,const file_manager_layout*layout,
	const gui_font*font,const gui_theme*theme
){
	const gui_style*style=gui_style_current();
	if(gui_style_fill_surface(
		canvas,style,&layout->toolbar,GUI_STYLE_SURFACE_RAISED
	)<0||gui_style_separator(
		canvas,style,&layout->toolbar,!layout->compact
	)<0)return -1;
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
	const gui_font*chrome=file_manager_chrome_font(font);
	if(!manager->actions_menu_visible)return 0;
	if(gui_canvas_fill_round_rect(
		canvas,&layout->action_menu,theme->radius,theme->surface_alt
	)<0||gui_canvas_stroke_round_rect(
		canvas,&layout->action_menu,theme->radius,1,theme->border
	)<0)return -1;
	/* Menu entries read as a list, so they are left aligned, not centred. */
	for(size_t index=0;index<layout->action_menu_count;index++){
		const file_manager_control*control=file_manager_action_menu_control(index);
		const gui_rect*item=&layout->action_menu_controls[index];
		bool active=manager->actions_menu_focus==index||
			file_manager_control_selected(manager,control);
		gui_color foreground=active?theme->accent_text:theme->foreground;
		int32_t baseline=item->y+(int32_t)(item->height>chrome->glyph_height?
			(item->height-chrome->glyph_height)/2:0);
		if(active&&gui_canvas_fill_round_rect(
			canvas,item,theme->radius,theme->accent
		)<0)return -1;
		if(file_manager_draw_text(
			canvas,chrome,item,(gui_point){item->x+(int32_t)gui_style_px(10U),baseline},
			gui_i18n_tr(control->label),foreground
		)<0)return -1;
	}
	return 0;
}

/* The last path component names the window; the full path is the subtitle. */
static const char*file_manager_path_title(const char*path){
	const char*slash;
	if(!path||!path[0])return "Files";
	slash=strrchr(path,'/');
	if(!slash||!slash[1])return path;
	return slash+1;
}

static int file_manager_draw_path(
	const gui_file_manager*manager,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	const gui_style*style=gui_style_current();
	(void)font;
	(void)theme;
	return gui_style_app_bar(
		canvas,style,frame,
		file_manager_path_title(manager->current_path),manager->current_path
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

/*
 * Filesystems without timestamp support report zero. Showing the raw epoch
 * value there reads as a broken column, so mark it unknown instead.
 */
static void file_manager_format_modified(int64_t modified,char*text,size_t length){
	struct tm broken;
	time_t stamp=(time_t)modified;
	if(modified<=0||!localtime_r(&stamp,&broken)||
		!strftime(text,length,"%Y-%m-%d %H:%M",&broken))
		snprintf(text,length,"%s","-");
}

static const char*file_manager_icon_name(gui_file_manager_entry_type type){
	switch(type){
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:return "folder";
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:return "link";
	default:return "file";
	}
}

static int file_manager_draw_entry_icon(
	gui_canvas*canvas,const gui_rect*frame,gui_file_manager_entry_type type,
	const gui_theme*theme
){
	gui_icon_view icon;
	gui_rect body={frame->x,frame->y+(int32_t)gui_style_px(4U),gui_style_px(20U),gui_style_px(14U)};
	gui_color color=type==GUI_FILE_MANAGER_ENTRY_DIRECTORY?
		GUI_COLOR(244,190,68,255):GUI_COLOR(132,180,226,255);
	uint32_t size=frame->width<frame->height?frame->width:frame->height;
	/* The shared pool draws it when the manager can answer; boxes otherwise. */
	if(size&&gui_icon_client_get(
		NULL,file_manager_icon_name(type),size,&icon
	)==0)return gui_style_image(
		canvas,frame,icon.pixels,icon.width,icon.height,icon.stride
	);
	if(type==GUI_FILE_MANAGER_ENTRY_DIRECTORY){
		gui_rect tab={frame->x+(int32_t)gui_style_px(2U),frame->y,gui_style_px(9U),gui_style_px(6U)};
		if(gui_canvas_fill_rect(canvas,&tab,color)<0)return -1;
	}
	if(gui_canvas_fill_rect(canvas,&body,color)<0)return -1;
	return gui_canvas_stroke_rect(canvas,&body,1,theme->border);
}

/* The Latin subset has no arrow glyph, so the sort marker is drawn. */
static int file_manager_draw_sort_arrow(
	gui_canvas*canvas,int32_t x,int32_t y,bool ascending,gui_color color
){
	const int32_t height=(int32_t)gui_style_px(4U);
	for(int32_t step=0;step<height;step++){
		int32_t level=ascending?step:height-1-step;
		gui_rect row={x+height-1-level,y+step,(uint32_t)(level*2+1),1};
		if(gui_canvas_fill_rect(canvas,&row,color)<0)return -1;
	}
	return 0;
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
	const gui_font*chrome=file_manager_chrome_font(font);
	const gui_style*style=gui_style_current();
	if(gui_style_fill_surface(
		canvas,style,&header,GUI_STYLE_SURFACE_RAISED
	)<0||gui_style_separator(canvas,style,&header,true)<0)return -1;
	for(size_t index=0;index<layout->list_header_count;index++){
		gui_file_manager_sort_field field=(gui_file_manager_sort_field)index;
		const char*text=gui_i18n_tr(file_manager_sort_label(field));
		const gui_rect*cell=&layout->list_header_controls[index];
		bool sorted=manager->model.sort_field==field;
		gui_color color=sorted?theme->foreground:theme->muted;
		int32_t baseline=header.y+(int32_t)((header.height>chrome->glyph_height?
			(header.height-chrome->glyph_height)/2:0));
		gui_size size={0};
		(void)label;
		if(file_manager_draw_text(
			canvas,chrome,cell,(gui_point){cell->x+(int32_t)gui_style_px(8U),baseline},text,color
		)<0)return -1;
		if(!sorted)continue;
		if(gui_font_measure(chrome,text,strlen(text),&size)<0)return -1;
		if(file_manager_draw_sort_arrow(
			canvas,cell->x+(int32_t)gui_style_px(13U)+(int32_t)size.width,
			baseline+(int32_t)(chrome->glyph_height/2)-(int32_t)gui_style_px(2U),
			manager->model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING,color
		)<0)return -1;
	}
	return 0;
}

static int file_manager_draw_list_row(
	gui_canvas*canvas,const gui_rect*row,const gui_file_manager_entry*entry,
	const gui_font*font,const gui_theme*theme,bool odd
){
	const uint32_t size_width=FILE_MANAGER_SIZE_COLUMN_WIDTH,type_width=FILE_MANAGER_TYPE_COLUMN_WIDTH;
	const uint32_t modified_width=FILE_MANAGER_MODIFIED_COLUMN_WIDTH;
	const uint32_t icon_width=FILE_MANAGER_ICON_WIDTH,icon_height=FILE_MANAGER_ICON_HEIGHT;
	const uint32_t name_inset=gui_style_px(38U);
	const int32_t text_inset=(int32_t)gui_style_px(8U);
	const gui_font*chrome=file_manager_chrome_font(font);
	gui_color foreground=entry->selected?theme->accent_text:theme->foreground;
	gui_color detail=entry->selected?theme->accent_text:theme->muted;
	int32_t baseline=row->y+(int32_t)((row->height>chrome->glyph_height?
		(row->height-chrome->glyph_height)/2:0));
	gui_rect icon={
		row->x+(int32_t)gui_style_px(10U),row->y+(int32_t)(row->height>icon_height?(row->height-icon_height)/2:0),
		icon_width,icon_height,
	};
	gui_rect name={row->x+(int32_t)name_inset,row->y,row->width,row->height};
	gui_rect size=*row,type=*row,modified=*row;
	char size_text[32],modified_text[32];
	if(row->width>size_width+type_width+modified_width+name_inset){
		name.width=row->width-size_width-type_width-modified_width-name_inset;
		size.x=row->x+(int32_t)(row->width-size_width-type_width-modified_width);
		size.width=size_width;
		type.x=size.x+(int32_t)size.width,type.width=type_width;
		modified.x=type.x+(int32_t)type.width,modified.width=modified_width;
	}
	if(gui_style_row(
		canvas,gui_style_current(),row,
		entry->selected?GUI_STYLE_ACTIVE:GUI_STYLE_NORMAL,odd
	)<0||file_manager_draw_entry_icon(canvas,&icon,entry->type,theme)<0)return -1;
	file_manager_format_size(entry->size,size_text,sizeof(size_text));
	file_manager_format_modified(entry->modified,modified_text,sizeof(modified_text));
	if(file_manager_draw_text(canvas,chrome,&name,(gui_point){name.x,baseline},
		entry->name,foreground)<0)return -1;
	if(file_manager_draw_text(canvas,chrome,&size,(gui_point){size.x+text_inset,baseline},
		size_text,detail)<0)return -1;
	if(file_manager_draw_text(canvas,chrome,&type,(gui_point){type.x+text_inset,baseline},
		file_manager_type_name(entry->type),detail)<0)return -1;
	return file_manager_draw_text(canvas,chrome,&modified,
		(gui_point){modified.x+text_inset,baseline},modified_text,detail);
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
			canvas,&row,&manager->model.entries[index],font,theme,(index&1)!=0
		)<0)return -1;
	}
	return gui_style_scrollbar(
		canvas,gui_style_current(),&body,&manager->model.scroll,
		GUI_SCROLL_VERTICAL
	);
}

static int file_manager_draw_grid_tile(
	gui_canvas*canvas,const gui_rect*tile,const gui_file_manager_entry*entry,
	const gui_font*font,const gui_theme*theme
){
	const uint32_t icon_width=FILE_MANAGER_ICON_WIDTH,icon_height=FILE_MANAGER_ICON_HEIGHT;
	const uint32_t inset=gui_style_px(4U),label_top=gui_style_px(38U);
	gui_rect icon={
		tile->x+(int32_t)(tile->width>icon_width?(tile->width-icon_width)/2:0),
		tile->y+(int32_t)gui_style_px(10U),icon_width,icon_height,
	};
	gui_rect label={
		tile->x+(int32_t)inset,tile->y+(int32_t)label_top,
		tile->width>inset*2U?tile->width-inset*2U:0,
		tile->height>label_top+inset?tile->height-label_top-inset:0,
	};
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
	return gui_style_scrollbar(
		canvas,gui_style_current(),frame,&manager->model.scroll,
		GUI_SCROLL_VERTICAL
	);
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
	{
		const gui_font*chrome=file_manager_chrome_font(font);
		int32_t baseline=label.y+(int32_t)((label.height>chrome->glyph_height?
			(label.height-chrome->glyph_height)/2:0));
		if(gui_style_fill_surface(
			canvas,gui_style_current(),&layout->status,GUI_STYLE_SURFACE_RAISED
		)<0||gui_style_separator(
			canvas,gui_style_current(),&layout->status,false
		)<0||file_manager_draw_text(canvas,chrome,&label,
			(gui_point){label.x+(int32_t)gui_style_px(10U),baseline},text,theme->muted
		)<0)return -1;
	}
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
		(gui_point){layout->dialog.x+(int32_t)gui_style_px(12U),layout->dialog.y+(int32_t)gui_style_px(14U)},
		gui_i18n_tr(title),theme->foreground)<0)return -1;
	if(manager->prompt.visible){
		uint32_t inset=gui_style_px(8U);
		if(gui_canvas_fill_rect(canvas,&layout->dialog_field,theme->surface)<0||
			gui_canvas_stroke_rect(
				canvas,&layout->dialog_field,theme->border_width?:1,theme->focus
			)<0)return -1;
		text_origin=(gui_point){layout->dialog_field.x+(int32_t)inset,layout->dialog_field.y+(int32_t)inset};
		if(gui_font_measure(
			font,manager->prompt.edit.text,manager->prompt.edit.cursor,&cursor_size
		)<0)return -1;
		if(cursor_size.width+inset*2U>layout->dialog_field.width)
			text_origin.x-=(int32_t)(cursor_size.width+inset*2U-layout->dialog_field.width);
		if(file_manager_draw_text(
			canvas,font,&layout->dialog_field,text_origin,manager->prompt.edit.text,
			theme->foreground
		)<0)return -1;
		{
			gui_rect cursor={
				text_origin.x+(int32_t)cursor_size.width,
				text_origin.y,
				gui_style_px(1U),
				font->glyph_height,
			};
			if(gui_canvas_fill_rect(canvas,&cursor,theme->foreground)<0)return -1;
		}
	}else if(file_manager_draw_text(canvas,font,&layout->dialog,
		(gui_point){layout->dialog.x+(int32_t)gui_style_px(12U),layout->dialog.y+(int32_t)gui_style_px(34U)},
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
