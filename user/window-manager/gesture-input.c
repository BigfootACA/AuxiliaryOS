/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<aux-log.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<string.h>
#include<stdlib.h>

enum{
	WM_GESTURE_NOTICE_BEGIN,
	WM_GESTURE_NOTICE_UPDATE,
	WM_GESTURE_NOTICE_END,
	WM_GESTURE_NOTICE_RESET,
};

wm_gesture_state*wm_gesture_state_get(wm_state*state,bool create){
	if(!state)return NULL;
	if(!state->gesture&&create)
		state->gesture=calloc(1,sizeof(*state->gesture));
	return state->gesture;
}

wm_gesture_extra*wm_gesture_extra_get(wm_state*state,bool create){
	if(!state)return NULL;
	if(!state->gesture_extra&&create)
		state->gesture_extra=calloc(1,sizeof(*state->gesture_extra));
	return state->gesture_extra;
}

static void wm_gesture_clear_chooser(wm_gesture_extra*extra){
	if(!extra)return;
	extra->layout_pending=0;
	extra->layout_pending_ids[0]=extra->layout_pending_ids[1]=0;
	extra->layout_source_id=0;
	extra->layout_selected_id=0;
	extra->layout_edge=0;
	extra->layout_target_count=0;
	memzero(extra->layout_targets,sizeof(extra->layout_targets));
}

static int wm_gesture_open_chooser(
	wm_state*state,uint32_t mode,uint32_t source,uint32_t edge,
	const uint32_t*targets,size_t count
){
	wm_gesture_extra*extra=wm_gesture_extra_get(state,true);
	if(!extra||!targets||!count||count>WM_LAYOUT_TARGET_MAX){errno=EINVAL;return -1;}
	extra->layout_pending=mode;
	extra->layout_source_id=source;
	extra->layout_selected_id=0;
	extra->layout_edge=edge;
	extra->layout_target_count=count;
	memcpy(extra->layout_targets,targets,count*sizeof(targets[0]));
	wm_navigation_publish_edge(state,
		mode==WM_LAYOUT_MODE_SPLIT?WM_NAV_ACTION_LAYOUT_SPLIT:
		mode==WM_LAYOUT_MODE_FLOAT?WM_NAV_ACTION_LAYOUT_FLOAT:WM_NAV_ACTION_LAYOUT_QUICK,
		source,edge);
	state->changes|=WM_CHANGE_LAUNCHER;
	return 0;
}

static bool wm_gesture_chooser_target(
	const wm_gesture_extra*extra,uint32_t source,uint32_t target
){
	if(!extra||!target||extra->layout_source_id!=source)return false;
	for(size_t index=0;index<extra->layout_target_count;index++)
		if(extra->layout_targets[index]==target)return true;
	return false;
}

