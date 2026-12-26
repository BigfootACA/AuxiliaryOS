/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
#include<gui/wm-protocol.h>
#include<gui/gfx2d-client.h>
#include<gui/bus.h>
#include"lvgl-accessibility.h"
#include"lvgl-gfx2d.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<lvgl.h>
#include<core/lv_global.h>
#include<display/lv_display_private.h>
#include<misc/lv_event_private.h>
#include<misc/lv_timer_private.h>
#include<sys/window.h>
#include<linux/input-event-codes.h>

#define AUX_LV_WHEEL_STEP 32
#define AUX_LV_WHEEL_HI_RES_UNITS 120
#define AUX_LV_CONFIGURE_RETRIES 4U
#define AUX_LV_PRESENT_TIMEOUT_LIMIT 8U
#define AUX_LV_PRESENT_LOG_MS 1000U
/* Defer accessibility tree republish while rapid input is still streaming. */
#define AUX_LV_ACCESSIBILITY_INPUT_QUIET_MS 80U
#define AUX_LV_ACCESSIBILITY_HOLD_MS 500U
/* Bounds the LVGL tick catch-up after a long event-free interval. */
#define AUX_LV_IDLE_WAIT_MS 1000U
#define AUX_LV_GAMEPAD_SOURCES 8U
#define AUX_LV_GAMEPAD_BUTTONS 16U

/*
 * A release that lands far away from its press is a drag, not a click. The
 * window manager starts border resizes from presses that also reach the
 * client, so a click has to stay inside this slop to survive.
 */
#define AUX_LV_CLICK_SLOP_DP 12U
#define AUX_LV_LONG_PRESS_MS 400U
/* LVGL's own, which it has no call to set. */
#define AUX_LV_LONG_PRESS_REPEAT_MS 100U

typedef enum aux_lv_press_kind{
	AUX_LV_PRESS_NONE,
	AUX_LV_PRESS_POINTER,
	AUX_LV_PRESS_TOUCH,
	AUX_LV_PRESS_STYLUS,
}aux_lv_press_kind;

typedef struct aux_lv_gamepad_source{
	uint64_t serial;
	int8_t direction[6];
	uint16_t buttons[AUX_LV_GAMEPAD_BUTTONS];
	unsigned button_count;
	bool used;
}aux_lv_gamepad_source;

typedef enum aux_lv_modifier{
	AUX_LV_MOD_LEFT_SHIFT=1U<<0,
	AUX_LV_MOD_RIGHT_SHIFT=1U<<1,
	AUX_LV_MOD_LEFT_CTRL=1U<<2,
	AUX_LV_MOD_RIGHT_CTRL=1U<<3,
	AUX_LV_MOD_LEFT_ALT=1U<<4,
	AUX_LV_MOD_RIGHT_ALT=1U<<5,
	AUX_LV_MOD_LEFT_META=1U<<6,
	AUX_LV_MOD_RIGHT_META=1U<<7,
}aux_lv_modifier;

#define AUX_LV_MOD_SHIFT (AUX_LV_MOD_LEFT_SHIFT|AUX_LV_MOD_RIGHT_SHIFT)
#define AUX_LV_MOD_COMMAND \
	(AUX_LV_MOD_LEFT_CTRL|AUX_LV_MOD_RIGHT_CTRL| \
	 AUX_LV_MOD_LEFT_ALT|AUX_LV_MOD_RIGHT_ALT| \
	 AUX_LV_MOD_LEFT_META|AUX_LV_MOD_RIGHT_META)

struct aux_lv_window{
	struct aux_lv_window*next;
	gui_window_client client;
	struct aux_lv_window*transient_parent;
	unsigned modal_children;
	bool transient_modal;
	bool transient_wm_managed;
	bool keyboard_focused;
	lv_display_t*display;
	lv_draw_buf_t direct;
	lv_indev_t*pointer;
	lv_indev_t*keypad;
	lv_group_t*group;
	uint32_t window_id;
	uint32_t width;
	uint32_t height;
	int32_t pointer_x;
	int32_t pointer_y;
	int64_t pointer_global_x;
	int64_t pointer_global_y;
	int32_t click_x;
	int32_t click_y;
	int32_t press_x;
	int32_t press_y;
	uint32_t press_tick;
	lv_obj_t*press_object;
	lv_event_dsc_t*press_long_dsc;
	lv_event_dsc_t*press_long_repeat_dsc;
	aux_lv_press_kind press_kind;
	uint32_t touch_slot;
	bool pointer_pressed;
	bool pointer_active;
	bool pointer_injected_cancelled;
	bool press_long;
	bool press_dragged;
	bool pointer_global;
	bool map_volume_keys;
	bool coalescing;
	bool motion_pending;
	bool click_pending;
	uint32_t last_key;
	uint16_t last_key_code;
	uint8_t modifiers;
	bool key_pressed;
	bool key_active;
	bool ui_probe_pending;
	bool ui_monitor;
	bool ui_probe_resync;
	bool ui_expired;
	bool accessibility_suspended;
	bool accessibility_held;
	uint64_t accessibility_held_ms;
	uint64_t ui_attachment;
	uint64_t ui_serial;
	uint64_t ui_revision;
	int8_t gamepad_x_direction;
	int8_t gamepad_y_direction;
	int8_t gamepad_rx_direction;
	int8_t gamepad_ry_direction;
	int8_t gamepad_hat_x_direction;
	int8_t gamepad_hat_y_direction;
	uint64_t active_gamepad_serial;
	uint16_t active_gamepad_code;
	aux_lv_gamepad_source gamepad_sources[AUX_LV_GAMEPAD_SOURCES];
	bool caps_lock;
	bool alive;
	bool frame_continuous;
	bool continuous_frame;
	bool frame_clock_unsupported;
	bool input_consumed;
	bool needs_present;
	bool refresh_requested;
	bool input_enabled;
	bool wake_pointer_held;
	bool wake_keys[KEY_MAX+1U];
	bool frame_authority;
	bool gpu_enabled;
	bool screen_on;
	bool scene_timers_paused;
	bool scene_animations_paused;
	bool scene_refresh_saved_paused;
	uint64_t ambient_cookie;
	uint32_t refresh_period_ms;
	bool profile;
	uint64_t profile_at,profile_flushes,profile_gpu_us,profile_copy_us,profile_damage_us,profile_total_us;
	unsigned present_timeouts;
	uint64_t present_timeout_log_at;
	bool skip_flush_damage;
	bool partial_flush;
	bool eink_policy;
	bool disable_animations;
	unsigned present_interval_ms;
	uint64_t present_at_ms;
	bool present_at_valid;
	uint64_t last_input_ms;
	bool last_input_valid;
	uint64_t render_start_ms;
	bool render_start_valid;
	struct timespec last_tick_at;
	bool last_tick_valid;
	uint64_t present_cookie;
	bool secure_input;
	/* A change the kernel has not confirmed: the next call sends it again. */
	bool secure_input_unsynced;
	lv_display_rotation_t rotation;
	bool transparent;
	/* The one colour of every frame, whether the last one was declared so, and the buffer refused. */
	bool solid;
	bool solid_declared;
	uint32_t solid_argb;
	uint64_t solid_refused;
	uint8_t*partial;
	uint32_t partial_bytes;
	gui_rect pending_damage;
	bool pending_damage_valid;
	aux_lv_window_event_observer event_observer;
	void*event_opaque;
	aux_lv_window_event_observer input_observer;
	void*input_opaque;
	aux_lv_window_poll_observer poll_observer;
	void*poll_opaque;
	int wake_fd;
	aux_lv_window_present_observer present_observer;
	void*present_opaque;
	aux_lv_window_destroy_observer destroy_observer;
	void*destroy_opaque;
	aux_lv_window_retire_observer retire_observer;
	void*retire_opaque;
	struct aux_lv_scene_timer*scene_timers;
	struct aux_lv_scene_animation*scene_animations;
	aux_lv_accessibility*accessibility;
	unsigned callers;
	bool destroying;
	uint64_t render_at;
	uint64_t frame_cookie;
};

typedef struct aux_lv_scene_timer{
	struct aux_lv_scene_timer*next;
	lv_timer_t*timer;
	bool saved_paused;
	bool ambient_owned;
}aux_lv_scene_timer;

typedef struct aux_lv_scene_animation{
	struct aux_lv_scene_animation*next;
	lv_anim_t*animation;
	bool saved_paused;
	bool ambient_owned;
}aux_lv_scene_animation;

static bool aux_lv_ready;
static bool aux_lv_timers_paused;
static struct timespec aux_lv_clock_at;
static bool aux_lv_clock_valid;
static aux_lv_window*aux_lv_windows;

static uint64_t aux_lv_now_us(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000U+ts.tv_nsec/1000U;
}

static uint64_t aux_lv_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static void aux_lv_render_start(lv_event_t*event){
	aux_lv_window*window=lv_event_get_user_data(event);
	struct timespec ts;
	if(!window||clock_gettime(CLOCK_MONOTONIC,&ts)<0)return;
	window->render_start_ms=(uint64_t)ts.tv_sec*1000U+(uint64_t)ts.tv_nsec/1000000U;
	window->render_start_valid=true;
}

static void aux_lv_render_stats(lv_event_t*event){
	aux_lv_window*window=lv_event_get_user_data(event);
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return;
	uint64_t now=(uint64_t)ts.tv_sec*1000000U+ts.tv_nsec/1000U;
	if(lv_event_get_code(event)==LV_EVENT_RENDER_START){
		if(!window->render_at)window->render_at=now;
	}else if(window->render_at){
		fprintf(stderr,"lvgl render: window=%u render_us=%llu\n",
			window->window_id,(unsigned long long)(now-window->render_at));
		window->render_at=0;
	}
}

static int aux_lv_dispatch_input_event(
	aux_lv_window*window,const struct window_event*event
);
static int aux_lv_dispatch_queued(aux_lv_window*window,bool skip_frames);
static int aux_lv_dispatch_transient_events(aux_lv_window*parent);
static void aux_lv_sync_pointer(aux_lv_window*window,bool pressed);
static void aux_lv_pointer_held(lv_timer_t*timer);
static void aux_lv_sync_keypad(aux_lv_window*window);
static lv_obj_t*aux_lv_window_pointer_object(aux_lv_window*window);
static bool aux_lv_press_should_cancel(aux_lv_window*window,bool release);
static void aux_lv_press_long_pressed(lv_event_t*event);
static lv_obj_t*aux_lv_window_focused(aux_lv_window*window);
static int aux_lv_window_move(
	aux_lv_window*window,gui_accessibility_direction direction,bool wrap
);
static int aux_lv_window_move_sequence(aux_lv_window*window,bool forward);
static int aux_lv_window_scroll_focused(
	aux_lv_window*window,int32_t dx,int32_t dy
);
static bool aux_lv_window_focused_scrollable(aux_lv_window*window);
static void aux_lv_window_rotary(aux_lv_window*window,int32_t value);
static int aux_lv_direct_buffer(aux_lv_window*window);

static uint64_t aux_lv_now_ns(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000000U+(uint64_t)ts.tv_nsec;
}

static int aux_lv_buffer_size(uint32_t width,uint32_t height,size_t*size){
	size_t stride;
	if(!width||!height||!size){errno=EINVAL;return -1;}
	if(width>(uint32_t)INT32_MAX||height>(uint32_t)INT32_MAX){errno=ERANGE;return -1;}
	if((size_t)width>SIZE_MAX/4U){errno=EOVERFLOW;return -1;}
	stride=(size_t)width*4U;
	if((size_t)height>SIZE_MAX/stride){errno=EOVERFLOW;return -1;}
	*size=(size_t)height*stride;
	if(*size>UINT32_MAX){errno=EOVERFLOW;return -1;}
	return 0;
}

static int aux_lv_buffers(aux_lv_window*window){
	lv_display_t*display=window->display;
	uint32_t width=(uint32_t)lv_display_get_horizontal_resolution(display);
	uint32_t height=(uint32_t)lv_display_get_vertical_resolution(display);
	uint8_t*old=window->partial,*next=NULL;
	size_t bytes;
	bool partial=window->partial_flush||
		lv_display_get_rotation(display)!=LV_DISPLAY_ROTATION_0;
	if(aux_lv_buffer_size(width,partial&&height>32U?32U:height,&bytes)<0)return -1;
	if(partial){
		next=malloc(bytes);
		if(!next)return -1;
		lv_display_set_buffers(display,next,NULL,(uint32_t)bytes,LV_DISPLAY_RENDER_MODE_PARTIAL);
	}else if(aux_lv_direct_buffer(window)<0)return -1;
	window->partial=next;
	window->partial_bytes=partial?(uint32_t)bytes:0;
	window->rotation=lv_display_get_rotation(display);
	free(old);
	return 0;
}

static void aux_lv_resolution_changed(lv_event_t*event){
	aux_lv_window*window=lv_event_get_user_data(event);
	if(window->alive&&window->client.mapping&&window->rotation!=lv_display_get_rotation(window->display)&&
		aux_lv_buffers(window)<0)window->alive=false;
}

int aux_lv_init(void){
	if(aux_lv_ready)return 0;
	lv_init();
	if(lv_anim_get_timer())lv_timer_set_period(lv_anim_get_timer(),15U);
	(void)aux_lv_gfx2d_init();
	aux_lv_timers_paused=false;
	aux_lv_clock_valid=false;
	aux_lv_ready=true;
	return 0;
}

void aux_lv_deinit(void){
	if(!aux_lv_ready)return;
	aux_lv_fonts_deinit();
	lv_deinit();
	aux_lv_timers_paused=false;
	aux_lv_clock_valid=false;
	aux_lv_ready=false;
}

void aux_lv_tick(uint32_t milliseconds){
	lv_tick_inc(milliseconds);
}

uint32_t aux_lv_timer_handler(void){
	if(aux_lv_timers_paused)return AUX_LV_IDLE_WAIT_MS;
	return lv_timer_handler();
}

uint32_t aux_lv_timer_next_ms(void){
	if(aux_lv_timers_paused)return AUX_LV_IDLE_WAIT_MS;
	uint32_t now=lv_tick_get();
	if(aux_lv_clock_valid){
		struct timespec ts;
		if(clock_gettime(CLOCK_MONOTONIC,&ts)==0){
			int64_t sec=(int64_t)ts.tv_sec-(int64_t)aux_lv_clock_at.tv_sec;
			int64_t nsec=(int64_t)ts.tv_nsec-(int64_t)aux_lv_clock_at.tv_nsec;
			int64_t dt=sec*1000LL+nsec/1000000LL;
			if(dt>0)now+=(uint32_t)(dt>AUX_LV_IDLE_WAIT_MS?AUX_LV_IDLE_WAIT_MS:dt);
		}
	}
	uint32_t best=LV_NO_TIMER_READY;
	for(lv_timer_t*t=lv_timer_get_next(NULL);t;t=lv_timer_get_next(t)){
		if(t->paused)continue;
		uint32_t elaps=now-t->last_run;
		uint32_t rem=elaps>=t->period?0U:t->period-elaps;
		if(rem<best)best=rem;
		if(best==0U)break;
	}
	return best;
}

static bool aux_lv_scene_timer_owned(const aux_lv_window*window,const lv_timer_t*timer){
	for(const aux_lv_scene_timer*entry=window?window->scene_timers:NULL;entry;entry=entry->next)
		if(entry->timer==timer)return true;
	return false;
}

static void aux_lv_scene_apply_timers(aux_lv_window*window,bool paused){
	for(aux_lv_scene_timer*entry=window?window->scene_timers:NULL;entry;entry=entry->next){
		if(!entry->timer)continue;
		if(paused){
			if(window->scene_timers_paused)continue;
			entry->saved_paused=lv_timer_get_paused(entry->timer);
			if(!entry->saved_paused)lv_timer_pause(entry->timer);
		}else if(!entry->saved_paused)lv_timer_resume(entry->timer);
	}
}

static aux_lv_scene_animation*aux_lv_scene_animation_find(
	const aux_lv_window*window,lv_anim_t*animation
){
	for(aux_lv_scene_animation*entry=window?window->scene_animations:NULL;entry;entry=entry->next)
		if(entry->animation==animation)return entry;
	return NULL;
}

/* Generic animations carry a display when their variable is not an object. */
static lv_display_t*aux_lv_scene_animation_display(lv_anim_t*animation){
	lv_obj_t*object;
	if(!animation||!animation->var)return NULL;
	if(animation->owner_display)return animation->owner_display;
	object=(lv_obj_t*)animation->var;
	if(lv_obj_is_valid(object))return lv_obj_get_display(object);
	return NULL;
}

static int aux_lv_scene_animation_record(
	aux_lv_window*window,lv_anim_t*animation,bool ambient_owned
){
	aux_lv_scene_animation*entry;
	if(aux_lv_scene_animation_find(window,animation))return 0;
	entry=calloc(1,sizeof(*entry));
	if(!entry){errno=ENOMEM;return -1;}
	entry->animation=animation;
	entry->saved_paused=animation->paused;
	entry->ambient_owned=ambient_owned;
	entry->next=window->scene_animations;
	window->scene_animations=entry;
	return 0;
}

static void aux_lv_scene_animation_prune_ambient(aux_lv_window*window){
	aux_lv_scene_animation**link=&window->scene_animations;
	while(*link){
		aux_lv_scene_animation*entry=*link;
		if(!entry->ambient_owned){link=&entry->next;continue;}
		*link=entry->next;
		free(entry);
	}
}

