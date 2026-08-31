/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>

static bool wm_frame_geometry_equal(
	const wm_frame_geometry*left,const wm_frame_geometry*right
){
	return left->x==right->x&&left->y==right->y&&
		left->width==right->width&&left->height==right->height;
}

static wm_frame_geometry wm_frame_current(const wm_frame*frame){
	return (wm_frame_geometry){
		.x=frame->client_x,
		.y=frame->client_y,
		.width=frame->client_width,
		.height=frame->client_height,
	};
}

static void wm_frame_set_current(
	wm_frame*frame,const wm_frame_geometry*geometry
){
	frame->client_x=geometry->x;
	frame->client_y=geometry->y;
	frame->client_width=geometry->width;
	frame->client_height=geometry->height;
}

void wm_frame_compute_geometry(
	const struct window_ioctl_window*client,int64_t*fx,int64_t*fy,
	uint32_t*fw,uint32_t*fh,int64_t*cx,int64_t*cy
){
	*fw=client->width;
	*fh=WM_TITLEBAR_HEIGHT;
	*fx=client->x;
	*fy=client->y-(int64_t)WM_TITLEBAR_HEIGHT;
	*cx=client->x;
	*cy=client->y;
}

void wm_desktop_keep_below_panel(
	const wm_state*state,int64_t*fx,int64_t*fy,int64_t*cx,int64_t*cy
){
	int64_t dy;
	(void)fx;
	(void)cx;
	if(!state||state->mobile_layout||*fy>=(int64_t)WM_DESKTOP_PANEL_HEIGHT)return;
	dy=(int64_t)WM_DESKTOP_PANEL_HEIGHT-*fy;
	*fy+=dy;
	*cy+=dy;
}

void wm_frame_capture_normal(wm_frame*frame){
	if(!frame)return;
	frame->normal=wm_frame_current(frame);
	frame->normal_valid=true;
}

void wm_frame_observe_client(
	const wm_state*state,wm_frame*frame,const struct window_ioctl_window*client
){
	wm_frame_geometry current,observed;
	int64_t fx,fy;
	uint32_t fw,fh;
	bool visible;
	if(!state||!frame||!client)return;
	wm_frame_compute_geometry(
		client,&fx,&fy,&fw,&fh,&observed.x,&observed.y
	);
	wm_desktop_keep_below_panel(
		state,&fx,&fy,&observed.x,&observed.y
	);
	observed.width=client->width;
	observed.height=client->height;
	current=wm_frame_current(frame);
	if(frame->maximized&&!wm_frame_geometry_equal(&current,&observed))
		frame->maximized=false;
	wm_frame_set_current(frame,&observed);
	if(!frame->maximized)wm_frame_capture_normal(frame);
	visible=(client->flags&WINDOW_STATE_VISIBLE)!=0;
	if(visible)frame->minimized=false;
	frame->visible=visible;
}

int wm_frame_workspace_geometry(
	const wm_state*state,wm_frame_geometry*geometry
){
	uint32_t top;
	if(!state||!geometry){errno=EINVAL;return -1;}
	top=WM_DESKTOP_PANEL_HEIGHT+WM_TITLEBAR_HEIGHT;
	if(state->mobile_layout||state->output_width<WM_MIN_CLIENT_WIDTH||
		state->output_height<top+WM_MIN_CLIENT_HEIGHT){
		errno=ENOSPC;
		return -1;
	}
	*geometry=(wm_frame_geometry){
		.x=0,
		.y=top,
		.width=state->output_width,
		.height=state->output_height-top,
	};
	return 0;
}

bool wm_frame_title_click(wm_frame*frame,uint64_t timestamp_ms){
	uint64_t elapsed;
	if(!frame||!timestamp_ms)return false;
	if(frame->last_title_click_ms&&timestamp_ms>=frame->last_title_click_ms){
		elapsed=timestamp_ms-frame->last_title_click_ms;
		if(elapsed<=WM_DOUBLE_CLICK_MS){
			frame->last_title_click_ms=0;
			return true;
		}
	}
	frame->last_title_click_ms=timestamp_ms;
	return false;
}

