/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<linux/input-event-codes.h>
#include<errno.h>
#include<limits.h>

static bool file_manager_input_type_is(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static int32_t file_manager_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static uint64_t file_manager_axis_distance(int64_t first,int64_t second){
	if(first>=second)return (uint64_t)first-(uint64_t)second;
	return (uint64_t)second-(uint64_t)first;
}

static int64_t file_manager_subtract_saturated(int64_t first,int64_t second){
	if(second>0&&first<INT64_MIN+second)return INT64_MIN;
	if(second<0&&first>INT64_MAX+second)return INT64_MAX;
	return first-second;
}

static gui_file_manager_selection_mode file_manager_input_selection_mode(
	const gui_file_manager*manager
){
	if(manager->shift_pressed)return GUI_FILE_MANAGER_SELECT_RANGE;
	if(manager->control_pressed)return GUI_FILE_MANAGER_SELECT_TOGGLE;
	return GUI_FILE_MANAGER_SELECT_REPLACE;
}

static int file_manager_input_reveal_cursor(gui_file_manager*manager){
	gui_scroll_rect rect;
	size_t index=manager->model.selection_cursor;
	uint64_t columns;
	if(index>=manager->model.count)return 0;
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST)
		rect=(gui_scroll_rect){
			.x=0,
			.y=(uint64_t)index*FILE_MANAGER_ROW_HEIGHT,
			.width=manager->model.scroll.viewport_width,
			.height=FILE_MANAGER_ROW_HEIGHT,
		};
	else{
		columns=manager->model.scroll.viewport_width/FILE_MANAGER_TILE_WIDTH;
		if(!columns)columns=1;
		rect=(gui_scroll_rect){
			.x=(index%columns)*FILE_MANAGER_TILE_WIDTH,
			.y=(index/columns)*FILE_MANAGER_TILE_HEIGHT,
			.width=FILE_MANAGER_TILE_WIDTH,
			.height=FILE_MANAGER_TILE_HEIGHT,
		};
	}
	return gui_scroll_reveal(&manager->model.scroll,&rect);
}

static size_t file_manager_selected_index(const gui_file_manager*manager){
	if(manager->model.selection_cursor<manager->model.count&&
		manager->model.entries[manager->model.selection_cursor].selected)
		return manager->model.selection_cursor;
	for(size_t index=0;index<manager->model.count;index++)
		if(manager->model.entries[index].selected)return index;
	return SIZE_MAX;
}

static int file_manager_input_open_actions_menu(
	gui_file_manager*manager,uint32_t width,uint32_t height
){
	file_manager_layout layout;
	gui_rect frame={0,0,width,height},entry,visible;
	size_t index=file_manager_selected_index(manager);
	if(index!=SIZE_MAX){
		if(file_manager_layout_build(manager,&frame,&layout)<0)return -1;
		entry=file_manager_layout_entry_frame(manager,&layout,index);
		if(gui_rect_intersect(&entry,&layout.content,&visible)){
			file_manager_action_menu_open(
				manager,true,visible.x+16,
					visible.y+(int32_t)visible.height,0
			);
			return 1;
		}
	}
	file_manager_action_menu_open(manager,false,0,0,0);
	return 1;
}

