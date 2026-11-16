/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static wm_frame*wm_tablet_find(wm_state*state,uint32_t client_id){
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(frame&&frame->alive&&frame->client_id==client_id)return frame;
	}
	return NULL;
}

static uint32_t wm_tablet_minimum_width(const wm_frame*frame){
	uint64_t width=(uint64_t)frame->client_border_width*2U+WM_MIN_CLIENT_WIDTH;
	return width>UINT32_MAX?UINT32_MAX:(uint32_t)width;
}

static int wm_tablet_rect_geometry(
	const gui_rect*rect,uint32_t border_width,wm_frame_geometry*geometry
){
	uint64_t border=(uint64_t)border_width*2U;
	if(!rect||!geometry||rect->width<=border||rect->height<=border){
		errno=ENOSPC;
		return -1;
	}
	*geometry=(wm_frame_geometry){
		.x=rect->x,
		.y=rect->y,
		.width=(uint32_t)((uint64_t)rect->width-border),
		.height=(uint32_t)((uint64_t)rect->height-border),
	};
	return 0;
}

static int wm_tablet_split_workspace(wm_state*state,gui_rect*rect){
	wm_frame_geometry workspace;
	if(wm_frame_workspace_geometry(state,&workspace)<0)return -1;
	*rect=(gui_rect){
		.x=(int32_t)workspace.x,
		.y=(int32_t)workspace.y,
		.width=workspace.width,
		.height=workspace.height,
	};
	return 0;
}

int wm_tablet_split_apply(wm_state*state){
	wm_frame*left,*right;
	gui_rect workspace;
	gui_tablet_split_layout layout;
	wm_frame_geometry left_geometry,right_geometry,left_origin;
	if(!state||!state->tablet_split.active){errno=EINVAL;return -1;}
	left=wm_tablet_find(state,state->tablet_split.left_id);
	right=wm_tablet_find(state,state->tablet_split.right_id);
	if(!left||!right||left==right){errno=ENOENT;return -1;}
	if(!left->visible||!right->visible||left->minimized||right->minimized){
		errno=EBUSY;
		return -1;
	}
	if(wm_tablet_split_workspace(state,&workspace)<0)return -1;
	if(gui_tablet_split_layout_make(
		&workspace,WM_TABLET_SPLIT_DIVIDER,state->tablet_split.ratio,
		wm_tablet_minimum_width(left),wm_tablet_minimum_width(right),
		&layout
	)<0)return -1;
	if(wm_tablet_rect_geometry(
		&layout.left,left->client_border_width,&left_geometry
	)<0||wm_tablet_rect_geometry(
		&layout.right,right->client_border_width,&right_geometry
	)<0)return -1;
	left_origin=(wm_frame_geometry){
		.x=left->client_x,.y=left->client_y,
		.width=left->client_width,.height=left->client_height,
	};
	if(wm_frame_apply_geometry(state,left,&left_geometry)<0)return -1;
	if(wm_frame_apply_geometry(state,right,&right_geometry)<0){
		int saved=errno;
		(void)wm_frame_apply_geometry(state,left,&left_origin);
		errno=saved;
		return -1;
	}
	return 0;
}

