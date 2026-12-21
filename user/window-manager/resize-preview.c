/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<time.h>

#define WM_RESIZE_PREVIEW_RETRY_MIN_MS 8U
#define WM_RESIZE_PREVIEW_RETRY_MAX_MS 256U

static uint64_t wm_preview_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000L);
}

typedef struct wm_preview_rect{
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
}wm_preview_rect;

bool wm_resize_preview_present_deferred(int error){
	return error==EINPROGRESS||error==EAGAIN||error==EBUSY;
}

static int64_t wm_preview_add(int64_t value,uint64_t amount){
	if(amount>(uint64_t)INT64_MAX)return INT64_MAX;
	if(value>INT64_MAX-(int64_t)amount)return INT64_MAX;
	return value+(int64_t)amount;
}

static int64_t wm_preview_subtract(int64_t value,uint64_t amount){
	if(amount>(uint64_t)INT64_MAX)return INT64_MIN;
	if(value<INT64_MIN+(int64_t)amount)return INT64_MIN;
	return value-(int64_t)amount;
}

static int wm_preview_rect_from_geometry(
	const wm_frame_geometry*geometry,uint32_t border,wm_preview_rect*rect
){
	uint64_t width,height;
	if(!geometry||!rect){errno=EINVAL;return -1;}
	width=(uint64_t)geometry->width+(uint64_t)border*2U;
	height=(uint64_t)WM_TITLEBAR_CLIENT_OFFSET+geometry->height+
		(uint64_t)border*2U;
	if(!width||!height){errno=EINVAL;return -1;}
	rect->left=geometry->x;
	rect->top=wm_preview_subtract(
		geometry->y,WM_TITLEBAR_CLIENT_OFFSET
	);
	rect->right=wm_preview_add(rect->left,width);
	rect->bottom=wm_preview_add(rect->top,height);
	return 0;
}

static bool wm_preview_rect_equal(
	const wm_preview_rect*left,const wm_preview_rect*right
){
	return left->left==right->left&&left->top==right->top&&
		left->right==right->right&&left->bottom==right->bottom;
}

static bool wm_preview_clip_rect(
	const wm_state*state,const wm_preview_rect*source,gui_rect*result
){
	int64_t left,top,right,bottom;
	if(!state||!source||!result)return false;
	left=MAX(source->left,0);
	top=MAX(source->top,0);
	right=MIN(source->right,(int64_t)state->output_width);
	bottom=MIN(source->bottom,(int64_t)state->output_height);
	if(right<=left||bottom<=top)return false;
	*result=(gui_rect){
		.x=(int32_t)left,
		.y=(int32_t)top,
		.width=(uint32_t)(right-left),
		.height=(uint32_t)(bottom-top),
	};
	return true;
}

static int wm_preview_pixels(
	wm_state*state,uint32_t**pixels,size_t*stride
){
	gui_window_client*client;
	const gui_window_info*info;
	size_t rows;
	if(!state||!state->resize_preview_window||!pixels||!stride){
		errno=EINVAL;
		return -1;
	}
	client=aux_lv_window_client(state->resize_preview_window);
	if(!client||!client->mapping||client->mapping_stale){
		errno=client&&client->mapping_stale?EAGAIN:EPROTO;
		return -1;
	}
	/*
	 * Manager/configure events invalidate the latest queried metadata even
	 * when they retain the mapped buffer.  Validate the metadata captured by
	 * map(), which describes the storage that pixels actually addresses.
	 */
	info=&client->mapped_info;
	if(info->format!=WINDOW_FORMAT_BGRA8888||
		info->width<state->output_width||info->height<state->output_height||
		info->stride%sizeof(uint32_t)||
		info->stride/sizeof(uint32_t)<state->output_width){
		errno=EPROTO;
		return -1;
	}
	*stride=(size_t)info->stride/sizeof(uint32_t);
	if(state->output_height>SIZE_MAX/(*stride)){
		errno=EOVERFLOW;
		return -1;
	}
	rows=(size_t)state->output_height*(*stride);
	if(rows>gui_window_client_mapping_size(client)/sizeof(uint32_t)){
		errno=EPROTO;
		return -1;
	}
	*pixels=client->mapping;
	return 0;
}

