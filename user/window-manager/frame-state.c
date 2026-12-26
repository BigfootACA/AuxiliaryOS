/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<stdlib.h>

static uint32_t wm_state_workarea_top(const wm_state*state){
	if(state&&state->form_factor==GUI_FORM_FACTOR_TABLET&&
		!state->workarea_top&&!state->workarea_bottom&&state->status_h)
		return state->status_h;
	return state&&state->workarea_published?
		state->workarea_top:WM_DEFAULT_WORKAREA_TOP_INSET;
}

static uint32_t wm_state_workarea_bottom(const wm_state*state){
	if(state&&state->form_factor==GUI_FORM_FACTOR_TABLET&&
		!state->workarea_top&&!state->workarea_bottom&&state->nav_h)
		return state->nav_h;
	return state&&state->workarea_published?
		state->workarea_bottom:WM_DEFAULT_WORKAREA_BOTTOM_INSET;
}

void wm_state_workarea(const wm_state*state,uint32_t*top,uint32_t*bottom){
	*top=wm_state_workarea_top(state);
	*bottom=wm_state_workarea_bottom(state);
}

static int wm_content_outer_width(
	uint32_t width,uint32_t border_width,uint32_t*outer_width
){
	uint64_t outer=(uint64_t)width+(uint64_t)border_width*2U;
	if(!outer_width){errno=EINVAL;return -1;}
	if(outer>UINT32_MAX){errno=EOVERFLOW;return -1;}
	*outer_width=(uint32_t)outer;
	return 0;
}

static int wm_frame_fit_outer_geometry(
	const wm_frame*frame,wm_frame_geometry*geometry
){
	uint64_t border_span;
	if(!frame||!geometry){errno=EINVAL;return -1;}
	border_span=(uint64_t)frame->client_border_width*2U;
	if((uint64_t)geometry->width<border_span+WM_MIN_CLIENT_WIDTH||
		(uint64_t)geometry->height<border_span+WM_MIN_CLIENT_HEIGHT){
		errno=ENOSPC;
		return -1;
	}
	geometry->width-=(uint32_t)border_span;
	geometry->height-=(uint32_t)border_span;
	return 0;
}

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

static int64_t wm_frame_clamp_coordinate(
	int64_t value,uint64_t minimum,uint64_t maximum
){
	if(value<0)return (int64_t)minimum;
	if((uint64_t)value<minimum)return (int64_t)minimum;
	if((uint64_t)value>maximum)return (int64_t)maximum;
	return value;
}

static int64_t wm_frame_clamp_signed_coordinate(
	int64_t value,int64_t minimum,int64_t maximum
){
	if(value<minimum)return minimum;
	if(value>maximum)return maximum;
	return value;
}

int wm_frame_clamp_position(
	const wm_state*state,const wm_frame*frame,int64_t*x,int64_t*y
){
	uint32_t outer_width;
	uint64_t border_span,bottom,bottom_inset,minimum_y,maximum_x,maximum_y;
	if(!state||!frame||!x||!y){errno=EINVAL;return -1;}
	if(!state->output_width||!state->output_height){errno=ENOSPC;return -1;}
	if((uint64_t)frame->client_border_width>UINT64_MAX/2U){errno=EOVERFLOW;return -1;}
	border_span=(uint64_t)frame->client_border_width*2U;
	if((uint64_t)frame->client_height>UINT64_MAX-border_span){errno=EOVERFLOW;return -1;}
	outer_width=wm_frame_outer_width(frame);
	if(!outer_width){errno=EOVERFLOW;return -1;}
	maximum_x=state->output_width>outer_width?
		(uint64_t)state->output_width-outer_width:0;
	minimum_y=(wm_state_allows_frames(state)?wm_state_workarea_top(state):0U)+
		WM_TITLEBAR_CLIENT_OFFSET;
	bottom=state->output_height;
	if(wm_state_allows_frames(state)){
		bottom_inset=wm_state_workarea_bottom(state);
		if(bottom<=bottom_inset){errno=ENOSPC;return -1;}
		bottom-=bottom_inset;
	}
	if(bottom<minimum_y){errno=ENOSPC;return -1;}
	maximum_y=bottom>border_span+frame->client_height?
		bottom-border_span-frame->client_height:minimum_y;
	if(maximum_y<minimum_y)maximum_y=minimum_y;
	*x=wm_frame_clamp_coordinate(*x,0,maximum_x);
	*y=wm_frame_clamp_coordinate(*y,minimum_y,maximum_y);
	return 0;
}

