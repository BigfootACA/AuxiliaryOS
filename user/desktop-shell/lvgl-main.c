/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ime-host.h"
#include"axis-navigation.h"
#include"input-options.h"
#include"desktop-list.h"
#include"desktop-shortcuts.h"
#include"desktop-tabs.h"
#include"keyboard-grid.h"
#include"production-accessibility.h"
#include"launcher-apps.h"
#include"launcher-page.h"
#include"lock.h"
#include"mobile-history.h"
#include"notification-store.h"
#include"session-menu.h"
#include"icons.h"
#include"search-query.h"
#include"wallpaper.h"
#include"task-preview.h"
#include<gui/activity.h>
#include<gui/font.h>
#include<gui/lvgl-window.h>
#include<gui/lvgl-evdev.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<gui/i18n.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/reboot.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<time.h>
#include<unistd.h>

#define SHELL_INITIAL_DESKTOPS 8U
#define SHELL_SHADE_NOTIFS DESKTOP_SHELL_NOTIFICATION_CAPACITY
#define SHELL_PANEL_HEIGHT WM_DESKTOP_PANEL_HEIGHT
#define SHELL_PANEL_CLOCK_WIDTH 80U
#define SHELL_PANEL_COMPACT_RIGHT_RESERVE 80U
#define SHELL_PANEL_SESSION_WIDTH 56U
#define SHELL_PANEL_SESSION_LEFT_GAP 8U
#define SHELL_LAUNCHER_TITLE "Apps Launcher"
#define SHELL_LAUNCHER_WIDTH 360U
#define SHELL_LAUNCHER_HEIGHT 384U
#define SHELL_LAUNCHER_X 8
#define SHELL_LAUNCHER_PAD 8
#define SHELL_LAUNCHER_FOOTER_HEIGHT 32U
#define SHELL_LAUNCHER_PAGE_BUTTON_WIDTH 40U
#define SHELL_LAUNCHER_SEARCH_HEIGHT 36U
#define SHELL_LAUNCHER_TILE_HEIGHT 72U
#define SHELL_LAUNCHER_ICON_SIZE 32U
#define SHELL_GESTURE_EDGE 24
#define SHELL_GESTURE_BACK 64
#define SHELL_GESTURE_HOME 80
#define SHELL_GESTURE_TASKS 140
#define SHELL_TASK_MIN_WIDTH 96U
#define SHELL_TASK_MAX_WIDTH 160U
#define SHELL_TASK_GAP 4U
#define SHELL_TASK_PAGE_WIDTH 28U
#define SHELL_TASK_PREVIEW_MAX_WIDTH 256U
#define SHELL_TASK_PREVIEW_MAX_HEIGHT 144U
#define SHELL_SHORTCUT_ICON_SIZE 48U
#define SHELL_SHORTCUT_ICON_GLYPH 28U
#define SHELL_DOCK_PADDING_X 16U
#define SHELL_DOCK_PADDING_Y 12U
#define SHELL_DOCK_RADIUS 12
#define SHELL_DOCK_BOTTOM_GAP 20
#define SHELL_SHORTCUT_CAPTION_MAX 32U
#define SHELL_ACTIVITY_RETRY_MS 1000U

typedef enum shell_mode_kind{
	SHELL_MODE_AUTO,
	SHELL_MODE_DESKTOP,
	SHELL_MODE_MOBILE,
}shell_mode_kind;

typedef enum shell_theme_kind{
	SHELL_THEME_DARK,
	SHELL_THEME_LIGHT,
	SHELL_THEME_HIGH_CONTRAST,
}shell_theme_kind;

typedef enum shell_mobile_view{
	SHELL_MOBILE_HOME,
	SHELL_MOBILE_APP,
	SHELL_MOBILE_TASKS,
}shell_mobile_view;

typedef struct shell_theme{
	lv_color_t background;
	lv_color_t surface;
	lv_color_t surface_alt;
	lv_color_t foreground;
	lv_color_t muted;
	lv_color_t accent;
	lv_color_t accent_text;
	lv_color_t border;
}shell_theme;

typedef struct shell_launcher_layout{
	desktop_shell_launcher_page page;
	gui_rect query;
	gui_rect previous;
	gui_rect indicator;
	gui_rect next;
	uint32_t columns;
}shell_launcher_layout;

typedef struct shell_notification_action_target{
	uint32_t id;
	uint32_t action_index;
}shell_notification_action_target;

typedef struct shell_state{
	unsigned output;
	const char*socket_path;
	const char*notification_socket_path;
	aux_lv_window*window;
	aux_lv_window*launcher_window;
	shell_prefs prefs;
	uint32_t status_h;
	uint32_t nav_h;
	shell_lock lock;
	shell_session_menu session_menu;
	shell_ime ime;
	bool locked;
	uint64_t last_input_ms;
	uint64_t last_activity_query_ms;
	int32_t press_x;
	int32_t press_y;
	bool dragging_gesture;
	shell_mode_kind requested_mode;
	shell_mode_kind ui_mode;
	shell_theme_kind theme_kind;
	shell_theme theme;
	shell_mobile_view mobile_view;
	desktop_shell_mobile_history mobile_history;
	desktop_shell_task_preview_cache task_previews;
	lv_obj_t*desktop_top;
	lv_obj_t*desktop_apps;
	lv_obj_t*desktop_workspace;
	lv_obj_t*desktop_dock;
	lv_obj_t*task_bar;
	lv_obj_t*desktop_session;
	lv_obj_t*clock_label;
	lv_obj_t*desktop_clock_box;
	lv_obj_t*launcher;
	lv_obj_t*mobile_status;
	lv_obj_t*status_icons;
	lv_obj_t*notif_badge;
	lv_obj_t*mobile_nav;
	lv_obj_t*mobile_workspace;
	lv_obj_t*mobile_app_label;
	lv_obj_t*mobile_app_grid;
	lv_obj_t*mobile_app_previous;
	lv_obj_t*mobile_app_page;
	lv_obj_t*mobile_app_next;
	lv_obj_t*mobile_task_grid;
	lv_obj_t*mobile_shade;
	lv_obj_t*shade_list;
	lv_obj_t*shade_quick[4];
	lv_obj_t*shade_clear;
	lv_obj_t*shade_session;
	lv_obj_t*shade_notification_cards[SHELL_SHADE_NOTIFS];
	lv_obj_t*shade_notification_closes[SHELL_SHADE_NOTIFS];
	lv_obj_t*shade_notification_actions[SHELL_SHADE_NOTIFS][NOTIFICATION_ACTION_MAX];
	shell_notification_action_target shade_notification_action_targets[SHELL_SHADE_NOTIFS][NOTIFICATION_ACTION_MAX];
	lv_obj_t*search_field;
	char*search_query;
	size_t search_query_length;
	size_t search_query_capacity;
	desktop_shell_launcher_apps apps;
	size_t launcher_page;
	size_t launcher_selection;
	shell_launcher_layout launcher_layout;
	size_t desktop_shortcut_page;
	size_t desktop_shortcut_selection;
	desktop_shell_shortcut_layout desktop_shortcut_layout;
	bool desktop_shortcut_restore;
	desktop_shell_desktop_list desktops;
	desktop_shell_desktop_list desktop_scratch;
	size_t active_desktop;
	size_t desktop_page;
	bool desktop_page_follow_active;
	size_t task_page;
	bool task_page_follow_active;
	int64_t vertical_axis_remainder;
	int64_t horizontal_axis_remainder;
	size_t active_task;
	uint32_t active_window_id;
	char active_title[64];
	uint64_t task_signature;
	bool task_signature_valid;
	desktop_shell_notification_store notifications;
	notification_summary notification_scratch[DESKTOP_SHELL_NOTIFICATION_CAPACITY];
	bool qs_wifi;
	bool qs_bt;
	bool qs_mute;
	bool shade_open;
	bool shade_dragging;
	int32_t shade_press_y;
	int32_t shade_height;
	aux_lv_evdev*inputs;
	size_t input_count;
	uint32_t width;
	uint32_t height;
	bool launcher_open;
	bool once;
	bool running;
	bool alt_pressed;
	bool ctrl_pressed;
	bool meta_pressed;
	bool shift_pressed;
	desktop_shell_production_accessibility accessibility;
	bool accessibility_ready;
	desktop_shell_input_specs pending_inputs;
	pid_t supervisor_pid;
}shell_state;

static volatile int shell_stopping;
static bool shell_need_ttf_apply;
static uint64_t shell_restack_cookie=2;
static bool shell_launcher_needs_refresh;
static bool shell_launcher_want;
static bool shell_launcher_want_valid;
static bool shell_chrome_dirty=true;

static size_t shell_launcher_selected_app(const shell_state*state);
static size_t shell_task_title_limit(
	const char*title,size_t length,const lv_font_t*font,size_t width
);

typedef struct shell_launcher_tile{
	int32_t x;
	int32_t y;
	int32_t w;
	int32_t h;
	uint32_t pixel;
	size_t app_index;
	const char*program;
	char glyph[4];
	char caption[32];
}shell_launcher_tile;

typedef enum shell_launcher_press_kind{
	SHELL_LAUNCHER_PRESS_NONE,
	SHELL_LAUNCHER_PRESS_POINTER,
	SHELL_LAUNCHER_PRESS_TOUCH,
}shell_launcher_press_kind;

typedef struct shell_taskbar_layout{
	int32_t x;
	int32_t previous_x;
	int32_t next_x;
	uint32_t stride;
	uint32_t item_width;
	size_t capacity;
	size_t first;
	size_t shown;
	size_t page;
	size_t page_count;
	bool paged;
}shell_taskbar_layout;

static shell_launcher_tile*shell_launcher_tiles;
static size_t shell_launcher_tile_capacity;
static size_t shell_launcher_tile_count;
static bool shell_launcher_painted;
static shell_launcher_press_kind shell_launcher_press;
static uint32_t shell_launcher_touch_slot;
static int32_t shell_launcher_press_x;
static int32_t shell_launcher_press_y;
static shell_state shell_main;

static int shell_handle_key(shell_state*state,uint16_t code,int32_t value);
static int shell_evdev_key(void*opaque,uint16_t code,int32_t value);
static void shell_set_launcher_open(shell_state*state,bool open);
static int shell_show_session_menu(shell_state*state);
static int shell_publish_accessibility(shell_state*state);
static int shell_handle_accessibility_event(
	shell_state*state,desktop_shell_production_accessibility_surface_kind kind,
	const struct window_event*event
);
static const char*shell_app_glyph(const char*program);
static lv_color_t shell_app_color(const char*program,lv_color_t fallback);
static void shell_clear_children(lv_obj_t*obj);
static void shell_refresh_desktop_shortcut_widgets(shell_state*state);
static void shell_refresh_desktop_top_widgets(shell_state*state);
static void shell_stock_refresh(aux_lv_window*window);

static const struct{
	const char*name;
	const char*program;
}shell_default_apps[]={
	{"Terminal","/bin/terminal"},
	{"Files","/bin/file-manager"},
	{"Settings","/bin/settings"},
	{"System Monitor","/bin/system-monitor"},
	{"Text Editor","/bin/text-editor"},
	{"Calculator","/bin/calculator"},
	{"Image Viewer","/bin/image-viewer"},
};

static int shell_seed_apps(shell_state*state){
	for(size_t index=0;index<ARRAY_SIZE(shell_default_apps);index++)
		if(desktop_shell_launcher_apps_add(
			&state->apps,shell_default_apps[index].name,shell_default_apps[index].program
		)<0)return -1;
	return 0;
}

static int shell_launcher_tiles_reserve(size_t required){
	shell_launcher_tile*tiles;
	size_t capacity;
	if(required<=shell_launcher_tile_capacity)return 0;
	capacity=shell_launcher_tile_capacity?:16U;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*tiles)){errno=EOVERFLOW;return -1;}
	if(!(tiles=calloc(capacity,sizeof(*tiles))))return -1;
	if(shell_launcher_tile_count)
		memcpy(tiles,shell_launcher_tiles,shell_launcher_tile_count*sizeof(*tiles));
	free(shell_launcher_tiles);
	shell_launcher_tiles=tiles,shell_launcher_tile_capacity=capacity;
	return 0;
}

static void shell_clear_apps(shell_state*state){
	if(state)desktop_shell_launcher_apps_clear(&state->apps);
	free(shell_launcher_tiles);
	shell_launcher_tiles=NULL;
	shell_launcher_tile_capacity=0;
	shell_launcher_tile_count=0;
}

static uint32_t shell_launcher_window_height(const shell_state*state){
	uint32_t available,height,width,padding,gap,search_height,tile_height;
	size_t columns,rows,count;
	uint64_t content_height;
	if(!state||state->height<=SHELL_PANEL_HEIGHT+SHELL_LAUNCHER_PAD)return 0;
	available=state->height-SHELL_PANEL_HEIGHT-SHELL_LAUNCHER_PAD;
	width=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	padding=SHELL_LAUNCHER_PAD;
	gap=8U;
	search_height=SHELL_LAUNCHER_SEARCH_HEIGHT;
	tile_height=SHELL_LAUNCHER_TILE_HEIGHT;
	columns=width>=320U?3U:width>=160U?2U:1U;
	count=state->apps.count?:1U;
	rows=count/columns+(count%columns!=0);
	content_height=(uint64_t)padding+search_height+gap+
		(uint64_t)rows*tile_height+(uint64_t)(rows-1U)*gap+padding;
	height=content_height>UINT32_MAX?UINT32_MAX:(uint32_t)content_height;
	if(height>SHELL_LAUNCHER_HEIGHT)height=SHELL_LAUNCHER_HEIGHT;
	if(height>available)height=available;
	return height;
}

static size_t shell_launcher_rows(uint32_t height,uint32_t gap,uint32_t tile_height){
	uint64_t rows;
	if(!tile_height)tile_height=1;
	rows=((uint64_t)height+gap)/((uint64_t)tile_height+gap);
	return rows?(size_t)rows:1U;
}

static desktop_shell_launcher_page shell_launcher_paginate(
	size_t count,size_t requested_page,uint32_t columns,uint32_t height,
	uint32_t gap,uint32_t tile_height,uint32_t footer_height,size_t*row_count
){
	desktop_shell_launcher_page page;
	size_t rows;
	if(!columns)columns=1;
	rows=shell_launcher_rows(height,gap,tile_height);
	page=desktop_shell_launcher_page_make(count,(size_t)columns*rows,requested_page);
	if(page.paged){
		height=height>footer_height+gap?height-footer_height-gap:0;
		rows=shell_launcher_rows(height,gap,tile_height);
		page=desktop_shell_launcher_page_make(count,(size_t)columns*rows,requested_page);
	}
	if(row_count)*row_count=rows;
	return page;
}

static bool shell_launcher_rect_hit(const gui_rect*rect,int32_t x,int32_t y){
	return rect&&rect->width&&rect->height&&x>=rect->x&&y>=rect->y&&
		(int64_t)x<(int64_t)rect->x+rect->width&&
		(int64_t)y<(int64_t)rect->y+rect->height;
}

static void shell_harden_chrome(lv_obj_t*obj){
	if(!obj)return;
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLL_WITH_ARROW);
	lv_obj_clear_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
}

static uint32_t shell_color_bgra(lv_color_t color){
	return 0xFF000000U|(lv_color_to_u32(color)&0x00FFFFFFU);
}

static lv_color_t shell_panel_text(bool active){
	return active?shell_main.theme.accent_text:shell_main.theme.foreground;
}

static int shell_fetch_task_preview(
	void*opaque,uint32_t id,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	shell_state*state=opaque;
	if(!state){errno=EINVAL;return -1;}
	return gui_wm_client_snapshot(
		state->socket_path,id,width,height,pixels,capacity,result
	);
}

static void shell_task_preview_descriptor_delete(lv_event_t*event){
	free(lv_event_get_user_data(event));
}

static lv_obj_t*shell_create_task_preview_image(
	lv_obj_t*parent,const desktop_shell_task_preview*preview,
	uint32_t maximum_width,uint32_t maximum_height
){
	lv_image_dsc_t*descriptor;
	lv_obj_t*image;
	uint32_t width,height;
	if(!parent||!preview||!preview->pixels||preview->size>UINT32_MAX)return NULL;
	if(desktop_shell_task_preview_size(
		preview->width,preview->height,maximum_width,maximum_height,
		&width,&height
	)<0)return NULL;
	if(!(descriptor=calloc(1,sizeof(*descriptor))))return NULL;
	descriptor->header.magic=LV_IMAGE_HEADER_MAGIC;
	descriptor->header.cf=LV_COLOR_FORMAT_ARGB8888;
	descriptor->header.w=preview->width;
	descriptor->header.h=preview->height;
	descriptor->header.stride=preview->stride;
	descriptor->data_size=(uint32_t)preview->size;
	descriptor->data=preview->pixels;
	image=lv_image_create(parent);
	if(!image){
		free(descriptor);
		return NULL;
	}
	lv_image_set_src(image,descriptor);
	lv_image_set_inner_align(image,LV_IMAGE_ALIGN_STRETCH);
	lv_obj_set_size(image,(int32_t)width,(int32_t)height);
	lv_obj_center(image);
	shell_harden_chrome(image);
	lv_obj_add_event_cb(
		image,shell_task_preview_descriptor_delete,LV_EVENT_DELETE,descriptor
	);
	return image;
}

static int shell_list_windows(
	const char*socket_path,struct wm_window_info**windows,size_t*count
){
	struct wm_window_info*list=NULL;
	size_t capacity=0,found=0;
	if(!windows||!count){errno=EINVAL;return -1;}
	*windows=NULL,*count=0;
	if(gui_wm_client_list(socket_path,NULL,0,&found)<0)return -1;
	while(found){
		if(found>SIZE_MAX/sizeof(*list)){
			free(list);
			errno=EOVERFLOW;
			return -1;
		}
		if(capacity<found){
			struct wm_window_info*resized=realloc(list,found*sizeof(*list));
			if(!resized){free(list);return -1;}
			list=resized;
			capacity=found;
		}
		if(gui_wm_client_list(socket_path,list,capacity,&found)<0){
			free(list);
			return -1;
		}
		if(found<=capacity)break;
	}
	*windows=list,*count=found;
	return 0;
}

static void shell_fill_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,int32_t width,int32_t height,uint32_t pixel
){
	int64_t left,top,right,bottom,row,col;
	if(!fb||width<=0||height<=0||!fb_w||!fb_h||fb_stride<fb_w)return;
	left=x,top=y;
	right=left+(int64_t)width;
	bottom=top+(int64_t)height;
	if(left<0)left=0;
	if(top<0)top=0;
	if(right>(int64_t)fb_w)right=fb_w;
	if(bottom>(int64_t)fb_h)bottom=fb_h;
	if(right<=left||bottom<=top)return;
	for(row=top;row<bottom;row++){
		uint32_t*destination=fb+(size_t)row*fb_stride+(size_t)left;
		for(col=left;col<right;col++)*destination++=pixel;
	}
}

static void shell_fill_span(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int64_t x,int64_t y,int64_t width,uint32_t pixel
){
	int64_t left=x,right;
	uint32_t*destination;
	if(!fb||width<=0||y<0||y>=(int64_t)fb_h||!fb_w||!fb_h||fb_stride<fb_w)
		return;
	right=x+width;
	if(left<0)left=0;
	if(right>(int64_t)fb_w)right=fb_w;
	if(right<=left)return;
	destination=fb+(size_t)y*fb_stride+(size_t)left;
	for(;left<right;left++)*destination++=pixel;
}

static bool shell_round_inside(
	int32_t x,int32_t y,int32_t width,int32_t height,int32_t radius
){
	int32_t cx,cy;
	int64_t dx,dy;
	if(radius<=0)return true;
	if((x>=radius&&x<width-radius)||(y>=radius&&y<height-radius))return true;
	cx=x<radius?radius-1:width-radius;
	cy=y<radius?radius-1:height-radius;
	dx=(int64_t)x-cx,dy=(int64_t)y-cy;
	return dx*dx+dy*dy<=(int64_t)radius*radius;
}

static void shell_fill_round_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,int32_t width,int32_t height,
	int32_t radius,uint32_t pixel
){
	int32_t row,first,last;
	if(!fb||width<=0||height<=0)return;
	radius=MIN(radius,MIN(width,height)/2);
	if(radius<=0){shell_fill_rect(fb,fb_w,fb_h,fb_stride,x,y,width,height,pixel);return;}
	for(row=0;row<height;row++){
		if(row>=radius&&row<height-radius){
			shell_fill_span(
				fb,fb_w,fb_h,fb_stride,(int64_t)x,(int64_t)y+row,width,pixel
			);
			continue;
		}
		first=0;
		while(first<width&&!shell_round_inside(
			first,row,width,height,radius
		))first++;
		if(first>=width)continue;
		last=width-1;
		while(last>first&&!shell_round_inside(
			last,row,width,height,radius
		))last--;
		shell_fill_span(
			fb,fb_w,fb_h,fb_stride,(int64_t)x+first,(int64_t)y+row,
			(int64_t)last-first+1,pixel
		);
	}
}

static void shell_stroke_round_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,int32_t width,int32_t height,
	int32_t radius,int32_t thickness,uint32_t pixel,uint32_t inner
){
	if(!fb||width<=0||height<=0||thickness<=0)return;
	shell_fill_round_rect(fb,fb_w,fb_h,fb_stride,x,y,width,height,radius,pixel);
	if(width<=thickness*2||height<=thickness*2)return;
	shell_fill_round_rect(
		fb,fb_w,fb_h,fb_stride,x+thickness,y+thickness,
		width-thickness*2,height-thickness*2,radius-thickness,inner
	);
}

static void shell_draw_panel_control(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,int32_t width,int32_t height,
	const shell_theme*theme,bool active
){
	lv_color_t fill,edge;
	int32_t radius;
	if(!fb||!theme||width<=0||height<=0)return;
	fill=active?theme->accent:theme->surface_alt;
	edge=lv_color_lighten(fill,LV_OPA_10);
	radius=height>=24?8:6;
	shell_fill_round_rect(
		fb,fb_w,fb_h,fb_stride,x,y,width,height,radius,shell_color_bgra(fill)
	);
	shell_stroke_round_rect(
		fb,fb_w,fb_h,fb_stride,x,y,width,height,radius,1,
		shell_color_bgra(edge),shell_color_bgra(fill)
	);
	if(active&&width>16)shell_fill_round_rect(
		fb,fb_w,fb_h,fb_stride,x+8,y+height-3,width-16,2,1,
		shell_color_bgra(lv_color_lighten(theme->accent,LV_OPA_20))
	);
}

static void shell_draw_apps_glyph(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,uint32_t pixel
){
	for(int32_t row=0;row<2;row++)for(int32_t column=0;column<2;column++)
		shell_fill_round_rect(
			fb,fb_w,fb_h,fb_stride,x+column*6,y+row*6,4,4,1,pixel
		);
}

static void shell_stop_display_refresh(lv_obj_t*screen){
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	if(!display)return;
	if(lv_display_is_invalidation_enabled(display))
		lv_display_enable_invalidation(display,false);
	if(lv_display_get_refr_timer(display))lv_timer_pause(lv_display_get_refr_timer(display));
}

static bool shell_is_shell_surface(const char*title){
	return title&&(
		!strcmp(title,"Desktop Shell")||
		!strcmp(title,"Notifications")||
		!strcmp(title,"Window Frame")||
		!strcmp(title,"Lock Screen")||
		!strcmp(title,"System IME")||
		!strcmp(title,"Apps Launcher")||
		!strcmp(title,"Session")||
		!strcmp(title,"Pointer Cursor")
	);
}

static uint32_t shell_active_desktop_id(const shell_state*state){
	if(state&&state->active_desktop<state->desktops.count)
		return state->desktops.items[state->active_desktop];
	return WINDOW_UAPI_DESKTOP_DEFAULT;
}

static int shell_sync_desktops(shell_state*state){
	gui_window_client*client;
	struct window_ioctl_desktop active,desktop;
	desktop_shell_desktop_list*desktops;
	desktop_shell_desktop_list previous;
	uint32_t active_id=WINDOW_UAPI_DESKTOP_DEFAULT;
	size_t active_index;
	bool changed;
	if(!state||!state->window){errno=EINVAL;return -1;}
	client=aux_lv_window_client(state->window);
	if(!client){errno=EINVAL;return -1;}
	desktops=&state->desktop_scratch;
	desktops->count=0;
	if(client->caps.features&WINDOW_FEATURE_DESKTOPS){
		if(gui_window_client_desktop_get(
			client,WINDOW_UAPI_DESKTOP_ACTIVE,&active
		)<0)goto fail;
		active_id=active.id;
	}
	if(!(client->caps.features&WINDOW_FEATURE_DESKTOPS)){
		if(desktop_shell_desktop_list_append(desktops,WINDOW_UAPI_DESKTOP_DEFAULT)<0)
			goto fail;
	}else{
		if(!state->desktops.count)for(uint32_t requested=1;requested<SHELL_INITIAL_DESKTOPS;requested++)
			(void)gui_window_client_desktop_create(client,requested,&desktop);
		for(uint32_t index=0;;index++){
			if(gui_window_client_desktop_get_index(client,index,&desktop)<0){
				if(errno==ENOENT)break;
				goto fail;
			}
			if(desktop_shell_desktop_list_append(desktops,desktop.id)<0)goto fail;
		}
	}
	if(desktop_shell_desktop_list_append(desktops,active_id)<0)goto fail;
	desktop_shell_desktop_list_sort(desktops);
	active_index=desktop_shell_desktop_list_find(desktops,active_id);
	if(active_index==SIZE_MAX){errno=EFAULT;goto fail;}
	if(!state->desktops.count||state->active_desktop!=active_index){
		state->task_page=0;
		state->task_page_follow_active=true;
		state->desktop_page_follow_active=true;
	}
	changed=state->desktops.count!=desktops->count||state->active_desktop!=active_index;
	if(!changed)for(size_t index=0;index<desktops->count;index++)
		if(state->desktops.items[index]!=desktops->items[index]){changed=true;break;}
	previous=state->desktops;
	state->desktops=*desktops;
	state->desktop_scratch=previous;
	state->desktop_scratch.count=0;
	state->active_desktop=active_index;
	if(changed)shell_chrome_dirty=true;
	return 0;
fail:
	desktops->count=0;
	return -1;
}

static desktop_shell_tab_layout shell_desktop_tabs_layout(uint32_t width){
	return desktop_shell_tab_layout_make(
		width,shell_main.desktops.count,shell_main.desktop_page
	);
}

static void shell_desktop_tabs_follow_active(uint32_t width){
	desktop_shell_tab_layout layout=shell_desktop_tabs_layout(width);
	if(shell_main.desktop_page_follow_active&&layout.capacity){
		shell_main.desktop_page=shell_main.active_desktop/layout.capacity;
		shell_main.desktop_page_follow_active=false;
	}else shell_main.desktop_page=layout.page;
}

static int32_t shell_desktop_tabs_start(uint32_t width){
	return shell_desktop_tabs_layout(width).end_x;
}

static gui_rect shell_panel_session_rect(uint32_t width){
	desktop_shell_tab_layout layout=shell_desktop_tabs_layout(width);
	if(layout.right_reserve<=SHELL_PANEL_COMPACT_RIGHT_RESERVE||
		width<layout.right_reserve)return (gui_rect){0};
	return (gui_rect){
		.x=(int32_t)(width-layout.right_reserve+SHELL_PANEL_SESSION_LEFT_GAP),
		.y=6,
		.width=SHELL_PANEL_SESSION_WIDTH,
		.height=28,
	};
}

static int shell_activate_desktop(shell_state*state,size_t index){
	gui_window_client*client,*surfaces[5];
	uint32_t previous;
	size_t count=0,moved=0;
	if(!state||index>=state->desktops.count){errno=EINVAL;return -1;}
	client=aux_lv_window_client(state->window);
	if(!client){errno=EINVAL;return -1;}
	if(index==state->active_desktop)return 0;
	previous=shell_active_desktop_id(state);
	if(state->launcher_open){
		shell_set_launcher_open(state,false);
		shell_launcher_want=false;
		shell_launcher_want_valid=false;
	}
	surfaces[count++]=client;
	if(state->launcher_window)
		surfaces[count++]=aux_lv_window_client(state->launcher_window);
	if(state->session_menu.window)
		surfaces[count++]=aux_lv_window_client(state->session_menu.window);
	if(state->lock.window)surfaces[count++]=aux_lv_window_client(state->lock.window);
	if(state->ime.window)surfaces[count++]=aux_lv_window_client(state->ime.window);
	for(;moved<count;moved++){
		if(gui_window_client_set_desktop(surfaces[moved],state->desktops.items[index])<0){
			int saved=errno;
			while(moved)(void)gui_window_client_set_desktop(surfaces[--moved],previous);
			errno=saved;
			return -1;
		}
	}
	if(gui_window_client_desktop_activate(client,state->desktops.items[index])<0){
		int saved=errno;
		while(moved)(void)gui_window_client_set_desktop(surfaces[--moved],previous);
		errno=saved;
		return -1;
	}
	state->active_desktop=index;
	state->task_page=0;
	state->task_page_follow_active=true;
	state->desktop_page_follow_active=true;
	shell_chrome_dirty=true;
	(void)shell_sync_desktops(state);
	return 0;
}

static void shell_blit_desktop_tabs(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride
){
	desktop_shell_tab_layout layout=shell_desktop_tabs_layout(fb_w);
	char label[12];
	if(!fb)return;
	for(size_t slot=0;slot<layout.shown;slot++){
		size_t index=layout.first+slot;
		int32_t x=layout.x+(int32_t)(slot*layout.stride);
		(void)snprintf(label,sizeof(label),"%zu",index+1);
		shell_draw_panel_control(
			fb,fb_w,fb_h,fb_stride,x,6,(int32_t)layout.item_width,28,
			&shell_main.theme,index==shell_main.active_desktop
		);
		aux_lv_blit_ttf_text_stride(
			fb,fb_w,fb_h,fb_stride,x+12,10,aux_lv_font_normal(),label,
			shell_panel_text(index==shell_main.active_desktop)
		);
	}
	if(layout.paged){
		shell_draw_panel_control(
			fb,fb_w,fb_h,fb_stride,layout.previous_x,6,(int32_t)layout.page_width,28,
			&shell_main.theme,false
		);
		shell_draw_panel_control(
			fb,fb_w,fb_h,fb_stride,layout.next_x,6,(int32_t)layout.page_width,28,
			&shell_main.theme,false
		);
		aux_lv_blit_ttf_text_stride(
			fb,fb_w,fb_h,fb_stride,layout.previous_x+7,10,aux_lv_font_normal(),"<",
			shell_main.theme.foreground
		);
		aux_lv_blit_ttf_text_stride(
			fb,fb_w,fb_h,fb_stride,layout.next_x+7,10,aux_lv_font_normal(),">",
			shell_main.theme.foreground
		);
	}
}

static size_t shell_filter_task_windows(
	struct wm_window_info*windows,size_t count,uint32_t desktop
){
	size_t visible=0;
	for(size_t index=0;index<count;index++){
		const char*title=windows[index].title;
		if(shell_is_shell_surface(title)||windows[index].desktop_id!=desktop)continue;
		windows[visible++]=windows[index];
	}
	return visible;
}