static int wm_gesture_reveal_chooser_targets(
	wm_state*state,const wm_gesture_extra*extra,uint32_t mode,uint32_t target_id
){
	gui_window_manager_window source,target;
	uint32_t required;
	if(!state||!extra||!extra->layout_source_id||!target_id){errno=EINVAL;return -1;}
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,extra->layout_source_id,0,&source
	)<0)return -1;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,target_id,0,&target
	)<0)return -1;
	if(source.id==target.id||source.desktop_id!=target.desktop_id||
		(source.flags&WINDOW_STATE_MANAGER)||(target.flags&WINDOW_STATE_MANAGER)||
		source.id==state->shell_window_id||target.id==state->shell_window_id||
		wm_is_shell_chrome(&source)||wm_is_shell_chrome(&target)){
		errno=ESTALE;return -1;
	}
	required=mode==WM_LAYOUT_MODE_SPLIT?
		WINDOW_WINDOW_CAPABILITY_SPLIT:WINDOW_WINDOW_CAPABILITY_FLOAT;
	if(mode!=WM_LAYOUT_MODE_QUICK&&
		(source.width<160U||source.height<160U||target.width<160U||
		target.height<160U||!(source.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
		!(target.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
		!(source.capabilities&required)||!(target.capabilities&required))){
		errno=ESTALE;return -1;
	}
	/* Task cards are shown after ShowDesktop hid their clients. Restore both
	 * selected apps and put the source back under WM focus before placement. */
	if(wm_manager_set_visible(state,source.id,true)<0||
		wm_manager_set_visible(state,target.id,true)<0||
		wm_manager_activate(state,source.id,false)<0)return -1;
	return 0;
}

int wm_gesture_choose_layout(
	wm_state*state,uint32_t mode,uint32_t source_id,uint32_t target_id
){
	wm_gesture_extra*extra;
	if(!state||!source_id){errno=EINVAL;return -1;}
	extra=wm_gesture_extra_get(state,false);
	/* The shell puts the choice away, or offers it by itself. */
	if(!target_id&&extra&&extra->layout_pending==mode&&extra->layout_source_id==source_id){
		wm_gesture_clear_chooser(extra);
		state->changes|=WM_CHANGE_LAUNCHER;
		return 0;
	}
	if(!extra||extra->layout_pending!=mode||
		!wm_gesture_chooser_target(extra,source_id,target_id)){
		errno=ESTALE;return -1;
	}
	/* The choice was offered before the kiosk began, and would show what it hides. */
	if(state->kiosk.active){
		wm_gesture_clear_chooser(extra);
		errno=EPERM;return -1;
	}
	/* A tablet has a split of its own, with frames and a divider. */
	if(mode==WM_LAYOUT_MODE_SPLIT&&wm_tablet_unframed(state)){
		bool right=extra->layout_edge==WINDOW_GESTURE_EDGE_RIGHT;
		if(wm_tablet_split_open(
			state,right?target_id:source_id,right?source_id:target_id,source_id,0
		)<0)return -1;
		wm_gesture_clear_chooser(extra);
		wm_navigation_publish(state,WM_NAV_ACTION_LAYOUT,source_id);
		return 1;
	}
	if(wm_gesture_reveal_chooser_targets(state,extra,mode,target_id)<0)return -1;
	extra->layout_selected_id=target_id;
	if(mode==WM_LAYOUT_MODE_QUICK){
		if(wm_manager_activate(state,target_id,false)<0)return -1;
		wm_gesture_clear_chooser(extra);
		wm_navigation_publish(state,WM_NAV_ACTION_LAYOUT_QUICK,source_id);
		state->changes|=WM_CHANGE_WINDOWS;
		return 1;
	}
	{
		int applied=mode==WM_LAYOUT_MODE_SPLIT?
			wm_gesture_split_windows(state):wm_gesture_float_window(state);
		if(applied>0)wm_navigation_publish(state,WM_NAV_ACTION_LAYOUT,source_id);
		return applied;
	}
}

static int wm_gesture_back(
	wm_state*state,const struct window_event*event,const wm_gesture_result*result
);

/* A gesture is a best-effort transaction; races cancel it, not the WM. */
static bool wm_gesture_recoverable_error(int error){
	switch(error){
	case EALREADY:
	case ESTALE:
	case EAGAIN:
	case EPERM:
	case EOVERFLOW:
	case ENODEV:
	case EPIPE:
	case ENOTSUP:
	case ENOENT:
		return true;
	default:return false;
	}
}

static int wm_gesture_send_back_cancel(
	wm_state*state,wm_gesture_extra*extra
){
	int error;
	if(!state||!extra||!extra->back_wait_gesture||
		!extra->back_wait_revision||!extra->back_wait_edge||
		!state->manager.manager_claimed)return 0;
	if(gui_window_client_manager_back(
		&state->manager,extra->back_wait_window?:extra->back_id,
		extra->back_wait_gesture,extra->back_wait_revision,
		WINDOW_GESTURE_ACTION_BACK_CANCEL,0,extra->back_wait_edge
	)<0){
		error=errno;
		if(!wm_gesture_recoverable_error(error))return -1;
	}
	return 0;
}

static void wm_gesture_clear_back(wm_gesture_extra*extra){
	if(!extra)return;
	extra->back_waiting=false;
	extra->back_wait_gesture=0;
	extra->back_wait_revision=0;
	extra->back_wait_edge=0;
	extra->back_wait_window=0;
}

bool wm_gesture_navigation_blocked(wm_state*state){
	gui_window_manager_status status;
	gui_window_manager_window window;
	if(!state)return true;
	if(state->locked||state->output_locked||state->modal_id)return true;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return true;
	for(uint32_t index=0;index<status.window_count;index++){
		if(gui_window_client_manager_window(
			&state->manager,0,index,0,status.generation,&window
		)<0){
			if(errno==EAGAIN)continue;
			continue;
		}
		if(wm_window_holds_screen(state,&window))return true;
	}
	return false;
}

static int wm_gesture_race(wm_state*state){
	if(wm_gesture_recoverable_error(errno)){
		wm_gesture_abort(state);
		return 0;
	}
	return -1;
}

void wm_navigation_sync_window(
	wm_state*state,const gui_window_manager_window*window
){
	bool changed;
	bool keep_quick;
	if(!state)return;
	changed=window&&(
		state->navigation_immersive!=window->navigation_immersive||
		state->navigation_handle_visible!=window->navigation_handle_visible||
		state->navigation_back_handler!=window->navigation_back_handler);
	if(!changed)return;
	keep_quick=state->navigation_action==WM_NAV_ACTION_QUICK&&
		state->navigation_window==window->id;
	state->navigation_immersive=window->navigation_immersive;
	state->navigation_handle_visible=window->navigation_handle_visible;
	state->navigation_back_handler=window->navigation_back_handler;
	/* A state revision is not a new one-shot command. */
	if(!keep_quick){
		state->navigation_action=WM_NAV_ACTION_NONE;
		state->navigation_window=0;
	}
	state->navigation_edge=0;
	state->navigation_revision++;
	if(!state->navigation_revision)state->navigation_revision++;
}

void wm_gesture_back_timeout(wm_state*state){
	wm_gesture_extra*extra;
	if(!state)return;
	extra=wm_gesture_extra_get(state,false);
	if(!extra||!extra->back_waiting)return;
	if(wm_now_ms()<extra->back_wait_deadline_ms)return;
	wm_gesture_abort(state);
}

static int wm_gesture_select_window_config(
	wm_state*state,wm_gesture_state*gesture,uint32_t window_id
){
	wm_gesture_config config;
	gui_window_manager_window window;
	bool immersive,fullscreen;
	shell_prefs_nav target_nav;
	if(!state||!gesture||gesture->active)return 0;
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO)return 0;
	if(gui_window_client_manager_window(
		&state->manager,WINDOW_QUERY_BY_ID,0,window_id,0,&window
	)<0)return errno==ENOENT?0:-1;
	wm_navigation_sync_window(state,&window);
	fullscreen=state->mobile_layout&&wm_window_is_fullscreen(state,window.id,window.birth);
	immersive=window.navigation_immersive||fullscreen;
	target_nav=fullscreen?SHELL_PREFS_NAV_GESTURES:
		(state->fullscreen_nav_override?state->prefs.nav:gesture->config.nav);
	if(gesture->config.immersive==immersive&&gesture->config.nav==target_nav){
		if(!fullscreen)state->fullscreen_nav_override=false;
		return 0;
	}
	config=gesture->config;
	config.immersive=immersive;
	config.nav=target_nav;
	state->fullscreen_nav_override=fullscreen&&state->prefs.nav!=SHELL_PREFS_NAV_GESTURES;
	return wm_gesture_set_config(gesture,&config);
}

void wm_gesture_abort(wm_state*state){
	wm_gesture_extra*extra;
	if(!state)return;
	extra=wm_gesture_extra_get(state,false);
	if(extra&&state->manager.manager_claimed&&extra->back_wait_gesture&&
		extra->back_wait_revision&&extra->back_wait_edge&&
		(extra->back_wait_window||extra->back_id))
		(void)gui_window_client_manager_back(
			&state->manager,extra->back_wait_window?:extra->back_id,
			extra->back_wait_gesture,extra->back_wait_revision,
			WINDOW_GESTURE_ACTION_BACK_CANCEL,0,extra->back_wait_edge
		);
	if(extra&&extra->back_opacity_valid&&extra->back_id){
		if(wm_manager_set_opacity(
			state,extra->back_id,extra->back_opacity
		)<0&&errno!=ENOENT)
			aux_log(AUX_LOG_WARN,"window-manager","restore Back preview: %s",strerror(errno));
		extra->back_opacity_valid=false;
		extra->back_id=0;
	}
	state->gesture_touches_cancelled=false;
	wm_gesture_clear_back(extra);
	if(state->gesture)wm_gesture_reset(state->gesture);
}

int wm_gesture_apply_config(wm_state*state){
	wm_gesture_config config;
	wm_gesture_state*gesture;
	if(!state){errno=EINVAL;return -1;}
	gesture=wm_gesture_state_get(state,true);
	if(!gesture){errno=ENOMEM;return -1;}
	wm_gesture_config_default(&config,state->output_width,state->output_height,state->prefs.dpi);
	config.nav=state->prefs.nav;
	config.edge_width_dp=state->prefs.gesture_edge_width_dp;
	config.sensitivity=(enum wm_gesture_sensitivity)state->prefs.gesture_sensitivity;
	config.immersive=state->prefs.gesture_immersive;
	config.handle_visible=state->prefs.gesture_handle_visible;
	return wm_gesture_set_config(gesture,&config);
}