static int wm_frame_clamp_floating_position(
	const wm_state*state,const wm_frame*frame,int64_t*x,int64_t*y
){
	uint32_t outer_width,visible_width;
	uint64_t bottom,bottom_inset,minimum_y;
	int64_t maximum_x,maximum_y,minimum_x;
	if(!state||!frame||!x||!y){errno=EINVAL;return -1;}
	if(!wm_state_allows_frames(state))
		return wm_frame_clamp_position(state,frame,x,y);
	if(!state->output_width||!state->output_height){errno=ENOSPC;return -1;}
	outer_width=wm_frame_outer_width(frame);
	if(!outer_width){errno=EOVERFLOW;return -1;}
	visible_width=outer_width;
	if(visible_width>WM_MIN_VISIBLE_TITLEBAR_WIDTH)
		visible_width=WM_MIN_VISIBLE_TITLEBAR_WIDTH;
	if(visible_width>state->output_width)visible_width=state->output_width;
	minimum_y=(uint64_t)wm_state_workarea_top(state)+WM_TITLEBAR_CLIENT_OFFSET;
	bottom=state->output_height;
	bottom_inset=wm_state_workarea_bottom(state);
	if(bottom<=bottom_inset){errno=ENOSPC;return -1;}
	bottom-=bottom_inset;
	if(bottom<minimum_y){errno=ENOSPC;return -1;}
	minimum_x=(int64_t)visible_width-(int64_t)outer_width;
	maximum_x=(int64_t)state->output_width-(int64_t)visible_width;
	maximum_y=(int64_t)bottom;
	*x=wm_frame_clamp_signed_coordinate(*x,minimum_x,maximum_x);
	*y=wm_frame_clamp_signed_coordinate(*y,(int64_t)minimum_y,maximum_y);
	return 0;
}

static void wm_frame_set_current(
	wm_frame*frame,const wm_frame_geometry*geometry
){
	frame->client_x=geometry->x;
	frame->client_y=geometry->y;
	frame->client_width=geometry->width;
	frame->client_height=geometry->height;
}

int wm_frame_apply_geometry(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*geometry
);

int wm_frame_compute_geometry(
	const gui_window_manager_window*client,int64_t*fx,int64_t*fy,
	uint32_t*fw,uint32_t*fh,int64_t*cx,int64_t*cy
){
	if(!client||!fx||!fy||!fw||!fh||!cx||!cy){errno=EINVAL;return -1;}
	if(wm_content_outer_width(client->width,client->border_width,fw)<0)return -1;
	*fh=WM_TITLEBAR_HEIGHT;
	*fx=client->x;
	*fy=client->y<INT64_MIN+(int64_t)WM_TITLEBAR_CLIENT_OFFSET?
		INT64_MIN:client->y-(int64_t)WM_TITLEBAR_CLIENT_OFFSET;
	*cx=client->x;
	*cy=client->y;
	return 0;
}

bool wm_frame_size_allows_decoration(uint32_t width,uint32_t height){
	return width>=WM_MIN_CLIENT_WIDTH&&height>=WM_MIN_CLIENT_HEIGHT;
}

bool wm_frame_decoration_fits(
	const wm_state*state,const gui_window_manager_window*window
){
	wm_frame_geometry workspace;
	uint64_t border_span;
	if(!state||!window||!state->output_width||!state->output_height)return false;
	if(wm_frame_workspace_geometry(state,&workspace)<0)return false;
	border_span=(uint64_t)window->border_width*2U;
	if((uint64_t)window->width>UINT64_MAX-border_span||
		(uint64_t)window->width+border_span>workspace.width)return false;
	return (uint64_t)window->height<=UINT64_MAX-border_span&&
		(uint64_t)window->height+border_span<=workspace.height;
}

uint32_t wm_frame_outer_width(const wm_frame*frame){
	uint32_t width;
	if(!frame||wm_content_outer_width(
		frame->client_width,frame->client_border_width,&width
	)<0)return 0;
	return width;
}

void wm_desktop_keep_below_panel(
	const wm_state*state,int64_t*fx,int64_t*fy,int64_t*cx,int64_t*cy
){
	uint32_t top;
	(void)fx;
	(void)cx;
	if(!state||!fy||!cy||!wm_state_allows_frames(state))return;
	top=wm_state_workarea_top(state);
	if(*fy>=(int64_t)top)return;
	*fy=(int64_t)top;
	*cy=(int64_t)top+WM_TITLEBAR_CLIENT_OFFSET;
}

void wm_frame_capture_normal(wm_frame*frame){
	if(!frame)return;
	frame->normal=wm_frame_current(frame);
	frame->normal_valid=true;
}