static void wm_preview_fill(
	wm_state*state,uint32_t*pixels,size_t stride,
	int64_t x,int64_t y,uint64_t width,uint64_t height,uint32_t color
){
	int64_t left=MAX(x,0),top=MAX(y,0);
	int64_t right=MIN(wm_preview_add(x,width),(int64_t)state->output_width);
	int64_t bottom=MIN(wm_preview_add(y,height),(int64_t)state->output_height);
	if(right<=left||bottom<=top)return;
	for(int64_t row=top;row<bottom;row++)
		for(int64_t column=left;column<right;column++)
			pixels[(size_t)row*stride+(size_t)column]=color;
}

static void wm_preview_draw_rect(
	wm_state*state,uint32_t*pixels,size_t stride,
	const wm_preview_rect*rect,uint32_t color
){
	uint64_t width=(uint64_t)(rect->right-rect->left);
	uint64_t height=(uint64_t)(rect->bottom-rect->top);
	uint64_t line=MIN((uint64_t)WM_RESIZE_PREVIEW_LINE_WIDTH,MIN(width,height));
	wm_preview_fill(state,pixels,stride,rect->left,rect->top,width,line,color);
	wm_preview_fill(
		state,pixels,stride,rect->left,
		wm_preview_subtract(rect->bottom,line),width,line,color
	);
	wm_preview_fill(state,pixels,stride,rect->left,rect->top,line,height,color);
	wm_preview_fill(
		state,pixels,stride,wm_preview_subtract(rect->right,line),
		rect->top,line,height,color
	);
}

static int wm_preview_present(
	wm_state*state,const wm_preview_rect*old_rect,
	const wm_preview_rect*new_rect
){
	gui_window_client*client=aux_lv_window_client(state->resize_preview_window);
	wm_preview_rect dirty=*new_rect;
	gui_rect clipped;
	uint64_t frame;
	if(old_rect){
		dirty.left=MIN(dirty.left,old_rect->left);
		dirty.top=MIN(dirty.top,old_rect->top);
		dirty.right=MAX(dirty.right,old_rect->right);
		dirty.bottom=MAX(dirty.bottom,old_rect->bottom);
	}
	if(!wm_preview_clip_rect(state,&dirty,&clipped))return 0;
	if(gui_window_client_damage(client,&clipped,++state->cookie)<0){
		if(!wm_resize_preview_present_deferred(errno))return -1;
		state->resize_preview_pending_present=true;
		if(errno==EBUSY||errno==EAGAIN){
			uint32_t backoff=state->resize_preview_retry_backoff_ms;
			if(!backoff)backoff=WM_RESIZE_PREVIEW_RETRY_MIN_MS;
			state->resize_preview_retry_ms=wm_preview_now_ms()+backoff;
			if(backoff<WM_RESIZE_PREVIEW_RETRY_MAX_MS){
				backoff*=2U;
				if(backoff>WM_RESIZE_PREVIEW_RETRY_MAX_MS)
					backoff=WM_RESIZE_PREVIEW_RETRY_MAX_MS;
			}
			state->resize_preview_retry_backoff_ms=backoff;
		}
		return 0;
	}
	if(gui_window_client_present(client,false,++state->cookie,&frame)<0){
		if(!wm_resize_preview_present_deferred(errno))return -1;
		state->resize_preview_pending_present=errno==EAGAIN||errno==EBUSY;
		if(state->resize_preview_pending_present){
			uint32_t backoff=state->resize_preview_retry_backoff_ms;
			if(!backoff)backoff=WM_RESIZE_PREVIEW_RETRY_MIN_MS;
			state->resize_preview_retry_ms=wm_preview_now_ms()+backoff;
			if(backoff<WM_RESIZE_PREVIEW_RETRY_MAX_MS){
				backoff*=2U;
				if(backoff>WM_RESIZE_PREVIEW_RETRY_MAX_MS)
					backoff=WM_RESIZE_PREVIEW_RETRY_MAX_MS;
			}
			state->resize_preview_retry_backoff_ms=backoff;
		}
		return 0;
	}
	state->resize_preview_pending_present=false;
	state->resize_preview_retry_ms=0;
	state->resize_preview_retry_backoff_ms=0;
	return 0;
}