static void aux_lv_stop_animations(aux_lv_window*window){
	if(window&&window->disable_animations)lv_anim_delete_all();
}
static void aux_lv_flush(
	lv_display_t*display,const lv_area_t*area,uint8_t*px_map
){
	aux_lv_window*window=lv_display_get_user_data(display);
	gui_rect damage;
	lv_area_t physical;
	uint64_t begin=0,rendered=0,copied=0;
	if(!window||!window->alive||!area||!window->client.mapping){
		if(window)window->pending_damage_valid=false;
		lv_display_flush_ready(display);
		return;
	}
	bool defer_direct=!window->partial&&!lv_display_flush_is_last(display);
	if(window->profile)begin=aux_lv_now_us();
	if(!defer_direct&&aux_lv_gfx2d_flush(display)<0){
		window->pending_damage_valid=false;
		lv_display_flush_ready(display);
		return;
	}
	if(window->profile)rendered=aux_lv_now_us();
	if(area->x1<0||area->y1<0||area->x2<area->x1||area->y2<area->y1||
		area->x2>=lv_display_get_horizontal_resolution(display)||
		area->y2>=lv_display_get_vertical_resolution(display)){
		if(!defer_direct)window->pending_damage_valid=false;
		lv_display_flush_ready(display);
		return;
	}
	physical=*area;
	lv_display_rotate_area(display,&physical);
	if(defer_direct){
		damage=(gui_rect){
			.x=physical.x1,
			.y=physical.y1,
			.width=(uint32_t)(physical.x2-physical.x1+1),
			.height=(uint32_t)(physical.y2-physical.y1+1),
		};
		if(!window->pending_damage_valid){
			window->pending_damage=damage;
			window->pending_damage_valid=true;
		}else{
			int32_t x1=MIN(window->pending_damage.x,damage.x);
			int32_t y1=MIN(window->pending_damage.y,damage.y);
			int32_t x2=MAX(window->pending_damage.x+(int32_t)window->pending_damage.width,
				damage.x+(int32_t)damage.width);
			int32_t y2=MAX(window->pending_damage.y+(int32_t)window->pending_damage.height,
				damage.y+(int32_t)damage.height);
			window->pending_damage=(gui_rect){x1,y1,(uint32_t)(x2-x1),(uint32_t)(y2-y1)};
		}
		window->needs_present=window->frame_authority&&!window->skip_flush_damage;
		lv_display_flush_ready(display);
		return;
	}
	if(window->partial&&px_map&&area){
		uint8_t*dst_base=(uint8_t*)gui_window_client_pixels(&window->client);
		const uint8_t*src=px_map;
		const gui_window_info*info=&window->client.info;
		size_t stride,pixel_count,row_bytes;
		if(!dst_base||info->stride>SIZE_MAX||info->stride%sizeof(uint32_t)||
			info->height<window->height||
			info->stride/sizeof(uint32_t)<window->width||
			window->height>SIZE_MAX/(info->stride/sizeof(uint32_t))||
			(size_t)info->height*(size_t)(info->stride/sizeof(uint32_t))>
				gui_window_client_mapping_size(&window->client)/sizeof(uint32_t))
			goto flush_complete;
		stride=(size_t)info->stride/sizeof(uint32_t);
		pixel_count=(size_t)window->height*stride;
		row_bytes=(size_t)(area->x2-area->x1+1)*sizeof(uint32_t);
		if(row_bytes>SIZE_MAX/(size_t)(area->y2-area->y1+1))goto flush_complete;
		if((size_t)(area->y2-area->y1+1)*row_bytes>
				(size_t)window->partial_bytes)goto flush_complete;
		for(int32_t y=area->y1;y<=area->y2;y++){
			lv_display_rotation_t rotation=lv_display_get_rotation(display);
			if(rotation==LV_DISPLAY_ROTATION_0){
				size_t offset=(size_t)y*stride+(size_t)area->x1;
				if(offset>pixel_count||
					row_bytes/sizeof(uint32_t)>pixel_count-offset)
					break;
				memcpy(dst_base+offset*sizeof(uint32_t),src,row_bytes);
			}else for(int32_t x=area->x1;x<=area->x2;x++){
				uint32_t dx,dy;
				if(rotation==LV_DISPLAY_ROTATION_90){
					dx=(uint32_t)y;dy=window->height-(uint32_t)x-1U;
				}else if(rotation==LV_DISPLAY_ROTATION_180){
					dx=window->width-(uint32_t)x-1U;
					dy=window->height-(uint32_t)y-1U;
				}else{dx=window->width-(uint32_t)y-1U;dy=(uint32_t)x;}
				((uint32_t*)dst_base)[(size_t)dy*stride+dx]=
					((const uint32_t*)src)[x-area->x1];
			}
			src+=row_bytes;
		}
	}
flush_complete:
	if(window->profile)copied=aux_lv_now_us();
	damage=(gui_rect){
		.x=physical.x1,
		.y=physical.y1,
		.width=(uint32_t)(physical.x2-physical.x1+1),
		.height=(uint32_t)(physical.y2-physical.y1+1),
	};
	if(!window->partial&&window->pending_damage_valid){
		int32_t x1=MIN(window->pending_damage.x,damage.x);
		int32_t y1=MIN(window->pending_damage.y,damage.y);
		int32_t x2=MAX(window->pending_damage.x+(int32_t)window->pending_damage.width,
			damage.x+(int32_t)damage.width);
		int32_t y2=MAX(window->pending_damage.y+(int32_t)window->pending_damage.height,
			damage.y+(int32_t)damage.height);
		damage=(gui_rect){x1,y1,(uint32_t)(x2-x1),(uint32_t)(y2-y1)};
		window->pending_damage_valid=false;
	}
	/*
	 * DIRECT single-buffer waits with `while(flushing)` unless a wait cb
	 * exists. Mark ready before the damage call so a re-entered refresh cannot
	 * spin on this thread. PARTIAL copies into the window first.
	 */
	window->needs_present=window->frame_authority&&!window->skip_flush_damage;
	lv_display_flush_ready(display);
	if(window->needs_present){
		uint32_t bo=!window->partial?aux_lv_gfx2d_commit_bo(display):0U;
		if (bo) {
			aux_lv_gfx2d_expand_damage(display, &damage);
			int dr = gui_window_client_damage_bo(&window->client, &damage, bo, 0);
			aux_lv_gfx2d_swap_bo(display, dr == 0);
			if (dr < 0)
				(void)gui_window_client_damage(&window->client, &damage, 0);
		} else {
			(void)gui_window_client_damage(&window->client,&damage,0);
		}
	}
	if(window->profile){
		uint64_t end=aux_lv_now_us();
		window->profile_flushes++,window->profile_gpu_us+=rendered-begin;
		window->profile_copy_us+=copied-rendered,window->profile_damage_us+=end-copied;
		window->profile_total_us+=end-begin;
		if(end-window->profile_at>=1000000U){
			fprintf(stderr,"gfx2d flush: stamp_us=%llu id=%u elapsed_us=%llu flushes=%llu gpu_us=%llu copy_us=%llu damage_us=%llu total_us=%llu\n",
				(unsigned long long)end,window->client.id,(unsigned long long)(end-window->profile_at),
				(unsigned long long)window->profile_flushes,(unsigned long long)window->profile_gpu_us,
				(unsigned long long)window->profile_copy_us,(unsigned long long)window->profile_damage_us,
				(unsigned long long)window->profile_total_us);
			window->profile_at=end,window->profile_flushes=window->profile_gpu_us=0;
			window->profile_copy_us=window->profile_damage_us=window->profile_total_us=0;
		}
	}
}

static void aux_lv_flush_wait(lv_display_t*display){
	(void)display;
}

static void aux_lv_press_watch_clear(aux_lv_window*window){
	lv_obj_t*object;
	lv_event_dsc_t*long_dsc,*repeat_dsc;
	if(!window)return;
	object=window->press_object;
	long_dsc=window->press_long_dsc;
	repeat_dsc=window->press_long_repeat_dsc;
	window->press_object=NULL;
	window->press_long_dsc=NULL;
	window->press_long_repeat_dsc=NULL;
	window->press_long=false;
	if(object&&long_dsc&&lv_obj_is_valid(object))
		lv_obj_remove_event_dsc(object,long_dsc);
	if(object&&repeat_dsc&&lv_obj_is_valid(object))
		lv_obj_remove_event_dsc(object,repeat_dsc);
}

static void aux_lv_press_long_pressed(lv_event_t*event){
	aux_lv_window*window=lv_event_get_user_data(event);
	if(window&&window->pointer_pressed&&window->press_object&&
		lv_obj_is_valid(window->press_object))
		window->press_long=true;
}

static void aux_lv_pointer_park(aux_lv_window*window){
	if(!window)return;
	aux_lv_press_watch_clear(window);
	window->press_kind=AUX_LV_PRESS_NONE;
	window->pointer_pressed=false;
	window->pointer_active=false;
}

static bool aux_lv_press_takes_long(const lv_obj_t*object);

static void aux_lv_press_begin(aux_lv_window*window){
	aux_lv_press_watch_clear(window);
	window->press_x=window->pointer_x;
	window->press_y=window->pointer_y;
	window->press_tick=lv_tick_get();
	window->pointer_injected_cancelled=false;
	window->press_long=false;
	window->press_dragged=false;
	window->press_object=aux_lv_window_pointer_object(window);
	/* Only where a long press does something is it no click, however late the finger lifts. */
	if(!aux_lv_press_takes_long(window->press_object))return;
	window->press_long_dsc=lv_obj_add_event_cb(
		window->press_object,aux_lv_press_long_pressed,
		LV_EVENT_LONG_PRESSED,window
	);
	window->press_long_repeat_dsc=lv_obj_add_event_cb(
		window->press_object,aux_lv_press_long_pressed,
		LV_EVENT_LONG_PRESSED_REPEAT,window
	);
}

static bool aux_lv_press_has_event(
	const lv_obj_t*object,lv_event_code_t code
){
	lv_event_dsc_t*dsc;
	uint32_t filter,count;
	if(!object||!lv_obj_is_valid(object))return false;
	count=lv_obj_get_event_count((lv_obj_t*)object);
	for(uint32_t index=0;index<count;index++){
		dsc=lv_obj_get_event_dsc((lv_obj_t*)object,index);
		if(!dsc)continue;
		filter=dsc->filter&~LV_EVENT_PREPROCESS;
		if(filter==LV_EVENT_ALL||filter==code)return true;
	}
	return false;
}

/*
 * Whether a long press on object has a taker: itself, or what its events
 * bubble to. There a callback for every event, as for gestures, is none.
 */
static bool aux_lv_press_takes_long(const lv_obj_t*object){
	if(aux_lv_press_has_event(object,LV_EVENT_LONG_PRESSED)||
		aux_lv_press_has_event(object,LV_EVENT_LONG_PRESSED_REPEAT))return true;
	while(object&&lv_obj_is_valid(object)&&lv_obj_has_flag(object,LV_OBJ_FLAG_EVENT_BUBBLE)&&
		(object=lv_obj_get_parent(object)))
		for(uint32_t index=0;index<lv_obj_get_event_count((lv_obj_t*)object);index++){
			lv_event_dsc_t*dsc=lv_obj_get_event_dsc((lv_obj_t*)object,index);
			uint32_t filter=dsc?dsc->filter&~LV_EVENT_PREPROCESS:LV_EVENT_ALL;
			if(filter==LV_EVENT_LONG_PRESSED||filter==LV_EVENT_LONG_PRESSED_REPEAT)return true;
		}
	return false;
}

static bool aux_lv_press_is_clickable(const lv_obj_t*object){
	for(;object&&lv_obj_is_valid(object);object=lv_obj_get_parent((lv_obj_t*)object))
		if(lv_obj_has_flag((lv_obj_t*)object,LV_OBJ_FLAG_CLICKABLE)||
			aux_lv_press_has_event(object,LV_EVENT_CLICKED)||
			aux_lv_press_has_event(object,LV_EVENT_SHORT_CLICKED))return true;
	return false;
}

static bool aux_lv_press_has_pressing_handler(lv_obj_t*object){
	for(;object&&lv_obj_is_valid(object);
		object=lv_obj_get_parent(object)){
		if(aux_lv_press_has_event(object,LV_EVENT_PRESSING))return true;
		if(lv_obj_is_editable(object))return true;
	}
	return false;
}

static bool aux_lv_press_has_ancestor(
	const aux_lv_window*window,const lv_obj_t*object
){
	for(lv_obj_t*ancestor=window?window->press_object:NULL;
		ancestor&&lv_obj_is_valid(ancestor);ancestor=lv_obj_get_parent(ancestor))
		if(ancestor==object)return true;
	return false;
}

static lv_dir_t aux_lv_scrollable_direction(lv_obj_t*object){
	lv_dir_t direction;
	if(!object||!lv_obj_is_valid(object)||
		!lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))return LV_DIR_NONE;
	direction=lv_obj_get_scroll_dir(object);
	if(!(direction&LV_DIR_HOR)||(
		lv_obj_get_scroll_left(object)<=0&&lv_obj_get_scroll_right(object)<=0))
		direction=(lv_dir_t)(direction&~LV_DIR_HOR);
	if(!(direction&LV_DIR_VER)||(
		lv_obj_get_scroll_top(object)<=0&&lv_obj_get_scroll_bottom(object)<=0))
		direction=(lv_dir_t)(direction&~LV_DIR_VER);
	return direction;
}

static lv_dir_t aux_lv_press_scroll_directions(const aux_lv_window*window){
	lv_obj_t*object;
	lv_dir_t direction=LV_DIR_NONE;
	if(!window||!window->press_object||
		!lv_obj_is_valid(window->press_object))return LV_DIR_NONE;
	for(object=window->press_object;object&&lv_obj_is_valid(object);
		object=lv_obj_get_parent(object))
		direction|=aux_lv_scrollable_direction(object);
	if(window->pointer&&(object=lv_indev_get_scroll_obj(window->pointer))&&
		aux_lv_press_has_ancestor(window,object))
		direction|=lv_indev_get_scroll_dir(window->pointer);
	return direction;
}

static void aux_lv_press_note_drag(aux_lv_window*window){
	int32_t delta_x,delta_y,slop;
	if(!window||!window->pointer_pressed||window->press_dragged)return;
	delta_x=window->pointer_x-window->press_x;
	delta_y=window->pointer_y-window->press_y;
	if(delta_x<0)delta_x=-delta_x;
	if(delta_y<0)delta_y=-delta_y;
	slop=(int32_t)shell_prefs_scale(AUX_LV_CLICK_SLOP_DP,
		(uint32_t)lv_display_get_dpi(window->display));
	if(delta_x>slop||delta_y>slop)window->press_dragged=true;
}

static bool aux_lv_press_should_cancel(aux_lv_window*window,bool release){
	int32_t delta_x,delta_y,slop;
	lv_dir_t direction;
	lv_obj_t*object;
	if(!window||!window->pointer_pressed)return false;
	if(release&&window->press_long)return true;
	aux_lv_press_note_drag(window);
	delta_x=window->pointer_x-window->press_x;
	delta_y=window->pointer_y-window->press_y;
	if(delta_x<0)delta_x=-delta_x;
	if(delta_y<0)delta_y=-delta_y;
	slop=(int32_t)shell_prefs_scale(AUX_LV_CLICK_SLOP_DP,
		(uint32_t)lv_display_get_dpi(window->display));
	if(release&&window->press_dragged)return true;
	object=window->press_object;
	if(!aux_lv_press_is_clickable(object))return false;
	if(!release&&aux_lv_press_has_pressing_handler(object))return false;
	if(!release&&window->pointer&&lv_indev_get_scroll_obj(window->pointer))return false;
	direction=aux_lv_press_scroll_directions(window);
	if(!release&&direction!=LV_DIR_NONE)return false;
	if(delta_x>slop&&(direction&LV_DIR_HOR))delta_x=0;
	if(delta_y>slop&&(direction&LV_DIR_VER))delta_y=0;
	if(delta_x>slop||delta_y>slop)return true;
	object=aux_lv_window_pointer_object(window);
	if(!object)return true;
	if(release)return object!=window->press_object;
	for(lv_obj_t*ancestor=object;ancestor&&lv_obj_is_valid(ancestor);
		ancestor=lv_obj_get_parent(ancestor))
		if(ancestor==window->press_object)return false;
	for(lv_obj_t*ancestor=window->press_object;
		ancestor&&lv_obj_is_valid(ancestor);ancestor=lv_obj_get_parent(ancestor))
		if(ancestor==object)return false;
	return true;
}

static void aux_lv_press_release(aux_lv_window*window){
	int32_t delta_x=window->pointer_x-window->press_x;
	int32_t delta_y=window->pointer_y-window->press_y;
	int32_t slop=(int32_t)shell_prefs_scale(AUX_LV_CLICK_SLOP_DP,
		(uint32_t)lv_display_get_dpi(window->display));
	if(window->pointer&&lv_indev_get_scroll_obj(window->pointer)&&
		aux_lv_press_has_ancestor(window,lv_indev_get_scroll_obj(window->pointer))){
		aux_lv_press_watch_clear(window);
		return;
	}
	if(!aux_lv_press_is_clickable(window->press_object)){
		aux_lv_press_watch_clear(window);
		return;
	}
	if(aux_lv_window_pointer_object(window)!=window->press_object){
		aux_lv_press_watch_clear(window);
		return;
	}
	if(delta_x<0)delta_x=-delta_x;
	if(delta_y<0)delta_y=-delta_y;
	if(delta_x>slop||delta_y>slop){
		aux_lv_press_watch_clear(window);
		return;
	}
	window->click_pending=true;
	window->click_x=window->pointer_x;
	window->click_y=window->pointer_y;
	aux_lv_press_watch_clear(window);
}

static void aux_lv_read_pointer(aux_lv_window*window);

static void aux_lv_pointer_cancel(aux_lv_window*window,bool pressed){
	lv_obj_t*cancelled=window?window->press_object:NULL;
	aux_lv_pointer_park(window);
	if(!window||!window->pointer)return;
	if(!pressed){
		/*
		 * LVGL moves the hover only when a read finds another widget; a
		 * pointer that leaves the window takes it along by reading off it.
		 */
		window->pointer_x=-1,window->pointer_y=-1;
		aux_lv_read_pointer(window);
		return;
	}
	lv_indev_wait_release(window->pointer);
	aux_lv_sync_pointer(window,false);
	if(cancelled&&lv_obj_is_valid(cancelled)&&
		aux_lv_press_has_pressing_handler(cancelled))
		lv_obj_send_event(cancelled,LV_EVENT_PRESS_LOST,window->pointer);
}

static void aux_lv_pointer_read(lv_indev_t*indev,lv_indev_data_t*data){
	aux_lv_window*window=lv_indev_get_user_data(indev);
	if(!window||!window->pointer_active){
		data->point.x=window?window->pointer_x:0;
		data->point.y=window?window->pointer_y:0;
		data->state=LV_INDEV_STATE_RELEASED;
		return;
	}
	data->point.x=window->pointer_x;
	data->point.y=window->pointer_y;
	data->state=window->pointer_pressed?LV_INDEV_STATE_PRESSED:LV_INDEV_STATE_RELEASED;
}

static void aux_lv_keypad_read(lv_indev_t*indev,lv_indev_data_t*data){
	aux_lv_window*window=lv_indev_get_user_data(indev);
	if(!window){
		data->state=LV_INDEV_STATE_RELEASED;
		return;
	}
	data->key=window->last_key;
	data->state=window->key_pressed?LV_INDEV_STATE_PRESSED:LV_INDEV_STATE_RELEASED;
	if(!window->key_pressed)window->key_active=false;
}

static uint32_t aux_lv_map_letter(uint32_t code,bool upper){
	const char*letters;
	unsigned index;
	if(code>=KEY_Q&&code<=KEY_P){letters="qwertyuiop";index=code-KEY_Q;}
	else if(code>=KEY_A&&code<=KEY_L){letters="asdfghjkl";index=code-KEY_A;}
	else if(code>=KEY_Z&&code<=KEY_M){letters="zxcvbnm";index=code-KEY_Z;}
	else return 0;
	return (uint32_t)(upper?letters[index]-'a'+'A':letters[index]);
}