static shell_taskbar_layout shell_taskbar_layout_make(
	uint32_t width,size_t task_count,size_t requested_page
){
	desktop_shell_tab_layout tabs=shell_desktop_tabs_layout(width);
	shell_taskbar_layout layout={0};
	uint32_t available,task_width;
	int32_t end;
	layout.x=tabs.end_x;
	end=width>tabs.right_reserve?(int32_t)(width-tabs.right_reserve):0;
	if(!task_count||layout.x>=end)return layout;
	available=(uint32_t)(end-layout.x);
	layout.capacity=available/SHELL_TASK_MIN_WIDTH;
	if(!layout.capacity)return layout;
	task_width=available;
	if(task_count>layout.capacity){
		uint32_t reserve=SHELL_TASK_PAGE_WIDTH*2U+SHELL_TASK_GAP*2U;
		if(available<=reserve)return (shell_taskbar_layout){.x=layout.x};
		task_width=available-reserve;
		layout.capacity=task_width/SHELL_TASK_MIN_WIDTH;
		if(!layout.capacity)return (shell_taskbar_layout){.x=layout.x};
		layout.paged=true;
		layout.previous_x=end-(int32_t)(SHELL_TASK_PAGE_WIDTH*2U+SHELL_TASK_GAP);
		layout.next_x=end-(int32_t)SHELL_TASK_PAGE_WIDTH;
	}
	layout.page_count=task_count/layout.capacity+(task_count%layout.capacity!=0);
	layout.page=requested_page<layout.page_count?requested_page:layout.page_count-1;
	layout.first=layout.page*layout.capacity;
	layout.shown=task_count-layout.first<layout.capacity?
		task_count-layout.first:layout.capacity;
	if(layout.paged)layout.stride=task_width/(uint32_t)layout.capacity;
	else{
		layout.capacity=task_count;
		layout.stride=task_width/(uint32_t)task_count;
		if(layout.stride>SHELL_TASK_MAX_WIDTH)layout.stride=SHELL_TASK_MAX_WIDTH;
	}
	layout.item_width=layout.stride>SHELL_TASK_GAP?
		layout.stride-SHELL_TASK_GAP:layout.stride;
	return layout;
}

static size_t shell_taskbar_selected(
	shell_state*state,const struct wm_window_info*windows,size_t count
){
	size_t selected=SIZE_MAX;
	for(size_t index=0;index<count;index++)if(windows[index].flags&WINDOW_STATE_FOCUSED){
		selected=index;
		if(state->active_window_id!=windows[index].id)
			state->task_page_follow_active=true;
		state->active_window_id=windows[index].id;
		break;
	}
	if(selected==SIZE_MAX)for(size_t index=0;index<count;index++)
		if(windows[index].id==state->active_window_id){selected=index;break;}
	if(selected==SIZE_MAX){
		state->active_window_id=0;
		state->active_title[0]=0;
	}else{
		const char*title=windows[selected].title[0]?windows[selected].title:"App";
		strncpy(state->active_title,title,sizeof(state->active_title)-1);
		state->active_title[sizeof(state->active_title)-1]=0;
	}
	return selected;
}

static void shell_taskbar_page_button(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,const char*label
){
	shell_draw_panel_control(
		fb,fb_w,fb_h,fb_stride,x,6,(int32_t)SHELL_TASK_PAGE_WIDTH,28,
		&shell_main.theme,false
	);
	aux_lv_blit_ttf_text_stride(
		fb,fb_w,fb_h,fb_stride,x+9,10,aux_lv_font_normal(),label,
		shell_main.theme.foreground
	);
}

static void shell_blit_task_titles(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride
){
	struct wm_window_info*windows=NULL;
	shell_taskbar_layout layout;
	size_t count=0,selected;
	if(!fb||!shell_main.socket_path)return;
	if(shell_list_windows(shell_main.socket_path,&windows,&count)<0)return;
	count=shell_filter_task_windows(windows,count,shell_active_desktop_id(&shell_main));
	selected=shell_taskbar_selected(&shell_main,windows,count);
	layout=shell_taskbar_layout_make(fb_w,count,shell_main.task_page);
	if(shell_main.task_page_follow_active&&selected!=SIZE_MAX&&layout.capacity){
		shell_main.task_page=selected/layout.capacity;
		layout=shell_taskbar_layout_make(fb_w,count,shell_main.task_page);
		shell_main.task_page_follow_active=false;
	}else shell_main.task_page=layout.page;
	for(size_t slot=0;slot<layout.shown;slot++){
		size_t index=layout.first+slot;
		const char*title=windows[index].title[0]?windows[index].title:"App";
		char clipped[WINDOW_TITLE_MAX];
		size_t title_length=strlen(title);
		size_t limit=shell_task_title_limit(
			title,title_length,aux_lv_font_small(),
			layout.item_width>12U?layout.item_width-12U:0
		);
		int32_t x=layout.x+(int32_t)(slot*layout.stride);
		if(limit>=sizeof(clipped))limit=sizeof(clipped)-1;
		if(limit>title_length)limit=title_length;
		memcpy(clipped,title,limit);
		clipped[limit]=0;
		shell_draw_panel_control(
			fb,fb_w,fb_h,fb_stride,x,6,(int32_t)layout.item_width,28,
			&shell_main.theme,index==selected
		);
		aux_lv_blit_ttf_text_stride(
			fb,fb_w,fb_h,fb_stride,x+6,10,aux_lv_font_small(),clipped,
			shell_panel_text(index==selected)
		);
	}
	if(layout.paged){
		shell_taskbar_page_button(fb,fb_w,fb_h,fb_stride,layout.previous_x,"<");
		shell_taskbar_page_button(fb,fb_w,fb_h,fb_stride,layout.next_x,">");
	}
	free(windows);
}

static int shell_task_at(int32_t pointer_x,int32_t pointer_y,uint32_t*window_id){
	struct wm_window_info*windows=NULL;
	shell_taskbar_layout layout;
	size_t count=0,slot;
	int result=0;
	if(window_id)*window_id=0;
	if(!window_id||pointer_y<6||pointer_y>=34||!shell_main.socket_path)return 0;
	if(shell_list_windows(shell_main.socket_path,&windows,&count)<0)return -1;
	count=shell_filter_task_windows(windows,count,shell_active_desktop_id(&shell_main));
	layout=shell_taskbar_layout_make(shell_main.width,count,shell_main.task_page);
	if(layout.paged&&pointer_x>=layout.previous_x&&
		pointer_x<layout.previous_x+(int32_t)SHELL_TASK_PAGE_WIDTH){
		if(shell_main.task_page)shell_main.task_page--;
		shell_main.task_page_follow_active=false;
		shell_chrome_dirty=true;
		goto out;
	}
	if(layout.paged&&pointer_x>=layout.next_x&&
		pointer_x<layout.next_x+(int32_t)SHELL_TASK_PAGE_WIDTH){
		if(shell_main.task_page+1<layout.page_count)shell_main.task_page++;
		shell_main.task_page_follow_active=false;
		shell_chrome_dirty=true;
		goto out;
	}
	if(!layout.stride||pointer_x<layout.x)goto out;
	slot=(size_t)(pointer_x-layout.x)/layout.stride;
	if(slot>=layout.shown||
		(uint32_t)(pointer_x-layout.x)%layout.stride>=layout.item_width)goto out;
	*window_id=windows[layout.first+slot].id;
	result=1;
out:
	free(windows);
	return result;
}

static char shell_clock_text[8]="--:--";
static char shell_clock_shown[8];

static void shell_refresh_clock_text(void){
	struct timespec now;
	struct tm local;
	if(clock_gettime(CLOCK_REALTIME,&now)<0||!localtime_r(&now.tv_sec,&local))return;
	if(!strftime(shell_clock_text,sizeof(shell_clock_text),"%H:%M",&local))return;
}

static void shell_style_desktop_top_button(
	lv_obj_t*button,const shell_theme*theme,bool active
){
	if(!button||!theme)return;
	lv_obj_set_style_bg_color(
		button,active?theme->accent:theme->surface_alt,0
	);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
	lv_obj_set_style_bg_color(button,theme->surface_alt,LV_STATE_HOVERED);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,LV_STATE_HOVERED);
	lv_obj_set_style_bg_color(button,theme->accent,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,LV_STATE_PRESSED);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_radius(button,12,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_pad_all(button,3,0);
	shell_harden_chrome(button);
}

static lv_obj_t*shell_create_desktop_top_button(
	lv_obj_t*parent,const shell_theme*theme,const char*text,
	uint32_t width,bool active
){
	lv_obj_t*button,*label;
	if(!parent||!theme||!width)return NULL;
	button=lv_button_create(parent);
	if(!button)return NULL;
	lv_obj_set_size(button,(int32_t)width,30);
	shell_style_desktop_top_button(button,theme,active);
	label=lv_label_create(button);
	if(!label){
		lv_obj_delete(button);
		return NULL;
	}
	aux_lv_label_setup_ttf(label,aux_lv_font_small(),(int32_t)width-8,text);
	lv_obj_set_style_text_color(
		label,active?theme->accent_text:theme->foreground,0
	);
	lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	lv_obj_align(label,LV_ALIGN_CENTER,0,0);
	lv_obj_clear_flag(label,LV_OBJ_FLAG_CLICKABLE);
	return button;
}

static void shell_refresh_desktop_top_widgets(shell_state*state){
	desktop_shell_tab_layout tabs;
	shell_taskbar_layout tasks;
	struct wm_window_info*windows=NULL;
	size_t count=0,selected=SIZE_MAX;
	if(!state||!state->task_bar)return;
	shell_style_desktop_top_button(
		state->desktop_apps,&state->theme,state->launcher_open
	);
	if(state->clock_label){
		lv_label_set_text(state->clock_label,shell_clock_text);
		lv_obj_set_style_text_color(state->clock_label,state->theme.foreground,0);
	}
	if(state->desktop_session)
		shell_style_desktop_top_button(
			state->desktop_session,&state->theme,false
		);
	shell_clear_children(state->task_bar);
	tabs=shell_desktop_tabs_layout(state->width);
	for(size_t slot=0;slot<tabs.shown;slot++){
		char label[12];
		lv_obj_t*button;
		size_t index=tabs.first+slot;
		(void)snprintf(label,sizeof(label),"%zu",index+1U);
		button=shell_create_desktop_top_button(
			state->task_bar,&state->theme,label,tabs.item_width,
			index==state->active_desktop
		);
		if(!button)break;
	}
	if(tabs.paged){
		(void)shell_create_desktop_top_button(
			state->task_bar,&state->theme,"<",tabs.page_width,false
		);
		(void)shell_create_desktop_top_button(
			state->task_bar,&state->theme,">",tabs.page_width,false
		);
	}
	if(shell_list_windows(state->socket_path,&windows,&count)==0){
		count=shell_filter_task_windows(
			windows,count,shell_active_desktop_id(state)
		);
		selected=shell_taskbar_selected(state,windows,count);
	}
	tasks=shell_taskbar_layout_make(state->width,count,state->task_page);
	if(state->task_page_follow_active&&selected!=SIZE_MAX&&tasks.capacity){
		state->task_page=selected/tasks.capacity;
		tasks=shell_taskbar_layout_make(state->width,count,state->task_page);
		state->task_page_follow_active=false;
	}else state->task_page=tasks.page;
	for(size_t slot=0;slot<tasks.shown;slot++){
		size_t index=tasks.first+slot;
		const char*title=windows[index].title[0]?windows[index].title:"App";
		char clipped[WINDOW_TITLE_MAX];
		size_t length=strlen(title);
		size_t limit=shell_task_title_limit(
			title,length,aux_lv_font_small(),
			tasks.item_width>12U?tasks.item_width-12U:0
		);
		lv_obj_t*button;
		if(limit>=sizeof(clipped))limit=sizeof(clipped)-1U;
		if(limit>length)limit=length;
		memcpy(clipped,title,limit);
		clipped[limit]=0;
		button=shell_create_desktop_top_button(
			state->task_bar,&state->theme,clipped,tasks.item_width,
			index==selected
		);
		if(!button)break;
	}
	if(tasks.paged){
		(void)shell_create_desktop_top_button(
			state->task_bar,&state->theme,"<",SHELL_TASK_PAGE_WIDTH,false
		);
		(void)shell_create_desktop_top_button(
			state->task_bar,&state->theme,">",SHELL_TASK_PAGE_WIDTH,false
		);
	}
	free(windows);
}

static void shell_restore_desktop_workspace(
	shell_state*state,uint32_t*pixels,uint32_t width,uint32_t height,size_t fb_stride
){
	const lv_image_dsc_t*wallpaper;
	uint32_t source_width,source_height,stride;
	uint32_t workspace_y=SHELL_PANEL_HEIGHT<height?SHELL_PANEL_HEIGHT:height;
	size_t required;
	if(!state||!pixels||!width||workspace_y>=height)return;
	wallpaper=shell_wallpaper_image(
		state->prefs.wallpaper,state->prefs.theme,width,height
	);
	if(!wallpaper||wallpaper->header.magic!=LV_IMAGE_HEADER_MAGIC||
		wallpaper->header.cf!=LV_COLOR_FORMAT_ARGB8888||!wallpaper->data){
		shell_fill_rect(
			pixels,width,height,fb_stride,0,(int32_t)workspace_y,(int32_t)width,
			(int32_t)(height-workspace_y),shell_color_bgra(state->theme.background)
		);
		return;
	}
	source_width=wallpaper->header.w;
	source_height=wallpaper->header.h;
	stride=wallpaper->header.stride;
	if(!source_width||!source_height||stride<source_width*4U||
		(size_t)stride>SIZE_MAX/source_height){
		shell_fill_rect(
			pixels,width,height,fb_stride,0,(int32_t)workspace_y,(int32_t)width,
			(int32_t)(height-workspace_y),shell_color_bgra(state->theme.background)
		);
		return;
	}
	required=(size_t)stride*source_height;
	if(required>wallpaper->data_size){
		shell_fill_rect(
			pixels,width,height,fb_stride,0,(int32_t)workspace_y,(int32_t)width,
			(int32_t)(height-workspace_y),shell_color_bgra(state->theme.background)
		);
		return;
	}
	for(uint32_t y=workspace_y;y<height;y++){
		uint32_t source_y=(uint32_t)(((uint64_t)y*source_height)/height);
		const uint8_t*row=wallpaper->data+(size_t)source_y*stride;
		for(uint32_t x=0;x<width;x++){
			uint32_t source_x=(uint32_t)(((uint64_t)x*source_width)/width);
			const uint8_t*source=row+(size_t)source_x*4U;
			pixels[(size_t)y*fb_stride+x]=(uint32_t)source[0]|
				((uint32_t)source[1]<<8)|((uint32_t)source[2]<<16)|
				((uint32_t)source[3]<<24);
		}
	}
}

static uint8_t shell_blend_channel(uint8_t source,uint8_t destination,uint8_t alpha){
	return (uint8_t)(((uint32_t)source*alpha+(uint32_t)destination*(255U-alpha)+127U)/255U);
}

static uint32_t shell_blend_bgra(uint32_t destination,const uint8_t*source){
	uint8_t alpha=source[3];
	uint8_t blue=(uint8_t)destination;
	uint8_t green=(uint8_t)(destination>>8);
	uint8_t red=(uint8_t)(destination>>16);
	if(!alpha)return destination;
	if(alpha==255U)return 0xff000000U|((uint32_t)source[2]<<16)|
		((uint32_t)source[1]<<8)|source[0];
	blue=shell_blend_channel(source[0],blue,alpha);
	green=shell_blend_channel(source[1],green,alpha);
	red=shell_blend_channel(source[2],red,alpha);
	return 0xff000000U|((uint32_t)red<<16)|((uint32_t)green<<8)|blue;
}

static void shell_blit_shortcut_icon(
	uint32_t*pixels,uint32_t width,uint32_t height,size_t fb_stride,
	int32_t x,int32_t y,uint32_t target_width,uint32_t target_height,
	const lv_image_dsc_t*icon
){
	uint32_t stride;
	size_t required;
	if(!pixels||!icon||icon->header.magic!=LV_IMAGE_HEADER_MAGIC||
		icon->header.cf!=LV_COLOR_FORMAT_ARGB8888||!icon->data||
		!target_width||!target_height)return;
	stride=icon->header.stride;
	if(!icon->header.w||!icon->header.h||stride<icon->header.w*4U||
		(size_t)stride>SIZE_MAX/icon->header.h)return;
	required=(size_t)stride*icon->header.h;
	if(required>icon->data_size)return;
	for(uint32_t row=0;row<target_height;row++){
		uint32_t source_row=(uint32_t)(((uint64_t)row*icon->header.h)/target_height);
		int32_t target_y=y+(int32_t)row;
		const uint8_t*source=icon->data+(size_t)source_row*stride;
		if(target_y<0||(uint32_t)target_y>=height)continue;
		for(uint32_t column=0;column<target_width;column++){
			uint32_t source_column=(uint32_t)(
				((uint64_t)column*icon->header.w)/target_width
			);
			int32_t target_x=x+(int32_t)column;
			if(target_x<0||(uint32_t)target_x>=width)continue;
			pixels[(size_t)(uint32_t)target_y*fb_stride+(uint32_t)target_x]=shell_blend_bgra(
				pixels[(size_t)(uint32_t)target_y*fb_stride+(uint32_t)target_x],
				source+(size_t)source_column*4U
			);
		}
	}
}

static size_t shell_shortcut_caption_fit(
	char caption[SHELL_SHORTCUT_CAPTION_MAX],const char*name,size_t length,
	uint32_t width
){
	const lv_font_t*font=aux_lv_font_small();
	size_t offset=0,used_width=0,bytes,advance;
	uint32_t available=width>8U?width-8U:0;
	if(!caption)return 0;
	while(name&&offset<length&&offset<SHELL_SHORTCUT_CAPTION_MAX-1U){
		uint32_t unicode;
		lv_font_glyph_dsc_t glyph;
		if(gui_utf8_decode(name+offset,length-offset,&bytes,&unicode)<0)break;
		if(bytes>SHELL_SHORTCUT_CAPTION_MAX-1U-offset)break;
		if(font&&lv_font_get_glyph_dsc(font,&glyph,unicode,0)){
			advance=glyph.adv_w;
			lv_font_glyph_release_draw_data(&glyph);
		}else advance=font?font->line_height/3U:7U;
		if(advance>available-used_width)break;
		used_width+=advance;
		offset+=bytes;
	}
	if(offset)memcpy(caption,name,offset);
	caption[offset]=0;
	return offset;
}

static size_t shell_shortcut_caption(
	char caption[SHELL_SHORTCUT_CAPTION_MAX],const char*name,uint32_t width
){
	return shell_shortcut_caption_fit(
		caption,name,name?strlen(name):0,width
	);
}

static uint32_t shell_shortcut_text_width(const char*text){
	const lv_font_t*font=aux_lv_font_small();
	size_t length=text?strlen(text):0,offset=0,bytes;
	uint32_t width=0,advance;
	while(text&&offset<length){
		uint32_t unicode;
		lv_font_glyph_dsc_t glyph;
		if(gui_utf8_decode(text+offset,length-offset,&bytes,&unicode)<0){
			offset++;
			continue;
		}
		if(font&&lv_font_get_glyph_dsc(font,&glyph,unicode,0)){
			advance=glyph.adv_w;
			lv_font_glyph_release_draw_data(&glyph);
		}else advance=font?font->line_height/3U:7U;
		if(advance>UINT32_MAX-width)return UINT32_MAX;
		width+=advance;
		offset+=bytes;
	}
	return width;
}

static void shell_draw_shortcut_caption_line(
	uint32_t*pixels,uint32_t width,uint32_t height,size_t fb_stride,
	const desktop_shell_shortcut_rect*rect,int32_t y,const char*text,
	lv_color_t color
){
	uint32_t text_width;
	int32_t x;
	if(!pixels||!rect||!text||!text[0])return;
	text_width=shell_shortcut_text_width(text);
	x=rect->x+4;
	if(text_width<rect->width)x=rect->x+(int32_t)((rect->width-text_width)/2U);
	aux_lv_blit_ttf_text_stride(
		pixels,width,height,fb_stride,x,y,aux_lv_font_small(),text,color
	);
}

static void shell_draw_shortcut_caption(
	uint32_t*pixels,uint32_t width,uint32_t height,size_t fb_stride,
	const desktop_shell_shortcut_rect*rect,const char*name,lv_color_t color
){
	const lv_font_t*font=aux_lv_font_small();
	char first[SHELL_SHORTCUT_CAPTION_MAX];
	char second[SHELL_SHORTCUT_CAPTION_MAX];
	char caption[SHELL_SHORTCUT_CAPTION_MAX];
	const char*split;
	size_t first_length,second_length,first_fit,second_fit;
	int32_t line_height=font?(int32_t)font->line_height:16;
	if(!pixels||!rect||!name||!name[0])return;
	split=strchr(name,' ');
	if(split&&split!=name&&split[1]){
		first_length=(size_t)(split-name);
		second_length=strlen(split+1);
		if(first_length<sizeof(first)&&second_length<sizeof(second)){
			memcpy(first,name,first_length),first[first_length]=0;
			memcpy(second,split+1,second_length+1U);
			first_fit=shell_shortcut_caption_fit(
				first,first,first_length,rect->width
			);
			second_fit=shell_shortcut_caption_fit(
				second,second,second_length,rect->width
			);
			if(first_fit==first_length&&second_fit==second_length){
				int32_t y=rect->y+(int32_t)rect->height-
					line_height*2-2;
				shell_draw_shortcut_caption_line(
					pixels,width,height,fb_stride,rect,y,first,color
				);
				shell_draw_shortcut_caption_line(
					pixels,width,height,fb_stride,rect,y+line_height,second,color
				);
				return;
			}
		}
	}
	if(shell_shortcut_caption(caption,name,rect->width))
		shell_draw_shortcut_caption_line(
			pixels,width,height,fb_stride,rect,
			rect->y+(int32_t)(rect->height>20U?rect->height-20U:0U),
			caption,color
		);
}

static void shell_draw_desktop_dock(
	shell_state*state,uint32_t*pixels,uint32_t width,uint32_t height,
	size_t fb_stride,const desktop_shell_shortcut_layout*layout
){
	lv_color_t fill,edge;
	uint64_t content_width,dock_width;
	int32_t x,y;
	if(!state||!pixels||!layout||!layout->page.shown||!layout->columns||
		layout->rows!=1U)
		return;
	content_width=(uint64_t)layout->columns*layout->tile_width+
		(uint64_t)(layout->columns-1U)*layout->horizontal_gap;
	dock_width=content_width+(uint64_t)SHELL_DOCK_PADDING_X*2U;
	if(dock_width>INT32_MAX)return;
	x=layout->grid_x-(int32_t)SHELL_DOCK_PADDING_X;
	y=layout->grid_y-(int32_t)SHELL_DOCK_PADDING_Y;
	fill=state->theme.surface;
	edge=state->theme.surface_alt;
	shell_fill_round_rect(
		pixels,width,height,fb_stride,x,y,(int32_t)dock_width,
		(int32_t)layout->tile_height+(int32_t)SHELL_DOCK_PADDING_Y*2U,
		SHELL_DOCK_RADIUS,shell_color_bgra(fill)
	);
	shell_stroke_round_rect(
		pixels,width,height,fb_stride,x,y,(int32_t)dock_width,
		(int32_t)layout->tile_height+(int32_t)SHELL_DOCK_PADDING_Y*2U,
		SHELL_DOCK_RADIUS,2,shell_color_bgra(edge),shell_color_bgra(fill)
	);
}

static size_t shell_task_title_limit(
	const char*title,size_t length,const lv_font_t*font,size_t width
){
	size_t used=0,offset=0,bytes,advance;
	if(!title||!font)return 0;
	while(offset<length&&offset<WINDOW_TITLE_MAX-1U){
		uint32_t unicode;
		lv_font_glyph_dsc_t glyph;
		if(gui_utf8_decode(title+offset,length-offset,&bytes,&unicode)<0){
			offset++;
			continue;
		}
		if(bytes>WINDOW_TITLE_MAX-1U-offset)break;
		if(lv_font_get_glyph_dsc(font,&glyph,unicode,0)){
			advance=glyph.adv_w;
			lv_font_glyph_release_draw_data(&glyph);
		}else advance=font->line_height/3U?:1U;
		if(advance>width-used)break;
		used+=advance;
		offset+=bytes;
	}
	return offset;
}

static void shell_draw_desktop_shortcuts(
	shell_state*state,uint32_t*pixels,uint32_t width,uint32_t height,size_t fb_stride
){
	desktop_shell_shortcut_layout*layout=&state->desktop_shortcut_layout;
	char page_text[32];
	uint32_t workspace_height=height>SHELL_PANEL_HEIGHT?
		height-SHELL_PANEL_HEIGHT:0;
	*layout=desktop_shell_shortcut_layout_make(
		0,(int32_t)SHELL_PANEL_HEIGHT,width,workspace_height,
		state->apps.count,state->desktop_shortcut_page
	);
	if(state->desktop_workspace)return;
	state->desktop_shortcut_page=layout->page.page;
	shell_draw_desktop_dock(
		state,pixels,width,height,fb_stride,layout
	);
	for(size_t slot=0;slot<layout->page.shown;slot++){
		size_t index=layout->page.first+slot;
		const desktop_shell_launcher_app*app=&state->apps.items[index];
		const lv_image_dsc_t*icon=shell_icon_for_program(app->program);
		desktop_shell_shortcut_rect rect=desktop_shell_shortcut_layout_rect(
			layout,index
		);
		uint32_t available_width=rect.width>8U?rect.width-8U:rect.width;
		uint32_t available_height=rect.height>28U?rect.height-28U:rect.height;
		uint32_t icon_size=available_width<available_height?
			available_width:available_height;
		int32_t icon_x,icon_y;
		lv_color_t icon_color=shell_app_color(app->program,state->theme.accent);
		lv_color_t card_color=lv_color_mix(
			state->theme.accent,state->theme.surface,LV_OPA_10
		);
		lv_color_t icon_surface=icon_color;
		lv_color_t icon_edge=lv_color_darken(icon_surface,LV_OPA_20);
		if(index==state->desktop_shortcut_selection){
			shell_fill_round_rect(
				pixels,width,height,fb_stride,rect.x+4,rect.y+2,
				(int32_t)rect.width-8,(int32_t)rect.height-4,14,
				shell_color_bgra(card_color)
			);
			shell_stroke_round_rect(
				pixels,width,height,fb_stride,rect.x+4,rect.y+2,
				(int32_t)rect.width-8,(int32_t)rect.height-4,14,1,
				shell_color_bgra(lv_color_lighten(state->theme.accent,LV_OPA_20)),
				shell_color_bgra(card_color)
			);
		}
		if(icon_size>SHELL_SHORTCUT_ICON_SIZE)icon_size=SHELL_SHORTCUT_ICON_SIZE;
		icon_x=rect.x+(int32_t)((rect.width-icon_size)/2U);
		icon_y=rect.y+8;
		shell_fill_round_rect(
			pixels,width,height,fb_stride,icon_x,icon_y,(int32_t)icon_size,(int32_t)icon_size,
			12,shell_color_bgra(icon_surface)
		);
		shell_stroke_round_rect(
			pixels,width,height,fb_stride,icon_x,icon_y,
			(int32_t)icon_size,(int32_t)icon_size,12,1,
			shell_color_bgra(icon_edge),shell_color_bgra(icon_surface)
		);
		if(icon_size>20U)shell_fill_round_rect(
			pixels,width,height,fb_stride,icon_x+8,
			icon_y+(int32_t)icon_size-4,(int32_t)icon_size-16,2,1,
			shell_color_bgra(icon_color)
		);
		if(icon&&icon_size>=icon->header.w&&icon_size>=icon->header.h){
			uint32_t glyph_size=icon_size>SHELL_SHORTCUT_ICON_GLYPH?
				SHELL_SHORTCUT_ICON_GLYPH:icon_size;
			shell_blit_shortcut_icon(
				pixels,width,height,fb_stride,
				icon_x+(int32_t)((icon_size-glyph_size)/2U),
				icon_y+(int32_t)((icon_size-glyph_size)/2U),glyph_size,glyph_size,icon
			);
		}else if(icon_size>=16U)aux_lv_blit_ttf_text_stride(
			pixels,width,height,fb_stride,icon_x+(int32_t)(icon_size/2U)-4,
			icon_y+(int32_t)(icon_size/2U)-8,aux_lv_font_normal(),
			shell_app_glyph(app->program),state->theme.accent_text
		);
		shell_draw_shortcut_caption(
			pixels,width,height,fb_stride,&rect,app->name,
			index==state->desktop_shortcut_selection?
				state->theme.foreground:lv_color_mix(
				state->theme.foreground,state->theme.muted,LV_OPA_50
				)
		);
		if(index==state->desktop_shortcut_selection)shell_fill_round_rect(
			pixels,width,height,fb_stride,rect.x+30,rect.y+(int32_t)rect.height-3,
			(int32_t)rect.width-60,2,1,
			shell_color_bgra(state->theme.accent)
		);
	}
	if(!layout->page.paged)return;
	{
		uint32_t enabled=shell_color_bgra(state->theme.accent);
		uint32_t disabled=shell_color_bgra(state->theme.surface_alt);
		lv_color_t previous=layout->page.page?
			state->theme.accent_text:state->theme.muted;
		lv_color_t next=layout->page.page+1U<layout->page.page_count?
			state->theme.accent_text:state->theme.muted;
		shell_fill_rect(
			pixels,width,height,fb_stride,layout->previous.x,layout->previous.y,
			(int32_t)layout->previous.width,(int32_t)layout->previous.height,
			layout->page.page?enabled:disabled
		);
		shell_fill_rect(
			pixels,width,height,fb_stride,layout->next.x,layout->next.y,
			(int32_t)layout->next.width,(int32_t)layout->next.height,
			layout->page.page+1U<layout->page.page_count?enabled:disabled
		);
		(void)snprintf(
			page_text,sizeof(page_text),"%zu / %zu",
			layout->page.page+1U,layout->page.page_count
		);
		aux_lv_blit_ttf_text_stride(
			pixels,width,height,fb_stride,
			layout->previous.x+(int32_t)(layout->previous.width/2U)-4,
			layout->previous.y+(int32_t)(layout->previous.height>16U?
				(layout->previous.height-16U)/2U:0U),
			aux_lv_font_normal(),"<",previous
		);
		aux_lv_blit_ttf_text_stride(
			pixels,width,height,fb_stride,
			layout->next.x+(int32_t)(layout->next.width/2U)-4,
			layout->next.y+(int32_t)(layout->next.height>16U?
				(layout->next.height-16U)/2U:0U),
			aux_lv_font_normal(),">",next
		);
		if(layout->indicator.width)aux_lv_blit_ttf_text_stride(
			pixels,width,height,fb_stride,
			layout->indicator.x+(int32_t)(layout->indicator.width/2U)-
				(int32_t)(strlen(page_text)*7U/2U),
			layout->indicator.y+(int32_t)(layout->indicator.height>16U?
				(layout->indicator.height-16U)/2U:0U),
			aux_lv_font_normal(),page_text,state->theme.foreground
		);
	}
}

