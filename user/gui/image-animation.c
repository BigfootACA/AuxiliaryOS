/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-animation.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

struct gui_image_animation_player{
	struct gui_image_animation_player*next;
	lv_obj_t*image;
	lv_timer_t*timer;
	gui_image_animation_view view;
	lv_image_dsc_t*descriptors;
	uint64_t last_ms;
	uint32_t frame;
	uint32_t passes_done;
	uint32_t remaining_ms;
	bool playing;
	bool finished;
	bool resume_after_ambient;
};

typedef struct gui_animation_scope{
	struct gui_animation_scope*next;
	lv_display_t*display;
	unsigned depth;
}gui_animation_scope;

static gui_image_animation_player*gui_animation_players;
static unsigned gui_animation_pause_depth;
static gui_animation_scope*gui_animation_scopes;

static void gui_animation_pause_now(gui_image_animation_player*player);
static void gui_animation_resume_now(gui_image_animation_player*player,uint64_t now_ms);

static gui_animation_scope*gui_animation_scope_find(lv_display_t*display){
	for(gui_animation_scope*scope=gui_animation_scopes;scope;scope=scope->next)
		if(scope->display==display)return scope;
	return NULL;
}

static bool gui_animation_display_paused(lv_display_t*display){
	gui_animation_scope*scope;
	if(gui_animation_pause_depth)return true;
	scope=gui_animation_scope_find(display);
	return scope&&scope->depth!=0;
}

static uint64_t gui_animation_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000);
}

static uint32_t gui_animation_delay(const gui_image_animation_player*player,uint32_t frame){
	uint32_t delay=player->view.frames[frame].delay_ms;
	return delay?delay:1U;
}

typedef struct gui_animation_state{
	uint32_t frame;
	uint32_t passes;
	uint32_t remaining_ms;
	bool finished;
}gui_animation_state;

/* Map elapsed milliseconds onto the timeline; the view and state are read only. */
static gui_animation_state gui_animation_step(
	uint32_t frame,uint32_t passes,uint32_t remaining_ms,uint64_t elapsed,
	const gui_image_animation_view*view
){
	uint64_t duration=view->duration_ms,absolute,pass,position,base;
	uint64_t end=elapsed,offset=0;
	if(view->frame_count<2U||!duration)return(gui_animation_state){frame,passes,remaining_ms,false};
	for(uint32_t index=0;index<frame;index++)offset+=view->frames[index].delay_ms;
	offset+=view->frames[frame].delay_ms-remaining_ms;
	base=(uint64_t)(passes-1U)*duration+offset;
	absolute=base+end<base?UINT64_MAX:base+end;
	if(view->loop_count&&absolute>=duration*view->loop_count)
		return(gui_animation_state){view->frame_count-1U,view->loop_count,0,true};
	if(view->loop_count){
		pass=absolute/duration;
		position=absolute%duration;
		passes=(uint32_t)pass+1U;
	}else{
		position=(offset%duration+end%duration)%duration;
	}
	for(frame=0;frame+1U<view->frame_count;frame++){
		uint32_t delay=view->frames[frame].delay_ms;
		if(position<(uint64_t)delay)break;
		position-=delay;
	}
	remaining_ms=view->frames[frame].delay_ms-(uint32_t)position;
	if(!remaining_ms)remaining_ms=1U;
	return(gui_animation_state){frame,passes,remaining_ms,false};
}

static void gui_animation_show_frame(gui_image_animation_player*player,uint32_t frame){
	if(player->frame==frame&&
		lv_image_get_src(player->image)==&player->descriptors[frame])return;
	player->frame=frame;
	lv_image_set_src(player->image,&player->descriptors[frame]);
}

static int gui_animation_view_check(const gui_image_animation_view*view){
	if(!view->image.width||!view->image.height||!view->image.stride||!view->image.pixels||
		!view->frame_count||view->frame_count>IMAGED_MAX_FRAMES||!view->frames||
		view->loop_count>IMAGE_LOOP_LIMIT||view->duration_ms>IMAGE_DURATION_LIMIT||
		view->image.stride<(uint64_t)view->image.width*4U)return EINVAL;
	if(view->image.stride>UINT32_MAX||view->image.height>SIZE_MAX/view->image.stride)return EINVAL;
	uint64_t frame=(uint64_t)view->image.stride*view->image.height;
	if(!frame||frame>IMAGE_OUTPUT_LIMIT||frame>view->image.bytes||
		frame>IMAGE_OUTPUT_LIMIT/view->frame_count||
		frame*view->frame_count>view->image.bytes)return EINVAL;
	uint64_t duration=0;
	for(uint32_t index=0;index<view->frame_count;index++){
		if(view->frames[index].offset!=(uint64_t)frame*index||
			view->frames[index].delay_ms>IMAGE_FRAME_DELAY_LIMIT||
			(view->frame_count>1&&view->frames[index].delay_ms<IMAGE_FRAME_DELAY_MIN))return EINVAL;
		duration+=view->frames[index].delay_ms;
		if(duration>IMAGE_DURATION_LIMIT)return EINVAL;
	}
	return duration==view->duration_ms?0:EINVAL;
}