void wm_frame_observe_client(
	const wm_state*state,wm_frame*frame,const gui_window_manager_window*client
){
	wm_frame_geometry current,observed;
	wm_frame bounded;
	bool border_changed,visible;
	if(!state||!frame||!client)return;
	observed.x=client->x;
	observed.y=client->y;
	observed.width=client->width;
	observed.height=client->height;
	bounded=*frame;
	bounded.client_border_width=client->border_width;
	if(wm_frame_constrain_observed_geometry(state,&bounded,&observed)<0)return;
	current=wm_frame_current(frame);
	border_changed=frame->client_border_width!=client->border_width;
	if((frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE)&&(
		border_changed||!wm_frame_geometry_equal(&current,&observed)
	)&&!frame->chrome_pending){
		frame->maximized=false;
		frame->snap=WM_FRAME_SNAP_NONE;
	}
	wm_frame_set_current(frame,&observed);
	frame->client_border_width=client->border_width;
	if(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE)
		wm_frame_capture_normal(frame);
	visible=(client->flags&WINDOW_STATE_VISIBLE)!=0;
	if(visible)frame->minimized=false;
	frame->visible=visible;
	if(!visible){
		frame->pressed_button=0;
		frame->hovered_button=0;
	}
	frame->focused=(client->flags&WINDOW_STATE_FOCUSED)!=0;
}

int wm_frame_workspace_geometry(
	const wm_state*state,wm_frame_geometry*geometry
){
	uint32_t inset_top,inset_bottom,top,left=0,right=0;
	uint64_t reserved;
	if(!state||!geometry){errno=EINVAL;return -1;}
	inset_top=wm_state_workarea_top(state);
	inset_bottom=wm_state_workarea_bottom(state);
	top=inset_top+WM_TITLEBAR_CLIENT_OFFSET;
	if(state->form_factor==GUI_FORM_FACTOR_TABLET){
		left=state->safe_left;
		right=state->safe_right;
	}
	reserved=(uint64_t)top+inset_bottom;
	if(!wm_state_allows_frames(state)||(uint64_t)left+right>=state->output_width||
		state->output_width-left-right<WM_MIN_CLIENT_WIDTH||
		(uint64_t)state->output_height<reserved+WM_MIN_CLIENT_HEIGHT){
		errno=ENOSPC;
		return -1;
	}
	*geometry=(wm_frame_geometry){
		.x=(int32_t)left,
		.y=top,
		.width=state->output_width-left-right,
		.height=(uint32_t)((uint64_t)state->output_height-reserved),
	};
	return 0;
}

int wm_frame_constrain_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_geometry*geometry
){
	wm_frame_geometry available;
	wm_frame bounded;
	if(!state||!frame||!geometry){errno=EINVAL;return -1;}
	if(wm_frame_workspace_geometry(state,&available)<0||
		wm_frame_fit_outer_geometry(frame,&available)<0)return -1;
	if(geometry->width>available.width)geometry->width=available.width;
	if(geometry->height>available.height)geometry->height=available.height;
	bounded=*frame;
	bounded.client_width=geometry->width;
	bounded.client_height=geometry->height;
	return wm_frame_clamp_position(
		state,&bounded,&geometry->x,&geometry->y
	);
}