static int file_manager_input_action_menu_key(
	gui_file_manager*manager,uint16_t code,int32_t value
){
	size_t count=file_manager_action_menu_control_count();
	size_t rows=(count+FILE_MANAGER_ACTION_MENU_COLUMNS-1)/
		FILE_MANAGER_ACTION_MENU_COLUMNS;
	size_t focus=manager->actions_menu_focus,column,start,end;
	if(value==1&&(code==KEY_ESC||code==KEY_BACK||code==KEY_MENU||
		(code==KEY_F10&&manager->shift_pressed))){
		file_manager_action_menu_close(manager);
		return 1;
	}
	if(value!=1&&value!=2)return 0;
	if(!count)return 0;
	if(focus>=count)focus=0;
	if(code==KEY_ENTER||code==KEY_KPENTER){
		if(value!=1)return 0;
		return file_manager_control_activate(
			manager,file_manager_action_menu_control(focus)
		);
	}
	if(code==KEY_HOME)focus=0;
	else if(code==KEY_END)focus=count-1;
	else if(code==KEY_UP||code==KEY_DOWN){
		column=focus/rows,start=column*rows;
		end=start+rows;
		if(end>count)end=count;
		if(code==KEY_UP)focus=focus==start?end-1:focus-1;
		else focus=focus+1==end?start:focus+1;
	}else if(code==KEY_LEFT){
		if(focus>=rows)focus-=rows;
	}else if(code==KEY_RIGHT){
		if(focus+rows<count)focus+=rows;
	}else return 0;
	manager->actions_menu_focus=focus;
	return 1;
}

static int file_manager_input_dispatch(
	gui_file_manager*manager,gui_file_manager_action action,size_t index
){
	gui_file_manager_event event={
		.action=action,
		.index=index,
		.selection_mode=file_manager_input_selection_mode(manager),
	};
	int result=gui_file_manager_dispatch(manager,&event);
	if(result>=0&&(action==GUI_FILE_MANAGER_ACTION_SELECT_FIRST||
		action==GUI_FILE_MANAGER_ACTION_SELECT_LAST||
		action==GUI_FILE_MANAGER_ACTION_SELECT_PREVIOUS||
		action==GUI_FILE_MANAGER_ACTION_SELECT_NEXT||
		action==GUI_FILE_MANAGER_ACTION_SELECT_PAGE_UP||
		action==GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN)&&
		file_manager_input_reveal_cursor(manager)<0)return -1;
	return result<0?result:1;
}

static int file_manager_input_activate_selected(gui_file_manager*manager){
	size_t index=file_manager_selected_index(manager);
	if(index==SIZE_MAX)return 0;
	return file_manager_input_dispatch(
		manager,GUI_FILE_MANAGER_ACTION_ACTIVATE,index
	);
}

