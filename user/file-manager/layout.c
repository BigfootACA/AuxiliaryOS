/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/i18n.h>
#include<gui/style.h>
#include<errno.h>
#include<limits.h>

static const file_manager_control file_manager_toolbar_controls[]={
	{"<",32,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_BACK,0},
	{">",32,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_FORWARD,0},
	{"^",32,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_UP,0},
	{"Reload",72,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_REFRESH,0},
	{"Actions",76,FILE_MANAGER_CONTROL_TOGGLE_MENU,0,0},
};

static const file_manager_control file_manager_action_menu_controls[]={
	{"New folder",0,FILE_MANAGER_CONTROL_PROMPT,0,GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY},
	{"Rename",0,FILE_MANAGER_CONTROL_PROMPT,0,GUI_FILE_MANAGER_PROMPT_RENAME},
	{"Copy to",0,FILE_MANAGER_CONTROL_PROMPT,0,GUI_FILE_MANAGER_PROMPT_COPY},
	{"Move to",0,FILE_MANAGER_CONTROL_PROMPT,0,GUI_FILE_MANAGER_PROMPT_MOVE},
	{"Delete",0,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_DELETE,0},
	{"List view",0,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_LIST_VIEW,0},
	{"Grid view",0,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_GRID_VIEW,0},
	{"Show hidden",0,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN,0},
};

static const file_manager_control file_manager_page_controls[]={
	{"Previous page",28U,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_PREVIOUS_PAGE,0},
	{"Next page",28U,FILE_MANAGER_CONTROL_DISPATCH,GUI_FILE_MANAGER_ACTION_NEXT_PAGE,0},
};

size_t file_manager_toolbar_control_count(void){
	return sizeof(file_manager_toolbar_controls)/sizeof(file_manager_toolbar_controls[0]);
}

const file_manager_control*file_manager_toolbar_control(size_t index){
	return index<file_manager_toolbar_control_count()?&file_manager_toolbar_controls[index]:NULL;
}

size_t file_manager_action_menu_control_count(void){
	return sizeof(file_manager_action_menu_controls)/sizeof(file_manager_action_menu_controls[0]);
}

const file_manager_control*file_manager_action_menu_control(size_t index){
	return index<file_manager_action_menu_control_count()?&file_manager_action_menu_controls[index]:NULL;
}

size_t file_manager_page_control_count(void){
	return sizeof(file_manager_page_controls)/sizeof(file_manager_page_controls[0]);
}

const file_manager_control*file_manager_page_control(size_t index){
	return index<file_manager_page_control_count()?&file_manager_page_controls[index]:NULL;
}

void file_manager_action_menu_close(gui_file_manager*manager){
	if(!manager)return;
	manager->actions_menu_visible=false;
	manager->actions_menu_contextual=false;
	manager->actions_menu_x=0;
	manager->actions_menu_y=0;
	manager->actions_menu_focus=SIZE_MAX;
}

void file_manager_action_menu_open(
	gui_file_manager*manager,bool contextual,int32_t x,int32_t y,size_t focus
){
	if(!manager)return;
	manager->actions_menu_visible=true;
	manager->actions_menu_contextual=contextual;
	manager->actions_menu_x=x;
	manager->actions_menu_y=y;
	manager->actions_menu_focus=focus;
}

bool file_manager_control_selected(
	const gui_file_manager*manager,const file_manager_control*control
){
	if(!manager||!control)return false;
	if(control->operation==FILE_MANAGER_CONTROL_TOGGLE_MENU)
		return manager->actions_menu_visible&&!manager->actions_menu_contextual;
	if(control->operation!=FILE_MANAGER_CONTROL_DISPATCH)return false;
	switch(control->action){
	case GUI_FILE_MANAGER_ACTION_LIST_VIEW:
		return manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST;
	case GUI_FILE_MANAGER_ACTION_GRID_VIEW:
		return manager->model.view_mode==GUI_FILE_MANAGER_VIEW_GRID;
	case GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN:return manager->model.show_hidden;
	default:return false;
	}
}