static int shell_present_desktop_chrome(bool include_brand){
	gui_window_client*client;
	struct window_ioctl_info info;
	uint32_t*pixels;
	uint32_t panel=SHELL_PANEL_HEIGHT;
	size_t stride;
	gui_rect damage;
	gui_rect session;
	bool redraw_workspace;
	if(!shell_main.window)return 0;
	client=aux_lv_window_client(shell_main.window);
	pixels=(uint32_t*)gui_window_client_pixels(client);
	if(!pixels||gui_window_client_get_info(client,&info)<0||!info.width||!info.height)
		return -1;
	if(info.stride>SIZE_MAX||info.stride%sizeof(*pixels))return -1;
	stride=(size_t)info.stride/sizeof(*pixels);
	if(stride<info.width||info.height>SIZE_MAX/stride||
		(size_t)info.height*stride>
			gui_window_client_mapping_size(client)/sizeof(*pixels))return -1;
	if(panel>info.height)panel=info.height;
	redraw_workspace=include_brand||shell_main.desktop_shortcut_restore;
	if(shell_main.desktop_workspace){
		shell_desktop_tabs_follow_active(info.width);
		shell_refresh_desktop_shortcut_widgets(&shell_main);
		shell_refresh_desktop_top_widgets(&shell_main);
		shell_stock_refresh(shell_main.window);
		if(aux_lv_window_present(shell_main.window)<0)return -1;
		memcpy(shell_clock_shown,shell_clock_text,sizeof(shell_clock_shown));
		shell_chrome_dirty=false;
		shell_main.desktop_shortcut_restore=false;
		return shell_publish_accessibility(&shell_main);
	}
	if(redraw_workspace){
		shell_restore_desktop_workspace(
			&shell_main,pixels,info.width,info.height,stride
		);
		shell_draw_desktop_shortcuts(
			&shell_main,pixels,info.width,info.height,stride
		);
	}
	shell_desktop_tabs_follow_active(info.width);
	for(uint32_t row=0;row<panel;row++){
		shell_fill_rect(
			pixels,info.width,info.height,stride,0,(int32_t)row,
			(int32_t)info.width,1,
			shell_color_bgra(shell_main.theme.surface)
		);
	}
	shell_fill_rect(
		pixels,info.width,info.height,stride,0,(int32_t)panel-1,(int32_t)info.width,1,
		shell_color_bgra(shell_main.theme.surface_alt)
	);
	shell_draw_panel_control(
		pixels,info.width,info.height,stride,4,6,80,28,
		&shell_main.theme,shell_main.launcher_open
	);
	shell_draw_apps_glyph(
		pixels,info.width,info.height,stride,13,14,
		shell_color_bgra(shell_panel_text(shell_main.launcher_open))
	);
	aux_lv_blit_ttf_text_stride(
		pixels,info.width,info.height,stride,29,10,aux_lv_font_normal(),"Apps",
		shell_panel_text(shell_main.launcher_open)
	);
	shell_fill_rect(
		pixels,info.width,info.height,stride,90,9,1,22,
		shell_color_bgra(lv_color_lighten(shell_main.theme.surface,LV_OPA_10))
	);
	shell_blit_desktop_tabs(pixels,info.width,info.height,stride);
	shell_blit_task_titles(pixels,info.width,info.height,stride);
	session=shell_panel_session_rect(info.width);
	if(session.width){
		shell_draw_panel_control(
			pixels,info.width,info.height,stride,session.x,session.y,
			(int32_t)session.width,(int32_t)session.height,
			&shell_main.theme,false
		);
		aux_lv_blit_ttf_text_stride(
			pixels,info.width,info.height,stride,session.x+10,10,
			aux_lv_font_small(),"Power",shell_main.theme.foreground
		);
	}
	if(info.width>SHELL_PANEL_CLOCK_WIDTH+8U){
		int32_t clock_x=(int32_t)(info.width-SHELL_PANEL_CLOCK_WIDTH-8U);
		shell_draw_panel_control(
			pixels,info.width,info.height,stride,clock_x,6,
			(int32_t)SHELL_PANEL_CLOCK_WIDTH,28,&shell_main.theme,false
		);
		aux_lv_blit_ttf_text_stride(
			pixels,info.width,info.height,stride,clock_x+16,10,
			aux_lv_font_normal(),shell_clock_text,shell_main.theme.foreground
		);
	}
	damage=(gui_rect){.x=0,.y=0,.width=info.width,.height=panel};
	if(gui_window_client_damage(client,&damage,0)<0)return -1;
	if(redraw_workspace){
		damage=(gui_rect){
			.x=0,
			.y=panel<info.height?(int32_t)panel:(int32_t)info.height,
			.width=info.width,
			.height=info.height>panel?info.height-panel:0,
		};
		if(damage.height&&gui_window_client_damage(client,&damage,0)<0)return -1;
	}
	if(gui_window_client_present(client,false,0,NULL)<0)return -1;
	memcpy(shell_clock_shown,shell_clock_text,sizeof(shell_clock_shown));
	shell_chrome_dirty=false;
	shell_main.desktop_shortcut_restore=false;
	return shell_publish_accessibility(&shell_main);
}

static void shell_set_desktop_shortcut_page(shell_state*state,size_t page){
	const desktop_shell_launcher_page*layout;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP||state->launcher_open)return;
	layout=&state->desktop_shortcut_layout.page;
	if(page>=layout->page_count||page==layout->page)return;
	state->desktop_shortcut_page=page;
	state->desktop_shortcut_restore=true;
	shell_chrome_dirty=true;
	(void)shell_present_desktop_chrome(false);
}

static int shell_present_launcher(aux_lv_window*window){
	gui_window_client*client;
	struct window_ioctl_info info;
	const shell_launcher_layout*layout=&shell_main.launcher_layout;
	uint32_t*pixels;
	uint32_t width,height;
	char page_text[32];
	size_t index,count,stride;
	if(!window)return 0;
	client=aux_lv_window_client(window);
	pixels=(uint32_t*)gui_window_client_pixels(client);
	if(!pixels||gui_window_client_get_info(client,&info)<0||!info.width||!info.height)
		return -1;
	width=info.width;
	height=info.height;
	if(info.stride>SIZE_MAX||info.stride%sizeof(*pixels))return -1;
	stride=(size_t)info.stride/sizeof(*pixels);
	if(stride<width||height>SIZE_MAX/stride||
		(size_t)height*stride>
			gui_window_client_mapping_size(client)/sizeof(*pixels))return -1;
	count=(size_t)height*stride;
	{
		uint32_t bg=shell_color_bgra(shell_main.theme.surface);
		for(index=0;index<count;index++)pixels[index]=bg;
	}
	shell_stroke_round_rect(
		pixels,width,height,stride,0,0,(int32_t)width,(int32_t)height,10,2,
		shell_color_bgra(shell_main.theme.border),
		shell_color_bgra(shell_main.theme.surface)
	);
	if(layout->query.width&&layout->query.height){
		const char*query=shell_main.search_query_length?
			desktop_shell_search_query_text(shell_main.search_query):
			gui_i18n_tr("Search applications");
		lv_color_t query_color=shell_main.search_query_length?
			shell_main.theme.foreground:shell_main.theme.muted;
		char clipped[SHELL_SHORTCUT_CAPTION_MAX];
		(void)shell_shortcut_caption(clipped,query,layout->query.width);
		shell_fill_round_rect(
			pixels,width,height,stride,layout->query.x,layout->query.y,
			(int32_t)layout->query.width,(int32_t)layout->query.height,6,
			shell_color_bgra(shell_main.theme.surface)
		);
		shell_stroke_round_rect(
			pixels,width,height,stride,layout->query.x,layout->query.y,
			(int32_t)layout->query.width,(int32_t)layout->query.height,6,1,
			shell_color_bgra(shell_main.theme.border),
			shell_color_bgra(shell_main.theme.surface)
		);
		aux_lv_blit_ttf_text_stride(
			pixels,width,height,stride,layout->query.x+8,layout->query.y+8,
			aux_lv_font_normal(),clipped,query_color
		);
	}
	for(index=0;index<shell_launcher_tile_count;index++){
		const shell_launcher_tile*tile=&shell_launcher_tiles[index];
		lv_color_t icon_color=shell_app_color(
			shell_main.apps.items[tile->app_index].program,shell_main.theme.accent
		);
		bool selected=tile->app_index==shell_launcher_selected_app(&shell_main);
		uint32_t tile_fill=shell_color_bgra(
			selected?lv_color_mix(shell_main.theme.accent,shell_main.theme.surface_alt,LV_OPA_20):
			shell_main.theme.surface_alt
		);
		shell_fill_round_rect(
			pixels,width,height,stride,tile->x,tile->y,tile->w,tile->h,8,tile_fill
		);
		shell_stroke_round_rect(
			pixels,width,height,stride,tile->x,tile->y,tile->w,tile->h,8,1,
			shell_color_bgra(selected?shell_main.theme.accent:shell_main.theme.border),tile_fill
		);
		if(selected)
			shell_stroke_round_rect(
				pixels,width,height,stride,tile->x,tile->y,tile->w,tile->h,8,2,
				shell_color_bgra(shell_main.theme.accent),tile_fill
			);
		shell_fill_round_rect(
			pixels,width,height,stride,
			tile->x+(tile->w>(int32_t)SHELL_LAUNCHER_ICON_SIZE?
				(tile->w-(int32_t)SHELL_LAUNCHER_ICON_SIZE)/2:0),
			tile->y+6,(int32_t)SHELL_LAUNCHER_ICON_SIZE,
			(int32_t)SHELL_LAUNCHER_ICON_SIZE,8,shell_color_bgra(icon_color)
		);
		{
			int32_t icon_x=tile->x+(tile->w>(int32_t)SHELL_LAUNCHER_ICON_SIZE?
				(tile->w-(int32_t)SHELL_LAUNCHER_ICON_SIZE)/2:0);
			const lv_image_dsc_t*icon=shell_icon_for_program(tile->program);
			if(icon)shell_blit_shortcut_icon(
				pixels,width,height,stride,icon_x,tile->y+6,
				SHELL_LAUNCHER_ICON_SIZE,SHELL_LAUNCHER_ICON_SIZE,icon
			);
			else aux_lv_blit_ttf_text_stride(
				pixels,width,height,stride,icon_x+8,tile->y+10,
				aux_lv_font_normal(),tile->glyph,shell_main.theme.accent_text
			);
		}
	}
	if(layout->page.paged){
		uint32_t enabled=shell_color_bgra(shell_main.theme.accent);
		uint32_t disabled=shell_color_bgra(shell_main.theme.surface);
		shell_fill_round_rect(
			pixels,width,height,stride,layout->previous.x,layout->previous.y,
			(int32_t)layout->previous.width,(int32_t)layout->previous.height,6,
			layout->page.page?enabled:disabled
		);
		shell_stroke_round_rect(
			pixels,width,height,stride,layout->previous.x,layout->previous.y,
			(int32_t)layout->previous.width,(int32_t)layout->previous.height,6,1,
			shell_color_bgra(shell_main.theme.border),layout->page.page?enabled:disabled
		);
		shell_fill_round_rect(
			pixels,width,height,stride,layout->next.x,layout->next.y,
			(int32_t)layout->next.width,(int32_t)layout->next.height,6,
			layout->page.page+1U<layout->page.page_count?enabled:disabled
		);
		shell_stroke_round_rect(
			pixels,width,height,stride,layout->next.x,layout->next.y,
			(int32_t)layout->next.width,(int32_t)layout->next.height,6,1,
			shell_color_bgra(shell_main.theme.border),
			layout->page.page+1U<layout->page.page_count?enabled:disabled
		);
	}
	for(index=0;index<shell_launcher_tile_count;index++){
		const shell_launcher_tile*tile=&shell_launcher_tiles[index];
		desktop_shell_shortcut_rect rect={
			.x=tile->x,.y=tile->y,.width=(uint32_t)tile->w,
			.height=(uint32_t)tile->h,
		};
		shell_draw_shortcut_caption(
			pixels,width,height,stride,&rect,tile->caption,shell_main.theme.foreground
		);
	}
	if(layout->page.paged){
		lv_color_t previous=layout->page.page?shell_main.theme.accent_text:shell_main.theme.muted;
		lv_color_t next=layout->page.page+1U<layout->page.page_count?
			shell_main.theme.accent_text:shell_main.theme.muted;
		int32_t previous_x=layout->previous.x+(int32_t)(layout->previous.width>8U?(layout->previous.width-8U)/2U:0U);
		int32_t next_x=layout->next.x+(int32_t)(layout->next.width>8U?(layout->next.width-8U)/2U:0U);
		int32_t text_y=layout->previous.y+(int32_t)(layout->previous.height>16U?(layout->previous.height-16U)/2U:0U);
		(void)snprintf(page_text,sizeof(page_text),"%zu / %zu",layout->page.page+1U,layout->page.page_count);
		aux_lv_blit_ttf_text_stride(pixels,width,height,stride,previous_x,text_y,aux_lv_font_normal(),"<",previous);
		aux_lv_blit_ttf_text_stride(pixels,width,height,stride,next_x,text_y,aux_lv_font_normal(),">",next);
		if(layout->indicator.width)aux_lv_blit_ttf_text_stride(
			pixels,width,height,stride,
			layout->indicator.x+(int32_t)(layout->indicator.width>64U?(layout->indicator.width-64U)/2U:0U),
			text_y,aux_lv_font_normal(),page_text,shell_main.theme.foreground
		);
	}
	if(aux_lv_window_present_full(window)<0)return -1;
	return shell_publish_accessibility(&shell_main);
}

static void shell_stock_refresh(aux_lv_window*window){
	lv_obj_t*screen=window?(lv_obj_t*)aux_lv_window_screen(window):NULL;
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	bool invalidation_enabled;
	if(!display)return;
	invalidation_enabled=lv_display_is_invalidation_enabled(display);
	if(!invalidation_enabled)lv_display_enable_invalidation(display,true);
	lv_obj_invalidate(screen);
	lv_refr_now(display);
	if(!invalidation_enabled)lv_display_enable_invalidation(display,false);
}

static int shell_present_blit(aux_lv_window*window){
	if(!window)return 0;
	if(window==shell_main.window){
		if(shell_main.ui_mode!=SHELL_MODE_MOBILE)
			return shell_present_desktop_chrome(false);
		shell_stock_refresh(window);
	}
	if(aux_lv_window_present(window)<0)return -1;
	return shell_publish_accessibility(&shell_main);
}

static void shell_apply_display_fonts(lv_obj_t*screen){
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	if(display)aux_lv_fonts_apply(display);
}

static void shell_finish_ttf_apply(shell_state*state){
	if(!shell_need_ttf_apply||!state||!state->window)return;
	if(!state->once&&state->ui_mode==SHELL_MODE_DESKTOP){
		shell_refresh_clock_text();
		(void)shell_present_desktop_chrome(true);
	}
	shell_stop_display_refresh((lv_obj_t*)aux_lv_window_screen(state->window));
	shell_need_ttf_apply=false;
}

static const char*shell_app_glyph(const char*program){
	if(!program)return "?";
	if(!strcmp(program,"/bin/terminal"))return "T";
	if(!strcmp(program,"/bin/file-manager"))return "F";
	if(!strcmp(program,"/bin/settings"))return "S";
	if(!strcmp(program,"/bin/system-monitor"))return "M";
	if(!strcmp(program,"/bin/text-editor"))return "E";
	if(!strcmp(program,"/bin/calculator"))return "C";
	if(!strcmp(program,"/bin/image-viewer"))return "I";
	return "?";
}

static lv_color_t shell_app_color(const char*program,lv_color_t fallback){
	if(!program)return fallback;
	if(!strcmp(program,"/bin/terminal"))return lv_palette_main(LV_PALETTE_GREEN);
	if(!strcmp(program,"/bin/file-manager"))return lv_palette_main(LV_PALETTE_ORANGE);
	if(!strcmp(program,"/bin/settings"))return lv_palette_main(LV_PALETTE_DEEP_PURPLE);
	if(!strcmp(program,"/bin/system-monitor"))return lv_palette_main(LV_PALETTE_TEAL);
	if(!strcmp(program,"/bin/text-editor"))return lv_palette_main(LV_PALETTE_BLUE);
	if(!strcmp(program,"/bin/calculator"))return lv_palette_main(LV_PALETTE_RED);
	if(!strcmp(program,"/bin/image-viewer"))return lv_palette_main(LV_PALETTE_PURPLE);
	return fallback;
}

static void shell_signal(int signal_number){
	(void)signal_number;
	shell_stopping=1;
}

static void shell_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"LVGL desktop/mobile shell (decorations via window-manager).\n\n"
		"  -d, --display=INDEX      use /dev/windowINDEX (default: 0)\n"
		"  -s, --socket=PATH        window-manager socket (default: %s)\n"
		"  -i, --input=DEVICE       evdev touch/keyboard device (repeatable)\n"
		"      --input-display=DISPLAY:DEVICE bind input to one display\n"
		"  -a, --app=NAME=PROGRAM   add or replace an application (repeatable)\n"
		"  -m, --mode=MODE          auto, desktop, or mobile\n"
		"  -t, --theme=THEME        dark, light, or high-contrast\n"
		"      --nav=MODE           buttons or gestures\n"
		"      --dpi=N              display DPI (default from prefs)\n"
		"      --cutout=X,Y,W,H     punch-hole cutout rectangle\n"
		"      --session-pid=PID    desktop-session supervisor PID\n"
		"      --once               render once and exit\n"
		"  -h, --help               display this help and exit\n",
		name,WM_SOCKET_DEFAULT
	);
}

static int shell_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int shell_parse_cutout(shell_prefs*prefs,const char*text){
	long x,y,w,h;
	char*end;
	if(!prefs||!text)return -1;
	errno=0;
	x=strtol(text,&end,10);
	if(errno||end==text||*end!=',')return -1;
	y=strtol(end+1,&end,10);
	if(errno||*end!=',')return -1;
	w=strtol(end+1,&end,10);
	if(errno||*end!=','||w<0)return -1;
	h=strtol(end+1,&end,10);
	if(errno||*end||h<0)return -1;
	prefs->cutout_x=(int32_t)x;
	prefs->cutout_y=(int32_t)y;
	prefs->cutout_w=(uint32_t)w;
	prefs->cutout_h=(uint32_t)h;
	return 0;
}

static int shell_parse_mode(const char*text,shell_mode_kind*mode){
	if(!strcmp(text,"auto"))*mode=SHELL_MODE_AUTO;
	else if(!strcmp(text,"desktop"))*mode=SHELL_MODE_DESKTOP;
	else if(!strcmp(text,"mobile"))*mode=SHELL_MODE_MOBILE;
	else return -1;
	return 0;
}

static int shell_parse_theme(const char*text,shell_theme_kind*theme){
	if(!strcmp(text,"dark"))*theme=SHELL_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=SHELL_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=SHELL_THEME_HIGH_CONTRAST;
	else return -1;
	return 0;
}

static shell_prefs_mode shell_mode_to_prefs(shell_mode_kind mode){
	if(mode==SHELL_MODE_DESKTOP)return SHELL_PREFS_MODE_DESKTOP;
	if(mode==SHELL_MODE_MOBILE)return SHELL_PREFS_MODE_MOBILE;
	return SHELL_PREFS_MODE_AUTO;
}

static shell_prefs_theme shell_theme_to_prefs(shell_theme_kind theme){
	if(theme==SHELL_THEME_LIGHT)return SHELL_PREFS_THEME_LIGHT;
	if(theme==SHELL_THEME_HIGH_CONTRAST)return SHELL_PREFS_THEME_HIGH_CONTRAST;
	return SHELL_PREFS_THEME_DARK;
}

static void shell_sync_from_prefs(shell_state*state){
	if(state->prefs.mode==SHELL_PREFS_MODE_DESKTOP)
		state->requested_mode=SHELL_MODE_DESKTOP;
	else if(state->prefs.mode==SHELL_PREFS_MODE_MOBILE)
		state->requested_mode=SHELL_MODE_MOBILE;
	else state->requested_mode=SHELL_MODE_AUTO;
	if(state->prefs.theme==SHELL_PREFS_THEME_LIGHT)
		state->theme_kind=SHELL_THEME_LIGHT;
	else if(state->prefs.theme==SHELL_PREFS_THEME_HIGH_CONTRAST)
		state->theme_kind=SHELL_THEME_HIGH_CONTRAST;
	else state->theme_kind=SHELL_THEME_DARK;
}

static int shell_parse_input_display(shell_state*state,const char*text){
	const char*colon;
	char output_text[16];
	size_t length;
	unsigned output;
	if(!state||!text)return -1;
	colon=strchr(text,':');
	if(!colon||colon==text||!colon[1])return -1;
	length=(size_t)(colon-text);
	if(length>=sizeof(output_text))return -1;
	memcpy(output_text,text,length);
	output_text[length]=0;
	if(shell_parse_unsigned(output_text,WINDOW_OUTPUT_INDEX_MAX,&output)<0)return -1;
	return desktop_shell_input_specs_add(
		&state->pending_inputs,colon+1,output,true
	);
}

static uint64_t shell_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

static void shell_note_window_activity(
	shell_state*state,const struct window_event*event
){
	uint64_t timestamp_ms;
	if(!state||!gui_window_event_is_activity(event))return;
	timestamp_ms=gui_window_event_activity_ms(event);
	if(!timestamp_ms)timestamp_ms=shell_now_ms();
	state->last_input_ms=gui_activity_merge(state->last_input_ms,timestamp_ms);
}

static void shell_session_note_activity(
	void*opaque,const struct window_event*event
){
	shell_note_window_activity(opaque,event);
}

static void shell_close_inputs(shell_state*state){
	if(!state)return;
	for(size_t index=0;index<state->input_count;index++)
		aux_lv_evdev_close(&state->inputs[index]);
	free(state->inputs);
	state->inputs=NULL;
	state->input_count=0;
	desktop_shell_input_specs_clear(&state->pending_inputs);
}

static int shell_open_inputs(shell_state*state){
	size_t count=0;
	/* Window seat already delivers pointer/keyboard. Auto-opening /dev/input
	 * duplicated the same tablet click into LVGL and cancelled the next Apps toggle. */
	if(!state){errno=EINVAL;return -1;}
	if(state->inputs||state->input_count){errno=EBUSY;return -1;}
	for(size_t index=0;index<state->pending_inputs.count;index++){
		const desktop_shell_input_spec*option=&state->pending_inputs.items[index];
		if(option->output_bound&&option->output!=state->output)continue;
		if(count==SIZE_MAX){errno=EOVERFLOW;return -1;}
		count++;
	}
	if(count>SIZE_MAX/sizeof(*state->inputs)){errno=EOVERFLOW;return -1;}
	if(count&&!(state->inputs=calloc(count,sizeof(*state->inputs))))return -1;
	for(size_t index=0;index<state->pending_inputs.count;index++){
		const desktop_shell_input_spec*option=&state->pending_inputs.items[index];
		aux_lv_evdev*input;
		int saved;
		if(option->output_bound&&option->output!=state->output)continue;
		input=&state->inputs[state->input_count];
		if(aux_lv_evdev_open(
			input,option->path,
			state->width,state->height
		)<0){
			saved=errno;
			shell_close_inputs(state);
			errno=saved;
			return -1;
		}
		state->input_count++;
		aux_lv_evdev_set_key_handler(input,shell_evdev_key,state);
	}
	desktop_shell_input_specs_clear(&state->pending_inputs);
	return 0;
}

static void shell_apply_theme(shell_state*state){
	shell_theme theme={
		.background=lv_color_hex(0x15171a),
		.surface=lv_color_hex(0x282b30),
		.surface_alt=lv_color_hex(0x2f3237),
		.foreground=lv_palette_lighten(LV_PALETTE_GREY,5),
		.muted=lv_palette_main(LV_PALETTE_GREY),
		.accent=lv_palette_main(LV_PALETTE_BLUE),
		.accent_text=lv_color_hex(0xffffff),
		.border=lv_color_hex(0x474b52),
	};
	if(state->theme_kind==SHELL_THEME_LIGHT){
		theme.background=lv_palette_lighten(LV_PALETTE_GREY,4);
		theme.surface=lv_color_hex(0xffffff);
		theme.surface_alt=lv_palette_lighten(LV_PALETTE_GREY,2);
		theme.foreground=lv_palette_darken(LV_PALETTE_GREY,4);
		theme.muted=lv_palette_darken(LV_PALETTE_GREY,1);
		theme.accent=lv_palette_main(LV_PALETTE_BLUE);
		theme.accent_text=lv_color_hex(0xffffff);
		theme.border=lv_palette_main(LV_PALETTE_GREY);
	}else if(state->theme_kind==SHELL_THEME_HIGH_CONTRAST){
		theme.background=lv_color_hex(0x000000);
		theme.surface=lv_color_hex(0x000000);
		theme.surface_alt=lv_color_hex(0x111111);
		theme.foreground=lv_color_hex(0xffffff);
		theme.muted=lv_color_hex(0xffff00);
		theme.accent=lv_color_hex(0xffff00);
		theme.accent_text=lv_color_hex(0x000000);
		theme.border=lv_color_hex(0xffffff);
	}
	state->theme=theme;
}

static void shell_apply_wallpaper(shell_state*state,lv_obj_t*screen){
	const lv_image_dsc_t*src;
	lv_obj_t*img;
	if(!state||!screen)return;
	src=shell_wallpaper_image(
		state->prefs.wallpaper,state->prefs.theme,state->width,state->height
	);
	if(src){
		img=lv_image_create(screen);
		lv_image_set_src(img,src);
		lv_obj_set_size(img,(int32_t)state->width,(int32_t)state->height);
		lv_image_set_inner_align(img,LV_IMAGE_ALIGN_STRETCH);
		lv_obj_add_flag(img,LV_OBJ_FLAG_IGNORE_LAYOUT);
		lv_obj_clear_flag(img,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(img,LV_ALIGN_TOP_LEFT,0,0);
	}
}

static void shell_resolve_mode(shell_state*state){
	state->ui_mode=shell_prefs_mode_is_mobile(
		state->prefs.mode,state->width,state->height
	)?SHELL_MODE_MOBILE:SHELL_MODE_DESKTOP;
	if(state->ui_mode==SHELL_MODE_MOBILE){
		state->mobile_view=SHELL_MOBILE_HOME;
		desktop_shell_mobile_history_clear(&state->mobile_history);
	}
}

static void shell_update_safe_area(shell_state*state){
	shell_prefs_safe_area(
		&state->prefs,state->width,state->height,&state->status_h,&state->nav_h
	);
}

static uint32_t shell_ime_height(const shell_state*state){
	return shell_prefs_scale(220,state->prefs.dpi);
}

static void shell_place_ime(shell_state*state){
	uint32_t ime_h=shell_ime_height(state);
	uint32_t y;
	if(!state->ime.window)return;
	if(ime_h>=state->height)ime_h=state->height/2?:1;
	y=state->height>ime_h+state->nav_h?
		state->height-state->nav_h-ime_h:0;
	shell_ime_set_geometry(&state->ime,state->width,ime_h,y);
}

static int shell_ensure_lock(shell_state*state){
	if(!state){errno=EINVAL;return -1;}
	if(state->lock.window)return 0;
	return shell_lock_open(
		&state->lock,state->output,
		state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		&state->prefs
	);
}

static int shell_handle_session_action(void*opaque,shell_session_action action){
	shell_state*state=opaque;
	if(!state){errno=EINVAL;return -1;}
	switch(action){
	case SHELL_SESSION_ACTION_LOCK:
		if(shell_ensure_lock(state)<0)return -1;
		shell_lock_show(&state->lock);
		state->locked=true;
		state->last_input_ms=shell_now_ms();
		return 0;
	case SHELL_SESSION_ACTION_LOGOUT:
		if(state->supervisor_pid<=0||state->supervisor_pid==getpid()){
			errno=ENOTSUP;
			return -1;
		}
		return kill(state->supervisor_pid,SIGTERM);
	case SHELL_SESSION_ACTION_RESTART:
		sync();
		return reboot(RB_AUTOBOOT);
	case SHELL_SESSION_ACTION_POWER_OFF:
		sync();
		return reboot(RB_POWER_OFF);
	default:errno=EINVAL;return -1;
	}
}

static int shell_ensure_session_menu(shell_state*state){
	gui_window_client*client;
	int saved;
	if(!state){errno=EINVAL;return -1;}
	if(state->session_menu.window)return 0;
	if(shell_session_menu_open(
		&state->session_menu,state->output,
		state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		shell_handle_session_action,shell_session_note_activity,state
	)<0)return -1;
	client=aux_lv_window_client(state->session_menu.window);
	if((client->caps.features&WINDOW_FEATURE_DESKTOPS)&&gui_window_client_set_desktop(
		client,shell_active_desktop_id(state)
	)<0){
		saved=errno;
		shell_session_menu_close(&state->session_menu);
		errno=saved;
		return -1;
	}
	return 0;
}

static int shell_ensure_ime(shell_state*state){
	uint32_t ime_h,ime_y;
	if(!state){errno=EINVAL;return -1;}
	if(state->ime.window)return 0;
	ime_h=shell_ime_height(state);
	if(!ime_h){errno=EINVAL;return -1;}
	ime_y=state->height>ime_h+state->nav_h?state->height-state->nav_h-ime_h:0;
	return shell_ime_open(
		&state->ime,state->output,state->prefs.dpi,
		state->width,ime_h,ime_y,state->socket_path
	);
}

static void shell_filter_apps(shell_state*state){
	desktop_shell_launcher_apps_filter(
		&state->apps,desktop_shell_search_query_text(state->search_query)
	);
	if(state->launcher_selection>=state->apps.filtered_count)
		state->launcher_selection=state->apps.filtered_count?
			0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
}

static size_t shell_launcher_selected_app(const shell_state*state){
	if(!state||state->launcher_selection>=state->apps.filtered_count)
		return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	return state->apps.filtered[state->launcher_selection];
}

static bool shell_poll_notifications(shell_state*state){
	size_t count;
	bool changed;
	if(notification_client_list(
		state->notification_socket_path,state->output,state->notification_scratch,
		DESKTOP_SHELL_NOTIFICATION_CAPACITY,&count
	)<0)return false;
	if(count>DESKTOP_SHELL_NOTIFICATION_CAPACITY)
		count=DESKTOP_SHELL_NOTIFICATION_CAPACITY;
	if(desktop_shell_notification_store_merge(
		&state->notifications,state->notification_scratch,count,&changed
	)<0)return false;
	return changed;
}

static void shell_refresh_mobile_workspace(shell_state*state);
static void shell_refresh_desktop_launcher(shell_state*state);
static void shell_clear_children(lv_obj_t*obj);
static void shell_refresh_mobile_nav(shell_state*state);
static void shell_set_shade_open(shell_state*state,bool open);
static void shell_refresh_shade(shell_state*state);
static void shell_refresh_status_bar(shell_state*state);
static void shell_build_mobile_nav_buttons(shell_state*state);
static int shell_build_ui(shell_state*state);

static int shell_show_session_menu(shell_state*state){
	bool main_changed=false;
	if(!state||state->locked){errno=EBUSY;return -1;}
	if(state->session_menu.active)return 0;
	if(state->launcher_open){
		shell_set_launcher_open(state,false);
		shell_launcher_want=false;
		shell_launcher_want_valid=false;
	}
	if(state->shade_open){
		shell_set_shade_open(state,false);
		main_changed=true;
	}
	if(state->ime.visible&&state->ime.window)shell_ime_hide(&state->ime);
	if(main_changed)(void)shell_present_blit(state->window);
	if(shell_ensure_session_menu(state)<0)return -1;
	return shell_session_menu_show(&state->session_menu);
}

static void shell_show_session_menu_event(lv_event_t*event){
	(void)event;
	if(shell_show_session_menu(&shell_main)<0)
		fprintf(stderr,"desktop-shell: session menu: %s\n",strerror(errno));
}

static int shell_push_view(shell_state*state,shell_mobile_view view){
	if(state->mobile_view==view)return 0;
	if(desktop_shell_mobile_history_push(
		&state->mobile_history,(uint32_t)state->mobile_view
	)<0)return -1;
	state->mobile_view=view;
	return 0;
}

static void shell_go_home(shell_state*state){
	desktop_shell_mobile_history_clear(&state->mobile_history);
	state->mobile_view=SHELL_MOBILE_HOME;
	state->active_task=SIZE_MAX;
	state->active_window_id=0;
	state->active_title[0]=0;
	shell_set_shade_open(state,false);
	(void)gui_wm_client_show_desktop(state->socket_path);
	shell_refresh_mobile_workspace(state);
	(void)shell_present_blit(state->window);
}

static int shell_go_app(shell_state*state,uint32_t window_id,const char*title){
	if(shell_push_view(state,SHELL_MOBILE_APP)<0)return -1;
	state->active_window_id=window_id;
	state->active_title[0]=0;
	if(title){
		strncpy(state->active_title,title,sizeof(state->active_title)-1);
		state->active_title[sizeof(state->active_title)-1]=0;
	}
	shell_set_shade_open(state,false);
	shell_refresh_mobile_workspace(state);
	(void)shell_present_blit(state->window);
	return 0;
}

static void shell_start_app(const char*program){
	pid_t child;
	if(!program)return;
	fprintf(stderr,"desktop-shell: launch %s\n",program);
	child=fork();
	if(child<0){
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(errno));
		return;
	}
	if(child==0){
		char output[16];
		int length;
		char*arguments[]={
			(char*)program,"--display",output,NULL,NULL,NULL,
		};
		length=snprintf(output,sizeof(output),"%u",shell_main.output);
		if(length<0||(size_t)length>=sizeof(output))_exit(127);
		if(!strcmp(program,"/bin/settings")){
			arguments[3]="--socket";
			arguments[4]=(char*)shell_main.socket_path;
		}
		execv(program,arguments);
		_exit(127);
	}
	if(shell_main.ui_mode==SHELL_MODE_MOBILE){
		for(size_t index=0;index<shell_main.apps.count;index++)
			if(!strcmp(shell_main.apps.items[index].program,program)){
				if(shell_go_app(&shell_main,0,shell_main.apps.items[index].name)<0)
					fprintf(stderr,"desktop-shell: mobile history: %s\n",strerror(errno));
				break;
			}
	}
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE&&
		(shell_main.launcher_open||(shell_launcher_want_valid&&shell_launcher_want))){
		shell_launcher_want=false;
		shell_launcher_want_valid=true;
	}
	shell_chrome_dirty=true;
}