int wm_frame_constrain_observed_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_geometry*geometry
){
	int64_t observed_x,observed_y;
	wm_frame bounded;
	bool preserve_position;
	if(!state||!frame||!geometry){errno=EINVAL;return -1;}
	preserve_position=wm_state_allows_frames(state)&&!frame->maximized&&
		frame->snap==WM_FRAME_SNAP_NONE&&geometry->x==frame->client_x&&
		geometry->y==frame->client_y;
	observed_x=geometry->x;
	observed_y=geometry->y;
	if(wm_frame_constrain_geometry(state,frame,geometry)<0)return -1;
	if(!preserve_position)return 0;
	bounded=*frame;
	bounded.client_width=geometry->width;
	bounded.client_height=geometry->height;
	geometry->x=observed_x;
	geometry->y=observed_y;
	return wm_frame_clamp_floating_position(
		state,&bounded,&geometry->x,&geometry->y
	);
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

int wm_frame_move_geometry(
	const wm_state*state,const wm_frame*frame,int64_t x,int64_t y,
	wm_frame_geometry*geometry
){
	if(!state||!frame||!geometry){errno=EINVAL;return -1;}
	*geometry=(wm_frame_geometry){
		.x=x,
		.y=y,
		.width=frame->client_width,
		.height=frame->client_height,
	};
	if(wm_state_allows_frames(state)&&!frame->maximized&&
		frame->snap==WM_FRAME_SNAP_NONE){
		if(wm_frame_clamp_floating_position(
			state,frame,&geometry->x,&geometry->y
		)<0)return -1;
	}else if(wm_frame_clamp_position(
		state,frame,&geometry->x,&geometry->y
	)<0)return -1;
	return 0;
}

int wm_move_frame(wm_state*state,wm_frame*frame,int64_t nx,int64_t ny){
	wm_frame_geometry target;
	int64_t fx,fy,old_fx,old_fy,old_cx,old_cy;
	int r,saved;
	if(wm_frame_move_geometry(state,frame,nx,ny,&target)<0)return -1;
	fx=target.x;
	fy=target.y-(int64_t)WM_TITLEBAR_CLIENT_OFFSET;
	old_cx=frame->client_x;
	old_cy=frame->client_y;
	old_fx=old_cx;
	old_fy=old_cy-(int64_t)WM_TITLEBAR_CLIENT_OFFSET;
	/*
	 * Defer the titlebar's damage so the client move below composes both
	 * rectangles at once; otherwise a drag shows a frame with the titlebar
	 * already moved and the client still behind it.
	 */
	if((r=wm_manager_move_deferred(state,frame->frame_id,fx,fy,true))<0)return r;
	if((r=wm_manager_move(
		state,frame->client_id,target.x,target.y
	))<0){
		saved=errno;
		(void)wm_manager_move(state,frame->frame_id,old_fx,old_fy);
		errno=saved;
		return r;
	}
	frame->client_x=target.x;
	frame->client_y=target.y;
	return 0;
}

static int wm_resize_frame(
	wm_state*state,wm_frame*frame,uint32_t width,uint32_t height
){
	uint32_t frame_width,old_frame_width;
	int saved;
	if(frame->client_width==width&&frame->client_height==height)return 0;
	if(wm_content_outer_width(
		width,frame->client_border_width,&frame_width
	)<0||wm_content_outer_width(
		frame->client_width,frame->client_border_width,&old_frame_width
	)<0)return -1;
	if(wm_manager_resize(
		state,frame->frame_id,frame_width,WM_TITLEBAR_HEIGHT
	)<0)return -1;
	if(wm_manager_resize(state,frame->client_id,width,height)<0){
		saved=errno;
		(void)wm_manager_resize(
			state,frame->frame_id,old_frame_width,WM_TITLEBAR_HEIGHT
		);
		errno=saved;
		return -1;
	}
	frame->client_width=width;
	frame->client_height=height;
	frame->chrome_pending=true;
	return 0;
}

static int64_t wm_coordinate_add(int64_t first,int64_t second){
	if(second>0&&first>INT64_MAX-second)return INT64_MAX;
	if(second<0&&first<INT64_MIN-second)return INT64_MIN;
	return first+second;
}

static uint32_t wm_resize_extent(
	uint32_t start,int64_t delta,bool increase,uint32_t minimum
){
	int64_t value=(int64_t)start+(increase?(int64_t)delta:-(int64_t)delta);
	if(value<minimum)return minimum;
	if(value>UINT32_MAX)return UINT32_MAX;
	return (uint32_t)value;
}

int wm_frame_resize_geometry(
	const wm_state*state,const wm_frame*frame,
	const wm_frame_geometry*origin,uint32_t region,
	int64_t delta_x,int64_t delta_y,wm_frame_geometry*geometry
){
	const uint32_t edges=WINDOW_INPUT_REGION_BORDER_LEFT|
		WINDOW_INPUT_REGION_BORDER_RIGHT|WINDOW_INPUT_REGION_BORDER_TOP|
		WINDOW_INPUT_REGION_BORDER_BOTTOM;
	if(!state||!frame||!origin||!geometry){errno=EINVAL;return -1;}
	if(!(region&edges)||(region&~edges)||
		(region&WINDOW_INPUT_REGION_BORDER_LEFT&&region&WINDOW_INPUT_REGION_BORDER_RIGHT)||
		(region&WINDOW_INPUT_REGION_BORDER_TOP&&region&WINDOW_INPUT_REGION_BORDER_BOTTOM)){
		errno=EINVAL;
		return -1;
	}
	if(frame->minimized||frame->maximized){errno=EBUSY;return -1;}
	*geometry=*origin;
	if(region&WINDOW_INPUT_REGION_BORDER_LEFT){
		geometry->width=wm_resize_extent(origin->width,delta_x,false,WM_MIN_CLIENT_WIDTH);
		geometry->x=wm_coordinate_add(origin->x,(int64_t)origin->width-geometry->width);
	}else if(region&WINDOW_INPUT_REGION_BORDER_RIGHT)
		geometry->width=wm_resize_extent(origin->width,delta_x,true,WM_MIN_CLIENT_WIDTH);
	if(region&WINDOW_INPUT_REGION_BORDER_TOP){
		geometry->height=wm_resize_extent(origin->height,delta_y,false,WM_MIN_CLIENT_HEIGHT);
		geometry->y=wm_coordinate_add(origin->y,(int64_t)origin->height-geometry->height);
	}else if(region&WINDOW_INPUT_REGION_BORDER_BOTTOM)
		geometry->height=wm_resize_extent(origin->height,delta_y,true,WM_MIN_CLIENT_HEIGHT);
	return wm_frame_constrain_geometry(state,frame,geometry);
}

int wm_frame_resize_border(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*origin,
	uint32_t region,int64_t delta_x,int64_t delta_y
){
	wm_frame_geometry current,target;
	if(wm_frame_resize_geometry(
		state,frame,origin,region,delta_x,delta_y,&target
	)<0)return -1;
	current=wm_frame_current(frame);
	if(wm_frame_geometry_equal(&target,&current))return 0;
	if(wm_frame_apply_geometry(state,frame,&target)<0)return -1;
	frame->maximized=false;
	frame->snap=WM_FRAME_SNAP_NONE;
	wm_frame_capture_normal(frame);
	return 0;
}

int wm_frame_apply_geometry(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*geometry
){
	wm_frame_geometry old,target;
	bool moved;
	int saved;
	if(!state||!frame||!geometry){errno=EINVAL;return -1;}
	old=wm_frame_current(frame);
	target=*geometry;
	if(wm_frame_constrain_geometry(state,frame,&target)<0)return -1;
	moved=old.x!=target.x||old.y!=target.y;
	if(wm_resize_frame(state,frame,target.width,target.height)<0)return -1;
	if(moved&&wm_move_frame(state,frame,target.x,target.y)<0){
		saved=errno;
		(void)wm_resize_frame(state,frame,old.width,old.height);
		errno=saved;
		return -1;
	}
	return 0;
}

static int wm_frame_snap_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_snap snap,
	wm_frame_geometry*target
){
	uint32_t left_width,top_height;
	uint32_t workarea_top,workarea_bottom;
	uint64_t outer_height,top_outer,bottom_outer;
	if(!state||!frame||!target){errno=EINVAL;return -1;}
	if(snap<WM_FRAME_SNAP_LEFT||snap>WM_FRAME_SNAP_BOTTOM_RIGHT){
		errno=EINVAL;
		return -1;
	}
	if(wm_frame_workspace_geometry(state,target)<0)return -1;
	left_width=target->width/2U;
	wm_state_workarea(state,&workarea_top,&workarea_bottom);
	outer_height=(uint64_t)state->output_height-workarea_top-workarea_bottom;
	top_outer=outer_height/2U;
	bottom_outer=outer_height-top_outer;
	if(top_outer<WM_TITLEBAR_CLIENT_OFFSET||
		bottom_outer<WM_TITLEBAR_CLIENT_OFFSET){
		errno=ENOSPC;
		return -1;
	}
	top_height=(uint32_t)(top_outer-WM_TITLEBAR_CLIENT_OFFSET);
	switch(snap){
	case WM_FRAME_SNAP_LEFT:
		target->width=left_width;
		break;
	case WM_FRAME_SNAP_RIGHT:
		target->x=wm_coordinate_add(target->x,left_width);
		target->width-=left_width;
		break;
	case WM_FRAME_SNAP_TOP_LEFT:
		target->width=left_width;
		target->height=top_height;
		break;
	case WM_FRAME_SNAP_TOP_RIGHT:
		target->x=wm_coordinate_add(target->x,left_width);
		target->width-=left_width;
		target->height=top_height;
		break;
	case WM_FRAME_SNAP_BOTTOM_LEFT:
		target->y=wm_coordinate_add(
			(int64_t)workarea_top+(int64_t)top_outer,
			WM_TITLEBAR_CLIENT_OFFSET
		);
		target->width=left_width;
		target->height=(uint32_t)(bottom_outer-WM_TITLEBAR_CLIENT_OFFSET);
		break;
	case WM_FRAME_SNAP_BOTTOM_RIGHT:
		target->x=wm_coordinate_add(target->x,left_width);
		target->y=wm_coordinate_add(
			(int64_t)workarea_top+(int64_t)top_outer,
			WM_TITLEBAR_CLIENT_OFFSET
		);
		target->width-=left_width;
		target->height=(uint32_t)(bottom_outer-WM_TITLEBAR_CLIENT_OFFSET);
		break;
	default:
		errno=EINVAL;
		return -1;
	}
	return wm_frame_fit_outer_geometry(frame,target);
}