int file_manager_control_activate(
	gui_file_manager*manager,const file_manager_control*control
){
	gui_file_manager_event event;
	if(!manager||!control){errno=EINVAL;return -1;}
	if(control->operation==FILE_MANAGER_CONTROL_TOGGLE_MENU){
		if(manager->actions_menu_visible&&!manager->actions_menu_contextual)
			file_manager_action_menu_close(manager);
		else file_manager_action_menu_open(manager,false,0,0,SIZE_MAX);
		return 1;
	}
	file_manager_action_menu_close(manager);
	if(control->operation==FILE_MANAGER_CONTROL_PROMPT)
		return gui_file_manager_begin_prompt(manager,control->prompt_action);
	event=(gui_file_manager_event){.action=control->action};
	return gui_file_manager_dispatch(manager,&event);
}

int file_manager_dialog_activate(gui_file_manager*manager,bool accept){
	gui_file_manager_event event;
	int result;
	if(!manager){errno=EINVAL;return -1;}
	if(!accept){
		event=(gui_file_manager_event){.action=GUI_FILE_MANAGER_ACTION_CANCEL};
		result=gui_file_manager_dispatch(manager,&event);
		return result<0?result:1;
	}
	if(manager->prompt.visible){
		result=gui_file_manager_submit_prompt(manager);
		return result<0?result:1;
	}
	if(manager->confirmation.visible){
		event=(gui_file_manager_event){
			.action=GUI_FILE_MANAGER_ACTION_CONFIRM,
			.token=manager->confirmation.token,
		};
		result=gui_file_manager_dispatch(manager,&event);
		return result<0?result:1;
	}
	if(manager->error.visible){
		event=(gui_file_manager_event){.action=GUI_FILE_MANAGER_ACTION_CANCEL};
		result=gui_file_manager_dispatch(manager,&event);
		return result<0?result:1;
	}
	return 0;
}

static uint32_t file_manager_layout_available(uint32_t total,uint32_t used){
	return total>used?total-used:0;
}

static void file_manager_layout_regions(
	const gui_rect*frame,file_manager_layout*layout
){
	const gui_style*style=gui_style_current();
	uint32_t toolbar=style->bar,path=style->bar,status=style->status;
	uint32_t used;
	layout->frame=*frame;
	layout->compact=style->compact;
	layout->row_height=style->row;
	if(toolbar>frame->height)toolbar=frame->height;
	if(path>file_manager_layout_available(frame->height,toolbar))
		path=file_manager_layout_available(frame->height,toolbar);
	if(status>frame->height)status=frame->height;
	used=toolbar+path+status;
	layout->status=(gui_rect){frame->x,
		frame->y+(int32_t)file_manager_layout_available(frame->height,status),
		frame->width,status};
	if(layout->compact){
		/*
		 * On a touch screen the path is the app bar and the actions sit
		 * within reach at the bottom, above the status strip.
		 */
		layout->path=(gui_rect){frame->x,frame->y,frame->width,path};
		layout->toolbar=(gui_rect){frame->x,
			layout->status.y-(int32_t)toolbar,frame->width,toolbar};
		layout->content=(gui_rect){frame->x,
			layout->path.y+(int32_t)layout->path.height,frame->width,
			file_manager_layout_available(frame->height,used)};
		return;
	}
	layout->toolbar=(gui_rect){frame->x,frame->y,frame->width,toolbar};
	layout->path=(gui_rect){frame->x,frame->y+(int32_t)toolbar,frame->width,path};
	layout->content=(gui_rect){frame->x,
		layout->path.y+(int32_t)layout->path.height,frame->width,
		file_manager_layout_available(frame->height,used)};
}

