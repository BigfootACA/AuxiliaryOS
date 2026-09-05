/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<gui/activity.h>
#include<gui/font.h>
#include<gui/lvgl-fonts.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<time.h>
#include<unistd.h>

static uint64_t wm_now_ms(void);
static void wm_sleep_ms(int milliseconds);
static int wm_manager_set_desktop(wm_state*state,uint32_t id,uint32_t desktop_id);
static int wm_present_frame_chrome(wm_frame*frame);

void wm_state_note_activity(
	wm_state*state,const struct window_event*event
){
	uint64_t timestamp_ms;
	if(!state||!event||!(event->flags&WINDOW_EVENT_GLOBAL)||
		!gui_window_event_is_activity(event))return;
	timestamp_ms=gui_window_event_activity_ms(event);
	if(!timestamp_ms)timestamp_ms=wm_now_ms();
	state->last_activity_ms=gui_activity_merge(
		state->last_activity_ms,timestamp_ms
	);
}

int wm_frame_reserve(wm_state*state,size_t needed){
	size_t old_capacity,next_capacity;
	wm_frame**frames;
	if(!state){errno=EINVAL;return -1;}
	if(needed<=state->frame_capacity)return 0;
	old_capacity=state->frame_capacity;
	next_capacity=old_capacity?old_capacity:WM_INITIAL_FRAME_CAPACITY;
	while(next_capacity<needed){
		if(next_capacity>SIZE_MAX/2U){
			next_capacity=needed;
			break;
		}
		next_capacity*=2U;
	}
	if(next_capacity>SIZE_MAX/sizeof(*frames)){
		errno=EOVERFLOW;
		return -1;
	}
	frames=realloc(state->frames,next_capacity*sizeof(*frames));
	if(!frames)return -1;
	memset(
		frames+old_capacity,0,
		(next_capacity-old_capacity)*sizeof(*frames)
	);
	state->frames=frames;
	state->frame_capacity=next_capacity;
	return 0;
}

int wm_ipc_client_reserve(wm_state*state,size_t needed){
	struct wm_ipc_client*clients;
	size_t old_capacity,next_capacity;
	if(!state){errno=EINVAL;return -1;}
	if(needed<=state->ipc_capacity)return 0;
	old_capacity=state->ipc_capacity;
	next_capacity=old_capacity?:WM_INITIAL_IPC_CAPACITY;
	while(next_capacity<needed){
		if(next_capacity>SIZE_MAX/2U){
			next_capacity=needed;
			break;
		}
		next_capacity*=2U;
	}
	if(next_capacity>SIZE_MAX/sizeof(*clients)){errno=EOVERFLOW;return -1;}
	clients=realloc(state->ipc_clients,next_capacity*sizeof(*clients));
	if(!clients)return -1;
	memset(
		clients+old_capacity,0,
		(next_capacity-old_capacity)*sizeof(*clients)
	);
	state->ipc_clients=clients;
	state->ipc_capacity=next_capacity;
	return 0;
}

static wm_frame*wm_find_client(wm_state*state,uint32_t client_id){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->client_id==client_id)
			return state->frames[index];
	return NULL;
}

static wm_frame*wm_find_frame(wm_state*state,uint32_t id){
	wm_frame*frame=wm_find_client(state,id);
	if(frame)return frame;
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->frame_id==id)
			return state->frames[index];
	return NULL;
}

int wm_dispatch_frame_request(wm_state*state,uint32_t type,uint32_t id){
	wm_frame*frame;
	if(!state){errno=EINVAL;return -1;}
	if(type!=WM_MSG_MINIMIZE&&type!=WM_MSG_TOGGLE_MAXIMIZE&&
		type!=WM_MSG_SNAP_LEFT&&type!=WM_MSG_SNAP_RIGHT&&
		type!=WM_MSG_RESTORE_OR_MINIMIZE){
		errno=EINVAL;
		return -1;
	}
	if(!(frame=wm_find_frame(state,id))){errno=ENOENT;return -1;}
	if(type==WM_MSG_MINIMIZE)return wm_frame_minimize(state,frame);
	if(type==WM_MSG_TOGGLE_MAXIMIZE)return wm_frame_toggle_maximize(state,frame);
	if(type==WM_MSG_RESTORE_OR_MINIMIZE)
		return wm_frame_restore_or_minimize(state,frame);
	return wm_frame_toggle_snap(
		state,frame,
		type==WM_MSG_SNAP_LEFT?WM_FRAME_SNAP_LEFT:WM_FRAME_SNAP_RIGHT
	);
}

static bool wm_is_frame_window(const wm_state*state,uint32_t id){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->frame_id==id)return true;
	return false;
}

static bool wm_is_shell_chrome(const struct window_ioctl_window*window){
	if(!window)return false;
	return !strcmp(window->title,"Desktop Shell")||
		!strcmp(window->title,"Notifications")||
		!strcmp(window->title,"Window Frame")||
		!strcmp(window->title,"Lock Screen")||
		!strcmp(window->title,"System IME")||
		!strcmp(window->title,"Apps Launcher")||
		!strcmp(window->title,"Pointer Cursor");
}

static bool wm_is_global_chrome(const struct window_ioctl_window*window){
	if(!window)return false;
	return !strcmp(window->title,"Desktop Shell")||
		!strcmp(window->title,"Notifications")||
		!strcmp(window->title,"Lock Screen")||
		!strcmp(window->title,"System IME")||
		!strcmp(window->title,"Apps Launcher")||
		!strcmp(window->title,"Pointer Cursor");
}

static void wm_recompute_layout(wm_state*state){
	if(!state)return;
	state->mobile_layout=shell_prefs_mode_is_mobile(
		state->prefs.mode,state->output_width,state->output_height
	);
	if(state->mobile_layout){
		shell_prefs_safe_area(
			&state->prefs,state->output_width,state->output_height,
			&state->status_h,&state->nav_h
		);
		if(state->ime_visible)
			state->ime_h=shell_prefs_scale(220,state->prefs.dpi);
		else state->ime_h=0;
	}else{
		state->status_h=0;
		state->nav_h=0;
		state->ime_h=0;
	}
}

int wm_state_reload_prefs(wm_state*state){
	if(!state){errno=EINVAL;return -1;}
	if(shell_prefs_load(&state->prefs,NULL)<0&&errno!=ENOENT)return -1;
	wm_recompute_layout(state);
	return 0;
}

void wm_state_apply_layout(wm_state*state){
	wm_recompute_layout(state);
}

static bool wm_should_decorate(
	const wm_state*state,const struct window_ioctl_window*window
){
	if(!window||(window->flags&WINDOW_STATE_MANAGER))return false;
	if(wm_is_frame_window(state,window->id))return false;
	if(wm_is_shell_chrome(window))return false;
	if(state->mobile_layout)return false;
	if(!wm_frame_size_allows_decoration(window->width,window->height))return false;
	return wm_frame_decoration_fits(state,window);
}

static int wm_apply_mobile_inset(
	wm_state*state,const struct window_ioctl_window*window
){
	uint32_t bottom,width,height,max_h;
	int64_t x,y;
	bool moved=false,resized=false;
	if(!state->mobile_layout||!window||wm_is_shell_chrome(window))return 0;
	if(window->flags&WINDOW_STATE_MANAGER)return 0;
	bottom=state->nav_h+state->ime_h;
	if(state->output_height<=state->status_h+bottom)return 0;
	/*
	 * Keep apps inside the shell workspace. Only shrink oversized clients —
	 * expanding to full scanout previously desynced LVGL DIRECT maps and
	 * clipped the right edge of app chrome.
	 */
	width=window->width;
	height=window->height;
	if(!width||width>state->output_width)width=state->output_width;
	max_h=state->output_height-state->status_h-bottom;
	if(height>max_h&&max_h>=160U){
		height=max_h;
		resized=true;
	}
	x=(int64_t)((state->output_width-width)/2U);
	y=(int64_t)state->status_h;
	if(resized){
		if(gui_window_client_manager_resize(
			&state->manager,window->id,width,height,++state->cookie
		)<0)return -1;
	}
	if(window->x!=x||window->y!=y){
		if(gui_window_client_manager_move(
			&state->manager,window->id,x,y,++state->cookie
		)<0)return -1;
		moved=true;
	}
	(void)moved;
	return 0;
}

