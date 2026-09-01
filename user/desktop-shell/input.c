/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"search-query.h"
#include"axis-navigation.h"
#include<gui/desktop-shell.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

static bool shell_hit_equal(gui_desktop_shell_hit first,gui_desktop_shell_hit second){
	return first.kind==second.kind&&first.index==second.index;
}

static bool shell_launcher_editing(const gui_desktop_shell*shell){
	return shell->launcher_open||(
		shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE&&
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME
	);
}

static bool shell_letter(uint16_t code,char*letter){
	static const char upper[]="qwertyuiop";
	static const char middle[]="asdfghjkl";
	static const char lower[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower[code-KEY_Z];return true;}
	return false;
}

static bool shell_printable_key(
	const gui_desktop_shell*shell,uint16_t code,char*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	char letter;
	if(shell_letter(code,&letter)){
		if(shell->shift_pressed)letter=(char)(letter-'a'+'A');
		*value=letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		size_t index=code==KEY_0?9:code-KEY_1;
		*value=shell->shift_pressed?shifted_digits[index]:digits[index];
		return true;
	}
	switch(code){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=shell->shift_pressed?'_':'-';return true;
	case KEY_EQUAL:*value=shell->shift_pressed?'+':'=';return true;
	case KEY_LEFTBRACE:*value=shell->shift_pressed?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=shell->shift_pressed?'}':']';return true;
	case KEY_BACKSLASH:*value=shell->shift_pressed?'|':'\\';return true;
	case KEY_SEMICOLON:*value=shell->shift_pressed?':':';';return true;
	case KEY_APOSTROPHE:*value=shell->shift_pressed?'\"':'\'';return true;
	case KEY_GRAVE:*value=shell->shift_pressed?'~':'`';return true;
	case KEY_COMMA:*value=shell->shift_pressed?'<':',';return true;
	case KEY_DOT:*value=shell->shift_pressed?'>':'.';return true;
	case KEY_SLASH:*value=shell->shift_pressed?'?':'/';return true;
	case KEY_KP0:*value='0';return true;
	case KEY_KP1:*value='1';return true;
	case KEY_KP2:*value='2';return true;
	case KEY_KP3:*value='3';return true;
	case KEY_KP4:*value='4';return true;
	case KEY_KP5:*value='5';return true;
	case KEY_KP6:*value='6';return true;
	case KEY_KP7:*value='7';return true;
	case KEY_KP8:*value='8';return true;
	case KEY_KP9:*value='9';return true;
	default:return false;
	}
}

static int shell_launcher_selection(
	gui_desktop_shell*shell,int direction
){
	size_t count=shell->launcher_match_count;
	size_t selection=shell->launcher_selection;
	size_t columns=shell->launcher_columns?:1;
	if(!count){shell->launcher_selection=GUI_DESKTOP_SHELL_NO_INDEX;return 0;}
	if(selection>=count)selection=0;
	if(direction==(int)columns){
		selection+=columns;
		if(selection>=count)selection%=columns;
	}else if(direction==-(int)columns){
		if(selection>=columns)selection-=columns;
		else{
			size_t last=((count-1)/columns)*columns;
			selection=last+(selection%columns);
			if(selection>=count)selection=count-1;
		}
	}else if(direction>0)selection=(selection+1)%count;
	else if(selection)selection--;
	else selection=count-1;
	shell->launcher_selection=selection;
	if(shell->launcher_page_size)
		shell->launcher_page=selection/shell->launcher_page_size;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_launcher_query_key(
	gui_desktop_shell*shell,uint16_t code
){
	char value;
	size_t length=shell->launcher_query_length;
	if(code==KEY_PAGEUP)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS,0}
		);
	if(code==KEY_PAGEDOWN)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT,0}
		);
	if(code==KEY_UP)return shell_launcher_selection(shell,-(int)shell->launcher_columns);
	if(code==KEY_DOWN)return shell_launcher_selection(shell,(int)shell->launcher_columns);
	if(code==KEY_LEFT)return shell_launcher_selection(shell,-1);
	if(code==KEY_RIGHT)return shell_launcher_selection(shell,1);
	if(code==KEY_ENTER||code==KEY_KPENTER){
		if(shell->launcher_selection>=shell->launcher_match_count)return 0;
		return gui_desktop_shell_activate(shell,(gui_desktop_shell_hit){
			GUI_DESKTOP_SHELL_HIT_APP,
			shell->launcher_matches[shell->launcher_selection],
		});
	}
	if(code==KEY_BACKSPACE){
		if(length){
			(void)desktop_shell_search_query_truncate(
				shell->launcher_query,&shell->launcher_query_length
			);
			return gui_desktop_shell_set_launcher_query(
				shell,desktop_shell_search_query_text(shell->launcher_query)
			);
		}
		if(shell->launcher_open){
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
			);
		}
		return 0;
	}
	if(code==KEY_ESC||code==KEY_BACK){
		if(length)return gui_desktop_shell_set_launcher_query(shell,"");
		if(shell->launcher_open){
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
			);
		}
		return 0;
	}
	if(!shell_printable_key(shell,code,&value))return 0;
	if(desktop_shell_search_query_append(
		&shell->launcher_query,&shell->launcher_query_length,
		&shell->launcher_query_capacity,value
	)<0){
		shell->last_error=errno;
		return -1;
	}
	return gui_desktop_shell_set_launcher_query(
		shell,desktop_shell_search_query_text(shell->launcher_query)
	);
}