static int wm_frame_workarea_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_geometry*target
){
	if(!state||!frame||!target){errno=EINVAL;return -1;}
	*target=wm_frame_current(frame);
	if(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE)
		return wm_frame_constrain_geometry(state,frame,target);
	if(frame->snap!=WM_FRAME_SNAP_NONE)
		return wm_frame_snap_geometry(state,frame,frame->snap,target);
	if(wm_frame_workspace_geometry(state,target)<0)return -1;
	return wm_frame_fit_outer_geometry(frame,target);
}

typedef struct wm_workarea_frame_state{
	wm_frame*frame;
	wm_frame_geometry geometry;
	wm_frame_geometry normal;
	bool normal_valid;
	bool maximized;
	wm_frame_snap snap;
	bool chrome_pending;
}wm_workarea_frame_state;

static bool wm_drop_unfittable_placement(wm_state*state,wm_frame*frame){
	int saved;
	if(!frame||(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE))return false;
	frame->maximized=false;
	frame->snap=WM_FRAME_SNAP_NONE;
	if(frame->normal_valid&&state){
		saved=errno;
		(void)wm_frame_apply_geometry(state,frame,&frame->normal);
		errno=saved;
	}
	frame->chrome_pending=true;
	return true;
}

static int wm_reflow_snapped_frames(wm_state*state){
	wm_workarea_frame_state*frames=NULL;
	size_t count=0,applied=0;
	int saved;
	if(!state){errno=EINVAL;return -1;}
	if(state->frame_count){
		if(state->frame_count>SIZE_MAX/sizeof(*frames)){errno=EOVERFLOW;return -1;}
		frames=calloc(state->frame_count,sizeof(*frames));
		if(!frames)return -1;
		for(size_t index=0;index<state->frame_count;index++){
			wm_frame*frame=state->frames[index];
			if(!frame||!frame->alive||
				(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE))continue;
			frames[count++]=(wm_workarea_frame_state){
				.frame=frame,
				.geometry=wm_frame_current(frame),
				.normal=frame->normal,
				.normal_valid=frame->normal_valid,
				.maximized=frame->maximized,
				.snap=frame->snap,
				.chrome_pending=frame->chrome_pending,
			};
		}
	}
	for(applied=0;applied<count;applied++){
		wm_workarea_frame_state*snapshot=&frames[applied];
		wm_frame_geometry target;
		if(wm_frame_workarea_geometry(state,snapshot->frame,&target)<0){
			if(errno==ENOSPC&&wm_drop_unfittable_placement(state,snapshot->frame))continue;
			goto rollback;
		}
		if(wm_frame_apply_geometry(state,snapshot->frame,&target)<0){
			if(errno==ENOSPC&&wm_drop_unfittable_placement(state,snapshot->frame))continue;
			goto rollback;
		}
		if(!snapshot->frame->maximized&&snapshot->frame->snap==WM_FRAME_SNAP_NONE)
			wm_frame_capture_normal(snapshot->frame);
	}
	free(frames);
	return 0;
rollback:
	saved=errno;
	while(applied){
		wm_workarea_frame_state*snapshot=&frames[--applied];
		(void)wm_frame_apply_geometry(state,snapshot->frame,&snapshot->geometry);
		snapshot->frame->normal=snapshot->normal;
		snapshot->frame->normal_valid=snapshot->normal_valid;
		snapshot->frame->maximized=snapshot->maximized;
		snapshot->frame->snap=snapshot->snap;
		snapshot->frame->chrome_pending=snapshot->chrome_pending;
	}
	free(frames);
	errno=saved;
	return -1;
}