static int wm_show_desktop(wm_state*state){
	struct window_ioctl_manager status;
	struct window_ioctl_window window;
	wm_frame*frame;
	if(state->locked)return 0;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	for(uint32_t index=0;index<status.window_count;index++){
		if(gui_window_client_manager_window(
			&state->manager,0,index,0,status.generation,&window
		)<0)continue;
		if(wm_is_shell_chrome(&window)||(window.flags&WINDOW_STATE_MANAGER))continue;
		if(wm_is_frame_window(state,window.id))continue;
		frame=wm_find_frame(state,window.id);
		if(frame){
			if(wm_frame_set_visible(state,frame,false)<0&&errno!=ENOENT)return -1;
		}else if(wm_manager_set_visible(state,window.id,false)<0&&errno!=ENOENT)
			return -1;
	}
	return 0;
}

static int wm_inject_key(wm_state*state,uint32_t keycode,bool pressed){
	struct window_ioctl_manager status;
	uint32_t id=state->ime_target?state->ime_target:state->shell_window_id;
	if(!id){
		if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
		id=status.focused_id;
	}
	if(!id){errno=ENOENT;return -1;}
	return gui_window_client_manager_inject_key(
		&state->manager,id,keycode,pressed,++state->cookie
	);
}

static wm_state*wm_frame_state(wm_frame*frame){
	lv_obj_t*screen;
	if(!frame||!frame->alive||!frame->window)return NULL;
	screen=(lv_obj_t*)aux_lv_window_screen(frame->window);
	return screen?lv_obj_get_user_data(screen):NULL;
}

static void wm_close_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(!state)return;
	(void)gui_window_client_manager_close_window(&state->manager,frame->client_id);
}

static void wm_minimize_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(state)(void)wm_frame_minimize(state,frame);
}

static void wm_maximize_clicked(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state=wm_frame_state(frame);
	if(state)(void)wm_frame_toggle_maximize(state,frame);
}

static void wm_frame_drag_event(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	wm_state*state;
	lv_event_code_t code=lv_event_get_code(event);
	int32_t lx,ly;
	int64_t gx,gy;
	if(!frame||!frame->alive||!frame->window)return;
	state=wm_frame_state(frame);
	if(!state)return;
	if(code==LV_EVENT_CLICKED){
		if(!frame->drag_moved&&wm_frame_title_click(frame,wm_now_ms()))
			(void)wm_frame_toggle_maximize(state,frame);
		frame->drag_moved=false;
		return;
	}
	if(code==LV_EVENT_PRESS_LOST){
		frame->pressing=false;
		frame->dragging=false;
		frame->drag_moved=false;
		return;
	}
	if(code!=LV_EVENT_PRESSED&&code!=LV_EVENT_PRESSING&&
		code!=LV_EVENT_RELEASED)return;
	aux_lv_window_get_pointer(frame->window,&lx,&ly,NULL);
	gx=frame->client_x+(int64_t)lx;
	gy=frame->client_y-(int64_t)WM_TITLEBAR_HEIGHT+(int64_t)ly;
	if(code==LV_EVENT_RELEASED){
		frame->pressing=false;
		frame->dragging=false;
		if(frame->drag_moved)(void)wm_frame_snap_at_edge(state,frame,gx,gy);
		return;
	}
	if(code==LV_EVENT_PRESSED){
		struct window_ioctl_manager status;
		if(frame->pressing)return;
		frame->pressing=true;
		frame->dragging=!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE;
		frame->drag_moved=false;
		if(wm_restack_frame(state,frame)==0&&
			gui_window_client_manager_status(&state->manager,&status)==0&&
			status.focused_id&&status.focused_id!=WINDOW_UAPI_ID_AUTO)
			state->raised_focus_id=status.focused_id;
		frame->drag_pointer_x=gx;
		frame->drag_pointer_y=gy;
		frame->drag_origin_x=frame->client_x;
		frame->drag_origin_y=frame->client_y;
		return;
	}
	if(!frame->dragging&&(frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE)&&
		(gx!=frame->drag_pointer_x||gy!=frame->drag_pointer_y)){
		if(wm_frame_restore_placement(state,frame)<0)return;
		frame->dragging=true;
		frame->drag_moved=true;
		frame->drag_origin_x=frame->client_x;
		frame->drag_origin_y=frame->client_y;
	}
	if(frame->dragging){
		int64_t nx=frame->drag_origin_x+(gx-frame->drag_pointer_x);
		int64_t ny=frame->drag_origin_y+(gy-frame->drag_pointer_y);
		if(nx!=frame->client_x||ny!=frame->client_y){
			frame->drag_moved=true;
			(void)wm_move_frame(state,frame,nx,ny);
		}
	}
}

static void wm_stop_lv_refresh(aux_lv_window*window){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(window);
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	lv_indev_t*indev;
	if(!display)return;
	lv_display_enable_invalidation(display,false);
	if(lv_display_get_refr_timer(display))lv_display_delete_refr_timer(display);
	indev=lv_indev_get_next(NULL);
	while(indev){
		if(lv_indev_get_display(indev)==display){
			lv_timer_t*timer=lv_indev_get_read_timer(indev);
			if(timer)lv_timer_pause(timer);
		}
		indev=lv_indev_get_next(indev);
	}
}

static void wm_fill_chrome_rect(
	uint32_t*pixels,size_t stride,uint32_t width,uint32_t height,
	int32_t x,int32_t y,int32_t rect_width,int32_t rect_height,uint32_t color
){
	int64_t left,top,right,bottom,row,column;
	if(!pixels||!stride||!width||!height||stride<width||
		rect_width<=0||rect_height<=0)return;
	left=x,top=y;
	right=left+(int64_t)rect_width;
	bottom=top+(int64_t)rect_height;
	if(left<0)left=0;
	if(top<0)top=0;
	if(right>(int64_t)width)right=width;
	if(bottom>(int64_t)height)bottom=height;
	if(right<=left||bottom<=top)return;
	for(row=top;row<bottom;row++){
		uint32_t*destination=pixels+(size_t)row*stride+(size_t)left;
		for(column=left;column<right;column++)*destination++=color;
	}
}

static void wm_paint_chrome_icon(
	uint32_t*pixels,size_t stride,uint32_t width,uint32_t height,int32_t x,unsigned kind,
	bool maximized,uint32_t color
){
	if(kind==0){
		wm_fill_chrome_rect(pixels,stride,width,height,x+6,15,10,2,color);
		return;
	}
	if(kind==1){
		wm_fill_chrome_rect(pixels,stride,width,height,x+7,10,9,2,color);
		wm_fill_chrome_rect(pixels,stride,width,height,x+7,18,9,2,color);
		wm_fill_chrome_rect(pixels,stride,width,height,x+7,10,2,10,color);
		wm_fill_chrome_rect(pixels,stride,width,height,x+14,10,2,10,color);
		if(maximized){
			wm_fill_chrome_rect(pixels,stride,width,height,x+5,12,2,8,color);
			wm_fill_chrome_rect(pixels,stride,width,height,x+5,12,9,2,color);
		}
		return;
	}
	for(int32_t offset=0;offset<10;offset++){
		wm_fill_chrome_rect(pixels,stride,width,height,x+6+offset,10+offset,2,2,color);
		wm_fill_chrome_rect(pixels,stride,width,height,x+14-offset,10+offset,2,2,color);
	}
}

static void wm_paint_chrome_button(
	uint32_t*pixels,size_t stride,uint32_t width,uint32_t height,int32_t x,
	unsigned kind,bool maximized,bool close_button,bool pressed,bool hovered,
	bool focused
){
	uint32_t fill;
	uint32_t edge;
	if(close_button){
		fill=pressed?0xffef5350U:hovered?0xffb84a52U:
			focused?0xff2f3237U:0xff282b30U;
		edge=pressed?0xffffa09dU:hovered?0xffdf7379U:fill;
	}else{
		fill=pressed?0xff2196f3U:hovered?0xff394552U:
			focused?0xff2f3237U:0xff282b30U;
		edge=pressed?0xff75baf5U:hovered?0xff68798aU:fill;
	}
	uint32_t icon=0xffd8dbe0U;
	wm_fill_chrome_rect(pixels,stride,width,height,x,4,22,20,fill);
	wm_fill_chrome_rect(pixels,stride,width,height,x,4,22,1,edge);
	wm_paint_chrome_icon(pixels,stride,width,height,x,kind,maximized,icon);
}