uint32_t aux_lv_key_text(uint32_t code,bool shift,bool caps_lock){
	static const char numbers[]="1234567890";
	static const char shifted_numbers[]="!@#$%^&*()";
	uint32_t letter=aux_lv_map_letter(code,shift!=caps_lock);
	if(letter)return letter;
	switch(code){
	case KEY_SPACE:return ' ';
	case KEY_MINUS:return shift?'_':'-';
	case KEY_EQUAL:return shift?'+':'=';
	case KEY_LEFTBRACE:return shift?'{':'[';
	case KEY_RIGHTBRACE:return shift?'}':']';
	case KEY_BACKSLASH:return shift?'|':'\\';
	case KEY_SEMICOLON:return shift?':':';';
	case KEY_APOSTROPHE:return shift?'"':'\'';
	case KEY_GRAVE:return shift?'~':'`';
	case KEY_COMMA:return shift?'<':',';
	case KEY_DOT:return shift?'>':'.';
	case KEY_SLASH:return shift?'?':'/';
	case KEY_KP0:return '0';
	case KEY_KP1:return '1';
	case KEY_KP2:return '2';
	case KEY_KP3:return '3';
	case KEY_KP4:return '4';
	case KEY_KP5:return '5';
	case KEY_KP6:return '6';
	case KEY_KP7:return '7';
	case KEY_KP8:return '8';
	case KEY_KP9:return '9';
	case KEY_KPDOT:return '.';
	case KEY_KPCOMMA:return ',';
	case KEY_KPSLASH:return '/';
	case KEY_KPASTERISK:return '*';
	case KEY_KPMINUS:return '-';
	case KEY_KPPLUS:return '+';
	case KEY_KPEQUAL:return '=';
	default:break;
	}
	if(code>=KEY_1&&code<=KEY_0)return (uint32_t)(shift?shifted_numbers[code-KEY_1]:numbers[code-KEY_1]);
	return 0;
}

static uint32_t aux_lv_map_key(const aux_lv_window*window,uint32_t code){
	bool shift=(window->modifiers&AUX_LV_MOD_SHIFT)!=0;
	switch(code){
	case KEY_ENTER:
	case KEY_KPENTER:return LV_KEY_ENTER;
	case KEY_ESC:return LV_KEY_ESC;
	case KEY_BACKSPACE:return LV_KEY_BACKSPACE;
	case KEY_TAB:return shift?LV_KEY_PREV:LV_KEY_NEXT;
	case KEY_LEFT:return LV_KEY_LEFT;
	case KEY_RIGHT:return LV_KEY_RIGHT;
	case KEY_UP:return LV_KEY_UP;
	case KEY_DOWN:return LV_KEY_DOWN;
	case KEY_VOLUMEUP:return window->map_volume_keys?LV_KEY_PREV:0;
	case KEY_VOLUMEDOWN:return window->map_volume_keys?LV_KEY_NEXT:0;
	case KEY_DELETE:return LV_KEY_DEL;
	case KEY_HOME:return LV_KEY_HOME;
	case KEY_END:return LV_KEY_END;
	default:return aux_lv_key_text(code,shift,window->caps_lock);
	}
}

static uint8_t aux_lv_modifier_for_key(uint32_t code){
	switch(code){
	case KEY_LEFTSHIFT:return AUX_LV_MOD_LEFT_SHIFT;
	case KEY_RIGHTSHIFT:return AUX_LV_MOD_RIGHT_SHIFT;
	case KEY_LEFTCTRL:return AUX_LV_MOD_LEFT_CTRL;
	case KEY_RIGHTCTRL:return AUX_LV_MOD_RIGHT_CTRL;
	case KEY_LEFTALT:return AUX_LV_MOD_LEFT_ALT;
	case KEY_RIGHTALT:return AUX_LV_MOD_RIGHT_ALT;
	case KEY_LEFTMETA:return AUX_LV_MOD_LEFT_META;
	case KEY_RIGHTMETA:return AUX_LV_MOD_RIGHT_META;
	default:return 0;
	}
}

/* Drops a held key: LVGL would take the release of an Enter or a gamepad's A for a click. */
static void aux_lv_key_cancel(aux_lv_window*window){
	if(window->key_active){
		lv_obj_t*focused=aux_lv_window_focused(window);
		lv_indev_wait_release(window->keypad);
		window->key_pressed=false;
		aux_lv_sync_keypad(window);
		/* Nothing tells the object: it would go on looking pressed. */
		if(focused)lv_obj_remove_state(focused,LV_STATE_PRESSED);
	}else window->key_pressed=false;
	window->key_active=false;
	window->last_key_code=0;
}

static void aux_lv_keyboard_reset(aux_lv_window*window){
	if(!window)return;
	window->modifiers=0;
	aux_lv_key_cancel(window);
}

static int aux_lv_direct_buffer(aux_lv_window*window){
	const gui_window_info*info=&window->client.info;
	uint64_t bytes=info->stride*window->height;
	if(info->stride>UINT16_MAX||bytes>UINT32_MAX||
		lv_draw_buf_init(&window->direct,window->width,window->height,
			LV_COLOR_FORMAT_ARGB8888,(uint32_t)info->stride,
			gui_window_client_pixels(&window->client),(uint32_t)bytes)!=LV_RESULT_OK){
		errno=EOVERFLOW;
		return -1;
	}
	lv_display_set_draw_buffers(window->display,&window->direct,NULL);
	lv_display_set_render_mode(window->display,LV_DISPLAY_RENDER_MODE_DIRECT);
	return 0;
}

static int aux_lv_reconfigure(aux_lv_window*window){
	for(unsigned attempt=0;attempt<AUX_LV_CONFIGURE_RETRIES;attempt++){
		gui_window_info planned;
		size_t need,stride,pixel_count;
		if(window->client.activity){
			if(!window_activity_draws(window->client.activity))return 0;
			lv_display_set_draw_buffers(window->display,NULL,NULL);
			if(gui_window_client_remap(&window->client)<0){
				aux_lv_window_set_refresh(window,window->refresh_requested);
				if(errno==EAGAIN||errno==ENODEV)return 0;
				goto fail;
			}
			planned=window->client.info;
		}else if(gui_window_client_get_info(&window->client,&planned)<0)goto fail;
		if(aux_lv_buffer_size(planned.width,planned.height,&need)<0)goto fail;
		if(planned.stride>SIZE_MAX||planned.stride%sizeof(uint32_t)){
			errno=EPROTO;
			goto fail;
		}
		stride=(size_t)planned.stride/sizeof(uint32_t);
		if(stride<planned.width||planned.height>SIZE_MAX/stride){errno=EPROTO;goto fail;}
		pixel_count=(size_t)planned.height*stride;
		if(!window->client.activity&&gui_window_client_remap(&window->client)<0){
			goto fail;
		}
		if(window->client.info.width!=planned.width||
			window->client.info.height!=planned.height||
			window->client.info.stride!=planned.stride||
			window->client.info.map_size!=planned.map_size){
			continue;
		}
		if(pixel_count>gui_window_client_mapping_size(&window->client)/sizeof(uint32_t)){
			errno=EPROTO;
			goto fail;
		}
		if(window->transparent)
			memset(gui_window_client_pixels(&window->client),0,pixel_count*sizeof(uint32_t));
		window->width=planned.width;
		window->height=planned.height;
		lv_display_set_resolution(
			window->display,(int32_t)window->width,(int32_t)window->height
		);
		if(!window->alive||aux_lv_buffers(window)<0)goto fail;
		if(window->client.activity){
			aux_lv_gfx2d_display_attach(window->display,&window->client);
			aux_lv_gfx2d_set_opaque(window->display,!window->transparent);
			aux_lv_window_set_refresh(window,window->refresh_requested);
		}
		lv_obj_invalidate((lv_obj_t*)lv_display_get_screen_active(window->display));
		aux_lv_tick(16);
		lv_refr_now(window->display);
		return 0;
	}
	errno=EAGAIN;
fail:
	window->alive=false;
	return -1;
}

/*
 * The local position is computed when the event is queued, against wherever
 * the window was then; the global one stays valid after the window moves.
 */
static void aux_lv_take_event_pointer(aux_lv_window*window,const struct window_event*event){
	window->pointer_x=(int32_t)event->input.local_x;
	window->pointer_y=(int32_t)event->input.local_y;
	window->pointer_global_x=event->input.global_x;
	window->pointer_global_y=event->input.global_y;
	window->pointer_global=true;
}

static void aux_lv_take_stylus_pointer(
	aux_lv_window*window,const struct window_event*event
){
	window->pointer_x=(int32_t)event->stylus.local_x;
	window->pointer_y=(int32_t)event->stylus.local_y;
	window->pointer_global_x=event->stylus.global_x;
	window->pointer_global_y=event->stylus.global_y;
	window->pointer_global=true;
}