static void file_manager_layout_toolbar(file_manager_layout*layout){
	const gui_style*style=gui_style_current();
	size_t count=file_manager_toolbar_control_count();
	uint32_t inset=style->pad,height;
	int32_t x;
	int64_t right;
	height=layout->toolbar.height>style->unit*2U?
		layout->toolbar.height-style->unit*2U:layout->toolbar.height;
	if(layout->compact&&count){
		/* Share the bar evenly so every action keeps a full touch target. */
		uint32_t span=layout->toolbar.width>inset*2U?
			layout->toolbar.width-inset*2U:layout->toolbar.width;
		uint32_t gaps=(uint32_t)(count-1U)*style->gap;
		uint32_t available=span>gaps?span-gaps:span;
		uint32_t width=available/(uint32_t)count;
		uint32_t remainder=available%(uint32_t)count;
		x=layout->toolbar.x+(int32_t)inset;
		for(size_t index=0;index<count;index++){
			uint32_t current=width+(index<remainder?1U:0U);
			layout->toolbar_controls[layout->toolbar_count++]=(gui_rect){
				x,layout->toolbar.y+(int32_t)style->unit,current,height,
			};
			x+=(int32_t)(current+style->gap);
		}
		return;
	}
	x=layout->toolbar.x+(int32_t)inset;
	right=(int64_t)layout->toolbar.x+layout->toolbar.width;
	for(size_t index=0;index<count;index++){
		const file_manager_control*control=file_manager_toolbar_control(index);
		uint32_t width=gui_style_button_width(style,gui_i18n_tr(control->label));
		gui_rect button={x,layout->toolbar.y+(int32_t)style->unit,width,height};
		if(x<layout->toolbar.x||(int64_t)x+button.width>right)break;
		layout->toolbar_controls[layout->toolbar_count++]=button;
		x+=(int32_t)(button.width+style->gap);
	}
}

static void file_manager_layout_page_controls(file_manager_layout*layout){
	uint32_t count=(uint32_t)file_manager_page_control_count();
	uint32_t width,height;
	int32_t x,y;
	if(!count)return;
	const gui_style*style=gui_style_current();
	uint32_t button=(uint32_t)style->status;
	width=count*button+(count-1U)*style->unit;
	height=layout->status.height>style->unit?
		layout->status.height-style->unit:0;
	if(layout->status.width<width+(uint32_t)style->pad*2U||!height)return;
	x=layout->status.x+(int32_t)(layout->status.width-style->pad-width);
	y=layout->status.y+(int32_t)(style->unit/2U);
	for(size_t index=0;index<count;index++){
		layout->page_controls[layout->page_control_count++]=(gui_rect){
			x,y,button,height,
		};
		x+=(int32_t)(button+style->unit);
	}
}

static void file_manager_layout_action_menu(
	const gui_file_manager*manager,file_manager_layout*layout
){
	const gui_style*style=gui_style_current();
	uint32_t columns=layout->compact?1U:FILE_MANAGER_ACTION_MENU_COLUMNS;
	uint32_t item=style->compact?style->row:(uint32_t)style->control;
	uint32_t width=layout->frame.width<FILE_MANAGER_ACTION_MENU_WIDTH?
		layout->frame.width:FILE_MANAGER_ACTION_MENU_WIDTH;
	uint32_t column_width;
	uint32_t rows;
	if(layout->compact&&layout->frame.width>(uint32_t)style->pad*2U)
		width=layout->frame.width-(uint32_t)style->pad*2U;
	column_width=width/columns;
	rows=(uint32_t)((file_manager_action_menu_control_count()+columns-1U)/columns);
	int32_t anchor=layout->toolbar.x;
	int32_t top=layout->toolbar.y+(int32_t)layout->toolbar.height;
	int64_t right=(int64_t)layout->frame.x+layout->frame.width;
	int64_t bottom=(int64_t)layout->frame.y+layout->frame.height;
	uint32_t height=rows*item;
	if(layout->toolbar_count)
		anchor=layout->toolbar_controls[layout->toolbar_count-1].x;
	if(manager->actions_menu_contextual)
		anchor=manager->actions_menu_x,top=manager->actions_menu_y;
	if(anchor<layout->frame.x||(int64_t)anchor+width>right)
		anchor=layout->frame.x+(int32_t)(layout->frame.width-width);
	if(top<layout->frame.y||(int64_t)top+height>bottom)
		top=height<=layout->frame.height?
			layout->frame.y+(int32_t)(layout->frame.height-height):layout->frame.y;
	layout->action_menu=(gui_rect){anchor,
		top,width,height};
	for(size_t index=0;index<file_manager_action_menu_control_count();index++){
		uint32_t column=(uint32_t)(index/rows),row=(uint32_t)(index%rows);
		gui_rect cell={
			anchor+(int32_t)(column*column_width),
			layout->action_menu.y+(int32_t)(row*item),
			column+1U==columns?width-column*column_width:column_width,
			item,
		};
		layout->action_menu_controls[layout->action_menu_count++]=cell;
	}
}

