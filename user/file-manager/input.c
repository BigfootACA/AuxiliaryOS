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
	gui_file_manager*manager,uint16_t code,int32_t value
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
		if(value==1)manager->caps_lock=!manager->caps_lock;
		return 0;
	}
	if(manager->prompt.visible)return file_manager_prompt_key(manager,code,value);
	if(value!=1&&value!=2)return 0;
	if(value==2&&code!=KEY_LEFT&&code!=KEY_RIGHT&&code!=KEY_UP&&
		code!=KEY_DOWN&&code!=KEY_HOME&&code!=KEY_END&&
		code!=KEY_PAGEUP&&code!=KEY_PAGEDOWN)return 0;
	if(manager->confirmation.visible||manager->error.visible){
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
	if(code==KEY_F2)return gui_file_manager_begin_prompt(
		manager,GUI_FILE_MANAGER_PROMPT_RENAME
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
	if(code==KEY_F5)
		return file_manager_input_dispatch(
			manager,GUI_FILE_MANAGER_ACTION_REFRESH,0
		);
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

static gui_file_manager_action file_manager_toolbar_action(
	int32_t x,int32_t y,uint32_t width
){
	static const uint32_t button_widths[]={30,30,30,68,46,46,58};
	static const gui_file_manager_action actions[]={
		GUI_FILE_MANAGER_ACTION_BACK,
		GUI_FILE_MANAGER_ACTION_FORWARD,
		GUI_FILE_MANAGER_ACTION_UP,
		GUI_FILE_MANAGER_ACTION_REFRESH,
		GUI_FILE_MANAGER_ACTION_LIST_VIEW,
		GUI_FILE_MANAGER_ACTION_GRID_VIEW,
		GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN,
	};
	int32_t left=FILE_MANAGER_TOOLBAR_PADDING;
	if(y<4||(uint32_t)y>=FILE_MANAGER_TOOLBAR_HEIGHT-4||x<0||
		(uint32_t)x>=width)return (gui_file_manager_action)-1;
	for(size_t index=0;index<sizeof(actions)/sizeof(actions[0]);index++){
		if(x>=left&&x-left<(int32_t)button_widths[index])return actions[index];
		left+=(int32_t)(button_widths[index]+FILE_MANAGER_TOOLBAR_SPACING);
		if((uint32_t)left>=width)return (gui_file_manager_action)-1;
	}
	return (gui_file_manager_action)-1;
}

static size_t file_manager_content_index(
	const gui_file_manager*manager,int32_t x,int32_t y,
	uint32_t width,uint32_t height
){
	uint64_t local_y,offset,columns,row,column,index;
	uint32_t content_top=FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT;
	uint32_t content_bottom=height>FILE_MANAGER_STATUS_HEIGHT?
		height-FILE_MANAGER_STATUS_HEIGHT:0;
	if(x<0||y<(int32_t)content_top||(uint32_t)y>=content_bottom||
		(uint32_t)x>=width)return SIZE_MAX;
	local_y=(uint32_t)y-content_top;
	offset=manager->model.scroll.offset_y;
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST){
		if(local_y<FILE_MANAGER_HEADER_HEIGHT)return SIZE_MAX;
		local_y-=FILE_MANAGER_HEADER_HEIGHT;
		if(offset>UINT64_MAX-local_y)local_y=UINT64_MAX;
		else local_y+=offset;
		index=local_y/FILE_MANAGER_ROW_HEIGHT;
	}else{
		columns=width/FILE_MANAGER_TILE_WIDTH;
		if(!columns)columns=1;
		if(offset>UINT64_MAX-local_y)local_y=UINT64_MAX;
		else local_y+=offset;
		row=local_y/FILE_MANAGER_TILE_HEIGHT;
		column=(uint32_t)x/FILE_MANAGER_TILE_WIDTH;
		if(column>=columns)return SIZE_MAX;
		if(row>(UINT64_MAX-column)/columns)return SIZE_MAX;
		index=row*columns+column;
	}
	return index<manager->model.count?(size_t)index:SIZE_MAX;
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
	gui_file_manager_action action;
	size_t index;
	int32_t x=file_manager_coordinate(input->local_x);
	int32_t y=file_manager_coordinate(input->local_y);
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	if(manager->confirmation.visible||manager->error.visible){
		manager->pointer_down=false;
		manager->pointer_toolbar=false;
		manager->pointer_index=SIZE_MAX;
		return 0;
	}
	if(!pressed){
		if(!manager->pointer_down)return 0;
		manager->pointer_down=false;
		if(manager->pointer_toolbar){
			manager->pointer_toolbar=false;
			action=manager->pointer_action;
			manager->pointer_action=(gui_file_manager_action)-1;
			return action==(gui_file_manager_action)-1||
				file_manager_toolbar_action(x,y,width)!=action?0:
				file_manager_input_dispatch(manager,action,0);
		}
		index=file_manager_content_index(manager,x,y,width,height);
		if(index!=manager->pointer_index){
			manager->pointer_index=SIZE_MAX;
			return 0;
		}
		manager->pointer_index=SIZE_MAX;
		return file_manager_pointer_release(manager,index,input->timestamp_ms);
	}
	manager->pointer_down=true;
	action=file_manager_toolbar_action(x,y,width);
	if(action!=(gui_file_manager_action)-1){
		manager->pointer_toolbar=true;
		manager->pointer_action=action;
		manager->pointer_index=SIZE_MAX;
		manager->last_click_index=SIZE_MAX;
		manager->last_click_time=0;
		return 0;
	}
	manager->pointer_toolbar=false;
	index=file_manager_content_index(manager,x,y,width,height);
	manager->pointer_index=index;
	if(index==SIZE_MAX)return 0;
	return file_manager_input_dispatch(
		manager,GUI_FILE_MANAGER_ACTION_SELECT,index
	);
}

static int file_manager_pointer_motion(
	gui_file_manager*manager,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	if(!manager->pointer_down)return 0;
	if(manager->pointer_toolbar)return 0;
	if(manager->pointer_index!=SIZE_MAX&&file_manager_content_index(
		manager,file_manager_coordinate(input->local_x),
		file_manager_coordinate(input->local_y),width,height
	)!=manager->pointer_index)manager->pointer_index=SIZE_MAX;
	return 0;
}

static void file_manager_input_reset(gui_file_manager*manager){
	manager->shift_pressed=false;
	manager->control_pressed=false;
	manager->alt_pressed=false;
	manager->pointer_down=false;
	manager->pointer_toolbar=false;
	manager->pointer_index=SIZE_MAX;
	manager->pointer_action=(gui_file_manager_action)-1;
	manager->touch_active=false;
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
		return file_manager_input_key(
			manager,input->input_code,input->input_value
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
		manager->pointer_down=false,manager->pointer_toolbar=false;
		manager->pointer_index=SIZE_MAX;
		manager->pointer_action=(gui_file_manager_action)-1;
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
		if(manager->touch_active)return 0;
		manager->touch_active=true,manager->touch_slot=input->slot;
		return file_manager_pointer_button(
			manager,input,width,height,true,true
		);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(!manager->touch_active||manager->touch_slot!=input->slot)return 0;
		return file_manager_pointer_motion(manager,input,width,height);
	case WINDOW_EVENT_TOUCH_UP:
		if(!manager->touch_active||manager->touch_slot!=input->slot)return 0;
		manager->touch_active=false;
		return file_manager_pointer_button(
			manager,input,width,height,true,false
		);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(manager->touch_active)manager->touch_active=false;
		manager->pointer_down=false,manager->pointer_toolbar=false;
		manager->pointer_index=SIZE_MAX;
		manager->pointer_action=(gui_file_manager_action)-1;
		return 0;
	default:return 0;
	}
}