static void shell_launch(lv_event_t*event){
	shell_start_app(lv_event_get_user_data(event));
}

typedef enum shell_panel_press_kind{
	SHELL_PANEL_PRESS_NONE,
	SHELL_PANEL_PRESS_POINTER,
	SHELL_PANEL_PRESS_TOUCH,
}shell_panel_press_kind;

static shell_panel_press_kind shell_panel_press;
static uint32_t shell_panel_touch_slot;
static int32_t shell_panel_press_x,shell_panel_press_y;

static void shell_panel_click(int32_t x,int32_t y){
	desktop_shell_tab_layout layout;
	desktop_shell_tab_hit hit;
	desktop_shell_shortcut_hit shortcut;
	gui_rect session=shell_panel_session_rect(shell_main.width);
	int32_t dx=x-shell_panel_press_x;
	int32_t dy=y-shell_panel_press_y;
	if(dx<=-16||dx>=16||dy<=-16||dy>=16)return;
	if(session.width&&x>=session.x&&x<session.x+(int32_t)session.width&&
		y>=session.y&&y<session.y+(int32_t)session.height){
		if(shell_show_session_menu(&shell_main)<0)
			fprintf(stderr,"desktop-shell: session menu: %s\n",strerror(errno));
		return;
	}
	if(!shell_main.launcher_open&&y>=(int32_t)SHELL_PANEL_HEIGHT){
		shortcut=desktop_shell_shortcut_layout_hit(
			&shell_main.desktop_shortcut_layout,x,y
		);
		if(shortcut.kind==DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION){
			if(shortcut.index<shell_main.apps.count)
				shell_start_app(shell_main.apps.items[shortcut.index].program);
			return;
		}
		if(shortcut.kind==DESKTOP_SHELL_SHORTCUT_HIT_PREVIOUS){
			if(shell_main.desktop_shortcut_layout.page.page)
				shell_set_desktop_shortcut_page(
					&shell_main,shell_main.desktop_shortcut_layout.page.page-1U
				);
			return;
		}
		if(shortcut.kind==DESKTOP_SHELL_SHORTCUT_HIT_NEXT){
			if(shell_main.desktop_shortcut_layout.page.page+1U<
				shell_main.desktop_shortcut_layout.page.page_count)
				shell_set_desktop_shortcut_page(
					&shell_main,shell_main.desktop_shortcut_layout.page.page+1U
				);
			return;
		}
	}
	if(x>=8&&x<80&&y>=6&&y<34){
		if(!shell_launcher_want_valid){
			shell_launcher_want=!shell_main.launcher_open;
			shell_launcher_want_valid=true;
		}else shell_launcher_want=!shell_launcher_want;
		return;
	}
	layout=shell_desktop_tabs_layout(shell_main.width);
	hit=desktop_shell_tab_layout_hit(&layout,x,y);
	if(hit.kind==DESKTOP_SHELL_TAB_HIT_DESKTOP){
		if(shell_activate_desktop(&shell_main,hit.index)<0)
			fprintf(stderr,"desktop-shell: activate desktop %zu: %s\n",
				hit.index,strerror(errno));
		return;
	}
	if(hit.kind==DESKTOP_SHELL_TAB_HIT_PREVIOUS||hit.kind==DESKTOP_SHELL_TAB_HIT_NEXT){
		if(hit.kind==DESKTOP_SHELL_TAB_HIT_PREVIOUS){
			if(shell_main.desktop_page)shell_main.desktop_page--;
		}else if(shell_main.desktop_page+1U<layout.page_count)shell_main.desktop_page++;
		shell_main.desktop_page_follow_active=false;
		shell_chrome_dirty=true;
		(void)shell_present_desktop_chrome(false);
		return;
	}
	if(x>=shell_desktop_tabs_start(shell_main.width)){
		uint32_t window_id;
		int action=shell_task_at(x,y,&window_id);
		if(action>0){
			if(gui_wm_client_activate(shell_main.socket_path,window_id)<0)
				fprintf(stderr,"desktop-shell: activate task: %s\n",strerror(errno));
			else{
				shell_main.active_window_id=window_id;
				shell_main.task_page_follow_active=true;
				shell_chrome_dirty=true;
			}
		}else if(action<0)fprintf(
			stderr,"desktop-shell: taskbar: %s\n",strerror(errno)
		);
	}
}

static void shell_panel_press_begin(
	shell_panel_press_kind kind,uint32_t slot,int32_t x,int32_t y
){
	if(shell_panel_press!=SHELL_PANEL_PRESS_NONE)return;
	shell_panel_press=kind;
	shell_panel_touch_slot=slot;
	shell_panel_press_x=x;
	shell_panel_press_y=y;
}

static void shell_panel_press_end(
	shell_panel_press_kind kind,uint32_t slot,int32_t x,int32_t y
){
	if(shell_panel_press!=kind||
		(kind==SHELL_PANEL_PRESS_TOUCH&&shell_panel_touch_slot!=slot))return;
	shell_panel_press=SHELL_PANEL_PRESS_NONE;
	shell_panel_click(x,y);
}

static void shell_panel_press_cancel(
	shell_panel_press_kind kind,uint32_t slot
){
	if(shell_panel_press==kind&&
		(kind!=SHELL_PANEL_PRESS_TOUCH||shell_panel_touch_slot==slot))
		shell_panel_press=SHELL_PANEL_PRESS_NONE;
}

static int shell_panel_axis_steps(const struct window_event*event){
	if(event->input.input_type&&event->input.input_type!=EV_REL)return 0;
	return desktop_shell_axis_steps(
		&shell_main.vertical_axis_remainder,&shell_main.horizontal_axis_remainder,
		event->input.input_code,event->input.input_value
	);
}

static int shell_panel_page_tasks(int steps){
	struct wm_window_info*windows=NULL;
	shell_taskbar_layout layout;
	size_t count=0,page;
	if(shell_list_windows(shell_main.socket_path,&windows,&count)<0)return -1;
	count=shell_filter_task_windows(windows,count,shell_active_desktop_id(&shell_main));
	layout=shell_taskbar_layout_make(shell_main.width,count,shell_main.task_page);
	free(windows);
	page=desktop_shell_axis_page(shell_main.task_page,layout.page_count,steps);
	if(page==shell_main.task_page)return 0;
	shell_main.task_page=page,shell_main.task_page_follow_active=false;
	shell_chrome_dirty=true;
	return shell_present_desktop_chrome(false);
}

static void shell_panel_axis(const struct window_event*event){
	desktop_shell_tab_layout layout;
	desktop_shell_tab_hit hit;
	size_t page,index;
	int32_t x=(int32_t)event->input.local_x;
	int32_t y=(int32_t)event->input.local_y;
	int steps;
	if(shell_main.ui_mode!=SHELL_MODE_DESKTOP||shell_main.launcher_open)return;
	steps=shell_panel_axis_steps(event);
	if(!steps)return;
	if(y>=(int32_t)SHELL_PANEL_HEIGHT){
		page=desktop_shell_axis_page(
			shell_main.desktop_shortcut_layout.page.page,
			shell_main.desktop_shortcut_layout.page.page_count,steps
		);
		shell_set_desktop_shortcut_page(&shell_main,page);
		return;
	}
	layout=shell_desktop_tabs_layout(shell_main.width);
	hit=desktop_shell_tab_layout_hit(&layout,x,y);
	if(hit.kind==DESKTOP_SHELL_TAB_HIT_DESKTOP){
		index=desktop_shell_axis_wrap(
			shell_main.active_desktop,shell_main.desktops.count,steps
		);
		if(shell_activate_desktop(&shell_main,index)<0)
			fprintf(stderr,"desktop-shell: scroll desktop: %s\n",strerror(errno));
		else (void)shell_present_desktop_chrome(false);
		return;
	}
	if(hit.kind==DESKTOP_SHELL_TAB_HIT_PREVIOUS||hit.kind==DESKTOP_SHELL_TAB_HIT_NEXT){
		page=desktop_shell_axis_page(shell_main.desktop_page,layout.page_count,steps);
		if(page!=shell_main.desktop_page){
			shell_main.desktop_page=page,shell_main.desktop_page_follow_active=false;
			shell_chrome_dirty=true;
			(void)shell_present_desktop_chrome(false);
		}
		return;
	}
	if(y>=6&&y<34&&x>=layout.end_x&&shell_main.width>layout.right_reserve&&
		x<(int32_t)(shell_main.width-layout.right_reserve)&&
		shell_panel_page_tasks(steps)<0)
		fprintf(stderr,"desktop-shell: scroll tasks: %s\n",strerror(errno));
}

static void shell_panel_handle_event(const struct window_event*event){
	shell_note_window_activity(&shell_main,event);
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
		if(shell_handle_accessibility_event(
			&shell_main,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,event
		)<0&&errno!=EAGAIN)
			fprintf(stderr,"desktop-shell: accessibility action: %s\n",strerror(errno));
		return;
	}
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY){
		(void)shell_handle_key(
			&shell_main,event->input.input_code,event->input.input_value
		);
		return;
	}
	if(event->type==WINDOW_EVENT_KEYBOARD_RESET){
		shell_main.alt_pressed=false;
		shell_main.ctrl_pressed=false;
		shell_main.meta_pressed=false;
		shell_main.shift_pressed=false;
		return;
	}
	if(event->type==WINDOW_EVENT_POINTER_AXIS){
		shell_panel_axis(event);
		return;
	}
	if(event->type==WINDOW_EVENT_POINTER_BUTTON&&
		(event->input.input_code==BTN_LEFT||event->input.input_code==BTN_TOUCH)){
		int32_t x=(int32_t)event->input.local_x;
		int32_t y=(int32_t)event->input.local_y;
		if(event->input.input_value)
			shell_panel_press_begin(SHELL_PANEL_PRESS_POINTER,0,x,y);
		else shell_panel_press_end(SHELL_PANEL_PRESS_POINTER,0,x,y);
	}else if(event->type==WINDOW_EVENT_POINTER_LEAVE||
		event->type==WINDOW_EVENT_POINTER_CANCEL)
		shell_panel_press_cancel(SHELL_PANEL_PRESS_POINTER,0);
	else if(event->type==WINDOW_EVENT_TOUCH_DOWN)
		shell_panel_press_begin(
			SHELL_PANEL_PRESS_TOUCH,event->input.slot,
			(int32_t)event->input.local_x,(int32_t)event->input.local_y
		);
	else if(event->type==WINDOW_EVENT_TOUCH_UP)
		shell_panel_press_end(
			SHELL_PANEL_PRESS_TOUCH,event->input.slot,
			(int32_t)event->input.local_x,(int32_t)event->input.local_y
		);
	else if(event->type==WINDOW_EVENT_TOUCH_CANCEL)
		shell_panel_press_cancel(SHELL_PANEL_PRESS_TOUCH,event->input.slot);
}

static int shell_dispatch_panel(aux_lv_window*window){
	gui_window_client*client;
	struct window_event event;
	int ready;
	unsigned drained=0;
	if(!window)return 0;
	client=aux_lv_window_client(window);
	if(!client)return 0;
	while((ready=gui_window_client_next_event(client,&event))>0){
		if(event.type!=WINDOW_EVENT_FRAME)shell_panel_handle_event(&event);
		if(++drained>=128U)break;
	}
	if(ready<0&&errno!=EAGAIN)return -1;
	return 0;
}

static int shell_wait_desktop(shell_state*state,int timeout_ms){
	gui_window_client*client;
	struct window_event event;
	int ready;
	if(!state||!state->window){errno=EINVAL;return -1;}
	client=aux_lv_window_client(state->window);
	(void)shell_dispatch_panel(state->window);
	if(timeout_ms==0)return 0;
	ready=gui_window_client_wait_event(client,&event,timeout_ms);
	if(ready>0){
		if(event.type!=WINDOW_EVENT_FRAME)shell_panel_handle_event(&event);
		(void)shell_dispatch_panel(state->window);
	}else if(ready<0&&errno!=EAGAIN&&errno!=ETIMEDOUT)return -1;
	return 0;
}

static void shell_launcher_set_page(shell_state*state,size_t page){
	const desktop_shell_launcher_page*layout;
	if(!state)return;
	layout=&state->launcher_layout.page;
	if(page>=layout->page_count||page==layout->page)return;
	state->launcher_page=page;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_HOME){
		shell_refresh_mobile_workspace(state);
		(void)shell_present_blit(state->window);
	}else if(state->ui_mode==SHELL_MODE_DESKTOP&&state->launcher_open)
		shell_launcher_needs_refresh=true;
}

static void shell_launcher_axis(const struct window_event*event){
	size_t page;
	int steps;
	if(event->input.input_type&&event->input.input_type!=EV_REL)return;
	steps=desktop_shell_axis_steps(
		&shell_main.vertical_axis_remainder,&shell_main.horizontal_axis_remainder,
		event->input.input_code,event->input.input_value
	);
	if(!steps)return;
	page=desktop_shell_axis_page(
		shell_main.launcher_layout.page.page,
		shell_main.launcher_layout.page.page_count,steps
	);
	shell_launcher_set_page(&shell_main,page);
}

static void shell_launcher_previous(lv_event_t*event){
	(void)event;
	if(shell_main.launcher_layout.page.page)
		shell_launcher_set_page(&shell_main,shell_main.launcher_layout.page.page-1U);
}

static void shell_launcher_next(lv_event_t*event){
	const desktop_shell_launcher_page*page=&shell_main.launcher_layout.page;
	(void)event;
	if(page->page+1U<page->page_count)shell_launcher_set_page(&shell_main,page->page+1U);
}

static void shell_launcher_try_hit(int32_t x,int32_t y){
	const shell_launcher_layout*layout=&shell_main.launcher_layout;
	size_t index;
	if(layout->page.paged&&shell_launcher_rect_hit(&layout->previous,x,y)){
		if(layout->page.page)shell_launcher_set_page(&shell_main,layout->page.page-1U);
		return;
	}
	if(layout->page.paged&&shell_launcher_rect_hit(&layout->next,x,y)){
		if(layout->page.page+1U<layout->page.page_count)
			shell_launcher_set_page(&shell_main,layout->page.page+1U);
		return;
	}
	if(layout->page.paged&&shell_launcher_rect_hit(&layout->indicator,x,y))return;
	for(index=0;index<shell_launcher_tile_count;index++){
		const shell_launcher_tile*tile=&shell_launcher_tiles[index];
		if(x<tile->x||y<tile->y||x>=tile->x+tile->w||y>=tile->y+tile->h)continue;
		shell_main.launcher_selection=shell_main.launcher_layout.page.first+index;
		shell_start_app(tile->program);
		return;
	}
}

static void shell_launcher_press_reset(void){
	shell_launcher_press=SHELL_LAUNCHER_PRESS_NONE;
}

static void shell_launcher_press_begin(
	shell_launcher_press_kind kind,uint32_t slot,int32_t x,int32_t y
){
	if(shell_launcher_press!=SHELL_LAUNCHER_PRESS_NONE)return;
	shell_launcher_press=kind;
	shell_launcher_touch_slot=slot;
	shell_launcher_press_x=x;
	shell_launcher_press_y=y;
}

static void shell_launcher_press_end(
	shell_launcher_press_kind kind,uint32_t slot,int32_t x,int32_t y
){
	int32_t dx,dy;
	if(shell_launcher_press!=kind||
		(kind==SHELL_LAUNCHER_PRESS_TOUCH&&shell_launcher_touch_slot!=slot))return;
	dx=x-shell_launcher_press_x;
	dy=y-shell_launcher_press_y;
	shell_launcher_press_reset();
	if(dx>-16&&dx<16&&dy>-16&&dy<16)shell_launcher_try_hit(x,y);
}

static void shell_launcher_press_cancel(
	shell_launcher_press_kind kind,uint32_t slot
){
	if(shell_launcher_press==kind&&
		(kind!=SHELL_LAUNCHER_PRESS_TOUCH||shell_launcher_touch_slot==slot))
		shell_launcher_press_reset();
}

static int shell_dispatch_launcher(aux_lv_window*window){
	gui_window_client*client;
	struct window_event event;
	int ready;
	unsigned drained=0;
	if(!window)return 0;
	client=aux_lv_window_client(window);
	if(!client)return 0;
	while((ready=gui_window_client_next_event(client,&event))>0){
		shell_note_window_activity(&shell_main,&event);
		if(event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
			if(shell_handle_accessibility_event(
				&shell_main,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER,&event
			)<0&&errno!=EAGAIN)
				fprintf(stderr,"desktop-shell: launcher accessibility action: %s\n",
					strerror(errno));
			if(++drained>=128U)break;
			continue;
		}
		if(event.type==WINDOW_EVENT_KEYBOARD_KEY){
			(void)shell_handle_key(
				&shell_main,event.input.input_code,event.input.input_value
			);
		}else if(event.type==WINDOW_EVENT_KEYBOARD_RESET){
			shell_main.alt_pressed=false;
			shell_main.ctrl_pressed=false;
			shell_main.meta_pressed=false;
			shell_main.shift_pressed=false;
		}else if(event.type==WINDOW_EVENT_POINTER_AXIS)
			shell_launcher_axis(&event);
		else if(event.type==WINDOW_EVENT_POINTER_BUTTON&&
			(event.input.input_code==BTN_LEFT||event.input.input_code==BTN_TOUCH)){
			int32_t x=(int32_t)event.input.local_x;
			int32_t y=(int32_t)event.input.local_y;
			if(event.input.input_value)
				shell_launcher_press_begin(SHELL_LAUNCHER_PRESS_POINTER,0,x,y);
			else shell_launcher_press_end(SHELL_LAUNCHER_PRESS_POINTER,0,x,y);
		}else if(event.type==WINDOW_EVENT_POINTER_LEAVE||
			event.type==WINDOW_EVENT_POINTER_CANCEL)
			shell_launcher_press_cancel(SHELL_LAUNCHER_PRESS_POINTER,0);
		else if(event.type==WINDOW_EVENT_TOUCH_DOWN)
			shell_launcher_press_begin(
				SHELL_LAUNCHER_PRESS_TOUCH,event.input.slot,
				(int32_t)event.input.local_x,(int32_t)event.input.local_y
			);
		else if(event.type==WINDOW_EVENT_TOUCH_UP)
			shell_launcher_press_end(
				SHELL_LAUNCHER_PRESS_TOUCH,event.input.slot,
				(int32_t)event.input.local_x,(int32_t)event.input.local_y
			);
		else if(event.type==WINDOW_EVENT_TOUCH_CANCEL)
			shell_launcher_press_cancel(SHELL_LAUNCHER_PRESS_TOUCH,event.input.slot);
		if(++drained>=128U)break;
	}
	if(ready<0&&errno!=EAGAIN)return -1;
	return 0;
}

static void shell_raise_launcher_window(shell_state*state){
	gui_window_client*client;
	if(!state||!state->launcher_window)return;
	client=aux_lv_window_client(state->launcher_window);
	if(!client||!(client->caps.features&WINDOW_FEATURE_RESTACK))return;
	(void)gui_window_client_restack(client,WINDOW_RESTACK_RAISE,++shell_restack_cookie);
}

static void shell_pause_overlay_input(aux_lv_window*window){
	lv_obj_t*screen;
	lv_display_t*display;
	lv_indev_t*indev;
	lv_timer_t*timer;
	if(!window)return;
	screen=(lv_obj_t*)aux_lv_window_screen(window);
	if(!screen)return;
	display=lv_obj_get_display(screen);
	if(!display)return;
	indev=lv_indev_get_next(NULL);
	while(indev){
		if(lv_indev_get_display(indev)==display){
			timer=lv_indev_get_read_timer(indev);
			if(timer)lv_timer_pause(timer);
		}
		indev=lv_indev_get_next(indev);
	}
}

static void shell_apply_pending_launcher(shell_state*state){
	bool changed=false;
	bool paint=false;
	if(!state)return;
	if(shell_launcher_want_valid){
		shell_set_launcher_open(state,shell_launcher_want);
		shell_launcher_want_valid=false;
		changed=true;
	}
	if(state->launcher_open&&shell_launcher_needs_refresh&&state->launcher){
		shell_refresh_desktop_launcher(state);
		shell_launcher_needs_refresh=false;
		changed=true;
		paint=true;
	}
	if(changed||(state->launcher_window&&state->launcher_open&&!shell_launcher_painted)){
		if(state->launcher_window&&state->launcher_open){
			if(changed){
				shell_chrome_dirty=true;
				(void)shell_present_desktop_chrome(false);
			}
			if(paint||!shell_launcher_painted)
				shell_launcher_painted=shell_present_launcher(state->launcher_window)==0;
			shell_raise_launcher_window(state);
			(void)shell_publish_accessibility(state);
		}else{
			shell_chrome_dirty=true;
			(void)shell_present_desktop_chrome(false);
		}
	}
}

static void shell_destroy_desktop_launcher(shell_state*state){
	if(!state)return;
	shell_launcher_press_reset();
	state->search_field=NULL;
	state->launcher=NULL;
	state->launcher_layout=(shell_launcher_layout){0};
	if(state->launcher_window){
		aux_lv_window_destroy(state->launcher_window);
		state->launcher_window=NULL;
	}
	shell_launcher_needs_refresh=false;
	shell_launcher_painted=false;
}

static void shell_ensure_desktop_launcher(shell_state*state){
	struct aux_lv_window_create options;
	lv_obj_t*screen;
	uint32_t width,height,max_x;
	int64_t x;
	if(!state||state->launcher_window||!state->window)return;
	width=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	height=shell_launcher_window_height(state);
	if(!width||!height)return;
	max_x=state->width>width?state->width-width:0;
	x=SHELL_LAUNCHER_X;
	if((uint64_t)x>max_x)x=max_x;
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=x,
		.y=(int64_t)SHELL_PANEL_HEIGHT+SHELL_LAUNCHER_PAD,
		.width=width,
		.height=height,
		.dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		.title=SHELL_LAUNCHER_TITLE,
		.decorated=false,
		.disable_keypad=true,
		.disable_cursor=true,
	};
	state->launcher_window=aux_lv_window_create(&options);
	if(!state->launcher_window)return;
	shell_raise_launcher_window(state);
	screen=(lv_obj_t*)aux_lv_window_screen(state->launcher_window);
	if(!screen){
		shell_destroy_desktop_launcher(state);
		return;
	}
	state->launcher=screen;
	lv_obj_set_style_bg_color(state->launcher,state->theme.surface,0);
	lv_obj_set_style_bg_opa(state->launcher,LV_OPA_COVER,0);
	shell_harden_chrome(state->launcher);
	shell_apply_display_fonts(screen);
	shell_stop_display_refresh(screen);
	shell_pause_overlay_input(state->launcher_window);
	shell_launcher_needs_refresh=true;
}

static int shell_set_launcher_visible(shell_state*state,bool visible){
	gui_window_client*client;
	unsigned tries;
	if(!state||!state->launcher_window)return -1;
	client=aux_lv_window_client(state->launcher_window);
	if(!client)return -1;
	if(visible)shell_raise_launcher_window(state);
	for(tries=0;tries<32U;tries++){
		if(gui_window_client_set_visible(client,visible,++shell_restack_cookie)==0){
			if(!visible)shell_pause_overlay_input(state->launcher_window);
			return 0;
		}
		fprintf(
			stderr,"desktop-shell: set_visible %d try %u: %s\n",
			visible?1:0,tries+1U,strerror(errno)
		);
		if(errno!=EBUSY&&errno!=EAGAIN)return -1;
		usleep(2000);
	}
	return -1;
}

static void shell_set_launcher_open(shell_state*state,bool open){
	if(!state)return;
	if(!open)shell_launcher_press_reset();
	state->launcher_open=open;
	if(open){
		shell_ensure_desktop_launcher(state);
		(void)shell_set_launcher_visible(state,true);
	}else (void)shell_set_launcher_visible(state,false);
}

static void shell_toggle_launcher(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode==SHELL_MODE_MOBILE)return;
	if(!shell_launcher_want_valid){
		shell_launcher_want=!shell_main.launcher_open;
		shell_launcher_want_valid=true;
	}else shell_launcher_want=!shell_launcher_want;
}

static int shell_activate_task_id(uint32_t id,const char*title){
	struct wm_window_info*windows=NULL;
	char resolved[WINDOW_TITLE_MAX];
	size_t count=0;
	if(!title&&shell_main.ui_mode==SHELL_MODE_MOBILE&&
		shell_list_windows(shell_main.socket_path,&windows,&count)==0){
		for(size_t index=0;index<count;index++)if(windows[index].id==id){
			strncpy(
				resolved,windows[index].title[0]?windows[index].title:"App",
				sizeof(resolved)-1
			);
			resolved[sizeof(resolved)-1]=0;
			title=resolved;
			break;
		}
	}
	if(gui_wm_client_activate(shell_main.socket_path,id)<0){
		free(windows);
		return -1;
	}
	if(shell_main.ui_mode==SHELL_MODE_MOBILE){
		if(shell_go_app(&shell_main,id,title?:"App")<0){free(windows);return -1;}
	}
	else{
		shell_main.active_window_id=id;
		shell_main.task_page_follow_active=true;
		shell_chrome_dirty=true;
	}
	free(windows);
	return 0;
}

static const char*shell_task_card_title(lv_obj_t*card){
	lv_obj_t*title=card?lv_obj_get_child_by_type(card,0,&lv_label_class):NULL;
	return title?lv_label_get_text(title):"App";
}

static void shell_activate_task(lv_event_t*event){
	uint32_t id=(uint32_t)(uintptr_t)lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_current_target(event);
	const char*title=shell_task_card_title(target);
	if(shell_activate_task_id(id,title)<0)
		fprintf(stderr,"desktop-shell: activate window %u: %s\n",id,strerror(errno));
}

static int shell_close_task_id(shell_state*state,uint32_t id){
	if(!state||!id){errno=EINVAL;return -1;}
	if(gui_wm_client_close(state->socket_path,id)<0)return -1;
	if(state->active_window_id==id){
		state->active_window_id=0;
		state->active_title[0]=0;
	}
	if(state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_TASKS){
		shell_refresh_mobile_workspace(state);
		(void)shell_present_blit(state->window);
	}
	return 0;
}

static void shell_close_task(lv_event_t*event){
	uint32_t id=(uint32_t)(uintptr_t)lv_event_get_user_data(event);
	if(shell_close_task_id(&shell_main,id)<0)
		fprintf(stderr,"desktop-shell: close window %u: %s\n",id,strerror(errno));
}

static int shell_minimize_active(shell_state*state){
	uint32_t id;
	if(!state){errno=EINVAL;return -1;}
	if(!(id=state->active_window_id))return 0;
	if(gui_wm_client_minimize(state->socket_path,id)<0)return -1;
	state->active_window_id=0;
	state->active_title[0]=0;
	state->task_page_follow_active=false;
	shell_chrome_dirty=true;
	return 0;
}

static int shell_toggle_maximize_active(shell_state*state){
	if(!state){errno=EINVAL;return -1;}
	if(!state->active_window_id)return 0;
	return gui_wm_client_toggle_maximize(
		state->socket_path,state->active_window_id
	);
}

static int shell_snap_active(shell_state*state,bool right){
	if(!state){errno=EINVAL;return -1;}
	if(!state->active_window_id)return 0;
	if(right)return gui_wm_client_snap_right(
		state->socket_path,state->active_window_id
	);
	return gui_wm_client_snap_left(
		state->socket_path,state->active_window_id
	);
}

static int shell_restore_or_minimize_active(shell_state*state){
	uint32_t id;
	bool minimized;
	if(!state){errno=EINVAL;return -1;}
	if(!(id=state->active_window_id))return 0;
	if(gui_wm_client_restore_or_minimize(
		state->socket_path,id,&minimized
	)<0)return -1;
	if(!minimized)return 0;
	state->active_window_id=0;
	state->active_title[0]=0;
	state->task_page_follow_active=false;
	shell_chrome_dirty=true;
	return 0;
}

static void shell_nav_back(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	if(shell_main.shade_open){
		shell_set_shade_open(&shell_main,false);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	{
		uint32_t view;
		if(desktop_shell_mobile_history_pop(&shell_main.mobile_history,&view)>0){
			shell_main.mobile_view=(shell_mobile_view)view;
			if(shell_main.mobile_view==SHELL_MOBILE_HOME){
				(void)gui_wm_client_show_desktop(shell_main.socket_path);
				shell_main.active_window_id=0;
			}
			shell_refresh_mobile_workspace(&shell_main);
			(void)shell_present_blit(shell_main.window);
			return;
		}
	}
	if(shell_main.mobile_view!=SHELL_MOBILE_HOME)shell_go_home(&shell_main);
}

static void shell_nav_home(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode==SHELL_MODE_MOBILE)shell_go_home(&shell_main);
}