const char*file_manager_sort_label(gui_file_manager_sort_field field){
	switch(field){
	case GUI_FILE_MANAGER_SORT_NAME:return "Name";
	case GUI_FILE_MANAGER_SORT_SIZE:return "Size";
	case GUI_FILE_MANAGER_SORT_TYPE:return "Type";
	case GUI_FILE_MANAGER_SORT_MODIFIED:return "Modified";
	}
	return "Sort";
}

static void file_manager_layout_list_header(
	const gui_file_manager*manager,file_manager_layout*layout
){
	const uint32_t widths[FILE_MANAGER_SORT_FIELD_COUNT]={
		0,FILE_MANAGER_SIZE_COLUMN_WIDTH,FILE_MANAGER_TYPE_COLUMN_WIDTH,FILE_MANAGER_MODIFIED_COLUMN_WIDTH,
	};
	const uint32_t fixed=widths[1]+widths[2]+widths[3];
	const gui_style*style=gui_style_current();
	gui_rect header={
		layout->content.x,layout->content.y,layout->content.width,
		layout->content.height<style->header?
			layout->content.height:style->header,
	};
	if(manager->model.view_mode!=GUI_FILE_MANAGER_VIEW_LIST||!header.width||!header.height)
		return;
	for(size_t index=0;index<FILE_MANAGER_SORT_FIELD_COUNT;index++){
		uint32_t left=(uint32_t)((uint64_t)header.width*index/
			FILE_MANAGER_SORT_FIELD_COUNT);
		uint32_t right=(uint32_t)((uint64_t)header.width*(index+1U)/
			FILE_MANAGER_SORT_FIELD_COUNT);
		layout->list_header_controls[index]=(gui_rect){
			header.x+(int32_t)left,header.y,right-left,header.height,
		};
	}
	if(header.width>fixed){
		layout->list_header_controls[0].width=header.width-fixed;
		for(size_t index=1;index<FILE_MANAGER_SORT_FIELD_COUNT;index++){
			gui_rect*previous=&layout->list_header_controls[index-1U];
			layout->list_header_controls[index]=(gui_rect){
				previous->x+(int32_t)previous->width,header.y,widths[index],header.height,
			};
		}
	}
	layout->list_header_count=FILE_MANAGER_SORT_FIELD_COUNT;
}

static void file_manager_layout_dialog(
	const gui_file_manager*manager,file_manager_layout*layout
){
	uint32_t width=file_manager_layout_available(layout->frame.width,
		FILE_MANAGER_DIALOG_MARGIN*2U);
	uint32_t desired_height=manager->prompt.visible?gui_style_px(144U):gui_style_px(112U);
	uint32_t height=file_manager_layout_available(layout->frame.height,
		FILE_MANAGER_DIALOG_MARGIN*2U);
	int32_t inset=(int32_t)gui_style_px(12U);
	uint32_t button_width;
	if(width>gui_style_px(520U))width=gui_style_px(520U);
	if(height>desired_height)height=desired_height;
	layout->dialog=(gui_rect){
		layout->frame.x+(int32_t)((layout->frame.width-width)/2U),
		layout->frame.y+(int32_t)((layout->frame.height-height)/2U),
		width,height,
	};
	layout->dialog_field=(gui_rect){layout->dialog.x+inset,layout->dialog.y+(int32_t)gui_style_px(36U),
		file_manager_layout_available(layout->dialog.width,gui_style_px(24U)),gui_style_px(32U)};
	if(layout->dialog_field.height>file_manager_layout_available(layout->dialog.height,gui_style_px(76U)))
		layout->dialog_field.height=file_manager_layout_available(layout->dialog.height,gui_style_px(76U));
	button_width=layout->dialog.width>=gui_style_px(184U)?gui_style_px(80U):
		file_manager_layout_available(layout->dialog.width,gui_style_px(32U))/2U;
	layout->dialog_accept=(gui_rect){
		layout->dialog.x+(int32_t)layout->dialog.width-inset-(int32_t)button_width,
		layout->dialog.y+(int32_t)layout->dialog.height-inset-(int32_t)FILE_MANAGER_DIALOG_BUTTON_HEIGHT,
		button_width,FILE_MANAGER_DIALOG_BUTTON_HEIGHT,
	};
	layout->dialog_cancel=layout->dialog_accept;
	layout->dialog_cancel.x-=(int32_t)(button_width+gui_style_px(8U));
}