static int shell_close_active_task(gui_desktop_shell*shell){
	if(shell->active_task>=shell->task_count)return 0;
	return gui_desktop_shell_close_task(shell,shell->active_task);
}

static gui_point shell_clamp_pointer(const gui_desktop_shell*shell,gui_point point){
	if(point.x<0)point.x=0;
	else if((uint32_t)point.x>=shell->width)point.x=(int32_t)shell->width-1;
	if(point.y<0)point.y=0;
	else if((uint32_t)point.y>=shell->height)point.y=(int32_t)shell->height-1;
	return point;
}

int gui_desktop_shell_pointer(
	gui_desktop_shell*shell,gui_point point,bool pressed
){
	gui_desktop_shell_hit hit;
	int result=0;
	if(!shell||!shell->width||!shell->height){errno=EINVAL;return -1;}
	point=shell_clamp_pointer(shell,point);
	hit=gui_desktop_shell_hit_test(shell,point);
	if(point.x!=shell->pointer.x||point.y!=shell->pointer.y||
		!shell_hit_equal(hit,shell->hover))shell->dirty=true;
	shell->pointer=point,shell->hover=hit;
	if(pressed&&!shell->pointer_pressed){
		shell->pointer_pressed=true,shell->pressed=hit,shell->dirty=true;
	}else if(!pressed&&shell->pointer_pressed){
		shell->pointer_pressed=false,shell->dirty=true;
		if(shell_hit_equal(shell->pressed,hit)){
			if(hit.kind==GUI_DESKTOP_SHELL_HIT_NONE&&shell->launcher_open&&
				!gui_rect_contains(&shell->layout.launcher_popup,point)){
				result=gui_desktop_shell_activate(
					shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
				);
			}else result=gui_desktop_shell_activate(shell,hit);
		}
		shell->pressed=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
	}
	return result;
}

static int shell_cycle_task(gui_desktop_shell*shell){
	size_t start=shell->active_task<shell->task_count?shell->active_task+1:0;
	size_t index=start;
	uint32_t desktop=shell->desktops[shell->active_desktop];
	if(start==shell->task_count)index=0;
	for(size_t offset=0;offset<shell->task_count;offset++){
		if(!shell->tasks[index].close_requested&&
			(shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE||
			shell->tasks[index].desktop_id==desktop))
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,index}
			);
		if(index+1==shell->task_count)index=0;
		else index++;
	}
	return 0;
}

static int shell_adjacent_desktop(gui_desktop_shell*shell,int direction){
	size_t index;
	if(shell->desktop_count<2)return 0;
	if(direction<0)
		index=shell->active_desktop?shell->active_desktop-1:shell->desktop_count-1;
	else index=(shell->active_desktop+1)%shell->desktop_count;
	return gui_desktop_shell_activate(
		shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,index}
	);
}