int wm_gesture_apply_regions(wm_state*state){
	wm_gesture_rect regions[4];
	uint32_t edge,bottom,top;
	if(!state){errno=EINVAL;return -1;}
	if(!state->mobile_layout||(state->prefs.nav!=SHELL_PREFS_NAV_GESTURES&&
		!state->fullscreen_count))
		return gui_window_client_manager_gesture_regions(&state->manager,NULL,0,false);
	/* A one-pixel output cannot contain both a navigation band and a
	 * non-empty side/content band; disable the candidate regions cleanly. */
	if(!state->output_width||state->output_height<2U)
		return gui_window_client_manager_gesture_regions(&state->manager,NULL,0,false);
	edge=shell_prefs_scale(state->prefs.gesture_edge_width_dp,state->prefs.dpi);
	bottom=shell_prefs_scale(24,state->prefs.dpi);
	top=shell_prefs_scale(24,state->prefs.dpi);
	if(edge>state->output_width)edge=state->output_width;
	if(bottom>=state->output_height)bottom=state->output_height-1U;
	if(top>=state->output_height)top=state->output_height-1U;
	/* A kiosk has nowhere to go but back: the other edges are its application's. */
	if(state->kiosk.active&&state->prefs.nav!=SHELL_PREFS_NAV_GESTURES)
		return gui_window_client_manager_gesture_regions(&state->manager,NULL,0,false);
	if(state->prefs.nav!=SHELL_PREFS_NAV_GESTURES){
		/* Fullscreen apps in buttons mode still allow top/bottom edge reveal. */
		regions[0]=(wm_gesture_rect){.x=0,.y=(int64_t)(state->output_height-bottom),
			.width=state->output_width,.height=bottom};
		regions[1]=(wm_gesture_rect){.x=0,.y=0,.width=state->output_width,
			.height=top};
		return gui_window_client_manager_gesture_regions(
			&state->manager,regions,2,false
		);
	}
	regions[0]=(wm_gesture_rect){.x=0,.y=(int64_t)(state->output_height-bottom),
		.width=state->output_width,.height=bottom};
	regions[1]=(wm_gesture_rect){.x=0,.y=0,.width=edge,
		.height=state->output_height-bottom};
	regions[2]=(wm_gesture_rect){.x=(int64_t)(state->output_width-edge),.y=0,
		.width=edge,.height=state->output_height-bottom};
	regions[3]=(wm_gesture_rect){.x=0,.y=0,.width=state->output_width,
		.height=top};
	return state->kiosk.active?gui_window_client_manager_gesture_regions(
		&state->manager,&regions[1],2,false
	):gui_window_client_manager_gesture_regions(
		&state->manager,regions,4,false
	);
}

static bool wm_gesture_window_eligible(
	wm_state*state,const gui_window_manager_window*window,uint32_t desktop
);

int wm_gesture_update_exclusions(wm_state*state,uint32_t window_id){
	gui_window_manager_window window;
	wm_gesture_rect regions[WM_GESTURE_EXCLUSION_MAX];
	window_gesture_exclusion app_regions[WM_GESTURE_EXCLUSION_MAX];
	wm_gesture_state*gesture;
	uint64_t epoch=0,revision=0;
	size_t count=0;
	if(!state){errno=EINVAL;return -1;}
	gesture=wm_gesture_state_get(state,true);
	if(!gesture){errno=ENOMEM;return -1;}
	if(window_id&&window_id!=WINDOW_UAPI_ID_AUTO){
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,window_id,0,&window
		)<0){
			if(errno!=ENOENT)return -1;
		}else {
			size_t app_count=ARRAY_SIZE(app_regions);
			if(gui_window_client_manager_gesture_exclusion(
				&state->manager,WINDOW_QUERY_BY_ID,0,window_id,window.generation,
				app_regions,&app_count,&epoch,&revision
			)<0)return -1;
			for(size_t index=0;index<app_count;index++){
			const window_gesture_exclusion*rect=&app_regions[index];
			int64_t left,top,right,bottom;
			if(rect->x<0||rect->y<0||!rect->width||!rect->height||
				rect->width>UINT32_MAX||rect->height>UINT32_MAX||
				window.x>INT64_MAX-rect->x||window.y>INT64_MAX-rect->y)continue;
				left=window.x+(int64_t)window.border_width+rect->x;
				top=window.y+(int64_t)window.border_width+rect->y;
			if(left<-(int64_t)rect->width||top<-(int64_t)rect->height||
				left>=(int64_t)state->output_width||top>=(int64_t)state->output_height)continue;
			right=left+(int64_t)rect->width;
			bottom=top+(int64_t)rect->height;
			if(left<0)left=0;
			if(top<0)top=0;
			if(right>(int64_t)state->output_width)right=state->output_width;
			if(bottom>(int64_t)state->output_height)bottom=state->output_height;
			if(right<=left||bottom<=top)continue;
			/* Keep the kernel-owned side escape band available for Back. */
			{
				int64_t reserve=(int64_t)shell_prefs_scale(
					state->prefs.gesture_edge_width_dp,state->prefs.dpi
				);
				if(left<reserve&&right>0)left=reserve;
				if(right>(int64_t)state->output_width-reserve&&left<(int64_t)state->output_width)
					right=(int64_t)state->output_width-reserve;
			}
			if(right<=left||bottom<=top)continue;
			regions[count++]=(wm_gesture_rect){
				.x=left,.y=top,.width=(uint64_t)(right-left),.height=(uint64_t)(bottom-top),
			};
			}
		}
	}
	gesture->exclusion_window_id=window_id;
	return wm_gesture_set_exclusions(gesture,regions,count,epoch?:1,revision?:1);
}

static void wm_gesture_finish(wm_state*state){
	if(!state)return;
	state->gesture_touches_cancelled=false;
}