static int file_manager_input_key(
	gui_file_manager*manager,uint16_t code,int32_t value,
	uint32_t width,uint32_t height
){
	gui_file_manager_action action;
	size_t step=1;
	uint64_t viewport_height;
	gui_file_manager_event confirm;
	if(value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:
		manager->shift_pressed=value!=0;
		return 0;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:
		manager->control_pressed=value!=0;
		return 0;
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		manager->alt_pressed=value!=0;
		return 0;
	case KEY_CAPSLOCK:
		/* The seat's lock state, set with every key event, already reflects this key. */
		return 0;
	}
	if(manager->prompt.visible)return file_manager_prompt_key(manager,code,value);
	if(manager->confirmation.visible||manager->error.visible){
		if(value!=1&&value!=2)return 0;
		if(code==KEY_ENTER||code==KEY_KPENTER){
			if(manager->error.visible)
				return file_manager_input_dispatch(
					manager,GUI_FILE_MANAGER_ACTION_CANCEL,0
				);
			confirm=(gui_file_manager_event){
				.action=GUI_FILE_MANAGER_ACTION_CONFIRM,
				.token=manager->confirmation.token,
			};
			{
				int result=gui_file_manager_dispatch(manager,&confirm);
				return result<0?result:1;
			}
		}
		if(code==KEY_ESC||code==KEY_BACK)
			return file_manager_input_dispatch(
				manager,GUI_FILE_MANAGER_ACTION_CANCEL,0
			);
		return 0;
	}
	if(manager->actions_menu_visible)
		return file_manager_input_action_menu_key(manager,code,value);
	if(value!=1&&value!=2)return 0;
	if(value==1&&(code==KEY_MENU||(code==KEY_F10&&manager->shift_pressed)))
		return file_manager_input_open_actions_menu(manager,width,height);
	if(value==2&&code!=KEY_LEFT&&code!=KEY_RIGHT&&code!=KEY_UP&&
		code!=KEY_DOWN&&code!=KEY_HOME&&code!=KEY_END&&
		code!=KEY_PAGEUP&&code!=KEY_PAGEDOWN)return 0;
	if(code==KEY_F2)return gui_file_manager_begin_prompt(
		manager,GUI_FILE_MANAGER_PROMPT_RENAME
	);
	if(code==KEY_L&&manager->control_pressed)
		return gui_file_manager_begin_prompt(
			manager,GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION
		);
	if(code==KEY_A&&manager->control_pressed)
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_SELECT_ALL,0
		);
	if(code==KEY_N&&manager->control_pressed&&manager->shift_pressed)
		return gui_file_manager_begin_prompt(
			manager,GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY
		);
	if(code==KEY_C&&manager->control_pressed)
		return gui_file_manager_begin_prompt(
			manager,GUI_FILE_MANAGER_PROMPT_COPY
		);
	if(code==KEY_X&&manager->control_pressed)
		return gui_file_manager_begin_prompt(
			manager,GUI_FILE_MANAGER_PROMPT_MOVE
		);
	if(code==KEY_H&&manager->control_pressed)
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN,0
		);
	if(code==KEY_F5||(code==KEY_R&&manager->control_pressed))
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_REFRESH,0
		);
	if(code==KEY_PAGEUP&&manager->control_pressed)
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_PREVIOUS_PAGE,0
		);
	if(code==KEY_PAGEDOWN&&manager->control_pressed)
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_NEXT_PAGE,0
		);
	if(manager->alt_pressed&&code==KEY_LEFT)
		return file_manager_input_dispatch(manager,GUI_FILE_MANAGER_ACTION_BACK,0);
	if(manager->alt_pressed&&code==KEY_RIGHT)
		return file_manager_input_dispatch(manager,GUI_FILE_MANAGER_ACTION_FORWARD,0);
	if(manager->alt_pressed&&code==KEY_UP)
		return file_manager_input_dispatch(manager,GUI_FILE_MANAGER_ACTION_UP,0);
	if(code==KEY_DELETE){
		if(!manager->model.selected_count)return 0;
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_DELETE,0
		);
	}
	if(code==KEY_ENTER||code==KEY_KPENTER){
		return file_manager_input_activate_selected(manager);
	}
	if(code==KEY_ESC||code==KEY_BACK){
		return file_manager_input_dispatch(manager,GUI_FILE_MANAGER_ACTION_BACK,0);
	}
	if(code==KEY_BACKSPACE)
		return file_manager_input_dispatch(manager,GUI_FILE_MANAGER_ACTION_UP,0);
	if(code==KEY_HOME)action=GUI_FILE_MANAGER_ACTION_SELECT_FIRST;
	else if(code==KEY_END)action=GUI_FILE_MANAGER_ACTION_SELECT_LAST;
	else if(code==KEY_PAGEUP||code==KEY_PAGEDOWN){
		viewport_height=manager->model.scroll.viewport_height;
		if(!viewport_height)viewport_height=FILE_MANAGER_ROW_HEIGHT*8U;
		if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST){
			step=viewport_height/FILE_MANAGER_ROW_HEIGHT;
			if(step<1)step=1;
		}else{
			uint64_t columns=manager->model.scroll.viewport_width/
				FILE_MANAGER_TILE_WIDTH;
			if(!columns)columns=1;
			step=(viewport_height/FILE_MANAGER_TILE_HEIGHT)*columns;
			if(step<columns)step=columns;
		}
		action=code==KEY_PAGEUP?
			GUI_FILE_MANAGER_ACTION_SELECT_PAGE_UP:
			GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN;
	}else if(code==KEY_LEFT||code==KEY_RIGHT||code==KEY_UP||code==KEY_DOWN){
		action=(code==KEY_LEFT||code==KEY_UP)?
			GUI_FILE_MANAGER_ACTION_SELECT_PREVIOUS:
			GUI_FILE_MANAGER_ACTION_SELECT_NEXT;
		if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_GRID&&
			(code==KEY_UP||code==KEY_DOWN)){
			uint64_t columns=manager->model.scroll.viewport_width/
				FILE_MANAGER_TILE_WIDTH;
			if(!columns)columns=1;
			step=(size_t)columns;
		}
	}else return 0;
	if(!manager->model.count)return 0;
	return file_manager_input_dispatch(manager,action,step);
}