static int shell_axis_layout_update(gui_desktop_shell*shell){
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_axis_page_launcher(gui_desktop_shell*shell,int steps){
	size_t current=shell->launcher_page,offset=0,selection,page;
	page=desktop_shell_axis_page(current,shell->launcher_page_count,steps);
	if(page==current||!shell->launcher_page_size||!shell->launcher_match_count)return 0;
	if(shell->launcher_selection<shell->launcher_match_count&&
		shell->launcher_selection/shell->launcher_page_size==current)
		offset=shell->launcher_selection%shell->launcher_page_size;
	selection=page*shell->launcher_page_size+offset;
	if(selection>=shell->launcher_match_count)selection=shell->launcher_match_count-1U;
	shell->launcher_page=page,shell->launcher_selection=selection;
	return shell_axis_layout_update(shell);
}

static int shell_axis_page_tasks(gui_desktop_shell*shell,int steps){
	size_t page=desktop_shell_axis_page(shell->task_page,shell->task_page_count,steps);
	if(page==shell->task_page)return 0;
	shell->task_page=page,shell->task_page_follow_active=false;
	return shell_axis_layout_update(shell);
}

static int shell_axis_page_desktops(gui_desktop_shell*shell,int steps){
	size_t page=desktop_shell_axis_page(shell->desktop_page,shell->desktop_page_count,steps);
	if(page==shell->desktop_page)return 0;
	shell->desktop_page=page,shell->desktop_page_follow_active=false;
	return shell_axis_layout_update(shell);
}

static int shell_axis(
	gui_desktop_shell*shell,gui_point point,uint16_t code,int64_t value
){
	gui_desktop_shell_hit hit;
	size_t desktop;
	int steps;
	if(gui_desktop_shell_pointer(shell,point,shell->pointer_pressed)<0)return -1;
	steps=desktop_shell_axis_steps(
		&shell->vertical_axis_remainder,&shell->horizontal_axis_remainder,
		code,value
	);
	if(!steps)return 0;
	if(shell_launcher_editing(shell))return shell_axis_page_launcher(shell,steps);
	hit=shell->hover;
	switch(hit.kind){
	case GUI_DESKTOP_SHELL_HIT_DESKTOP:
		desktop=desktop_shell_axis_wrap(shell->active_desktop,shell->desktop_count,steps);
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,desktop}
		);
	case GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS:
	case GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT:return shell_axis_page_desktops(shell,steps);
	case GUI_DESKTOP_SHELL_HIT_TASK:
	case GUI_DESKTOP_SHELL_HIT_TASK_CLOSE:
	case GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS:
	case GUI_DESKTOP_SHELL_HIT_TASK_NEXT:return shell_axis_page_tasks(shell,steps);
	default:return 0;
	}
}

int gui_desktop_shell_key(gui_desktop_shell*shell,uint16_t code,int32_t value){
	bool pressed=value!=0;
	if(!shell||value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTALT:
	case KEY_RIGHTALT:shell->alt_pressed=pressed;return 0;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:shell->ctrl_pressed=pressed;return 0;
	case KEY_LEFTMETA:
	case KEY_RIGHTMETA:shell->meta_pressed=pressed;return 0;
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:shell->shift_pressed=pressed;return 0;
	}
	if(value!=1)return 0;
	if(code==KEY_Q&&shell->ctrl_pressed&&shell->alt_pressed){
		gui_desktop_shell_request_exit(shell);
		return 0;
	}
	if(code==KEY_Q&&shell->meta_pressed)return shell_close_active_task(shell);
	if(code>=KEY_F1&&code<=KEY_F8){
		size_t index=(size_t)(code-KEY_F1);
		if(index<shell->desktop_count)
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,index}
			);
		return 0;
	}
	if(code==KEY_TAB&&shell->alt_pressed)return shell_cycle_task(shell);
	if(code==KEY_LEFT&&shell->alt_pressed)return shell_adjacent_desktop(shell,-1);
	if(code==KEY_RIGHT&&shell->alt_pressed)return shell_adjacent_desktop(shell,1);
	if(code==KEY_MENU){
		if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0}
			);
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0}
		);
	}
	if(code==KEY_HOMEPAGE||code==KEY_HOME)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0}
		);
	if(shell_launcher_editing(shell))return shell_launcher_query_key(shell,code);
	if(code==KEY_BACK||code==KEY_ESC)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
		);
	if((code==KEY_ENTER||code==KEY_SPACE)&&shell->hover.kind!=GUI_DESKTOP_SHELL_HIT_NONE)
		return gui_desktop_shell_activate(shell,shell->hover);
	return 0;
}

void gui_desktop_shell_global_reset(gui_desktop_shell*shell){
	if(!shell)return;
	shell->alt_pressed=false;
	shell->ctrl_pressed=false;
	shell->meta_pressed=false;
	shell->shift_pressed=false;
}