static int aux_lv_handle_event(aux_lv_window*window,const struct window_event*event){
	switch(event->type){
	case WINDOW_EVENT_GESTURE:
		/* Back begin/progress/cancel/commit are consumed by the app observer. */
		return 0;
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_ENTER:
		if(window->press_kind!=AUX_LV_PRESS_NONE&&
			window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
		aux_lv_take_event_pointer(window,event);
		window->pointer_active=true;
		break;
	case WINDOW_EVENT_POINTER_LEAVE:
		if(window->press_kind!=AUX_LV_PRESS_NONE&&
			window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
		aux_lv_pointer_park(window);
		break;
	case WINDOW_EVENT_POINTER_BUTTON:
		if(window->press_kind!=AUX_LV_PRESS_NONE&&
			window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
		aux_lv_take_event_pointer(window,event);
		window->pointer_active=true;
		if(event->input.input_code==BTN_LEFT||event->input.input_code==BTN_TOUCH){
			bool down=event->input.input_value!=0;
			if(down){
				if(window->press_kind!=AUX_LV_PRESS_NONE&&
					window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
				window->press_kind=AUX_LV_PRESS_POINTER;
			}else if(window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
			if(down&&!window->pointer_pressed)aux_lv_press_begin(window);
			if(window->pointer_pressed&&!down){
				if(aux_lv_press_should_cancel(window,true))
					aux_lv_pointer_cancel(window,true);
				else aux_lv_press_release(window);
			}
			window->pointer_pressed=down;
			if(!down)window->press_kind=AUX_LV_PRESS_NONE;
		}
		break;
	case WINDOW_EVENT_POINTER_AXIS:
		if(window->press_kind!=AUX_LV_PRESS_NONE&&
			window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
		if(event->input.input_type&&event->input.input_type!=EV_REL)return 0;
		if(event->input.input_code!=REL_WHEEL&&
			event->input.input_code!=REL_WHEEL_HI_RES&&
			event->input.input_code!=REL_HWHEEL&&
			event->input.input_code!=REL_HWHEEL_HI_RES)return 0;
		aux_lv_take_event_pointer(window,event);
		window->pointer_active=true;
		break;
	case WINDOW_EVENT_POINTER_CANCEL:
		if(window->press_kind!=AUX_LV_PRESS_NONE&&
			window->press_kind!=AUX_LV_PRESS_POINTER)return 0;
		aux_lv_pointer_park(window);
		break;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(window->press_kind!=AUX_LV_PRESS_NONE)return 0;
		window->press_kind=AUX_LV_PRESS_TOUCH;
		window->touch_slot=event->input.slot;
		aux_lv_take_event_pointer(window,event);
		window->pointer_pressed=true;
		window->pointer_active=true;
		aux_lv_press_begin(window);
		break;
	case WINDOW_EVENT_TOUCH_MOTION:
		if(window->press_kind!=AUX_LV_PRESS_TOUCH||
			window->touch_slot!=event->input.slot)return 0;
		aux_lv_take_event_pointer(window,event);
		window->pointer_active=true;
		break;
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(window->press_kind!=AUX_LV_PRESS_TOUCH||
			window->touch_slot!=event->input.slot)return 0;
		aux_lv_take_event_pointer(window,event);
		if(window->pointer_pressed&&event->type==WINDOW_EVENT_TOUCH_UP){
			if(aux_lv_press_should_cancel(window,true))
				aux_lv_pointer_cancel(window,true);
			else aux_lv_press_release(window);
		}
		window->press_kind=AUX_LV_PRESS_NONE;
		window->pointer_pressed=false;
		window->pointer_active=false;
		break;
	case WINDOW_EVENT_STYLUS_DOWN:
		if(window->press_kind!=AUX_LV_PRESS_NONE)return 0;
		window->press_kind=AUX_LV_PRESS_STYLUS;
		window->touch_slot=event->stylus.slot;
		aux_lv_take_stylus_pointer(window,event);
		window->pointer_pressed=true;
		window->pointer_active=true;
		aux_lv_press_begin(window);
		break;
	case WINDOW_EVENT_STYLUS_MOTION:
		if(window->press_kind!=AUX_LV_PRESS_STYLUS||
			window->touch_slot!=event->stylus.slot)return 0;
		aux_lv_take_stylus_pointer(window,event);
		window->pointer_active=true;
		break;
	case WINDOW_EVENT_STYLUS_UP:
	case WINDOW_EVENT_STYLUS_CANCEL:
		if(window->press_kind!=AUX_LV_PRESS_STYLUS||
			window->touch_slot!=event->stylus.slot)return 0;
		aux_lv_take_stylus_pointer(window,event);
		if(window->pointer_pressed&&event->type==WINDOW_EVENT_STYLUS_UP){
			if(aux_lv_press_should_cancel(window,true))
				aux_lv_pointer_cancel(window,true);
			else aux_lv_press_release(window);
		}
		window->press_kind=AUX_LV_PRESS_NONE;
		window->pointer_pressed=false;
		window->pointer_active=false;
		break;
	case WINDOW_EVENT_CONFIGURE:
		if(!window->client.activity&&gui_window_client_event_replaces_buffer(&window->client,event)&&
			aux_lv_reconfigure(window)<0)return -1;
		break;
	case WINDOW_EVENT_DESTROYED:
		gui_window_client_eink_cancel(&window->client);
		window->alive=false;
		break;
	default:break;
	}
	return 1;
}

static int aux_lv_initial_buffer(aux_lv_window*window,const struct aux_lv_window_create*options){
	const gui_window_info*info=&window->client.info;
	size_t count;
	uint32_t*pixels;
	if(gui_window_client_map(&window->client)<0)return -1;
	if(info->stride>SIZE_MAX||info->stride%sizeof(uint32_t)||
		info->stride/sizeof(uint32_t)<options->width||info->height<options->height||
		(size_t)options->height*(size_t)(info->stride/sizeof(uint32_t))>
		gui_window_client_mapping_size(&window->client)/sizeof(uint32_t)){
		errno=EPROTO;
		return -1;
	}
	pixels=gui_window_client_pixels(&window->client);
	count=(size_t)options->height*(size_t)(info->stride/sizeof(uint32_t));
	/* A hidden window paints its first frame before showing. */
	if(options->no_input||options->transparent)memset(pixels,0,count*sizeof(uint32_t));
	else if(!options->start_hidden)
		for(size_t index=0;index<count;index++)pixels[index]=0xFF1E2430U;
	return 0;
}

aux_lv_window*aux_lv_window_create(const struct aux_lv_window_create*options){
	aux_lv_window*window;
	lv_group_t*previous_group;
	gui_window_create_options create;
	uint32_t format,id=0;
	gui_window_caps caps;
	bool uncached=false;
	size_t buffer_bytes;

	if(!options||!options->width||!options->height){errno=EINVAL;return NULL;}
	if(aux_lv_buffer_size(options->width,options->height,&buffer_bytes)<0)return NULL;
	if(aux_lv_init()<0)return NULL;
	previous_group=lv_group_get_default();
	window=calloc(1,sizeof(*window));
	if(!window)return NULL;
	window->wake_fd=-1;
	window->ui_monitor=options->monitor_ui;
	window->map_volume_keys=options->map_volume_keys;
	gui_window_client_init(&window->client);
	if(options->ops&&gui_window_client_set_ops(
		&window->client,options->ops,options->ops_opaque
	)<0)goto fail;
	if(gui_window_client_open(&window->client,options->output)<0)goto fail;
	if(gui_window_client_get_caps(&window->client,&caps)<0)goto fail;
	/*
	 * LVGL's LV_COLOR_FORMAT_ARGB8888 stores pixels as B,G,R,A in memory
	 * (lv_color32_t). That matches WINDOW_FORMAT_BGRA8888 on this platform,
	 * not WINDOW_FORMAT_ARGB8888 (A,R,G,B). Prefer BGRA so antialiased glyphs
	 * keep correct alpha instead of looking like missing letters.
	 */
	if(caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888))
		format=WINDOW_FORMAT_BGRA8888;
	else if(caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888))
		format=WINDOW_FORMAT_ARGB8888;
	else{errno=ENOTSUP;goto fail;}
	const char*gpu=getenv("AUX_LV_GFX2D");
	if(!gpu||strcmp(gpu,"0"))(void)gui_gfx2d_available(&window->client,&uncached);
	create=(gui_window_create_options){
		.flags=(options->start_hidden?0:WINDOW_CREATE_VISIBLE)|
			(options->no_input?WINDOW_CREATE_NO_INPUT:0)|
			(options->no_keyboard_focus?WINDOW_CREATE_NO_KEYBOARD_FOCUS:0)|
			(options->activity?WINDOW_CREATE_ACTIVITY:0)|
			(options->secure_input?WINDOW_CREATE_SECURE_INPUT:0)|
			(uncached?WINDOW_CREATE_UNCACHED:0),
		.id=WINDOW_UAPI_ID_AUTO,
		.role=options->role,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=options->x,
		.y=options->y,
		.width=options->width,
		.height=options->height,
		.application=options->application,
		.border_width=options->decorated?WM_BORDER_WIDTH:0,
		.format=format,
		.border_argb=options->decorated?WM_BORDER_INACTIVE_ARGB:0,
		/* Keep alpha-capable windows off the compositor's opaque fast path. */
		.opacity=options->transparent?UINT8_MAX-1U:UINT8_MAX,
		.monitor_ui=options->monitor_ui,
		.capabilities=options->capabilities,
		.cookie=1,
	};
	if(gui_window_client_create(&window->client,&create,&id)<0)goto fail;
	if(options->title&&(caps.features&WINDOW_FEATURE_TITLE)&&
		gui_window_client_set_title(&window->client,options->title)<0)goto fail;
	if(!options->activity&&aux_lv_initial_buffer(window,options)<0)goto fail;
	window->window_id=id;
	window->width=options->width;
	window->height=options->height;
	window->event_observer=options->event_observer;
	window->event_opaque=options->event_opaque;
	window->present_observer=options->present_observer;
	window->present_opaque=options->present_opaque;
	window->transient_wm_managed=options->ops==NULL;
	window->transparent=options->transparent;
	window->disable_animations=options->disable_animations;
	window->alive=true;
	if(options->eink_policy&&gui_window_client_set_output_eink(&window->client,true)<0)
		goto fail;
	window->input_enabled=!options->no_input;
	window->frame_authority=true;
	window->screen_on=!options->start_hidden;
	window->refresh_period_ms=LV_DEF_REFR_PERIOD;
	const char*profile=getenv("AUX_LV_GFX2D_PROFILE");
	window->profile=profile&&strcmp(profile,"0");
	if(window->profile)window->profile_at=aux_lv_now_us();
	aux_lv_pointer_park(window);
	if(!options->start_hidden)
		(void)gui_window_client_present(&window->client,true,0,NULL);

	window->display=lv_display_create((int32_t)options->width,(int32_t)options->height);
	if(!window->display){errno=ENOMEM;goto fail;}
	lv_display_set_user_data(window->display,window);
	lv_display_add_event_cb(window->display,aux_lv_render_start,LV_EVENT_RENDER_START,window);
	const char*render_stats=getenv("AUX_LV_RENDER_STATS");
	if(render_stats&&strcmp(render_stats,"0")){
		lv_display_add_event_cb(window->display,aux_lv_render_stats,LV_EVENT_RENDER_START,window);
		lv_display_add_event_cb(window->display,aux_lv_render_stats,LV_EVENT_RENDER_READY,window);
	}
	if(!options->activity){
		aux_lv_gfx2d_display_attach(window->display,&window->client);
		aux_lv_gfx2d_set_opaque(window->display,!window->transparent);
		window->gpu_enabled=aux_lv_gfx2d_active((void*)window->display);
	}
	lv_display_set_color_format(window->display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_dpi(
		window->display,(int32_t)(options->dpi?options->dpi:LV_DPI_DEF)
	);
	lv_display_set_flush_cb(window->display,aux_lv_flush);
	lv_display_set_flush_wait_cb(window->display,aux_lv_flush_wait);
	window->partial_flush=options->partial_flush;
	window->eink_policy=options->eink_policy;
	window->secure_input=options->secure_input;
	if(!options->activity&&aux_lv_buffers(window)<0)goto fail;
	lv_display_add_event_cb(window->display,aux_lv_resolution_changed,
		LV_EVENT_RESOLUTION_CHANGED,window);
	aux_lv_window_set_refresh(window,options->activity||!options->start_hidden);
	aux_lv_fonts_apply(window->display);

	if(!options->no_input){
		uint32_t slop = shell_prefs_scale(10U, options->dpi ? options->dpi :
						  shell_prefs_ui_dpi());

		if (slop < 10U)
			slop = 10U;
		if (slop > 48U)
			slop = 48U;
		window->pointer=lv_indev_create();
		if(!window->pointer){errno=ENOMEM;goto fail;}
		lv_indev_set_type(window->pointer,LV_INDEV_TYPE_POINTER);
		lv_indev_set_read_cb(window->pointer,aux_lv_pointer_read);
		lv_indev_set_display(window->pointer,window->display);
		lv_indev_set_user_data(window->pointer,window);
		lv_indev_set_scroll_limit(window->pointer, (uint8_t)slop);
		{
			lv_timer_t*timer=lv_indev_get_read_timer(window->pointer);
			if(timer){
				lv_timer_set_cb(timer,aux_lv_pointer_held);
				lv_timer_pause(timer);
			}
		}
		lv_indev_set_long_press_time(window->pointer,AUX_LV_LONG_PRESS_MS);
		if(!options->own_accessibility&&
			!(window->accessibility=aux_lv_accessibility_create(options->title)))goto fail;
	}

	if(!options->disable_keypad&&!options->no_input){
		window->group=lv_group_create();
		if(!window->group){errno=ENOMEM;goto fail;}
		lv_group_set_default(window->group);
		window->keypad=lv_indev_create();
		if(!window->keypad){errno=ENOMEM;goto fail;}
		lv_indev_set_type(window->keypad,LV_INDEV_TYPE_KEYPAD);
		lv_indev_set_read_cb(window->keypad,aux_lv_keypad_read);
		lv_indev_set_display(window->keypad,window->display);
		lv_indev_set_user_data(window->keypad,window);
		lv_indev_set_group(window->keypad,window->group);
		{
			lv_timer_t*timer=lv_indev_get_read_timer(window->keypad);
			if(timer)lv_timer_pause(timer);
		}
	}else lv_group_set_default(NULL);
	window->next=aux_lv_windows;
	aux_lv_windows=window;
	return window;

fail:
	{
		int saved=errno;
		if(window->group&&lv_group_get_default()==window->group)
			lv_group_set_default(previous_group);
		aux_lv_window_destroy(window);
		errno=saved;
		return NULL;
	}
}

void aux_lv_window_destroy(aux_lv_window*window){
	aux_lv_window**entry;
	aux_lv_window*child;
	aux_lv_window_destroy_observer destroy_observer;
	void*destroy_opaque;
	if(!window||window->destroying)return;
	/* Mark the object dead before LVGL deletion can dispatch callbacks. */
	window->destroying=true;
	if(window->retire_observer)window->retire_observer(window->retire_opaque);
	window->alive=false;
	for(entry=&aux_lv_windows;*entry&&*entry!=window;entry=&(*entry)->next);
	if(*entry)*entry=window->next;
	for(;;){
		for(child=aux_lv_windows;child&&child->transient_parent!=window;child=child->next);
		if(!child)break;
		aux_lv_window_destroy(child);
	}
	if(window->transient_parent&&window->transient_parent->modal_children)
		window->transient_parent->modal_children--;
	destroy_observer=window->destroy_observer;
	destroy_opaque=window->destroy_opaque;
	window->destroy_observer=NULL,window->destroy_opaque=NULL;
	if(window->pointer){
		lv_indev_delete(window->pointer);
		window->pointer=NULL;
	}
	if(window->keypad){
		lv_indev_delete(window->keypad);
		window->keypad=NULL;
	}
	if(window->group){
		lv_group_delete(window->group);
		window->group=NULL;
	}
	if(window->display){
		aux_lv_gfx2d_display_destroy(window->display);
		lv_display_delete(window->display);
		window->display=NULL;
	}
	while(window->scene_timers){
		aux_lv_scene_timer*entry=window->scene_timers;
		window->scene_timers=entry->next;
		free(entry);
	}
	while(window->scene_animations){
		aux_lv_scene_animation*entry=window->scene_animations;
		window->scene_animations=entry->next;
		free(entry);
	}
	gui_window_client_close(&window->client);
	aux_lv_accessibility_destroy(window->accessibility);
	free(window->partial);
	if(destroy_observer)destroy_observer(destroy_opaque);
	/* An observer may destroy the window while present or poll still holds it. */
	if(!window->callers)free(window);
}

gui_window_client*aux_lv_window_client(aux_lv_window*window){
	return window?&window->client:NULL;
}

aux_lv_window*aux_lv_window_for_display(void*display){
	if (!display)
		display = lv_display_get_default();
	for(aux_lv_window*window=aux_lv_windows;window;window=window->next)
		if(window->display==display&&window->alive)return window;
	return NULL;
}

int aux_lv_window_set_secure_input(aux_lv_window*window,bool secure){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->secure_input==secure&&!window->secure_input_unsynced)return 0;
	if(!window->client.created){window->secure_input=secure;return 0;}
	/* Injected input stays out of this window even when the kernel could not be told. */
	if(secure)window->secure_input=true;
	window->secure_input_unsynced=true;
	if(gui_window_client_set_secure_input(&window->client,secure,0)<0)
		return -1;
	window->secure_input=secure;
	window->secure_input_unsynced=false;
	return 0;
}

int aux_lv_window_set_map_volume_keys(aux_lv_window*window,bool map){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->map_volume_keys=map;
	return 0;
}

int aux_lv_window_set_transient(aux_lv_window*window,aux_lv_window*parent,bool modal){
	char path[GUI_WINDOW_PATH_MAX];
	unsigned depth=0;
	if(!window||!window->alive||(!parent&&modal)||
		(parent&&(!parent->alive||parent==window))){errno=EINVAL;return -1;}
	for(aux_lv_window*ancestor=parent;ancestor;ancestor=ancestor->transient_parent){
		if(ancestor==window){errno=ELOOP;return -1;}
		if(++depth>=64U){errno=ELOOP;return -1;}
	}
	if(window->transient_parent==parent&&window->transient_modal==modal)return 0;
	if(window->transient_wm_managed){
		if(gui_wm_client_path(
			window->client.caps.output_index,path,sizeof(path)
		)<0)return -1;
		if(gui_wm_client_set_transient(
			path,window->window_id,parent?parent->window_id:0,modal
		)<0)return -1;
	}
	if(window->transient_parent&&window->transient_parent->modal_children)
		window->transient_parent->modal_children--;
	window->transient_parent=parent;
	window->transient_modal=parent&&modal;
	if(parent&&modal)parent->modal_children++;
	return 0;
}

int aux_lv_window_set_destroy_observer(
	aux_lv_window*window,aux_lv_window_destroy_observer observer,void*opaque
){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->destroy_observer=observer,window->destroy_opaque=opaque;
	return 0;
}

int aux_lv_window_set_retire_observer(
	aux_lv_window*window,aux_lv_window_retire_observer observer,void*opaque
){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->retire_observer=observer,window->retire_opaque=opaque;
	return 0;
}

int aux_lv_window_set_input_observer(
	aux_lv_window*window,aux_lv_window_event_observer observer,void*opaque
){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->input_observer=observer,window->input_opaque=opaque;
	return 0;
}

int aux_lv_window_set_poll_observer(
	aux_lv_window*window,aux_lv_window_poll_observer observer,void*opaque
){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->poll_observer=observer,window->poll_opaque=opaque;
	return 0;
}

int aux_lv_window_set_wake_fd(aux_lv_window *window, int fd)
{
	if (!window || !window->alive || fd < -1) {
		errno = EINVAL;
		return -1;
	}
	if (fd >= 0 && !window->client.ops->wait_wake) {
		errno = ENOTSUP;
		return -1;
	}
	window->wake_fd = fd;
	return 0;
}

/* A kernel that does not know it, or a window with a border: the buffer is read as before. */
static bool aux_lv_window_solid_refused(int error){
	return error==ENOENT||error==ENOTSUP;
}

/* After every frame, which ends what was said of the one before; not again for a buffer it was refused for. */
static void aux_lv_window_declare_solid(aux_lv_window*window){
	int saved=errno;
	if(!window->solid||window->needs_present||
		(window->solid_refused&&window->solid_refused==window->client.info.generation))return;
	window->solid_declared=gui_window_client_set_solid(&window->client,&window->solid_argb)==0;
	if(!window->solid_declared&&aux_lv_window_solid_refused(errno))
		window->solid_refused=window->client.info.generation;
	errno=saved;
}

int aux_lv_window_set_solid(aux_lv_window*window,const uint32_t*argb){
	bool declared;
	if(!window||!window->alive){errno=EINVAL;return -1;}
	declared=window->solid_declared;
	window->solid_declared=false;
	window->solid_refused=0;
	window->solid=argb!=NULL;
	if(argb){
		window->solid_argb=*argb;
		aux_lv_window_declare_solid(window);
		return 0;
	}
	return !declared||gui_window_client_set_solid(&window->client,NULL)==0||
		aux_lv_window_solid_refused(errno)?0:-1;
}

static void aux_lv_window_sync_accessibility(aux_lv_window*window);

int aux_lv_window_set_accessibility_suspended(
	aux_lv_window*window,bool suspended
){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->accessibility_suspended=suspended;
	if(!suspended)aux_lv_window_sync_accessibility(window);
	return 0;
}

void*aux_lv_window_display(aux_lv_window*window){
	return window?window->display:NULL;
}

uint32_t aux_lv_window_id(const aux_lv_window*window){
	return window?window->window_id:0;
}

bool aux_lv_window_alive(const aux_lv_window*window){
	return window&&window->alive;
}

bool aux_lv_window_ui_monitor(const aux_lv_window*window){
	return window&&window->ui_monitor;
}

void*aux_lv_window_screen(aux_lv_window*window){
	return window&&window->display?lv_display_get_screen_active(window->display):NULL;
}

int aux_lv_window_refresh_rect(aux_lv_window*window,const gui_rect*rect){
	gui_rect bounds,clipped;
	lv_obj_t*screen;
	lv_area_t area;
	bool invalidation_enabled;
	if(!window||!window->alive||!window->display||!rect){errno=EINVAL;return -1;}
	bounds=(gui_rect){0,0,window->width,window->height};
	if(!gui_rect_intersect(&bounds,rect,&clipped))return 0;
	screen=lv_display_get_screen_active(window->display);
	if(!screen){errno=EINVAL;return -1;}
	area=(lv_area_t){
		.x1=clipped.x,
		.y1=clipped.y,
		.x2=clipped.x+(int32_t)clipped.width-1,
		.y2=clipped.y+(int32_t)clipped.height-1,
	};
	invalidation_enabled=lv_display_is_invalidation_enabled(window->display);
	if(!invalidation_enabled)lv_display_enable_invalidation(window->display,true);
	lv_obj_invalidate_area(screen,&area);
	lv_refr_now(window->display);
	if(!invalidation_enabled)lv_display_enable_invalidation(window->display,false);
	return aux_lv_window_present(window);
}

/* A blinking cursor or a spinner never ends, so an animation holds the tree back only for a while. */
static bool aux_lv_animation_holds_accessibility(aux_lv_window*window){
	uint64_t now;
	if(!lv_anim_count_running()){
		window->accessibility_held=false;
		return false;
	}
	now=aux_lv_now_ms();
	if(!window->accessibility_held){
		window->accessibility_held=true;
		window->accessibility_held_ms=now;
	}
	if(now-window->accessibility_held_ms<AUX_LV_ACCESSIBILITY_HOLD_MS)return true;
	window->accessibility_held=false;
	return false;
}

/*
 * Reads the tree again once it is due. A tree that cannot be published
 * leaves the window as it is: the pixels went out, and the next read retries.
 */
static void aux_lv_window_sync_accessibility(aux_lv_window*window){
	lv_obj_t*screen;
	int saved=errno;
	if(!window->accessibility||!window->display||window->accessibility_suspended)return;
	if (window->present_cookie > 1U &&
	    (aux_lv_animation_holds_accessibility(window) ||
	     (window->pointer && (window->pointer_pressed ||
				  lv_indev_get_scroll_obj(window->pointer))) ||
	     (window->last_input_valid &&
	      aux_lv_now_ms() - window->last_input_ms <
		AUX_LV_ACCESSIBILITY_INPUT_QUIET_MS)))
		return;
	aux_lv_accessibility_set_focus_available(window->accessibility,window->group!=NULL);
	if((screen=lv_display_get_screen_active(window->display)))
		(void)aux_lv_accessibility_sync(window->accessibility,screen,&window->client,false);
	errno=saved;
}

static int aux_lv_window_present_error(aux_lv_window*window){
	struct timespec now={0};
	uint64_t milliseconds;
	int saved=errno;
	if(saved==EAGAIN||saved==EBUSY){
		window->needs_present=true;
		return 0;
	}
	if(saved!=ETIMEDOUT)return -1;
	window->needs_present=true;
	if(window->present_timeouts<AUX_LV_PRESENT_TIMEOUT_LIMIT)window->present_timeouts++;
	clock_gettime(CLOCK_MONOTONIC,&now);
	milliseconds=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
	if(milliseconds>=window->present_timeout_log_at||
		window->present_timeouts==AUX_LV_PRESENT_TIMEOUT_LIMIT){
		fprintf(stderr,"lvgl-window: window %u Present timed out (%u/%u)\n",
			window->window_id,window->present_timeouts,AUX_LV_PRESENT_TIMEOUT_LIMIT);
		window->present_timeout_log_at=milliseconds+AUX_LV_PRESENT_LOG_MS;
	}
	errno=saved;
	return window->present_timeouts<AUX_LV_PRESENT_TIMEOUT_LIMIT?0:-1;
}

bool aux_lv_window_needs_present(const aux_lv_window *window)
{
	return window && window->needs_present;
}

void aux_lv_window_set_continuous_frame(aux_lv_window *window, bool enabled)
{
	if (window)
		window->continuous_frame = enabled;
}

int aux_lv_window_scroll_rect(
	aux_lv_window *window, int32_t x, int32_t y,
	uint32_t width, uint32_t height, int32_t dy
)
{
	if (!window || !window->alive || !window->display || window->partial) {
		errno = ENOTSUP;
		return -1;
	}
	return aux_lv_gfx2d_scroll_rect(window->display, x, y, width, height, dy);
}

int aux_lv_window_present(aux_lv_window*window){
	uint64_t frame=0;
	struct timespec now;
	int result=0;
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->client.activity&&!window->client.mapping)return 0;
	if(!window->frame_authority){window->needs_present=false;return 0;}
	if(!window->needs_present){
		aux_lv_window_sync_accessibility(window);
		return 0;
	}
	/* A failed scanout may have consumed its damage; upload the retained frame again. */
	if(window->present_interval_ms&&window->present_at_valid){
		uint64_t now_ms,elapsed;
		clock_gettime(CLOCK_MONOTONIC,&now);
		now_ms=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
		elapsed=now_ms>=window->present_at_ms?now_ms-window->present_at_ms:0;
		if(elapsed<window->present_interval_ms)return 0;
	}
	if(!++window->present_cookie)++window->present_cookie;
	if(gui_window_client_present(&window->client,window->present_timeouts!=0,
		window->present_cookie,&frame)<0&&
		errno!=EINPROGRESS)
		return aux_lv_window_present_error(window);
	clock_gettime(CLOCK_MONOTONIC,&now);
	window->present_at_ms=(uint64_t)now.tv_sec*1000U+
		(uint64_t)now.tv_nsec/1000000U;
	window->present_at_valid=true;
	window->present_timeouts=0;
	window->needs_present=false;
	aux_lv_window_declare_solid(window);
	/* Publish this frame first, so the callback sees a current accessible tree. */
	aux_lv_accessibility_invalidate(window->accessibility);
	aux_lv_window_sync_accessibility(window);
	if(window->present_observer){
		window->callers++;
		window->present_observer(window->present_opaque,window,frame);
		result=window->destroying?AUX_LV_WINDOW_DESTROYED:0;
		if(!--window->callers&&window->destroying)free(window);
	}
	return result;
}

int aux_lv_window_present_full(aux_lv_window*window){
	uint64_t frame=0;
	struct timespec now;
	int result=0;
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->client.activity&&!window->client.mapping)return 0;
	if(!window->frame_authority){errno=ESTALE;return -1;}
	if(window->present_interval_ms&&window->present_at_valid){
		uint64_t now_ms,elapsed;
		clock_gettime(CLOCK_MONOTONIC,&now);
		now_ms=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
		elapsed=now_ms>=window->present_at_ms?now_ms-window->present_at_ms:0;
		if(elapsed<window->present_interval_ms)return 0;
	}
	if(!++window->present_cookie)++window->present_cookie;
	if(gui_window_client_present(&window->client,true,window->present_cookie,&frame)<0&&errno!=EINPROGRESS)
		return aux_lv_window_present_error(window);
	clock_gettime(CLOCK_MONOTONIC,&now);
	window->present_at_ms=(uint64_t)now.tv_sec*1000U+
		(uint64_t)now.tv_nsec/1000000U;
	window->present_at_valid=true;
	window->present_timeouts=0;
	window->needs_present=false;
	aux_lv_window_declare_solid(window);
	aux_lv_accessibility_invalidate(window->accessibility);
	aux_lv_window_sync_accessibility(window);
	if(window->present_observer){
		window->callers++;
		window->present_observer(window->present_opaque,window,frame);
		result=window->destroying?AUX_LV_WINDOW_DESTROYED:0;
		if(!--window->callers&&window->destroying)free(window);
	}
	return result;
}

int aux_lv_window_present_ambient(aux_lv_window*window){
	bool authority;
	int result;
	if(!window||!window->alive){errno=EINVAL;return -1;}
	authority=window->frame_authority;
	window->frame_authority=true;
	result=aux_lv_window_present_full(window);
	window->frame_authority=authority;
	return result;
}

void aux_lv_window_inject_pointer(
	aux_lv_window*window,int32_t x,int32_t y,bool pressed
){
	bool was_pressed,was_cancelled,changed;
	if(!window||!window->alive)return;
	if(window->press_kind==AUX_LV_PRESS_TOUCH)return;
	if(window->wake_pointer_held){
		window->wake_pointer_held=pressed;
		return;
	}
	if(!window->input_enabled){
		if(pressed&&window->input_observer){
			struct window_event event={
				.type=WINDOW_EVENT_POINTER_BUTTON,
				.input={.input_code=BTN_LEFT,.input_value=1},
			};
			window->wake_pointer_held=true;
			window->input_observer(window->input_opaque,window,&event);
		}
		return;
	}
	if(x<0)x=0;
	else if((uint32_t)x>=window->width)x=(int32_t)window->width-1;
	if(y<0)y=0;
	else if((uint32_t)y>=window->height)y=(int32_t)window->height-1;
	was_cancelled=window->pointer_injected_cancelled;
	was_pressed=window->pointer_pressed||was_cancelled;
	changed=window->pointer_x!=x||window->pointer_y!=y;
	window->pointer_x=x;
	window->pointer_y=y;
	window->pointer_global=false;
	window->pointer_active=true;
	if(pressed&&!was_pressed){
		aux_lv_press_begin(window);
		window->press_kind=AUX_LV_PRESS_POINTER;
		window->pointer_pressed=true;
	}
	if(!pressed&&was_pressed&&!was_cancelled&&window->pointer_pressed){
		if(aux_lv_press_should_cancel(window,true)){
			aux_lv_pointer_cancel(window,true);
			window->pointer_injected_cancelled=true;
		}else aux_lv_press_release(window);
	}
	if(!pressed){
		window->press_kind=AUX_LV_PRESS_NONE;
		window->pointer_pressed=false;
		window->pointer_injected_cancelled=false;
	}else if(window->pointer_injected_cancelled){
		window->press_kind=AUX_LV_PRESS_NONE;
		window->pointer_pressed=false;
	}else{
		window->press_kind=AUX_LV_PRESS_POINTER;
		window->pointer_pressed=true;
	}
	if(window->pointer&&!window->pointer_injected_cancelled&&
		(changed||pressed!=was_pressed))
		aux_lv_sync_pointer(window,pressed);
	if(pressed&&!window->pointer_injected_cancelled&&window->pointer_pressed&&
		aux_lv_press_should_cancel(window,false)){
		aux_lv_pointer_cancel(window,true);
		window->pointer_injected_cancelled=true;
	}
	window->pointer_active=true;
}

static lv_obj_t*aux_lv_window_pointer_object(aux_lv_window*window){
	lv_point_t point={.x=window->pointer_x,.y=window->pointer_y};
	lv_obj_t*object;
	if((object=lv_indev_search_obj(lv_display_get_layer_sys(window->display),&point)))return object;
	if((object=lv_indev_search_obj(lv_display_get_layer_top(window->display),&point)))return object;
	if((object=lv_indev_search_obj(lv_display_get_screen_active(window->display),&point)))return object;
	return lv_indev_search_obj(lv_display_get_layer_bottom(window->display),&point);
}

static int32_t aux_lv_window_axis_pixels(aux_lv_window*window,uint16_t code,int32_t value){
	/* A notch scrolls as far as the rest of the UI is scaled. */
	int64_t pixels=(int64_t)value*shell_prefs_scale(AUX_LV_WHEEL_STEP,(uint32_t)lv_display_get_dpi(window->display));
	if(code==REL_WHEEL_HI_RES||code==REL_HWHEEL_HI_RES){
		pixels/=AUX_LV_WHEEL_HI_RES_UNITS;
		if(!pixels&&value)pixels=value>0?1:-1;
	}
	if(pixels>INT32_MAX)return INT32_MAX;
	if(pixels<INT32_MIN)return INT32_MIN;
	return (int32_t)pixels;
}

static bool aux_lv_window_focused_scrollable(aux_lv_window*window){
	lv_obj_t*object=aux_lv_window_focused(window);
	for(;object;object=lv_obj_get_parent(object)){
		if(!lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))continue;
		lv_obj_update_layout(object);
		if(lv_obj_get_scroll_top(object)||lv_obj_get_scroll_bottom(object))return true;
	}
	return false;
}

static void aux_lv_window_rotary(aux_lv_window*window,int32_t value){
	int64_t count;
	bool forward;
	if(!window||!window->accessibility||!value)return;
	if(aux_lv_window_focused_scrollable(window)){
		int32_t pixels=aux_lv_window_axis_pixels(window,REL_DIAL,value);
		/* Positive crown motion advances through a list, toward its end. */
		if(aux_lv_window_scroll_focused(window,0,-pixels)>0)return;
	}
	forward=value>0;
	count=value>0?(int64_t)value:-(int64_t)value;
	/* A malformed device report must not monopolize the UI loop. */
	if(count>1024)count=1024;
	while(count--&&(aux_lv_window_move_sequence(window,forward)>0));
}

void aux_lv_window_inject_pointer_axis(
	aux_lv_window*window,uint16_t code,int32_t value
){
	lv_obj_t*object;
	lv_dir_t direction;
	int32_t pixels,before;
	bool horizontal;
	if(!window||!window->alive||!window->pointer||!value||
		(window->press_kind!=AUX_LV_PRESS_NONE&&
		 window->press_kind!=AUX_LV_PRESS_POINTER))return;
	horizontal=code==REL_HWHEEL||code==REL_HWHEEL_HI_RES;
	if(!horizontal&&code!=REL_WHEEL&&code!=REL_WHEEL_HI_RES)return;
	pixels=aux_lv_window_axis_pixels(window,code,value);
	if(!pixels)return;
	if(!window->pointer_active&&aux_lv_window_scroll_focused(
		window,horizontal?pixels:0,horizontal?0:pixels
	)>0)return;
	window->pointer_active=true;
	aux_lv_sync_pointer(window,window->pointer_pressed);
	for(object=aux_lv_window_pointer_object(window);object;object=lv_obj_get_parent(object)){
		if(!lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))continue;
		direction=lv_obj_get_scroll_dir(object);
		if(horizontal){
			if(!(direction&LV_DIR_HOR))continue;
			before=lv_obj_get_scroll_x(object);
			lv_obj_scroll_by_bounded(object,pixels,0,LV_ANIM_OFF);
			if(lv_obj_get_scroll_x(object)!=before)return;
		}else{
			if(!(direction&LV_DIR_VER))continue;
			before=lv_obj_get_scroll_y(object);
			lv_obj_scroll_by_bounded(object,0,pixels,LV_ANIM_OFF);
			if(lv_obj_get_scroll_y(object)!=before)return;
		}
	}
	(void)aux_lv_window_scroll_focused(
		window,horizontal?pixels:0,horizontal?0:pixels
	);
}