static void shell_nav_tasks(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	shell_set_shade_open(&shell_main,false);
	if(shell_push_view(&shell_main,SHELL_MOBILE_TASKS)<0){
		fprintf(stderr,"desktop-shell: mobile history: %s\n",strerror(errno));
		return;
	}
	shell_refresh_mobile_workspace(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_search_changed(lv_event_t*event){
	lv_obj_t*field=lv_event_get_target(event);
	const char*text=lv_textarea_get_text(field);
	if(!text)text="";
	if(desktop_shell_search_query_set(
		&shell_main.search_query,&shell_main.search_query_length,
		&shell_main.search_query_capacity,text
	)<0){
		const char*current=desktop_shell_search_query_text(shell_main.search_query);
		if(strcmp(text,current))lv_textarea_set_text(field,current);
		return;
	}
	shell_main.launcher_page=0;
	shell_main.launcher_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	shell_filter_apps(&shell_main);
	if(shell_main.ui_mode==SHELL_MODE_MOBILE&&
		shell_main.mobile_view==SHELL_MOBILE_HOME)
		shell_refresh_mobile_workspace(&shell_main);
	else if(shell_main.ui_mode==SHELL_MODE_DESKTOP&&shell_main.launcher_open)
		shell_launcher_needs_refresh=true;
}

static bool shell_key_printable(
	const shell_state*state,uint16_t code,char*value
){
	static const char shifted_digits[]="!@#$%^&*()";
	char character;
	if(code>=KEY_A&&code<=KEY_Z){
		character=(char)('a'+code-KEY_A);
		if(state->shift_pressed)character=(char)(character-'a'+'A');
		*value=character;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_9){
		*value=state->shift_pressed?shifted_digits[code-KEY_1]:(char)('1'+code-KEY_1);
		return true;
	}
	switch(code){
	case KEY_0:*value=state->shift_pressed?')':'0';return true;
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=state->shift_pressed?'_':'-';return true;
	case KEY_EQUAL:*value=state->shift_pressed?'+':'=';return true;
	case KEY_LEFTBRACE:*value=state->shift_pressed?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=state->shift_pressed?'}':']';return true;
	case KEY_BACKSLASH:*value=state->shift_pressed?'|':'\\';return true;
	case KEY_SEMICOLON:*value=state->shift_pressed?':':';';return true;
	case KEY_APOSTROPHE:*value=state->shift_pressed?'\"':'\'';return true;
	case KEY_GRAVE:*value=state->shift_pressed?'~':'`';return true;
	case KEY_COMMA:*value=state->shift_pressed?'<':',';return true;
	case KEY_DOT:*value=state->shift_pressed?'>':'.';return true;
	case KEY_SLASH:*value=state->shift_pressed?'?':'/';return true;
	default:return false;
	}
}

static int shell_search_key(shell_state*state,uint16_t code){
	char value;
	if(!state)return 0;
	if(state->ctrl_pressed||state->alt_pressed||state->meta_pressed)return 0;
	if(code==KEY_BACKSPACE){
		if(!desktop_shell_search_query_truncate(
			state->search_query,&state->search_query_length
		))return 1;
	}else{
		if(!shell_key_printable(state,code,&value))return 0;
		if(desktop_shell_search_query_append(
			&state->search_query,&state->search_query_length,
			&state->search_query_capacity,value
		)<0)return 1;
	}
	state->launcher_page=0;
	state->launcher_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	shell_filter_apps(state);
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_HOME)
		shell_refresh_mobile_workspace(state);
	else if(state->ui_mode==SHELL_MODE_DESKTOP&&state->launcher_open)
		shell_launcher_needs_refresh=true;
	return 1;
}

static int shell_launcher_page_key(shell_state*state,uint16_t code){
	const desktop_shell_launcher_page*page;
	size_t requested;
	bool active;
	if(!state||(code!=KEY_PAGEUP&&code!=KEY_PAGEDOWN))return 0;
	active=(state->ui_mode==SHELL_MODE_DESKTOP&&state->launcher_open)||
		(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_HOME);
	if(!active)return 0;
	page=&state->launcher_layout.page;
	if(code==KEY_PAGEUP){
		requested=page->page?page->page-1U:page->page;
	}else requested=page->page+1U<page->page_count?page->page+1U:page->page;
	if(requested!=page->page){
		shell_launcher_set_page(state,requested);
		if(state->ui_mode==SHELL_MODE_DESKTOP&&page->capacity){
			state->launcher_selection=requested*page->capacity;
			if(state->launcher_selection>=state->apps.filtered_count)
				state->launcher_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		}
	}
	return 1;
}

static int shell_launcher_selection_key(shell_state*state,uint16_t code){
	desktop_shell_keyboard_grid_direction direction;
	size_t selection,page;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP||!state->launcher_open)return 0;
	if(state->ctrl_pressed||state->alt_pressed||state->meta_pressed)return 0;
	if(code==KEY_ENTER||code==KEY_KPENTER){
		selection=shell_launcher_selected_app(state);
		if(selection<state->apps.count)shell_start_app(state->apps.items[selection].program);
		return 1;
	}
	if(code==KEY_HOME){
		selection=state->apps.filtered_count?0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else if(code==KEY_END){
		selection=state->apps.filtered_count?
			state->apps.filtered_count-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else{
		switch(code){
		case KEY_LEFT:direction=DESKTOP_SHELL_KEYBOARD_GRID_LEFT;break;
		case KEY_RIGHT:direction=DESKTOP_SHELL_KEYBOARD_GRID_RIGHT;break;
		case KEY_UP:direction=DESKTOP_SHELL_KEYBOARD_GRID_UP;break;
		case KEY_DOWN:direction=DESKTOP_SHELL_KEYBOARD_GRID_DOWN;break;
		default:return 0;
		}
		selection=desktop_shell_keyboard_grid_move(
			state->launcher_selection,state->apps.filtered_count,
			state->launcher_layout.columns,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,direction
		);
	}
	state->launcher_selection=selection;
	if(selection<state->apps.filtered_count&&state->launcher_layout.page.capacity){
		page=selection/state->launcher_layout.page.capacity;
		if(page!=state->launcher_layout.page.page)state->launcher_page=page;
	}
	shell_launcher_needs_refresh=true;
	return 1;
}

static int shell_desktop_shortcut_page_key(shell_state*state,uint16_t code){
	const desktop_shell_launcher_page*page;
	desktop_shell_launcher_page target;
	size_t requested;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP||state->launcher_open||
		(code!=KEY_PAGEUP&&code!=KEY_PAGEDOWN))return 0;
	page=&state->desktop_shortcut_layout.page;
	if(code==KEY_PAGEUP){
		requested=page->page?page->page-1U:page->page;
	}else requested=page->page+1U<page->page_count?page->page+1U:page->page;
	if(requested!=page->page){
		target=desktop_shell_launcher_page_make(
			state->apps.count,page->capacity,requested
		);
		state->desktop_shortcut_selection=target.shown?
			target.first:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		shell_set_desktop_shortcut_page(state,requested);
	}
	return 1;
}

static int shell_desktop_shortcut_selection_key(shell_state*state,uint16_t code){
	desktop_shell_keyboard_grid_direction direction;
	size_t selection,page;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP||state->launcher_open)return 0;
	if(state->ctrl_pressed||state->alt_pressed||state->meta_pressed)return 0;
	if(code==KEY_ENTER||code==KEY_KPENTER){
		if(state->desktop_shortcut_selection<state->apps.count)
			shell_start_app(state->apps.items[state->desktop_shortcut_selection].program);
		return 1;
	}
	if(code==KEY_HOME){
		selection=state->apps.count?0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else if(code==KEY_END){
		selection=state->apps.count?
			state->apps.count-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else{
		switch(code){
		case KEY_LEFT:direction=DESKTOP_SHELL_KEYBOARD_GRID_LEFT;break;
		case KEY_RIGHT:direction=DESKTOP_SHELL_KEYBOARD_GRID_RIGHT;break;
		case KEY_UP:direction=DESKTOP_SHELL_KEYBOARD_GRID_UP;break;
		case KEY_DOWN:direction=DESKTOP_SHELL_KEYBOARD_GRID_DOWN;break;
		default:return 0;
		}
		selection=desktop_shell_keyboard_grid_move(
			state->desktop_shortcut_selection,state->apps.count,
			state->desktop_shortcut_layout.rows,
			DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,direction
		);
	}
	state->desktop_shortcut_selection=selection;
	if(selection<state->apps.count&&state->desktop_shortcut_layout.page.capacity){
		page=selection/state->desktop_shortcut_layout.page.capacity;
		if(page!=state->desktop_shortcut_layout.page.page)
			state->desktop_shortcut_page=page;
	}
	state->desktop_shortcut_restore=true;
	shell_chrome_dirty=true;
	(void)shell_present_desktop_chrome(false);
	return 1;
}

static int shell_cycle_window(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0,first=SIZE_MAX,current=SIZE_MAX,next=SIZE_MAX;
	uint32_t desktop;
	if(!state){errno=EINVAL;return -1;}
	desktop=shell_active_desktop_id(state);
	if(shell_list_windows(state->socket_path,&windows,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		const char*title=windows[index].title;
		if(!title[0]||shell_is_shell_surface(title)||windows[index].desktop_id!=desktop)
			continue;
		if(first==SIZE_MAX)first=index;
		if(windows[index].id==state->active_window_id)current=index;
	}
	if(first==SIZE_MAX){
		free(windows);
		return 0;
	}
	if(current==SIZE_MAX)next=first;
	else for(size_t offset=1;offset<=count;offset++){
		size_t index=(current+offset)%count;
		const char*title=windows[index].title;
		if(title[0]&&!shell_is_shell_surface(title)&&windows[index].desktop_id==desktop){
			next=index;
			break;
		}
	}
	if(next==SIZE_MAX){
		free(windows);
		return 0;
	}
	if(gui_wm_client_activate(state->socket_path,windows[next].id)<0){
		free(windows);
		return -1;
	}
	state->active_window_id=windows[next].id;
	state->task_page_follow_active=true;
	strncpy(state->active_title,windows[next].title,sizeof(state->active_title)-1);
	state->active_title[sizeof(state->active_title)-1]=0;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS)
		if(shell_go_app(state,state->active_window_id,state->active_title)<0){
			free(windows);
			return -1;
		}
	free(windows);
	return 0;
}

static int shell_handle_key(shell_state*state,uint16_t code,int32_t value){
	bool pressed=value!=0;
	if(!state||value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTALT:
	case KEY_RIGHTALT:state->alt_pressed=pressed;break;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:state->ctrl_pressed=pressed;break;
	case KEY_LEFTMETA:
	case KEY_RIGHTMETA:state->meta_pressed=pressed;break;
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:state->shift_pressed=pressed;break;
	}
	if(value==1){
		if(code==KEY_Q&&state->ctrl_pressed&&state->alt_pressed){
			state->running=false;
			shell_stopping=1;
			return 0;
		}
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->alt_pressed){
			if(code==KEY_F4){
				if(!state->active_window_id)return 0;
				return shell_close_task_id(state,state->active_window_id);
			}
			if(code==KEY_F9)return shell_minimize_active(state);
			if(code==KEY_F10)return shell_toggle_maximize_active(state);
		}
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->meta_pressed){
			if(code==KEY_LEFT||code==KEY_RIGHT)
				return shell_snap_active(state,code==KEY_RIGHT);
			if(code==KEY_UP)return shell_toggle_maximize_active(state);
			if(code==KEY_DOWN)return shell_restore_or_minimize_active(state);
		}
		if(state->ui_mode==SHELL_MODE_DESKTOP&&code>=KEY_F1&&code<=KEY_F8){
			size_t desktop=(size_t)(code-KEY_F1);
			if(desktop<state->desktops.count)return shell_activate_desktop(state,desktop);
			return 0;
		}
		if(code==KEY_TAB&&state->alt_pressed)return shell_cycle_window(state);
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->alt_pressed&&
			(code==KEY_LEFT||code==KEY_RIGHT)){
			size_t desktop;
			if(state->desktops.count<2)return 0;
			if(code==KEY_LEFT)
				desktop=state->active_desktop?
					state->active_desktop-1:state->desktops.count-1;
			else desktop=(state->active_desktop+1)%state->desktops.count;
			return shell_activate_desktop(state,desktop);
		}
		if(code==KEY_MENU||(code==KEY_SPACE&&state->meta_pressed)){
			if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_home(NULL);
			else{
				shell_launcher_want=!state->launcher_open;
				shell_launcher_want_valid=true;
			}
			return 0;
		}
		if(code==KEY_HOMEPAGE){
			if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_home(NULL);
			return 0;
		}
		if(code==KEY_HOME&&state->ui_mode==SHELL_MODE_MOBILE){
			shell_nav_home(NULL);
			return 0;
		}
		if(code==KEY_BACK||code==KEY_ESC){
			if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_back(NULL);
			else if(state->launcher_open){
				shell_set_launcher_open(state,false);
				shell_launcher_want=false;
				shell_launcher_want_valid=false;
			}else if(state->desktop_shortcut_selection<state->apps.count){
				state->desktop_shortcut_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
				state->desktop_shortcut_restore=true;
				shell_chrome_dirty=true;
				(void)shell_present_desktop_chrome(false);
			}
			return 0;
		}
		if(shell_desktop_shortcut_page_key(state,code))return 0;
		if(shell_launcher_page_key(state,code))return 0;
		if(shell_launcher_selection_key(state,code))return 0;
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->launcher_open&&
			shell_search_key(state,code))return 0;
		if(shell_desktop_shortcut_selection_key(state,code))return 0;
		if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_HOME&&
			shell_search_key(state,code))return 0;
	}
	return 0;
}

static int shell_evdev_key(void*opaque,uint16_t code,int32_t value){
	shell_state*state=opaque;
	if(state&&state->session_menu.active&&state->session_menu.window){
		if(value==1&&(code==KEY_ESC||code==KEY_BACK))
			shell_session_menu_cancel(&state->session_menu);
		else aux_lv_window_inject_key(state->session_menu.window,code,value);
		return 0;
	}
	return shell_handle_key(state,code,value);
}

static void shell_search_focus(lv_event_t*event){
	(void)event;
	if(!shell_main.window||shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	(void)gui_wm_client_ime_show(
		shell_main.socket_path,aux_lv_window_id(shell_main.window)
	);
}

static void shell_search_defocus(lv_event_t*event){
	(void)event;
	(void)gui_wm_client_ime_hide(shell_main.socket_path);
}

static lv_obj_t*shell_create_nav_button(
	lv_obj_t*parent,const char*label_text,lv_event_cb_t cb,bool active
){
	lv_obj_t*btn=lv_button_create(parent);
	lv_obj_t*icon=lv_label_create(btn);
	lv_obj_set_flex_grow(btn,1);
	lv_obj_set_height(btn,LV_PCT(100));
	lv_obj_set_style_radius(btn,8,0);
	lv_obj_set_style_border_width(btn,0,0);
	lv_obj_set_style_shadow_width(btn,0,0);
	lv_obj_set_style_pad_all(btn,0,0);
	lv_obj_set_style_bg_opa(btn,LV_OPA_COVER,0);
	shell_harden_chrome(btn);
	aux_lv_label_setup_ttf(icon,aux_lv_font_normal(),48,label_text?label_text:"");
	lv_obj_center(icon);
	lv_obj_add_event_cb(btn,cb,LV_EVENT_CLICKED,NULL);
	if(active){
		lv_obj_set_style_bg_color(btn,shell_main.theme.accent,0);
		lv_obj_set_style_text_color(icon,shell_main.theme.accent_text,0);
	}else{
		lv_obj_set_style_bg_color(btn,shell_main.theme.surface,0);
		lv_obj_set_style_text_color(icon,shell_main.theme.foreground,0);
	}
	return btn;
}

static lv_obj_t*shell_create_launcher_page_button(
	lv_obj_t*parent,const char*symbol,lv_event_cb_t callback,bool enabled,uint32_t extent
){
	lv_obj_t*button=lv_button_create(parent);
	lv_obj_t*icon=lv_label_create(button);
	lv_obj_set_size(button,(int32_t)extent,(int32_t)extent);
	lv_obj_set_style_radius(button,8,0);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_pad_all(button,0,0);
	lv_obj_set_style_bg_color(button,shell_main.theme.surface,0);
	lv_obj_set_style_bg_color(button,shell_main.theme.accent,LV_STATE_PRESSED);
	shell_harden_chrome(button);
	lv_label_set_text(icon,symbol);
	lv_obj_set_style_text_color(
		icon,enabled?shell_main.theme.foreground:shell_main.theme.muted,0
	);
	lv_obj_center(icon);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,NULL);
	if(!enabled)lv_obj_add_state(button,LV_STATE_DISABLED);
	return button;
}

static void shell_style_panel(lv_obj_t*obj){
	lv_obj_set_style_bg_color(obj,shell_main.theme.surface,0);
	lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(obj,0,0);
	lv_obj_set_style_radius(obj,0,0);
}

static void shell_clear_children(lv_obj_t*obj){
	lv_obj_t*child;
	if(!obj)return;
	while((child=lv_obj_get_child(obj,0)))lv_obj_delete(child);
}

static void shell_refresh_status_bar(shell_state*state){
	char icons[48];
	char badge[12];
	if(!state->status_icons)return;
	snprintf(
		icons,sizeof(icons),"%s%s%s",
		state->qs_wifi?"W ":"",
		state->qs_bt?"B ":"",
		state->qs_mute?"M":"A"
	);
	lv_label_set_text(state->status_icons,icons);
	if(state->notif_badge){
		if(state->notifications.count){
			snprintf(badge,sizeof(badge),"%zu",state->notifications.count);
			lv_label_set_text(state->notif_badge,badge);
			lv_obj_clear_flag(state->notif_badge,LV_OBJ_FLAG_HIDDEN);
		}else lv_obj_add_flag(state->notif_badge,LV_OBJ_FLAG_HIDDEN);
	}
}

static void shell_set_shade_open(shell_state*state,bool open){
	if(!state->mobile_shade)return;
	state->shade_open=open;
	state->shade_dragging=false;
	if(open){
		lv_obj_clear_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(state->mobile_shade,(int32_t)state->status_h);
		shell_refresh_shade(state);
	}else{
		lv_obj_set_y(state->mobile_shade,-(int32_t)state->shade_height);
		lv_obj_add_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
	}
}