static int wm_gesture_dispatch(
	wm_state*state,const struct window_event*event,const wm_gesture_result*result
){
	wm_gesture_extra*extra=wm_gesture_extra_get(state,true);
	if(!extra)return -1;
	if(result->action==WM_GESTURE_NONE)return 0;
	/* Of a kiosk only Back is let through, which stays in its application. */
	if(state->kiosk.active&&result->action!=WM_GESTURE_BACK_BEGIN&&
		result->action!=WM_GESTURE_BACK_PROGRESS&&
		result->action!=WM_GESTURE_BACK_CANCEL&&
		result->action!=WM_GESTURE_BACK_COMMIT){
		wm_gesture_abort(state);
		return 0;
	}
	if(result->action==WM_GESTURE_BACK_BEGIN&&!wm_kiosk_takes_input(state,event->window_id)){
		wm_gesture_abort(state);
		return 0;
	}
	if((result->action==WM_GESTURE_HOME||
		result->action==WM_GESTURE_RECENTS||
		result->action==WM_GESTURE_QUICK_PREVIOUS||
		result->action==WM_GESTURE_QUICK_NEXT||
		result->action==WM_GESTURE_SPLIT||
		result->action==WM_GESTURE_FLOAT)&&
		wm_gesture_navigation_blocked(state)){
		wm_gesture_abort(state);
		return 0;
	}
	switch(result->action){
	case WM_GESTURE_BACK_BEGIN:
	case WM_GESTURE_BACK_PROGRESS:
	case WM_GESTURE_BACK_CANCEL:
	case WM_GESTURE_BACK_COMMIT:
		return wm_gesture_back(state,event,result);
	case WM_GESTURE_HOME:
		wm_navigation_publish(state,WM_NAV_ACTION_HOME,event->window_id);
		state->changes|=WM_CHANGE_LAUNCHER;
		wm_gesture_finish(state);return 0;
	case WM_GESTURE_RECENTS:
		wm_navigation_publish(state,WM_NAV_ACTION_TASKS,event->window_id);
		state->changes|=WM_CHANGE_LAUNCHER;
		wm_gesture_finish(state);return 0;
	case WM_GESTURE_QUICK_PREVIOUS:
	case WM_GESTURE_QUICK_NEXT:
		/* A target busy or gone cancels the swipe, not the manager. */
		if(wm_gesture_quick_switch(state,result->action==WM_GESTURE_QUICK_NEXT)<0&&
			errno!=EBUSY)return wm_gesture_race(state);
		wm_gesture_finish(state);return 0;
	case WM_GESTURE_REVEAL:
		(void)wm_exit_fullscreen_window(state,event->window_id);
		wm_navigation_publish_edge(
			state,WM_NAV_ACTION_REVEAL,event->window_id,result->edge
		);
		state->changes|=WM_CHANGE_LAUNCHER;
		wm_gesture_finish(state);return 0;
	case WM_GESTURE_SPLIT:
		{
			int applied=wm_gesture_split_windows(state);
			if(applied<0)return -1;
			if(applied)wm_navigation_publish(state,WM_NAV_ACTION_LAYOUT,event->window_id);
			wm_gesture_finish(state);
			return 0;
		}
	case WM_GESTURE_FLOAT:
		{
			int applied=wm_gesture_float_window(state);
			if(applied<0)return -1;
			if(applied)wm_navigation_publish(state,WM_NAV_ACTION_LAYOUT,event->window_id);
			wm_gesture_finish(state);
			return 0;
		}
	default:return 0;
	}
}

/*
 * The neighbour of the focused window, from one generation of the scene: 1 with
 * it in target, 0 for none, -1 with errno, EAGAIN when the scene moved.
 * Unlike Home and Back, a switch needs every window read: an unread one may
 * guard the screen.
 */
static int wm_gesture_quick_target(
	wm_state*state,bool next,uint32_t*focused,gui_window_manager_window*target
){
	gui_window_manager_status status;
	gui_window_manager_window current={0},candidate,window;
	uint32_t current_index=0;
	bool found=false;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(status.window_count<2||!status.focused_id)return 0;
	for(uint32_t index=0;index<status.window_count;index++){
		if(gui_window_client_manager_window(
			&state->manager,0,index,0,status.generation,&window
		)<0)return -1;
		if(wm_window_holds_screen(state,&window))return 0;
		if(window.id==status.focused_id){
			current=window;current_index=index;found=true;
		}
	}
	if(!found)return 0;
	for(uint32_t step=1;step<=status.window_count;step++){
		int64_t candidate_index=next?
			(int64_t)current_index+step:(int64_t)current_index-(int64_t)step;
		if(candidate_index<0||candidate_index>=(int64_t)status.window_count)break;
		if(gui_window_client_manager_window(
			&state->manager,0,(uint32_t)candidate_index,0,status.generation,&candidate
		)<0)return -1;
		if(candidate.id==status.focused_id||
			!wm_gesture_window_eligible(state,&candidate,current.desktop_id))continue;
		/* It may have been replaced, hidden or moved since it was listed. */
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,candidate.id,status.generation,&window
		)<0)return -1;
		if(window.birth!=candidate.birth||
			!wm_gesture_window_eligible(state,&window,current.desktop_id))return 0;
		*focused=status.focused_id;
		*target=window;
		return 1;
	}
	return 0;
}

int wm_gesture_quick_switch(wm_state*state,bool next){
	gui_window_manager_status after;
	gui_window_manager_window target;
	uint32_t focused;
	int found;
	if(!state)return -1;
	if(state->kiosk.active||wm_gesture_navigation_blocked(state))return 0;
	found=wm_gesture_quick_target(state,next,&focused,&target);
	/* An animation moves the scene under a swipe: look once more. */
	if(found<0&&errno==EAGAIN)found=wm_gesture_quick_target(state,next,&focused,&target);
	if(found<=0)return 0;
	if(wm_manager_activate_ref(state,(wm_window_ref){target.id,target.birth},false)<0)return -1;
	if(gui_window_client_manager_status(&state->manager,&after)<0||after.focused_id==focused)return 0;
	wm_navigation_publish(state,WM_NAV_ACTION_QUICK,after.focused_id);
	state->changes|=WM_CHANGE_WINDOWS;
	return 1;
}

static bool wm_gesture_window_eligible(
	wm_state*state,const gui_window_manager_window*window,uint32_t desktop
){
	return window&&(window->flags&WINDOW_STATE_VISIBLE)&&
		!(window->flags&WINDOW_STATE_MANAGER)&&window->desktop_id==desktop&&
		window->id!=state->shell_window_id&&
		window->id!=state->apps_launcher_id&&window->id!=state->ime_window_id&&
		!wm_is_frame_window(state,window->id)&&!wm_is_shell_chrome(window);
}

static int wm_gesture_set_geometry(
	wm_state*state,uint32_t id,const wm_frame_geometry*geometry
){
	if(wm_manager_resize(state,id,geometry->width,geometry->height)<0)return -1;
	return wm_manager_move(state,id,geometry->x,geometry->y);
}

static int wm_gesture_restore_window(
	wm_state*state,uint32_t id,const wm_frame_geometry*geometry,uint32_t border
){
	if(gui_window_client_manager_set_border(
		&state->manager,id,border,0,++state->cookie
	)<0)return errno==ENOENT?0:-1;
	if(wm_gesture_set_geometry(state,id,geometry)<0)return errno==ENOENT?0:-1;
	return 0;
}