int wm_resize_preview_open(wm_state*state){
	struct aux_lv_window_create options;
	if(!state||!state->output_width||!state->output_height){
		errno=EINVAL;
		return -1;
	}
	if(state->resize_preview_window)return 0;
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=0,
		.y=0,
		.width=state->output_width,
		.height=state->output_height,
		.dpi=state->prefs.dpi,
		.title=WM_RESIZE_PREVIEW_TITLE,
		.disable_keypad=true,
		.disable_cursor=true,
		.no_input=true,
		.no_keyboard_focus=true,
		.start_hidden=true,
		.transparent=true,
	};
	state->resize_preview_window=aux_lv_window_create(&options);
	if(!state->resize_preview_window)return -1;
	if(wm_effective_mode(state)==SHELL_PREFS_MODE_EINK){
		(void)aux_lv_window_set_eink_policy(state->resize_preview_window,true);
		aux_lv_window_set_disable_animations(state->resize_preview_window,true);
		aux_lv_window_set_present_interval(state->resize_preview_window,1000U);
	}
	state->resize_preview_id=aux_lv_window_id(state->resize_preview_window);
	{
		/*
		 * The outline is painted straight into the mapping. Leave the LVGL
		 * screen transparent so a stray refresh cannot flood the whole
		 * output with the toolkit's default background.
		 */
		lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(
			state->resize_preview_window
		);
		if(screen){
			lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
			lv_obj_set_style_border_width(screen,0,0);
			lv_obj_set_style_pad_all(screen,0,0);
		}
	}
	aux_lv_window_set_refresh(state->resize_preview_window,false);
	return 0;
}

static int wm_resize_preview_retry_show(wm_state*state){
	wm_preview_rect old_rect,new_rect;
	uint32_t*pixels;
	size_t stride;
	gui_window_client*client;
	bool have_old=state->resize_preview_visible;
	if(wm_preview_rect_from_geometry(
		&state->resize_preview_pending_geometry,
		state->resize_preview_pending_border_width,&new_rect
	)<0)return -1;
	if(have_old&&wm_preview_rect_from_geometry(
		&state->resize_preview_geometry,
		state->resize_preview_border_width,&old_rect
	)<0)return -1;
	if(wm_preview_pixels(state,&pixels,&stride)<0)return -1;
	if(have_old)wm_preview_draw_rect(state,pixels,stride,&old_rect,0);
	wm_preview_draw_rect(state,pixels,stride,&new_rect,WM_BORDER_FOCUSED_ARGB);
	if(wm_preview_present(state,have_old?&old_rect:NULL,&new_rect)<0)return -1;
	if(state->resize_preview_pending_present)return 0;
	client=aux_lv_window_client(state->resize_preview_window);
	if(!have_old){
		if(gui_window_client_restack(
			client,WINDOW_RESTACK_RAISE,++state->cookie
		)<0||gui_window_client_set_visible(
			client,true,++state->cookie
		)<0)return -1;
	}
	state->resize_preview_geometry=state->resize_preview_pending_geometry;
	state->resize_preview_border_width=state->resize_preview_pending_border_width;
	state->resize_preview_visible=true;
	state->resize_preview_pending_hide=false;
	return 0;
}