static void shell_dismiss_notif(lv_event_t*event){
	uintptr_t index=(uintptr_t)lv_event_get_user_data(event);
	uint32_t id;
	if(index>=shell_main.notifications.count)return;
	id=shell_main.notifications.items[index].id;
	if(notification_client_dismiss(
		shell_main.notification_socket_path,shell_main.output,id
	)<0&&errno!=ENOENT){
		fprintf(stderr,"desktop-shell: dismiss notification: %s\n",strerror(errno));
		return;
	}
	(void)desktop_shell_notification_store_dismiss(&shell_main.notifications,id);
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static int shell_activate_notification_action(
	shell_state*state,uint32_t id,uint32_t action_index
){
	if(!state||!id||action_index>=NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	if(notification_client_activate(
		state->notification_socket_path,state->output,id,action_index
	)<0)return -1;
	if(desktop_shell_notification_store_dismiss(
		&state->notifications,id
	)<0&&errno!=ENOENT)return -1;
	return 0;
}

static void shell_activate_notif_action(lv_event_t*event){
	shell_notification_action_target*target=lv_event_get_user_data(event);
	if(!target||!target->id)return;
	if(shell_activate_notification_action(
		&shell_main,target->id,target->action_index
	)<0){
		fprintf(stderr,"desktop-shell: activate notification action: %s\n",strerror(errno));
		return;
	}
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_toggle_qs(lv_event_t*event){
	uintptr_t which=(uintptr_t)lv_event_get_user_data(event);
	if(which==0)shell_main.qs_wifi=!shell_main.qs_wifi;
	else if(which==1)shell_main.qs_bt=!shell_main.qs_bt;
	else shell_main.qs_mute=!shell_main.qs_mute;
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_cycle_theme(lv_event_t*event){
	shell_mobile_view view;
	size_t depth;
	(void)event;
	if(shell_main.prefs.theme==SHELL_PREFS_THEME_LIGHT)
		shell_main.prefs.theme=SHELL_PREFS_THEME_DARK;
	else shell_main.prefs.theme=SHELL_PREFS_THEME_LIGHT;
	shell_sync_from_prefs(&shell_main);
	(void)shell_prefs_save(&shell_main.prefs,NULL);
	(void)gui_wm_client_reload_prefs(shell_main.socket_path);
	view=shell_main.mobile_view;
	depth=shell_main.mobile_history.count;
	shell_apply_theme(&shell_main);
	if(shell_main.window)aux_lv_window_set_dpi(shell_main.window,shell_main.prefs.dpi);
	if(shell_build_ui(&shell_main)<0){
		shell_main.mobile_view=view;
		shell_main.mobile_history.count=depth;
		return;
	}
	if(shell_main.ui_mode==SHELL_MODE_MOBILE){
		shell_main.mobile_view=view;
		shell_main.mobile_history.count=depth;
		shell_refresh_mobile_workspace(&shell_main);
	}
	shell_place_ime(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_clear_notifs(lv_event_t*event){
	size_t index=0;
	(void)event;
	while(index<shell_main.notifications.count){
		uint32_t id=shell_main.notifications.items[index].id;
		if(notification_client_dismiss(
			shell_main.notification_socket_path,shell_main.output,id
		)<0&&errno!=ENOENT){
			fprintf(stderr,"desktop-shell: dismiss notification: %s\n",strerror(errno));
			index++;
			continue;
		}
		(void)desktop_shell_notification_store_dismiss(&shell_main.notifications,id);
	}
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_refresh_shade(shell_state*state){
	lv_obj_t*row,*btn,*label,*list,*handle;
	if(!state->mobile_shade)return;
	memset(state->shade_quick,0,sizeof(state->shade_quick));
	memset(state->shade_notification_cards,0,sizeof(state->shade_notification_cards));
	memset(state->shade_notification_closes,0,sizeof(state->shade_notification_closes));
	memset(state->shade_notification_actions,0,sizeof(state->shade_notification_actions));
	memset(state->shade_notification_action_targets,0,sizeof(state->shade_notification_action_targets));
	state->shade_clear=NULL;
	state->shade_session=NULL;
	shell_clear_children(state->mobile_shade);
	handle=lv_obj_create(state->mobile_shade);
	lv_obj_set_size(handle,48,4);
	lv_obj_set_style_bg_color(handle,state->theme.muted,0);
	lv_obj_set_style_radius(handle,2,0);
	lv_obj_set_style_border_width(handle,0,0);
	lv_obj_set_style_pad_all(handle,0,0);
	lv_obj_align(handle,LV_ALIGN_TOP_MID,0,0);
	row=lv_obj_create(state->mobile_shade);
	lv_obj_set_width(row,LV_PCT(100));
	lv_obj_set_height(row,LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(row,0,0);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row,6,0);
	{
		static const char*labels[]={"WiFi","Bluetooth","Mute","Theme"};
		static const uintptr_t ids[]={0,1,2,3};
		bool on[]={state->qs_wifi,state->qs_bt,state->qs_mute,false};
		for(size_t index=0;index<4;index++){
			btn=lv_button_create(row);
			state->shade_quick[index]=btn;
			label=lv_label_create(btn);
			lv_obj_set_flex_grow(btn,1);
			shell_harden_chrome(btn);
			if(index==3){
				lv_label_set_text(
					label,
					state->prefs.theme==SHELL_PREFS_THEME_LIGHT?
						gui_i18n_tr("Light"):gui_i18n_tr("Dark")
				);
				lv_obj_add_event_cb(btn,shell_cycle_theme,LV_EVENT_CLICKED,NULL);
				if(state->prefs.theme==SHELL_PREFS_THEME_LIGHT){
					lv_obj_set_style_bg_color(btn,state->theme.accent,0);
					lv_obj_set_style_text_color(label,state->theme.accent_text,0);
				}
			}else{
				lv_label_set_text(label,gui_i18n_tr(labels[index]));
				if(on[index]){
					lv_obj_set_style_bg_color(btn,state->theme.accent,0);
					lv_obj_set_style_text_color(label,state->theme.accent_text,0);
				}
				lv_obj_add_event_cb(
					btn,shell_toggle_qs,LV_EVENT_CLICKED,(void*)ids[index]
				);
			}
			lv_obj_center(label);
		}
	}
	btn=lv_button_create(state->mobile_shade);
	label=lv_label_create(btn);
	lv_label_set_text(label,gui_i18n_tr("Power"));
	lv_obj_center(label);
	lv_obj_set_width(btn,LV_PCT(100));
	lv_obj_add_event_cb(btn,shell_show_session_menu_event,LV_EVENT_CLICKED,NULL);
	state->shade_session=btn;
	btn=lv_button_create(state->mobile_shade);
	label=lv_label_create(btn);
	lv_label_set_text(label,gui_i18n_tr("Clear notifications"));
	lv_obj_center(label);
	lv_obj_set_width(btn,LV_PCT(100));
	lv_obj_add_event_cb(btn,shell_clear_notifs,LV_EVENT_CLICKED,NULL);
	if(!state->notifications.count)lv_obj_add_state(btn,LV_STATE_DISABLED);
	state->shade_clear=btn;
	list=lv_obj_create(state->mobile_shade);
	lv_obj_set_width(list,LV_PCT(100));
	lv_obj_set_flex_grow(list,1);
	lv_obj_set_style_bg_opa(list,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(list,0,0);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list,6,0);
	state->shade_list=list;
	for(size_t index=0;index<state->notifications.count;index++){
		lv_obj_t*card,*header,*title,*body,*close;
		uint32_t default_action,visible_actions;
		const lv_image_dsc_t*icon=shell_icon_for_notification(
			state->notifications.items[index].icon,
			state->notifications.items[index].app_icon,
			state->notifications.items[index].app
		);
		card=lv_obj_create(list);
		state->shade_notification_cards[index]=card;
		lv_obj_set_width(card,LV_PCT(100));
		lv_obj_set_height(card,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_color(card,state->theme.surface_alt,0);
		lv_obj_set_style_border_width(card,0,0);
		lv_obj_set_style_pad_all(card,8,0);
		lv_obj_set_style_pad_row(card,4,0);
		lv_obj_set_flex_flow(card,LV_FLEX_FLOW_COLUMN);
		default_action=notification_default_action(
			state->notifications.items[index].actions,
			state->notifications.items[index].action_count
		);
		visible_actions=state->notifications.items[index].action_count-
			(default_action!=NOTIFICATION_ACTION_NONE);
		if(default_action!=NOTIFICATION_ACTION_NONE){
			shell_notification_action_target*target=
				&state->shade_notification_action_targets[index][default_action];
			*target=(shell_notification_action_target){
				.id=state->notifications.items[index].id,
				.action_index=default_action,
			};
			lv_obj_add_event_cb(
				card,shell_activate_notif_action,LV_EVENT_CLICKED,target
			);
		}
		header=lv_obj_create(card);
		lv_obj_clear_flag(header,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_width(header,LV_PCT(100));
		lv_obj_set_height(header,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(header,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(header,0,0);
		lv_obj_set_style_pad_all(header,0,0);
		lv_obj_set_style_pad_column(header,6,0);
		lv_obj_set_flex_flow(header,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(
			header,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
		if(icon){
			lv_obj_t*image=lv_image_create(header);
			lv_image_set_src(image,icon);
			lv_obj_set_size(image,24,24);
			lv_obj_clear_flag(image,LV_OBJ_FLAG_CLICKABLE);
		}
		title=lv_label_create(header);
		lv_label_set_text(title,state->notifications.items[index].title);
		lv_label_set_long_mode(title,LV_LABEL_LONG_WRAP);
		lv_obj_set_width(title,0);
		lv_obj_set_flex_grow(title,1);
		close=lv_button_create(header);
		state->shade_notification_closes[index]=close;
		{
			lv_obj_t*x=lv_label_create(close);
			lv_label_set_text(x,"X");
			lv_obj_center(x);
		}
		lv_obj_set_size(close,28,28);
		lv_obj_add_event_cb(
			close,shell_dismiss_notif,LV_EVENT_CLICKED,(void*)(uintptr_t)index
		);
		body=lv_label_create(card);
		lv_label_set_text(body,state->notifications.items[index].body);
		lv_label_set_long_mode(body,LV_LABEL_LONG_WRAP);
		lv_obj_set_width(body,LV_PCT(100));
		if(visible_actions){
			lv_obj_t*actions=lv_obj_create(card);
			lv_obj_clear_flag(actions,LV_OBJ_FLAG_CLICKABLE);
			lv_obj_set_width(actions,LV_PCT(100));
			lv_obj_set_height(actions,LV_SIZE_CONTENT);
			lv_obj_set_style_bg_opa(actions,LV_OPA_TRANSP,0);
			lv_obj_set_style_border_width(actions,0,0);
			lv_obj_set_style_pad_all(actions,0,0);
			lv_obj_set_style_pad_column(actions,6,0);
			lv_obj_set_flex_flow(actions,LV_FLEX_FLOW_ROW);
			for(uint32_t action_index=0;
				action_index<state->notifications.items[index].action_count;
				action_index++
			){
				if(action_index==default_action)continue;
				shell_notification_action_target*target=
					&state->shade_notification_action_targets[index][action_index];
				lv_obj_t*action_button=lv_button_create(actions);
				lv_obj_t*action_label=lv_label_create(action_button);
				state->shade_notification_actions[index][action_index]=action_button;
				*target=(shell_notification_action_target){
					.id=state->notifications.items[index].id,
					.action_index=action_index,
				};
				lv_obj_set_width(action_button,0);
				lv_obj_set_height(action_button,30);
				lv_obj_set_flex_grow(action_button,1);
				shell_harden_chrome(action_button);
				lv_label_set_text(
					action_label,
					state->notifications.items[index].actions[action_index].label
				);
				lv_label_set_long_mode(action_label,LV_LABEL_LONG_DOT);
				lv_obj_set_width(action_label,LV_PCT(100));
				lv_obj_set_style_text_align(action_label,LV_TEXT_ALIGN_CENTER,0);
				lv_obj_center(action_label);
				lv_obj_add_event_cb(
					action_button,shell_activate_notif_action,LV_EVENT_CLICKED,target
				);
			}
		}
	}
	if(!state->notifications.count){
		lv_obj_t*empty=lv_label_create(list);
		lv_label_set_text(empty,gui_i18n_tr("No notifications"));
		lv_obj_set_style_text_color(empty,state->theme.muted,0);
	}
}

static void shell_status_event(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev;
	lv_point_t point;
	int32_t delta;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE||!shell_main.mobile_shade)return;
	indev=lv_indev_active();
	if(code==LV_EVENT_PRESSED){
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		shell_main.shade_dragging=true;
		shell_main.shade_press_y=point.y;
		lv_obj_clear_flag(shell_main.mobile_shade,LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if(code==LV_EVENT_PRESSING&&shell_main.shade_dragging){
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		delta=point.y-shell_main.shade_press_y;
		if(shell_main.shade_open){
			int32_t y=(int32_t)shell_main.status_h+delta;
			if(y>(int32_t)shell_main.status_h)y=(int32_t)shell_main.status_h;
			if(y<-(int32_t)shell_main.shade_height)y=-(int32_t)shell_main.shade_height;
			lv_obj_set_y(shell_main.mobile_shade,y);
		}else{
			int32_t y=-(int32_t)shell_main.shade_height+delta;
			if(y>(int32_t)shell_main.status_h)y=(int32_t)shell_main.status_h;
			if(y<-(int32_t)shell_main.shade_height)y=-(int32_t)shell_main.shade_height;
			lv_obj_set_y(shell_main.mobile_shade,y);
		}
		return;
	}
	if((code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST)&&shell_main.shade_dragging){
		int32_t y=lv_obj_get_y(shell_main.mobile_shade);
		shell_main.shade_dragging=false;
		if(shell_main.shade_open)
			shell_set_shade_open(&shell_main,y>(int32_t)shell_main.status_h/2);
		else
			shell_set_shade_open(
				&shell_main,y>-(int32_t)shell_main.shade_height/2
			);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	if(code==LV_EVENT_CLICKED&&!shell_main.shade_dragging){
		shell_set_shade_open(&shell_main,!shell_main.shade_open);
		(void)shell_present_blit(shell_main.window);
	}
}

static void shell_gesture_event(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev;
	lv_point_t point;
	int32_t dx,dy,edge;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	if(shell_main.prefs.nav!=SHELL_PREFS_NAV_GESTURES)return;
	if(shell_main.shade_open||shell_main.shade_dragging)return;
	indev=lv_indev_active();
	edge=(int32_t)shell_prefs_scale(SHELL_GESTURE_EDGE,shell_main.prefs.dpi);
	if(code==LV_EVENT_PRESSED){
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		shell_main.dragging_gesture=true;
		shell_main.press_x=point.x;
		shell_main.press_y=point.y;
		return;
	}
	if(code!=LV_EVENT_RELEASED&&code!=LV_EVENT_PRESS_LOST)return;
	if(!shell_main.dragging_gesture)return;
	shell_main.dragging_gesture=false;
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	dx=point.x-shell_main.press_x;
	dy=point.y-shell_main.press_y;
	if(shell_main.press_x<=edge||
		shell_main.press_x>=(int32_t)shell_main.width-edge){
		int32_t need=(int32_t)shell_prefs_scale(SHELL_GESTURE_BACK,shell_main.prefs.dpi);
		if((dx>need||dx<-need)&&((dx>0?dx:-dx)>(dy>0?dy:-dy))){
			shell_nav_back(NULL);
			return;
		}
	}
	if(shell_main.press_y>=(int32_t)(shell_main.height-shell_main.nav_h-edge*2)||
		shell_main.press_y>=(int32_t)shell_main.height-(int32_t)shell_prefs_scale(
			SHELL_GESTURE_HOME,shell_main.prefs.dpi
		)){
		int32_t home=(int32_t)shell_prefs_scale(SHELL_GESTURE_HOME,shell_main.prefs.dpi);
		int32_t tasks=(int32_t)shell_prefs_scale(SHELL_GESTURE_TASKS,shell_main.prefs.dpi);
		if(dy<-tasks||
			(dy<-home&&
				shell_main.press_x>(int32_t)shell_main.width/4&&
				shell_main.press_x<(int32_t)(shell_main.width*3/4))){
			shell_nav_tasks(NULL);
			return;
		}
		if(dy<-home){
			shell_nav_home(NULL);
			return;
		}
	}
}

static void shell_build_mobile_home(shell_state*state){
	desktop_shell_launcher_page page;
	uint32_t columns=state->width>=720?4:state->width>=420?3:2;
	uint32_t gap=shell_prefs_scale(8,state->prefs.dpi);
	uint32_t search_h=shell_prefs_scale(40,state->prefs.dpi);
	uint32_t pad=shell_prefs_scale(8,state->prefs.dpi);
	uint32_t workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1U;
	uint32_t inner_h=workspace_h>pad*2U?workspace_h-pad*2U:workspace_h;
	/* Workspace already has pad_all; size tiles from the inner content width. */
	uint32_t avail=state->width>pad*2?state->width-pad*2:state->width;
	uint32_t cell=(avail>gap*(columns-1))?
		(avail-gap*(columns-1))/columns:avail/columns;
	uint32_t tile_h=shell_prefs_scale(72,state->prefs.dpi);
	uint32_t footer_h=shell_prefs_scale(SHELL_LAUNCHER_FOOTER_HEIGHT,state->prefs.dpi);
	uint32_t grid_space;
	uint64_t grid_height;
	size_t rows;
	lv_obj_t*grid,*search;
	state->mobile_app_grid=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	if(!cell)cell=1;
	if(tile_h<48)tile_h=48;
	if(footer_h<28)footer_h=28;
	grid_space=inner_h>search_h+gap?inner_h-search_h-gap:0;
	page=shell_launcher_paginate(
		state->apps.filtered_count,state->launcher_page,columns,grid_space,
		gap,tile_h,footer_h,&rows
	);
	state->launcher_page=page.page;
	state->launcher_layout=(shell_launcher_layout){.page=page};
	grid_height=(uint64_t)rows*tile_h+(rows?rows-1U:0U)*gap;
	if(grid_height>INT32_MAX)grid_height=INT32_MAX;
	shell_clear_children(state->mobile_workspace);
	lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_COVER,0);
	lv_obj_clear_flag(state->mobile_workspace,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scrollbar_mode(state->mobile_workspace,LV_SCROLLBAR_MODE_OFF);
	search=lv_textarea_create(state->mobile_workspace);
	lv_obj_set_width(search,LV_PCT(100));
	lv_obj_set_height(search,(int32_t)search_h);
	lv_obj_align(search,LV_ALIGN_TOP_MID,0,0);
	lv_textarea_set_one_line(search,true);
	lv_obj_set_style_border_width(search,1,0);
	lv_obj_set_style_pad_hor(search,10,0);
	lv_obj_set_style_pad_ver(search,6,0);
	lv_obj_set_style_radius(search,8,0);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),0);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),LV_PART_TEXTAREA_PLACEHOLDER);
	lv_textarea_set_placeholder_text(search,gui_i18n_tr("Search applications"));
	if(state->search_query_length)lv_textarea_set_text(
		search,desktop_shell_search_query_text(state->search_query)
	);
	lv_obj_add_event_cb(search,shell_search_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_add_event_cb(search,shell_search_focus,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(search,shell_search_defocus,LV_EVENT_DEFOCUSED,NULL);
	state->search_field=search;
	grid=lv_obj_create(state->mobile_workspace);
	lv_obj_set_width(grid,LV_PCT(100));
	lv_obj_set_height(grid,(int32_t)grid_height);
	lv_obj_align(grid,LV_ALIGN_TOP_MID,0,(int32_t)(search_h+gap));
	lv_obj_set_style_bg_opa(grid,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(grid,0,0);
	lv_obj_set_style_pad_all(grid,0,0);
	lv_obj_set_style_pad_row(grid,(int32_t)gap,0);
	lv_obj_set_style_pad_column(grid,(int32_t)gap,0);
	lv_obj_clear_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scrollbar_mode(grid,LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_flex_flow(grid,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(
		grid,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START
	);
	state->mobile_app_grid=grid;
	for(size_t slot=0;slot<page.shown;slot++){
		size_t app_index=state->apps.filtered[page.first+slot];
		const lv_image_dsc_t*icon=shell_icon_for_program(state->apps.items[app_index].program);
		lv_obj_t*app_btn=lv_button_create(grid);
		lv_obj_t*caption;
		int32_t label_w=(int32_t)(cell>12?cell-12:cell);
		lv_obj_set_size(app_btn,(int32_t)cell,(int32_t)tile_h);
		lv_obj_set_style_min_width(app_btn,(int32_t)cell,0);
		lv_obj_set_style_max_width(app_btn,(int32_t)cell,0);
		lv_obj_set_style_clip_corner(app_btn,false,0);
		lv_obj_set_style_radius(app_btn,10,0);
		lv_obj_set_style_border_width(app_btn,0,0);
		lv_obj_set_style_shadow_width(app_btn,0,0);
		lv_obj_set_style_pad_all(app_btn,4,0);
		lv_obj_set_style_pad_row(app_btn,2,0);
		lv_obj_set_flex_flow(app_btn,LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(
			app_btn,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
		lv_obj_set_style_bg_opa(app_btn,LV_OPA_COVER,0);
		lv_obj_set_style_bg_color(
			app_btn,shell_app_color(state->apps.items[app_index].program,state->theme.accent),0
		);
		lv_obj_set_user_data(app_btn,(void*)(uintptr_t)(app_index+1U));
		shell_harden_chrome(app_btn);
		if(icon){
			lv_obj_t*img=lv_image_create(app_btn);
			lv_image_set_src(img,icon);
		}else{
			lv_obj_t*glyph=lv_label_create(app_btn);
			aux_lv_label_setup_ttf(glyph,aux_lv_font_large(),24,shell_app_glyph(state->apps.items[app_index].program));
			lv_obj_set_style_text_color(glyph,lv_color_hex(0xffffff),0);
		}
		caption=lv_label_create(app_btn);
		aux_lv_label_setup_ttf(
			caption,aux_lv_font_small(),label_w,gui_i18n_tr(state->apps.items[app_index].name)
		);
		lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_text_color(caption,lv_color_hex(0xffffff),0);
		lv_obj_add_event_cb(
			app_btn,shell_launch,LV_EVENT_CLICKED,(void*)state->apps.items[app_index].program
		);
	}
	if(page.paged){
		char page_text[48];
		uint32_t label_width=avail>footer_h*2U?avail-footer_h*2U:avail;
		lv_obj_t*footer=lv_obj_create(state->mobile_workspace);
		lv_obj_t*previous,*indicator,*next;
		lv_obj_set_size(footer,LV_PCT(100),(int32_t)footer_h);
		lv_obj_align(footer,LV_ALIGN_BOTTOM_MID,0,0);
		lv_obj_set_style_bg_opa(footer,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(footer,0,0);
		lv_obj_set_style_pad_all(footer,0,0);
		shell_harden_chrome(footer);
		previous=shell_create_launcher_page_button(
			footer,LV_SYMBOL_LEFT,shell_launcher_previous,page.page>0,footer_h
		);
		state->mobile_app_previous=previous;
		lv_obj_align(previous,LV_ALIGN_LEFT_MID,0,0);
		next=shell_create_launcher_page_button(
			footer,LV_SYMBOL_RIGHT,shell_launcher_next,page.page+1U<page.page_count,footer_h
		);
		state->mobile_app_next=next;
		lv_obj_align(next,LV_ALIGN_RIGHT_MID,0,0);
		(void)snprintf(page_text,sizeof(page_text),"%zu / %zu",page.page+1U,page.page_count);
		indicator=lv_label_create(footer);
		state->mobile_app_page=indicator;
		aux_lv_label_setup_ttf(indicator,aux_lv_font_normal(),(int32_t)label_width,page_text);
		lv_obj_set_style_text_color(indicator,state->theme.foreground,0);
		lv_obj_set_style_text_align(indicator,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_center(indicator);
	}
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(state->mobile_workspace);
		aux_lv_label_setup_ttf(empty,aux_lv_font_normal(),200,gui_i18n_tr("No applications"));
		lv_obj_align(empty,LV_ALIGN_CENTER,0,0);
	}
}

static void shell_refresh_desktop_launcher(shell_state*state){
	struct window_ioctl_info info;
	desktop_shell_launcher_page page;
	shell_launcher_layout layout={0};
	uint32_t panel_w,panel_h,columns,gap,pad,avail,cell,tile_h,footer_h;
	uint32_t button_width,search_h,content_y,grid_space;
	if(!state->launcher)return;
	panel_w=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	panel_h=shell_launcher_window_height(state);
	if(state->launcher_window&&
		gui_window_client_get_info(aux_lv_window_client(state->launcher_window),&info)==0){
		panel_w=info.width;
		panel_h=info.height;
	}
	if(!panel_w||!panel_h)return;
	columns=panel_w>=320?3:panel_w>=160?2:1;
	gap=shell_prefs_scale(8,state->prefs.dpi);
	pad=shell_prefs_scale(8,state->prefs.dpi);
	avail=panel_w>pad*2U?panel_w-pad*2U:panel_w;
	cell=avail>gap*(columns-1U)?
		(avail-gap*(columns-1U))/columns:avail/columns;
	tile_h=shell_prefs_scale(SHELL_LAUNCHER_TILE_HEIGHT,state->prefs.dpi);
	footer_h=shell_prefs_scale(SHELL_LAUNCHER_FOOTER_HEIGHT,state->prefs.dpi);
	button_width=shell_prefs_scale(SHELL_LAUNCHER_PAGE_BUTTON_WIDTH,state->prefs.dpi);
	search_h=shell_prefs_scale(SHELL_LAUNCHER_SEARCH_HEIGHT,state->prefs.dpi);
	if(!cell)cell=1;
	if(tile_h<48)tile_h=48;
	if(footer_h<28)footer_h=28;
	if(button_width<28)button_width=28;
	if(search_h<28)search_h=28;
	if(search_h>panel_h)search_h=panel_h;
	content_y=pad+search_h+gap;
	grid_space=panel_h>content_y+pad?panel_h-content_y-pad:0;
	state->search_field=NULL;
	shell_filter_apps(state);
	page=shell_launcher_paginate(
		state->apps.filtered_count,state->launcher_page,columns,
		grid_space,gap,tile_h,footer_h,NULL
	);
	layout.page=page;
	layout.query=(gui_rect){
		.x=(int32_t)pad,
		.y=(int32_t)pad,
		.width=avail,
		.height=search_h,
	};
	state->launcher_page=page.page;
	if(page.paged){
		uint32_t control_h=footer_h<panel_h?footer_h:panel_h;
		uint32_t control_y=panel_h>pad+control_h?panel_h-pad-control_h:0;
		uint32_t controls_width=panel_w>pad*2U?panel_w-pad*2U:panel_w;
		int32_t indicator_left,indicator_right;
		if(button_width*3U>controls_width)button_width=controls_width/3U?:1U;
		layout.previous=(gui_rect){
			.x=(int32_t)pad,
			.y=(int32_t)control_y,
			.width=button_width,
			.height=control_h,
		};
		layout.next=(gui_rect){
			.x=panel_w>pad+button_width?(int32_t)(panel_w-pad-button_width):0,
			.y=(int32_t)control_y,
			.width=button_width,
			.height=control_h,
		};
		indicator_left=layout.previous.x+(int32_t)layout.previous.width+(int32_t)gap;
		indicator_right=layout.next.x>(int32_t)gap?layout.next.x-(int32_t)gap:layout.next.x;
		layout.indicator=(gui_rect){
			.x=indicator_left,
			.y=(int32_t)control_y,
			.width=indicator_right>indicator_left?(uint32_t)(indicator_right-indicator_left):0,
			.height=control_h,
		};
	}
	layout.columns=columns;
	state->launcher_layout=layout;
	shell_clear_children(state->launcher);
	lv_obj_set_style_pad_all(state->launcher,0,0);
	shell_harden_chrome(state->launcher);
	shell_stop_display_refresh(state->launcher);
	shell_launcher_tile_count=0;
	for(size_t slot=0;slot<page.shown;slot++){
		size_t app_index=state->apps.filtered[page.first+slot];
		uint32_t col=(uint32_t)(slot%columns);
		uint32_t row=(uint32_t)(slot/columns);
		int32_t x=(int32_t)(pad+col*(cell+gap));
		int32_t y=(int32_t)(content_y+row*(tile_h+gap));
		if(shell_launcher_tile_count<shell_launcher_tile_capacity){
			shell_launcher_tile*tile=&shell_launcher_tiles[shell_launcher_tile_count++];
			const char*name=gui_i18n_tr(state->apps.items[app_index].name);
			const char*gch=shell_app_glyph(state->apps.items[app_index].program);
			tile->x=x;
			tile->y=y;
			tile->w=(int32_t)cell;
			tile->h=(int32_t)tile_h;
			tile->app_index=app_index;
			tile->program=state->apps.items[app_index].program;
			tile->pixel=shell_color_bgra(
				shell_app_color(state->apps.items[app_index].program,state->theme.accent)
			);
			tile->glyph[0]=gch&&gch[0]?gch[0]:'?';
			tile->glyph[1]=0;
			if(!name)name="";
			strncpy(tile->caption,name,sizeof(tile->caption)-1);
			tile->caption[sizeof(tile->caption)-1]=0;
		}
	}
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(state->launcher);
		lv_obj_set_pos(empty,8,8);
		aux_lv_label_setup_ttf(empty,aux_lv_font_normal(),200,gui_i18n_tr("No applications"));
	}
}

static void shell_build_mobile_tasks(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	lv_obj_t*grid;
	uint32_t card_h=shell_prefs_scale(196,state->prefs.dpi);
	uint32_t preview_max_width=MIN(
		SHELL_TASK_PREVIEW_MAX_WIDTH,
		state->width>96U?state->width-96U:state->width?:1U
	);
	uint32_t preview_max_height=MIN(
		SHELL_TASK_PREVIEW_MAX_HEIGHT,
		shell_prefs_scale(128,state->prefs.dpi)
	);
	state->mobile_app_grid=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	shell_clear_children(state->mobile_workspace);
	lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_COVER,0);
	if(shell_list_windows(state->socket_path,&windows,&count)<0)count=0;
	/* The manager enumerates shell-owned surfaces as well as applications.
	 * Keep system chrome out of the task switcher so it cannot be activated
	 * or presented as a user task. */
	if(windows){
		size_t visible=0;
		for(size_t index=0;index<count;index++){
			const char*title=windows[index].title;
			if(shell_is_shell_surface(title))continue;
			windows[visible++]=windows[index];
		}
		count=visible;
	}
	grid=lv_obj_create(state->mobile_workspace);
	lv_obj_set_size(grid,LV_PCT(100),LV_PCT(100));
	lv_obj_set_style_bg_opa(grid,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(grid,0,0);
	lv_obj_set_style_pad_all(grid,(int32_t)shell_prefs_scale(8,state->prefs.dpi),0);
	lv_obj_set_flex_flow(grid,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(grid,(int32_t)shell_prefs_scale(8,state->prefs.dpi),0);
	state->mobile_task_grid=grid;
	state->active_task=SIZE_MAX;
	state->active_window_id=0;
	state->active_title[0]=0;
	desktop_shell_task_preview_cache_begin(&state->task_previews);
	for(size_t index=0;index<count;index++){
		desktop_shell_task_preview*preview=desktop_shell_task_preview_cache_get(
			&state->task_previews,&windows[index],
			preview_max_width,preview_max_height,
			shell_fetch_task_preview,state
		);
		lv_obj_t*task_row=lv_obj_create(grid);
		lv_obj_t*card=lv_obj_create(task_row);
		lv_obj_t*close=lv_button_create(task_row);
		lv_obj_t*preview_box=lv_obj_create(card);
		lv_obj_t*title=lv_label_create(card);
		lv_obj_t*subtitle=lv_label_create(card);
		char size_text[32];
		lv_obj_set_width(task_row,LV_PCT(100));
		lv_obj_set_height(task_row,(int32_t)card_h);
		lv_obj_set_style_bg_opa(task_row,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(task_row,0,0);
		lv_obj_set_style_pad_all(task_row,0,0);
		lv_obj_set_flex_flow(task_row,LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(task_row,6,0);
		lv_obj_set_flex_grow(card,1);
		lv_obj_set_height(card,LV_PCT(100));
		lv_obj_set_style_bg_color(card,state->theme.surface_alt,0);
		lv_obj_set_style_border_width(card,0,0);
		lv_obj_set_style_radius(card,8,0);
		lv_obj_set_style_pad_all(card,8,0);
		lv_obj_add_flag(card,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_user_data(card,(void*)(uintptr_t)windows[index].id);
		lv_obj_set_size(preview_box,LV_PCT(100),(int32_t)preview_max_height);
		lv_obj_align(preview_box,LV_ALIGN_TOP_MID,0,0);
		lv_obj_set_style_bg_color(preview_box,state->theme.surface,0);
		lv_obj_set_style_bg_opa(preview_box,LV_OPA_COVER,0);
		lv_obj_set_style_border_width(preview_box,0,0);
		lv_obj_set_style_radius(preview_box,4,0);
		lv_obj_set_style_pad_all(preview_box,0,0);
		shell_harden_chrome(preview_box);
		lv_obj_remove_flag(preview_box,LV_OBJ_FLAG_CLICKABLE);
		if(preview)shell_create_task_preview_image(
			preview_box,preview,preview_max_width,preview_max_height
		);
		lv_label_set_text(
			title,windows[index].title[0]?windows[index].title:gui_i18n_tr("App")
		);
		lv_obj_set_width(title,LV_PCT(100));
		lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
		lv_obj_align(title,LV_ALIGN_BOTTOM_LEFT,0,-18);
		snprintf(
			size_text,sizeof(size_text),"%ux%u",
			(unsigned)windows[index].width,(unsigned)windows[index].height
		);
		lv_label_set_text(subtitle,size_text);
		lv_obj_set_style_text_color(subtitle,state->theme.muted,0);
		lv_obj_align(subtitle,LV_ALIGN_BOTTOM_LEFT,0,0);
		lv_obj_add_event_cb(
			card,shell_activate_task,LV_EVENT_CLICKED,
			(void*)(uintptr_t)windows[index].id
		);
		lv_obj_set_size(close,(int32_t)shell_prefs_scale(40,state->prefs.dpi),LV_PCT(100));
		lv_obj_set_user_data(close,(void*)(uintptr_t)windows[index].id);
		{
			lv_obj_t*x=lv_label_create(close);
			lv_label_set_text(x,"X");
			lv_obj_center(x);
		}
		lv_obj_add_event_cb(
			close,shell_close_task,LV_EVENT_CLICKED,(void*)(uintptr_t)windows[index].id
		);
		if(state->active_task==SIZE_MAX&&(windows[index].flags&WINDOW_STATE_FOCUSED))
			state->active_task=index;
	}
	desktop_shell_task_preview_cache_finish(&state->task_previews);
	if(state->active_task==SIZE_MAX&&count)state->active_task=0;
	if(state->active_task<count){
		const struct wm_window_info*active=&windows[state->active_task];
		strncpy(
			state->active_title,active->title[0]?active->title:"App",
			sizeof(state->active_title)-1
		);
		state->active_title[sizeof(state->active_title)-1]=0;
		state->active_window_id=active->id;
	}
	if(!count){
		lv_obj_t*empty=lv_label_create(state->mobile_workspace);
		lv_label_set_text(empty,gui_i18n_tr("No open applications"));
		lv_obj_center(empty);
	}
	free(windows);
}

static void shell_build_mobile_app(shell_state*state){
	shell_clear_children(state->mobile_workspace);
	state->search_field=NULL;
	state->mobile_app_label=NULL;
	state->mobile_app_grid=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_TRANSP,0);
}

static void shell_refresh_mobile_nav(shell_state*state){
	lv_obj_t*child;
	size_t index=0;
	if(!state->mobile_nav)return;
	if(state->prefs.nav==SHELL_PREFS_NAV_GESTURES)return;
	while((child=lv_obj_get_child(state->mobile_nav,(int32_t)index))){
		lv_obj_t*text=lv_obj_get_child(child,0);
		bool active=(index==1&&state->mobile_view==SHELL_MOBILE_HOME)||
			(index==2&&state->mobile_view==SHELL_MOBILE_TASKS);
		if(active){
			lv_obj_set_style_bg_color(child,state->theme.accent,0);
			if(text)lv_obj_set_style_text_color(text,state->theme.accent_text,0);
		}else{
			lv_obj_set_style_bg_color(child,state->theme.surface,0);
			if(text)lv_obj_set_style_text_color(text,state->theme.foreground,0);
		}
		index++;
	}
}

static void shell_refresh_mobile_workspace(shell_state*state){
	if(state->mobile_view==SHELL_MOBILE_HOME)shell_build_mobile_home(state);
	else if(state->mobile_view==SHELL_MOBILE_TASKS)shell_build_mobile_tasks(state);
	else shell_build_mobile_app(state);
	shell_refresh_mobile_nav(state);
	shell_refresh_status_bar(state);
}

static uint64_t shell_task_signature(
	const struct wm_window_info*windows,size_t count
){
	const unsigned char*bytes;
	uint64_t signature=UINT64_C(1469598103934665603);
	signature^=(uint64_t)count;
	signature*=UINT64_C(1099511628211);
	for(size_t index=0;index<count;index++){
		struct wm_window_info stable=windows[index];
		stable.frame=0;
		bytes=(const unsigned char*)&stable;
		for(size_t offset=0;offset<sizeof(stable);offset++){
			signature^=bytes[offset];
			signature*=UINT64_C(1099511628211);
		}
	}
	return signature;
}

static bool shell_refresh_tasks(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint64_t signature;
	if(!state||!state->socket_path)return false;
	if(state->ui_mode==SHELL_MODE_DESKTOP&&shell_sync_desktops(state)<0)
		return false;
	if(shell_list_windows(state->socket_path,&windows,&count)<0)return false;
	signature=shell_task_signature(windows,count);
	free(windows);
	if(state->task_signature_valid&&state->task_signature==signature)return false;
	state->task_signature=signature;
	state->task_signature_valid=true;
	shell_chrome_dirty=true;
	return true;
}

static bool shell_update_clock(shell_state*state){
	const char*shown;
	if(!state||!state->clock_label)return false;
	shell_refresh_clock_text();
	if(state->ui_mode!=SHELL_MODE_MOBILE)return false;
	shown=lv_label_get_text(state->clock_label);
	if(shown&&!strcmp(shown,shell_clock_text))return false;
	lv_label_set_text(state->clock_label,shell_clock_text);
	return true;
}

static void shell_layout_status_chrome(shell_state*state,lv_obj_t*brand){
	bool cutout=state->prefs.cutout_w&&state->prefs.cutout_h;
	bool cutout_right=false;
	int32_t pad=(int32_t)shell_prefs_scale(8,state->prefs.dpi);
	if(cutout){
		int32_t center=state->prefs.cutout_x+(int32_t)(state->prefs.cutout_w/2);
		cutout_right=center>=(int32_t)(state->width/2);
	}
	if(cutout&&cutout_right){
		lv_obj_align(state->clock_label,LV_ALIGN_LEFT_MID,pad,0);
		lv_obj_align(brand,LV_ALIGN_RIGHT_MID,-pad,0);
		lv_obj_align(state->status_icons,LV_ALIGN_LEFT_MID,pad+56,0);
		lv_obj_align(state->notif_badge,LV_ALIGN_RIGHT_MID,-(pad+56),0);
	}else if(cutout){
		lv_obj_align(state->clock_label,LV_ALIGN_RIGHT_MID,-pad,0);
		lv_obj_align(brand,LV_ALIGN_LEFT_MID,pad,0);
		lv_obj_align(state->status_icons,LV_ALIGN_LEFT_MID,pad+56,0);
		lv_obj_align(state->notif_badge,LV_ALIGN_RIGHT_MID,-(pad+56),0);
	}else{
		lv_obj_align(brand,LV_ALIGN_LEFT_MID,pad,0);
		lv_obj_align(state->status_icons,LV_ALIGN_LEFT_MID,pad+56,0);
		lv_obj_align(state->notif_badge,LV_ALIGN_RIGHT_MID,-(pad+64),0);
		lv_obj_align(state->clock_label,LV_ALIGN_RIGHT_MID,-pad,0);
	}
}

static void shell_build_mobile_nav_buttons(shell_state*state){
	if(!state->mobile_nav||state->prefs.nav==SHELL_PREFS_NAV_GESTURES)return;
	shell_clear_children(state->mobile_nav);
	lv_obj_set_flex_flow(state->mobile_nav,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_all(
		state->mobile_nav,(int32_t)shell_prefs_scale(4,state->prefs.dpi),0
	);
	shell_create_nav_button(state->mobile_nav,gui_i18n_tr("Back"),shell_nav_back,false);
	shell_create_nav_button(
		state->mobile_nav,gui_i18n_tr("Home"),shell_nav_home,
		state->mobile_view==SHELL_MOBILE_HOME
	);
	shell_create_nav_button(
		state->mobile_nav,gui_i18n_tr("Tasks"),shell_nav_tasks,
		state->mobile_view==SHELL_MOBILE_TASKS
	);
	shell_refresh_mobile_nav(state);
}

static void shell_build_mobile_ui(shell_state*state,lv_obj_t*screen){
	uint32_t workspace_y;
	uint32_t workspace_h,shade_height,shade_limit;
	lv_obj_t*brand;
	shell_update_safe_area(state);
	workspace_y=state->status_h;
	workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1;
	shade_limit=state->height>workspace_y?state->height-workspace_y:0;
	shade_height=workspace_h<160U?160U:workspace_h;
	if(shade_height>shade_limit)shade_height=shade_limit;
	if(shade_height>INT32_MAX)shade_height=INT32_MAX;
	state->shade_height=(int32_t)shade_height;
	state->mobile_status=lv_obj_create(screen);
	lv_obj_set_size(
		state->mobile_status,(int32_t)state->width,(int32_t)state->status_h
	);
	lv_obj_align(state->mobile_status,LV_ALIGN_TOP_LEFT,0,0);
	shell_style_panel(state->mobile_status);
	lv_obj_set_style_pad_all(state->mobile_status,0,0);
	lv_obj_add_flag(state->mobile_status,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_status,shell_status_event,LV_EVENT_ALL,NULL);
	brand=lv_label_create(state->mobile_status);
	aux_lv_label_setup_ttf(brand,aux_lv_font_normal(),48,"Aux");
	state->status_icons=lv_label_create(state->mobile_status);
	aux_lv_label_setup_ttf(state->status_icons,aux_lv_font_small(),80,"");
	lv_obj_set_style_text_color(state->status_icons,state->theme.muted,0);
	state->notif_badge=lv_label_create(state->mobile_status);
	aux_lv_label_setup_ttf(state->notif_badge,aux_lv_font_small(),32,"");
	lv_obj_set_style_text_color(state->notif_badge,state->theme.accent,0);
	state->clock_label=lv_label_create(state->mobile_status);
	aux_lv_label_setup_ttf(state->clock_label,aux_lv_font_normal(),64,"--:--");
	shell_harden_chrome(state->mobile_status);
	shell_layout_status_chrome(state,brand);
	state->mobile_nav=lv_obj_create(screen);
	lv_obj_set_size(state->mobile_nav,(int32_t)state->width,(int32_t)state->nav_h);
	lv_obj_align(state->mobile_nav,LV_ALIGN_BOTTOM_LEFT,0,0);
	shell_style_panel(state->mobile_nav);
	lv_obj_set_style_pad_all(state->mobile_nav,0,0);
	lv_obj_add_flag(state->mobile_nav,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_nav,shell_gesture_event,LV_EVENT_ALL,NULL);
	shell_harden_chrome(state->mobile_nav);
	if(state->prefs.nav==SHELL_PREFS_NAV_GESTURES){
		lv_obj_t*indicator=lv_obj_create(state->mobile_nav);
		lv_obj_set_size(
			indicator,
			(int32_t)shell_prefs_scale(96,state->prefs.dpi),
			(int32_t)shell_prefs_scale(4,state->prefs.dpi)
		);
		lv_obj_set_style_bg_color(indicator,state->theme.muted,0);
		lv_obj_set_style_radius(indicator,2,0);
		lv_obj_set_style_border_width(indicator,0,0);
		lv_obj_center(indicator);
	}else shell_build_mobile_nav_buttons(state);
	state->mobile_workspace=lv_obj_create(screen);
	lv_obj_set_size(state->mobile_workspace,(int32_t)state->width,(int32_t)workspace_h);
	lv_obj_align(state->mobile_workspace,LV_ALIGN_TOP_LEFT,0,(int32_t)workspace_y);
	lv_obj_set_style_bg_color(state->mobile_workspace,state->theme.background,0);
	lv_obj_set_style_border_width(state->mobile_workspace,0,0);
	lv_obj_set_style_pad_all(
		state->mobile_workspace,(int32_t)shell_prefs_scale(8,state->prefs.dpi),0
	);
	lv_obj_clear_flag(state->mobile_workspace,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scrollbar_mode(state->mobile_workspace,LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_flag(state->mobile_workspace,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_workspace,shell_gesture_event,LV_EVENT_ALL,NULL);
	shell_harden_chrome(state->mobile_workspace);
	state->mobile_shade=lv_obj_create(screen);
	lv_obj_set_size(
		state->mobile_shade,(int32_t)state->width,state->shade_height
	);
	lv_obj_align(state->mobile_shade,LV_ALIGN_TOP_LEFT,0,-(int32_t)state->shade_height);
	lv_obj_set_style_bg_color(state->mobile_shade,state->theme.surface,0);
	lv_obj_set_style_bg_opa(state->mobile_shade,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(state->mobile_shade,0,0);
	lv_obj_set_style_pad_all(state->mobile_shade,10,0);
	lv_obj_set_flex_flow(state->mobile_shade,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(state->mobile_shade,8,0);
	lv_obj_add_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
	shell_filter_apps(state);
	shell_refresh_mobile_workspace(state);
	shell_refresh_shade(state);
	shell_refresh_status_bar(state);
	shell_update_clock(state);
	lv_obj_move_foreground(state->mobile_status);
	lv_obj_move_foreground(state->mobile_nav);
	lv_obj_move_foreground(state->mobile_shade);
}

static void shell_refresh_desktop_shortcut_widgets(shell_state*state){
	uint32_t count;
	if(!state||!state->desktop_dock)return;
	count=lv_obj_get_child_count(state->desktop_dock);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*button=lv_obj_get_child(state->desktop_dock,index);
		lv_obj_t*icon_tile=lv_obj_get_child(button,0);
		bool selected=state->desktop_shortcut_layout.page.first+index==
			state->desktop_shortcut_selection;
		const char*program=(const char*)lv_obj_get_user_data(button);
		lv_color_t icon_color=shell_app_color(program,state->theme.accent);
		if(!icon_tile)continue;
		lv_obj_set_style_bg_color(
			button,selected?state->theme.accent:state->theme.surface_alt,0
		);
		lv_obj_set_style_bg_opa(button,selected?LV_OPA_20:LV_OPA_TRANSP,0);
		lv_obj_set_style_border_color(
			icon_tile,selected?lv_color_lighten(icon_color,LV_OPA_20):
			lv_color_mix(lv_color_white(),icon_color,LV_OPA_20),0
		);
		lv_obj_set_style_border_width(icon_tile,selected?2:1,0);
		lv_obj_set_style_shadow_width(icon_tile,0,0);
		lv_obj_set_style_shadow_opa(icon_tile,LV_OPA_TRANSP,0);
		if(lv_obj_get_child_count(button)>1){
			lv_obj_t*label=lv_obj_get_child(button,1);
			lv_obj_set_style_text_color(
				label,selected?state->theme.foreground:
				lv_color_mix(state->theme.foreground,state->theme.muted,LV_OPA_70),0
			);
		}
	}
}

static int shell_build_desktop_shortcut_widgets(shell_state*state,lv_obj_t*screen){
	desktop_shell_shortcut_layout layout;
	lv_obj_t*workspace,*dock;
	uint64_t dock_width;
	if(!state||!screen){errno=EINVAL;return -1;}
	layout=desktop_shell_shortcut_layout_make(
		0,(int32_t)SHELL_PANEL_HEIGHT,state->width,
		state->height>SHELL_PANEL_HEIGHT?state->height-SHELL_PANEL_HEIGHT:0,
		state->apps.count,state->desktop_shortcut_page
	);
	state->desktop_shortcut_layout=layout;
	if(!layout.page.shown||layout.rows!=1U||!layout.columns)return 0;
	dock_width=(uint64_t)layout.columns*layout.tile_width+
		(uint64_t)(layout.columns-1U)*layout.horizontal_gap+
		(uint64_t)SHELL_DOCK_PADDING_X*2U;
	if(dock_width>INT32_MAX)return 0;
	workspace=lv_obj_create(screen);
	if(!workspace)return 0;
	lv_obj_set_size(
		workspace,(int32_t)state->width,
		state->height>SHELL_PANEL_HEIGHT?
			(int32_t)(state->height-SHELL_PANEL_HEIGHT):1
	);
	lv_obj_align(workspace,LV_ALIGN_TOP_LEFT,0,(int32_t)SHELL_PANEL_HEIGHT);
	lv_obj_set_style_bg_opa(workspace,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(workspace,0,0);
	lv_obj_set_style_pad_all(workspace,0,0);
	lv_obj_clear_flag(workspace,LV_OBJ_FLAG_SCROLLABLE);
	shell_harden_chrome(workspace);
	dock=lv_obj_create(workspace);
	if(!dock){lv_obj_delete(workspace);return 0;}
	state->desktop_workspace=workspace;
	state->desktop_dock=dock;
	lv_obj_set_size(
		dock,(int32_t)dock_width,
		(int32_t)(layout.tile_height+SHELL_DOCK_PADDING_Y*2U)
	);
	lv_obj_align(dock,LV_ALIGN_BOTTOM_MID,0,-SHELL_DOCK_BOTTOM_GAP);
	lv_obj_set_style_bg_color(dock,state->theme.surface,0);
	lv_obj_set_style_bg_opa(dock,LV_OPA_COVER,0);
	lv_obj_set_style_border_color(dock,state->theme.surface_alt,0);
	lv_obj_set_style_border_width(dock,2,0);
	lv_obj_set_style_radius(dock,SHELL_DOCK_RADIUS,0);
	lv_obj_set_style_shadow_width(dock,0,0);
	lv_obj_set_style_pad_all(dock,(int32_t)SHELL_DOCK_PADDING_Y,0);
	lv_obj_set_style_pad_left(dock,(int32_t)SHELL_DOCK_PADDING_X,0);
	lv_obj_set_style_pad_right(dock,(int32_t)SHELL_DOCK_PADDING_X,0);
	lv_obj_set_style_pad_column(dock,(int32_t)layout.horizontal_gap,0);
	lv_obj_set_flex_flow(dock,LV_FLEX_FLOW_ROW);
	shell_harden_chrome(dock);
	for(size_t slot=0;slot<layout.page.shown;slot++){
		size_t index=layout.page.first+slot;
		const desktop_shell_launcher_app*app=&state->apps.items[index];
		const lv_image_dsc_t*icon=shell_icon_for_program(app->program);
		lv_obj_t*button=lv_button_create(dock);
		lv_obj_t*icon_tile,*image,*label;
		if(!button){
			lv_obj_delete(workspace);
			state->desktop_workspace=NULL;
			state->desktop_dock=NULL;
			return 0;
		}
		lv_obj_set_size(button,(int32_t)layout.tile_width,(int32_t)layout.tile_height);
		lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
		lv_obj_set_style_bg_color(button,state->theme.surface_alt,LV_STATE_HOVERED);
		lv_obj_set_style_bg_opa(button,LV_OPA_70,LV_STATE_HOVERED);
		lv_obj_set_style_bg_color(button,state->theme.accent,LV_STATE_PRESSED);
		lv_obj_set_style_bg_opa(button,LV_OPA_30,LV_STATE_PRESSED);
		lv_obj_set_style_border_width(button,0,0);
		lv_obj_set_style_radius(button,12,0);
		lv_obj_set_style_shadow_width(button,0,0);
		lv_obj_set_style_pad_all(button,0,0);
		lv_obj_set_style_pad_row(button,0,0);
		lv_obj_set_flex_flow(button,LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(
			button,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
		lv_obj_set_user_data(button,(void*)app->program);
		shell_harden_chrome(button);
		icon_tile=lv_obj_create(button);
		if(!icon_tile){
			lv_obj_delete(workspace);
			state->desktop_workspace=NULL;
			state->desktop_dock=NULL;
			return 0;
		}
		lv_obj_set_size(icon_tile,(int32_t)SHELL_SHORTCUT_ICON_SIZE,(int32_t)SHELL_SHORTCUT_ICON_SIZE);
		lv_obj_set_style_bg_color(
			icon_tile,shell_app_color(app->program,state->theme.accent),0
		);
		lv_obj_set_style_bg_opa(icon_tile,LV_OPA_COVER,0);
		lv_obj_set_style_border_width(icon_tile,1,0);
		lv_obj_set_style_radius(icon_tile,12,0);
		lv_obj_set_style_pad_all(icon_tile,0,0);
		lv_obj_set_style_shadow_width(icon_tile,0,0);
		shell_harden_chrome(icon_tile);
		if(icon){
			image=lv_image_create(icon_tile);
			lv_image_set_src(image,icon);
			lv_obj_set_size(image,30,30);
			lv_image_set_inner_align(image,LV_IMAGE_ALIGN_CENTER);
			lv_obj_center(image);
			lv_obj_clear_flag(image,LV_OBJ_FLAG_CLICKABLE);
		}else{
			lv_obj_t*glyph=lv_label_create(icon_tile);
			aux_lv_label_setup_ttf(
				glyph,aux_lv_font_normal(),24,shell_app_glyph(app->program)
			);
			lv_obj_set_style_text_color(glyph,lv_color_white(),0);
			lv_obj_center(glyph);
		}
		label=lv_label_create(button);
		aux_lv_label_setup_ttf(label,aux_lv_font_normal(),(int32_t)layout.tile_width-8,app->name);
		lv_label_set_long_mode(label,LV_LABEL_LONG_WRAP);
		lv_obj_set_height(label,40);
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_text_color(label,state->theme.foreground,0);
		lv_obj_set_style_pad_top(label,2,0);
		lv_obj_clear_flag(label,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(button,shell_launch,LV_EVENT_CLICKED,(void*)app->program);
	}
	shell_refresh_desktop_shortcut_widgets(state);
	return 0;
}

static void shell_build_desktop_ui(shell_state*state,lv_obj_t*screen){
	lv_obj_t*top,*apps_btn,*session,*clock_box;
	top=lv_obj_create(screen);
	lv_obj_set_size(top,(int32_t)state->width,(int32_t)SHELL_PANEL_HEIGHT);
	lv_obj_align(top,LV_ALIGN_TOP_LEFT,0,0);
	shell_style_panel(top);
	lv_obj_set_style_border_color(top,state->theme.border,0);
	lv_obj_set_style_border_width(top,1,0);
	lv_obj_set_style_border_side(top,LV_BORDER_SIDE_BOTTOM,0);
	lv_obj_set_style_shadow_color(top,lv_color_black(),0);
	lv_obj_set_style_shadow_width(top,8,0);
	lv_obj_set_style_shadow_opa(top,LV_OPA_20,0);
	lv_obj_set_style_shadow_offset_y(top,3,0);
	shell_harden_chrome(top);
	lv_obj_set_flex_flow(top,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		top,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_all(top,4,0);
	lv_obj_set_style_pad_column(top,6,0);
	state->desktop_top=top;
	state->desktop_workspace=NULL;
	state->desktop_dock=NULL;
	state->desktop_session=NULL;
	state->desktop_clock_box=NULL;
	apps_btn=lv_button_create(top);
	lv_obj_set_size(apps_btn,80,30);
	shell_style_desktop_top_button(apps_btn,&state->theme,false);
	shell_harden_chrome(apps_btn);
	lv_obj_remove_flag(apps_btn,LV_OBJ_FLAG_CLICK_FOCUSABLE);
	lv_obj_set_flex_flow(apps_btn,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		apps_btn,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_column(apps_btn,4,0);
	{
		lv_obj_t*apps_icon=lv_label_create(apps_btn);
		lv_obj_t*apps_label=lv_label_create(apps_btn);
		aux_lv_label_setup_ttf(apps_icon,aux_lv_font_small(),16,LV_SYMBOL_LIST);
		aux_lv_label_setup_ttf(apps_label,aux_lv_font_normal(),48,gui_i18n_tr("Apps"));
		lv_obj_set_style_text_color(apps_icon,state->theme.accent_text,0);
		lv_obj_set_style_text_color(apps_label,state->theme.accent_text,0);
	}
	lv_obj_add_event_cb(apps_btn,shell_toggle_launcher,LV_EVENT_CLICKED,NULL);
	lv_obj_set_style_bg_color(apps_btn,state->theme.accent,LV_STATE_PRESSED);
	state->desktop_apps=apps_btn;
	state->task_bar=lv_obj_create(top);
	lv_obj_set_flex_grow(state->task_bar,1);
	lv_obj_set_height(state->task_bar,LV_PCT(100));
	lv_obj_set_style_bg_opa(state->task_bar,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(state->task_bar,0,0);
	lv_obj_set_style_pad_top(state->task_bar,0,0);
	lv_obj_set_style_pad_bottom(state->task_bar,0,0);
	lv_obj_set_flex_flow(state->task_bar,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		state->task_bar,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_left(state->task_bar,6,0);
	lv_obj_set_style_pad_column(state->task_bar,4,0);
	shell_harden_chrome(state->task_bar);
	session=lv_button_create(top);
	if(session){
		lv_obj_set_size(session,(int32_t)SHELL_PANEL_SESSION_WIDTH,30);
		shell_style_desktop_top_button(session,&state->theme,false);
		{
			lv_obj_t*label=lv_label_create(session);
			aux_lv_label_setup_ttf(label,aux_lv_font_normal(),32,LV_SYMBOL_POWER);
			lv_obj_set_style_text_color(label,state->theme.foreground,0);
			lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
			lv_obj_center(label);
		}
		lv_obj_add_event_cb(session,shell_show_session_menu_event,LV_EVENT_CLICKED,NULL);
	}
	state->desktop_session=session;
	clock_box=lv_obj_create(top);
	if(clock_box){
		lv_obj_set_size(clock_box,(int32_t)SHELL_PANEL_CLOCK_WIDTH,30);
		lv_obj_set_style_bg_color(clock_box,state->theme.surface_alt,0);
		lv_obj_set_style_bg_opa(clock_box,LV_OPA_70,0);
		lv_obj_set_style_border_color(
			clock_box,lv_color_mix(lv_color_white(),state->theme.border,LV_OPA_20),0
		);
		lv_obj_set_style_border_width(clock_box,1,0);
		lv_obj_set_style_radius(clock_box,8,0);
		lv_obj_set_style_pad_all(clock_box,0,0);
		shell_harden_chrome(clock_box);
		state->clock_label=lv_label_create(clock_box);
	}else state->clock_label=lv_label_create(top);
	state->desktop_clock_box=clock_box;
	aux_lv_label_setup_ttf(
		state->clock_label,aux_lv_font_normal(),SHELL_PANEL_CLOCK_WIDTH,"--:--"
	);
	lv_obj_set_style_text_color(state->clock_label,state->theme.foreground,0);
	lv_obj_set_style_text_align(state->clock_label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_center(state->clock_label);
	state->launcher=NULL;
	state->desktop_shortcut_layout=(desktop_shell_shortcut_layout){0};
	state->desktop_shortcut_restore=true;
	shell_filter_apps(state);
	(void)shell_build_desktop_shortcut_widgets(state,screen);
	shell_refresh_desktop_top_widgets(state);
	/* Create launcher widgets on first open; keeps desktop --once fast. */
	shell_refresh_tasks(state);
	shell_update_clock(state);
}

static int shell_build_ui(shell_state*state){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(state->window);
	struct window_ioctl_info info;
	if(!screen){errno=EINVAL;return -1;}
	if(gui_window_client_get_info(aux_lv_window_client(state->window),&info)<0)return -1;
	state->width=info.width;
	state->height=info.height;
	if(shell_sync_desktops(state)<0)return -1;
	shell_resolve_mode(state);
	shell_apply_theme(state);
	shell_update_safe_area(state);
	state->mobile_status=NULL;
	state->mobile_nav=NULL;
	state->mobile_workspace=NULL;
	state->mobile_app_label=NULL;
	state->mobile_app_grid=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	state->mobile_shade=NULL;
	state->shade_list=NULL;
	state->shade_clear=NULL;
	state->shade_session=NULL;
	memset(state->shade_quick,0,sizeof(state->shade_quick));
	memset(state->shade_notification_cards,0,sizeof(state->shade_notification_cards));
	memset(state->shade_notification_closes,0,sizeof(state->shade_notification_closes));
	state->status_icons=NULL;
	state->notif_badge=NULL;
	state->clock_label=NULL;
	state->search_field=NULL;
	state->task_bar=NULL;
	shell_destroy_desktop_launcher(state);
	state->desktop_top=NULL;
	state->desktop_apps=NULL;
	state->desktop_workspace=NULL;
	state->desktop_dock=NULL;
	state->shade_open=false;
	state->shade_dragging=false;
	state->dragging_gesture=false;
	lv_obj_clean(screen);
	lv_obj_set_style_bg_color(screen,state->theme.background,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	shell_apply_wallpaper(state,screen);
	(void)aux_lv_fonts_init();
	if(state->ui_mode==SHELL_MODE_MOBILE)shell_build_mobile_ui(state,screen);
	else shell_build_desktop_ui(state,screen);
	shell_need_ttf_apply=true;
	aux_lv_tick(16);
	aux_lv_timer_handler();
	if(aux_lv_window_present(state->window)<0)return -1;
	shell_stop_display_refresh(screen);
	if(state->ui_mode!=SHELL_MODE_MOBILE){
		shell_refresh_clock_text();
		if(shell_present_desktop_chrome(true)<0)return -1;
		shell_need_ttf_apply=false;
	}else if(shell_publish_accessibility(state)<0)return -1;
	return 0;
}

static gui_rect shell_accessibility_object_rect(lv_obj_t*object){
	lv_area_t area;
	if(!object||lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN))return (gui_rect){0};
	lv_obj_get_coords(object,&area);
	if(area.x2<area.x1||area.y2<area.y1)return (gui_rect){0};
	return (gui_rect){
		.x=area.x1,
		.y=area.y1,
		.width=(uint32_t)((int64_t)area.x2-area.x1+1),
		.height=(uint32_t)((int64_t)area.y2-area.y1+1),
	};
}

static gui_rect shell_accessibility_shortcut_rect(
	desktop_shell_shortcut_rect rect
){
	return (gui_rect){
		.x=rect.x,
		.y=rect.y,
		.width=rect.width,
		.height=rect.height,
	};
}

static int shell_accessibility_control(
	shell_state*state,desktop_shell_production_accessibility_surface_kind surface,
	uint64_t id,uint64_t parent,gui_accessibility_role role,gui_rect frame,
	const char*name,const char*value,const char*description,uint32_t node_state,
	uint32_t actions,gui_accessibility_action command_action,
	desktop_shell_production_accessibility_command_kind command,uint64_t command_value
){
	desktop_shell_production_accessibility_node node={
		.id=id,
		.parent_id=parent,
		.role=role,
		.state=node_state,
		.actions=actions,
		.frame=frame,
		.name=name,
		.value=value,
		.description=description,
		.command_action=command_action,
		.command={.kind=command,.value=command_value},
	};
	return desktop_shell_production_accessibility_add(
		&state->accessibility,surface,&node
	);
}

static int shell_accessibility_page(
	shell_state*state,desktop_shell_production_accessibility_surface_kind surface,
	uint64_t parent,uint64_t previous_id,uint64_t page_id,uint64_t next_id,
	const desktop_shell_launcher_page*page,gui_rect previous,gui_rect indicator,
	gui_rect next,const char*description,
	desktop_shell_production_accessibility_command_kind previous_command,
	desktop_shell_production_accessibility_command_kind next_command
){
	const uint32_t actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	char value[32];
	if(!page||page->page_count<2)return 0;
	if(shell_accessibility_control(
		state,surface,previous_id,parent,GUI_ACCESSIBILITY_ROLE_BUTTON,previous,
		"Previous page",NULL,description,
		page->page?0:GUI_ACCESSIBILITY_STATE_DISABLED,actions,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,previous_command,0
	)<0)return -1;
	if(indicator.width&&indicator.height){
		(void)snprintf(value,sizeof(value),"%zu of %zu",page->page+1U,page->page_count);
		if(shell_accessibility_control(
			state,surface,page_id,parent,GUI_ACCESSIBILITY_ROLE_LABEL,indicator,
			"Page",value,description,GUI_ACCESSIBILITY_STATE_READ_ONLY,0,
			GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)return -1;
	}
	return shell_accessibility_control(
		state,surface,next_id,parent,GUI_ACCESSIBILITY_ROLE_BUTTON,next,
		"Next page",NULL,description,
		page->page+1U<page->page_count?0:GUI_ACCESSIBILITY_STATE_DISABLED,
		actions,GUI_ACCESSIBILITY_ACTION_ACTIVATE,next_command,0
	);
}

static int shell_publish_desktop_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	gui_window_client*client=aux_lv_window_client(state->window);
	struct window_ioctl_info info;
	struct wm_window_info*windows=NULL;
	desktop_shell_tab_layout tabs;
	shell_taskbar_layout tasks;
	gui_rect panel,workspace,clock,session,tasks_frame;
	char task_page[32];
	size_t count=0,selected=SIZE_MAX;
	int result=-1;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	panel=(gui_rect){
		.width=info.width,
		.height=info.height<SHELL_PANEL_HEIGHT?info.height:SHELL_PANEL_HEIGHT,
	};
	workspace=(gui_rect){
		.y=(int32_t)panel.height,
		.width=info.width,
		.height=info.height-panel.height,
	};
	tabs=shell_desktop_tabs_layout(info.width);
	clock=(gui_rect){
		.x=info.width>SHELL_PANEL_CLOCK_WIDTH?
			(int32_t)(info.width-SHELL_PANEL_CLOCK_WIDTH):0,
		.y=6,
		.width=info.width>SHELL_PANEL_CLOCK_WIDTH?
			SHELL_PANEL_CLOCK_WIDTH:info.width,
		.height=info.height>6U?(info.height-6U<28U?info.height-6U:28U):0,
	};
	session=shell_panel_session_rect(info.width);
	if(shell_list_windows(state->socket_path,&windows,&count)==0){
		count=shell_filter_task_windows(windows,count,shell_active_desktop_id(state));
		selected=shell_taskbar_selected(state,windows,count);
	}else count=0;
	tasks=shell_taskbar_layout_make(info.width,count,state->task_page);
	if(state->task_page_follow_active&&selected!=SIZE_MAX&&tasks.capacity){
		state->task_page=selected/tasks.capacity;
		tasks=shell_taskbar_layout_make(info.width,count,state->task_page);
		state->task_page_follow_active=false;
	}else state->task_page=tasks.page;
	(void)snprintf(
		task_page,sizeof(task_page),"Page %zu of %zu",
		tasks.page+1U,tasks.page_count?:1U
	);
	tasks_frame=(gui_rect){
		.x=tasks.x,
		.y=0,
		.width=info.width>(uint32_t)tasks.x+tabs.right_reserve?
			info.width-(uint32_t)tasks.x-tabs.right_reserve:0,
		.height=panel.height,
	};
	if(desktop_shell_production_accessibility_begin(
		&state->accessibility,surface,info.width,info.height,"Desktop Shell","Desktop"
	)<0)goto out;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_PANEL_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		panel,"Desktop panel",NULL,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)goto out;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_APPS_CONTROL_ID,
		DESKTOP_SHELL_PRODUCTION_PANEL_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		(gui_rect){.x=8,.y=6,.width=72,.height=28},"Applications",NULL,NULL,
		state->launcher_open?GUI_ACCESSIBILITY_STATE_EXPANDED:0,focus_activate,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER,0
	)<0)goto out;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_DESKTOPS_ID,
		DESKTOP_SHELL_PRODUCTION_PANEL_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		(gui_rect){
			.x=tabs.x,
			.y=0,
			.width=tabs.end_x>tabs.x?(uint32_t)(tabs.end_x-tabs.x):0,
			.height=panel.height,
		},"Virtual desktops",NULL,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)goto out;
	for(size_t slot=0;slot<tabs.shown;slot++){
		size_t index=tabs.first+slot;
		char name[32];
		if(index>=state->desktops.count)break;
		(void)snprintf(name,sizeof(name),"Desktop %zu",index+1U);
		if(shell_accessibility_control(
			state,surface,desktop_shell_production_accessibility_desktop_id(
				state->desktops.items[index]
			),DESKTOP_SHELL_PRODUCTION_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tabs.x+(int32_t)(slot*tabs.stride),
				.y=6,
				.width=tabs.item_width,
				.height=28,
			},name,NULL,NULL,index==state->active_desktop?
				GUI_ACCESSIBILITY_STATE_SELECTED:0,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_DESKTOP,index
		)<0)goto out;
	}
	if(tabs.paged){
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_DESKTOP_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){.x=tabs.previous_x,.y=6,.width=tabs.page_width,.height=28},
			"Previous desktop page",NULL,NULL,
			tabs.page?0:GUI_ACCESSIBILITY_STATE_DISABLED,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_DESKTOP_PREVIOUS,0
		)<0)goto out;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_DESKTOP_NEXT_ID,
			DESKTOP_SHELL_PRODUCTION_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){.x=tabs.next_x,.y=6,.width=tabs.page_width,.height=28},
			"Next desktop page",NULL,NULL,
			tabs.page+1U<tabs.page_count?0:GUI_ACCESSIBILITY_STATE_DISABLED,
			focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_DESKTOP_NEXT,0
		)<0)goto out;
	}
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_TASKS_ID,
		DESKTOP_SHELL_PRODUCTION_PANEL_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		tasks_frame,"Open windows",task_page,NULL,0,0,
		GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)goto out;
	for(size_t slot=0;slot<tasks.shown;slot++){
		size_t index=tasks.first+slot;
		const char*title=windows[index].title[0]?windows[index].title:"App";
		if(shell_accessibility_control(
			state,surface,desktop_shell_production_accessibility_task_id(
				windows[index].id
			),DESKTOP_SHELL_PRODUCTION_TASKS_ID,GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			(gui_rect){
				.x=tasks.x+(int32_t)(slot*tasks.stride),
				.y=6,
				.width=tasks.item_width,
				.height=28,
			},title,NULL,NULL,index==selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,
			focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_TASK,windows[index].id
		)<0)goto out;
	}
	if(tasks.paged){
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASK_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tasks.previous_x,.y=6,
				.width=SHELL_TASK_PAGE_WIDTH,.height=28,
			},"Previous task page",NULL,NULL,
			tasks.page?0:GUI_ACCESSIBILITY_STATE_DISABLED,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_PREVIOUS,0
		)<0)goto out;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASK_NEXT_ID,
			DESKTOP_SHELL_PRODUCTION_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tasks.next_x,.y=6,
				.width=SHELL_TASK_PAGE_WIDTH,.height=28,
			},"Next task page",NULL,NULL,
			tasks.page+1U<tasks.page_count?0:GUI_ACCESSIBILITY_STATE_DISABLED,
			focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_NEXT,0
		)<0)goto out;
	}
	if(!state->launcher_open){
		const desktop_shell_shortcut_layout*layout=&state->desktop_shortcut_layout;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_SHORTCUTS_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LIST,
			workspace,"Desktop applications",NULL,NULL,0,0,
			GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)goto out;
		for(size_t slot=0;slot<layout->page.shown;slot++){
			size_t index=layout->page.first+slot;
			if(index>=state->apps.count)break;
			if(shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_app_id(index),
				DESKTOP_SHELL_PRODUCTION_SHORTCUTS_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_shortcut_rect(
					desktop_shell_shortcut_layout_rect(layout,index)
				),state->apps.items[index].name,NULL,state->apps.items[index].program,
				index==state->desktop_shortcut_selection?
					GUI_ACCESSIBILITY_STATE_SELECTED:0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,index
			)<0)goto out;
		}
		if(shell_accessibility_page(
			state,surface,DESKTOP_SHELL_PRODUCTION_SHORTCUTS_ID,
			DESKTOP_SHELL_PRODUCTION_SHORTCUT_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_SHORTCUT_PAGE_ID,
			DESKTOP_SHELL_PRODUCTION_SHORTCUT_NEXT_ID,&layout->page,
			shell_accessibility_shortcut_rect(layout->previous),
			shell_accessibility_shortcut_rect(layout->indicator),
			shell_accessibility_shortcut_rect(layout->next),"Desktop applications",
			DESKTOP_SHELL_PRODUCTION_COMMAND_SHORTCUT_PREVIOUS,
			DESKTOP_SHELL_PRODUCTION_COMMAND_SHORTCUT_NEXT
		)<0)goto out;
	}
	if(session.width&&shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_SESSION_ID,
		DESKTOP_SHELL_PRODUCTION_PANEL_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		session,"Power",NULL,"Open session controls",0,focus_activate,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU,0
	)<0)goto out;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_CLOCK_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LABEL,
		clock,"Clock",shell_clock_text,NULL,GUI_ACCESSIBILITY_STATE_READ_ONLY,0,
		GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)goto out;
	result=desktop_shell_production_accessibility_publish(
		&state->accessibility,surface,client
	);
out:
	free(windows);
	return result;
}

static int shell_publish_launcher_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	gui_window_client*client;
	struct window_ioctl_info info;
	char page_value[32];
	if(!state->launcher_window||!state->launcher_open)return 0;
	client=aux_lv_window_client(state->launcher_window);
	if(gui_window_client_get_info(client,&info)<0)return -1;
	(void)snprintf(
		page_value,sizeof(page_value),"%zu of %zu",
		state->launcher_layout.page.page+1U,
		state->launcher_layout.page.page_count?:1U
	);
	if(desktop_shell_production_accessibility_begin(
		&state->accessibility,surface,info.width,info.height,
		"Apps Launcher",page_value
	)<0)return -1;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_LAUNCHER_SEARCH_ID,
			DESKTOP_SHELL_PRODUCTION_LAUNCHER_WINDOW_ID,
			GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,state->launcher_layout.query,
			"Application search",desktop_shell_search_query_text(state->search_query),
			NULL,0,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
		GUI_ACCESSIBILITY_ACTION_FOCUS,
		DESKTOP_SHELL_PRODUCTION_COMMAND_FOCUS_SEARCH,0
	)<0)return -1;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_LAUNCHER_APPS_ID,
		DESKTOP_SHELL_PRODUCTION_LAUNCHER_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		(gui_rect){.width=info.width,.height=info.height},"Applications",
		page_value,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	for(size_t index=0;index<shell_launcher_tile_count;index++){
		const shell_launcher_tile*tile=&shell_launcher_tiles[index];
		if(tile->app_index>=state->apps.count)continue;
		if(shell_accessibility_control(
			state,surface,desktop_shell_production_accessibility_app_id(
				tile->app_index
			),DESKTOP_SHELL_PRODUCTION_LAUNCHER_APPS_ID,
			GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			(gui_rect){
				.x=tile->x,.y=tile->y,
				.width=tile->w>0?(uint32_t)tile->w:0,
				.height=tile->h>0?(uint32_t)tile->h:0,
			},state->apps.items[tile->app_index].name,NULL,
			state->apps.items[tile->app_index].program,
			tile->app_index==shell_launcher_selected_app(state)?
				GUI_ACCESSIBILITY_STATE_SELECTED:0,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,tile->app_index
		)<0)return -1;
	}
	if(shell_accessibility_page(
		state,surface,DESKTOP_SHELL_PRODUCTION_LAUNCHER_APPS_ID,
		DESKTOP_SHELL_PRODUCTION_LAUNCHER_PREVIOUS_ID,
		DESKTOP_SHELL_PRODUCTION_LAUNCHER_PAGE_ID,
		DESKTOP_SHELL_PRODUCTION_LAUNCHER_NEXT_ID,&state->launcher_layout.page,
		state->launcher_layout.previous,state->launcher_layout.indicator,
		state->launcher_layout.next,"Applications",
		DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_PREVIOUS,
		DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_NEXT
	)<0)return -1;
	return desktop_shell_production_accessibility_publish(
		&state->accessibility,surface,client
	);
}

static int shell_publish_mobile_shade_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	const uint32_t focus_toggle=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE);
	static const char*names[]={"WiFi","Bluetooth","Mute","Theme"};
	static const desktop_shell_production_accessibility_command_kind commands[]={
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_BLUETOOTH,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_MUTE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_CYCLE_THEME,
	};
	bool checked[]={state->qs_wifi,state->qs_bt,state->qs_mute,false};
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_DIALOG,
		shell_accessibility_object_rect(state->mobile_shade),
		"Notification shade",NULL,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	for(size_t index=0;index<4;index++){
		bool toggle=index<3;
		if(!state->shade_quick[index])continue;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_QUICK_BASE+index,
			DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,
			toggle?GUI_ACCESSIBILITY_ROLE_CHECKBOX:GUI_ACCESSIBILITY_ROLE_BUTTON,
			shell_accessibility_object_rect(state->shade_quick[index]),names[index],
			index==3?(state->prefs.theme==SHELL_PREFS_THEME_LIGHT?"Light":"Dark"):
				(checked[index]?"On":"Off"),NULL,
			checked[index]?GUI_ACCESSIBILITY_STATE_CHECKED:0,
			toggle?focus_toggle:focus_activate,
			toggle?GUI_ACCESSIBILITY_ACTION_TOGGLE:GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			commands[index],index
		)<0)return -1;
	}
	if(state->shade_clear&&shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_CLEAR_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell_accessibility_object_rect(state->shade_clear),"Clear notifications",
		NULL,NULL,state->notifications.count?0:GUI_ACCESSIBILITY_STATE_DISABLED,
		focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_CLEAR_NOTIFICATIONS,0
	)<0)return -1;
	if(state->shade_session&&shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_SESSION_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell_accessibility_object_rect(state->shade_session),"Power",NULL,
		"Open session controls",0,focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU,0
	)<0)return -1;
	for(size_t index=0;index<state->notifications.count;index++){
		uint32_t default_action=notification_default_action(
			state->notifications.items[index].actions,
			state->notifications.items[index].action_count
		);
		if(!state->shade_notification_cards[index])continue;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_NOTIFICATION_BASE+index,
			DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
			shell_accessibility_object_rect(state->shade_notification_cards[index]),
			state->notifications.items[index].title,
			state->notifications.items[index].body,NULL,0,
			default_action==NOTIFICATION_ACTION_NONE?0:focus_activate,
			default_action==NOTIFICATION_ACTION_NONE?GUI_ACCESSIBILITY_ACTION_COUNT:
				GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			default_action==NOTIFICATION_ACTION_NONE?DESKTOP_SHELL_PRODUCTION_COMMAND_NONE:
				DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION,
			default_action==NOTIFICATION_ACTION_NONE?0:
				((uint64_t)state->notifications.items[index].id<<32)|default_action
		)<0)return -1;
		if(state->shade_notification_closes[index]&&shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_NOTIFICATION_CLOSE_BASE+index,
			DESKTOP_SHELL_PRODUCTION_NOTIFICATION_BASE+index,
			GUI_ACCESSIBILITY_ROLE_BUTTON,
			shell_accessibility_object_rect(state->shade_notification_closes[index]),
			"Dismiss",NULL,state->notifications.items[index].title,0,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_DISMISS_NOTIFICATION,index
		)<0)return -1;
		for(uint32_t action_index=0;
			action_index<state->notifications.items[index].action_count;
			action_index++
		){
			const notification_action*action=&state->notifications.items[index].actions[action_index];
			if(action_index==default_action)continue;
			if(!state->shade_notification_actions[index][action_index])continue;
			if(shell_accessibility_control(
				state,surface,
				desktop_shell_production_accessibility_notification_action_id(
					state->notifications.items[index].id,action_index
				),DESKTOP_SHELL_PRODUCTION_NOTIFICATION_BASE+index,
				GUI_ACCESSIBILITY_ROLE_BUTTON,
				shell_accessibility_object_rect(
					state->shade_notification_actions[index][action_index]
				),action->label,NULL,action->name,0,focus_activate,
				GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION,
				((uint64_t)state->notifications.items[index].id<<32)|action_index
			)<0)return -1;
		}
	}
	return 0;
}