int wm_move_frame(wm_state*state,wm_frame*frame,int64_t nx,int64_t ny){
	int64_t fx,fy,cx,cy,old_fx,old_fy,old_cx,old_cy;
	int r,saved;
	if(!state||!frame){errno=EINVAL;return -1;}
	fx=nx;
	fy=ny-(int64_t)WM_TITLEBAR_HEIGHT;
	cx=nx;
	cy=ny;
	wm_desktop_keep_below_panel(state,&fx,&fy,&cx,&cy);
	old_fx=frame->client_x;
	old_fy=frame->client_y-(int64_t)WM_TITLEBAR_HEIGHT;
	old_cx=frame->client_x;
	old_cy=frame->client_y;
	wm_desktop_keep_below_panel(state,&old_fx,&old_fy,&old_cx,&old_cy);
	if((r=wm_manager_move(state,frame->frame_id,fx,fy))<0)return r;
	if((r=wm_manager_move(state,frame->client_id,cx,cy))<0){
		saved=errno;
		(void)wm_manager_move(state,frame->frame_id,old_fx,old_fy);
		errno=saved;
		return r;
	}
	frame->client_x=cx;
	frame->client_y=cy;
	return 0;
}

static int wm_resize_frame(
	wm_state*state,wm_frame*frame,uint32_t width,uint32_t height
){
	uint32_t old_width;
	int saved;
	if(frame->client_width==width&&frame->client_height==height)return 0;
	old_width=frame->client_width;
	if(wm_manager_resize(state,frame->frame_id,width,WM_TITLEBAR_HEIGHT)<0)return -1;
	if(wm_manager_resize(state,frame->client_id,width,height)<0){
		saved=errno;
		(void)wm_manager_resize(state,frame->frame_id,old_width,WM_TITLEBAR_HEIGHT);
		errno=saved;
		return -1;
	}
	frame->client_width=width;
	frame->client_height=height;
	frame->chrome_pending=true;
	return 0;
}

static int wm_frame_apply_geometry(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*geometry
){
	wm_frame_geometry old=wm_frame_current(frame);
	bool moved=old.x!=geometry->x||old.y!=geometry->y;
	int saved;
	if(moved&&wm_move_frame(state,frame,geometry->x,geometry->y)<0)return -1;
	if(wm_resize_frame(state,frame,geometry->width,geometry->height)<0){
		saved=errno;
		if(moved)(void)wm_move_frame(state,frame,old.x,old.y);
		errno=saved;
		return -1;
	}
	return 0;
}

int wm_frame_set_visible(wm_state*state,wm_frame*frame,bool visible){
	uint32_t first,second;
	bool old;
	int saved;
	if(!state||!frame){errno=EINVAL;return -1;}
	old=frame->visible;
	first=visible?frame->client_id:frame->frame_id;
	second=visible?frame->frame_id:frame->client_id;
	if(wm_manager_set_visible(state,first,visible)<0)return -1;
	if(wm_manager_set_visible(state,second,visible)<0){
		saved=errno;
		(void)wm_manager_set_visible(state,first,old);
		errno=saved;
		return -1;
	}
	frame->visible=visible;
	return 0;
}

int wm_frame_minimize(wm_state*state,wm_frame*frame){
	if(!state||!frame){errno=EINVAL;return -1;}
	if(frame->minimized)return 0;
	if(wm_frame_set_visible(state,frame,false)<0)return -1;
	frame->minimized=true;
	return 0;
}

int wm_frame_restore(wm_state*state,wm_frame*frame){
	if(!state||!frame){errno=EINVAL;return -1;}
	if(wm_frame_set_visible(state,frame,true)<0)return -1;
	frame->minimized=false;
	return 0;
}

int wm_frame_toggle_maximize(wm_state*state,wm_frame*frame){
	wm_frame_geometry current,target;
	bool restore;
	if(!state||!frame){errno=EINVAL;return -1;}
	if(frame->minimized){errno=EBUSY;return -1;}
	restore=frame->maximized;
	current=wm_frame_current(frame);
	if(restore){
		if(!frame->normal_valid){errno=EINVAL;return -1;}
		target=frame->normal;
	}else if(wm_frame_workspace_geometry(state,&target)<0)return -1;
	if(wm_frame_apply_geometry(state,frame,&target)<0)return -1;
	if(restore)frame->maximized=false;
	else{
		frame->normal=current;
		frame->normal_valid=true;
		frame->maximized=true;
	}
	frame->chrome_pending=true;
	return 0;
}