int wm_resize_preview_retry(wm_state*state){
	wm_preview_rect rect;
	uint32_t*pixels;
	size_t stride;
	gui_window_client*client;
	if(!state||!state->resize_preview_window||
		!state->resize_preview_pending_present)return 0;
	if(state->resize_preview_retry_ms&&
		wm_preview_now_ms()<state->resize_preview_retry_ms)return 0;
	if(state->resize_preview_pending_hide){
		if(wm_preview_rect_from_geometry(
			&state->resize_preview_geometry,
			state->resize_preview_border_width,&rect
		)<0)return -1;
		if(wm_preview_pixels(state,&pixels,&stride)<0)return -1;
		wm_preview_draw_rect(state,pixels,stride,&rect,0);
		if(wm_preview_present(state,NULL,&rect)<0)return -1;
		if(state->resize_preview_pending_present)return 0;
		client=aux_lv_window_client(state->resize_preview_window);
		if(gui_window_client_set_visible(client,false,++state->cookie)<0)return -1;
		state->resize_preview_visible=false;
		state->resize_preview_pending_hide=false;
		state->resize_preview_retry_ms=0;
		state->resize_preview_retry_backoff_ms=0;
		return 0;
	}
	return wm_resize_preview_retry_show(state);
}

void wm_resize_preview_close(wm_state*state){
	if(!state||!state->resize_preview_window)return;
	aux_lv_window_destroy(state->resize_preview_window);
	state->resize_preview_window=NULL;
	state->resize_preview_id=0;
	state->resize_preview_visible=false;
	state->resize_preview_pending_present=false;
	state->resize_preview_pending_hide=false;
	state->resize_preview_retry_ms=0;
	state->resize_preview_retry_backoff_ms=0;
}

int wm_resize_preview_show(
	wm_state*state,const wm_frame*frame,const wm_frame_geometry*geometry
){
	wm_preview_rect old_rect,new_rect;
	uint32_t*pixels;
	size_t stride;
	gui_window_client*client;
	bool have_old;
	if(!state||!frame||!geometry){errno=EINVAL;return -1;}
	if(!state->resize_preview_window)return 0;
	state->resize_preview_pending_hide=false;
	state->resize_preview_pending_geometry=*geometry;
	state->resize_preview_pending_border_width=frame->client_border_width;
	if(state->resize_preview_pending_present)
		return wm_resize_preview_retry(state);
	if(wm_preview_rect_from_geometry(
		geometry,frame->client_border_width,&new_rect
	)<0)return -1;
	have_old=state->resize_preview_visible;
	if(have_old){
		if(wm_preview_rect_from_geometry(
			&state->resize_preview_geometry,
			state->resize_preview_border_width,&old_rect
		)<0)return -1;
		if(!state->resize_preview_pending_present&&
			wm_preview_rect_equal(&old_rect,&new_rect))return 0;
	}
	if(wm_preview_pixels(state,&pixels,&stride)<0)return -1;
	if(have_old)wm_preview_draw_rect(state,pixels,stride,&old_rect,0);
	wm_preview_draw_rect(
		state,pixels,stride,&new_rect,WM_BORDER_FOCUSED_ARGB
	);
	if(wm_preview_present(state,have_old?&old_rect:NULL,&new_rect)<0)return -1;
	if(state->resize_preview_pending_present)return 0;
	client=aux_lv_window_client(state->resize_preview_window);
	if(!have_old){
		if(gui_window_client_restack(
			client,WINDOW_RESTACK_RAISE,++state->cookie
		)<0||gui_window_client_set_visible(
			client,true,++state->cookie
		)<0)return -1;
	}
	state->resize_preview_geometry=*geometry;
	state->resize_preview_border_width=frame->client_border_width;
	state->resize_preview_visible=true;
	return 0;
}

void wm_resize_preview_hide(wm_state*state){
	wm_preview_rect rect;
	uint32_t*pixels;
	size_t stride;
	if(!state||!state->resize_preview_window||
		!state->resize_preview_visible)return;
	state->resize_preview_pending_hide=true;
	if(wm_preview_rect_from_geometry(
		&state->resize_preview_geometry,
		state->resize_preview_border_width,&rect
	)==0&&wm_preview_pixels(state,&pixels,&stride)==0){
		wm_preview_draw_rect(state,pixels,stride,&rect,0);
		(void)wm_preview_present(state,NULL,&rect);
	}
	if(!state->resize_preview_pending_present){
		gui_window_client*client=aux_lv_window_client(state->resize_preview_window);
		(void)gui_window_client_set_visible(client,false,++state->cookie);
		state->resize_preview_visible=false;
		state->resize_preview_pending_hide=false;
	}
}