static gui_rect shell_mobile_nav_rect(shell_state*state,size_t index){
	gui_rect nav=shell_accessibility_object_rect(state->mobile_nav);
	if(state->prefs.nav!=SHELL_PREFS_NAV_GESTURES){
		lv_obj_t*child=lv_obj_get_child(state->mobile_nav,(int32_t)index);
		if(child)return shell_accessibility_object_rect(child);
	}
	return (gui_rect){
		.x=nav.x+(int32_t)((uint64_t)nav.width*index/3U),
		.y=nav.y,
		.width=(uint32_t)((uint64_t)nav.width*(index+1U)/3U)-
			(uint32_t)((uint64_t)nav.width*index/3U),
		.height=nav.height,
	};
}

static int shell_publish_mobile_workspace_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	gui_rect workspace=shell_accessibility_object_rect(state->mobile_workspace);
	if(state->mobile_view==SHELL_MOBILE_APP)return 0;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		workspace,"Workspace",NULL,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	if(state->mobile_view==SHELL_MOBILE_HOME){
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
			DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,
			GUI_ACCESSIBILITY_ROLE_LIST,workspace,"Applications",NULL,NULL,0,0,
			GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)return -1;
		if(state->search_field&&shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_MAIN_SEARCH_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
				GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
				shell_accessibility_object_rect(state->search_field),
				"Application search",
				desktop_shell_search_query_text(state->search_query),NULL,0,
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
			GUI_ACCESSIBILITY_ACTION_FOCUS,
			DESKTOP_SHELL_PRODUCTION_COMMAND_FOCUS_SEARCH,0
		)<0)return -1;
		if(state->mobile_app_grid)for(size_t slot=0;;slot++){
			lv_obj_t*button=lv_obj_get_child(state->mobile_app_grid,(int32_t)slot);
			uintptr_t stored;
			size_t index;
			if(!button)break;
			stored=(uintptr_t)lv_obj_get_user_data(button);
			if(!stored)continue;
			index=(size_t)(stored-1U);
			if(index>=state->apps.count)continue;
			if(shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_app_id(index),
				DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_object_rect(button),state->apps.items[index].name,
				NULL,state->apps.items[index].program,0,focus_activate,
				GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,index
			)<0)return -1;
		}
		return shell_accessibility_page(
			state,surface,DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_PAGE_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_NEXT_ID,
			&state->launcher_layout.page,
			shell_accessibility_object_rect(state->mobile_app_previous),
			shell_accessibility_object_rect(state->mobile_app_page),
			shell_accessibility_object_rect(state->mobile_app_next),"Applications",
			DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_PREVIOUS,
			DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_NEXT
		);
	}
	if(state->mobile_view==SHELL_MOBILE_TASKS){
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASKS_ID,
			DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,
			GUI_ACCESSIBILITY_ROLE_LIST,workspace,"Open windows",NULL,NULL,0,0,
			GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)return -1;
		if(state->mobile_task_grid)for(size_t index=0;;index++){
			lv_obj_t*row=lv_obj_get_child(state->mobile_task_grid,(int32_t)index);
			lv_obj_t*card,*close;
			const char*task_title;
			uint32_t id;
			if(!row)break;
			card=lv_obj_get_child(row,0);
			close=lv_obj_get_child(row,1);
			if(!card)continue;
			id=(uint32_t)(uintptr_t)lv_obj_get_user_data(card);
			if(!id)continue;
			task_title=shell_task_card_title(card);
			if(shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_task_id(id),
				DESKTOP_SHELL_PRODUCTION_TASKS_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_object_rect(card),
				task_title,NULL,NULL,
				id==state->active_window_id?GUI_ACCESSIBILITY_STATE_SELECTED:0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_TASK,id
			)<0)return -1;
			if(close&&shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_task_close_id(id),
				desktop_shell_production_accessibility_task_id(id),
				GUI_ACCESSIBILITY_ROLE_BUTTON,shell_accessibility_object_rect(close),
				"Close",NULL,task_title,0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_CLOSE_TASK,id
			)<0)return -1;
		}
		return 0;
	}
	return 0;
}

