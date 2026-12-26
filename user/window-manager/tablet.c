/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<string.h>

static wm_frame*wm_tablet_find(wm_state*state,uint32_t client_id){
	for(size_t index=0;index<state->frame_count;index++){
		wm_frame*frame=state->frames[index];
		if(frame&&frame->alive&&frame->client_id==client_id)return frame;
	}
	return NULL;
}

bool wm_tablet_unframed(const wm_state*state){
	return state->mobile_layout&&state->tablet_layout;
}

static uint32_t wm_tablet_bordered_width(uint32_t border_width){
	uint64_t width=(uint64_t)border_width*2U+WM_MIN_CLIENT_WIDTH;
	return width>UINT32_MAX?UINT32_MAX:(uint32_t)width;
}

static uint32_t wm_tablet_minimum_width(const wm_frame*frame){
	return wm_tablet_bordered_width(frame->client_border_width);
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

/* Where the two sides go for clients with these borders. */
static int wm_tablet_split_panes(
	wm_state*state,uint32_t ratio,uint32_t left_border,uint32_t right_border,
	gui_tablet_split_layout*layout
){
	gui_rect workspace,panes[2];
	uint32_t title=WM_TITLEBAR_CLIENT_OFFSET;
	uint32_t left_width=wm_tablet_bordered_width(left_border);
	uint32_t right_width=wm_tablet_bordered_width(right_border);
	if(wm_tablet_split_workspace(state,&workspace)<0)return -1;
	if(!wm_fold_tabletop_active(state)||!state->tablet_layout)
		return gui_tablet_split_layout_make(
			&workspace,WM_TABLET_SPLIT_DIVIDER,ratio,left_width,right_width,layout
		);
	if(!gui_tabletop_regions(&workspace,state->output_height,state->hinge_gap,panes)||
		(uint64_t)panes[0].height<WM_MIN_CLIENT_HEIGHT+(uint64_t)left_border*2U||
		(uint64_t)panes[1].height<title+WM_MIN_CLIENT_HEIGHT+(uint64_t)right_border*2U||
		workspace.width<left_width||workspace.width<right_width){
		errno=ENOSPC;
		return -1;
	}
	layout->left=panes[0];
	layout->right=panes[1];
	layout->right.y+=(int32_t)title;
	layout->right.height-=title;
	return 0;
}

int wm_tablet_split_apply(wm_state*state){
	wm_frame*left,*right;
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
	state->tablet_split.tabletop=wm_fold_tabletop_active(state)&&state->tablet_layout;
	if(wm_tablet_split_panes(
		state,state->tablet_split.ratio,
		left->client_border_width,right->client_border_width,&layout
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

void wm_tablet_split_raise(wm_state*state,uint32_t client_id){
	wm_frame*other;
	if(!wm_tablet_unframed(state)||!wm_tablet_split_contains(state,client_id))return;
	other=wm_tablet_find(state,state->tablet_split.left_id==client_id?
		state->tablet_split.right_id:state->tablet_split.left_id);
	if(other&&other->visible)(void)wm_restack_frame(state,other);
}

bool wm_tablet_window_framed(const wm_state*state,uint32_t client_id){
	if(!state->tablet_layout)return false;
	if(wm_tablet_split_contains(state,client_id))return true;
	for(size_t index=0;index<state->frame_count;index++){
		const wm_frame*frame=state->frames[index];
		if(frame&&frame->alive&&frame->client_id==client_id)return frame->floating;
	}
	return false;
}

/* Undoes what was tried for a window that ends up neither beside another nor floating. */
static void wm_tablet_frame_undo(wm_state*state,uint32_t client_id){
	int saved=errno;
	if(wm_tablet_unframed(state)&&!wm_tablet_window_framed(state,client_id))
		wm_frame_release(state,client_id);
	errno=saved;
}

/* What a frame says of its window can be older than the window's last word. */
static bool wm_tablet_split_seen(wm_state*state){
	const uint32_t ids[]={state->tablet_split.left_id,state->tablet_split.right_id};
	for(size_t index=0;index<sizeof(ids)/sizeof(ids[0]);index++){
		gui_window_manager_window window;
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,ids[index],0,&window
		)<0)return false;
		if(!(window.flags&WINDOW_STATE_VISIBLE)){errno=EBUSY;return false;}
	}
	return true;
}

int wm_tablet_split_begin(
	wm_state*state,uint32_t left_id,uint32_t right_id,uint32_t ratio
){
	gui_tablet_split_layout layout;
	wm_frame*left,*right;
	wm_frame_geometry left_origin,right_origin,left_normal,right_normal;
	bool left_normal_valid,right_normal_valid;
	int saved;
	if(!state||!left_id||!right_id||left_id==right_id){errno=EINVAL;return -1;}
	if(!state->form_policy.split){errno=ENOTSUP;return -1;}
	if(!ratio)ratio=WM_TABLET_SPLIT_RATIO_DEFAULT;
	if(ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	if(!state->tablet_split.active)
		state->tablet_hinge_saved=(wm_tablet_split){0};
	if(state->tablet_split.active){
		if(state->tablet_split.left_id==left_id&&
			state->tablet_split.right_id==right_id)
			return wm_tablet_split_set_ratio(state,ratio);
		errno=EBUSY;
		return -1;
	}
	if(wm_tablet_unframed(state)){
		/* No frame is made for a pair that has no room. */
		if(wm_tablet_split_panes(state,ratio,WM_BORDER_WIDTH,WM_BORDER_WIDTH,&layout)<0||
			wm_gesture_clear_layout(state)<0)return -1;
		if(!wm_frame_obtain(state,left_id)||!wm_frame_obtain(state,right_id)){
			wm_tablet_frame_undo(state,left_id);
			wm_tablet_frame_undo(state,right_id);
			return -1;
		}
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
	if(wm_tablet_split_apply(state)<0||!wm_tablet_split_seen(state)){
		saved=errno;
		state->tablet_split=(wm_tablet_split){0};
		left->normal=left_normal;
		right->normal=right_normal;
		left->normal_valid=left_normal_valid;
		right->normal_valid=right_normal_valid;
		(void)wm_frame_apply_geometry(state,left,&left_origin);
		(void)wm_frame_apply_geometry(state,right,&right_origin);
		errno=saved;
		wm_tablet_frame_undo(state,left_id);
		wm_tablet_frame_undo(state,right_id);
		return -1;
	}
	if(right->focused){
		wm_tablet_split_raise(state,right_id);
		if(wm_tablet_unframed(state))(void)wm_restack_frame(state,right);
	}else{
		wm_tablet_split_raise(state,left_id);
		if(wm_tablet_unframed(state))(void)wm_restack_frame(state,left);
	}
	/* One that floated has a side now, and fills the screen when that ends. */
	left->floating=right->floating=false;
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
	state->frames_stale=wm_tablet_unframed(state);
	state->changes|=WM_CHANGE_WINDOWS;
	wm_tablet_split_restore(state,left);
	wm_tablet_split_restore(state,right);
}

static bool wm_tablet_split_restore_hinge(wm_state*state){
	wm_tablet_split saved;
	if(!state||!state->tablet_hinge_saved.active)return false;
	saved=state->tablet_hinge_saved;
	state->tablet_hinge_saved=(wm_tablet_split){0};
	if(wm_tablet_split_begin(state,saved.left_id,saved.right_id,saved.ratio)<0){
		state->tablet_hinge_saved=saved;
		return false;
	}
	state->tablet_split.by_hinge=saved.by_hinge;
	return true;
}

void wm_tablet_split_reconcile(wm_state*state){
	bool tabletop;
	bool suppress;
	if(!state)return;
	tabletop=wm_fold_tabletop_active(state)&&state->tablet_layout;
	suppress=!tabletop&&(state->tablet_split.by_hinge||
		(state->tablet_split.tabletop&&state->rotation!=0&&state->rotation!=180));
	if(state->tablet_split.active&&(
		state->form_factor!=GUI_FORM_FACTOR_TABLET||
		suppress||
		!state->form_policy.split||wm_tablet_split_apply(state)<0
	)){
		if(suppress)
			state->tablet_hinge_saved=state->tablet_split;
		wm_tablet_split_teardown(state);
	}
	if(!state->tablet_split.active&&tabletop)
		(void)wm_tablet_split_restore_hinge(state);
}

static bool wm_tablet_window_visible(
	wm_state*state,const gui_window_manager_window*window,uint32_t desktop
){
	wm_frame*frame;
	if(!window||window->desktop_id!=desktop||
		!(window->flags&WINDOW_STATE_VISIBLE)||
		!(window->capabilities&WINDOW_WINDOW_CAPABILITY_SPLIT)||
		!window->application[0])return false;
	frame=wm_tablet_find(state,window->id);
	/* It gets its frame with its side of the split. */
	if(!frame)return wm_tablet_unframed(state)&&!wm_is_shell_chrome(window)&&
		!wm_window_is_fullscreen(state,window->id,window->birth);
	return frame->visible&&!frame->minimized&&
		!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE;
}

bool wm_tabletop_arrange(wm_state*state,const gui_window_manager_window*windows,
	size_t count,uint32_t desktop){
	const gui_window_manager_window*focused=NULL,*candidate=NULL;
	if(!state->tablet_layout||!wm_fold_tabletop_active(state)||
		state->tablet_split.active||state->locked||state->modal_id||state->transient_count)
		return false;
	for(size_t i=0;i<count;i++){
		const gui_window_manager_window*w=&windows[i];
		if(wm_tablet_window_visible(state,w,desktop)&&
			(w->flags&WINDOW_STATE_FOCUSED)){
			focused=w;
			break;
		}
	}
	if(!focused)return false;
	for(size_t i=0;i<count;i++){
		const gui_window_manager_window*w=&windows[i];
		if(w==focused||!wm_tablet_window_visible(state,w,desktop)||
			strcmp(w->application,focused->application))continue;
		if(candidate)return false;
		candidate=w;
	}
	if(!candidate)return false;
	if(wm_tablet_split_begin(
		state,focused->id,candidate->id,WM_TABLET_SPLIT_RATIO_DEFAULT
	)==0){
		state->tablet_split.by_hinge=true;
		return true;
	}
	return false;
}

int wm_tablet_split_set_ratio(wm_state*state,uint32_t ratio){
	uint32_t old;
	if(!state||!state->tablet_split.active){errno=ENOENT;return -1;}
	if(ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	if(wm_fold_tabletop_active(state)&&state->tablet_layout){errno=ENOTSUP;return -1;}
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
	if(!state)return;
	if(state->tablet_hinge_saved.active&&
		(state->tablet_hinge_saved.left_id==client_id||
		 state->tablet_hinge_saved.right_id==client_id))
		state->tablet_hinge_saved=(wm_tablet_split){0};
	if(!state->tablet_split.active)return;
	if(state->tablet_split.left_id!=client_id&&
		state->tablet_split.right_id!=client_id)return;
	other_id=state->tablet_split.left_id==client_id?
		state->tablet_split.right_id:state->tablet_split.left_id;
	state->tablet_split=(wm_tablet_split){0};
	state->frames_stale=wm_tablet_unframed(state);
	state->changes|=WM_CHANGE_WINDOWS;
	state->arrange_fold=wm_fold_tabletop_active(state);
	other=wm_tablet_find(state,other_id);
	wm_tablet_split_restore(state,other);
}

static uint32_t wm_tablet_frame_index(const wm_state*state,const wm_frame*frame){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]==frame)return (uint32_t)index;
	return 0;
}

static int wm_tablet_float_place(wm_state*state,uint32_t client_id){
	wm_frame*frame;
	gui_rect workspace;
	gui_tablet_float_layout layout;
	wm_frame_geometry target;
	uint64_t border;
	if(wm_tablet_split_workspace(state,&workspace)<0)return -1;
	if(wm_tablet_unframed(state)&&(wm_gesture_clear_layout(state)<0||
		!wm_frame_obtain(state,client_id)))return -1;
	frame=wm_tablet_find(state,client_id);
	if(!frame){errno=ENOENT;return -1;}
	if(!frame->visible||frame->minimized){errno=EBUSY;return -1;}
	border=(uint64_t)frame->client_border_width*2U;
	if(gui_tablet_float_layout_make(
		&workspace,wm_tablet_frame_index(state,frame),
		wm_tablet_minimum_width(frame),WM_MIN_CLIENT_HEIGHT+(uint32_t)border,
		&layout
	)<0)return -1;
	wm_frame_geometry origin,normal;
	bool normal_valid,maximized,chrome_pending;
	wm_frame_snap snap;
	origin=(wm_frame_geometry){
		.x=frame->client_x,.y=frame->client_y,
		.width=frame->client_width,.height=frame->client_height,
	};
	normal=frame->normal;
	normal_valid=frame->normal_valid;
	maximized=frame->maximized;
	snap=frame->snap;
	chrome_pending=frame->chrome_pending;
	if(wm_tablet_rect_geometry(
		&layout.bounds,frame->client_border_width,&target
	)<0)return -1;
	if(wm_frame_apply_geometry(state,frame,&target)<0)return -1;
	if(wm_manager_activate(state,client_id,false)<0||
		wm_restack_frame(state,frame)<0){
		int saved=errno;
		frame->maximized=false;
		frame->snap=WM_FRAME_SNAP_NONE;
		(void)wm_frame_apply_geometry(state,frame,&origin);
		frame->normal=normal;
		frame->normal_valid=normal_valid;
		frame->maximized=maximized;
		frame->snap=snap;
		frame->chrome_pending=chrome_pending;
		errno=saved;
		return -1;
	}
	wm_tablet_split_forget(state,client_id);
	frame->maximized=false;
	frame->snap=WM_FRAME_SNAP_NONE;
	frame->floating=true;
	wm_frame_capture_normal(frame);
	frame->chrome_pending=true;
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

int wm_tablet_float_begin(wm_state*state,uint32_t client_id){
	if(!state||!client_id||!state->form_policy.floating){errno=EINVAL;return -1;}
	if(wm_tablet_float_place(state,client_id)==0)return 0;
	wm_tablet_frame_undo(state,client_id);
	return -1;
}

/* What had the focus before windows were shown for a placement that failed gets it back. */
static void wm_tablet_refocus(wm_state*state,uint32_t id){
	int saved=errno;
	if(id&&id!=WINDOW_UAPI_ID_AUTO)
		(void)gui_window_client_manager_focus(&state->manager,id,false,++state->cookie);
	errno=saved;
}

uint32_t wm_tablet_layouts(wm_state*state){
	gui_tablet_split_layout layout;
	uint32_t layouts=0;
	if(state->form_policy.split&&wm_tablet_split_panes(
		state,WM_TABLET_SPLIT_RATIO_DEFAULT,WM_BORDER_WIDTH,WM_BORDER_WIDTH,&layout
	)==0)layouts|=WM_SCENE_LAYOUT_SPLIT;
	if(state->form_policy.floating)layouts|=WM_SCENE_LAYOUT_FLOAT;
	return layouts;
}

int wm_tablet_split_open(
	wm_state*state,uint32_t left_id,uint32_t right_id,uint32_t source_id,uint32_t ratio
){
	gui_window_manager_status status;
	gui_tablet_split_layout layout;
	wm_reveal left={0},right={0};
	if(!state){errno=EINVAL;return -1;}
	if(!wm_tablet_unframed(state)||(state->tablet_split.active&&
		state->tablet_split.left_id==left_id&&state->tablet_split.right_id==right_id))
		return wm_tablet_split_begin(state,left_id,right_id,ratio);
	if(!left_id||!right_id||left_id==right_id||ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){
		errno=EINVAL;
		return -1;
	}
	if(!state->form_policy.split){errno=ENOTSUP;return -1;}
	/* Nothing is shown for a pair that has no room. */
	if(wm_tablet_split_panes(
		state,ratio?:WM_TABLET_SPLIT_RATIO_DEFAULT,WM_BORDER_WIDTH,WM_BORDER_WIDTH,&layout
	)<0||gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(wm_reveal_window(state,left_id,WINDOW_WINDOW_CAPABILITY_SPLIT,&left)==0&&
		wm_reveal_window(state,right_id,WINDOW_WINDOW_CAPABILITY_SPLIT,&right)==0){
		/* Another pair takes the place of the one that is there. */
		wm_tablet_split_teardown(state);
		if(wm_manager_activate(state,source_id,false)==0&&
			wm_tablet_split_begin(state,left_id,right_id,ratio)==0)return 0;
	}
	wm_reveal_undo(state,&left);
	wm_reveal_undo(state,&right);
	wm_tablet_refocus(state,status.focused_id);
	return -1;
}

int wm_tablet_float_open(wm_state*state,uint32_t client_id){
	gui_window_manager_status status;
	wm_reveal before;
	if(!state){errno=EINVAL;return -1;}
	if(!wm_tablet_unframed(state))return wm_tablet_float_begin(state,client_id);
	if(!client_id){errno=EINVAL;return -1;}
	if(!state->form_policy.floating){errno=ENOTSUP;return -1;}
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(wm_reveal_window(state,client_id,WINDOW_WINDOW_CAPABILITY_FLOAT,&before)==0&&
		wm_tablet_float_begin(state,client_id)==0)return 0;
	wm_reveal_undo(state,&before);
	wm_tablet_refocus(state,status.focused_id);
	return -1;
}

/* The sides trade places, and the divider stays where it is. */
static int wm_tablet_split_swap(wm_state*state){
	wm_tablet_split before=state->tablet_split;
	wm_frame*left=wm_tablet_find(state,before.right_id),*right=wm_tablet_find(state,before.left_id);
	if(!left||!right){errno=ENOENT;return -1;}
	state->tablet_split.left_id=before.right_id;
	state->tablet_split.right_id=before.left_id;
	state->tablet_split.dragging=false;
	if(wm_tablet_split_apply(state)<0){
		int saved=errno;
		state->tablet_split=before;
		(void)wm_tablet_split_apply(state);
		errno=saved;
		return -1;
	}
	left->snap=WM_FRAME_SNAP_LEFT;
	right->snap=WM_FRAME_SNAP_RIGHT;
	left->chrome_pending=right->chrome_pending=true;
	state->changes|=WM_CHANGE_WINDOWS;
	return 0;
}

int wm_tablet_key(wm_state*state,uint32_t client_id,uint16_t code){
	wm_frame*frame=wm_tablet_window_framed(state,client_id)?wm_tablet_find(state,client_id):NULL;
	bool split=wm_tablet_split_contains(state,client_id);
	switch(code){
	case KEY_LEFT:
	case KEY_RIGHT:
		if(!split)return wm_gesture_split_beside(state,code==KEY_RIGHT);
		if((code==KEY_LEFT?state->tablet_split.left_id:state->tablet_split.right_id)==client_id)return 0;
		return wm_tablet_split_swap(state);
	case KEY_UP:
		return frame?wm_frame_toggle_maximize(state,frame):0;
	case KEY_DOWN:
		if(frame&&!split)return wm_frame_minimize(state,frame);
		return wm_tablet_float_open(state,client_id);
	default:
		return 0;
	}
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
	if(wm_fold_tabletop_active(state)&&state->tablet_layout)return false;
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