int wm_gesture_clear_layout(wm_state*state){
	wm_gesture_extra*extra;
	uint32_t split_ids[2];
	wm_frame_geometry split_saved[2];
	uint32_t split_border[2];
	uint32_t float_id;
	wm_frame_geometry float_saved;
	uint32_t float_border;
	bool changed=false;
	int error=0;
	if(!state){errno=EINVAL;return -1;}
	extra=wm_gesture_extra_get(state,false);
	if(!extra)return 0;
	if(extra->layout_pending){
		wm_gesture_clear_chooser(extra);
		extra->split_ids[0]=extra->split_ids[1]=0;
		extra->float_id=0;
		wm_navigation_publish(state,WM_NAV_ACTION_NONE,0);
		return 1;
	}
	split_ids[0]=extra->split_ids[0]; split_ids[1]=extra->split_ids[1];
	split_saved[0]=extra->split_saved[0]; split_saved[1]=extra->split_saved[1];
	split_border[0]=extra->split_border[0]; split_border[1]=extra->split_border[1];
	float_id=extra->float_id; float_saved=extra->float_saved;
	float_border=extra->float_border;
	extra->split_ids[0]=extra->split_ids[1]=0;
	extra->float_id=0;
	for(size_t index=0;index<2;index++)if(split_ids[index]){
		changed=true;
		if(wm_gesture_restore_window(state,split_ids[index],&split_saved[index],split_border[index])<0&&!error)error=errno;
	}
	if(float_id){
		changed=true;
		if(wm_gesture_restore_window(state,float_id,&float_saved,float_border)<0&&!error)error=errno;
	}
	if(changed)state->changes|=WM_CHANGE_WINDOWS;
	if(error){errno=error;return -1;}
	return changed?1:0;
}

/* Whether the chooser offers window beside another: on a tablet also one that was put away. */
static bool wm_gesture_split_target(
	wm_state*state,const gui_window_manager_window*window,uint32_t desktop
){
	gui_window_manager_window shown=*window;
	if(wm_tablet_unframed(state)&&window->frame&&wm_list_window(state,window,false,NULL))
		shown.flags|=WINDOW_STATE_VISIBLE;
	return wm_gesture_window_eligible(state,&shown,desktop)&&
		window->width>=160U&&window->height>=160U&&
		(window->capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)&&
		(window->capabilities&WINDOW_WINDOW_CAPABILITY_SPLIT);
}

/* With framed, a floating window can be split too, and another window that floats can be chosen. */
static int wm_gesture_split(wm_state*state,uint32_t edge,bool framed){
	wm_gesture_extra*extra;
	gui_window_manager_status status;
	gui_window_manager_window focused,candidate={0};
	wm_frame_geometry saved[2],target[2];
	uint32_t ids[2],borders[2],half,height,bottom;
	uint32_t targets[WM_LAYOUT_TARGET_MAX];
	size_t target_count=0;
	if(!state){errno=EINVAL;return -1;}
	extra=wm_gesture_extra_get(state,true);
	if(!extra)return -1;
	if(!state->mobile_layout||state->locked||state->modal_id||state->kiosk.active||
		!(state->manager.caps.features&WINDOW_FEATURE_BORDER))return 0;
	if(extra->split_ids[0]||extra->split_ids[1])
		if(!extra->layout_pending)return wm_gesture_clear_layout(state);
	if(extra->float_id)return 0;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)return 0;
	/* A tablet's split has its own frames and divider. */
	if(!framed&&(state->tablet_split.active||wm_tablet_window_framed(state,status.focused_id)))return 0;
	/* There each request asks anew: the shell chooses, and may never have answered the last one. */
	if(wm_tablet_unframed(state))wm_gesture_clear_chooser(extra);
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,
		status.focused_id,status.generation,&focused)<0)return errno==ENOENT?0:-1;
	if(!wm_gesture_window_eligible(state,&focused,focused.desktop_id)||
		focused.width<160U||focused.height<160U||
		!(focused.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
		!(focused.capabilities&WINDOW_WINDOW_CAPABILITY_SPLIT))return 0;
	if(extra->layout_pending==WM_LAYOUT_MODE_SPLIT){
		if(extra->layout_source_id!=focused.id||
			!wm_gesture_chooser_target(extra,focused.id,extra->layout_selected_id))return 0;
		if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,
			extra->layout_selected_id,status.generation,&candidate)<0)return errno==ENOENT?0:-1;
		if(!wm_gesture_window_eligible(state,&candidate,focused.desktop_id)||
			candidate.width<160U||candidate.height<160U||
			!(candidate.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
			!(candidate.capabilities&WINDOW_WINDOW_CAPABILITY_SPLIT)){
			errno=ESTALE;return -1;
		}
	}else for(uint32_t index=0;index<status.window_count;index++){
		if(gui_window_client_manager_window(&state->manager,0,index,0,
			status.generation,&candidate)<0){
			if(errno==EAGAIN)return -1;
			continue;
		}
		if(candidate.id==focused.id)continue;
		if(!framed&&wm_tablet_window_framed(state,candidate.id))continue;
		if(wm_gesture_split_target(state,&candidate,focused.desktop_id)&&
			target_count<WM_LAYOUT_TARGET_MAX)targets[target_count++]=candidate.id;
	}
	if(extra->layout_pending!=WM_LAYOUT_MODE_SPLIT){
		if(!target_count)return 0;
		return wm_gesture_open_chooser(state,WM_LAYOUT_MODE_SPLIT,focused.id,edge,targets,target_count);
	}
	if(!candidate.id)return 0;
	bottom=state->nav_h+state->ime_h;
	if(state->output_height<=state->status_h+bottom)return 0;
	half=state->output_width/2U; height=state->output_height-state->status_h-bottom;
	if(half<160U||height<160U)return 0;
	ids[0]=focused.id; ids[1]=candidate.id;
	borders[0]=focused.border_width; borders[1]=candidate.border_width;
	saved[0]=(wm_frame_geometry){focused.x,focused.y,focused.width,focused.height};
	saved[1]=(wm_frame_geometry){candidate.x,candidate.y,candidate.width,candidate.height};
	target[0]=(wm_frame_geometry){0,(int64_t)state->status_h,half,height};
	target[1]=(wm_frame_geometry){(int64_t)half,(int64_t)state->status_h,
		state->output_width-half,height};
	extra->split_saved[0]=saved[0]; extra->split_saved[1]=saved[1];
	extra->split_border[0]=borders[0]; extra->split_border[1]=borders[1];
	wm_gesture_clear_chooser(extra);
	extra->split_ids[0]=ids[0]; extra->split_ids[1]=ids[1];
	for(size_t index=0;index<2;index++){
		if(gui_window_client_manager_set_border(&state->manager,ids[index],0,0,++state->cookie)<0||
			wm_gesture_set_geometry(state,ids[index],&target[index])<0){
			int saved_errno=errno;
			(void)wm_gesture_clear_layout(state);
			errno=saved_errno;
			return -1;
		}
	}
	state->changes|=WM_CHANGE_WINDOWS;
	return 1;
}