static int shell_publish_mobile_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	static const char*nav_names[]={"Back","Home","Tasks"};
	static const desktop_shell_production_accessibility_command_kind nav_commands[]={
		DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_BACK,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_HOME,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_TASKS,
	};
	static const uint64_t nav_ids[]={
		DESKTOP_SHELL_PRODUCTION_MOBILE_BACK_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_HOME_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_TASKS_ID,
	};
	const char*view=state->mobile_view==SHELL_MOBILE_HOME?"Mobile home":
		state->mobile_view==SHELL_MOBILE_TASKS?"Mobile tasks":"Mobile application";
	gui_window_client*client=aux_lv_window_client(state->window);
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(state->window);
	char status[48];
	if(screen)lv_obj_update_layout(screen);
	if(desktop_shell_production_accessibility_begin(
		&state->accessibility,surface,state->width,state->height,"Desktop Shell",view
	)<0)return -1;
	(void)snprintf(
		status,sizeof(status),"%zu notification%s",
		state->notifications.count,state->notifications.count==1?"":"s"
	);
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_STATUS_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell_accessibility_object_rect(state->mobile_status),
		"Status and notifications",status,NULL,
		state->shade_open?GUI_ACCESSIBILITY_STATE_EXPANDED:0,focus_activate,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_SHADE,0
	)<0)return -1;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_CLOCK_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_STATUS_ID,GUI_ACCESSIBILITY_ROLE_LABEL,
		shell_accessibility_object_rect(state->clock_label),"Clock",shell_clock_text,
		NULL,GUI_ACCESSIBILITY_STATE_READ_ONLY,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	if(state->shade_open){
		if(shell_publish_mobile_shade_accessibility(state)<0)return -1;
	}else if(shell_publish_mobile_workspace_accessibility(state)<0)return -1;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_NAV_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		shell_accessibility_object_rect(state->mobile_nav),"Navigation",NULL,NULL,
		0,0,GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	for(size_t index=0;index<3;index++){
		uint32_t node_state=0;
		if((index==1&&state->mobile_view==SHELL_MOBILE_HOME)||
			(index==2&&state->mobile_view==SHELL_MOBILE_TASKS))
			node_state=GUI_ACCESSIBILITY_STATE_SELECTED;
		if(shell_accessibility_control(
			state,surface,nav_ids[index],DESKTOP_SHELL_PRODUCTION_MOBILE_NAV_ID,
			GUI_ACCESSIBILITY_ROLE_BUTTON,shell_mobile_nav_rect(state,index),
			nav_names[index],NULL,NULL,node_state,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,nav_commands[index],0
		)<0)return -1;
	}
	return desktop_shell_production_accessibility_publish(
		&state->accessibility,surface,client
	);
}

static int shell_publish_accessibility(shell_state*state){
	int result;
	if(!state||!state->accessibility_ready||!state->window)return 0;
	if(state->ui_mode==SHELL_MODE_MOBILE)return shell_publish_mobile_accessibility(state);
	if((result=shell_publish_desktop_accessibility(state))<0)return result;
	if(state->launcher_window&&state->launcher_open)
		return shell_publish_launcher_accessibility(state);
	if(state->launcher_window)return desktop_shell_production_accessibility_clear(
		&state->accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER,
		aux_lv_window_client(state->launcher_window)
	);
	return 0;
}

static int shell_execute_accessibility_command(
	shell_state*state,const desktop_shell_production_accessibility_command*command
){
	size_t index=(size_t)command->value;
	switch(command->kind){
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NONE:return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER:
		shell_launcher_want=!state->launcher_open;
		shell_launcher_want_valid=true;
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_DESKTOP:
		if(index>=state->desktops.count){errno=ENOENT;return -1;}
		if(shell_activate_desktop(state,index)<0)return -1;
		return shell_present_desktop_chrome(false);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_DESKTOP_PREVIOUS:
		if(!state->desktop_page){errno=EACCES;return -1;}
		state->desktop_page--;
		state->desktop_page_follow_active=false;
		shell_chrome_dirty=true;
		return shell_present_desktop_chrome(false);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_DESKTOP_NEXT:{
		desktop_shell_tab_layout layout=shell_desktop_tabs_layout(state->width);
		if(state->desktop_page+1U>=layout.page_count){errno=EACCES;return -1;}
		state->desktop_page++;
		state->desktop_page_follow_active=false;
		shell_chrome_dirty=true;
		return shell_present_desktop_chrome(false);
	}
	case DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP:
		if(index>=state->apps.count){errno=ENOENT;return -1;}
		shell_start_app(state->apps.items[index].program);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_SHORTCUT_PREVIOUS:
		if(!state->desktop_shortcut_layout.page.page){errno=EACCES;return -1;}
		shell_set_desktop_shortcut_page(
			state,state->desktop_shortcut_layout.page.page-1U
		);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_SHORTCUT_NEXT:
		if(state->desktop_shortcut_layout.page.page+1U>=
			state->desktop_shortcut_layout.page.page_count){errno=EACCES;return -1;}
		shell_set_desktop_shortcut_page(
			state,state->desktop_shortcut_layout.page.page+1U
		);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_TASK:
		return shell_activate_task_id((uint32_t)command->value,NULL);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CLOSE_TASK:
		return shell_close_task_id(state,(uint32_t)command->value);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_PREVIOUS:
		if(!state->task_page){errno=EACCES;return -1;}
		state->task_page--;
		state->task_page_follow_active=false;
		shell_chrome_dirty=true;
		return shell_present_desktop_chrome(false);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_NEXT:{
		struct wm_window_info*windows=NULL;
		shell_taskbar_layout layout;
		size_t count=0;
		if(shell_list_windows(state->socket_path,&windows,&count)<0)return -1;
		count=shell_filter_task_windows(windows,count,shell_active_desktop_id(state));
		layout=shell_taskbar_layout_make(state->width,count,state->task_page);
		free(windows);
		if(state->task_page+1U>=layout.page_count){errno=EACCES;return -1;}
		state->task_page++;
		state->task_page_follow_active=false;
		shell_chrome_dirty=true;
		return shell_present_desktop_chrome(false);
	}
	case DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_PREVIOUS:
		if(!state->launcher_layout.page.page){errno=EACCES;return -1;}
		shell_launcher_set_page(state,state->launcher_layout.page.page-1U);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_NEXT:
		if(state->launcher_layout.page.page+1U>=state->launcher_layout.page.page_count){
			errno=EACCES;
			return -1;
		}
		shell_launcher_set_page(state,state->launcher_layout.page.page+1U);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_FOCUS_SEARCH:
		if(state->search_field){
			lv_group_focus_obj(state->search_field);
			shell_search_focus(NULL);
		}
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_BACK:shell_nav_back(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_HOME:shell_nav_home(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_TASKS:shell_nav_tasks(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_SHADE:
		shell_set_shade_open(state,!state->shade_open);
		return shell_present_blit(state->window);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI:state->qs_wifi=!state->qs_wifi;break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_BLUETOOTH:state->qs_bt=!state->qs_bt;break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_MUTE:state->qs_mute=!state->qs_mute;break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CYCLE_THEME:shell_cycle_theme(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CLEAR_NOTIFICATIONS:
		shell_clear_notifs(NULL);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_DISMISS_NOTIFICATION:
		if(index>=state->notifications.count){errno=ENOENT;return -1;}
		{
			uint32_t id=state->notifications.items[index].id;
			if(notification_client_dismiss(
				state->notification_socket_path,state->output,id
			)<0&&errno!=ENOENT)return -1;
			if(desktop_shell_notification_store_dismiss(
				&state->notifications,id
			)<0)return -1;
		}
		break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION:{
		uint32_t id=(uint32_t)(command->value>>32);
		uint32_t action_index=(uint32_t)command->value;
		if(action_index>=NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
		if(shell_activate_notification_action(state,id,action_index)<0)return -1;
		break;
	}
	case DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU:
		return shell_show_session_menu(state);
	}
	shell_refresh_status_bar(state);
	if(state->shade_open)shell_refresh_shade(state);
	return shell_present_blit(state->window);
}

static int shell_handle_accessibility_event(
	shell_state*state,desktop_shell_production_accessibility_surface_kind kind,
	const struct window_event*event
){
	desktop_shell_production_accessibility_command command;
	int result;
	if(!state||!state->accessibility_ready||!event){errno=EINVAL;return -1;}
	result=desktop_shell_production_accessibility_handle_event(
		&state->accessibility,kind,event,&command
	);
	if(result<=0)return result;
	if(shell_execute_accessibility_command(state,&command)<0)return -1;
	if(shell_publish_accessibility(state)<0)return -1;
	return 1;
}

static void shell_observe_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	shell_state*state=opaque;
	(void)window;
	if(!state)return;
	shell_note_window_activity(state,event);
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return;
	if(shell_handle_accessibility_event(
		state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,event
	)<0&&errno!=EAGAIN)
		fprintf(stderr,"desktop-shell: accessibility action: %s\n",strerror(errno));
}

static int shell_open(shell_state*state){
	struct aux_lv_window_create options;
	struct window_ioctl_caps caps;
	gui_window_client probe;
	int saved;
	if(desktop_shell_production_accessibility_init(&state->accessibility)<0)
		return -1;
	state->accessibility_ready=true;
	gui_window_client_init(&probe);
	if(gui_window_client_open(&probe,state->output,true)<0)goto fail_accessibility;
	if(gui_window_client_get_caps(&probe,&caps)<0){
		saved=errno;
		(void)gui_window_client_close(&probe);
		goto fail_saved;
	}
	(void)gui_window_client_close(&probe);
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=0,
		.y=0,
		.width=caps.width,
		.height=caps.height,
		.dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		.title="Desktop Shell",
		.disable_keypad=true,
		.event_observer=shell_observe_window_event,
		.event_opaque=state,
	};
	state->window=aux_lv_window_create(&options);
	if(!state->window)goto fail_accessibility;
	if(aux_lv_window_client(state->window)->caps.features&WINDOW_FEATURE_RESTACK)
		(void)gui_window_client_restack(
			aux_lv_window_client(state->window),WINDOW_RESTACK_LOWER,1
		);
	if(shell_build_ui(state)<0){
		saved=errno;
		aux_lv_window_destroy(state->window);
		state->window=NULL;
		desktop_shell_desktop_list_clear(&state->desktops);
		desktop_shell_desktop_list_clear(&state->desktop_scratch);
		goto fail_saved;
	}
	state->running=true;
	return 0;
fail_accessibility:
	saved=errno;
fail_saved:
	desktop_shell_production_accessibility_destroy(&state->accessibility);
	state->accessibility_ready=false;
	errno=saved;
	return -1;
}

static int shell_poll_inputs_to(shell_state*state,aux_lv_window*window){
	int total=0;
	for(size_t index=0;index<state->input_count;index++){
		int count=aux_lv_evdev_poll(&state->inputs[index],window);
		if(count<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK)return -1;
		if(count>0)total+=count;
	}
	return total;
}

static int shell_wait(shell_state*state,int timeout_ms){
	int count;
	aux_lv_window*target=state->window;
	if(state->locked&&state->lock.window)target=state->lock.window;
	else if(state->session_menu.active&&state->session_menu.window)
		target=state->session_menu.window;
	else if(state->ime.visible&&state->ime.window)target=state->ime.window;
	count=shell_poll_inputs_to(state,target);
	if(count>0)state->last_input_ms=gui_activity_merge(
		state->last_input_ms,shell_now_ms()
	);
	if(state->locked)return shell_lock_poll(&state->lock,timeout_ms);
	if(state->session_menu.active)
		return shell_session_menu_poll(&state->session_menu,timeout_ms);
	if(state->ime.visible)(void)shell_ime_poll(&state->ime,0);
	else aux_lv_window_become_default(state->window);
	if(state->launcher_window&&state->launcher_open)
		(void)shell_dispatch_launcher(state->launcher_window);
	if(state->ui_mode!=SHELL_MODE_MOBILE)return shell_wait_desktop(state,timeout_ms);
	return aux_lv_window_poll(state->window,timeout_ms);
}

static void shell_update_ime(shell_state*state){
	uint32_t target=0;
	bool visible=false;
	if(state->ui_mode!=SHELL_MODE_MOBILE)return;
	if(gui_wm_client_ime_status(state->socket_path,&target,&visible)<0)return;
	if(visible){
		if(shell_ensure_ime(state)<0)return;
		shell_ime_show(&state->ime,target);
	}else if(state->ime.window)shell_ime_hide(&state->ime);
}

static void shell_check_prefs_reload(shell_state*state){
	shell_prefs fresh;
	shell_mobile_view view;
	size_t depth;
	bool shade_open;
	shell_prefs_init(&fresh);
	if(shell_prefs_load(&fresh,NULL)<0)return;
	if(!shell_prefs_ui_changed(&state->prefs,&fresh))return;
	view=state->mobile_view;
	depth=state->mobile_history.count;
	shade_open=state->shade_open;
	state->prefs=fresh;
	shell_sync_from_prefs(state);
	(void)gui_i18n_set_locale(state->prefs.language);
	(void)gui_wm_client_reload_prefs(state->socket_path);
	if(state->window)aux_lv_window_set_dpi(state->window,state->prefs.dpi);
	if(shell_build_ui(state)<0){
		state->mobile_view=view;
		state->mobile_history.count=depth;
		return;
	}
	if(state->ui_mode==SHELL_MODE_MOBILE){
		state->mobile_view=view;
		state->mobile_history.count=depth;
		shell_refresh_mobile_workspace(state);
		shell_set_shade_open(state,shade_open);
	}
	if(state->locked)shell_lock_refresh_i18n(&state->lock);
	if(state->session_menu.window)
		shell_session_menu_refresh_i18n(&state->session_menu);
	shell_place_ime(state);
	(void)shell_present_blit(state->window);
}

static void shell_check_idle_lock(shell_state*state,uint64_t ms){
	uint64_t manager_activity_ms,timeout_ms;
	if(state->locked||!state->prefs.lock_enabled||!state->prefs.idle_lock_sec)
		return;
	if(!state->last_input_ms){
		state->last_input_ms=ms;
		return;
	}
	timeout_ms=(uint64_t)state->prefs.idle_lock_sec*1000ULL;
	if(!gui_activity_expired(ms,state->last_input_ms,timeout_ms))return;
	if(state->last_activity_query_ms&&!gui_activity_expired(
		ms,state->last_activity_query_ms,SHELL_ACTIVITY_RETRY_MS
	))return;
	state->last_activity_query_ms=ms;
	if(gui_wm_client_activity_status(
		state->socket_path,&manager_activity_ms
	)<0)return;
	state->last_input_ms=gui_activity_merge(
		state->last_input_ms,manager_activity_ms
	);
	ms=shell_now_ms();
	if(!gui_activity_expired(ms,state->last_input_ms,timeout_ms))
		return;
	if(shell_ensure_lock(state)<0)return;
	shell_lock_show(&state->lock);
	state->locked=true;
}

static int shell_invalid_options(const char*name){
	shell_usage(name);
	shell_close_inputs(&shell_main);
	shell_clear_apps(&shell_main);
	return 2;
}

int main(int argc,char**argv){
	enum{
		SHELL_OPT_ONCE=256,
		SHELL_OPT_INPUT_DISPLAY,
		SHELL_OPT_DPI,
		SHELL_OPT_NAV,
		SHELL_OPT_CUTOUT,
		SHELL_OPT_SESSION_PID,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"socket",required_argument,NULL,'s'},
		{"input",required_argument,NULL,'i'},
		{"input-display",required_argument,NULL,SHELL_OPT_INPUT_DISPLAY},
		{"app",required_argument,NULL,'a'},
		{"mode",required_argument,NULL,'m'},
		{"theme",required_argument,NULL,'t'},
		{"dpi",required_argument,NULL,SHELL_OPT_DPI},
		{"nav",required_argument,NULL,SHELL_OPT_NAV},
		{"cutout",required_argument,NULL,SHELL_OPT_CUTOUT},
		{"session-pid",required_argument,NULL,SHELL_OPT_SESSION_PID},
		{"once",no_argument,NULL,SHELL_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	unsigned output=0,dpi=0,supervisor_pid=0;
	const char*socket_path=WM_SOCKET_DEFAULT;
	bool once=false,have_mode=false,have_theme=false,have_nav=false,have_cutout=false;
	shell_mode_kind mode=SHELL_MODE_AUTO;
	shell_theme_kind theme=SHELL_THEME_DARK;
	shell_prefs_nav nav=SHELL_PREFS_NAV_BUTTONS;
	shell_prefs cutout_prefs;
	int option,result=1,saved;
	uint64_t last_refresh=0;
	memset(&shell_main,0,sizeof(shell_main));
	desktop_shell_task_preview_cache_init(&shell_main.task_previews);
	setvbuf(stderr,NULL,_IONBF,0);
	desktop_shell_notification_store_init(&shell_main.notifications);
	shell_main.notification_socket_path=NOTIFICATION_SOCKET_DEFAULT;
	shell_main.qs_wifi=true;
	shell_prefs_init(&shell_main.prefs);
	(void)shell_prefs_load(&shell_main.prefs,NULL);
	shell_prefs_init(&cutout_prefs);
	shell_main.active_task=SIZE_MAX;
	shell_main.launcher_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	shell_main.desktop_shortcut_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	shell_main.task_page_follow_active=true;
	if(shell_seed_apps(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: applications: %s\n",strerror(errno));
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	while((option=getopt_long(argc,argv,"a:d:s:i:m:t:h",options,NULL))!=-1)switch(option){
	case 'a':
		if(desktop_shell_launcher_apps_add_spec(&shell_main.apps,optarg)<0)
			return shell_invalid_options(argv[0]);
		break;
	case 'd':
		if(shell_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&output)<0)
			return shell_invalid_options(argv[0]);
		break;
	case 's':
		if(!optarg[0])return shell_invalid_options(argv[0]);
		socket_path=optarg;
		break;
	case 'i':
		if(desktop_shell_input_specs_add(
			&shell_main.pending_inputs,optarg,0,false
		)<0)return shell_invalid_options(argv[0]);
		break;
	case SHELL_OPT_INPUT_DISPLAY:
		if(shell_parse_input_display(&shell_main,optarg)<0)
			return shell_invalid_options(argv[0]);
		break;
	case 'm':
		if(shell_parse_mode(optarg,&mode)<0)
			return shell_invalid_options(argv[0]);
		have_mode=true;
		break;
	case 't':
		if(shell_parse_theme(optarg,&theme)<0)
			return shell_invalid_options(argv[0]);
		have_theme=true;
		break;
	case SHELL_OPT_DPI:
		if(shell_parse_unsigned(optarg,480,&dpi)<0||dpi<72)
			return shell_invalid_options(argv[0]);
		break;
	case SHELL_OPT_NAV:
		if(shell_prefs_parse_nav(optarg,&nav)<0)
			return shell_invalid_options(argv[0]);
		have_nav=true;
		break;
	case SHELL_OPT_CUTOUT:
		if(shell_parse_cutout(&cutout_prefs,optarg)<0)
			return shell_invalid_options(argv[0]);
		have_cutout=true;
		break;
	case SHELL_OPT_SESSION_PID:
		if(shell_parse_unsigned(optarg,INT_MAX,&supervisor_pid)<0||!supervisor_pid)
			return shell_invalid_options(argv[0]);
		break;
	case SHELL_OPT_ONCE:once=true;break;
	case 'h':
		shell_usage(argv[0]);
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		return 0;
	default:return shell_invalid_options(argv[0]);
	}
	if(optind!=argc)return shell_invalid_options(argv[0]);
	if(have_mode)shell_main.prefs.mode=shell_mode_to_prefs(mode);
	if(have_theme)shell_main.prefs.theme=shell_theme_to_prefs(theme);
	if(have_nav)shell_main.prefs.nav=nav;
	if(dpi)shell_main.prefs.dpi=dpi;
	if(have_cutout){
		shell_main.prefs.cutout_x=cutout_prefs.cutout_x;
		shell_main.prefs.cutout_y=cutout_prefs.cutout_y;
		shell_main.prefs.cutout_w=cutout_prefs.cutout_w;
		shell_main.prefs.cutout_h=cutout_prefs.cutout_h;
	}
	shell_sync_from_prefs(&shell_main);
	gui_i18n_init_from_prefs(&shell_main.prefs);
	shell_main.output=output;
	shell_main.socket_path=socket_path;
	shell_main.supervisor_pid=(pid_t)supervisor_pid;
	shell_main.once=once;
	if(shell_launcher_tiles_reserve(shell_main.apps.count)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: applications: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(signal(SIGINT,shell_signal)==SIG_ERR||signal(SIGTERM,shell_signal)==SIG_ERR){
		saved=errno;
		fprintf(stderr,"desktop-shell: signal: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(shell_open(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	/*
	 * Lock Screen / IME are fullscreen surfaces. Creating them before the
	 * event loop left desktop-shell stuck so Apps never saw pointer events.
	 * Open them on first show instead.
	 */
	aux_lv_window_become_default(shell_main.window);
	if(shell_main.ui_mode==SHELL_MODE_MOBILE&&shell_poll_notifications(&shell_main)){
		shell_refresh_status_bar(&shell_main);
		if(shell_main.shade_open)shell_refresh_shade(&shell_main);
		(void)shell_present_blit(shell_main.window);
	}
	if(shell_open_inputs(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: input: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		aux_lv_window_destroy(shell_main.window);
		shell_main.window=NULL;
		desktop_shell_task_preview_cache_destroy(&shell_main.task_previews);
		desktop_shell_production_accessibility_destroy(&shell_main.accessibility);
		shell_main.accessibility_ready=false;
		desktop_shell_desktop_list_clear(&shell_main.desktops);
		desktop_shell_desktop_list_clear(&shell_main.desktop_scratch);
		desktop_shell_mobile_history_destroy(&shell_main.mobile_history);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	shell_main.last_input_ms=shell_now_ms();
	if(once){
		shell_finish_ttf_apply(&shell_main);
		result=0;
	}else while(shell_main.running&&!shell_stopping){
		uint64_t ms;
		if(shell_main.locked){
			if(shell_wait(&shell_main,50)<0){
				fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
				break;
			}
			aux_lv_tick(16);
			aux_lv_timer_handler();
			if(shell_lock_consume_unlock(&shell_main.lock)){
				shell_lock_hide(&shell_main.lock);
				shell_main.locked=false;
				shell_main.last_input_ms=shell_now_ms();
			}
			result=0;
			continue;
		}
		if(shell_wait(&shell_main,50)<0){
			fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
			break;
		}
		ms=shell_now_ms();
		aux_lv_tick(16);
		shell_apply_pending_launcher(&shell_main);
		shell_update_ime(&shell_main);
		shell_check_prefs_reload(&shell_main);
		shell_finish_ttf_apply(&shell_main);
		shell_check_idle_lock(&shell_main,ms);
		if(shell_main.locked){
			result=0;
			continue;
		}
		if(ms&&ms-last_refresh>=500){
			bool notifications_changed=shell_poll_notifications(&shell_main);
			if(shell_main.ui_mode==SHELL_MODE_MOBILE){
				bool changed=shell_update_clock(&shell_main);
				if(shell_main.mobile_view==SHELL_MOBILE_TASKS&&
					!shell_main.shade_open&&shell_refresh_tasks(&shell_main)){
					shell_refresh_mobile_workspace(&shell_main);
					changed=true;
				}else if(notifications_changed){
					shell_refresh_status_bar(&shell_main);
					changed=true;
				}
				if(notifications_changed&&shell_main.shade_open)
					shell_refresh_shade(&shell_main);
				if(changed)(void)shell_present_blit(shell_main.window);
			}else{
				(void)shell_refresh_tasks(&shell_main);
				shell_refresh_clock_text();
				if(shell_chrome_dirty||strcmp(shell_clock_shown,shell_clock_text)!=0)
					(void)shell_present_desktop_chrome(false);
				shell_stop_display_refresh(
					(lv_obj_t*)aux_lv_window_screen(shell_main.window)
				);
			}
			last_refresh=ms;
		}
		result=0;
	}
	shell_close_inputs(&shell_main);
	shell_ime_close(&shell_main.ime);
	shell_lock_close(&shell_main.lock);
	shell_session_menu_close(&shell_main.session_menu);
	shell_destroy_desktop_launcher(&shell_main);
	aux_lv_window_destroy(shell_main.window);
	desktop_shell_task_preview_cache_destroy(&shell_main.task_previews);
	desktop_shell_production_accessibility_destroy(&shell_main.accessibility);
	shell_main.accessibility_ready=false;
	desktop_shell_desktop_list_clear(&shell_main.desktops);
	desktop_shell_desktop_list_clear(&shell_main.desktop_scratch);
	desktop_shell_mobile_history_destroy(&shell_main.mobile_history);
	shell_clear_apps(&shell_main);
	desktop_shell_search_query_destroy(
		&shell_main.search_query,&shell_main.search_query_length,
		&shell_main.search_query_capacity
	);
	return result;
}