/* Whether the window has a keyboard of its own that types into this field. */
static bool aux_lv_field_has_keyboard(lv_obj_t*field){
	lv_group_t*group=lv_obj_get_group(field);
	for(uint32_t index=group?lv_group_get_obj_count(group):0;index--;){
		lv_obj_t*object=lv_group_get_obj_by_index(group,index);
		if(lv_obj_has_class(object,&lv_keyboard_class)&&lv_keyboard_get_textarea(object)==field)return true;
	}
	return false;
}

/* Whether a row of keys lies below, or above, the one the selected key is in. */
static bool aux_lv_keyboard_has_row(lv_obj_t*keyboard,bool below){
	const char*const*map=lv_buttonmatrix_get_map(keyboard);
	uint32_t selected=lv_buttonmatrix_get_selected_button(keyboard),button=0;
	if(selected==LV_BUTTONMATRIX_BUTTON_NONE)return true;
	for(;**map;map++){
		if(strcmp(*map,"\n"))button++;
		else if((button>selected)==below)return true;
	}
	return false;
}

/* Arrows walk the keys of a keyboard; 0 where one leads out of it. */
static uint32_t aux_lv_keyboard_key(lv_obj_t*keyboard,uint16_t code){
	switch(code){
	case KEY_LEFT:case BTN_DPAD_LEFT:return LV_KEY_LEFT;
	case KEY_RIGHT:case BTN_DPAD_RIGHT:return LV_KEY_RIGHT;
	case KEY_UP:case BTN_DPAD_UP:return aux_lv_keyboard_has_row(keyboard,false)?LV_KEY_UP:0;
	case KEY_DOWN:case BTN_DPAD_DOWN:return aux_lv_keyboard_has_row(keyboard,true)?LV_KEY_DOWN:0;
	default:return 0;
	}
}

static bool aux_lv_window_semantic_key(
	aux_lv_window*window,uint16_t code,uint32_t*key
){
	lv_obj_t*focused=aux_lv_window_focused(window);
	bool text=focused&&lv_obj_has_class(focused,&lv_textarea_class);
	bool matrix=focused&&lv_obj_has_class(focused,&lv_buttonmatrix_class);
	bool command=(window->modifiers&AUX_LV_MOD_COMMAND)!=0;
	/* A one-line field has no use for up and down; its keyboard is reached with them. */
	bool vertical=!matrix&&(!text||(lv_textarea_get_one_line(focused)&&aux_lv_field_has_keyboard(focused)));
	gui_accessibility_direction direction;
	if(matrix&&!command&&lv_obj_has_class(focused,&lv_keyboard_class)&&lv_keyboard_get_textarea(focused)){
		if((*key=aux_lv_keyboard_key(focused,code)))return true;
		vertical=true;
	}
	switch(code){
	case KEY_TAB:
		if(!window->accessibility)return false;
		(void)aux_lv_window_move_sequence(
			window,(window->modifiers&AUX_LV_MOD_SHIFT)==0
		);
		return true;
	case BTN_DPAD_LEFT:direction=GUI_ACCESSIBILITY_DIRECTION_LEFT;break;
	case BTN_DPAD_RIGHT:direction=GUI_ACCESSIBILITY_DIRECTION_RIGHT;break;
	case BTN_DPAD_UP:direction=GUI_ACCESSIBILITY_DIRECTION_UP;break;
	case BTN_DPAD_DOWN:direction=GUI_ACCESSIBILITY_DIRECTION_DOWN;break;
	case KEY_LEFT:
		if(text||command)return false;
		if(focused&&lv_obj_has_class(focused,&lv_slider_class))return false;
		if (focused && lv_obj_has_class(focused, &lv_buttonmatrix_class))
			return false;
		direction=GUI_ACCESSIBILITY_DIRECTION_LEFT;
		break;
	case KEY_RIGHT:
		if(text||command)return false;
		if(focused&&lv_obj_has_class(focused,&lv_slider_class))return false;
		if (focused && lv_obj_has_class(focused, &lv_buttonmatrix_class))
			return false;
		direction=GUI_ACCESSIBILITY_DIRECTION_RIGHT;
		break;
	case KEY_UP:
		if(!vertical||command)return false;
		direction=GUI_ACCESSIBILITY_DIRECTION_UP;
		break;
	case KEY_DOWN:
		if(!vertical||command)return false;
		direction=GUI_ACCESSIBILITY_DIRECTION_DOWN;
		break;
	case KEY_SPACE:
		if(!focused||text||command)return false;
		*key=LV_KEY_ENTER;
		return true;
	case BTN_SOUTH:
		if(!focused)return false;
		*key=LV_KEY_ENTER;
		return true;
	case BTN_EAST:
		if(!focused)return false;
		*key=LV_KEY_ESC;
		return true;
	default:return false;
	}
	if(!window->accessibility)return false;
	(void)aux_lv_window_move(window,direction,false);
	return true;
}

static int aux_lv_gamepad_direction(
	int32_t value,uint16_t code,int32_t minimum,int32_t maximum,int state
){
	int64_t center,delta,range,normalized,threshold;
	if(code==ABS_HAT0X||code==ABS_HAT0Y){
		if(value<0)return -1;
		if(value>0)return 1;
		return 0;
	}
	if(maximum<=minimum){minimum=INT32_MIN;maximum=INT32_MAX;}
	center=(int64_t)minimum+((int64_t)maximum-minimum)/2;
	if(value>=center){
		range=(int64_t)maximum-center;
		delta=(int64_t)value-center;
		normalized=range?delta*100000/range:0;
	}else{
		range=center-(int64_t)minimum;
		delta=center-(int64_t)value;
		normalized=range?-(delta*100000/range):0;
	}
	normalized=MAX(-100000,MIN(100000,normalized));
	threshold=state?10000:20000;
	if(normalized>threshold)return 1;
	if(normalized<-threshold)return -1;
	return 0;
}

static aux_lv_gamepad_source*aux_lv_gamepad_source_get(
	aux_lv_window*window,uint64_t serial,bool create
){
	aux_lv_gamepad_source*free_source=NULL;
	if(!serial)serial=1;
	for(size_t index=0;index<ARRAY_SIZE(window->gamepad_sources);index++){
		aux_lv_gamepad_source*source=&window->gamepad_sources[index];
		if(source->used&&source->serial==serial)return source;
		if(!source->used&&!free_source)free_source=source;
	}
	if(!create||!free_source)return NULL;
	memzero(free_source,sizeof(*free_source));
	free_source->serial=serial;
	free_source->used=true;
	return free_source;
}

static int aux_lv_gamepad_axis_index(uint16_t code){
	switch(code){
	case ABS_X:return 0;
	case ABS_Y:return 1;
	case ABS_RX:return 2;
	case ABS_RY:return 3;
	case ABS_HAT0X:return 4;
	case ABS_HAT0Y:return 5;
	default:return -1;
	}
}

static uint16_t aux_lv_gamepad_key(uint16_t code,int direction){
	if(code==ABS_X||code==ABS_RX||code==ABS_HAT0X)
		return direction>0?BTN_DPAD_RIGHT:BTN_DPAD_LEFT;
	return direction>0?BTN_DPAD_DOWN:BTN_DPAD_UP;
}

static bool aux_lv_window_inject_key_result(
	aux_lv_window*window,uint16_t code,int32_t value
);

void aux_lv_window_inject_gamepad_axis(
	aux_lv_window*window,uint16_t code,int32_t value,
	int32_t minimum,int32_t maximum,uint64_t source_serial
){
	aux_lv_gamepad_source*source;
	int index;
	int8_t*state;
	int direction;
	if(!window||!window->alive)return;
	if((index=aux_lv_gamepad_axis_index(code))<0)return;
	if(!(source=aux_lv_gamepad_source_get(window,source_serial,true)))return;
	state=&source->direction[index];
	direction=aux_lv_gamepad_direction(value,code,minimum,maximum,*state);
	if(direction==*state)return;
	if(*state)aux_lv_window_inject_key(
		window,aux_lv_gamepad_key(code,*state),0
	);
	*state=(int8_t)direction;
	if(direction)aux_lv_window_inject_key(
		window,aux_lv_gamepad_key(code,direction),1
	);
}

static void aux_lv_window_gamepad_reset(
	aux_lv_window*window,uint64_t source_serial
){
	if(!window)return;
	for(size_t index=0;index<ARRAY_SIZE(window->gamepad_sources);index++){
		aux_lv_gamepad_source*source=&window->gamepad_sources[index];
		if(!source->used||(source_serial&&source->serial!=source_serial))continue;
		for(size_t axis=0;axis<ARRAY_SIZE(source->direction);axis++)
			if(source->direction[axis]){
				static const uint16_t codes[]={ABS_X,ABS_Y,ABS_RX,ABS_RY,ABS_HAT0X,ABS_HAT0Y};
				aux_lv_window_inject_key(
					window,aux_lv_gamepad_key(codes[axis],source->direction[axis]),0
				);
			}
		for(size_t button=0;button<source->button_count;button++)
			if(window->active_gamepad_serial==source->serial&&
				window->active_gamepad_code==source->buttons[button]){
				if(window->key_active&&window->last_key_code==source->buttons[button])
					aux_lv_key_cancel(window);
				/* Lets go of a button that woke the window; one dropped above is gone. */
				(void)aux_lv_window_inject_key_result(
					window,source->buttons[button],0
				);
				window->active_gamepad_serial=0;
				window->active_gamepad_code=0;
			}
		memzero(source,sizeof(*source));
	}
}

static void aux_lv_window_inject_gamepad_key(
	aux_lv_window*window,uint16_t code,int32_t value,uint64_t source_serial
){
	aux_lv_gamepad_source*source;
	if(!window)return;
	if(!(source=aux_lv_gamepad_source_get(window,source_serial,value!=0)))return;
	if(value){
		if(source->button_count<ARRAY_SIZE(source->buttons))
			source->buttons[source->button_count++]=code;
		if(aux_lv_window_inject_key_result(window,code,value)){
			window->active_gamepad_serial=source->serial;
			window->active_gamepad_code=code;
		}
		return;
	}else{
		for(size_t index=0;index<source->button_count;index++)
			if(source->buttons[index]==code){
				source->buttons[index]=source->buttons[--source->button_count];
				break;
			}
		if(window->active_gamepad_serial==source->serial&&
			window->active_gamepad_code==code){
			(void)aux_lv_window_inject_key_result(window,code,0);
			window->active_gamepad_serial=0;
			window->active_gamepad_code=0;
			return;
		}
	}
	(void)aux_lv_window_inject_key_result(window,code,value);
}