int gui_desktop_shell_global_key(
	gui_desktop_shell*shell,uint16_t code,int32_t value
){
	bool pressed=value!=0;
	if(!shell||value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
		case KEY_LEFTALT:
		case KEY_RIGHTALT:shell->alt_pressed=pressed;return 0;
		case KEY_LEFTCTRL:
		case KEY_RIGHTCTRL:shell->ctrl_pressed=pressed;return 0;
		case KEY_LEFTMETA:
		case KEY_RIGHTMETA:shell->meta_pressed=pressed;return 0;
		case KEY_LEFTSHIFT:
		case KEY_RIGHTSHIFT:shell->shift_pressed=pressed;return 0;
	}
	if(value!=1)return 0;
	if(code==KEY_Q&&shell->ctrl_pressed&&shell->alt_pressed){
		gui_desktop_shell_request_exit(shell);
		return 0;
	}
	if(code==KEY_Q&&shell->meta_pressed)return shell_close_active_task(shell);
	if(code==KEY_TAB&&shell->alt_pressed)return shell_cycle_task(shell);
	if(code==KEY_LEFT&&shell->alt_pressed&&shell->ctrl_pressed)
		return shell_adjacent_desktop(shell,-1);
	if(code==KEY_RIGHT&&shell->alt_pressed&&shell->ctrl_pressed)
		return shell_adjacent_desktop(shell,1);
	if(code>=KEY_1&&code<=KEY_8&&shell->meta_pressed){
		size_t index=(size_t)(code-KEY_1);
		if(index<shell->desktop_count)
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,index}
			);
		return 0;
	}
	if(code==KEY_MENU||(code==KEY_SPACE&&shell->meta_pressed)){
		gui_desktop_shell_hit_kind kind=shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP?
			GUI_DESKTOP_SHELL_HIT_LAUNCHER:GUI_DESKTOP_SHELL_HIT_NAV_HOME;
		return gui_desktop_shell_activate(shell,(gui_desktop_shell_hit){kind,0});
	}
	if(code==KEY_HOMEPAGE)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0}
		);
	if(shell_launcher_editing(shell))return shell_launcher_query_key(shell,code);
	if(code==KEY_BACK)
		return gui_desktop_shell_activate(
			shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
		);
	return 0;
}

void gui_desktop_shell_input_init(
	gui_desktop_shell_input*input,uint32_t width,uint32_t height
){
	if(!input)return;
	memset(input,0,sizeof(*input));
	input->pointer=(gui_point){(int32_t)(width/2),(int32_t)(height/2)};
	input->pending_x=input->pointer.x,input->pending_y=input->pointer.y;
}

int gui_desktop_shell_input_set_absolute(
	gui_desktop_shell_input*input,int32_t x_min,int32_t x_max,
	int32_t y_min,int32_t y_max
){
	if(!input||x_min>=x_max||y_min>=y_max){errno=EINVAL;return -1;}
	input->abs_x_min=x_min,input->abs_x_max=x_max;
	input->abs_y_min=y_min,input->abs_y_max=y_max;
	input->absolute_x=true,input->absolute_y=true;
	return 0;
}

static int32_t shell_map_absolute(
	int32_t value,int32_t minimum,int32_t maximum,uint32_t extent
){
	int64_t offset,range;
	if(value<minimum)value=minimum;
	else if(value>maximum)value=maximum;
	if(extent<=1)return 0;
	offset=(int64_t)value-minimum,range=(int64_t)maximum-minimum;
	return (int32_t)((offset*(extent-1))/range);
}

static int32_t shell_add_relative(int32_t value,int32_t delta){
	int64_t result=(int64_t)value+delta;
	if(result>INT32_MAX)return INT32_MAX;
	if(result<INT32_MIN)return INT32_MIN;
	return (int32_t)result;
}

static int64_t shell_add_axis(int64_t value,int64_t increment){
	if(increment>0&&value>INT64_MAX-increment)return INT64_MAX;
	if(increment<0&&value<INT64_MIN-increment)return INT64_MIN;
	return value+increment;
}