static size_t wm_chrome_title_limit(
	const char*title,size_t length,const lv_font_t*font,size_t width
){
	size_t used=0,index=0,advance,bytes;
	uint32_t unicode;
	if(!title||!font)return 0;
	while(index<length&&index<WINDOW_TITLE_MAX-1U){
		lv_font_glyph_dsc_t glyph;
		if(gui_utf8_decode(title+index,length-index,&bytes,&unicode)<0){
			index++;
			continue;
		}
		if(bytes>WINDOW_TITLE_MAX-1U-index)break;
		if(lv_font_get_glyph_dsc(font,&glyph,unicode,0)){
			advance=glyph.adv_w;
			lv_font_glyph_release_draw_data(&glyph);
		}else advance=font->line_height/3U;
		if(advance>width-used)break;
		used+=advance;
		index+=bytes;
	}
	return index;
}

static int wm_present_frame_chrome(wm_frame*frame){
	gui_window_client*client;
	struct window_ioctl_info info;
	uint32_t*pixels;
	uint32_t chrome_top,highlight,edge;
	size_t count,limit,title_length,stride;
	const lv_font_t*font;
	lv_color_t white;
	const char*title;
	char clipped[WINDOW_TITLE_MAX];
	int32_t close_x,maximize_x,minimize_x;
	if(!frame||!frame->window){errno=EINVAL;return -1;}
	(void)aux_lv_fonts_init();
	client=aux_lv_window_client(frame->window);
	pixels=(uint32_t*)gui_window_client_pixels(client);
	if(!pixels||gui_window_client_get_info(client,&info)<0||!info.width||!info.height)
		return -1;
	if(info.stride>SIZE_MAX||info.stride%sizeof(*pixels))return -1;
	stride=(size_t)info.stride/sizeof(*pixels);
	if(stride<info.width||info.height>SIZE_MAX/stride)return -1;
	count=(size_t)info.height*stride;
	if(count>gui_window_client_mapping_size(client)/sizeof(*pixels))return -1;
	chrome_top=frame->focused?0xff2f3237U:0xff282b30U;
	highlight=frame->focused?0xff2196f3U:0xff474b52U;
	edge=0xff474b52U;
	white=frame->focused?lv_color_hex(0xf0f2f4):lv_color_hex(0xb0b4ba);
	wm_fill_chrome_rect(
		pixels,stride,info.width,info.height,0,0,
		(int32_t)info.width,(int32_t)info.height,chrome_top
	);
	wm_fill_chrome_rect(pixels,stride,info.width,info.height,0,0,(int32_t)info.width,1,highlight);
	wm_fill_chrome_rect(pixels,stride,info.width,info.height,0,0,1,(int32_t)info.height,edge);
	if(info.width>1)wm_fill_chrome_rect(
		pixels,stride,info.width,info.height,(int32_t)info.width-1,0,1,
		(int32_t)info.height,edge
	);
	wm_fill_chrome_rect(
		pixels,stride,info.width,info.height,0,(int32_t)info.height-1,
		(int32_t)info.width,1,edge
	);
	close_x=info.width>26U?(int32_t)info.width-26:0;
	maximize_x=close_x>26?close_x-26:0;
	minimize_x=maximize_x>26?maximize_x-26:0;
	wm_paint_chrome_button(
		pixels,stride,info.width,info.height,minimize_x,0,frame->maximized,false,
		frame->pressed_button==1U,frame->hovered_button==1U,frame->focused
	);
	wm_paint_chrome_button(
		pixels,stride,info.width,info.height,maximize_x,1,frame->maximized,false,
		frame->pressed_button==2U,frame->hovered_button==2U,frame->focused
	);
	wm_paint_chrome_button(
		pixels,stride,info.width,info.height,close_x,2,frame->maximized,true,
		frame->pressed_button==3U,frame->hovered_button==3U,frame->focused
	);
	title=frame->title[0]?frame->title:"Window";
	title_length=strlen(title);
	font=aux_lv_font_small();
	limit=wm_chrome_title_limit(
		title,title_length,font,minimize_x>12?(size_t)(minimize_x-12):0
	);
	if(limit>=sizeof(clipped))limit=sizeof(clipped)-1U;
	if(limit>title_length)limit=title_length;
	memcpy(clipped,title,limit);
	clipped[limit]=0;
	aux_lv_blit_ttf_text_stride(
		pixels,info.width,info.height,stride,8,6,font,clipped,white
	);
	wm_stop_lv_refresh(frame->window);
	return aux_lv_window_present_full(frame->window);
}

static unsigned wm_chrome_button_kind(
	const wm_frame*frame,const lv_obj_t*target
){
	if(!frame||!target)return 0;
	if(target==frame->minimize_btn)return 1U;
	if(target==frame->maximize_btn)return 2U;
	if(target==frame->close_btn)return 3U;
	return 0;
}

static void wm_chrome_button_event(lv_event_t*event){
	wm_frame*frame=lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_target(event);
	lv_event_code_t code=lv_event_get_code(event);
	unsigned button;
	if(!frame||!frame->alive)return;
	button=wm_chrome_button_kind(frame,target);
	if(!button)return;
	if(code==LV_EVENT_HOVER_OVER)frame->hovered_button=button;
	else if(code==LV_EVENT_HOVER_LEAVE){
		if(frame->hovered_button!=button)return;
		frame->hovered_button=0;
	}else if(code==LV_EVENT_PRESSED)frame->pressed_button=button;
	else if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
		if(frame->pressed_button!=button)return;
		frame->pressed_button=0;
	}else return;
	(void)wm_present_frame_chrome(frame);
}

void wm_update_chrome_layout(wm_frame*frame){
	lv_obj_t*bar;
	uint32_t frame_w,title_w;
	if(!frame)return;
	if(!(frame_w=wm_frame_outer_width(frame)))return;
	bar=frame->title_label?lv_obj_get_parent(frame->title_label):NULL;
	if(bar)lv_obj_set_width(bar,(int32_t)frame_w);
	title_w=frame_w>88U?frame_w-88U:8U;
	if(frame->title_label)aux_lv_label_setup_ttf(
		frame->title_label,NULL,(int32_t)title_w,
		frame->title[0]?frame->title:"Window"
	);
	if(frame->minimize_btn)lv_obj_align(frame->minimize_btn,LV_ALIGN_RIGHT_MID,-52,0);
	if(frame->maximize_btn)lv_obj_align(frame->maximize_btn,LV_ALIGN_RIGHT_MID,-26,0);
	if(frame->close_btn)lv_obj_align(frame->close_btn,LV_ALIGN_RIGHT_MID,0,0);
	if(frame->maximize_label)aux_lv_label_setup_ttf(
		frame->maximize_label,NULL,22,frame->maximized?"][":"[]"
	);
	/* Frame refresh is paused, so no timer will resolve these new positions. */
	if(bar)lv_obj_update_layout(bar);
}

static int wm_flush_frame_chrome(wm_frame*frame){
	if(!frame||!frame->chrome_pending)return 0;
	if(aux_lv_window_dispatch(frame->window)<0)return -1;
	wm_update_chrome_layout(frame);
	if(wm_present_frame_chrome(frame)<0)return -1;
	frame->chrome_pending=false;
	return 0;
}