int wm_state_reflow_frames(wm_state*state){
	return wm_reflow_snapped_frames(state);
}

static int wm_state_update_workarea(
	wm_state*state,uint32_t top,uint32_t bottom,bool published,bool force
){
	wm_workarea_frame_state*frames=NULL;
	uint32_t effective_top=published?top:WM_DEFAULT_WORKAREA_TOP_INSET;
	uint32_t effective_bottom=published?bottom:WM_DEFAULT_WORKAREA_BOTTOM_INSET;
	uint32_t old_top,old_bottom;
	bool old_published;
	uint64_t reserved;
	size_t count=0,applied=0;
	int saved;
	if(!state){errno=EINVAL;return -1;}
	reserved=(uint64_t)effective_top+WM_TITLEBAR_CLIENT_OFFSET+effective_bottom;
	if(state->output_width<WM_MIN_CLIENT_WIDTH||
		(uint64_t)state->output_height<reserved+WM_MIN_CLIENT_HEIGHT){
		if(force){
			for(size_t index=0;index<state->frame_count;index++){
				wm_frame*frame=state->frames[index];
				if(frame&&frame->alive)(void)wm_drop_unfittable_placement(state,frame);
			}
			return 0;
		}
		errno=ENOSPC;
		return -1;
	}
	if(!force&&state->workarea_published==published&&state->workarea_top==top&&
		state->workarea_bottom==bottom)return 0;
	if(state->frame_count){
		if(state->frame_count>SIZE_MAX/sizeof(wm_workarea_frame_state)){
			errno=EOVERFLOW;
			return -1;
		}
		/* Workarea updates also constrain floating frames, so keep a full snapshot. */
		frames=calloc(state->frame_count,sizeof(*frames));
		if(!frames)return -1;
		for(size_t index=0;index<state->frame_count;index++){
			wm_frame*frame=state->frames[index];
			if(!frame||!frame->alive||(force&&frame->leaving))continue;
			frames[count++]=(wm_workarea_frame_state){
				.frame=frame,
				.geometry=wm_frame_current(frame),
				.normal=frame->normal,
				.normal_valid=frame->normal_valid,
				.maximized=frame->maximized,
				.snap=frame->snap,
				.chrome_pending=frame->chrome_pending,
			};
		}
		old_top=state->workarea_top;
		old_bottom=state->workarea_bottom;
		old_published=state->workarea_published;
		state->workarea_top=top;
		state->workarea_bottom=bottom;
		state->workarea_published=published;
		for(applied=0;applied<count;applied++){
			wm_frame_geometry target;
			wm_frame*frame=frames[applied].frame;
			if(wm_tablet_split_contains(state,frame->client_id))continue;
			if(wm_frame_workarea_geometry(state,frame,&target)<0){
				if(errno==ENOSPC&&wm_drop_unfittable_placement(state,frame))continue;
				goto rollback_frames;
			}
			if(wm_frame_apply_geometry(state,frame,&target)<0){
				if(errno==ENOSPC&&wm_drop_unfittable_placement(state,frame))continue;
				goto rollback_frames;
			}
			if(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE)
				wm_frame_capture_normal(frame);
		}
		if(state->tablet_split.active&&wm_tablet_split_apply(state)<0)goto rollback_frames;
		free(frames);
		return 0;
	rollback_frames:
		saved=errno;
		state->workarea_top=old_top;
		state->workarea_bottom=old_bottom;
		state->workarea_published=old_published;
		while(applied){
			wm_workarea_frame_state*snapshot=&frames[--applied];
			(void)wm_frame_apply_geometry(state,snapshot->frame,&snapshot->geometry);
			snapshot->frame->normal=snapshot->normal;
			snapshot->frame->normal_valid=snapshot->normal_valid;
			snapshot->frame->maximized=snapshot->maximized;
			snapshot->frame->snap=snapshot->snap;
			snapshot->frame->chrome_pending=snapshot->chrome_pending;
		}
		free(frames);
		errno=saved;
		return -1;
	}
	state->workarea_top=top;
	state->workarea_bottom=bottom;
	state->workarea_published=published;
	return 0;
}