static void shell_input_axis_accumulate(
	gui_desktop_shell_input*input,uint16_t code,int32_t value
){
	gui_desktop_shell_axis_input*axis;
	bool high_resolution;
	switch(code){
	case REL_WHEEL:axis=&input->vertical_axis,high_resolution=false;break;
	case REL_WHEEL_HI_RES:axis=&input->vertical_axis,high_resolution=true;break;
	case REL_HWHEEL:axis=&input->horizontal_axis,high_resolution=false;break;
	case REL_HWHEEL_HI_RES:axis=&input->horizontal_axis,high_resolution=true;break;
	default:return;
	}
	if(high_resolution){
		axis->high_resolution=shell_add_axis(axis->high_resolution,value);
		axis->high_resolution_seen=true;
	}else{
		axis->legacy=shell_add_axis(axis->legacy,value);
		axis->legacy_seen=true;
	}
	input->pending=true;
}

static bool shell_input_axis_resolve(
	const gui_desktop_shell_axis_input*axis,
	uint16_t legacy_code,uint16_t high_resolution_code,
	uint16_t*code,int64_t*value
){
	if(axis->high_resolution_seen){
		*code=high_resolution_code,*value=axis->high_resolution;
		return *value!=0;
	}
	if(axis->legacy_seen){
		*code=legacy_code,*value=axis->legacy;
		return *value!=0;
	}
	*code=0,*value=0;
	return false;
}

static void shell_input_axis_reset(gui_desktop_shell_axis_input*axis){
	memset(axis,0,sizeof(*axis));
}

static void shell_input_absolute_x(
	const gui_desktop_shell*shell,gui_desktop_shell_input*input,int32_t value
){
	if(input->absolute_x)
		input->pending_x=shell_map_absolute(
			value,input->abs_x_min,input->abs_x_max,shell->width
		);
	else input->pending_x=value;
	input->pending=true;
}

static void shell_input_absolute_y(
	const gui_desktop_shell*shell,gui_desktop_shell_input*input,int32_t value
){
	if(input->absolute_y)
		input->pending_y=shell_map_absolute(
			value,input->abs_y_min,input->abs_y_max,shell->height
		);
	else input->pending_y=value;
	input->pending=true;
}

static int shell_input_sync(
	gui_desktop_shell*shell,gui_desktop_shell_input*input
){
	uint16_t vertical_code=0,horizontal_code=0;
	int64_t vertical_value=0,horizontal_value=0;
	bool vertical,horizontal;
	int result=0;
	if(!input->pending)return 0;
	vertical=shell_input_axis_resolve(
		&input->vertical_axis,REL_WHEEL,REL_WHEEL_HI_RES,
		&vertical_code,&vertical_value
	);
	horizontal=shell_input_axis_resolve(
		&input->horizontal_axis,REL_HWHEEL,REL_HWHEEL_HI_RES,
		&horizontal_code,&horizontal_value
	);
	shell_input_axis_reset(&input->vertical_axis);
	shell_input_axis_reset(&input->horizontal_axis);
	input->pointer=(gui_point){input->pending_x,input->pending_y};
	input->pressed=input->pending_pressed;
	input->pending=false;
	result=gui_desktop_shell_pointer(shell,input->pointer,input->pressed);
	input->pointer=shell->pointer;
	input->pending_x=input->pointer.x,input->pending_y=input->pointer.y;
	if(result<0)return result;
	if(vertical&&(result=shell_axis(
		shell,input->pointer,vertical_code,vertical_value
	))<0)return result;
	if(horizontal)result=shell_axis(
		shell,input->pointer,horizontal_code,horizontal_value
	);
	return result;
}