int wm_gesture_split_windows(wm_state*state){
	return wm_gesture_split(state,0,false);
}

int wm_gesture_split_beside(wm_state*state,bool right){
	return wm_gesture_split(state,right?WINDOW_GESTURE_EDGE_RIGHT:WINDOW_GESTURE_EDGE_LEFT,true);
}

int wm_gesture_float_window(wm_state*state){
	wm_gesture_extra*extra;
	gui_window_manager_status status;
	gui_window_manager_window focused,target_window={0};
	wm_frame_geometry saved,target;
	uint32_t bottom,width,height;
	uint32_t targets[WM_LAYOUT_TARGET_MAX];
	size_t target_count=0;
	if(!state){errno=EINVAL;return -1;}
	extra=wm_gesture_extra_get(state,true);
	if(!extra)return -1;
	if(!state->mobile_layout||state->locked||state->modal_id||state->kiosk.active||
		!(state->manager.caps.features&WINDOW_FEATURE_BORDER))return 0;
	if(extra->split_ids[0]||extra->split_ids[1])return 0;
	if(gui_window_client_manager_status(&state->manager,&status)<0)return -1;
	if(!status.focused_id||status.focused_id==WINDOW_UAPI_ID_AUTO)return 0;
	if(state->tablet_split.active||wm_tablet_window_framed(state,status.focused_id))return 0;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,
		status.focused_id,status.generation,&focused)<0)return errno==ENOENT?0:-1;
	if(!wm_gesture_window_eligible(state,&focused,focused.desktop_id)||
		focused.width<160U||focused.height<160U||
		!(focused.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
		!(focused.capabilities&WINDOW_WINDOW_CAPABILITY_FLOAT))return 0;
	/* A tablet floats the application itself, over whatever is there: nothing is left to choose. */
	if(wm_tablet_unframed(state)){
		if(wm_tablet_float_open(state,focused.id)<0)
			aux_log(AUX_LOG_WARN,"window-manager","float window %u: %s",focused.id,strerror(errno));
		return 0;
	}
	if(extra->layout_pending!=WM_LAYOUT_MODE_FLOAT){
		for(uint32_t index=0;index<status.window_count;index++){
			if(gui_window_client_manager_window(&state->manager,0,index,0,
				status.generation,&target_window)<0)continue;
			if(target_window.id==focused.id)continue;
			if(wm_tablet_window_framed(state,target_window.id))continue;
			if(!wm_gesture_window_eligible(state,&target_window,focused.desktop_id)||
				target_window.width<160U||target_window.height<160U||
				!(target_window.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
				!(target_window.capabilities&WINDOW_WINDOW_CAPABILITY_FLOAT))continue;
			if(target_count<WM_LAYOUT_TARGET_MAX)targets[target_count++]=target_window.id;
		}
		if(!target_count)return 0;
		return wm_gesture_open_chooser(state,WM_LAYOUT_MODE_FLOAT,focused.id,0,targets,target_count);
	}
	if(extra->layout_source_id!=focused.id){
		errno=ESTALE;return -1;
	}
	if(!extra->layout_selected_id)return 0;
	if(!wm_gesture_chooser_target(extra,focused.id,extra->layout_selected_id)){
		errno=ESTALE;return -1;
	}
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,
		extra->layout_selected_id,status.generation,&target_window)<0)
		return errno==ENOENT?0:-1;
	if(!wm_gesture_window_eligible(state,&target_window,focused.desktop_id)||
		target_window.width<160U||target_window.height<160U||
		!(target_window.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE)||
		!(target_window.capabilities&WINDOW_WINDOW_CAPABILITY_FLOAT)){
		errno=ESTALE;return -1;
	}
	bottom=state->nav_h+state->ime_h;
	if(state->output_height<=state->status_h+bottom)return 0;
	width=(uint32_t)(((uint64_t)state->output_width*3U)/4U);
	height=(uint32_t)(((uint64_t)(state->output_height-state->status_h-bottom)*3U)/4U);
	if(width<160U||height<160U)return 0;
	saved=(wm_frame_geometry){target_window.x,target_window.y,target_window.width,target_window.height};
	target=(wm_frame_geometry){.x=(int64_t)(state->output_width-width)/2,
		.y=(int64_t)state->status_h+(int64_t)(state->output_height-state->status_h-bottom-height)/2,
		.width=width,.height=height};
	extra->float_saved=saved;
	extra->float_border=target_window.border_width; extra->float_geometry=target;
	wm_gesture_clear_chooser(extra);
	extra->float_id=target_window.id;
	if(gui_window_client_manager_set_border(&state->manager,target_window.id,0,0,++state->cookie)<0||
		wm_gesture_set_geometry(state,target_window.id,&target)<0){
		int saved_errno=errno;
		(void)wm_gesture_clear_layout(state);
		errno=saved_errno;
		return -1;
	}
	state->changes|=WM_CHANGE_WINDOWS;
	return 1;
}