static int wm_build_chrome(wm_state*state,wm_frame*frame){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(frame->window);
	lv_obj_t*bar,*label,*minimize_btn,*minimize_label;
	lv_obj_t*maximize_btn,*maximize_label,*close_btn,*close_label;
	uint32_t frame_w,title_w;
	if(!screen){errno=EINVAL;return -1;}
	lv_obj_set_user_data(screen,state);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x15171a),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	if(!(frame_w=wm_frame_outer_width(frame))){errno=EOVERFLOW;return -1;}
	title_w=frame_w>88U?frame_w-88U:8U;
	bar=lv_obj_create(screen);
	lv_obj_set_size(bar,(int32_t)frame_w,(int32_t)WM_TITLEBAR_HEIGHT);
	lv_obj_align(bar,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_remove_flag(bar,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(bar,LV_OBJ_FLAG_PRESS_LOCK);
	lv_obj_set_style_bg_color(bar,lv_color_hex(0x2f3237),0);
	lv_obj_set_style_border_width(bar,1,0);
	lv_obj_set_style_border_color(bar,lv_color_hex(0x474b52),0);
	lv_obj_set_style_radius(bar,8,0);
	lv_obj_set_style_pad_all(bar,4,0);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESSING,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(bar,wm_frame_drag_event,LV_EVENT_CLICKED,frame);
	label=lv_label_create(bar);
	lv_obj_align(label,LV_ALIGN_LEFT_MID,0,0);
	lv_obj_set_style_text_color(label,lv_color_hex(0xd8dbe0),0);
	aux_lv_label_setup_ttf(
		label,NULL,(int32_t)title_w,frame->title[0]?frame->title:"Window"
	);
	minimize_btn=lv_button_create(bar);
	lv_obj_set_size(minimize_btn,22,20);
	lv_obj_set_style_bg_color(minimize_btn,lv_color_hex(0x2f3237),0);
	lv_obj_set_style_bg_opa(minimize_btn,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(minimize_btn,0,0);
	lv_obj_set_style_radius(minimize_btn,8,0);
	lv_obj_set_style_shadow_width(minimize_btn,0,0);
	lv_obj_set_style_pad_all(minimize_btn,0,0);
	lv_obj_remove_flag(minimize_btn,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_align(minimize_btn,LV_ALIGN_RIGHT_MID,-52,0);
	lv_obj_add_event_cb(minimize_btn,wm_minimize_clicked,LV_EVENT_CLICKED,frame);
	lv_obj_add_event_cb(minimize_btn,wm_chrome_button_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(minimize_btn,wm_chrome_button_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(minimize_btn,wm_chrome_button_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(minimize_btn,wm_chrome_button_event,LV_EVENT_HOVER_OVER,frame);
	lv_obj_add_event_cb(minimize_btn,wm_chrome_button_event,LV_EVENT_HOVER_LEAVE,frame);
	minimize_label=lv_label_create(minimize_btn);
	aux_lv_label_setup_ttf(minimize_label,NULL,22,"-");
	lv_obj_center(minimize_label);
	maximize_btn=lv_button_create(bar);
	lv_obj_set_size(maximize_btn,22,20);
	lv_obj_set_style_bg_color(maximize_btn,lv_color_hex(0x2f3237),0);
	lv_obj_set_style_bg_opa(maximize_btn,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(maximize_btn,0,0);
	lv_obj_set_style_radius(maximize_btn,8,0);
	lv_obj_set_style_shadow_width(maximize_btn,0,0);
	lv_obj_set_style_pad_all(maximize_btn,0,0);
	lv_obj_remove_flag(maximize_btn,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_align(maximize_btn,LV_ALIGN_RIGHT_MID,-26,0);
	lv_obj_add_event_cb(maximize_btn,wm_maximize_clicked,LV_EVENT_CLICKED,frame);
	lv_obj_add_event_cb(maximize_btn,wm_chrome_button_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(maximize_btn,wm_chrome_button_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(maximize_btn,wm_chrome_button_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(maximize_btn,wm_chrome_button_event,LV_EVENT_HOVER_OVER,frame);
	lv_obj_add_event_cb(maximize_btn,wm_chrome_button_event,LV_EVENT_HOVER_LEAVE,frame);
	maximize_label=lv_label_create(maximize_btn);
	aux_lv_label_setup_ttf(maximize_label,NULL,22,"[]");
	lv_obj_center(maximize_label);
	close_btn=lv_button_create(bar);
	lv_obj_set_size(close_btn,22,20);
	lv_obj_set_style_bg_color(close_btn,lv_color_hex(0x2f3237),0);
	lv_obj_set_style_bg_opa(close_btn,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(close_btn,0,0);
	lv_obj_set_style_radius(close_btn,8,0);
	lv_obj_set_style_shadow_width(close_btn,0,0);
	lv_obj_set_style_pad_all(close_btn,0,0);
	lv_obj_remove_flag(close_btn,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_align(close_btn,LV_ALIGN_RIGHT_MID,0,0);
	lv_obj_add_event_cb(close_btn,wm_close_clicked,LV_EVENT_CLICKED,frame);
	lv_obj_add_event_cb(close_btn,wm_chrome_button_event,LV_EVENT_PRESSED,frame);
	lv_obj_add_event_cb(close_btn,wm_chrome_button_event,LV_EVENT_RELEASED,frame);
	lv_obj_add_event_cb(close_btn,wm_chrome_button_event,LV_EVENT_PRESS_LOST,frame);
	lv_obj_add_event_cb(close_btn,wm_chrome_button_event,LV_EVENT_HOVER_OVER,frame);
	lv_obj_add_event_cb(close_btn,wm_chrome_button_event,LV_EVENT_HOVER_LEAVE,frame);
	close_label=lv_label_create(close_btn);
	aux_lv_label_setup_ttf(close_label,NULL,22,"X");
	lv_obj_center(close_label);
	frame->title_label=label;
	frame->minimize_btn=minimize_btn;
	frame->maximize_btn=maximize_btn;
	frame->maximize_label=maximize_label;
	frame->close_btn=close_btn;
	wm_update_chrome_layout(frame);
	wm_stop_lv_refresh(frame->window);
	return wm_present_frame_chrome(frame);
}

static int wm_sync_client_into_frame(
	wm_state*state,wm_frame*frame,const struct window_ioctl_window*client
){
	int64_t fx,fy,cx,cy;
	uint32_t fw,fh;
	wm_frame bounded;
	struct window_ioctl_window frame_info;
	int r;
	bool have_frame=false;
	if(!client){errno=EINVAL;return -1;}
	if(wm_frame_compute_geometry(client,&fx,&fy,&fw,&fh,&cx,&cy)<0)return -1;
	wm_desktop_keep_below_panel(state,&fx,&fy,&cx,&cy);
	bounded=*frame;
	bounded.client_width=client->width;
	bounded.client_height=client->height;
	bounded.client_border_width=client->border_width;
	if(wm_frame_clamp_position(state,&bounded,&cx,&cy)<0)return -1;
	fx=cx;
	fy=cy-(int64_t)WM_TITLEBAR_HEIGHT;
	r=gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,frame->frame_id,0,&frame_info
	);
	if(r<0)return -1;
	have_frame=true;
	if(!have_frame||frame_info.desktop_id!=client->desktop_id)
		if(wm_manager_set_desktop(state,frame->frame_id,client->desktop_id)<0)return -1;
	if(!have_frame||frame_info.x!=fx||frame_info.y!=fy)
		if(wm_manager_move(state,frame->frame_id,fx,fy)<0)return -1;
	if(!have_frame||frame_info.width!=fw||frame_info.height!=fh)
		if(wm_manager_resize(state,frame->frame_id,fw,fh)<0)return -1;
	if(((frame_info.flags&WINDOW_STATE_VISIBLE)!=0)!=
		((client->flags&WINDOW_STATE_VISIBLE)!=0))
		if(wm_manager_set_visible(
			state,frame->frame_id,(client->flags&WINDOW_STATE_VISIBLE)!=0
		)<0)return -1;
	if(client->x!=cx||client->y!=cy)
		if(wm_manager_move(state,frame->client_id,cx,cy)<0)return -1;
	return 0;
}

int wm_manager_move(wm_state*state,uint32_t id,int64_t x,int64_t y){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_move(
			&state->manager,id,x,y,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_resize(wm_state*state,uint32_t id,uint32_t width,uint32_t height){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_resize(
			&state->manager,id,width,height,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_set_desktop(wm_state*state,uint32_t id,uint32_t desktop_id){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_desktop(
			&state->manager,id,desktop_id,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_set_visible(wm_state*state,uint32_t id,bool visible){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_set_visible(
			&state->manager,id,visible,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_manager_activate(wm_state*state,uint32_t id,bool activate_desktop){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_activate(
			&state->manager,id,activate_desktop,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

static int wm_manager_restack(wm_state*state,uint32_t id){
	unsigned spins=0;
	int r;
	for(;;){
		r=gui_window_client_manager_restack(
			&state->manager,id,WINDOW_RESTACK_RAISE,++state->cookie
		);
		if(!r||(errno!=EBUSY&&errno!=EAGAIN)||spins>=40U)return r;
		wm_sleep_ms(1);
		spins++;
	}
}

int wm_restack_frame(wm_state*state,wm_frame*frame){
	int r=0;
	/*
	 * Client first, then the titlebar. Compose paints higher z last, so the
	 * frame must be the higher of the pair. Adjacent strips still need this:
	 * a later raise of another client would otherwise sit over this chrome.
	 */
	if(wm_manager_restack(state,frame->client_id)<0)r=-1;
	if(wm_manager_restack(state,frame->frame_id)<0)r=-1;
	if(state->cursor_id&&wm_manager_restack(state,state->cursor_id)<0)r=-1;
	if(!r)state->cursor_restack_ms=wm_now_ms();
	return r;
}

static void wm_raise_if_focus_changed(wm_state*state){
	struct window_ioctl_manager status;
	wm_frame*frame;
	if(!state||gui_window_client_manager_status(&state->manager,&status)<0)return;
	if(!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)return;
	if(status.focused_id==state->raised_focus_id)return;
	frame=wm_find_frame(state,status.focused_id);
	if(!frame){
		state->raised_focus_id=status.focused_id;
		return;
	}
	if(wm_restack_frame(state,frame)==0)
		state->raised_focus_id=status.focused_id;
}

static void wm_destroy_frame(wm_state*state,wm_frame*frame){
	size_t index;
	if(!state||!frame||!frame->alive)return;
	frame->alive=false;
	if(state->border_drag.active&&
		state->border_drag.client_id==frame->client_id)
		state->border_drag=(wm_border_drag){0};
	if(frame->window)aux_lv_window_destroy(frame->window);
	for(index=0;index<state->frame_count;index++)
		if(state->frames[index]==frame){
			state->frames[index]=NULL;
			break;
		}
	free(frame);
	while(state->frame_count&&!state->frames[state->frame_count-1])
		state->frame_count--;
}

static int wm_create_frame(
	wm_state*state,const struct window_ioctl_window*client
){
	wm_frame*frame=NULL;
	struct aux_lv_window_create options;
	int64_t fx,fy,cx,cy;
	uint32_t fw,fh;
	size_t index;
	int saved;
	if(wm_find_client(state,client->id))return 0;
	frame=calloc(1,sizeof(*frame));
	if(!frame)return -1;
	for(index=0;index<state->frame_count;index++)
		if(!state->frames[index])break;
	if(index==state->frame_count){
		if(wm_frame_reserve(state,index+1)<0){
			free(frame);
			return -1;
		}
		state->frame_count++;
	}
	state->frames[index]=frame;
	frame->alive=true;
	if(wm_frame_compute_geometry(client,&fx,&fy,&fw,&fh,&cx,&cy)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		errno=saved;
		return -1;
	}
	wm_desktop_keep_below_panel(state,&fx,&fy,&cx,&cy);
	frame->client_id=client->id;
	frame->client_width=client->width;
	frame->client_height=client->height;
	frame->client_border_width=client->border_width;
	if(wm_frame_clamp_position(state,frame,&cx,&cy)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		errno=saved;
		return -1;
	}
	frame->client_x=cx;
	frame->client_y=cy;
	fx=cx;
	fy=cy-(int64_t)WM_TITLEBAR_HEIGHT;
	frame->visible=(client->flags&WINDOW_STATE_VISIBLE)!=0;
	wm_frame_capture_normal(frame);
	strlcpy(frame->title,client->title,sizeof(frame->title));
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=fx,
		.y=fy,
		.width=fw,
		.height=fh,
		.title="Window Frame",
		.decorated=false,
		.fullscreen=false,
	};
	frame->window=aux_lv_window_create(&options);
	if(!frame->window){
		wm_destroy_frame(state,frame);
		return -1;
	}
	frame->frame_id=aux_lv_window_id(frame->window);
	if(wm_build_chrome(state,frame)<0||wm_sync_client_into_frame(state,frame,client)<0){
		saved=errno;
		wm_destroy_frame(state,frame);
		if(saved==ENOENT)saved=EAGAIN;
		errno=saved;
		return -1;
	}
	wm_frame_observe_client(state,frame,client);
	/*
	 * Kernel focus stays on the previous client until a click. Raising the
	 * focused window every step then restacks that older client over this
	 * frame. Activate the new client and remember it so it stays on top.
	 */
	{
		struct window_ioctl_desktop active;
		bool on_active=true;
		if(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS){
			on_active=gui_window_client_desktop_get(
				&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&active
			)==0&&active.id==client->desktop_id;
		}
		if(on_active&&wm_manager_activate(state,frame->client_id,true)==0){
			(void)wm_restack_frame(state,frame);
			state->raised_focus_id=frame->client_id;
		}
	}
	return 0;
}

static int wm_update_frame(
	wm_state*state,const struct window_ioctl_window*client
){
	wm_frame*frame=wm_find_client(state,client->id);
	bool resized,title_changed,was_maximized,maximized_changed,was_focused,focused_changed;
	int r;
	if(!frame)return wm_should_decorate(state,client)?wm_create_frame(state,client):0;
	if(!wm_should_decorate(state,client)){
		wm_destroy_frame(state,frame);
		return 0;
	}
	resized=frame->client_width!=client->width||
		frame->client_height!=client->height||
		frame->client_border_width!=client->border_width;
	title_changed=strcmp(frame->title,client->title)!=0;
	was_maximized=frame->maximized;
	was_focused=frame->focused;
	r=wm_sync_client_into_frame(state,frame,client);
	if(r<0&&errno==ENOENT){
		wm_destroy_frame(state,frame);
		return wm_create_frame(state,client);
	}
	if(r<0)return r;
	wm_frame_observe_client(state,frame,client);
	maximized_changed=was_maximized!=frame->maximized;
	focused_changed=was_focused!=frame->focused;
	if(title_changed)
		strlcpy(frame->title,client->title,sizeof(frame->title));
	if(resized){
		if(aux_lv_window_dispatch(frame->window)<0)return -1;
		wm_update_chrome_layout(frame);
	}
	if(resized||title_changed||maximized_changed||focused_changed){
		if(!resized)wm_update_chrome_layout(frame);
		if(wm_present_frame_chrome(frame)<0)return -1;
		frame->chrome_pending=false;
	}
	return r;
}

static int wm_remove_client(wm_state*state,uint32_t client_id){
	wm_frame*frame=wm_find_client(state,client_id);
	if(frame)wm_destroy_frame(state,frame);
	return 0;
}

static int wm_sync_global_chrome(
	wm_state*state,struct window_ioctl_window*windows,uint32_t count
){
	struct window_ioctl_desktop active;
	if(!(state->manager.caps.features&WINDOW_FEATURE_DESKTOPS))return 0;
	if(gui_window_client_desktop_get(
		&state->manager,WINDOW_UAPI_DESKTOP_ACTIVE,&active
	)<0)return -1;
	for(uint32_t index=0;index<count;index++){
		struct window_ioctl_window*window=&windows[index];
		if(!wm_is_global_chrome(window)||window->desktop_id==active.id)continue;
		if(wm_manager_set_desktop(state,window->id,active.id)<0)return -1;
		window->desktop_id=active.id;
	}
	return 0;
}

static int wm_sync_all(wm_state*state){
	struct window_ioctl_manager before,after;
	struct window_ioctl_window*windows;
	uint32_t count;
	for(unsigned attempt=0;attempt<8;attempt++){
		bool stale=false;
		if(gui_window_client_manager_status(&state->manager,&before)<0)return -1;
		count=before.window_count;
		if((size_t)count>SIZE_MAX/sizeof(*windows)){
			errno=EOVERFLOW;
			return -1;
		}
		windows=count?calloc(count,sizeof(*windows)):NULL;
		if(count&&!windows)return -1;
		for(uint32_t index=0;index<count;index++){
			if(gui_window_client_manager_window(
				&state->manager,0,index,0,before.generation,&windows[index]
			)<0){
				if(errno==EAGAIN||errno==ENOENT){
					stale=true;
					break;
				}
				free(windows);
				return -1;
			}
		}
		if(stale){
			free(windows);
			continue;
		}
		if(gui_window_client_manager_status(&state->manager,&after)<0){
			free(windows);
			return -1;
		}
		if(after.generation!=before.generation||after.window_count!=before.window_count)
		{
			free(windows);
			continue;
		}
		/* A client may disappear between manager snapshots; reap its chrome. */
		for(size_t frame_index=0;frame_index<state->frame_count;frame_index++){
			wm_frame*frame=state->frames[frame_index];
			bool client_present=false;
			if(!frame||!frame->alive)continue;
			for(uint32_t window_index=0;window_index<count;window_index++)
				if(windows[window_index].id==frame->client_id){
					client_present=true;
					break;
				}
			if(!client_present)wm_destroy_frame(state,frame);
		}
		if(wm_sync_global_chrome(state,windows,count)<0){
			free(windows);
			return -1;
		}
		/*
		 * Decorating and insetting emit manager events. Requiring the
		 * generation to stay frozen after those mutations made the first
		 * framed client (Terminal) fail open with EAGAIN forever.
		 */
		for(uint32_t index=0;index<count;index++){
			struct window_ioctl_window*window=&windows[index];
			if(wm_should_decorate(state,window)){
				if(wm_update_frame(state,window)<0&&errno!=EBUSY&&errno!=EAGAIN){
					free(windows);
					return -1;
				}
			}else if(wm_is_frame_window(state,window->id)){
				/* A frame owns this window; its client may have just closed. */
				continue;
			}else{
				wm_remove_client(state,window->id);
				if(!strcmp(window->title,"Desktop Shell"))
					state->shell_window_id=window->id;
				if(wm_apply_mobile_inset(state,window)<0){
					free(windows);
					return -1;
				}
			}
		}
		if(gui_window_client_manager_status(&state->manager,&after)<0){
			free(windows);
			return -1;
		}
		state->manager_generation=after.generation;
		free(windows);
		return 0;
	}
	errno=EAGAIN;
	return -1;
}

static int wm_handle_manager_event(wm_state*state,const struct window_event*event){
	struct window_ioctl_window window;
	if(state->cursor_id&&event->window_id==state->cursor_id){
		if(event->manager.generation)
			state->manager_generation=event->manager.generation;
		return 0;
	}
	if((event->flags&WINDOW_EVENT_OVERFLOW)||
		!event->manager.generation||
		event->manager.generation!=state->manager_generation+1||
		event->window_id==WINDOW_UAPI_ID_AUTO)
		return wm_sync_all(state);
	if(event->type==WINDOW_EVENT_MANAGER_REMOVED){
		(void)wm_remove_client(state,event->window_id);
		state->manager_generation=event->manager.generation;
		return 0;
	}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,event->window_id,
		event->manager.generation,&window
	)<0){
		if(errno==EAGAIN||errno==ENOENT)return wm_sync_all(state);
		return -1;
	}
	if(wm_should_decorate(state,&window)){
		if(wm_update_frame(state,&window)<0&&errno!=EBUSY&&errno!=EAGAIN)
			return -1;
	}else{
		(void)wm_remove_client(state,window.id);
		if(wm_apply_mobile_inset(state,&window)<0)return -1;
	}
	state->manager_generation=event->manager.generation;
	return 0;
}

static int wm_ipc_open(wm_state*state){
	struct sockaddr_un address;
	int fd;
	(void)unlink(state->socket_path);
	memset(&address,0,sizeof(address));
	address.sun_family=AF_UNIX;
	if(strlen(state->socket_path)>=sizeof(address.sun_path)){errno=ENAMETOOLONG;return -1;}
	memcpy(address.sun_path,state->socket_path,strlen(state->socket_path)+1);
	fd=socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	if(bind(fd,(const struct sockaddr*)&address,sizeof(address))<0||
		listen(fd,WM_IPC_LISTEN_BACKLOG)<0){
		int saved=errno;
		(void)close(fd);
		(void)unlink(state->socket_path);
		errno=saved;
		return -1;
	}
	state->listen_fd=fd;
	return 0;
}

/* Keep a blocked IPC peer from delaying more than one desktop frame. */
#define WM_IPC_WRITE_TIMEOUT_MS 8

static int wm_ipc_write_all(int fd,const void*buffer,size_t size){
	const unsigned char*bytes=buffer;
	size_t done=0;
	if(!buffer&&size){errno=EINVAL;return -1;}
	while(done<size){
		ssize_t written=write(fd,bytes+done,size-done);
		if(written>0){done+=(size_t)written;continue;}
		if(written==0){errno=EIO;return -1;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK){
			struct pollfd wait_fd={.fd=fd,.events=POLLOUT};
			int ready;
			do ready=poll(&wait_fd,1,WM_IPC_WRITE_TIMEOUT_MS);
			while(ready<0&&errno==EINTR);
			if(ready==0){errno=EAGAIN;return -1;}
			if(ready<0)return -1;
			if(wait_fd.revents&(POLLERR|POLLHUP|POLLNVAL)){
				errno=EPIPE;
				return -1;
			}
			continue;
		}
		return -1;
	}
	return 0;
}

static int wm_ipc_send_err(int fd,int err){
	struct wm_request reply={.type=WM_MSG_REPLY_ERR,.window_id=(uint32_t)err};
	return wm_ipc_write_all(fd,&reply,sizeof(reply));
}

static int wm_ipc_handle_client(wm_state*state,struct wm_ipc_client*client){
	struct wm_request request,reply;
	unsigned char*bytes;
	ssize_t got;
	if(!state||!client){errno=EINVAL;return -1;}
	bytes=(unsigned char*)&client->request;
	while(client->received<sizeof(client->request)){
		got=read(
			client->fd,bytes+client->received,
			sizeof(client->request)-client->received
		);
		if(got>0){
			client->received+=(size_t)got;
			continue;
		}
		if(got==0)return 1;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		if(errno==EINTR)continue;
		return -1;
	}
	request=client->request;
	client->received=0;
	if(request.type==WM_MSG_LIST){
		struct window_ioctl_manager status;
		struct window_ioctl_window window;
		if(gui_window_client_manager_status(&state->manager,&status)<0)
			return wm_ipc_send_err(client->fd,errno);
		for(uint32_t index=0;index<status.window_count;index++){
			struct wm_window_info info;
			if(gui_window_client_manager_window(
				&state->manager,0,index,0,status.generation,&window
			)<0){
				if(errno==EAGAIN)return wm_ipc_send_err(client->fd,EAGAIN);
				continue;
			}
			if(!wm_should_decorate(state,&window)&&
				(window.flags&WINDOW_STATE_MANAGER))continue;
			if(wm_is_frame_window(state,window.id))continue;
			if(wm_is_shell_chrome(&window))continue;
			memset(&info,0,sizeof(info));
			info.id=window.id;
			info.desktop_id=window.desktop_id;
			info.flags=window.flags;
			info.owner_pid=window.owner_pid;
			info.x=window.x;
			info.y=window.y;
			info.width=window.width;
			info.height=window.height;
			info.frame=window.frame;
			strlcpy(info.title,window.title,sizeof(info.title));
			reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
			if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0||
				wm_ipc_write_all(client->fd,&info,sizeof(info))<0)return -1;
		}
		reply=(struct wm_request){.type=WM_MSG_REPLY_END};
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_ACTIVATE){
		wm_frame*frame;
		frame=wm_find_frame(state,request.window_id);
		if(frame){
			bool was_visible=frame->visible;
			bool was_minimized=frame->minimized;
			if(wm_frame_restore(state,frame)<0)
				return wm_ipc_send_err(client->fd,errno);
			if(wm_manager_activate(state,request.window_id,true)<0){
				int saved=errno;
				if(!was_visible)(void)wm_frame_set_visible(state,frame,false);
				frame->minimized=was_minimized;
				errno=saved;
				return wm_ipc_send_err(client->fd,errno);
			}
		}else{
			if(wm_manager_set_visible(state,request.window_id,true)<0)
				return wm_ipc_send_err(client->fd,errno);
			if(wm_manager_activate(state,request.window_id,true)<0)
				return wm_ipc_send_err(client->fd,errno);
		}
		if(frame&&wm_restack_frame(state,frame)==0)
			state->raised_focus_id=frame->client_id;
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_CLOSE){
		if(gui_window_client_manager_close_window(
			&state->manager,request.window_id
		)<0)return wm_ipc_send_err(client->fd,errno);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_MINIMIZE||request.type==WM_MSG_TOGGLE_MAXIMIZE||
		request.type==WM_MSG_SNAP_LEFT||request.type==WM_MSG_SNAP_RIGHT||
		request.type==WM_MSG_RESTORE_OR_MINIMIZE){
		int result=wm_dispatch_frame_request(
			state,request.type,request.window_id
		);
		if(result<0)return wm_ipc_send_err(client->fd,errno);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(request.type==WM_MSG_RESTORE_OR_MINIMIZE)
			reply.window_id=(uint32_t)result;
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply=(struct wm_request){.type=WM_MSG_REPLY_END};
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_SHOW_DESKTOP){
		if(wm_show_desktop(state)<0)return wm_ipc_send_err(client->fd,errno);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_RELOAD_PREFS){
		if(wm_state_reload_prefs(state)<0)return wm_ipc_send_err(client->fd,errno);
		(void)wm_sync_all(state);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_IME_SHOW){
		state->ime_visible=true;
		state->ime_target=request.window_id;
		wm_recompute_layout(state);
		if(state->mobile_layout)(void)wm_sync_all(state);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_IME_HIDE){
		state->ime_visible=false;
		state->ime_target=0;
		wm_recompute_layout(state);
		if(state->mobile_layout)(void)wm_sync_all(state);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_IME_STATUS){
		reply=(struct wm_request){
			.type=WM_MSG_REPLY_OK,
			.window_id=state->ime_target,
			.reserved={state->ime_visible?1U:0U,0},
		};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_INJECT_KEY){
		if(wm_inject_key(state,request.reserved[0],request.reserved[1]!=0)<0)
			return wm_ipc_send_err(client->fd,errno);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0)return -1;
		reply.type=WM_MSG_REPLY_END;
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_ACTIVITY_STATUS){
		struct wm_activity_info info={
			.version=WM_ACTIVITY_VERSION,
			.size=sizeof(info),
			.timestamp_ms=state->last_activity_ms,
		};
		if(request.window_id!=WM_ACTIVITY_VERSION||
			request.reserved[0]||request.reserved[1])
			return wm_ipc_send_err(client->fd,EINVAL);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		if(wm_ipc_write_all(client->fd,&reply,sizeof(reply))<0||
			wm_ipc_write_all(client->fd,&info,sizeof(info))<0)return -1;
		reply=(struct wm_request){.type=WM_MSG_REPLY_END};
		return wm_ipc_write_all(client->fd,&reply,sizeof(reply));
	}
	if(request.type==WM_MSG_SNAPSHOT){
		wm_snapshot snapshot;
		int result;
		if(!request.window_id||!request.reserved[0]||!request.reserved[1])
			return wm_ipc_send_err(client->fd,EINVAL);
		if(wm_snapshot_capture(
			state,request.window_id,request.reserved[0],request.reserved[1],
			&snapshot
		)<0)return wm_ipc_send_err(client->fd,errno);
		reply=(struct wm_request){.type=WM_MSG_REPLY_OK};
		result=wm_ipc_write_all(client->fd,&reply,sizeof(reply));
		if(!result)result=wm_ipc_write_all(client->fd,&snapshot.info,sizeof(snapshot.info));
		if(!result)result=wm_ipc_write_all(client->fd,snapshot.pixels,(size_t)snapshot.info.data_size);
		if(!result){
			reply=(struct wm_request){.type=WM_MSG_REPLY_END};
			result=wm_ipc_write_all(client->fd,&reply,sizeof(reply));
		}
		wm_snapshot_release(&snapshot);
		return result;
	}
	return wm_ipc_send_err(client->fd,EINVAL);
}

static int wm_ipc_accept(wm_state*state){
	for(;;){
		int fd=accept4(state->listen_fd,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC);
		if(fd<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
			return -1;
		}
		if(state->ipc_count==SIZE_MAX){
			(void)close(fd);
			errno=EOVERFLOW;
			return -1;
		}
		if(wm_ipc_client_reserve(state,state->ipc_count+1U)<0){
			int saved=errno;
			(void)close(fd);
			errno=saved;
			return -1;
		}
		state->ipc_clients[state->ipc_count++]=(struct wm_ipc_client){.fd=fd};
	}
}

static void wm_ipc_drop(wm_state*state,size_t index){
	(void)close(state->ipc_clients[index].fd);
	state->ipc_clients[index]=state->ipc_clients[state->ipc_count-1];
	state->ipc_count--;
}

#define WM_CURSOR_WIDTH 12U
#define WM_CURSOR_HEIGHT 18U
#define WM_CURSOR_TITLE "Pointer Cursor"

static uint8_t wm_cursor_map[WM_CURSOR_WIDTH*WM_CURSOR_HEIGHT*4U];
static lv_image_dsc_t wm_cursor_dsc;
static bool wm_cursor_bitmap_ready;

static void wm_cursor_prepare_bitmap(void){
	static const char mask[]=
		"#..........."
		"##.........."
		"#*#........."
		"#**#........"
		"#***#......."
		"#****#......"
		"#*****#....."
		"#******#...."
		"#*******#..."
		"#********#.."
		"#******#...."
		"#***##*#...."
		"#**#..#*#..."
		"#*#...#*#..."
		"##.....#*#.."
		"#......#*#.."
		"........##.."
		"............";
	if(wm_cursor_bitmap_ready)return;
	for(unsigned index=0;index<WM_CURSOR_WIDTH*WM_CURSOR_HEIGHT;index++){
		uint8_t*pixel=&wm_cursor_map[index*4U];
		char cell=mask[index];
		if(cell=='#'){
			pixel[0]=0x00;
			pixel[1]=0x00;
			pixel[2]=0x00;
			pixel[3]=0xff;
		}else if(cell=='*'){
			pixel[0]=0xff;
			pixel[1]=0xff;
			pixel[2]=0xff;
			pixel[3]=0xff;
		}else{
			pixel[0]=0x00;
			pixel[1]=0x00;
			pixel[2]=0x00;
			pixel[3]=0x00;
		}
	}
	wm_cursor_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
	wm_cursor_dsc.header.cf=LV_COLOR_FORMAT_ARGB8888;
	wm_cursor_dsc.header.flags=0;
	wm_cursor_dsc.header.w=WM_CURSOR_WIDTH;
	wm_cursor_dsc.header.h=WM_CURSOR_HEIGHT;
	wm_cursor_dsc.header.stride=WM_CURSOR_WIDTH*4U;
	wm_cursor_dsc.header.reserved_2=0;
	wm_cursor_dsc.data_size=sizeof(wm_cursor_map);
	wm_cursor_dsc.data=wm_cursor_map;
	wm_cursor_bitmap_ready=true;
}

static int wm_cursor_open(wm_state*state){
	struct aux_lv_window_create options;
	lv_obj_t*screen,*image;
	int64_t x=0,y=0;
	if(!state||state->cursor_window)return 0;
	wm_cursor_prepare_bitmap();
	if(state->output_width>WM_CURSOR_WIDTH)
		x=(int64_t)((state->output_width-WM_CURSOR_WIDTH)/2U);
	if(state->output_height>WM_CURSOR_HEIGHT)
		y=(int64_t)((state->output_height-WM_CURSOR_HEIGHT)/2U);
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=x,
		.y=y,
		.width=WM_CURSOR_WIDTH,
		.height=WM_CURSOR_HEIGHT,
		.title=WM_CURSOR_TITLE,
		.decorated=false,
		.disable_keypad=true,
		.disable_cursor=true,
		.no_input=true,
	};
	state->cursor_window=aux_lv_window_create(&options);
	if(!state->cursor_window)return -1;
	state->cursor_id=aux_lv_window_id(state->cursor_window);
	screen=(lv_obj_t*)aux_lv_window_screen(state->cursor_window);
	if(!screen){
		aux_lv_window_destroy(state->cursor_window);
		state->cursor_window=NULL;
		state->cursor_id=0;
		errno=EINVAL;
		return -1;
	}
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x000000),0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	image=lv_image_create(screen);
	lv_image_set_src(image,&wm_cursor_dsc);
	lv_obj_align(image,LV_ALIGN_TOP_LEFT,0,0);
	{
		lv_display_t*display=lv_obj_get_display(screen);
		lv_timer_t*timer=display?lv_display_get_refr_timer(display):NULL;
		if(timer){
			lv_timer_resume(timer);
			lv_refr_now(display);
			lv_display_delete_refr_timer(display);
		}
	}
	(void)aux_lv_window_present_full(state->cursor_window);
	state->cursor_ready=true;
	state->cursor_x=x;
	state->cursor_y=y;
	return gui_window_client_manager_restack(
		&state->manager,state->cursor_id,WINDOW_RESTACK_RAISE,++state->cookie
	);
}

static void wm_cursor_close(wm_state*state){
	if(!state||!state->cursor_window)return;
	aux_lv_window_destroy(state->cursor_window);
	state->cursor_window=NULL;
	state->cursor_id=0;
	state->cursor_ready=false;
}

static uint64_t wm_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000L);
}

static void wm_sleep_ms(int milliseconds){
	struct timespec pause;
	if(milliseconds<=0)return;
	pause.tv_sec=milliseconds/1000;
	pause.tv_nsec=(long)(milliseconds%1000)*1000000L;
	(void)nanosleep(&pause,NULL);
}

static void wm_cursor_move(wm_state*state,int64_t x,int64_t y){
	int64_t max_x,max_y;
	if(!state||!state->cursor_window||!state->cursor_id)return;
	max_x=(int64_t)state->output_width>0?(int64_t)state->output_width-1:0;
	max_y=(int64_t)state->output_height>0?(int64_t)state->output_height-1:0;
	if(x<0)x=0;
	else if(x>max_x)x=max_x;
	if(y<0)y=0;
	else if(y>max_y)y=max_y;
	if(state->cursor_ready&&state->cursor_x==x&&state->cursor_y==y)return;
	if(gui_window_client_manager_move(
		&state->manager,state->cursor_id,x,y,++state->cookie
	)<0)return;
	state->cursor_x=x;
	state->cursor_y=y;
	state->cursor_ready=true;
}

static void wm_cursor_sync(wm_state*state){
	struct window_ioctl_manager status;
	if(!state||!state->cursor_window||!state->cursor_id)return;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return;
	if(!(status.flags&WINDOW_MANAGER_POINTER))return;
	wm_cursor_move(state,status.pointer_x,status.pointer_y);
}

int wm_state_open(
	wm_state*state,unsigned output,const char*socket_path,bool once
){
	struct window_ioctl_manager manager;
	struct window_ioctl_caps caps;
	int saved;
	if(!state||output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	state->output=output;
	state->once=once;
	state->listen_fd=-1;
	strlcpy(
		state->socket_path,socket_path&&socket_path[0]?socket_path:WM_SOCKET_DEFAULT,
		sizeof(state->socket_path)
	);
	if(aux_lv_init()<0)return -1;
	gui_window_client_init(&state->manager);
	if(gui_window_client_open(&state->manager,output,true)<0)goto fail;
	if(gui_window_client_get_caps(&state->manager,&caps)<0)goto fail;
	if(!(caps.features&WINDOW_FEATURE_MANAGER)){errno=ENOTSUP;goto fail;}
	state->output_width=caps.width;
	state->output_height=caps.height;
	state->last_activity_ms=wm_now_ms();
	shell_prefs_init(&state->prefs);
	(void)shell_prefs_load(&state->prefs,NULL);
	wm_recompute_layout(state);
	if(gui_window_client_manager_claim(&state->manager,&manager)<0)goto fail;
	state->manager_generation=manager.generation;
	if(wm_ipc_open(state)<0)goto fail;
	if(wm_sync_all(state)<0&&errno!=EAGAIN)goto fail;
	if(wm_cursor_open(state)<0)goto fail;
	state->running=true;
	return 0;
fail:
	saved=errno;
	wm_state_close(state);
	errno=saved;
	return -1;
}

void wm_state_close(wm_state*state){
	if(!state)return;
	wm_cursor_close(state);
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index])wm_destroy_frame(state,state->frames[index]);
	free(state->frames);
	state->frames=NULL;
	state->frame_capacity=0;
	state->frame_count=0;
	for(size_t index=0;index<state->ipc_count;index++)
		(void)close(state->ipc_clients[index].fd);
	free(state->ipc_clients);
	state->ipc_clients=NULL;
	state->ipc_count=0;
	state->ipc_capacity=0;
	if(state->listen_fd>=0){
		(void)close(state->listen_fd);
		(void)unlink(state->socket_path);
		state->listen_fd=-1;
	}
	if(state->manager.manager_claimed)(void)gui_window_client_manager_release(&state->manager);
	(void)gui_window_client_close(&state->manager);
	state->running=false;
}

int wm_state_step(wm_state*state,int timeout_ms){
	struct pollfd*fds;
	size_t capacity;
	nfds_t count=0;
	struct window_event event;
	int ready,result=0;
	uint64_t started;
	unsigned manager_events=0;
	struct window_event manager_event={0};
	size_t frame_poll_index,ipc_poll_index;
	bool listener_readable=false;
	if(!state||!state->running){errno=EINVAL;return -1;}
	started=wm_now_ms();
	if(state->ipc_count>SIZE_MAX-2U||
		state->frame_count>SIZE_MAX-2U-state->ipc_count){
		errno=EOVERFLOW;
		return -1;
	}
	capacity=2U+state->frame_count+state->ipc_count;
	if(capacity>SIZE_MAX/sizeof(*fds)){
		errno=EOVERFLOW;
		return -1;
	}
	if(capacity>(size_t)((nfds_t)-1)){
		errno=EOVERFLOW;
		return -1;
	}
	fds=calloc(capacity,sizeof(*fds));
	if(!fds)return -1;
	fds[count++]=(struct pollfd){.fd=state->manager.fd,.events=POLLIN};
	if(state->listen_fd>=0)
		fds[count++]=(struct pollfd){.fd=state->listen_fd,.events=POLLIN};
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->window)continue;
		fds[count++]=(struct pollfd){
			.fd=aux_lv_window_client(frame->window)->fd,.events=POLLIN
		};
	}
	for(size_t index=0;index<state->ipc_count;index++)
		fds[count++]=(struct pollfd){.fd=state->ipc_clients[index].fd,.events=POLLIN};
	ready=poll(fds,count,timeout_ms<0?16:timeout_ms);
	if(ready<0){
		free(fds);
		return -1;
	}
	if(state->listen_fd>=0&&
		(fds[1].revents&POLLIN))listener_readable=true;
	/*
	 * Preserve readiness before manager events can destroy or replace a
	 * frame.  The frame object is only read again through the live array
	 * below, so a replacement never inherits the old window's poll result.
	 */
	frame_poll_index=1U+(state->listen_fd>=0?1U:0U);
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame)continue;
		frame->input_ready=false;
		if(!frame->alive||!frame->window)continue;
		if(fds[frame_poll_index].revents&(POLLIN|POLLERR|POLLHUP|POLLNVAL))
			frame->input_ready=true;
		frame_poll_index++;
	}
	ipc_poll_index=frame_poll_index;
	for(size_t index=0;index<state->ipc_count;index++){
		struct wm_ipc_client*client=&state->ipc_clients[index];
		client->poll_ready=false;
		if(fds[ipc_poll_index].revents&(POLLIN|POLLERR|POLLHUP|POLLNVAL))
			client->poll_ready=true;
		ipc_poll_index++;
	}
	free(fds);
	if(listener_readable&&wm_ipc_accept(state)<0)return -1;
	{
		unsigned drained=0;
		while((result=gui_window_client_next_event(&state->manager,&event))>0){
			wm_state_note_activity(state,&event);
			if(wm_handle_global_input(state,&event)<0)return -1;
			if(event.type==WINDOW_EVENT_MANAGER_ADDED||
				event.type==WINDOW_EVENT_MANAGER_REMOVED||
				event.type==WINDOW_EVENT_MANAGER_CHANGED){
				if(state->cursor_id&&event.window_id==state->cursor_id){
					if(wm_handle_manager_event(state,&event)<0)return -1;
				}else{
					if(!manager_events)manager_event=event;
					manager_events++;
				}
			}
			if(++drained>=256U)break;
		}
	}
	if(result<0&&errno!=EAGAIN)return -1;
	if(manager_events==1){
		if(wm_handle_manager_event(state,&manager_event)<0&&errno!=EAGAIN)return -1;
	}else if(manager_events>1){
		if(wm_sync_all(state)<0&&errno!=EAGAIN)return -1;
	}
	for(size_t index=0;index<state->ipc_count;){
		if(!state->ipc_clients[index].poll_ready){
			index++;
			continue;
		}
		state->ipc_clients[index].poll_ready=false;
		if(wm_ipc_handle_client(state,&state->ipc_clients[index])!=0)
			wm_ipc_drop(state,index);
		else index++;
	}
	wm_cursor_sync(state);
	wm_raise_if_focus_changed(state);
	if(state->cursor_window)(void)aux_lv_window_dispatch(state->cursor_window);
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(!frame||!frame->alive||!frame->window)continue;
		if(frame->input_ready)(void)aux_lv_window_dispatch_input(frame->window);
		if(frame->chrome_pending)(void)wm_flush_frame_chrome(frame);
	}
	if(timeout_ms!=0){
		uint64_t elapsed=wm_now_ms()-started;
		if(elapsed<8U)wm_sleep_ms((int)(8U-elapsed));
	}
	if(state->once)state->running=false;
	return 0;
}