int wm_state_set_workarea(wm_state*state,uint32_t top,uint32_t bottom){
	return wm_state_update_workarea(state,top,bottom,true,false);
}

int wm_state_reset_workarea(wm_state*state){
	return wm_state_update_workarea(state,0,0,false,false);
}

int wm_state_reflow_output(wm_state*state){
	return wm_state_update_workarea(
		state,state->workarea_top,state->workarea_bottom,
		state->workarea_published,true
	);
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
	wm_tablet_split_forget(state,frame->client_id);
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

int wm_frame_restore_placement(wm_state*state,wm_frame*frame){
	if(!state||!frame){errno=EINVAL;return -1;}
	wm_tablet_split_forget(state,frame->client_id);
	if(!frame->maximized&&frame->snap==WM_FRAME_SNAP_NONE)return 0;
	if(!frame->normal_valid){errno=EINVAL;return -1;}
	if(wm_frame_apply_geometry(state,frame,&frame->normal)<0)return -1;
	frame->maximized=false;
	frame->snap=WM_FRAME_SNAP_NONE;
	frame->chrome_pending=true;
	return 0;
}

int wm_frame_restore_or_minimize(wm_state*state,wm_frame*frame){
	bool was_visible;
	int saved;
	if(!state||!frame){errno=EINVAL;return -1;}
	if(frame->minimized){
		if(wm_frame_restore(state,frame)<0)return -1;
		if(wm_manager_activate(state,frame->client_id,true)<0){
			saved=errno;
			(void)wm_frame_set_visible(state,frame,false);
			frame->minimized=true;
			errno=saved;
			return -1;
		}
		return WM_RESTORE_RESULT_RESTORED;
	}
	if(frame->focused&&frame->visible){
		if(wm_frame_minimize(state,frame)<0)return -1;
		return WM_RESTORE_RESULT_MINIMIZED;
	}
	was_visible=frame->visible;
	if(!was_visible&&wm_frame_restore(state,frame)<0)return -1;
	if(wm_manager_activate(state,frame->client_id,true)<0){
		saved=errno;
		if(!was_visible)(void)wm_frame_set_visible(state,frame,false);
		errno=saved;
		return -1;
	}
	return WM_RESTORE_RESULT_RESTORED;
}

int wm_frame_toggle_maximize(wm_state*state,wm_frame*frame){
	wm_frame_geometry current,target;
	bool preserve_normal;
	if(!state||!frame){errno=EINVAL;return -1;}
	if(frame->minimized){errno=EBUSY;return -1;}
	if(state->mobile_layout&&state->tablet_layout){
		/* The largest a tablet's window gets is the whole screen, without its frame. */
		if(wm_manager_activate(state,frame->client_id,false)<0||
			wm_restack_frame(state,frame)<0)return -1;
		wm_tablet_split_forget(state,frame->client_id);
		frame->floating=false;
		state->frames_stale=true;
		return 0;
	}
	if(frame->maximized)return wm_frame_restore_placement(state,frame);
	wm_tablet_split_forget(state,frame->client_id);
	preserve_normal=frame->snap!=WM_FRAME_SNAP_NONE;
	if(preserve_normal&&!frame->normal_valid){errno=EINVAL;return -1;}
	current=wm_frame_current(frame);
	if(wm_frame_workspace_geometry(state,&target)<0||
		wm_frame_fit_outer_geometry(frame,&target)<0)return -1;
	if(wm_frame_apply_geometry(state,frame,&target)<0)return -1;
	if(!preserve_normal){
		frame->normal=current;
		frame->normal_valid=true;
	}
	frame->maximized=true;
	frame->snap=WM_FRAME_SNAP_NONE;
	frame->chrome_pending=true;
	return 0;
}

int wm_frame_toggle_snap(
	wm_state*state,wm_frame*frame,wm_frame_snap snap
){
	wm_frame_geometry current,target;
	bool preserve_normal;
	if(!state||!frame||
		(snap<WM_FRAME_SNAP_LEFT||snap>WM_FRAME_SNAP_BOTTOM_RIGHT)){
		errno=EINVAL;
		return -1;
	}
	if(frame->minimized){errno=EBUSY;return -1;}
	if(frame->snap==snap)return wm_frame_restore_placement(state,frame);
	wm_tablet_split_forget(state,frame->client_id);
	preserve_normal=frame->maximized||frame->snap!=WM_FRAME_SNAP_NONE;
	if(preserve_normal&&!frame->normal_valid){errno=EINVAL;return -1;}
	current=wm_frame_current(frame);
	if(wm_frame_snap_geometry(state,frame,snap,&target)<0)return -1;
	if(wm_frame_apply_geometry(state,frame,&target)<0)return -1;
	if(!preserve_normal){
		frame->normal=current;
		frame->normal_valid=true;
	}
	frame->maximized=false;
	frame->snap=snap;
	frame->chrome_pending=true;
	return 0;
}

int wm_frame_snap_at_edge(
	wm_state*state,wm_frame*frame,int64_t pointer_x,int64_t pointer_y
){
	uint64_t x,y;
	bool left,right,top,bottom;
	int r;
	if(!state||!frame){errno=EINVAL;return -1;}
	if(!wm_state_allows_frames(state))return 0;
	if(pointer_x<0||pointer_y<0||
		(uint64_t)pointer_x>=state->output_width||
		(uint64_t)pointer_y>=state->output_height)return 0;
	x=(uint64_t)pointer_x;
	y=(uint64_t)pointer_y;
	left=x<WM_EDGE_SNAP_THRESHOLD;
	right=(uint64_t)state->output_width-x<=WM_EDGE_SNAP_THRESHOLD;
	top=y<WM_EDGE_SNAP_THRESHOLD;
	bottom=(uint64_t)state->output_height-y<=WM_EDGE_SNAP_THRESHOLD;
	if(top&&left)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_LEFT);
	else if(top&&right)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_TOP_RIGHT);
	else if(bottom&&left)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_LEFT);
	else if(bottom&&right)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_BOTTOM_RIGHT);
	else if(top)
		r=wm_frame_toggle_maximize(state,frame);
	else if(left)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_LEFT);
	else if(right)
		r=wm_frame_toggle_snap(state,frame,WM_FRAME_SNAP_RIGHT);
	else return 0;
	return r<0?-1:1;
}