static void gui_animation_timer(lv_timer_t*timer){
	gui_image_animation_player*player=lv_timer_get_user_data(timer);
	gui_image_animation_player_advance(player,gui_animation_now_ms());
}

gui_image_animation_player*gui_image_animation_player_create(
	lv_obj_t*image,gui_image_animation_view*view
){
	return gui_image_animation_player_create_at(image,view,gui_animation_now_ms());
}

gui_image_animation_player*gui_image_animation_player_create_at(
	lv_obj_t*image,gui_image_animation_view*view,uint64_t now_ms
){
	gui_image_animation_player*player;
	size_t frame;
	if(!image||!view){errno=EINVAL;return NULL;}
	if(gui_animation_view_check(view)<0){errno=EINVAL;return NULL;}
	if(!(player=calloc(1,sizeof(*player))))return NULL;
	frame=(size_t)view->image.stride*view->image.height;
	if(!(player->descriptors=calloc(view->frame_count,sizeof(*player->descriptors)))){
		free(player);
		errno=ENOMEM;
		return NULL;
	}
	for(uint32_t index=0;index<view->frame_count;index++){
		lv_image_dsc_t*descriptor=&player->descriptors[index];
		descriptor->header.magic=LV_IMAGE_HEADER_MAGIC;
		descriptor->header.cf=LV_COLOR_FORMAT_ARGB8888;
		descriptor->header.w=view->image.width;
		descriptor->header.h=view->image.height;
		descriptor->header.stride=view->image.stride;
		descriptor->data_size=(uint32_t)frame;
		descriptor->data=(const uint8_t*)view->image.pixels+view->frames[index].offset;
	}
	player->image=image;
	player->view=*view;
	player->remaining_ms=gui_animation_delay(player,0);
	player->passes_done=1;
	player->playing=view->frame_count>1;
	player->finished=!player->playing;
	player->last_ms=now_ms;
	if((player->timer=lv_timer_create(gui_animation_timer,player->remaining_ms,player))==NULL){
		free(player->descriptors);
		free(player);
		errno=ENOMEM;
		return NULL;
	}
	{
		aux_lv_window*window=aux_lv_window_for_display(lv_obj_get_display(image));
		if(window&&aux_lv_window_register_scene_timer(window,player->timer)<0){
			int saved=errno;
			lv_timer_delete(player->timer);
			free(player->descriptors);
			free(player);
			errno=saved;
			return NULL;
		}
	}
	gui_animation_show_frame(player,0);
	if(!player->playing)lv_timer_pause(player->timer);
	memset(view,0,sizeof(*view));
	player->next=gui_animation_players;
	gui_animation_players=player;
	if(gui_animation_display_paused(lv_obj_get_display(image))&&player->playing){
		player->resume_after_ambient=true;
		gui_animation_pause_now(player);
	}
	return player;
}

void gui_image_animation_player_advance(gui_image_animation_player*player,uint64_t now_ms){
	if(!player||!player->playing||player->finished)return;
	if(now_ms<player->last_ms)return;
	gui_animation_state step=gui_animation_step(
		player->frame,player->passes_done,player->remaining_ms,
		now_ms-player->last_ms,&player->view
	);
	player->last_ms=now_ms;
	player->frame=step.frame;
	player->passes_done=step.passes;
	player->remaining_ms=step.remaining_ms;
	gui_animation_show_frame(player,player->frame);
	if(step.finished){
		player->playing=false;
		player->finished=true;
		if(player->timer)lv_timer_pause(player->timer);
	}else if(player->timer)lv_timer_set_period(player->timer,player->remaining_ms);
}

static void gui_animation_pause_now(gui_image_animation_player*player){
	if(!player||!player->playing)return;
	player->playing=false;
	if(player->timer)lv_timer_pause(player->timer);
}