int wm_tablet_split_begin(
	wm_state*state,uint32_t left_id,uint32_t right_id,uint32_t ratio
){
	wm_frame*left,*right;
	wm_frame_geometry left_origin,right_origin,left_normal,right_normal;
	bool left_normal_valid,right_normal_valid;
	int saved;
	if(!state||!left_id||!right_id||left_id==right_id){errno=EINVAL;return -1;}
	if(!state->form_policy.split){errno=ENOTSUP;return -1;}
	if(!ratio)ratio=WM_TABLET_SPLIT_RATIO_DEFAULT;
	if(ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	if(state->tablet_split.active){
		if(state->tablet_split.left_id==left_id&&
			state->tablet_split.right_id==right_id)
			return wm_tablet_split_set_ratio(state,ratio);
		errno=EBUSY;
		return -1;
	}
	left=wm_tablet_find(state,left_id);
	right=wm_tablet_find(state,right_id);
	if(!left||!right){errno=ENOENT;return -1;}
	left_origin=(wm_frame_geometry){
		.x=left->client_x,.y=left->client_y,
		.width=left->client_width,.height=left->client_height,
	};
	right_origin=(wm_frame_geometry){
		.x=right->client_x,.y=right->client_y,
		.width=right->client_width,.height=right->client_height,
	};
	left_normal=left->normal;
	right_normal=right->normal;
	left_normal_valid=left->normal_valid;
	right_normal_valid=right->normal_valid;
	if(left->snap==WM_FRAME_SNAP_NONE&&!left->maximized)wm_frame_capture_normal(left);
	if(right->snap==WM_FRAME_SNAP_NONE&&!right->maximized)wm_frame_capture_normal(right);
	state->tablet_split=(wm_tablet_split){
		.left_id=left_id,
		.right_id=right_id,
		.ratio=ratio,
		.active=true,
	};
	if(wm_tablet_split_apply(state)<0){
		saved=errno;
		state->tablet_split=(wm_tablet_split){0};
		left->normal=left_normal;
		right->normal=right_normal;
		left->normal_valid=left_normal_valid;
		right->normal_valid=right_normal_valid;
		(void)wm_frame_apply_geometry(state,left,&left_origin);
		(void)wm_frame_apply_geometry(state,right,&right_origin);
		errno=saved;
		return -1;
	}
	left->maximized=false;
	left->snap=WM_FRAME_SNAP_LEFT;
	left->chrome_pending=true;
	right->maximized=false;
	right->snap=WM_FRAME_SNAP_RIGHT;
	right->chrome_pending=true;
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

bool wm_tablet_split_contains(const wm_state*state,uint32_t client_id){
	return state&&state->tablet_split.active&&
		(state->tablet_split.left_id==client_id||
		 state->tablet_split.right_id==client_id);
}

static void wm_tablet_split_restore(wm_state*state,wm_frame*frame){
	wm_frame_geometry normal;
	bool valid;
	if(!frame)return;
	normal=frame->normal;
	valid=frame->normal_valid;
	if(valid)(void)wm_frame_apply_geometry(state,frame,&normal);
	frame->maximized=false;
	frame->snap=WM_FRAME_SNAP_NONE;
	if(valid)frame->chrome_pending=true;
}

static void wm_tablet_split_teardown(wm_state*state){
	wm_frame*left,*right;
	if(!state||!state->tablet_split.active)return;
	left=wm_tablet_find(state,state->tablet_split.left_id);
	right=wm_tablet_find(state,state->tablet_split.right_id);
	state->tablet_split=(wm_tablet_split){0};
	state->changes|=WM_CHANGE_WINDOWS;
	wm_tablet_split_restore(state,left);
	wm_tablet_split_restore(state,right);
}

void wm_tablet_split_reconcile(wm_state*state){
	if(!state||!state->tablet_split.active)return;
	if(state->form_factor!=GUI_FORM_FACTOR_TABLET||
		!state->form_policy.split||wm_tablet_split_apply(state)<0)
		wm_tablet_split_teardown(state);
}

int wm_tablet_split_set_ratio(wm_state*state,uint32_t ratio){
	uint32_t old;
	if(!state||!state->tablet_split.active){errno=ENOENT;return -1;}
	if(ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	old=state->tablet_split.ratio;
	state->tablet_split.ratio=ratio;
	if(wm_tablet_split_apply(state)<0){
		int saved=errno;
		state->tablet_split.ratio=old;
		errno=saved;
		return -1;
	}
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

void wm_tablet_split_forget(wm_state*state,uint32_t client_id){
	wm_frame*other;
	uint32_t other_id;
	if(!state||!state->tablet_split.active)return;
	if(state->tablet_split.left_id!=client_id&&
		state->tablet_split.right_id!=client_id)return;
	other_id=state->tablet_split.left_id==client_id?
		state->tablet_split.right_id:state->tablet_split.left_id;
	state->tablet_split=(wm_tablet_split){0};
	state->changes|=WM_CHANGE_WINDOWS;
	other=wm_tablet_find(state,other_id);
	wm_tablet_split_restore(state,other);
}

static bool wm_tablet_split_divider_hit(
	wm_state*state,int64_t x,int64_t y,gui_tablet_split_layout*layout
){
	wm_frame*left,*right;
	gui_rect workspace;
	int64_t center,radius;
	if(!state->tablet_split.active)return false;
	left=wm_tablet_find(state,state->tablet_split.left_id);
	right=wm_tablet_find(state,state->tablet_split.right_id);
	if(!left||!right||wm_tablet_split_workspace(state,&workspace)<0)return false;
	if(gui_tablet_split_layout_make(
		&workspace,WM_TABLET_SPLIT_DIVIDER,state->tablet_split.ratio,
		wm_tablet_minimum_width(left),wm_tablet_minimum_width(right),layout
	)<0)return false;
	if(y<(int64_t)layout->divider.y||
		y>=(int64_t)layout->divider.y+layout->divider.height)return false;
	center=(int64_t)layout->divider.x+(int64_t)layout->divider.width/2;
	radius=(int64_t)WM_TABLET_SPLIT_DIVIDER;
	return x>=center-radius&&x<=center+radius;
}

bool wm_tablet_split_input(
	wm_state*state,const struct window_event*event
){
	gui_tablet_split_layout layout;
	int64_t x,y;
	bool touch;
	if(!state||!event||!state->tablet_split.active)return false;
	touch=event->type==WINDOW_EVENT_TOUCH_DOWN||
		event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP||
		event->type==WINDOW_EVENT_TOUCH_CANCEL;
	x=event->input.global_x;
	y=event->input.global_y;
	if(!state->tablet_split.dragging){
		if(event->type!=WINDOW_EVENT_POINTER_BUTTON&&event->type!=WINDOW_EVENT_TOUCH_DOWN)
			return false;
		if(event->type==WINDOW_EVENT_POINTER_BUTTON&&
			(event->input.input_code!=BTN_LEFT||event->input.input_value!=1))
			return false;
		if(!wm_tablet_split_divider_hit(state,x,y,&layout))return false;
		if(touch&&event->window_id&&event->window_id!=WINDOW_UAPI_ID_AUTO)
			(void)gui_window_client_manager_cancel_touches(
				&state->manager,event->window_id,++state->cookie
			);
		state->tablet_split.dragging=true;
		state->tablet_split.drag_slot=event->input.slot;
		state->tablet_split.drag_origin_ratio=state->tablet_split.ratio;
		state->tablet_split.drag_x=x;
		return true;
	}
	if(event->input.slot!=state->tablet_split.drag_slot)return false;
	if(event->type==WINDOW_EVENT_POINTER_CANCEL||
		event->type==WINDOW_EVENT_TOUCH_CANCEL){
		(void)wm_tablet_split_set_ratio(
			state,state->tablet_split.drag_origin_ratio
		);
		state->tablet_split.dragging=false;
		return true;
	}
	if(event->type!=WINDOW_EVENT_POINTER_MOTION&&
		event->type!=WINDOW_EVENT_TOUCH_MOTION&&
		event->type!=WINDOW_EVENT_POINTER_BUTTON&&
		event->type!=WINDOW_EVENT_TOUCH_UP)return false;
	if(event->type==WINDOW_EVENT_POINTER_BUTTON&&event->input.input_value!=0)
		return true;
	{
		wm_frame*left=wm_tablet_find(state,state->tablet_split.left_id);
		wm_frame*right=wm_tablet_find(state,state->tablet_split.right_id);
		gui_rect workspace;
		uint32_t ratio;
		if(left&&right&&wm_tablet_split_workspace(state,&workspace)==0&&
			gui_tablet_split_ratio_at(
				&workspace,WM_TABLET_SPLIT_DIVIDER,x,
				wm_tablet_minimum_width(left),wm_tablet_minimum_width(right),
				&ratio
			)==0)(void)wm_tablet_split_set_ratio(state,ratio);
	}
	state->tablet_split.drag_x=x;
	if(event->type==WINDOW_EVENT_POINTER_BUTTON||event->type==WINDOW_EVENT_TOUCH_UP)
		state->tablet_split.dragging=false;
	return true;
}