static bool file_manager_pointer_contains(
	const gui_rect*frame,int32_t x,int32_t y
){
	int64_t local_x=(int64_t)x-frame->x,local_y=(int64_t)y-frame->y;
	return local_x>=0&&local_y>=0&&(uint64_t)local_x<frame->width&&
		(uint64_t)local_y<frame->height;
}

static size_t file_manager_pointer_control_hit(
	const gui_rect*controls,size_t count,int32_t x,int32_t y
){
	for(size_t index=0;index<count;index++)
		if(file_manager_pointer_contains(&controls[index],x,y))return index;
	return SIZE_MAX;
}

static void file_manager_pointer_clear(gui_file_manager*manager){
	manager->pointer_down=false;
	manager->pointer_target=FILE_MANAGER_POINTER_NONE;
	manager->pointer_control=SIZE_MAX;
	manager->pointer_index=SIZE_MAX;
}

static file_manager_pointer_target file_manager_dialog_hit(
	const gui_file_manager*manager,const file_manager_layout*layout,
	int32_t x,int32_t y
){
	if(file_manager_pointer_contains(&layout->dialog_accept,x,y))
		return FILE_MANAGER_POINTER_DIALOG_ACCEPT;
	if(!manager->error.visible&&
		file_manager_pointer_contains(&layout->dialog_cancel,x,y))
		return FILE_MANAGER_POINTER_DIALOG_CANCEL;
	return FILE_MANAGER_POINTER_NONE;
}

static int file_manager_pointer_release(
	gui_file_manager*manager,size_t index,uint64_t timestamp
){
	bool activate=false;
	if(index!=SIZE_MAX){
		if(!manager->shift_pressed&&!manager->control_pressed&&
			index==manager->last_click_index&&timestamp&&
			manager->last_click_time&&timestamp>=manager->last_click_time&&
			timestamp-manager->last_click_time<=FILE_MANAGER_DOUBLE_CLICK_MS)
			activate=true;
		manager->last_click_index=index;
		manager->last_click_time=timestamp;
		if(activate){
			manager->last_click_index=SIZE_MAX;
			manager->last_click_time=0;
			return file_manager_input_dispatch(
				manager,GUI_FILE_MANAGER_ACTION_ACTIVATE,index
			);
		}
		return 0;
	}
	manager->last_click_index=SIZE_MAX,manager->last_click_time=0;
	return 0;
}