int file_manager_layout_build(
	const gui_file_manager*manager,const gui_rect*frame,file_manager_layout*layout
){
	if(!manager||!frame||!layout||!frame->width||!frame->height){errno=EINVAL;return -1;}
	*layout=(file_manager_layout){0};
	file_manager_layout_regions(frame,layout);
	file_manager_layout_toolbar(layout);
	file_manager_layout_page_controls(layout);
	file_manager_layout_action_menu(manager,layout);
	file_manager_layout_list_header(manager,layout);
	file_manager_layout_dialog(manager,layout);
	return 0;
}

gui_rect file_manager_layout_entry_frame(
	const gui_file_manager*manager,const file_manager_layout*layout,size_t index
){
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST)
		return (gui_rect){
			layout->content.x,
			layout->content.y+(int32_t)FILE_MANAGER_HEADER_HEIGHT+
				(int32_t)(index*FILE_MANAGER_ROW_HEIGHT)-
				(int32_t)manager->model.scroll.offset_y,
			layout->content.width,FILE_MANAGER_ROW_HEIGHT,
		};
	{
		uint64_t columns=layout->content.width/FILE_MANAGER_TILE_WIDTH;
		if(!columns)columns=1;
		return (gui_rect){
			layout->content.x+(int32_t)((index%columns)*FILE_MANAGER_TILE_WIDTH),
			layout->content.y+(int32_t)((index/columns)*FILE_MANAGER_TILE_HEIGHT)-
				(int32_t)manager->model.scroll.offset_y,
			FILE_MANAGER_TILE_WIDTH,FILE_MANAGER_TILE_HEIGHT,
		};
	}
}

size_t file_manager_layout_entry_index(
	const gui_file_manager*manager,const file_manager_layout*layout,
	int32_t x,int32_t y
){
	int64_t relative_x=(int64_t)x-layout->content.x;
	int64_t relative_y=(int64_t)y-layout->content.y;
	uint64_t local_y,offset,columns,row,column,index;
	if(relative_x<0||relative_y<0||(uint64_t)relative_x>=layout->content.width||
		(uint64_t)relative_y>=layout->content.height)return SIZE_MAX;
	local_y=(uint64_t)relative_y;
	offset=manager->model.scroll.offset_y;
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST){
		if(local_y<FILE_MANAGER_HEADER_HEIGHT)return SIZE_MAX;
		local_y-=FILE_MANAGER_HEADER_HEIGHT;
		local_y=offset>UINT64_MAX-local_y?UINT64_MAX:local_y+offset;
		index=local_y/FILE_MANAGER_ROW_HEIGHT;
	}else{
		columns=layout->content.width/FILE_MANAGER_TILE_WIDTH;
		if(!columns)columns=1;
		local_y=offset>UINT64_MAX-local_y?UINT64_MAX:local_y+offset;
		row=local_y/FILE_MANAGER_TILE_HEIGHT;
		column=(uint64_t)relative_x/FILE_MANAGER_TILE_WIDTH;
		if(column>=columns||row>(UINT64_MAX-column)/columns)return SIZE_MAX;
		index=row*columns+column;
	}
	return index<manager->model.count?(size_t)index:SIZE_MAX;
}