static int wm_gesture_back(
	wm_state*state,const struct window_event*event,const wm_gesture_result*result
){
	wm_gesture_extra*extra=wm_gesture_extra_get(state,true);
	uint32_t id=event->window_id;
	int error;
	if(!extra)return -1;
	if(result->action==WM_GESTURE_BACK_BEGIN&&
		extra->back_wait_gesture&&extra->back_wait_gesture!=result->gesture){
		int back_error=0;
		if(state->manager.manager_claimed&&extra->back_wait_revision&&
			extra->back_wait_edge&&(extra->back_wait_window||extra->back_id))
			back_error=gui_window_client_manager_back(
				&state->manager,extra->back_wait_window?:extra->back_id,
				extra->back_wait_gesture,extra->back_wait_revision,
				WINDOW_GESTURE_ACTION_BACK_CANCEL,0,extra->back_wait_edge
			);
		if(back_error<0&&errno!=ENOTSUP&&errno!=ESTALE&&errno!=EPERM)
			return -1;
		if(extra->back_opacity_valid&&extra->back_id){
			if(wm_manager_set_opacity(
				state,extra->back_id,extra->back_opacity
			)<0&&errno!=ENOENT)return -1;
		}
		extra->back_wait_gesture=0;
		extra->back_wait_revision=0;
		extra->back_wait_edge=0;
		extra->back_wait_window=0;
		extra->back_waiting=false;
		extra->back_opacity_valid=false;
		extra->back_id=0;
		state->gesture_touches_cancelled=false;
	}
	if(result->action==WM_GESTURE_BACK_BEGIN&&id&&
		!extra->back_opacity_valid){
		gui_window_manager_window window;
		if(gui_window_client_manager_window(
			&state->manager,WINDOW_QUERY_BY_ID,0,id,0,&window
		)<0){
			if(errno==ENOENT)return 0;
			return wm_gesture_race(state);
		}
		extra->back_id=id;
		extra->back_birth=window.birth;
		extra->back_wait_revision=window.navigation_revision;
		extra->back_wait_edge=result->edge;
		extra->back_opacity=(uint8_t)window.opacity;
		extra->back_opacity_valid=true;
		if(window.navigation_back_handler){
			if(extra->back_wait_revision&&extra->back_wait_edge&&
				gui_window_client_manager_back(
					&state->manager,id,result->gesture,extra->back_wait_revision,
					WINDOW_GESTURE_ACTION_BACK_BEGIN,0,extra->back_wait_edge
				)<0&&errno!=ENOTSUP)return -1;
			extra->back_wait_gesture=result->gesture;
			extra->back_wait_window=id;
		}
	}
	if(result->action==WM_GESTURE_BACK_CANCEL&&extra->back_wait_gesture&&
		state->manager.manager_claimed&&extra->back_wait_revision&&extra->back_wait_edge&&
		(extra->back_wait_window||id)){
		int back_error=gui_window_client_manager_back(
			&state->manager,extra->back_wait_window?:id,extra->back_wait_gesture,
			extra->back_wait_revision,WINDOW_GESTURE_ACTION_BACK_CANCEL,0,
			extra->back_wait_edge
		);
		if(back_error<0&&errno!=ENOTSUP&&errno!=ESTALE&&errno!=EPERM)return -1;
		extra->back_wait_gesture=0;
		extra->back_wait_revision=0;
		extra->back_wait_edge=0;
		extra->back_wait_window=0;
		extra->back_waiting=false;
	}
	if(!id||id==WINDOW_UAPI_ID_AUTO)return 0;
	if(result->action==WM_GESTURE_BACK_PROGRESS&&extra->back_opacity_valid&&
		extra->back_id==id){
		uint32_t drop=96U*result->progress_milli/1000U;
		uint8_t opacity=drop>=extra->back_opacity?0:
			(uint8_t)(extra->back_opacity-drop);
		if(wm_manager_set_opacity(state,id,opacity)<0)return wm_gesture_race(state);
	}
	if(result->action==WM_GESTURE_BACK_PROGRESS&&extra->back_wait_gesture){
		error=gui_window_client_manager_back(
			&state->manager,extra->back_wait_window?:id,
			extra->back_wait_gesture,extra->back_wait_revision,
			WINDOW_GESTURE_ACTION_BACK_PROGRESS,result->progress_milli,
			extra->back_wait_edge
		);
		if(error<0&&errno!=ENOTSUP)return wm_gesture_race(state);
	}
	if(result->action==WM_GESTURE_BACK_PROGRESS&&
		!state->gesture_touches_cancelled){
		if(gui_window_client_manager_cancel_touches(
			&state->manager,id,++state->cookie
		)<0){
			return wm_gesture_race(state);
		}
		state->gesture_touches_cancelled=true;
	}
	if(result->action==WM_GESTURE_BACK_COMMIT){
		if(!state->gesture_touches_cancelled&&
			gui_window_client_manager_cancel_touches(
				&state->manager,id,++state->cookie
			)<0)return wm_gesture_race(state);
		state->gesture_touches_cancelled=true;
		if(extra->back_opacity_valid&&extra->back_id==id&&
			wm_manager_set_opacity(state,id,extra->back_opacity)<0)
			return wm_gesture_race(state);
		if (wm_dismiss_ime_if_visible(state)) {
			wm_gesture_finish(state);
			return 0;
		}
		if(extra->back_waiting) return 0;
		if(state->manager.manager_claimed&&extra->back_wait_gesture){
			int back_error=gui_window_client_manager_back(
					&state->manager,id,extra->back_wait_gesture,extra->back_wait_revision,
				WINDOW_GESTURE_ACTION_BACK_COMMIT,1000,extra->back_wait_edge
			);
			if(back_error<0&&errno!=ENOTSUP){
				if(wm_gesture_recoverable_error(errno)){
					wm_gesture_abort(state);return 0;
				}
				return -1;
			}
			if(back_error<0&&errno==ENOTSUP){
				extra->back_wait_gesture=0;
				extra->back_wait_revision=0;
				extra->back_wait_edge=0;
				extra->back_wait_window=0;
				extra->back_waiting=false;
				extra->back_opacity_valid=false;
				extra->back_id=0;
					if(wm_tap_key(state,(wm_window_ref){id,extra->back_birth},KEY_BACK)<0)
						return wm_gesture_race(state);
				wm_gesture_finish(state);
				return 0;
			}
			extra->back_waiting=true;
			extra->back_wait_window=id;
			extra->back_wait_deadline_ms=wm_now_ms()+250U;
			extra->back_opacity_valid=false;
			extra->back_id=0;
			return 0;
		}
		if(wm_tap_key(state,(wm_window_ref){id,extra->back_birth},KEY_BACK)<0)
			return wm_gesture_race(state);
		wm_gesture_finish(state);
	}else if(result->action==WM_GESTURE_BACK_CANCEL){
		if(wm_gesture_send_back_cancel(state,extra)<0)return -1;
		if(extra->back_opacity_valid&&extra->back_id==id&&
			wm_manager_set_opacity(state,id,extra->back_opacity)<0)
			return wm_gesture_race(state);
		extra->back_opacity_valid=false;
		extra->back_id=0;
		wm_gesture_clear_back(extra);
		wm_gesture_finish(state);
	}
	return 0;
}