static int file_manager_pointer_button(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height,bool touch,bool pressed
){
	file_manager_layout layout;
	gui_rect frame={0,0,width,height};
	file_manager_pointer_target target;
	size_t control,index;
	gui_file_manager_event select;
	int result;
	int32_t x=file_manager_coordinate(input->local_x);
	int32_t y=file_manager_coordinate(input->local_y);
	if(!touch&&input->input_code!=BTN_LEFT&&input->input_code!=BTN_RIGHT)return 0;
	if(file_manager_layout_build(manager,&frame,&layout)<0)return -1;
	if(!touch&&input->input_code==BTN_RIGHT){
		if(pressed)return 0;
		file_manager_pointer_clear(manager);
		if(manager->confirmation.visible||manager->error.visible||
			manager->prompt.visible)return 0;
		if(manager->actions_menu_visible&&file_manager_pointer_contains(
			&layout.action_menu,x,y
		))return 0;
		index=file_manager_layout_entry_index(manager,&layout,x,y);
		if(index==SIZE_MAX){
			bool closed=manager->actions_menu_visible;
			file_manager_action_menu_close(manager);
			return closed?1:0;
		}
		if(!manager->model.entries[index].selected){
			select=(gui_file_manager_event){
				.action=GUI_FILE_MANAGER_ACTION_SELECT,
				.index=index,
				.selection_mode=GUI_FILE_MANAGER_SELECT_REPLACE,
			};
			if((result=gui_file_manager_dispatch(manager,&select))<0)return result;
		}
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		file_manager_action_menu_open(manager,true,x,y,SIZE_MAX);
		return 1;
	}
	if(!pressed){
		if(!manager->pointer_down)return 0;
		target=(file_manager_pointer_target)manager->pointer_target;
		control=manager->pointer_control,index=manager->pointer_index;
		file_manager_pointer_clear(manager);
		if(target==FILE_MANAGER_POINTER_DIALOG_CANCEL||
			target==FILE_MANAGER_POINTER_DIALOG_ACCEPT)
			return file_manager_dialog_hit(manager,&layout,x,y)==target?
				file_manager_dialog_activate(
					manager,target==FILE_MANAGER_POINTER_DIALOG_ACCEPT
				):0;
		if(target==FILE_MANAGER_POINTER_TOOLBAR){
			if(file_manager_pointer_control_hit(
				layout.toolbar_controls,layout.toolbar_count,x,y
			)!=control)return 0;
			{
				int result=file_manager_control_activate(
					manager,file_manager_toolbar_control(control)
				);
				return result<0?result:1;
			}
		}
		if(target==FILE_MANAGER_POINTER_ACTION_MENU){
			if(file_manager_pointer_control_hit(
				layout.action_menu_controls,layout.action_menu_count,x,y
			)!=control)return 0;
			{
				int result=file_manager_control_activate(
					manager,file_manager_action_menu_control(control)
				);
				return result<0?result:1;
			}
		}
		if(target==FILE_MANAGER_POINTER_HEADER){
			if(file_manager_pointer_control_hit(
				layout.list_header_controls,layout.list_header_count,x,y
			)!=control)return 0;
			{
				int result=file_manager_sort_activate(
					manager,(gui_file_manager_sort_field)control
				);
				return result<0?result:1;
			}
		}
		if(target==FILE_MANAGER_POINTER_PAGE){
			if(file_manager_pointer_control_hit(
				layout.page_controls,layout.page_control_count,x,y
			)!=control)return 0;
			{
				int activated=file_manager_control_activate(
					manager,file_manager_page_control(control)
				);
				return activated<0?activated:1;
			}
		}
		if(target==FILE_MANAGER_POINTER_PATH){
			if(!file_manager_pointer_contains(&layout.path,x,y))return 0;
			{
				int result=gui_file_manager_begin_prompt(
					manager,GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION
				);
				return result<0?result:1;
			}
		}
		if(target!=FILE_MANAGER_POINTER_CONTENT)return 0;
		if(file_manager_layout_entry_index(manager,&layout,x,y)!=index)return 0;
		if(touch){
			int activated;
			result=0;
			if(index!=SIZE_MAX&&(result=file_manager_input_dispatch(
				manager,GUI_FILE_MANAGER_ACTION_SELECT,index
			))<0)return result;
			activated=file_manager_pointer_release(
				manager,index,input->timestamp_ms
			);
			return activated<0?activated:(result||activated);
		}
		return file_manager_pointer_release(manager,index,input->timestamp_ms);
	}
	manager->pointer_down=true;
	manager->pointer_target=FILE_MANAGER_POINTER_NONE;
	manager->pointer_control=SIZE_MAX;
	manager->pointer_index=SIZE_MAX;
	if(manager->confirmation.visible||manager->error.visible||manager->prompt.visible){
		manager->pointer_target=file_manager_dialog_hit(manager,&layout,x,y);
		return 0;
	}
	if(manager->actions_menu_visible&&(control=file_manager_pointer_control_hit(
		layout.action_menu_controls,layout.action_menu_count,x,y
	))!=SIZE_MAX){
		manager->pointer_target=FILE_MANAGER_POINTER_ACTION_MENU;
		manager->pointer_control=control;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	control=file_manager_pointer_control_hit(
		layout.toolbar_controls,layout.toolbar_count,x,y
	);
	if(control!=SIZE_MAX){
		manager->pointer_target=FILE_MANAGER_POINTER_TOOLBAR;
		manager->pointer_control=control;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	control=file_manager_pointer_control_hit(
		layout.page_controls,layout.page_control_count,x,y
	);
	if(control!=SIZE_MAX){
		file_manager_action_menu_close(manager);
		manager->pointer_target=FILE_MANAGER_POINTER_PAGE;
		manager->pointer_control=control;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	if(file_manager_pointer_contains(&layout.path,x,y)){
		file_manager_action_menu_close(manager);
		manager->pointer_target=FILE_MANAGER_POINTER_PATH;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	control=file_manager_pointer_control_hit(
		layout.list_header_controls,layout.list_header_count,x,y
	);
	if(control!=SIZE_MAX){
		file_manager_action_menu_close(manager);
		manager->pointer_target=FILE_MANAGER_POINTER_HEADER;
		manager->pointer_control=control;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	{
		bool closed=manager->actions_menu_visible;
		file_manager_action_menu_close(manager);
		index=file_manager_layout_entry_index(manager,&layout,x,y);
		manager->pointer_target=FILE_MANAGER_POINTER_CONTENT;
		manager->pointer_index=index;
		if(index==SIZE_MAX)return closed?1:0;
	}
	if(touch)return 1;
	return file_manager_input_dispatch(
		manager,GUI_FILE_MANAGER_ACTION_SELECT,index
	);
}

static int file_manager_pointer_motion(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	file_manager_layout layout;
	gui_rect frame={0,0,width,height};
	if(!manager->pointer_down)return 0;
	if(manager->pointer_target!=FILE_MANAGER_POINTER_CONTENT)return 0;
	if(file_manager_layout_build(manager,&frame,&layout)<0)return -1;
	if(manager->pointer_index!=SIZE_MAX&&file_manager_layout_entry_index(
		manager,&layout,file_manager_coordinate(input->local_x),
		file_manager_coordinate(input->local_y)
	)!=manager->pointer_index)file_manager_pointer_clear(manager);
	return 0;
}

static void file_manager_touch_reset(gui_file_manager*manager){
	manager->touch_active=false;
	manager->touch_scroll_candidate=false;
	manager->touch_scrolling=false;
	manager->touch_start_y=0;
	manager->touch_last_y=0;
	file_manager_pointer_clear(manager);
}

static int file_manager_touch_down(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int result;
	if(manager->touch_active)return 0;
	manager->touch_active=true,manager->touch_slot=input->slot;
	manager->touch_start_y=input->local_y;
	manager->touch_last_y=input->local_y;
	manager->touch_scroll_candidate=false;
	manager->touch_scrolling=false;
	result=file_manager_pointer_button(manager,input,width,height,true,true);
	if(result<0){
		file_manager_touch_reset(manager);
		return result;
	}
	manager->touch_scroll_candidate=
		manager->pointer_target==FILE_MANAGER_POINTER_CONTENT;
	return result;
}

static int file_manager_touch_motion(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int64_t delta;
	if(!manager->touch_active||manager->touch_slot!=input->slot)return 0;
	if(!manager->touch_scroll_candidate)
		return file_manager_pointer_motion(manager,input,width,height);
	if(!manager->touch_scrolling&&file_manager_axis_distance(
		input->local_y,manager->touch_start_y
	)<FILE_MANAGER_TOUCH_SCROLL_THRESHOLD)return 0;
	if(!manager->touch_scrolling){
		manager->touch_scrolling=true;
		file_manager_pointer_clear(manager);
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
	}
	delta=file_manager_subtract_saturated(
		manager->touch_last_y,input->local_y
	);
	manager->touch_last_y=input->local_y;
	if(gui_scroll_by(&manager->model.scroll,0,delta)<0)return -1;
	return 1;
}

static int file_manager_touch_up(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int result;
	if(!manager->touch_active||manager->touch_slot!=input->slot)return 0;
	if(manager->touch_scrolling){
		file_manager_touch_reset(manager);
		return 1;
	}
	manager->touch_active=false;
	result=file_manager_pointer_button(manager,input,width,height,true,false);
	file_manager_touch_reset(manager);
	return result;
}

static void file_manager_input_reset(gui_file_manager*manager){
	manager->shift_pressed=false;
	manager->control_pressed=false;
	manager->alt_pressed=false;
	file_manager_action_menu_close(manager);
	file_manager_touch_reset(manager);
	manager->last_click_index=SIZE_MAX;
	manager->last_click_time=0;
}

int gui_file_manager_handle_window_event(
	gui_file_manager*manager,const struct window_event*event,
	uint32_t width,uint32_t height
){
	const struct window_event_input*input;
	int result;
	if(!manager||!event||!width||!height){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	input=&event->input;
	if(event->flags&WINDOW_EVENT_OVERFLOW)file_manager_input_reset(manager);
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		file_manager_input_reset(manager);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!file_manager_input_type_is(input,EV_KEY))return 0;
		manager->caps_lock=!!(input->locks&WINDOW_LOCK_CAPS);
		return file_manager_input_key(
			manager,input->input_code,input->input_value,width,height
		);
	case WINDOW_EVENT_POINTER_MOTION:
		if(input->input_type&&input->input_type!=EV_REL&&
			input->input_type!=EV_ABS)
			return 0;
		return file_manager_pointer_motion(manager,input,width,height);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(!file_manager_input_type_is(input,EV_KEY))return 0;
		if(input->input_value<0||input->input_value>1)return 0;
		return file_manager_pointer_button(
			manager,input,width,height,false,input->input_value!=0
		);
	case WINDOW_EVENT_POINTER_CANCEL:
		file_manager_pointer_clear(manager);
		return 0;
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:return 0;
	case WINDOW_EVENT_POINTER_AXIS:
		if(!file_manager_input_type_is(input,EV_REL))return 0;
		if(input->input_code!=REL_WHEEL&&input->input_code!=REL_WHEEL_HI_RES&&
			input->input_code!=REL_HWHEEL&&input->input_code!=REL_HWHEEL_HI_RES)
			return 0;
		result=0;
		if(input->input_value){
			int64_t amount,unit=manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST?
				FILE_MANAGER_ROW_HEIGHT:FILE_MANAGER_TILE_HEIGHT;
			if(input->input_code==REL_WHEEL_HI_RES||
				input->input_code==REL_HWHEEL_HI_RES)
				amount=-((int64_t)input->input_value*unit)/40;
			else amount=-(int64_t)input->input_value*unit*3;
			if(!amount)amount=input->input_value>0?-1:1;
			if(input->input_code==REL_HWHEEL||input->input_code==REL_HWHEEL_HI_RES){
				gui_file_manager_event scroll={
					.action=GUI_FILE_MANAGER_ACTION_SCROLL,
					.scroll_x=amount,
				};
				result=gui_file_manager_dispatch(manager,&scroll);
			}else{
				gui_file_manager_event scroll={
					.action=GUI_FILE_MANAGER_ACTION_SCROLL,
					.scroll_y=amount,
				};
				result=gui_file_manager_dispatch(manager,&scroll);
			}
		}
		return result<0?result:input->input_value!=0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(input->input_type&&input->input_type!=EV_ABS&&
			input->input_type!=EV_KEY)
			return 0;
		return file_manager_touch_down(manager,input,width,height);
	case WINDOW_EVENT_TOUCH_MOTION:
		return file_manager_touch_motion(manager,input,width,height);
	case WINDOW_EVENT_TOUCH_UP:
		return file_manager_touch_up(manager,input,width,height);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!manager->touch_active||manager->touch_slot!=input->slot)return 0;
		file_manager_touch_reset(manager);
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 1;
	default:return 0;
	}
}