static bool aux_lv_window_inject_key_result(
	aux_lv_window*window,uint16_t code,int32_t value
){
	uint8_t modifier;
	uint32_t key;
	if(!window||!window->alive||!window->keypad)return false;
	if(value<0||value>2)return false;
	if(code<=KEY_MAX&&window->wake_keys[code]){
		if(value!=1){
			if(!value)window->wake_keys[code]=false;
			return true;
		}
		window->wake_keys[code]=false;
	}
	if(!window->input_enabled){
		if(value==1&&window->input_observer){
			struct window_event event={
				.type=WINDOW_EVENT_KEYBOARD_KEY,
				.input={.input_code=code,.input_value=value},
			};
			if(code<=KEY_MAX)window->wake_keys[code]=true;
			window->input_observer(window->input_opaque,window,&event);
		}
		return true;
	}
	if((modifier=aux_lv_modifier_for_key(code))){
		if(value)window->modifiers|=modifier;
		else window->modifiers&=(uint8_t)~modifier;
		return true;
	}
	if(code==KEY_CAPSLOCK){
		if(value==1)window->caps_lock=!window->caps_lock;
		return true;
	}
	if(!value){
		if(!window->key_active||window->last_key_code!=code)return false;
		window->key_pressed=false;
		aux_lv_sync_keypad(window);
		window->last_key_code=0;
		return true;
	}
	key=0;
	if(!aux_lv_window_semantic_key(window,code,&key)&&
		!(key=aux_lv_map_key(window,code)))return false;
	if(!key)return false;
	if(window->key_active&&(window->last_key_code!=code||value==2)){
		window->key_pressed=false;
		aux_lv_sync_keypad(window);
	}
	window->last_key=key;
	window->last_key_code=code;
	window->key_pressed=true;
	window->key_active=true;
	aux_lv_sync_keypad(window);
	return true;
}

void aux_lv_window_inject_key(aux_lv_window*window,uint16_t code,int32_t value){
	(void)aux_lv_window_inject_key_result(window,code,value);
}

void aux_lv_window_get_pointer(
	const aux_lv_window*window,int32_t*x,int32_t*y,bool*pressed
){
	if(x)*x=window?window->pointer_x:0;
	if(y)*y=window?window->pointer_y:0;
	if(pressed)*pressed=window&&window->pointer_pressed;
}

bool aux_lv_window_get_global_pointer(
	const aux_lv_window*window,int64_t*x,int64_t*y
){
	if(!window||!window->pointer_global)return false;
	if(x)*x=window->pointer_global_x;
	if(y)*y=window->pointer_global_y;
	return true;
}

bool aux_lv_window_take_click(aux_lv_window*window,int32_t*x,int32_t*y){
	if(!window||!window->click_pending)return false;
	if(x)*x=window->click_x;
	if(y)*y=window->click_y;
	window->click_pending=false;
	return true;
}

void aux_lv_window_set_dpi(aux_lv_window*window,uint32_t dpi){
	if(!window||!window->display||!dpi)return;
	lv_display_set_dpi(window->display,(int32_t)dpi);
}

void aux_lv_window_become_default(aux_lv_window*window){
	if(!window)return;
	if(window->display)lv_display_set_default(window->display);
	lv_group_set_default(window->group);
}

int aux_lv_window_set_partial_flush(aux_lv_window*window,bool enabled){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->partial_flush==enabled)return 0;
	window->partial_flush=enabled;
	return aux_lv_buffers(window);
}

int aux_lv_window_set_eink_policy(aux_lv_window*window,bool enabled){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(gui_window_client_set_output_eink(&window->client,enabled)<0)return -1;
	window->eink_policy=enabled;
	return 0;
}

void aux_lv_window_set_disable_animations(aux_lv_window*window,bool disabled){
	if(window){
		window->disable_animations=disabled;
		if(disabled)aux_lv_stop_animations(window);
	}
}

void aux_lv_window_set_refresh(aux_lv_window*window,bool enabled){
	aux_lv_window_set_refresh_rate(window,enabled?60U:0U);
}

void aux_lv_window_set_refresh_rate(aux_lv_window*window,uint32_t hz){
	lv_timer_t*timer;
	if(!window||!window->display)return;
	window->refresh_requested=hz!=0;
	if(!hz&&!window->client.activity&&window->client.frame_pending){
		(void)gui_window_client_cancel_frame(&window->client,window->frame_cookie);
		window->frame_continuous=false;
	}
	timer=lv_display_get_refr_timer(window->display);
	if(!timer)return;
	if(!hz){lv_timer_pause(timer);return;}
	lv_timer_set_period(timer,1000U/hz?:1U);
	/* Activity windows are driven by RequestFrame, never by a refresh timer. */
	if(!window->client.activity&&window->client.mapping)lv_timer_resume(timer);
	else lv_timer_pause(timer);
}

void aux_lv_window_set_present_interval(aux_lv_window*window,unsigned milliseconds){
	if(!window)return;
	if(milliseconds>60000U)milliseconds=60000U;
	window->present_interval_ms=milliseconds;
}

bool aux_lv_window_refresh_enabled(const aux_lv_window*window){
	lv_timer_t*timer;
	if(!window||!window->display)return false;
	timer=lv_display_get_refr_timer(window->display);
	return timer&&!lv_timer_get_paused(timer);
}

int aux_lv_window_set_refresh_period(aux_lv_window*window,uint32_t period_ms){
	lv_timer_t*timer;
	if(!window||!window->display||!period_ms){errno=EINVAL;return -1;}
	timer=lv_display_get_refr_timer(window->display);
	if(!timer){errno=ENODEV;return -1;}
	lv_timer_set_period(timer,period_ms);
	window->refresh_period_ms=period_ms;
	return 0;
}

uint32_t aux_lv_window_refresh_period(const aux_lv_window*window){
	return window?window->refresh_period_ms:0;
}
void aux_lv_window_skip_flush_damage(aux_lv_window*window,bool skip){
	if(window)window->skip_flush_damage=skip;
}

bool aux_lv_window_flush_damage_skipped(const aux_lv_window*window){
	return window&&window->skip_flush_damage;
}

int aux_lv_window_set_timers_paused(bool paused){
	if(aux_lv_timers_paused==paused)return 0;
	lv_timer_enable(!paused);
	aux_lv_timers_paused=paused;
	return 0;
}

bool aux_lv_window_timers_paused(void){
	return aux_lv_timers_paused;
}

int aux_lv_window_set_scene_timers_paused(aux_lv_window*window,bool paused){
	lv_timer_t*refresh_timer;
	if(!window||!window->alive){errno=EINVAL;return -1;}
	refresh_timer=window->display?lv_display_get_refr_timer(window->display):NULL;
	if(paused==window->scene_timers_paused)return 0;
	if(paused&&refresh_timer)window->scene_refresh_saved_paused=lv_timer_get_paused(refresh_timer);
	aux_lv_scene_apply_timers(window,paused);
	if(refresh_timer){
		if(paused)lv_timer_pause(refresh_timer);
		else if(!window->scene_refresh_saved_paused)lv_timer_resume(refresh_timer);
	}
	window->scene_timers_paused=paused;
	return 0;
}

bool aux_lv_window_scene_timers_paused(const aux_lv_window*window){
	return window&&window->scene_timers_paused;
}

int aux_lv_window_register_scene_timer(aux_lv_window*window,lv_timer_t*timer){
	aux_lv_scene_timer*entry;
	if(!window||!window->alive||!timer){errno=EINVAL;return -1;}
	if(aux_lv_scene_timer_owned(window,timer))return 0;
	entry=calloc(1,sizeof(*entry));
	if(!entry){errno=ENOMEM;return -1;}
	entry->timer=timer;
	entry->next=window->scene_timers;
	window->scene_timers=entry;
	if(window->scene_timers_paused){
		entry->saved_paused=lv_timer_get_paused(timer);
		if(!entry->saved_paused)lv_timer_pause(timer);
	}
	return 0;
}

int aux_lv_window_unregister_scene_timer(aux_lv_window*window,lv_timer_t*timer){
	aux_lv_scene_timer**link;
	aux_lv_scene_timer*entry;
	if(!window||!timer){errno=EINVAL;return -1;}
	for(link=&window->scene_timers;*link&&(*link)->timer!=timer;link=&(*link)->next);
	if(!*link){errno=ENOENT;return -1;}
	entry=*link;
	*link=entry->next;
	free(entry);
	return 0;
}

int aux_lv_window_set_scene_animations_paused(aux_lv_window*window,bool paused){
	lv_anim_t*animation;
	if(!window||!window->alive||!window->display){errno=EINVAL;return -1;}
	if(!paused&&paused==window->scene_animations_paused)return 0;
	if(paused)LV_LL_READ(&LV_GLOBAL_DEFAULT()->anim_state.anim_ll,animation){
		if(aux_lv_scene_animation_display(animation)!=window->display)continue;
		if(!aux_lv_scene_animation_find(window,animation)&&
			aux_lv_scene_animation_record(window,animation,true)<0)return -1;
	}
	for(aux_lv_scene_animation*entry=window->scene_animations;entry;entry=entry->next){
		if(!entry->animation)continue;
		if(paused){
			if(!entry->ambient_owned){
				entry->saved_paused=entry->animation->paused;
				entry->ambient_owned=true;
			}
			if(!entry->saved_paused)lv_anim_set_paused(entry->animation,true);
		}else{
			lv_anim_set_paused(entry->animation,entry->saved_paused);
		}
	}
	if(!paused)aux_lv_scene_animation_prune_ambient(window);
	window->scene_animations_paused=paused;
	return 0;
}

bool aux_lv_window_scene_animations_paused(const aux_lv_window*window){
	return window&&window->scene_animations_paused;
}

int aux_lv_window_register_scene_animation(aux_lv_window*window,lv_anim_t*animation){
	aux_lv_scene_animation*entry;
	if(!window||!window->alive||!animation){errno=EINVAL;return -1;}
	for(entry=window->scene_animations;entry;entry=entry->next)
		if(entry->animation==animation)return 0;
	if(aux_lv_scene_animation_record(window,animation,false)<0)return -1;
	entry=aux_lv_scene_animation_find(window,animation);
	if(window->scene_animations_paused){
		entry->saved_paused=animation->paused;
		if(!entry->saved_paused)lv_anim_set_paused(animation,true);
	}
	return 0;
}

int aux_lv_window_unregister_scene_animation(aux_lv_window*window,lv_anim_t*animation){
	aux_lv_scene_animation**link;
	aux_lv_scene_animation*entry;
	if(!window||!animation){errno=EINVAL;return -1;}
	for(link=&window->scene_animations;*link&&(*link)->animation!=animation;link=&(*link)->next);
	if(!*link){errno=ENOENT;return -1;}
	entry=*link;
	*link=entry->next;
	free(entry);
	return 0;
}

int aux_lv_window_cancel_input(aux_lv_window*window){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	window->click_pending=false;
	window->motion_pending=false;
	aux_lv_pointer_cancel(window,window->pointer_pressed);
	aux_lv_keyboard_reset(window);
	return 0;
}

int aux_lv_window_set_input_enabled(aux_lv_window*window,bool enabled){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->input_enabled==enabled)return 0;
	if(!enabled&&aux_lv_window_cancel_input(window)<0)return -1;
	window->input_enabled=enabled;
	return 0;
}

bool aux_lv_window_input_enabled(const aux_lv_window*window){
	return window&&window->input_enabled;
}

int aux_lv_window_set_frame_authority(aux_lv_window*window,bool enabled){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(!enabled)window->needs_present=false;
	window->frame_authority=enabled;
	return 0;
}

bool aux_lv_window_frame_authority(const aux_lv_window*window){
	return window&&window->frame_authority;
}

int aux_lv_window_set_gpu_enabled(aux_lv_window*window,bool enabled){
	if(!window||!window->alive||!window->display){errno=EINVAL;return -1;}
	if(window->gpu_enabled==enabled)return 0;
	if(enabled){
		aux_lv_gfx2d_display_attach(window->display,&window->client);
		aux_lv_gfx2d_set_opaque(window->display,!window->transparent);
		if(!aux_lv_gfx2d_active(window->display)){errno=ENOTSUP;return -1;}
	}else aux_lv_gfx2d_display_destroy(window->display);
	window->gpu_enabled=enabled;
	return 0;
}

bool aux_lv_window_gpu_enabled(const aux_lv_window*window){
	return window&&window->gpu_enabled;
}

int aux_lv_window_set_screen_on(aux_lv_window*window,bool on){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->screen_on==on)return 0;
	if(gui_window_client_set_visible(&window->client,on,++window->ambient_cookie)<0)return -1;
	window->screen_on=on;
	return 0;
}

bool aux_lv_window_screen_on(const aux_lv_window*window){
	return window&&window->screen_on;
}

int aux_lv_window_resize(aux_lv_window*window,uint32_t width,uint32_t height,uint64_t cookie){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(window->width==width&&window->height==height&&!window->client.mapping_stale)return 0;
	if(gui_window_client_resize(&window->client,width,height,cookie)<0)return -1;
	if(window->client.activity)return 0;
	/* The window has a new buffer: what LVGL draws into follows it before anything draws. */
	return aux_lv_reconfigure(window);
}

int aux_lv_window_dispatch(aux_lv_window*window){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(!window->client.activity&&window->client.mapping_stale&&aux_lv_reconfigure(window)<0)return -1;
	if(aux_lv_dispatch_queued(window,false)<0)return -1;
	if(!window->alive)return 0;
	if(window->client.activity&&(!window->client.mapping||window->client.mapping_stale)&&
		aux_lv_reconfigure(window)<0)return -1;
	aux_lv_stop_animations(window);
	return aux_lv_dispatch_transient_events(window);
}

static int aux_lv_ms_since(const struct timespec*then,const struct timespec*now){
	int64_t diff_ns=(int64_t)(now->tv_sec-then->tv_sec)*1000000000LL+
		(int64_t)(now->tv_nsec-then->tv_nsec);
	return diff_ns<=0?0:(int)(diff_ns/1000000LL);
}

static void aux_lv_advance_tick_at(struct timespec*ts,int dt_ms){
	int64_t nsec=(int64_t)ts->tv_nsec+(int64_t)dt_ms*1000000LL;
	ts->tv_sec+=nsec/1000000000LL;
	ts->tv_nsec=(long)(nsec%1000000000LL);
}

static bool aux_lv_event_needs_indev_sync(uint32_t type){
	return type==WINDOW_EVENT_POINTER_MOTION||
		type==WINDOW_EVENT_POINTER_ENTER||
		type==WINDOW_EVENT_POINTER_BUTTON||
		type==WINDOW_EVENT_POINTER_LEAVE||
		type==WINDOW_EVENT_POINTER_CANCEL||
		type==WINDOW_EVENT_TOUCH_DOWN||
		type==WINDOW_EVENT_TOUCH_MOTION||
		type==WINDOW_EVENT_TOUCH_UP||
		type==WINDOW_EVENT_TOUCH_CANCEL||
		type==WINDOW_EVENT_STYLUS_DOWN||
		type==WINDOW_EVENT_STYLUS_MOTION||
		type==WINDOW_EVENT_STYLUS_UP||
		type==WINDOW_EVENT_STYLUS_CANCEL;
}

/*
 * LVGL looks for the widget under a hovering pointer on the default display,
 * not the pointer's own. A process with several windows, a manager drawing
 * every titlebar, would hover the wrong one, so a read makes this one default.
 */
static void aux_lv_read_pointer(aux_lv_window*window){
	lv_display_t*previous=lv_display_get_default();
	if(previous!=window->display)lv_display_set_default(window->display);
	lv_indev_read(window->pointer);
	if(previous&&previous!=window->display)lv_display_set_default(previous);
}

/*
 * LVGL notices a long press in a read, and a finger that keeps still sends
 * nothing to read. The timer reads once the press is long enough, and not
 * among the events of a moving finger: that would count as standing still.
 */
static void aux_lv_pointer_held(lv_timer_t*timer){
	aux_lv_window*window=lv_indev_get_user_data(lv_timer_get_user_data(timer));
	if(!window||!window->alive||!window->pointer_pressed){
		lv_timer_pause(timer);
		return;
	}
	lv_timer_set_period(timer,AUX_LV_LONG_PRESS_REPEAT_MS+1U);
	if(!lv_indev_get_scroll_obj(window->pointer))aux_lv_read_pointer(window);
}

static void aux_lv_watch_hold(aux_lv_window*window){
	lv_timer_t*timer=lv_indev_get_read_timer(window->pointer);
	uint32_t held;
	if(!timer)return;
	if(!window->pointer_pressed){
		lv_timer_pause(timer);
		return;
	}
	held=lv_tick_elaps(window->press_tick);
	lv_timer_set_period(timer,held<=AUX_LV_LONG_PRESS_MS?
		AUX_LV_LONG_PRESS_MS+1U-held:AUX_LV_LONG_PRESS_REPEAT_MS+1U);
	lv_timer_reset(timer);
	lv_timer_resume(timer);
}

static void aux_lv_sync_pointer(aux_lv_window*window,bool pressed){
	if(!window||!window->pointer)return;
	window->pointer_pressed=pressed;
	aux_lv_watch_hold(window);
	aux_lv_read_pointer(window);
}

static void aux_lv_sync_keypad(aux_lv_window*window){
	if(window&&window->keypad)lv_indev_read(window->keypad);
}

static lv_obj_t*aux_lv_window_focused(aux_lv_window*window){
	return window->group?lv_group_get_focused(window->group):NULL;
}

static int aux_lv_window_move(
	aux_lv_window*window,gui_accessibility_direction direction,bool wrap
){
	lv_obj_t*screen;
	if(!window->accessibility||!window->display)return 0;
	screen=lv_display_get_screen_active(window->display);
	if(!screen)return 0;
	return aux_lv_accessibility_move_direction(
		window->accessibility,screen,window->group,direction,wrap
	);
}

static int aux_lv_window_move_sequence(aux_lv_window*window,bool forward){
	lv_obj_t*screen;
	if(!window->accessibility||!window->display)return 0;
	screen=lv_display_get_screen_active(window->display);
	if(!screen)return 0;
	return aux_lv_accessibility_move_sequence(
		window->accessibility,screen,window->group,forward,true
	);
}

static int aux_lv_window_scroll_focused(
	aux_lv_window*window,int32_t dx,int32_t dy
){
	lv_obj_t*screen;
	if(!window->accessibility||!window->display)return 0;
	screen=lv_display_get_screen_active(window->display);
	if(!screen)return 0;
	return aux_lv_accessibility_scroll_focused(
		window->accessibility,screen,dx,dy
	);
}