int gui_desktop_shell_handle_evdev(
	gui_desktop_shell*shell,gui_desktop_shell_input*input,
	const struct input_event*event
){
	if(!shell||!input||!event){errno=EINVAL;return -1;}
	switch(event->type){
	case EV_SYN:
		if(event->code==SYN_REPORT)return shell_input_sync(shell,input);
		if(event->code==SYN_DROPPED){
			input->pending=false,input->pending_pressed=false,input->pressed=false;
			shell_input_axis_reset(&input->vertical_axis);
			shell_input_axis_reset(&input->horizontal_axis);
			input->touch_active=false;
			return gui_desktop_shell_pointer(shell,input->pointer,false);
		}
		return 0;
	case EV_REL:
		if(event->code==REL_X)
			input->pending_x=shell_add_relative(input->pending_x,event->value),input->pending=true;
		else if(event->code==REL_Y)
			input->pending_y=shell_add_relative(input->pending_y,event->value),input->pending=true;
		else shell_input_axis_accumulate(input,event->code,event->value);
		return 0;
	case EV_ABS:
		if(event->code==ABS_X)
			shell_input_absolute_x(shell,input,event->value);
		else if(event->code==ABS_Y)
			shell_input_absolute_y(shell,input,event->value);
		else if(event->code==ABS_MT_SLOT){
			if(event->value<0){errno=EINVAL;return -1;}
			input->current_touch_slot=(uint32_t)event->value;
		}else if(event->code==ABS_MT_POSITION_X){
			if(!input->touch_active||input->current_touch_slot==input->touch_slot)
				shell_input_absolute_x(shell,input,event->value);
		}else if(event->code==ABS_MT_POSITION_Y){
			if(!input->touch_active||input->current_touch_slot==input->touch_slot)
				shell_input_absolute_y(shell,input,event->value);
		}else if(event->code==ABS_MT_TRACKING_ID){
			if(event->value>=0&&!input->touch_active){
				input->touch_active=true,input->touch_slot=input->current_touch_slot;
				input->pending_pressed=true,input->pending=true;
			}else if(event->value<0&&input->touch_active&&
				input->current_touch_slot==input->touch_slot){
				input->touch_active=false,input->pending_pressed=false,input->pending=true;
			}
		}
		return 0;
	case EV_KEY:
		if(event->code==BTN_LEFT||event->code==BTN_TOUCH){
			input->pending_pressed=event->value!=0,input->pending=true;
			return 0;
		}
		if(event->code==BTN_RIGHT&&event->value==0)
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
			);
		return gui_desktop_shell_key(shell,event->code,event->value);
	default:return 0;
	}
}

static int32_t shell_window_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static int shell_window_pointer(
	gui_desktop_shell*shell,const struct window_event*event,bool pressed
){
	gui_point point={
		.x=shell_window_coordinate(event->input.local_x),
		.y=shell_window_coordinate(event->input.local_y),
	};
	return gui_desktop_shell_pointer(shell,point,pressed);
}

static void shell_window_reset(gui_desktop_shell*shell,gui_desktop_shell_input*input){
	shell->alt_pressed=false;
	shell->ctrl_pressed=false;
	shell->meta_pressed=false;
	shell->shift_pressed=false;
	input->touch_active=false,input->pending=false;
	input->pending_pressed=false,input->pressed=false;
	if(shell->pointer_pressed)(void)gui_desktop_shell_pointer(shell,shell->pointer,false);
}

int gui_desktop_shell_handle_window_event(
	gui_desktop_shell*shell,gui_desktop_shell_input*input,
	const struct window_event*event
){
	if(!shell||!input||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW)shell_window_reset(shell,input);
	if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:shell_window_reset(shell,input);return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		return gui_desktop_shell_key(shell,event->input.input_code,event->input.input_value);
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_MOTION:
		return shell_window_pointer(shell,event,shell->pointer_pressed);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(event->input.input_code==BTN_LEFT)
			return shell_window_pointer(shell,event,event->input.input_value!=0);
		if(event->input.input_code==BTN_RIGHT&&event->input.input_value==0)
			return gui_desktop_shell_activate(
				shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0}
			);
		return 0;
	case WINDOW_EVENT_POINTER_AXIS:
		if(event->input.input_type&&event->input.input_type!=EV_REL)return 0;
		return shell_axis(
			shell,(gui_point){
				shell_window_coordinate(event->input.local_x),
				shell_window_coordinate(event->input.local_y),
			},event->input.input_code,event->input.input_value
		);
	case WINDOW_EVENT_POINTER_CANCEL:
		return shell_window_pointer(shell,event,false);
	case WINDOW_EVENT_POINTER_LEAVE:
		if(shell->hover.kind!=GUI_DESKTOP_SHELL_HIT_NONE){
			shell->hover=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
			shell->dirty=true;
		}
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(input->touch_active)return 0;
		input->touch_active=true,input->touch_slot=event->input.slot;
		return shell_window_pointer(shell,event,true);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(!input->touch_active||input->touch_slot!=event->input.slot)return 0;
		return shell_window_pointer(shell,event,true);
	case WINDOW_EVENT_TOUCH_UP:
		if(!input->touch_active||input->touch_slot!=event->input.slot)return 0;
		input->touch_active=false;
		return shell_window_pointer(shell,event,false);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!input->touch_active||input->touch_slot!=event->input.slot)return 0;
		input->touch_active=false;
		return shell_window_pointer(shell,event,false);
	default:return 0;
	}
}