static void gui_animation_resume_now(gui_image_animation_player*player,uint64_t now_ms){
	if(!player||player->finished||player->view.frame_count<2U)return;
	player->playing=true;
	player->last_ms=now_ms;
	if(player->timer){
		lv_timer_set_period(player->timer,player->remaining_ms);
		lv_timer_resume(player->timer);
	}
}

void gui_image_animation_player_pause(gui_image_animation_player*player){
	if(!player)return;
	player->resume_after_ambient=false;
	gui_animation_pause_now(player);
}

void gui_image_animation_player_resume(gui_image_animation_player*player){
	gui_image_animation_player_resume_at(player,gui_animation_now_ms());
}

void gui_image_animation_player_resume_at(gui_image_animation_player*player,uint64_t now_ms){
	if(!player||player->finished||player->view.frame_count<2U)return;
	if(gui_animation_display_paused(lv_obj_get_display(player->image))){
		player->resume_after_ambient=true;
		gui_animation_pause_now(player);
		return;
	}
	gui_animation_resume_now(player,now_ms);
}

void gui_image_animation_pause_all(void){
	if(gui_animation_pause_depth++>0)return;
	for(gui_image_animation_player*player=gui_animation_players;player;player=player->next){
		if(!player->playing)continue;
		player->resume_after_ambient=true;
		gui_animation_pause_now(player);
	}
}

void gui_image_animation_resume_all(void){
	uint64_t now_ms;
	if(!gui_animation_pause_depth||--gui_animation_pause_depth)return;
	now_ms=gui_animation_now_ms();
	for(gui_image_animation_player*player=gui_animation_players;player;player=player->next){
		if(!player->resume_after_ambient)continue;
		if(gui_animation_display_paused(lv_obj_get_display(player->image)))continue;
		player->resume_after_ambient=false;
		gui_animation_resume_now(player,now_ms);
	}
}

int gui_image_animation_pause_display(lv_display_t*display){
	gui_animation_scope*scope;
	if(!display){errno=EINVAL;return -1;}
	scope=gui_animation_scope_find(display);
	if(!scope){
		scope=calloc(1,sizeof(*scope));
		if(!scope){errno=ENOMEM;return -1;}
		scope->display=display;
		scope->next=gui_animation_scopes;
		gui_animation_scopes=scope;
	}
	if(scope->depth++>0)return 0;
	for(gui_image_animation_player*player=gui_animation_players;player;player=player->next){
		if(lv_obj_get_display(player->image)!=display||!player->playing)continue;
		player->resume_after_ambient=true;
		gui_animation_pause_now(player);
	}
	return 0;
}

int gui_image_animation_resume_display(lv_display_t*display){
	gui_animation_scope**link;
	gui_animation_scope*scope;
	uint64_t now_ms;
	if(!display){errno=EINVAL;return -1;}
	scope=gui_animation_scope_find(display);
	if(!scope||!scope->depth){errno=ESTALE;return -1;}
	if(--scope->depth)return 0;
	now_ms=gui_animation_now_ms();
	for(gui_image_animation_player*player=gui_animation_players;player;player=player->next){
		if(lv_obj_get_display(player->image)!=display||!player->resume_after_ambient)continue;
		if(gui_animation_pause_depth)continue;
		player->resume_after_ambient=false;
		gui_animation_resume_now(player,now_ms);
	}
	for(link=&gui_animation_scopes;*link&&*link!=scope;link=&(*link)->next);
	if(*link==scope){
		*link=scope->next;
		free(scope);
	}
	return 0;
}

bool gui_image_animation_ambient_paused(void){
	return gui_animation_pause_depth!=0;
}

void gui_image_animation_player_destroy(gui_image_animation_player*player){
	gui_image_animation_player**link;
	aux_lv_window*window;
	if(!player)return;
	for(link=&gui_animation_players;*link&&*link!=player;link=&(*link)->next);
	if(*link==player)*link=player->next;
	window=player->image?aux_lv_window_for_display(lv_obj_get_display(player->image)):NULL;
	if(player->timer){
		if(window)(void)aux_lv_window_unregister_scene_timer(window,player->timer);
		lv_timer_delete(player->timer);
	}
	lv_image_set_src(player->image,NULL);
	free(player->descriptors);
	gui_image_client_detach_animation(&player->view);
	free(player);
}

uint32_t gui_image_animation_player_frame(const gui_image_animation_player*player){
	return player?player->frame:0;
}

bool gui_image_animation_player_playing(const gui_image_animation_player*player){
	return player&&player->playing;
}