/*
 * The pointer is read when input arrives, but a flick keeps scrolling after
 * the finger lifts, one step per read. Without reads the throw stopped where
 * the last event left it, and the next tap was spent stopping it.
 */
static void aux_lv_continue_scroll(aux_lv_window*window){
	if(!window->alive||!window->pointer||window->pointer_pressed)return;
	if(lv_indev_get_scroll_obj(window->pointer))aux_lv_read_pointer(window);
}

static bool aux_lv_event_is_motion(uint32_t type){
	return type==WINDOW_EVENT_POINTER_MOTION||
		type==WINDOW_EVENT_TOUCH_MOTION||
		type==WINDOW_EVENT_STYLUS_MOTION;
}

static bool aux_lv_event_is_input(uint32_t type){
	return type==WINDOW_EVENT_KEYBOARD_KEY||type==WINDOW_EVENT_KEYBOARD_RESET||
		type==WINDOW_EVENT_GAMEPAD||type==WINDOW_EVENT_GAMEPAD_RESET||
		type==WINDOW_EVENT_ACCESSIBILITY_ACTION||
		type==WINDOW_EVENT_ROTARY||
		type==WINDOW_EVENT_POINTER_ENTER||type==WINDOW_EVENT_POINTER_LEAVE||
		type==WINDOW_EVENT_POINTER_MOTION||type==WINDOW_EVENT_POINTER_BUTTON||
		type==WINDOW_EVENT_POINTER_AXIS||type==WINDOW_EVENT_POINTER_CANCEL||
		type==WINDOW_EVENT_TOUCH_DOWN||type==WINDOW_EVENT_TOUCH_MOTION||
		type==WINDOW_EVENT_TOUCH_UP||type==WINDOW_EVENT_TOUCH_CANCEL||
		type==WINDOW_EVENT_STYLUS_DOWN||type==WINDOW_EVENT_STYLUS_MOTION||
		type==WINDOW_EVENT_STYLUS_UP||type==WINDOW_EVENT_STYLUS_CANCEL;
}

static bool aux_lv_event_is_reset(uint32_t type){
	return type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		type==WINDOW_EVENT_KEYBOARD_RESET||
		type==WINDOW_EVENT_POINTER_CANCEL||
		type==WINDOW_EVENT_TOUCH_CANCEL||
		type==WINDOW_EVENT_GAMEPAD_RESET;
}

/*
 * Moving a window queues it a configure; when a drag handler moves its own
 * window, one lands between every pair of motions. Only a new buffer has to
 * be seen in order with the pointer.
 */
static bool aux_lv_event_keeps_motion(
	const aux_lv_window*window,const struct window_event*event
){
	if(aux_lv_event_is_motion(event->type))return true;
	return event->type==WINDOW_EVENT_CONFIGURE&&
		!gui_window_client_event_replaces_buffer(&window->client,event);
}

static void aux_lv_flush_motion(aux_lv_window*window){
	if(!window->motion_pending)return;
	window->motion_pending=false;
	if(window->alive&&window->pointer){
		aux_lv_sync_pointer(window,window->pointer_pressed);
		if(window->pointer_pressed&&aux_lv_press_should_cancel(window,false))
			aux_lv_pointer_cancel(window,true);
	}
}

static int aux_lv_dispatch_input_event(
	aux_lv_window*window,const struct window_event*event
){
	bool down,cancel;
	int handled;
	if(!window||!event){errno=EINVAL;return -1;}
	window->input_consumed = false;
	if(event->flags&WINDOW_EVENT_OVERFLOW)window->ui_probe_resync=true;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_IN)window->keyboard_focused=true;
	else if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)window->keyboard_focused=false;
	/* A focus event may be among those lost, so ask what holds now. */
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		gui_window_info info;
		if(!gui_window_client_get_info(&window->client,&info))window->keyboard_focused=info.focused;
	}
	if(event->type==WINDOW_EVENT_UI_PROBE){
		window->ui_attachment=event->ui.attachment;
		window->ui_serial=event->ui.serial;
		window->ui_revision=event->ui.revision;
		window->ui_probe_pending=true;
		/* The host answers it between waits, whichever pass read it. */
		gui_window_interrupt();
		return 0;
	}
	if(window->ui_expired&&aux_lv_event_is_input(event->type)&&!aux_lv_event_is_reset(event->type))return 0;
	if(aux_lv_event_is_input(event->type)&&event->input.ui_expires_ns&&
		aux_lv_now_ns()>=event->input.ui_expires_ns){
		window->ui_expired=true;
		aux_lv_pointer_cancel(window,window->pointer_pressed);
		aux_lv_keyboard_reset(window);
		return 0;
	}
	if(event->type==WINDOW_EVENT_FRAME_OPPORTUNITY){
		if(window->event_observer)window->event_observer(window->event_opaque,window,event);
		if(!window->coalescing&&window->alive&&window->client.mapping&&
			window_activity_draws(window->client.activity))
			lv_refr_now(window->display);
		return 0;
	}
	if(event->type==WINDOW_EVENT_ACTIVITY){
		if(event->activity.state==WINDOW_ACTIVITY_PAUSED)
			aux_lv_pointer_cancel(window,window->pointer_pressed),
			aux_lv_keyboard_reset(window),window->click_pending=false;
		if(event->activity.state==WINDOW_ACTIVITY_STOPPED||
			event->activity.state==WINDOW_ACTIVITY_DESTROYED||(event->flags&WINDOW_EVENT_OVERFLOW)){
			aux_lv_window_set_refresh(window,window->refresh_requested);
			/* On STOPPED, release swapchain BOs while keeping caches. */
			if (event->activity.state == WINDOW_ACTIVITY_STOPPED &&
			    !(event->flags & WINDOW_EVENT_OVERFLOW))
				aux_lv_gfx2d_display_suspend(window->display);
			else
				aux_lv_gfx2d_display_destroy(window->display);
			lv_display_set_draw_buffers(window->display,NULL,NULL);
			free(window->partial);
			window->partial=NULL,window->partial_bytes=0;
			window->needs_present=false,window->present_timeouts=0,window->motion_pending=false;
			aux_lv_pointer_cancel(window,window->pointer_pressed);
			aux_lv_keyboard_reset(window);
		}
		if(window->event_observer)window->event_observer(window->event_opaque,window,event);
		if(gui_window_client_ack_activity(&window->client,event)<0&&errno!=ENOENT&&errno!=ENODEV)return -1;
		if(window->client.activity==WINDOW_ACTIVITY_DESTROYED)window->alive=false;
		return 0;
	}
	if(window->client.activity&&!window_activity_accepts_input(window->client.activity)&&
		aux_lv_event_is_input(event->type)&&!aux_lv_event_is_reset(event->type))return 0;
	if(window->modal_children&&aux_lv_event_is_input(event->type))return 0;
	/* Focus moves and resets carry no input of their own; the kernel passes them as well. */
	if(window->secure_input&&(event->flags&WINDOW_EVENT_SYNTHETIC)&&
		event->type!=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&!aux_lv_event_is_reset(event->type)&&
		event->type!=WINDOW_EVENT_STYLUS_CANCEL)return 0;
	/* A held-back motion reaches LVGL before anything queued after it. */
	if(!aux_lv_event_keeps_motion(window,event))aux_lv_flush_motion(window);
	if (aux_lv_event_is_input(event->type) ||
	    event->type == WINDOW_EVENT_ACCESSIBILITY_ACTION) {
		window->last_input_ms = aux_lv_now_ms();
		window->last_input_valid = true;
	}
	if(!window->input_enabled&&(aux_lv_event_is_input(event->type)||
		event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)&&!aux_lv_event_is_reset(event->type)){
		if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_code<=KEY_MAX)
			window->wake_keys[event->input.input_code]=event->input.input_value!=0;
		if(window->input_observer)
			window->input_observer(window->input_opaque,window,event);
		return 0;
	}
	if(window->event_observer)
		window->event_observer(window->event_opaque,window,event);
	if (window->input_consumed)
		return 0;
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
		lv_obj_t*screen=window->display?lv_display_get_screen_active(window->display):NULL;
		/* A frame went out since the last read: an action holds only if the tree still reads the same. */
		if(screen&&!window->accessibility_suspended&&aux_lv_accessibility_stale(window->accessibility))
			(void)aux_lv_accessibility_sync(window->accessibility,screen,&window->client,true);
		if(window->accessibility&&screen)
			(void)aux_lv_accessibility_perform(window->accessibility,screen,window->group,event);
		if(!window->coalescing&&window->client.activity&&window->client.mapping&&
			window_activity_draws(window->client.activity))lv_refr_now(window->display);
		return 0;
	}
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		aux_lv_pointer_cancel(window,window->pointer_pressed);
		aux_lv_keyboard_reset(window);
		window->ui_probe_resync=true;
		window->ui_expired=false;
	}
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY){
		/* The seat keeps Caps Lock for every window; its own key only changes that state. */
		window->caps_lock=!!(event->input.locks&WINDOW_LOCK_CAPS);
		if(event->input.input_code==KEY_CAPSLOCK)return 0;
		aux_lv_window_inject_key(
			window,event->input.input_code,event->input.input_value
		);
		if(!window->coalescing&&window->client.activity&&window->client.mapping&&
			window_activity_draws(window->client.activity))lv_refr_now(window->display);
		return 0;
	}
	if(event->type==WINDOW_EVENT_GAMEPAD){
		if(event->input.input_type==EV_KEY)
			aux_lv_window_inject_gamepad_key(
				window,event->input.input_code,event->input.input_value,
				event->input.seat_serial
			);
		else if(event->input.input_type==EV_ABS)
			aux_lv_window_inject_gamepad_axis(
				window,event->input.input_code,event->input.input_value,
				event->input.input_minimum,event->input.input_maximum,
				event->input.seat_serial
			);
		return 0;
	}
	if(event->type==WINDOW_EVENT_GAMEPAD_RESET){
		aux_lv_window_gamepad_reset(window,event->input.seat_serial);
		return 0;
	}
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)
		aux_lv_window_gamepad_reset(window,0);
		aux_lv_keyboard_reset(window);
		return 0;
	}
	if(event->type==WINDOW_EVENT_ROTARY){
		if(event->input.input_type&&event->input.input_type!=EV_REL)return 0;
		if(event->input.input_code!=REL_DIAL)return 0;
		aux_lv_window_rotary(window,event->input.input_value);
		return 0;
	}
	down=window->pointer_pressed;
	handled=aux_lv_handle_event(window,event);
	if(handled<0)return -1;
	if(!handled||!window->alive)return 0;
	cancel=event->type==WINDOW_EVENT_POINTER_LEAVE||
		event->type==WINDOW_EVENT_POINTER_CANCEL||
		event->type==WINDOW_EVENT_TOUCH_CANCEL||
		event->type==WINDOW_EVENT_STYLUS_CANCEL;
	if(cancel){aux_lv_pointer_cancel(window,down);return 0;}
	if(event->type==WINDOW_EVENT_POINTER_AXIS){
		aux_lv_window_inject_pointer_axis(
			window,event->input.input_code,event->input.input_value
		);
		return 0;
	}
	if(window->pointer&&aux_lv_event_needs_indev_sync(event->type)){
		if(window->coalescing&&aux_lv_event_is_motion(event->type)){
			aux_lv_press_note_drag(window);
			window->motion_pending=true;
			return 0;
		}
		down=window->pointer_pressed;
		if(event->type==WINDOW_EVENT_POINTER_BUTTON||
			event->type==WINDOW_EVENT_TOUCH_DOWN||
			event->type==WINDOW_EVENT_STYLUS_DOWN){
			aux_lv_sync_pointer(window,false);
			if(down)aux_lv_sync_pointer(window,true);
		}else aux_lv_sync_pointer(window,down);
		if(window->pointer_pressed&&aux_lv_press_should_cancel(window,false))
			aux_lv_pointer_cancel(window,true);
	}
	if(!window->coalescing&&window->client.activity&&window->client.mapping&&
		window_activity_draws(window->client.activity))lv_refr_now(window->display);
	return 0;
}

/*
 * Consecutive motion collapses into one indev read: every read can run a drag
 * handler that moves windows, and replaying each queued position one by one
 * fell seconds behind the finger and starved the rest of the caller's loop.
 */
static int aux_lv_dispatch_queued_first_count(
	aux_lv_window*window,bool skip_frames,const struct window_event*first
){
	struct window_event event;
	int ready=0,r=0,saved=0;
	unsigned drained=0,skipped=0;

	window->coalescing=true;
	if(first&&(!skip_frames||(first->type!=WINDOW_EVENT_FRAME&&
		(window->eink_policy||first->type!=WINDOW_EVENT_COMMIT_DONE)))){
		r=aux_lv_dispatch_input_event(window,first);
		drained++;
	}
	while(!r&&window->alive&&(ready=gui_window_client_next_event(&window->client,&event))>0){
		if(skip_frames&&(event.type==WINDOW_EVENT_FRAME||
			(!window->eink_policy&&event.type==WINDOW_EVENT_COMMIT_DONE))){
			if(++skipped>=128U)break;
			continue;
		}
		if((r=aux_lv_dispatch_input_event(window,&event))<0)break;
		if(!window->alive)break;
		if(++drained>=128U)break;
	}
	window->coalescing=false;
	if(r<0)return -1;
	aux_lv_stop_animations(window);
	saved=errno;
	aux_lv_flush_motion(window);
	if(ready<0&&saved!=EAGAIN){
		errno=saved;
		return -1;
	}
	return (int)drained;
}

static int aux_lv_dispatch_queued_first(
	aux_lv_window*window,bool skip_frames,const struct window_event*first
){
	return aux_lv_dispatch_queued_first_count(window,skip_frames,first)<0?-1:0;
}

static int aux_lv_dispatch_queued(aux_lv_window*window,bool skip_frames){
	return aux_lv_dispatch_queued_first(window,skip_frames,NULL);
}

static int aux_lv_drain_window_events(aux_lv_window*window){
	return aux_lv_dispatch_queued_first(window,true,NULL);
}

static int aux_lv_dispatch_transient_events_depth(aux_lv_window*parent,unsigned depth){
	aux_lv_window*window=aux_lv_windows,*next;
	if(depth>=64U){errno=ELOOP;return -1;}
	while(window){
		next=window->next;
		if(!window->alive||window->transient_parent!=parent){
			window=next;
			continue;
		}
		if(!window->client.activity&&window->client.mapping_stale&&aux_lv_reconfigure(window)<0)return -1;
		if(aux_lv_dispatch_queued(window,true)<0)return -1;
		if(window->alive&&window->client.activity&&(!window->client.mapping||window->client.mapping_stale)&&
			aux_lv_reconfigure(window)<0)return -1;
		if(window->alive&&aux_lv_dispatch_transient_events_depth(window,depth+1U)<0)return -1;
		window=next;
	}
	return 0;
}

static int aux_lv_dispatch_transient_events(aux_lv_window*parent){
	return aux_lv_dispatch_transient_events_depth(parent,0);
}

static int aux_lv_present_transients(aux_lv_window*parent,unsigned depth){
	if(depth>=64U){errno=ELOOP;return -1;}
	for(aux_lv_window*entry=aux_lv_windows;entry;entry=entry->next)
		if(entry->alive&&entry->transient_parent==parent){
			if(aux_lv_window_present(entry)<0||
				aux_lv_present_transients(entry,depth+1U)<0)return -1;
		}
	return 0;
}

static void aux_lv_continue_transients(aux_lv_window*parent){
	for(aux_lv_window*entry=aux_lv_windows;entry;entry=entry->next)
		if(entry->alive&&entry->transient_parent==parent){
			aux_lv_continue_scroll(entry);
			aux_lv_continue_transients(entry);
		}
}

int aux_lv_window_dispatch_transients(aux_lv_window*window){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	return aux_lv_dispatch_transient_events(window);
}

int aux_lv_window_dispatch_input(aux_lv_window*window){
	if(!window||!window->alive){errno=EINVAL;return -1;}
	if(!window->client.activity&&window->client.mapping_stale&&aux_lv_reconfigure(window)<0)return -1;
	if(aux_lv_dispatch_queued(window,true)<0)return -1;
	if(!window->alive)return 0;
	if(window->client.activity&&(!window->client.mapping||window->client.mapping_stale)&&
		aux_lv_reconfigure(window)<0)return -1;
	return aux_lv_dispatch_transient_events(window);
}

int aux_lv_window_checkpoint(aux_lv_window*window){
	gui_window_ui_probe probe;
	uint64_t revision;
	int r;
	if(!window||!window->alive||!window->ui_monitor)return 0;
	if(window->ui_probe_resync||window->client.ui_probe_changed){
		/* A probe notification only reports the probe; lost input cancels holds. */
		if(window->ui_probe_resync){
			aux_lv_pointer_cancel(window,window->pointer_pressed);
			aux_lv_keyboard_reset(window);
		}
		if((r=gui_window_client_ui_probe(&window->client,&probe))<0){
			if(errno==ENOTSUP||errno==EACCES)return 0;
			return -1;
		}
		window->ui_attachment=probe.attachment;
		window->ui_serial=probe.serial;
		window->ui_revision=probe.revision;
		window->ui_probe_pending=probe.state==WINDOW_UI_PROBE_PENDING;
		window->ui_probe_resync=false;
	}
	if(!window->ui_probe_pending)return 0;
	r=gui_window_client_ui_checkpoint(
		&window->client,window->ui_attachment,window->ui_serial,&revision
	);
	if(r<0){
		if(errno==ESTALE){window->ui_probe_pending=false;window->ui_expired=false;return 0;}
		return -1;
	}
	window->ui_revision=revision;
	window->ui_probe_pending=false;
	window->ui_expired=false;
	return 0;
}

/* Dialogs have no activity of their own, the keyboard focus tells that one is in front. */
static bool aux_lv_window_transient_focused(const aux_lv_window*parent){
	for(const aux_lv_window*entry=aux_lv_windows;entry;entry=entry->next)
		if(entry->alive&&entry->transient_parent==parent&&
			(entry->keyboard_focused||aux_lv_window_transient_focused(entry)))return true;
	return false;
}

/* A dialog takes the focus and pauses its parent, whose loop still draws the dialog. */
static bool aux_lv_window_paused(const aux_lv_window*window){
	return window->client.activity==WINDOW_ACTIVITY_PAUSED&&
		!aux_lv_window_transient_focused(window);
}