int wm_handle_gesture(wm_state*state,const struct window_event*event){
	wm_gesture_result result;
	wm_gesture_state*gesture;
	if(!state||!event){errno=EINVAL;return -1;}
	gesture=wm_gesture_state_get(state,true);
	if(!gesture){errno=ENOMEM;return -1;}
	if(gesture->active&&event->window_id&&event->window_id!=WINDOW_UAPI_ID_AUTO){
		gui_window_manager_window window;
		if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,
			event->window_id,0,&window)==0&&
			(window.gesture_exclusion_epoch!=gesture->exclusion_epoch||
			 window.gesture_exclusion_revision!=gesture->exclusion_revision)){
			wm_gesture_abort(state);
			(void)wm_gesture_update_exclusions(state,event->window_id);
			return 0;
		}
	}
	if(event->type==WINDOW_EVENT_TOUCH_DOWN&&
		wm_gesture_select_window_config(state,gesture,event->window_id)<0)return -1;
	if(event->type==WINDOW_EVENT_TOUCH_DOWN&&!gesture->active&&
		event->input.source_kind==WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
		state->mobile_layout&&state->prefs.nav==SHELL_PREFS_NAV_GESTURES&&
		wm_gesture_update_exclusions(state,event->window_id)<0)return -1;
	if(wm_gesture_feed(gesture,event,&result)<0)return -1;
	return wm_gesture_dispatch(state,event,&result);
}

int wm_handle_gesture_notice(wm_state*state,const struct window_event*event){
	struct window_event touch={0};
	wm_gesture_result result;
	wm_gesture_state*gesture;
	int error;
	if(!state||!event){errno=EINVAL;return -1;}
	gesture=wm_gesture_state_get(state,true);
	if(!gesture){errno=ENOMEM;return -1;}
	if(event->gesture.action==WINDOW_GESTURE_ACTION_COMPLETE){
		wm_gesture_extra*extra=wm_gesture_extra_get(state,false);
		if(!extra||!extra->back_waiting||extra->back_wait_gesture!=event->gesture.gesture||
			extra->back_wait_revision!=event->gesture.revision)return 0;
		extra->back_waiting=false;
		if(extra->back_opacity_valid&&extra->back_id)
			(void)wm_manager_set_opacity(state,extra->back_id,extra->back_opacity);
		if(!event->gesture.consumed&&extra->back_wait_window)
			(void)wm_tap_key(state,(wm_window_ref){extra->back_wait_window,extra->back_birth},KEY_BACK);
		extra->back_wait_gesture=0;
		extra->back_wait_revision=0;
		extra->back_wait_edge=0;
		extra->back_wait_window=0;
		extra->back_id=0;
		extra->back_opacity_valid=false;
		wm_gesture_finish(state);
		return 0;
	}
	if(event->gesture.kind==WM_GESTURE_NOTICE_RESET){
		wm_gesture_abort(state);return 0;
	}
	/* A lock screen or trusted modal owns the edge.  Pass the candidate back
	 * to that surface instead of queuing a navigation action for later. */
	if(wm_gesture_navigation_blocked(state)){
		error=gui_window_client_manager_resolve_gesture(
			&state->manager,event->gesture.gesture,false
		);
		if(error<0&&!wm_gesture_recoverable_error(errno))return -1;
		wm_gesture_abort(state);
		return 0;
	}
	if(event->gesture.contact_type==WINDOW_GESTURE_CONTACT_DOWN&&event->gesture.revision){
		if(gesture->active&&gesture->revision&&
			event->gesture.revision!=gesture->revision){
			wm_gesture_abort(state);
			return 0;
		}
		gesture->revision=event->gesture.revision;
	}else if(gesture->active&&event->gesture.revision&&
		event->gesture.revision!=gesture->revision){
		wm_gesture_abort(state);
		return 0;
	}
	touch.version=WINDOW_ABI_VERSION;
	touch.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET;
	touch.window_id=event->window_id;
	touch.input.timestamp_ms=event->gesture.timestamp_ms;
	touch.input.global_x=event->gesture.global_x;
	touch.input.global_y=event->gesture.global_y;
	touch.input.local_x=event->gesture.global_x;
	touch.input.local_y=event->gesture.global_y;
	touch.input.slot=event->gesture.slot;
	touch.input.source_kind=WINDOW_INPUT_SOURCE_TOUCHSCREEN;
	touch.input.source_bustype=event->gesture.source_bustype;
	touch.input.source_vendor=event->gesture.source_vendor;
	touch.input.source_product=event->gesture.source_product;
	touch.input.source_version=event->gesture.source_version;
	touch.input.source_instance=event->gesture.source_instance;
	touch.input.source_generation=event->gesture.source_generation;
	switch(event->gesture.contact_type){
	case WINDOW_GESTURE_CONTACT_DOWN:touch.type=WINDOW_EVENT_TOUCH_DOWN;break;
	case WINDOW_GESTURE_CONTACT_UP:touch.type=WINDOW_EVENT_TOUCH_UP;break;
	case WINDOW_GESTURE_CONTACT_CANCEL:touch.type=WINDOW_EVENT_TOUCH_CANCEL;break;
	case WINDOW_GESTURE_CONTACT_MOTION:touch.type=WINDOW_EVENT_TOUCH_MOTION;break;
	default:touch.type=event->gesture.kind==WM_GESTURE_NOTICE_BEGIN?
		WINDOW_EVENT_TOUCH_DOWN:event->gesture.kind==WM_GESTURE_NOTICE_END?
		WINDOW_EVENT_TOUCH_UP:WINDOW_EVENT_TOUCH_MOTION;
	break;
	}
	if(touch.type==WINDOW_EVENT_TOUCH_DOWN&&
		wm_gesture_select_window_config(state,gesture,touch.window_id)<0)return -1;
	if(touch.type==WINDOW_EVENT_TOUCH_DOWN&&!gesture->active&&
		state->mobile_layout&&state->prefs.nav==SHELL_PREFS_NAV_GESTURES&&
		wm_gesture_update_exclusions(state,touch.window_id)<0)return -1;
	if(wm_gesture_feed(gesture,&touch,&result)<0)return -1;
	if(event->gesture.kind==WM_GESTURE_NOTICE_END&&
		result.action==WM_GESTURE_NONE){
		error=gui_window_client_manager_resolve_gesture(
			&state->manager,event->gesture.gesture,false
		);
		if(error<0&&!wm_gesture_recoverable_error(errno))return -1;
		wm_gesture_abort(state);
		return 0;
	}
	if(result.action==WM_GESTURE_BACK_PROGRESS||
		result.action==WM_GESTURE_BACK_COMMIT||
		(result.action!=WM_GESTURE_NONE&&event->gesture.kind==WM_GESTURE_NOTICE_END))
			if(gui_window_client_manager_resolve_gesture(
			&state->manager,event->gesture.gesture,true
			)<0){
				if(errno!=EALREADY&&!(errno==ESTALE&&
					event->gesture.kind==WM_GESTURE_NOTICE_END)){
					if(!wm_gesture_recoverable_error(errno))return -1;
					wm_gesture_abort(state);
					return 0;
				}
			}
	return wm_gesture_dispatch(state,&touch,&result);
}