int aux_lv_window_wait_limit(const aux_lv_window*window,int timeout_ms){
	if(!window||!window->alive)return timeout_ms;
	if(window->needs_present){
		if(timeout_ms<0||timeout_ms>(int)AUX_LV_IDLE_WAIT_MS)
			timeout_ms=(int)AUX_LV_IDLE_WAIT_MS;
	}
	if(!window->client.activity&&!window->needs_present&&!window->eink_policy&&
		window->refresh_requested&&window->display&&window->display->inv_p>0&&
		lv_display_is_invalidation_enabled(window->display)){
		if(!window->frame_clock_unsupported&&window->client.frame_pending&&
			window->frame_continuous){
			int limit=(int)window->refresh_period_ms+8;
			if(timeout_ms<0||limit<timeout_ms)timeout_ms=limit;
		}else{
			int remain=(int)window->refresh_period_ms;
			if(window->render_start_valid){
				struct timespec now;
				uint64_t now_ms,elapsed;
				clock_gettime(CLOCK_MONOTONIC,&now);
				now_ms=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
				elapsed=now_ms>=window->render_start_ms?now_ms-window->render_start_ms:0;
				remain=elapsed>=window->refresh_period_ms?0:
					(int)(window->refresh_period_ms-elapsed);
			}
			if(timeout_ms<0||remain<timeout_ms)timeout_ms=remain;
		}
	}
	/* Paused, the tick stands still and an animation never ends: it is no reason to wake. */
	if((lv_anim_count_running()>0&&!aux_lv_window_paused(window))||
		(window->pointer&&(window->pointer_pressed||lv_indev_get_scroll_obj(window->pointer)))){
		int limit=(!window->client.activity&&!window->frame_clock_unsupported&&
			window->client.frame_pending&&window->frame_continuous)?
			(int)window->refresh_period_ms+8:16;
		if(limit==16&&window->render_start_valid){
			struct timespec now;
			uint64_t now_ms,elapsed;
			clock_gettime(CLOCK_MONOTONIC,&now);
			now_ms=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
			elapsed=now_ms>=window->render_start_ms?now_ms-window->render_start_ms:0;
			if(elapsed<window->refresh_period_ms){
				limit=(int)(window->refresh_period_ms-elapsed);
				if(limit<1)limit=1;
			}
		}
		if(timeout_ms<0||timeout_ms>limit)timeout_ms=limit;
	}
	if (aux_lv_accessibility_pending(window->accessibility)) {
		int a11y_limit = (int)AUX_LV_ACCESSIBILITY_PERIOD_MS;

		if (window->last_input_valid) {
			uint64_t now_ms = aux_lv_now_ms();
			uint64_t quiet = now_ms >= window->last_input_ms ?
				now_ms - window->last_input_ms : 0;

			if (quiet < AUX_LV_ACCESSIBILITY_INPUT_QUIET_MS) {
				int rem = (int)(AUX_LV_ACCESSIBILITY_INPUT_QUIET_MS - quiet) + 1;

				if (rem < a11y_limit)
					a11y_limit = rem;
			}
		}
		if (timeout_ms < 0 || timeout_ms > a11y_limit)
			timeout_ms = a11y_limit;
	}
	return timeout_ms;
}
void aux_lv_window_consume_input(aux_lv_window *window)
{
	if (window)
		window->input_consumed = true;
}
static int aux_lv_wait_ms(const aux_lv_window*window,uint32_t next_timer,int remaining){
	int wait=next_timer==LV_NO_TIMER_READY?-1:(int)next_timer;
	bool continuous = next_timer <= window->refresh_period_ms ||
		lv_anim_count_running() > 0 || window->continuous_frame ||
		(window->pointer && (window->pointer_pressed ||
				     lv_indev_get_scroll_obj(window->pointer)));
	wait=aux_lv_window_wait_limit(window,wait);
	if(window->client.activity&&window->client.frame_pending&&!window->needs_present&&
		continuous&&wait<(int)window->refresh_period_ms+8)
		wait=(int)window->refresh_period_ms+8;
	if(remaining>=0&&(wait<0||wait>remaining))wait=remaining;
	if(window->needs_present&&window->present_interval_ms&&window->present_at_valid){
		struct timespec now;
		uint64_t now_ms,elapsed;
		clock_gettime(CLOCK_MONOTONIC,&now);
		now_ms=(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
		elapsed=now_ms>=window->present_at_ms?now_ms-window->present_at_ms:0;
		if(elapsed<window->present_interval_ms&&wait>(int)(window->present_interval_ms-elapsed))
			wait=(int)(window->present_interval_ms-elapsed);
	}
	return wait==0?1:wait;
}

/*
 * A layout marked dirty starts the refresh timer with nothing invalid yet, and
 * an active window draws by frame opportunities, so nothing would stop it: it
 * would ask for every frame. Lay out now, and stop it if nothing came of that.
 */
static void aux_lv_settle_layout(aux_lv_window*window,lv_timer_t*refr){
	lv_display_t*display=window->display;
	lv_obj_t*const roots[]={
		lv_display_get_screen_active(display),lv_display_get_screen_prev(display),
		lv_display_get_layer_bottom(display),lv_display_get_layer_top(display),
		lv_display_get_layer_sys(display),
	};
	if(lv_timer_get_paused(refr)||display->inv_p)return;
	for(size_t i=0;i<sizeof(roots)/sizeof(roots[0]);i++)
		if(roots[i])lv_obj_update_layout(roots[i]);
	if(!display->inv_p)lv_timer_pause(refr);
}

static int aux_lv_request_frame(aux_lv_window*window,uint32_t next_timer){
	struct timespec now;
	uint64_t earliest=0,cookie;
	bool continuous;
	int r;
	if(!window->client.mapping||window->needs_present||window->client.frame_pending)
		return 0;
	if(window->client.activity){
		if(!window_activity_draws(window->client.activity))return 0;
		continuous = next_timer <= window->refresh_period_ms ||
			lv_anim_count_running() > 0 || window->continuous_frame ||
			(window->pointer && (window->pointer_pressed ||
					     lv_indev_get_scroll_obj(window->pointer)));
		if (!continuous && next_timer == LV_NO_TIMER_READY)
			return 0;
	} else {
		if (window->eink_policy || window->frame_clock_unsupported ||
		    !window->refresh_requested)
			return 0;
		continuous = lv_anim_count_running() > 0 || window->continuous_frame ||
			(window->pointer && (window->pointer_pressed ||
					     lv_indev_get_scroll_obj(window->pointer))) ||
			(window->display && window->display->inv_p > 0);
		if (!continuous)
			return 0;
	}
	if(!continuous){
		clock_gettime(CLOCK_MONOTONIC,&now);
		earliest=(uint64_t)now.tv_sec*1000000000ULL+(uint64_t)now.tv_nsec;
		if((uint64_t)next_timer>UINT64_MAX/1000000ULL-
			earliest/1000000ULL)earliest=UINT64_MAX;
		else earliest+=((uint64_t)next_timer)*1000000ULL;
	}
	cookie=++window->frame_cookie;
	if(!cookie)cookie=++window->frame_cookie;
	r=gui_window_client_request_frame(&window->client,
		window->client.frame_clock_generation,cookie,earliest,NULL);
	if(r==0)window->frame_continuous=continuous;
	if(r<0&&!window->client.activity&&errno==ENOTSUP){
		window->frame_clock_unsupported=true;
		return 0;
	}
	if(r<0&&errno==ESTALE)return 0;
	if(r<0&&(errno==EALREADY||errno==EAGAIN||errno==ENOTSUP||errno==ENODEV))return 0;
	/* A busy output answers late; the next turn asks again. */
	if(r<0&&errno==ETIMEDOUT)return 0;
	return r;
}

int aux_lv_window_schedule_frame(aux_lv_window*window){
	if(!window||!window->alive){
		errno=EINVAL;
		return -1;
	}
	/* What is invalid stays so, and the poll that resumes draws it. */
	if(aux_lv_window_paused(window))return 0;
	if(aux_lv_request_frame(window,0)<0)return -1;
	if(!window->client.frame_pending&&window->display){
		lv_timer_t*refr=lv_display_get_refr_timer(window->display);
		if(refr){
			lv_timer_reset(refr);
			lv_timer_resume(refr);
		}
	}
	return 0;
}

int aux_lv_window_poll(aux_lv_window*window,int timeout_ms){
	struct window_event event;
	int ready;
	struct timespec start,now,iter_at;
	int remaining=timeout_ms;
	int dt,wait_ms;
	uint32_t next_timer;
	bool paused;
	uint32_t observer_wait;
	/* An active app host returns after one wait for its tick, not without waiting. */
	bool wait_once=false;

	if(!window||!window->alive){errno=EINVAL;return -1;}
	clock_gettime(CLOCK_MONOTONIC,&start);
	if(!window->last_tick_valid){
		window->last_tick_at=start;
		window->last_tick_valid=true;
	}
	if(!aux_lv_clock_valid){
		aux_lv_clock_at=start;
		aux_lv_clock_valid=true;
	}
	for(;;){
		clock_gettime(CLOCK_MONOTONIC,&iter_at);
		if(!window->client.activity&&window->client.mapping_stale&&aux_lv_reconfigure(window)<0)return -1;
		aux_lv_stop_animations(window);
		if(aux_lv_drain_window_events(window)<0)return -1;
		if(!window->alive)return 0;
		if(aux_lv_dispatch_transient_events(window)<0)return -1;
		if(!window->alive)return 0;
		if(window->client.activity&&(!window->client.mapping||window->client.mapping_stale)&&
			aux_lv_reconfigure(window)<0)return -1;
		/* Also without a surface: only the observer reads what makes the wake fd ready. */
		clock_gettime(CLOCK_MONOTONIC,&now);
		observer_wait=UINT32_MAX;
		if(window->poll_observer){
			int observed;
			window->callers++;
			observed=window->poll_observer(
				window->poll_opaque,window,
				(uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000),
				&observer_wait
			);
			window->callers--;
			if(window->destroying){
				if(!window->callers)free(window);
				return AUX_LV_WINDOW_DESTROYED;
			}
			if(observed<0)return -1;
		}
		if(!window->alive)return 0;
		if(window->client.activity){
			if(!window->client.mapping){
				bool woken;
				if(timeout_ms==0)return 0;
				if(timeout_ms>0){
					remaining=timeout_ms-aux_lv_ms_since(&start,&iter_at);
					if(remaining<=0)return 0;
				}
				if(observer_wait<=INT_MAX&&(remaining<0||(int)observer_wait<remaining))
					remaining=(int)observer_wait;
				if(gui_window_client_wait_ready(
					&window->client,window->wake_fd,remaining,&woken
				)<0)return errno==EINTR?0:-1;
				timeout_ms=0;
				continue;
			}
			if(timeout_ms<0&&window->client.activity!=WINDOW_ACTIVITY_PAUSED)wait_once=true;
		}
		paused=aux_lv_window_paused(window);
		clock_gettime(CLOCK_MONOTONIC,&now);
		if(paused)next_timer=LV_NO_TIMER_READY,window->last_tick_at=now;
		else{
			/* LVGL shares one global tick clock across all windows in a process. */
			dt=aux_lv_ms_since(&aux_lv_clock_at,&now);
			if(dt<1){
				if((window->client.activity&&window->client.frame_pending&&timeout_ms!=0)||
					lv_anim_count_running()>0){
					dt=0;
				}else{
					dt=1;
					aux_lv_clock_at=now;
				}
			}else if(dt>(int)AUX_LV_IDLE_WAIT_MS){
				/* The wait below may sleep up to the idle bound; LVGL's clock has to cover it. */
				dt=(int)AUX_LV_IDLE_WAIT_MS;
				aux_lv_clock_at=now;
			}else{
				aux_lv_advance_tick_at(&aux_lv_clock_at,dt);
			}
			window->last_tick_at=aux_lv_clock_at;
			if(dt>0)aux_lv_tick((uint32_t)dt);
			aux_lv_continue_scroll(window);
			aux_lv_continue_transients(window);
			if((window->client.activity||(!window->eink_policy&&!window->frame_clock_unsupported))&&
				!window->client.frame_pending&&
				lv_anim_count_running()>0&&lv_anim_get_timer())
				lv_timer_ready(lv_anim_get_timer());
			if((window->client.activity||(!window->eink_policy&&
				!window->frame_clock_unsupported&&window->refresh_requested))&&
				window->display){
				lv_timer_t*refr=lv_display_get_refr_timer(window->display);
				if(refr){
					lv_timer_reset(refr);
					if(!window->client.activity&&!window->client.frame_pending&&
						!window->needs_present&&!window->display->inv_p)
						lv_timer_pause(refr);
					else if(window->client.activity)aux_lv_settle_layout(window,refr);
				}
			}
			next_timer=aux_lv_timer_handler();
		}
		aux_lv_stop_animations(window);
		if(!paused&&window->client.mapping&&window->display&&window->display->inv_p>0){
			if(window->client.activity){
				if(window_activity_draws(window->client.activity)&&
					!(window->client.frame_pending&&window->frame_continuous))
					lv_refr_now(window->display);
			}else if(!window->eink_policy&&!window->needs_present&&
				window->refresh_requested&&
				lv_display_is_invalidation_enabled(window->display)){
				bool due;
				if(!window->frame_clock_unsupported){
					due=!(window->client.frame_pending&&window->frame_continuous);
				}else{
					due=!window->render_start_valid;
					if(!due){
						uint64_t now_ms=(uint64_t)now.tv_sec*1000U+
							(uint64_t)now.tv_nsec/1000000U;
						uint64_t elapsed=now_ms>=window->render_start_ms?
							now_ms-window->render_start_ms:0;
						uint32_t period=window->refresh_period_ms>1U?
							window->refresh_period_ms-1U:1U;
						due=elapsed>=period;
					}
				}
				if(due)lv_refr_now(window->display);
			}
		}
		if(observer_wait<next_timer)next_timer=observer_wait;
		clock_gettime(CLOCK_MONOTONIC,&now);
		if((ready=aux_lv_window_present(window))<0)return -1;
		if(ready==AUX_LV_WINDOW_DESTROYED)return AUX_LV_WINDOW_DESTROYED;
		if(aux_lv_present_transients(window,0)<0)return -1;
		/* Nothing is drawn while paused, and animations stopped by the frozen tick never end. */
		if(!paused&&aux_lv_request_frame(window,next_timer)<0)return -1;
		if(window->client.mapping_stale)continue;
		clock_gettime(CLOCK_MONOTONIC,&now);
		dt=aux_lv_ms_since(&aux_lv_clock_at,&now);
		if(!paused&&dt>0){
			uint32_t elapsed=(uint32_t)dt;
			if(elapsed>AUX_LV_IDLE_WAIT_MS){
				elapsed=AUX_LV_IDLE_WAIT_MS;
				aux_lv_clock_at=now;
			}else{
				aux_lv_advance_tick_at(&aux_lv_clock_at,dt);
			}
			window->last_tick_at=aux_lv_clock_at;
			aux_lv_tick(elapsed);
			next_timer=next_timer>elapsed?next_timer-elapsed:0;
		}
		if(!window->alive)return 0;
		if(timeout_ms==0)return 0;
		if(timeout_ms>0){
			remaining=timeout_ms-aux_lv_ms_since(&start,&now);
			if(remaining<=0)return 0;
		}
		/*
		 * Present queues WINDOW_EVENT_FRAME on this fd. Discard those
		 * completions and leave the wait loop so a FRAME flood cannot
		 * pin this function and drop pointer buttons.
		 */
		wait_ms=aux_lv_wait_ms(window,next_timer,timeout_ms<0?-1:remaining);
		{
			struct timespec wait_start;
			clock_gettime(CLOCK_MONOTONIC,&wait_start);
			for(;;){
				int left=wait_ms<0?-1:wait_ms-aux_lv_ms_since(&wait_start,&now);
				bool woken=false;
				if(left<1&&wait_ms>=0)left=1;
				ready=gui_window_client_wait_event_wake(
					&window->client,&event,window->wake_fd,left,&woken
				);
				if(woken)wait_once=true;
				/* A long sleep is real time: count it before its events start anything. */
				clock_gettime(CLOCK_MONOTONIC,&now);
				dt=aux_lv_ms_since(&aux_lv_clock_at,&now);
				if(!paused&&dt>(int)AUX_LV_IDLE_WAIT_MS){
					aux_lv_clock_at=now;
					window->last_tick_at=now;
					aux_lv_tick((uint32_t)dt);
				}
				if(ready>0){
					bool only_frame=event.type==WINDOW_EVENT_FRAME||
						(!window->eink_policy&&event.type==WINDOW_EVENT_COMMIT_DONE);
					bool had_pending=window->client.frame_pending;
					int dispatched=aux_lv_dispatch_queued_first_count(window,true,&event);
					if(dispatched<0)return -1;
					if(!window->alive)return 0;
					if(aux_lv_dispatch_transient_events(window)<0)return -1;
					if(!window->alive)return 0;
					if(only_frame&&dispatched==0&&had_pending&&window->client.frame_pending){
						clock_gettime(CLOCK_MONOTONIC,&now);
						if(wait_ms<0||aux_lv_ms_since(&wait_start,&now)<wait_ms)continue;
					}
				}else if(ready<0&&errno!=EAGAIN&&errno!=ETIMEDOUT)return -1;
				break;
			}
		}
		if(wait_once)return 0;
		if(timeout_ms!=0){
			clock_gettime(CLOCK_MONOTONIC,&now);
		}
	}
}

int aux_lv_window_idle(aux_lv_window*window,int timeout_ms){
	struct window_event event;
	struct timespec start,now;
	int remaining,ready,wait_ms;

	if(!window||!window->alive){errno=EINVAL;return -1;}
	clock_gettime(CLOCK_MONOTONIC,&start);
	for(;;){
		if(window->client.mapping_stale&&aux_lv_reconfigure(window)<0)return -1;
		if(aux_lv_window_dispatch_input(window)<0)return -1;
		if(!window->alive)return 0;
		if(timeout_ms==0)return 0;
		clock_gettime(CLOCK_MONOTONIC,&now);
		if(timeout_ms>0){
			remaining=timeout_ms-aux_lv_ms_since(&start,&now);
			if(remaining<=0)return 0;
		}else remaining=16;
		wait_ms=remaining>16?16:remaining;
		ready=gui_window_client_wait_event(&window->client,&event,wait_ms);
		if(ready>0){
			if(event.type!=WINDOW_EVENT_FRAME){
				if(aux_lv_dispatch_input_event(window,&event)<0)return -1;
			}
			if(!window->alive)return 0;
			if(aux_lv_window_dispatch_input(window)<0)return -1;
			if(!window->alive)return 0;
		}else if(ready<0&&errno!=EAGAIN&&errno!=ETIMEDOUT)return -1;
		if(timeout_ms>0){
			clock_gettime(CLOCK_MONOTONIC,&now);
			if(aux_lv_ms_since(&start,&now)>=timeout_ms)return 0;
		}
	}
}
