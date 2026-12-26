/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ime-host.h"
#include"handheld-shell.h"
#include"axis-navigation.h"
#include"car-layout.h"
#include"car-dispatch.h"
#include"input-options.h"
#include"touchpad.h"
#include"desktop-list.h"
#include"desktop-shortcuts.h"
#include"desktop-tabs.h"
#include"keyboard-grid.h"
#include"production-accessibility.h"
#include"launcher-apps.h"
#include"launch-state.h"
#include"launcher-page.h"
#include"lock.h"
#include"mobile-history.h"
#include"mobile-navigation.h"
#include"notification-store.h"
#include"session-menu.h"
#include"icons.h"
#include"search-query.h"
#include"wallpaper.h"
#include"backoff.h"
#include"task-preview.h"
#include"taskbar.h"
#include"battery.h"
#include"network.h"
#include"app-principal.h"
#include<gui/activity.h>
#include<gui/app-registry.h>
#include<gui/bus.h>
#include<gui/session.h>
#include<gui/utf8.h>
#include<gui/tv-shell.h>
#include<gui/watch-shell.h>
#include<gui/lvgl-window.h>
#include<gui/watch-ambient-lvgl.h>
#include<gui/lvgl-evdev.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/rotation-lock.h>
#include<gui/shell-prefs.h>
#include<gui/wallpaper-client.h>
#include<gui/eink.h>
#include<gui/i18n.h>
#include<gui/image.h>
#include<gui/image-client.h>
#include<gui/motion-adapter.h>
#include"../gui/lvgl-gfx2d.h"
#include<gui/wm-client.h>
#include<gui/window-configuration.h>
#include<ipcbus.h>
#include<pkgd/package-events.h>
#include<sys/mman.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/reboot.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<task-role.h>
#include<time.h>
#include<unistd.h>

#define SHELL_INITIAL_DESKTOPS 4U
#define SHELL_SHADE_NOTIFS DESKTOP_SHELL_NOTIFICATION_CAPACITY
/*
 * Desktop chrome sizes are given at SHELL_PREFS_DPI_DEFAULT and follow the
 * process ui dpi through shell_prefs_px(). Bases passed to shell_prefs_scale()
 * at their use stay plain numbers so they are scaled once.
 */
/* A layout length at SHELL_PREFS_DPI_DEFAULT, in LVGL coordinates for the ui dpi. */
#define SHELL_PX(value) ((int32_t)shell_prefs_px(value))
#define SHELL_PANEL_HEIGHT WM_DESKTOP_PANEL_HEIGHT
/* Room for the wifi glyph and battery level ahead of the time. */
#define SHELL_PANEL_CLOCK_WIDTH shell_prefs_px(176U)
#define SHELL_WALLPAPER_POWER_POLL_MS 1000U
#define SHELL_TASKBAR_PENDING_TIMEOUT_MS 5000U
#define SHELL_PANEL_COMPACT_RIGHT_RESERVE shell_prefs_px(80U)
#define SHELL_PANEL_SESSION_WIDTH shell_prefs_px(56U)
#define SHELL_PANEL_SESSION_LEFT_GAP shell_prefs_px(8U)
#define SHELL_LAUNCHER_TITLE "Apps Launcher"
/* The pull-down shade's own window over an application; the window manager knows it by this title. */
#define SHELL_SHADE_TITLE "Quick Settings"
#define SHELL_HANDHELD_OVERLAY_TITLE "Handheld Overlay"
#define SHELL_FPS_OVERLAY_TITLE "FPS Counter"
#define SHELL_FPS_POLL_MS 250U
#define SHELL_LAUNCHER_WIDTH shell_prefs_px(432U)
#define SHELL_LAUNCHER_HEIGHT shell_prefs_px(480U)
#define SHELL_LAUNCHER_X ((int32_t)shell_prefs_px(8U))
#define SHELL_LAUNCHER_PAD ((int32_t)shell_prefs_px(8U))
/* The margin around the drawer's panel its shadow is drawn in, at the default density. */
#define SHELL_LAUNCHER_SHADOW 16U
#define SHELL_LAUNCHER_FOOTER_HEIGHT 32U
#define SHELL_LAUNCHER_PAGE_BUTTON_WIDTH 40U
#define SHELL_LAUNCHER_SEARCH_HEIGHT 48U
#define SHELL_LAUNCHER_TILE_HEIGHT 72U
/*
 * The desktop drawer, at SHELL_PREFS_DPI_DEFAULT: tiles of an icon over a name, inside an inset panel.
 * A tile holds a name that wraps to two lines below its icon.
 */
#define SHELL_DESKTOP_LAUNCHER_TILE_HEIGHT 104U
#define SHELL_DESKTOP_LAUNCHER_TILE_WIDTH 88U
#define SHELL_DESKTOP_LAUNCHER_INSET 16U
#define SHELL_DESKTOP_LAUNCHER_ICON 48U
#define SHELL_LAUNCHER_ICON_SIZE shell_prefs_px(32U)
#define SHELL_LAUNCHER_IMAGE_SIZE shell_prefs_px(22U)
/* Mobile home screen, at SHELL_PREFS_DPI_DEFAULT: icons over the wallpaper as Android and iOS lay them out. */
#define SHELL_MOBILE_ICON_SIZE 56U
/* How far a launch card has grown from its icon when it is first seen, of 1024. */
#define SHELL_LAUNCH_CARD_START 160
#define SHELL_MOBILE_ICON_IMAGE_SIZE 34U
#define SHELL_MOBILE_ICON_RADIUS 15U
#define SHELL_MOBILE_CELL_WIDTH 76U
#define SHELL_MOBILE_CELL_HEIGHT 96U
#define SHELL_MOBILE_EDGE 16U
#define SHELL_MOBILE_SEARCH_HEIGHT 44U
/* On a wide screen the search pill and the dock keep a phone's proportions, centred, as tablets draw them. */
#define SHELL_MOBILE_SEARCH_MAX_WIDTH 560U
#define SHELL_MOBILE_DOCK_SLOT_WIDTH 96U
#define SHELL_MOBILE_SHADE_MAX_WIDTH 600U
#define SHELL_MOBILE_PAGER_HEIGHT 28U
#define SHELL_MOBILE_DOCK_SLOTS 4U
#define SHELL_MOBILE_DOCK_RADIUS 28U
#define SHELL_MOBILE_NAV_BUTTON_WIDTH 72U
#define SHELL_GESTURE_PAGE 48
#define SHELL_TASK_MIN_WIDTH shell_prefs_px(96U)
#define SHELL_TASK_MAX_WIDTH shell_prefs_px(160U)
#define SHELL_TASK_GAP shell_prefs_px(4U)
#define SHELL_TASK_PAGE_WIDTH shell_prefs_px(28U)
#define SHELL_SHORTCUT_ICON_SIZE shell_prefs_px(36U)
#define SHELL_SHORTCUT_IMAGE_SIZE shell_prefs_px(24U)
#define SHELL_DOCK_PADDING_X shell_prefs_px(10U)
#define SHELL_DOCK_PADDING_Y shell_prefs_px(6U)
#define SHELL_ACTIVITY_RETRY_MS 1000U
#define SHELL_WATCH_AMBIENT_IDLE_MS 30000U
#define SHELL_WATCH_LOW_IDLE_MS 120000U
#define SHELL_TRANSITION_MS 220U
#define SHELL_SHADE_SCRIM_OPA 110
/* A flick moves at least 4 pixels in a 60 Hz frame; a finger at rest this long threw nothing. */
#define SHELL_SHADE_FLICK_SPEED 240
#define SHELL_SHADE_FLICK_REST_MS 200U
/* How long what the closed shade shows has to hold still before it is drawn. */
#define SHELL_SHADE_SETTLE_MS 600U
#define SHELL_DOCK_POLL_MS 200U
#define SHELL_LAUNCHER_POLL_MS 100U
/* A failed request for the keys is made again after 20 ms, doubling, eight times at most. */
#define SHELL_FOCUS_RETRY_MS 20U
#define SHELL_FOCUS_RETRIES 8U
/* How long after losing the keys the shell looks whether anything still wants them. */
#define SHELL_FOCUS_SETTLE_MS 500U
#define SHELL_IME_POLL_MS SHELL_IME_STATUS_RETRY_MS
#define SHELL_EMULATED_INPUT_UNIT "emulated-input"
/* Subscribed, the manager says when to look again; this only covers a notice that went astray. */
#define SHELL_WM_FALLBACK_MS 2000U
#define SHELL_WM_SUBSCRIBE_RETRY_MS 1000U
/* How many times in a row the manager may fail to lock or unlock before it is worth a warning. */
#define SHELL_LOCK_FAILURES 5U
/* How long a kiosk program that is no child of the shell may be without a window. */
#define SHELL_KIOSK_WINDOW_MS 20000U
#define SHELL_SHADE_PROGRESS 10000

enum shell_motion_owner{
	SHELL_MOTION_SHADE=1,
	SHELL_MOTION_PAGE,
	SHELL_MOTION_TILE,
};
#define SHELL_APP_SCOPE_RETRY_MS 100U
#define SHELL_APP_SCOPE_CREATE_RETRIES 20U
#define SHELL_APP_SCOPE_GRACE_MS 50U
#define SHELL_APP_SCOPE_JOIN_TIMEOUT_MS 5000
#define SHELL_ESYSMGR_SESSIONS "/system/esysmgr/sessions"
#define SHELL_TOUCHPAD_RELEASE_RETRY_MS 100U
#define SHELL_TOUCHPAD_RELEASE_RETRY_MAX_MS 1000U
#define SHELL_TOUCHPAD_RELEASE_DEADLINE_MS 5000U
#define SHELL_NETD_PATH "/system/network"
#define SHELL_BLUETOOTH_PATH "/system/bluetooth"

enum shell_quick_setting{
	SHELL_QUICK_WIFI,
	SHELL_QUICK_BLUETOOTH,
	SHELL_QUICK_ROTATION,
	SHELL_QUICK_THEME,
	SHELL_QUICK_COUNT,
};

/* What the manager's change notices tell each of the shell's pollers to look at again. */
typedef enum shell_wm_watch{
	SHELL_WM_WATCH_DOCK=1U<<0,
	SHELL_WM_WATCH_TASKS=1U<<1,
	SHELL_WM_WATCH_LAUNCHER=1U<<2,
	SHELL_WM_WATCH_PREFS=1U<<3,
	SHELL_WM_WATCH_IME=1U<<4,
	SHELL_WM_WATCH_ALL=(1U<<5)-1U,
}shell_wm_watch;

typedef enum shell_mode_kind{
	SHELL_MODE_AUTO,
	SHELL_MODE_DESKTOP,
	SHELL_MODE_MOBILE,
	SHELL_MODE_HANDHELD,
	SHELL_MODE_EINK,
	SHELL_MODE_TABLET,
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
	size_t dock_count;
}shell_launcher_layout;

typedef struct shell_notification_action_target{
	uint32_t id;
	uint32_t action_index;
}shell_notification_action_target;

/*
 * Icons come from the window manager's shared pool: the manager decodes each
 * one once and hands back a descriptor, which is mapped read-only here. Every
 * process that shows the same icon therefore reads the same pages.
 */
#define SHELL_ICON_CACHE_ENTRIES 32U
#define SHELL_TASK_ICON_SIZE shell_prefs_px(18U)

typedef struct shell_icon_slot{
	char name[WM_ICON_NAME_MAX];
	uint32_t size;
	void*pixels;
	size_t bytes;
	lv_image_dsc_t descriptor;
	bool valid;
}shell_icon_slot;

typedef struct shell_state{
	unsigned output;
	const char*wm_path;
	const char*notification_path;
	int notification_watch;
	/* Changed on the notification service, or the service coming or going: List again. */
	bool notifications_due;
	aux_lv_window*window;
	lv_obj_t*ambient_backdrop;
	lv_obj_t*ambient_scene;
	lv_obj_t*ambient_clock;
	uint32_t ambient_brightness,ambient_brightness_max,ambient_brightness_percent;
	gui_watch_ambient_state ambient_state;
	gui_watch_ambient_lvgl_owner ambient_owner;
	bool ambient_ready;
	aux_lv_window*launcher_window;
	shell_prefs prefs;
	/* Density the output reports, 0 when unknown. */
	uint32_t output_dpi;
	/* Firmware form-factor policy; preferences may only refine this policy. */
	uint32_t form_factor;
	bool eink_mode;
	/* The output's caps features, and the TV mode's visible rectangle. */
	uint32_t output_features;
	bool tv;
	gui_rect tv_rect;
	/* prefs.dpi was resolved from the output; save writes it back as automatic. */
	bool dpi_auto;
	uint32_t status_h;
	uint32_t nav_h;
	gui_safe_insets safe_insets;
	bool safe_area_published;
	lv_opa_t mobile_bars_opa;
	uint32_t home_page_width;
	shell_lock lock;
	shell_session_menu session_menu;
	uint64_t session_menu_prewarm_at;
	bool session_menu_prewarmed;
	bool shade_prewarmed;
	bool mobile_tasks_enter_anim;
	bool mobile_tasks_from_app;
	bool mobile_tasks_scrim_anim;
	bool mobile_tasks_exiting;
	bool mobile_tasks_exit_done;
	bool task_dismiss_done;
	bool shade_close_done;
	uint32_t recents_origin_window_id;
	uint64_t recents_origin_window_birth;
	uint64_t app_activate_grace_until_ms;
	uint64_t recents_cleanup_due_ms;
	int32_t mobile_tasks_active_x;
	int32_t mobile_tasks_active_y;
	uint32_t mobile_tasks_active_w;
	uint32_t mobile_tasks_active_h;
	/* The card whose picture comes after the others, with what it shows until then. */
	lv_obj_t*late_preview_box;
	const void*late_preview_shown;
	struct wm_window_info late_preview_window;
	uint32_t late_preview_width;
	uint32_t late_preview_height;
	bool mobile_home_enter_anim;
	int32_t home_page_anim_dir;
	bool home_drag_locked;
	bool home_drag_suppress_click;
	int32_t home_drag_dx;
	lv_obj_t*task_drag_row;
	lv_obj_t*task_drag_card;
	int32_t task_drag_start_x;
	int32_t task_drag_start_y;
	int32_t task_drag_last_y;
	int32_t task_drag_last_dy;
	int32_t task_drag_dy;
	bool task_drag_active;
	bool task_drag_locked;
	bool task_drag_suppress_click;
	bool task_dismissing;
	uint32_t task_dismiss_id;
	uint64_t task_dismiss_birth;
	uint64_t mobile_tasks_signature;
	bool mobile_tasks_signature_valid;
	uint64_t mobile_home_signature;
	bool mobile_home_signature_valid;
	shell_ime ime;
	/* The window manager has the current rotation lock preference. */
	/* The rotation the window manager shows the shell in. */
	uint32_t rotation;
	bool rotation_lock_published;
	desktop_shell_backoff rotation_lock_retry;
	bool locked;
	uint64_t last_input_ms;
	uint64_t last_activity_query_ms;
	int32_t press_x;
	int32_t press_y;
	uint64_t press_ms;
	bool dragging_gesture;
	shell_mode_kind requested_mode;
	shell_prefs_mode fold_mode;
	bool fold_dirty;
	bool mode_set;
	bool car_mode;
	shell_prefs_mode output_mode;
	shell_mode_kind ui_mode;
	bool watch_mode;
	bool watch_buttons;
	gui_watch_shape watch_shape;
	gui_watch_power watch_power;
	gui_rect watch_content;
	shell_theme_kind theme_kind;
	shell_theme theme;
	/* The Material scheme of the saved theme, for the desktop's panel, dock and drawer. */
	aux_m3_scheme m3;
	shell_mobile_view mobile_view;
	desktop_shell_mobile_history mobile_history;
	desktop_shell_mobile_navigation mobile_navigation;
	desktop_shell_mobile_mru mobile_mru;
	desktop_shell_task_preview_cache task_previews;
	lv_obj_t*desktop_top;
	lv_obj_t*desktop_apps;
	lv_obj_t*desktop_workspace;
	lv_obj_t*desktop_dock;
	lv_obj_t*task_bar;
	/* Calls the on-screen keyboard up while a plugged-in keyboard keeps it down. */
	lv_obj_t*ime_button;
	lv_obj_t*desktop_session;
	lv_obj_t*clock_label;
	lv_obj_t*desktop_clock_box;
	lv_obj_t*launcher;
	lv_obj_t*mobile_status;
	lv_obj_t*watch_notification_panel;
	bool watch_notification_open;
	lv_obj_t*status_icons;
	lv_obj_t*notif_badge;
	lv_obj_t*mobile_nav;
	lv_obj_t*mobile_workspace;
	lv_obj_t*mobile_home_layer;
	lv_obj_t*mobile_home_snapshot_img;
	lv_image_dsc_t mobile_home_snapshot_dsc;
	uint64_t mobile_home_snapshot_sig;
	bool mobile_home_snapshot_valid;
	bool mobile_home_snapshot_restore_pending;
	lv_obj_t*mobile_tasks_layer;
	lv_obj_t*mobile_app_label;
	lv_obj_t *mobile_app_strip;
	lv_obj_t*mobile_app_grid;
	/* Favourite applications under the grid; its buttons carry app indices as the grid's do. */
	lv_obj_t*mobile_dock;
	lv_obj_t*mobile_app_previous;
	lv_obj_t*mobile_app_page;
	lv_obj_t*mobile_app_next;
	lv_obj_t*mobile_task_grid;
	lv_obj_t*mobile_task_content;
	lv_obj_t*mobile_task_scroll_extent;
	lv_obj_t*mobile_task_empty;
	desktop_shell_mobile_scroll_state mobile_task_scroll;
	bool mobile_app_recovery_pending;
	lv_obj_t*mobile_shade;
	lv_obj_t*shade_scrim;
	lv_obj_t*launch_overlay;
	lv_obj_t*launch_overlay_icon;
	lv_obj_t*launch_overlay_title;
	lv_obj_t*handheld_overlay;
	aux_lv_window*handheld_overlay_window;
	lv_group_t*handheld_group;
	lv_obj_t*shade_list;
	lv_obj_t*shade_quick[SHELL_QUICK_COUNT];
	lv_obj_t*shade_clear;
	lv_obj_t*shade_session;
	lv_obj_t *shade_clock;
	lv_obj_t*shade_notification_cards[SHELL_SHADE_NOTIFS];
	lv_obj_t*shade_notification_closes[SHELL_SHADE_NOTIFS];
	lv_obj_t*shade_notification_actions[SHELL_SHADE_NOTIFS][NOTIFICATION_ACTION_MAX];
	shell_notification_action_target shade_notification_action_targets[SHELL_SHADE_NOTIFS][NOTIFICATION_ACTION_MAX];
	lv_obj_t*search_field;
	char*search_query;
	size_t search_query_length;
	size_t search_query_capacity;
	desktop_shell_launcher_apps apps;
	/* The applications the desktop's dock holds: the first this many of apps, the rest only in Apps. */
	size_t dock_count;
	size_t launcher_page;
	size_t launcher_selection;
	desktop_shell_car_layout car_layout;
	bool mobile_keyboard_focus_visible;
	shell_launcher_layout launcher_layout;
	size_t desktop_shortcut_page;
	size_t desktop_shortcut_selection;
	desktop_shell_shortcut_layout desktop_shortcut_layout;
	bool desktop_shortcut_rebuild;
	desktop_shell_desktop_list desktops;
	desktop_shell_desktop_list desktop_scratch;
	bool desktops_seeded;
	size_t active_desktop;
	size_t desktop_page;
	bool desktop_page_follow_active;
	size_t task_page;
	bool task_page_follow_active;
	int64_t vertical_axis_remainder;
	int64_t horizontal_axis_remainder;
	size_t active_task;
	uint32_t active_window_id;
	uint64_t active_window_birth;
	uint32_t focus_before_pointer_id;
	bool focus_before_pointer_valid;
	/* The application last started on a phone, until its window is known. */
	pid_t launch_pid;
	char launch_program[256];
	char launch_application[WINDOW_APPLICATION_ID_MAX];
	uint64_t launch_started_ms;
	bool launch_waiting;
	/* When it is an open window that comes back, that one, with the frame it had. */
	uint32_t launch_window_id;
	uint64_t launch_window_birth;
	uint64_t launch_wait_frame;
	/* The card that answers this launch was there already, and whether it is the one with a title. */
	bool launch_card_shown;
	bool launch_card_titled;
	bool launch_overlay_cleanup_pending;
	uint64_t launch_overlay_cleanup_due_ms;
	bool launch_measure_logged;
	/* With a program here the desktop is covered for good, whether that runs or not. */
	char kiosk_program[256];
	lv_obj_t*kiosk_label;
	/* Its window is still to be protected. */
	bool kiosk_pending;
	bool kiosk_starting,kiosk_started;
	/* This manager has covered the output, and somebody has left the kiosk since. */
	bool kiosk_covered,kiosk_left;
	uint32_t kiosk_window_id;
	uint64_t kiosk_window_birth;
	/* Without a window and without a child whose end is told, it is given up at this time. */
	uint64_t kiosk_window_due_ms;
	pid_t kiosk_pid,kiosk_child;
	char kiosk_application[WINDOW_APPLICATION_ID_MAX];
	desktop_shell_backoff kiosk_backoff;
	desktop_shell_taskbar_launches taskbar_launches;
	char active_title[64];
	uint64_t task_signature;
	bool task_signature_valid;
	desktop_shell_notification_store notifications;
	notification_summary notification_scratch[DESKTOP_SHELL_NOTIFICATION_CAPACITY];
	/* Radio state is copied from service properties and refreshed by their events. */
	bool wifi_present;
	bool wifi_enabled;
	bool wifi_connected;
	bool wifi_blocked;
	bool wifi_link_up;
	char wifi_id[64];
	char wifi_path[128];
	char wifi_link_path[128];
	bool bluetooth_present;
	bool bluetooth_enabled;
	bool bluetooth_connected;
	bool bluetooth_blocked;
	char bluetooth_adapter[64];
	int network_events_watch;
	int network_properties_watch;
	int network_names_watch;
	int network_wifi_state_watch;
	int network_link_state_watch;
	char network_wifi_state_watch_path[128];
	char network_link_state_watch_path[128];
	int bluetooth_events_watch;
	int bluetooth_state_watch;
	int bluetooth_names_watch;
	bool radio_due;
	char radio_error[128];
	uintptr_t radio_error_kind;
	bool radio_ui_due;
	/* The last battery reading and when to take the next one. */
	desktop_shell_battery battery;
	bool battery_due;
	int battery_watch;
	int output_caps_watch;
	bool output_caps_due;
	/* Changed output facts still to be shown, after a rebuild that failed. */
	bool output_rebuild_due;
	desktop_shell_backoff output_backoff;
	uint64_t output_caps_watch_retry_ms;
	/* pkgd's word that a running app took a launch, and that app until its window is raised. */
	int relaunch_watch;
	uint64_t relaunch_watch_retry_ms;
	pid_t relaunch_pid;
	uint64_t relaunch_start;
	char relaunch_package[WINDOW_APPLICATION_ID_MAX];
	uint64_t status_watch_retry_ms;
	bool shade_open;
	bool shade_closing;
	/*
	 * Over an application the shade opens in a window of its own: shade_window,
	 * kept hidden between openings, holds shade_panel. While it is open
	 * mobile_shade points at that panel and shade_home keeps the one on the
	 * shell's screen.
	 */
	bool shade_overlay;
	bool shade_overlay_shown;
	aux_lv_window*shade_scrim_window;
	aux_lv_window*shade_window;
	lv_obj_t*shade_panel;
	lv_obj_t*shade_home;
	int32_t shade_window_x;
	uint8_t shade_scrim_opa;
	bool launch_origin_valid;
	int32_t launch_origin_x;
	int32_t launch_origin_y;
	uint32_t launch_origin_w;
	uint32_t launch_origin_h;
	aux_lv_window*fps_window;
	lv_obj_t*fps_pill;
	lv_obj_t*fps_label;
	char fps_output_path[96];
	char fps_text[48];
	uint64_t fps_poll_after_ms;
	uint64_t fps_last_frames_total;
	uint64_t fps_self_frames;
	uint32_t fps_idle_polls;
	uint32_t fps_active_polls;
	int32_t shade_limit;
	int32_t shade_y;
	uint64_t shade_signature;
	bool shade_signature_valid;
	uint64_t shade_panel_signature;
	bool shade_panel_signature_valid;
	uint64_t shade_stale_signature;
	uint64_t shade_stale_due_ms;
	bool shade_stale_dark;
	bool shade_stale_drawn;
	bool shade_dragging;
	bool shade_drag_moved;
	int32_t shade_press_y;
	int32_t shade_drag_last_y;
	int32_t shade_drag_last_dy;
	int32_t finger_y;
	int32_t finger_speed;
	uint64_t finger_ms;
	int32_t shade_height;
	int32_t shade_progress,shade_drag_from,shade_drag_value;
	bool shade_dirty;
	gui_motion_adapter*motion;
	uint64_t motion_life[SHELL_MOTION_TILE+1];
	lv_obj_t*motion_tile;
	lv_color_t motion_tile_from,motion_tile_to;
	aux_lv_evdev*inputs;
	size_t input_count;
	struct pollfd*wait_fds;
	uint32_t width;
	uint32_t height;
	uint32_t published_workarea_top;
	uint32_t published_workarea_bottom;
	bool dock_occluded;
	uint64_t dock_poll_after_ms;
	uint64_t launcher_poll_after_ms;
	uint64_t tasks_poll_after_ms;
	uint64_t prefs_poll_after_ms;
	int prefs_watch;
	uint64_t prefs_watch_retry_ms;
	bool prefs_due;
	desktop_shell_backoff prefs_backoff;
	int wallpaper_state_watch;
	int wallpaper_events_watch;
	bool wallpaper_due;
	uint64_t wallpaper_watch_retry_ms;
	uint64_t wallpaper_power_poll_ms;
	bool wallpaper_thermal_throttled;
	bool wallpaper_display_on;
	shell_wallpaper_runtime wallpaper_runtime;
	lv_obj_t*wallpaper_object;
	int handheld_watch;
	int volume_watch;
	bool handheld_contract_valid;
	bool volume_event_seen;
	uint64_t ime_poll_after_ms;
	uint64_t navigation_epoch_seen;
	uint64_t navigation_revision_seen;
	bool navigation_state_valid;
	bool navigation_immersive;
	bool navigation_handle_visible;
	/* A quick switch the application view has yet to follow. */
	uint32_t quick_follow_id;
	desktop_shell_backoff quick_follow_backoff;
	uint32_t layout_chooser_mode;
	uint32_t layout_chooser_source;
	/* A tablet's Recents: the menu of one card, with the item the keys are on. */
	lv_obj_t*task_menu;
	uint32_t task_menu_id;
	uint64_t task_menu_birth;
	size_t task_menu_item;
	/* The application that waits at the side for another to be chosen, and the choice of a card by key. */
	uint32_t split_source_id;
	uint64_t split_source_birth;
	/* It gets the right side, and is what going back shows again. */
	bool split_right;
	bool split_back;
	/* What the manager asked a second application for, until Recents opens for it. */
	uint32_t split_asked_id;
	uint64_t split_asked_birth;
	lv_obj_t*task_key_frame;
	uint32_t task_key_id;
	bool gesture_chrome_revealed;
	uint64_t gesture_chrome_revealed_until_ms;
	uint32_t gesture_chrome_revealed_edge;
	/* The subscription to the manager's change notices, and the shell_wm_watch bits they set. */
	int wm_watch;
	bool wm_watching;
	bool wm_available;
	uint32_t wm_watch_pending;
	uint64_t wm_watch_retry_ms;
	/* A separate subscription tracks the WM selected for touchpad routing. */
	int touchpad_wm_watch;
	bool touchpad_wm_watching;
	uint64_t touchpad_wm_watch_retry_ms;
	shell_icon_slot icons[SHELL_ICON_CACHE_ENTRIES];
	size_t icon_count;
	/* The last work area the manager did not take, and when to offer it again. */
	uint32_t failed_workarea_top,failed_workarea_bottom;
	desktop_shell_backoff workarea_backoff;
	bool workarea_published;
	bool launcher_open;
	bool once;
#if defined(AUXILIARYOS_APP_E2E_TEST)
	bool app_e2e;
	pid_t app_e2e_child;
	char app_e2e_program[256];
#endif
	bool exercise_handheld;
	/* Explicit phone-as-touchpad route to another output's window manager. */
	const char*touchpad_wm_path;
	desktop_shell_touchpad touchpad;
	bool touchpad_kernel_grabbed;
	bool touchpad_ungrab_pending;
	bool touchpad_release_pending;
	bool touchpad_release_clear_route;
	unsigned touchpad_release_attempts;
	uint64_t touchpad_release_retry_after_ms;
	uint64_t touchpad_release_deadline_ms;
	bool touchpad_wm_up;
	uint64_t touchpad_retry_after_ms;
	bool exercise_launcher;
	bool running;
	desktop_shell_handheld handheld;
	lv_group_t*handheld_saved_group;
	lv_obj_t*handheld_saved_focus;
	uint64_t handheld_saved_birth;
	uint32_t handheld_saved_focus_index;
	bool handheld_saved_focus_index_valid;
	bool handheld_saved_shade_open;
	bool handheld_lifecycle_ok;
	bool alt_pressed;
	bool ctrl_pressed;
	bool meta_pressed;
	bool shift_pressed;
	desktop_shell_production_accessibility accessibility;
	bool accessibility_ready;
	bool accessibility_dirty;
	uint64_t accessibility_due_ms;
	uint64_t wm_transition_quiet_until_ms;
	bool mobile_present_deferred;
	uint64_t mobile_app_bars_due_ms;
	bool theme_cycle_pending;
	bool mobile_foreground_app;
	desktop_shell_input_specs pending_inputs;
	pid_t supervisor_pid;
	struct{
		pid_t pid;
		uint64_t scope;
	}*app_scopes;
	size_t app_scope_count;
	size_t app_scope_capacity;
	uint64_t app_scope_retry_after_ms;
	bool wm_attached;
	bool keyboard_focusable,keyboard_focused,keyboard_focus_tried,keyboard_focus_returned,keyboard_view_app;
	int keyboard_view_mode;
	unsigned keyboard_focus_retries;
	uint64_t keyboard_focus_retry_ms;
	int64_t keyboard_focus_rev;
	uint64_t keyboard_focus_input_ms;
	desktop_shell_backoff attach_backoff;
	/* Whether the manager waits for a lock screen is to be looked up, from then on. */
	bool lock_check;
	uint64_t lock_check_ms;
	/* The manager has not yet done what locked says; asked again until it has. */
	bool lock_due;
	bool lock_held;
	unsigned lock_failures;
	desktop_shell_backoff lock_backoff;
	int64_t wm_scene_epoch,wm_scene_rev;
}shell_state;

static aux_lv_evdev*shell_touchpad_input(
	shell_state*state,aux_lv_evdev*preferred
);
static void shell_touchpad_stop(
	shell_state*state,aux_lv_evdev*input,bool keep_route
);
static int shell_touchpad_start(shell_state*state,aux_lv_evdev*input);
static void shell_touchpad_retry_ungrab(shell_state*state);
static void shell_touchpad_retry_release_at(shell_state*state,uint64_t now);
static void shell_touchpad_retry_release(shell_state*state);

static volatile sig_atomic_t shell_stopping;
static volatile sig_atomic_t shell_child_event;
#ifdef CONFIG_FULL_SELFTEST
static bool shell_idle_lock_test;
static unsigned shell_kiosk_launches;
/* The manager's KioskStatus and ArmKiosk, when a test stands in for it. */
static int (*shell_kiosk_status_test)(gui_wm_kiosk_status*status);
static int (*shell_kiosk_arm_test)(void);
/* What the manager makes of a lock or unlock then, and whether it waits for a lock screen. */
static int (*shell_lock_surface_test)(bool locked);
static bool shell_lock_pending_test;
static const struct wm_window_info*shell_test_windows;
static size_t shell_test_window_count;
static bool shell_test_skip_task_previews;
#endif
static bool shell_need_ttf_apply;
static uint64_t shell_restack_cookie=2;
static bool shell_launcher_needs_refresh;
static bool shell_launcher_want;
static bool shell_launcher_want_valid;
/*
 * Whether the drawer was open when the Apps button was last pressed. That
 * press also takes the focus from an open drawer, which closes it before the
 * click arrives; the click toggles from what the press saw, not from that.
 */
static bool shell_apps_press_open;
static bool shell_apps_press_valid;
/* Whether the open drawer has had the keyboard focus since it opened. */
static bool shell_launcher_focused;
static bool shell_chrome_dirty=true;
static bool shell_desktop_shortcuts_dirty=true;

static bool shell_is_handheld(const shell_state*state){
	return state&&((state->mode_set&&
		state->output_mode==SHELL_PREFS_MODE_HANDHELD)||
		state->requested_mode==SHELL_MODE_HANDHELD||
		state->form_factor==WINDOW_FORM_FACTOR_HANDHELD);
}

static size_t shell_launcher_selected_app(const shell_state*state);
static void shell_launcher_set_page(shell_state*state,size_t page);
static void shell_start_app_mode(const char*program,bool fullscreen);
static void shell_start_app(const char*program);
static void shell_attach_wm(shell_state*state,uint64_t now);
static void shell_update_safe_area(shell_state *state);
static uint64_t shell_mobile_home_signature(const shell_state *state);
static void shell_invalidate_mobile_home_snapshot(shell_state *state);
static bool shell_kiosk_set(const shell_state*state);
static bool shell_restricted(const shell_state*state);
static void shell_launch_taskbar_app(const char*program);
static int shell_activate_task_id(uint32_t id,uint64_t birth,const char*title);
static int shell_show_placed(shell_state*state,uint32_t id,uint64_t birth,const char*title);
static int shell_close_task_id(shell_state*state,uint32_t id,uint64_t birth);
static void shell_task_menu_close(shell_state*state);
static void shell_clear_mobile_tasks_layer(shell_state*state);
static size_t shell_task_title_limit(
	const char*title,size_t length,const lv_font_t*font,size_t width
);
static void shell_activate_task(lv_event_t*event);
static void shell_activate_taskbar_item(lv_event_t*event);
static void shell_launch_taskbar(lv_event_t*event);
static void shell_launch(lv_event_t*event);

typedef struct shell_task_ref{
	uint32_t id;
	/* The WM_WINDOW_FLAG_* the window was listed with. */
	uint32_t flags;
	uint64_t birth;
}shell_task_ref;

static void shell_task_ref_delete(lv_event_t*event){
	free(lv_event_get_user_data(event));
}

static shell_task_ref*shell_task_ref_attach(lv_obj_t*object,const struct wm_window_info*window){
	shell_task_ref*ref=malloc(sizeof(*ref));
	if(!ref)return NULL;
	*ref=(shell_task_ref){.id=window->id,.flags=window->flags,.birth=window->birth};
	lv_obj_set_user_data(object,ref);
	lv_obj_add_event_cb(object,shell_task_ref_delete,LV_EVENT_DELETE,ref);
	return ref;
}
static int shell_panel_page_tasks(int steps);
static int shell_wait(shell_state*state,uint64_t clock_due);
static void shell_enter_locked_ambient(shell_state*state,uint64_t ms);
static void shell_enter_front_app(shell_state*state);
static bool shell_refresh_tasks(shell_state*state);
static void shell_check_idle_lock(shell_state*state,uint64_t ms);
static bool shell_build_mobile_tasks(shell_state*state);
static void shell_show_late_preview(shell_state*state);
static uint32_t shell_taskbar_current_focus_id(
	const shell_state*state,const struct wm_window_info*windows,size_t count
);
static int shell_cycle_window(shell_state*state);
static int shell_cycle_mobile_previous(shell_state*state);
static void shell_mobile_mru_update(
	shell_state*state,const struct wm_window_info*windows,size_t count
);
static void shell_nav_back(lv_event_t*event);
static void shell_nav_tasks(lv_event_t*event);

typedef struct shell_launcher_tile{
	int32_t x;
	int32_t y;
	int32_t w;
	int32_t h;
	size_t app_index;
}shell_launcher_tile;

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
static shell_state shell_main;

static int shell_ambient_stop(shell_state*state){
	if(!state||!state->ambient_ready)return 0;
	if(gui_watch_ambient_lvgl_owner_stop(&state->ambient_owner)<0)return -1;
	state->ambient_ready=false;
	return 0;
}

static int shell_handle_key(shell_state*state,uint16_t code,int32_t value);
static int shell_dispatch(shell_state*state);
static void shell_observe_shade_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
);
static void shell_observe_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
);
static int shell_evdev_key(void*opaque,uint16_t code,int32_t value);
static int shell_evdev_event(
	void*opaque,aux_lv_evdev*input,const struct input_event*event
);
static void shell_set_launcher_open(shell_state*state,bool open);
static void shell_free_shade_window(shell_state*state);
static void shell_destroy_shade_window(shell_state*state);
static int shell_show_session_menu(shell_state*state);
static int shell_publish_accessibility(shell_state*state);
static int shell_handle_accessibility_event(
	shell_state*state,desktop_shell_production_accessibility_surface_kind kind,
	const struct window_event*event
);
static const char*shell_app_glyph(const char*program);
static lv_color_t shell_app_color(const char*program,lv_color_t fallback);
static void shell_clear_children(lv_obj_t*obj);
static void shell_track_owned_object(shell_state*state,lv_obj_t*object);
static const lv_image_dsc_t*shell_pool_icon(
	shell_state*state,const char*name,uint32_t size
);
static void shell_nav_home(lv_event_t*event);
static void shell_set_shade_open(shell_state*state,bool open);
static void shell_refresh_mobile_workspace(shell_state*state);
static void shell_activate_notif_action(lv_event_t*event);
static void shell_dismiss_notif(lv_event_t*event);
static void shell_close_task(lv_event_t*event);
static void shell_update_mobile_pager_dots(shell_state*state);
static void shell_mobile_home_animate_page(
	shell_state*state,size_t target_page,int32_t from_x
);
static void shell_filter_apps(shell_state*state);
static void shell_gesture_event(lv_event_t*event);
static void shell_watch_notification_toggle(lv_event_t*event);
static void shell_build_status_chrome(shell_state*state);
static lv_obj_t*shell_create_mobile_layer(lv_obj_t*parent);
static lv_obj_t*shell_create_mobile_app(
	shell_state*state,lv_obj_t*parent,size_t app_index,
	uint32_t width,uint32_t height,bool selected
);
static void shell_build_mobile_pager(
	shell_state*state,lv_obj_t*parent,const desktop_shell_launcher_page*page,
	int32_t top,uint32_t width,uint32_t height
);
static int shell_publish_watch_accessibility(shell_state*state);
static void shell_refresh_desktop_launcher(shell_state*state);
static lv_obj_t*shell_create_icon_tile(
	shell_state*state,lv_obj_t*parent,const char*program,
	uint32_t size,uint32_t image_size
);
static void shell_show_launch_overlay(shell_state*state);
static void shell_hide_launch_overlay(shell_state*state);
static void shell_abort_launch(shell_state*state,const char*reason);
static void shell_refresh_mobile_nav(shell_state*state);
static lv_color_t shell_mobile_overlay_color(const shell_state*state);
static void shell_shade_set_progress(shell_state*state,int32_t value,bool settled);
static void shell_motion_page(shell_state*state,int direction);
static void shell_motion_cancel(shell_state*state,enum shell_motion_owner owner);
static void shell_motion_snap(shell_state*state,enum shell_motion_owner owner,int32_t value);
static bool shell_refresh_shade(shell_state*state);
static void shell_refresh_status_bar(shell_state*state);
static bool shell_update_clock(shell_state*state);
static void shell_build_mobile_nav_buttons(shell_state*state);
static lv_obj_t*shell_create_ime_button(lv_obj_t*parent,int32_t extent);
static int shell_build_ui(shell_state*state);
static int shell_save_prefs(const shell_state*state);
static int shell_toggle_rotation_lock(shell_state*state);
static void shell_close_shade_immediate(shell_state*state);
static int32_t shell_shade_closed_y(const shell_state*state);
static void shell_shade_apply_progress(shell_state*state,int32_t y);
static void shell_shade_animate_to(shell_state*state,int32_t target_y,bool closing);
static int shell_handheld_pause_ui(void*opaque,uint32_t generation);
static int shell_handheld_restore(
	void*opaque,uint32_t generation,uint32_t focus,uint32_t view
);
static void shell_handheld_neutralize_inputs(shell_state*state);
static void shell_refresh_handheld_overlay(shell_state*state);
static void shell_destroy_handheld_overlay(shell_state*state);
static uint32_t shell_handheld_focused_window(shell_state*state,uint64_t*birth);
static int shell_run_handheld_exercise(shell_state*state);
static int shell_run_launcher_exercise(shell_state*state);
static void shell_refresh_desktop_shortcut_widgets(shell_state*state);
static void shell_refresh_car_selection(shell_state*state);
static void shell_refresh_desktop_top_widgets(shell_state*state);
static int shell_build_desktop_shortcut_widgets(shell_state*state,lv_obj_t*screen);
static void shell_stock_refresh(aux_lv_window*window);
static uint64_t shell_now_ms(void);
static uint32_t shell_lv_tick(void);
static void shell_publish_workarea(shell_state*state,bool force);
static void shell_rotation_lock_changed(shell_state*state);
static int shell_build_ui(shell_state*state);
static void shell_refresh_mobile_workspace(shell_state*state);
static void shell_place_ime(shell_state*state);
static int shell_present_blit(aux_lv_window*window);
static void shell_apply_pointer_scale(shell_state*state);
static int shell_resolve_mode(shell_state*state);
static void shell_update_safe_area(shell_state*state);
static void shell_resolve_dpi(shell_state*state);

static int shell_ambient_draw(
	void*opaque,lv_obj_t*screen,const gui_watch_ambient_event*event,
	uint32_t background_argb
);

/* The applications pinned to the desktop's dock, in its order; the rest are found in Apps. */
static const char*const shell_dock_programs[]={
	"/bin/pkgd pkg launch org.auxiliaryos.terminal org.auxiliaryos.terminal.Main",
	"/bin/terminal",
	"/bin/pkgd pkg launch org.auxiliaryos.file-manager org.auxiliaryos.file-manager.Main",
	"/bin/file-manager",
	"/bin/pkgd pkg launch org.auxiliaryos.settings org.auxiliaryos.settings.Main",
	"/bin/settings",
	"/bin/pkgd pkg launch org.auxiliaryos.system-monitor org.auxiliaryos.system-monitor.Main",
	"/bin/system-monitor",
	"/bin/pkgd pkg launch org.auxiliaryos.text-editor org.auxiliaryos.text-editor.Main",
	"/bin/text-editor",
	"/bin/pkgd pkg launch org.auxiliaryos.calculator org.auxiliaryos.calculator.Main",
	"/bin/calculator",
	"/bin/pkgd pkg launch org.auxiliaryos.image-viewer org.auxiliaryos.image-viewer.Main",
	"/bin/image-viewer",
	"/bin/pkgd pkg launch org.auxiliaryos.bootmenu org.auxiliaryos.bootmenu.Main",
	"/bin/bootmenu",
};

/* Every application's entry, read once; the dock's are taken first and the rest after the command line's. */
static desktop_shell_launcher_apps shell_entries;

static int shell_seed_apps(shell_state*state){
	if(desktop_shell_launcher_apps_load_dir(&shell_entries,DESKTOP_SHELL_APPLICATIONS_DIR)<0)
		fprintf(stderr,"desktop-shell: %s: %s\n",DESKTOP_SHELL_APPLICATIONS_DIR,strerror(errno));
	if(desktop_shell_launcher_apps_load_registry(&shell_entries)<0)
		fprintf(stderr,"desktop-shell: package registry: %s\n",strerror(errno));
	for(size_t pin=0;pin<ARRAY_SIZE(shell_dock_programs);pin++)
		for(size_t index=0;index<shell_entries.count;index++)
			if(desktop_shell_program_is(shell_entries.items[index].program,shell_dock_programs[pin])&&
				desktop_shell_launcher_apps_add_entry(&state->apps,&shell_entries.items[index])<0)return -1;
	return 0;
}

/* After the applications the command line added, so the dock's stay first. */
static int shell_seed_utilities(shell_state*state){
	int result=0;
	state->dock_count=state->apps.count;
	for(size_t index=0;index<shell_entries.count&&!result;index++){
		bool present=false;
		for(size_t app=0;app<state->apps.count&&!present;app++)
			present=!strcmp(state->apps.items[app].program,shell_entries.items[index].program);
		/* A system entry also takes back its program from an -a application. */
		if((!present||shell_entries.items[index].system)&&
			desktop_shell_launcher_apps_add_entry(&state->apps,&shell_entries.items[index])<0)result=-1;
	}
	desktop_shell_launcher_apps_clear(&shell_entries);
	return result;
}

/* The icon theme's name for program: what its entry says, or the program's own name. */
static const char*shell_app_icon_name(const shell_state*state,const char*program){
	for(size_t index=0;state&&program&&index<state->apps.count;index++)
		if(state->apps.items[index].icon&&!strcmp(state->apps.items[index].program,program))
			return state->apps.items[index].icon;
	return gui_icon_name_for_program(program);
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

/* How many tiles fit across the drawer's panel. */
static uint32_t shell_launcher_columns(const shell_state*state,uint32_t panel_width){
	uint32_t inset=shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_INSET,state->prefs.dpi);
	uint32_t gap=shell_prefs_scale(8U,state->prefs.dpi);
	uint32_t tile=shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_TILE_WIDTH,state->prefs.dpi);
	uint32_t avail=panel_width>inset*2U?panel_width-inset*2U:panel_width;
	uint32_t columns=(avail+gap)/(tile+gap);
	return columns?columns:1U;
}

/* The drawer panel's height: its search bar and as many rows as the apps need. */
static uint32_t shell_launcher_window_height(const shell_state*state){
	uint32_t available,height,width,padding,gap,search_height;
	size_t columns,rows,count;
	uint64_t content_height;
	if(!state||state->height<=SHELL_PANEL_HEIGHT+SHELL_LAUNCHER_PAD*2)return 0;
	available=state->height-SHELL_PANEL_HEIGHT-SHELL_LAUNCHER_PAD*2;
	width=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	/* Same density-scaled sizes the launcher content is laid out with. */
	padding=shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_INSET,state->prefs.dpi);
	gap=shell_prefs_scale(8U,state->prefs.dpi);
	search_height=shell_prefs_scale(SHELL_LAUNCHER_SEARCH_HEIGHT,state->prefs.dpi);
	columns=shell_launcher_columns(state,width);
	count=state->apps.count?:1U;
	rows=count/columns+(count%columns!=0);
	content_height=(uint64_t)padding+search_height+gap+
		(uint64_t)rows*shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_TILE_HEIGHT,state->prefs.dpi)+
		(uint64_t)(rows-1U)*gap+padding;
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

static void shell_harden_chrome(lv_obj_t*obj){
	if(!obj)return;
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLL_WITH_ARROW);
	lv_obj_clear_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_set_scrollbar_mode(obj,LV_SCROLLBAR_MODE_OFF);
}

static int shell_fetch_task_preview(
	void*opaque,uint32_t id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	shell_state*state=opaque;
	if(!state){errno=EINVAL;return -1;}
	return gui_wm_client_snapshot(
		state->wm_path,id,birth,width,height,pixels,capacity,result
	);
}

static void shell_task_preview_release_gpu(void*opaque,const void*pixels){
	shell_state*state=opaque;
	if(state&&state->window&&pixels)
		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),pixels);
}

static void shell_task_preview_descriptor_delete(lv_event_t*event){
	lv_image_dsc_t*desc=lv_event_get_user_data(event);
	free(desc);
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
	descriptor->header.cf=LV_COLOR_FORMAT_XRGB8888;
	descriptor->header.flags=LV_IMAGE_FLAGS_USER1;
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
	lv_obj_set_size(image,(int32_t)width,(int32_t)height);
	lv_obj_align(image, LV_ALIGN_TOP_MID, 0, 0);
	/* Stretch to the aspect-preserved box size so cards stay crisp without distorting IME snapshots. */
	lv_obj_update_layout(image);
	lv_image_set_inner_align(image,LV_IMAGE_ALIGN_STRETCH);
	shell_harden_chrome(image);
	lv_obj_add_event_cb(
		image,shell_task_preview_descriptor_delete,LV_EVENT_DELETE,descriptor
	);
	return image;
}

static int shell_list_windows(
	const char*wm_path,struct wm_window_info**windows,size_t*count
){
	struct wm_window_info*list;
	size_t found=0;
	if(!windows||!count){errno=EINVAL;return -1;}
	*windows=NULL,*count=0;
	if(!(list=calloc(WM_SCENE_TASK_MAX,sizeof(*list))))return -1;
	if(gui_wm_client_scene_tasks(wm_path,list,WM_SCENE_TASK_MAX,&found)<0){
		free(list);
		return -1;
	}
	*windows=list,*count=found;
	return 0;
}

static bool shell_is_shell_surface(const char*title){
	return title&&(
		!strcmp(title,"Desktop Shell")||
		!strcmp(title,"Notifications")||
		!strcmp(title,"Window Frame")||
		!strcmp(title,"Lock Screen")||
		!strcmp(title,"System IME")||
		!strcmp(title,"Apps Launcher")||
		!strcmp(title,SHELL_SHADE_TITLE)||
		!strcmp(title,SHELL_HANDHELD_OVERLAY_TITLE)||
		!strcmp(title,SHELL_FPS_OVERLAY_TITLE)||
		!strcmp(title,"Session")||
		!strcmp(title,"Pointer Cursor")
	);
}

static uint32_t shell_handheld_focused_window(shell_state*state,uint64_t*birth){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint32_t focused=0;
	if(birth)*birth=0;
	if(!state||shell_list_windows(state->wm_path,&windows,&count)<0)return 0;
	for(size_t index=0;index<count;index++){
		struct wm_window_info*window=&windows[index];
		if(shell_is_shell_surface(window->title))continue;
		if(window->flags&WINDOW_STATE_FOCUSED){
			focused=window->id;
			if(birth)*birth=window->birth;
			break;
		}
	}
	free(windows);
	return focused;
}

static uint32_t shell_active_desktop_id(const shell_state*state){
	if(state&&state->active_desktop<state->desktops.count)
		return state->desktops.items[state->active_desktop];
	return WINDOW_UAPI_DESKTOP_DEFAULT;
}

static int shell_sync_desktops(shell_state*state){
	gui_window_client*client;
	gui_window_desktop active,desktop;
	desktop_shell_desktop_list*desktops;
	desktop_shell_desktop_list previous;
	uint32_t active_id=WINDOW_UAPI_DESKTOP_DEFAULT;
	size_t active_index;
	bool changed;
	if(!state||!state->window){errno=EINVAL;return -1;}
	if(state->requested_mode==SHELL_MODE_HANDHELD||shell_is_handheld(state))return 0;
	client=aux_lv_window_client(state->window);
	if(!client){errno=EINVAL;return -1;}
	if(state->desktops.count>state->desktops.capacity||
		(state->desktops.count&&!state->desktops.items)){
		state->desktops=(desktop_shell_desktop_list){0};
	}
	if(state->desktop_scratch.count>state->desktop_scratch.capacity||
		(state->desktop_scratch.count&&!state->desktop_scratch.items)){
		state->desktop_scratch=(desktop_shell_desktop_list){0};
	}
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
		/*
		 * Seeding can lose a desktop to a transient EBUSY from a busy
		 * compositor, so keep retrying until every initial desktop either
		 * exists or has been created once.
		 */
		if(!state->desktops_seeded){
			bool seeded=true;
			for(uint32_t requested=1;requested<SHELL_INITIAL_DESKTOPS;requested++)
				if(gui_window_client_desktop_create(client,requested,&desktop)<0&&
					errno!=EEXIST)seeded=false;
			state->desktops_seeded=seeded;
		}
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
	changed=state->desktops.count!=desktops->count||state->active_desktop!=active_index||
		(state->desktops.count&&!state->desktops.items);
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

static gui_rect shell_panel_session_rect(uint32_t width){
	desktop_shell_tab_layout layout=shell_desktop_tabs_layout(width);
	if(layout.right_reserve<=SHELL_PANEL_COMPACT_RIGHT_RESERVE||
		width<layout.right_reserve)return (gui_rect){0};
	return (gui_rect){
		.x=(int32_t)(width-layout.right_reserve+SHELL_PANEL_SESSION_LEFT_GAP),
		.y=SHELL_PX(6U),
		.width=SHELL_PANEL_SESSION_WIDTH,
		.height=shell_prefs_px(28U),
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

static size_t shell_filter_task_windows(
	struct wm_window_info*windows,size_t count,uint32_t desktop
){
	size_t visible=0;
	for(size_t index=0;index<count;index++){
		if(windows[index].desktop_id!=desktop)continue;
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

static int shell_taskbar_snapshot(
	shell_state*state,desktop_shell_taskbar*bar,
	struct wm_window_info**windows,size_t*count
){
	if(!state||!bar||!windows||!count){errno=EINVAL;return -1;}
	*windows=NULL,*count=0;
	if(shell_list_windows(state->wm_path,windows,count)<0)return -1;
	*count=shell_filter_task_windows(
		*windows,*count,shell_active_desktop_id(state)
	);
	desktop_shell_taskbar_launch_reconcile(
		&state->taskbar_launches,*windows,*count,shell_now_ms()
	);
	/* The taskbar lists open windows only; launching belongs to Apps. */
	if(desktop_shell_taskbar_build(
		bar,&state->apps,0,*windows,*count,
		shell_active_desktop_id(state)
	)<0){
		int saved=errno;
		desktop_shell_taskbar_clear(bar);
		free(*windows),*windows=NULL,*count=0;
		errno=saved;
		return -1;
	}
	return 0;
}

static size_t shell_taskbar_selected(
	shell_state*state,const desktop_shell_taskbar*bar,
	const struct wm_window_info*windows,size_t count
){
	size_t selected=desktop_shell_taskbar_item_active_index(
		bar,windows,count,state->active_window_id
	);
	if(selected!=SIZE_MAX&&bar->items[selected].window_index<count){
		const struct wm_window_info*window=&windows[bar->items[selected].window_index];
		if(state->active_window_id!=window->id)state->task_page_follow_active=true;
		state->active_window_id=window->id;
		state->active_window_birth=window->birth;
		strncpy(
			state->active_title,window->title[0]?window->title:"App",
			sizeof(state->active_title)-1
		);
		state->active_title[sizeof(state->active_title)-1]=0;
	}else if(selected==SIZE_MAX){
		state->active_window_id=0;
		state->active_window_birth=0;
		state->active_title[0]=0;
	}
	return selected;
}

/* The time, and on the desktop panel the battery ahead of it. */
static char shell_clock_text[48]="--:--";
static char shell_clock_shown[48];

/* A battery glyph for the level, a bolt ahead of it while charging, then the percentage. */
static void shell_battery_text(const desktop_shell_battery*battery,char*text,size_t size){
	const char*glyph;
	if(!size)return;
	text[0]=0;
	if(!battery||!battery->present)return;
	if(battery->percent>=90U)glyph=LV_SYMBOL_BATTERY_FULL;
	else if(battery->percent>=65U)glyph=LV_SYMBOL_BATTERY_3;
	else if(battery->percent>=40U)glyph=LV_SYMBOL_BATTERY_2;
	else if(battery->percent>=15U)glyph=LV_SYMBOL_BATTERY_1;
	else glyph=LV_SYMBOL_BATTERY_EMPTY;
	snprintf(
		text,size,"%s%s %u%%",battery->charging?LV_SYMBOL_CHARGE:"",glyph,
		(unsigned)battery->percent
	);
}

static bool shell_read_battery(shell_state*state){
	desktop_shell_battery battery;
	if(!state->battery_due)return false;
	state->battery_due=false;
	if(desktop_shell_battery_read(NULL,&battery)<0)battery=(desktop_shell_battery){0};
	if(battery.present==state->battery.present&&battery.charging==state->battery.charging&&
		battery.percent==state->battery.percent)return false;
	state->battery=battery;
	return true;
}

static void shell_poll_wallpaper_power(shell_state*state,uint64_t now){
	if(state->prefs.wallpaper!=SHELL_PREFS_WALLPAPER_LIVE){
		state->wallpaper_power_poll_ms=0;
		return;
	}
	if(now<state->wallpaper_power_poll_ms)return;
	state->wallpaper_power_poll_ms=now+SHELL_WALLPAPER_POWER_POLL_MS;
	state->wallpaper_thermal_throttled=shell_wallpaper_thermal_throttled(NULL);
	state->wallpaper_display_on=shell_wallpaper_display_on_bus(gui_bus(),state->output);
}

static void shell_status_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	shell_state*state=userdata;
	(void)bus;
	state->battery_due=true;
	if(message->type==IPCBUS_MSG_HANGUP){
		if(subscription==state->battery_watch)state->battery_watch=-1;
		(void)ipcbus_close(subscription);
		state->status_watch_retry_ms=shell_now_ms()+SHELL_WM_SUBSCRIBE_RETRY_MS;
	}
}

static void shell_status_watch(shell_state*state,uint64_t now){
	if(state->status_watch_retry_ms&&now<state->status_watch_retry_ms)return;
	if(state->battery_watch<0)
		state->battery_watch=desktop_shell_battery_watch(gui_bus(),shell_status_changed,state);
	state->status_watch_retry_ms=state->battery_watch>=0?0:now+SHELL_WM_SUBSCRIBE_RETRY_MS;
}

static void shell_output_caps_event(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	shell_state*state=userdata;
	(void)bus,(void)subscription;
	if(!state||!message)return;
	if(message->type==IPCBUS_MSG_EVENT||message->type==IPCBUS_MSG_LOST||
		message->type==IPCBUS_MSG_UP)state->output_caps_due=true;
	if(message->type==IPCBUS_MSG_HANGUP){
		state->output_caps_watch=-1;
		state->output_caps_watch_retry_ms=shell_now_ms()+1000U;
		state->output_caps_due=true;
		(void)ipcbus_close(subscription);
	}
}

static void shell_output_caps_watch_retry(shell_state*state,uint64_t now){
	int bus;
	if(!state||state->output_caps_watch>=0||
		(state->output_caps_watch_retry_ms&&now<state->output_caps_watch_retry_ms))return;
	if((bus=gui_bus())<0){state->output_caps_watch_retry_ms=now+1000U;return;}
	state->output_caps_watch=ipcbus_subscribe(
		bus,"/kernel/window","OutputsChanged",shell_output_caps_event,state
	);
	if(state->output_caps_watch>=0){
		state->output_caps_watch_retry_ms=0;
		state->output_caps_due=true;
	}else state->output_caps_watch_retry_ms=now+1000U;
}

static void shell_relaunch_event(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	shell_state*state=userdata;
	const char*package;
	int64_t pid,start;
	(void)bus,(void)subscription;
	if(!state||!message)return;
	/* Nothing comes to the front of a locked screen, nor once it is unlocked. */
	if(message->type!=IPCBUS_MSG_EVENT||message->uid||state->locked||
		!ipcbus_view_int(ipcbus_view_get(message->value,"pid"),&pid)||pid<=0||pid>INT_MAX||
		!ipcbus_view_int(ipcbus_view_get(message->value,"start_ns"),&start)||start<=0||
		!(package=ipcbus_view_string(ipcbus_view_get(message->value,"package"),NULL))||
		!package[0]||strlen(package)>=sizeof(state->relaunch_package))return;
	state->relaunch_pid=(pid_t)pid,state->relaunch_start=(uint64_t)start;
	strcpy(state->relaunch_package,package);
}

/* The subscription outlives pkgd and holds for its next run. */
static void shell_relaunch_watch_retry(shell_state*state,uint64_t now){
	if(state->relaunch_watch>=0||
		(state->relaunch_watch_retry_ms&&now<state->relaunch_watch_retry_ms))return;
	state->relaunch_watch=ipcbus_subscribe(
		gui_bus(),"/system/apps",PKGD_APPS_RELAUNCHED,shell_relaunch_event,state
	);
	state->relaunch_watch_retry_ms=state->relaunch_watch>=0?0:now+SHELL_WM_SUBSCRIBE_RETRY_MS;
}

static const struct wm_window_info*shell_relaunched_window(
	const struct wm_window_info*windows,size_t count,pid_t pid,const char*package
){
	for(size_t index=0;index<count;index++)
		if(windows[index].owner_pid==pid&&!strcmp(windows[index].application,package)&&
			!shell_is_shell_surface(windows[index].title))return &windows[index];
	return NULL;
}

/* An app that is still starting has no window yet and comes to the front with it. */
static void shell_raise_relaunched(shell_state*state){
	struct wm_window_info*windows=NULL;
	const struct wm_window_info*window;
	size_t count=0;
	uint64_t start=0;
	pid_t pid=state->relaunch_pid;
	state->relaunch_pid=0;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return;
	window=shell_relaunched_window(windows,count,pid,state->relaunch_package);
	/* Checked after the list: the process that took the launch may be gone and its number reused. */
	if(window&&task_lookup_start_bus(gui_bus(),pid,&start)==0&&start==state->relaunch_start){
		for(size_t index=0;index<state->desktops.count;index++)
			if(state->desktops.items[index]==window->desktop_id&&
				shell_activate_desktop(state,index)<0)
				fprintf(stderr,"desktop-shell: desktop of a relaunched app: %s\n",strerror(errno));
		if(shell_activate_task_id(window->id,window->birth,window->title)<0)
			fprintf(stderr,"desktop-shell: raise a relaunched app: %s\n",strerror(errno));
	}
	free(windows);
}

static void shell_refresh_clock_text(void){
	struct timespec now;
	struct tm local;
	char time_text[16],battery_text[32];
	/* Without a real-time clock the time stays unknown, but the battery is still worth showing. */
	if(clock_gettime(CLOCK_REALTIME,&now)<0||!localtime_r(&now.tv_sec,&local)||
		!strftime(time_text,sizeof(time_text),"%H:%M",&local))
		snprintf(time_text,sizeof(time_text),"--:--");
	/* The desktop panel carries the battery beside its clock; a phone keeps it with the status icons. */
	shell_battery_text(&shell_main.battery,battery_text,sizeof(battery_text));
	if(shell_main.ui_mode==SHELL_MODE_MOBILE||!battery_text[0])
		snprintf(shell_clock_text,sizeof(shell_clock_text),"%s",time_text);
	else snprintf(shell_clock_text,sizeof(shell_clock_text),"%s  %s",battery_text,time_text);
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE&&shell_main.wifi_connected){
		char text[sizeof(shell_clock_text)];
		snprintf(text,sizeof(text),"%s  %s",LV_SYMBOL_WIFI,shell_clock_text);
		memcpy(shell_clock_text,text,sizeof(shell_clock_text));
	}
}

/* What a control in the desktop's top bar is, which decides how Material dresses it. */
typedef enum shell_top_kind{
	/* Apps: a tonal button, in the primary colour while the drawer is open. */
	SHELL_TOP_TONAL,
	/* Power and the page arrows: icon buttons. */
	SHELL_TOP_ICON,
	/* A desktop's number: round, filled while it is the one shown. */
	SHELL_TOP_TAB,
	/* A window: a filter chip, outlined until it holds the focus. */
	SHELL_TOP_TASK,
}shell_top_kind;

static void shell_style_desktop_top_button(lv_obj_t*button,shell_top_kind kind,bool active){
	const aux_m3_scheme*m3=&shell_main.m3;
	lv_color_t fill,ink;
	bool filled;
	if(!button)return;
	switch(kind){
	case SHELL_TOP_TONAL:
		filled=true;
		fill=active?m3->primary:m3->secondary_container;
		ink=active?m3->on_primary:m3->on_secondary_container;
		break;
	case SHELL_TOP_TAB:case SHELL_TOP_TASK:
		filled=active;
		fill=m3->secondary_container;
		ink=active?m3->on_secondary_container:m3->on_surface_variant;
		break;
	default:
		filled=false;
		fill=m3->surface_container;
		ink=m3->on_surface_variant;
		break;
	}
	lv_obj_set_style_bg_color(button,fill,0);
	lv_obj_set_style_bg_opa(button,filled?LV_OPA_COVER:LV_OPA_TRANSP,0);
	/* Hover and press lay the text colour over the button, as Material's state layers do. */
	lv_obj_set_style_bg_color(button,filled?lv_color_mix(ink,fill,LV_OPA_10):ink,LV_STATE_HOVERED);
	lv_obj_set_style_bg_opa(button,filled?LV_OPA_COVER:LV_OPA_10,LV_STATE_HOVERED);
	lv_obj_set_style_bg_color(button,filled?lv_color_mix(ink,fill,LV_OPA_20):ink,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,filled?LV_OPA_COVER:LV_OPA_20,LV_STATE_PRESSED);
	lv_obj_set_style_text_color(button,ink,0);
	lv_obj_set_style_border_color(button,m3->outline_variant,0);
	lv_obj_set_style_border_width(button,kind==SHELL_TOP_TASK&&!active?SHELL_PX(1U):0,0);
	lv_obj_set_style_radius(button,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_outline_color(button,m3->primary,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_width(button,SHELL_PX(2U),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_pad(button,SHELL_PX(1U),LV_STATE_FOCUS_KEY);
	shell_harden_chrome(button);
}

static lv_obj_t*shell_create_desktop_top_button(
	lv_obj_t*parent,shell_top_kind kind,const char*text,uint32_t width,
	bool active,const lv_image_dsc_t*icon
){
	int32_t inset=icon?(int32_t)SHELL_TASK_ICON_SIZE+SHELL_PX(4U):0;
	lv_obj_t*button,*label;
	if(!parent||!width)return NULL;
	button=lv_button_create(parent);
	if(!button)return NULL;
	lv_obj_set_size(button,(int32_t)width,SHELL_PX(32U));
	shell_style_desktop_top_button(button,kind,active);
	/* The icon and label offsets below are the whole inset; no theme padding adds to them. */
	lv_obj_set_style_pad_all(button,0,0);
	if(icon){
		/* The window's own icon sits ahead of its title, as in the titlebar. */
		lv_obj_t*image=lv_image_create(button);
		if(image){
			lv_image_set_src(image,icon);
			lv_obj_set_size(
				image,(int32_t)SHELL_TASK_ICON_SIZE,
				(int32_t)SHELL_TASK_ICON_SIZE
			);
			lv_obj_align(image,LV_ALIGN_LEFT_MID,SHELL_PX(8U),0);
			lv_obj_clear_flag(image,LV_OBJ_FLAG_CLICKABLE);
			lv_obj_add_flag(image,LV_OBJ_FLAG_EVENT_BUBBLE);
		}else inset=0;
	}
	label=lv_label_create(button);
	if(!label){
		lv_obj_delete(button);
		return NULL;
	}
	/* The label takes the button's text colour, which follows its kind and state. */
	aux_lv_label_setup_ttf(
		label,aux_lv_font_small(),(int32_t)width-SHELL_PX(12U)-inset,text
	);
	lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	/* A title follows its icon; a bare control such as a page arrow stays centred. */
	if(inset){
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_LEFT,0);
		lv_obj_align(label,LV_ALIGN_LEFT_MID,SHELL_PX(8U)+inset,0);
	}else{
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_align(label,LV_ALIGN_CENTER,0,0);
	}
	lv_obj_clear_flag(label,LV_OBJ_FLAG_CLICKABLE);
	return button;
}

static void shell_activate_desktop_button(lv_event_t*event){
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	if(shell_activate_desktop(&shell_main,index)<0)
		fprintf(
			stderr,"desktop-shell: activate desktop %zu: %s\n",
			index,strerror(errno)
		);
}

static void shell_desktop_page_previous(lv_event_t*event){
	(void)event;
	if(shell_main.desktop_page)shell_main.desktop_page--;
	shell_main.desktop_page_follow_active=false;
	shell_chrome_dirty=true;
}

static void shell_desktop_page_next(lv_event_t*event){
	desktop_shell_tab_layout layout=shell_desktop_tabs_layout(shell_main.width);
	(void)event;
	if(shell_main.desktop_page+1U<layout.page_count)shell_main.desktop_page++;
	shell_main.desktop_page_follow_active=false;
	shell_chrome_dirty=true;
}

static void shell_task_page_previous(lv_event_t*event){
	(void)event;
	if(shell_panel_page_tasks(-1)<0)
		fprintf(stderr,"desktop-shell: taskbar: %s\n",strerror(errno));
}

static void shell_task_page_next(lv_event_t*event){
	(void)event;
	if(shell_panel_page_tasks(1)<0)
		fprintf(stderr,"desktop-shell: taskbar: %s\n",strerror(errno));
}

static void shell_refresh_desktop_top_widgets(shell_state*state){
	desktop_shell_tab_layout tabs;
	shell_taskbar_layout tasks;
	desktop_shell_taskbar bar={0};
	struct wm_window_info*windows=NULL;
	size_t count=0,selected=SIZE_MAX;
	if(!state||!state->task_bar)return;
	shell_style_desktop_top_button(state->desktop_apps,SHELL_TOP_TONAL,state->launcher_open);
	if(state->clock_label){
		lv_label_set_text(state->clock_label,shell_clock_text);
		lv_obj_set_style_text_color(state->clock_label,state->m3.on_surface,0);
	}
	if(state->desktop_session)
		shell_style_desktop_top_button(state->desktop_session,SHELL_TOP_ICON,false);
	if(state->ime_button&&state->desktop_top)
		shell_style_desktop_top_button(state->ime_button,SHELL_TOP_ICON,false);
	shell_clear_children(state->task_bar);
	tabs=shell_desktop_tabs_layout(state->width);
	for(size_t slot=0;slot<tabs.shown;slot++){
		char label[12];
		lv_obj_t*button;
		size_t index=tabs.first+slot;
		(void)snprintf(label,sizeof(label),"%zu",index+1U);
		button=shell_create_desktop_top_button(
			state->task_bar,SHELL_TOP_TAB,label,tabs.item_width,
			index==state->active_desktop,NULL
		);
		if(!button)break;
		lv_obj_add_event_cb(
			button,shell_activate_desktop_button,LV_EVENT_CLICKED,
			(void*)(uintptr_t)index
		);
	}
	if(tabs.paged){
		lv_obj_t*previous=shell_create_desktop_top_button(state->task_bar,SHELL_TOP_ICON,"<",tabs.page_width,false,NULL);
		lv_obj_t*next=shell_create_desktop_top_button(state->task_bar,SHELL_TOP_ICON,">",tabs.page_width,false,NULL);
		if(previous)lv_obj_add_event_cb(
			previous,shell_desktop_page_previous,LV_EVENT_CLICKED,NULL
		);
		if(next)lv_obj_add_event_cb(
			next,shell_desktop_page_next,LV_EVENT_CLICKED,NULL
		);
	}
	if(shell_taskbar_snapshot(state,&bar,&windows,&count)==0)
		selected=shell_taskbar_selected(state,&bar,windows,count);
	tasks=shell_taskbar_layout_make(state->width,bar.count,state->task_page);
	if(state->task_page_follow_active&&selected!=SIZE_MAX&&tasks.capacity){
		state->task_page=selected/tasks.capacity;
		tasks=shell_taskbar_layout_make(state->width,bar.count,state->task_page);
		state->task_page_follow_active=false;
	}else state->task_page=tasks.page;
	for(size_t slot=0;slot<tasks.shown;slot++){
		size_t index=tasks.first+slot;
		const desktop_shell_taskbar_item*item=&bar.items[index];
		const desktop_shell_launcher_app*app=item->app_index<state->apps.count?
			&state->apps.items[item->app_index]:NULL;
		const struct wm_window_info*window=item->window_index<count?
			&windows[item->window_index]:NULL;
		const char*title=window?(window->title[0]?window->title:"App"):
			(app?desktop_shell_launcher_app_title(app):"App");
		static const char ellipsis[]="...";
		char clipped[WINDOW_TITLE_MAX];
		size_t length=strlen(title);
		/* The room the button leaves its label beside the icon. */
		uint32_t reserve=(uint32_t)SHELL_PX(12U)+SHELL_TASK_ICON_SIZE+(uint32_t)SHELL_PX(4U);
		size_t text_width=tasks.item_width>reserve?tasks.item_width-reserve:0;
		size_t limit=shell_task_title_limit(title,length,aux_lv_font_small(),text_width);
		lv_obj_t*button;
		if(limit<length){
			/* A cut title ends in an ellipsis, which takes its share of the width. */
			lv_font_glyph_dsc_t glyph;
			size_t dots=0;
			if(lv_font_get_glyph_dsc(aux_lv_font_small(),&glyph,'.',0)){
				dots=(size_t)glyph.adv_w*(sizeof(ellipsis)-1U);
				lv_font_glyph_release_draw_data(&glyph);
			}
			limit=shell_task_title_limit(title,length,aux_lv_font_small(),text_width>dots?text_width-dots:0);
		}
		if(limit>=sizeof(clipped)-sizeof(ellipsis))limit=sizeof(clipped)-sizeof(ellipsis);
		if(limit>length)limit=length;
		memcpy(clipped,title,limit);
		clipped[limit]=0;
		if(limit<length)strlcat(clipped,ellipsis,sizeof(clipped));
		{
			char icon_name[WM_ICON_NAME_MAX];
			const char*icon_name_source=window?
				gui_icon_name_for_pid(window->owner_pid,icon_name,sizeof(icon_name)):
				(app&&app->icon&&app->icon[0]?app->icon:
					gui_icon_name_for_program(app?app->program:NULL));
			button=shell_create_desktop_top_button(
				state->task_bar,SHELL_TOP_TASK,clipped,tasks.item_width,
				index==selected,shell_pool_icon(state,icon_name_source,SHELL_TASK_ICON_SIZE)
			);
		}
		if(!button)break;
		if(window){
			shell_task_ref*ref=shell_task_ref_attach(button,window);
			if(ref)lv_obj_add_event_cb(button,shell_activate_taskbar_item,LV_EVENT_CLICKED,ref);
		}
		else if(app)lv_obj_add_event_cb(
			button,shell_launch_taskbar,LV_EVENT_CLICKED,(void*)app->program
		);
	}
	if(tasks.paged){
		lv_obj_t*previous=shell_create_desktop_top_button(state->task_bar,SHELL_TOP_ICON,"<",SHELL_TASK_PAGE_WIDTH,false,NULL);
		lv_obj_t*next=shell_create_desktop_top_button(state->task_bar,SHELL_TOP_ICON,">",SHELL_TASK_PAGE_WIDTH,false,NULL);
		if(previous)lv_obj_add_event_cb(
			previous,shell_task_page_previous,LV_EVENT_CLICKED,NULL
		);
		if(next)lv_obj_add_event_cb(
			next,shell_task_page_next,LV_EVENT_CLICKED,NULL
		);
	}
	desktop_shell_taskbar_clear(&bar);
	free(windows);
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

static int shell_present_desktop_chrome(bool include_brand){
	gui_window_client*client;
	gui_rect panel;
	gui_window_info info;
	lv_obj_t*screen;
	bool refresh_workspace=include_brand||shell_desktop_shortcuts_dirty||
		shell_main.desktop_shortcut_rebuild;
	if(!shell_main.window)return 0;
	client=aux_lv_window_client(shell_main.window);
	if(!client||gui_window_client_get_info(client,&info)<0)return -1;
	if(shell_main.desktop_shortcut_rebuild){
		screen=(lv_obj_t*)aux_lv_window_screen(shell_main.window);
		if(!screen)return -1;
		if(shell_main.desktop_workspace)lv_obj_delete(shell_main.desktop_workspace);
		shell_main.desktop_workspace=NULL;
		shell_main.desktop_dock=NULL;
		if(shell_build_desktop_shortcut_widgets(&shell_main,screen)<0)return -1;
		shell_main.desktop_shortcut_rebuild=false;
	}
	shell_desktop_tabs_follow_active(info.width);
	if(refresh_workspace)shell_refresh_desktop_shortcut_widgets(&shell_main);
	shell_refresh_desktop_top_widgets(&shell_main);
	if(refresh_workspace){
		shell_stock_refresh(shell_main.window);
		if(aux_lv_window_present(shell_main.window)<0)return -1;
	}else{
		panel=(gui_rect){
			0,0,info.width,
			info.height<SHELL_PANEL_HEIGHT?info.height:SHELL_PANEL_HEIGHT,
		};
		if(aux_lv_window_refresh_rect(shell_main.window,&panel)<0)return -1;
	}
	memcpy(shell_clock_shown,shell_clock_text,sizeof(shell_clock_shown));
	shell_chrome_dirty=false;
	shell_desktop_shortcuts_dirty=false;
	shell_main.desktop_shortcut_rebuild=false;
	shell_publish_workarea(&shell_main,true);
	return shell_publish_accessibility(&shell_main);
}

static void shell_set_desktop_shortcut_page(shell_state*state,size_t page){
	const desktop_shell_launcher_page*layout;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP||state->launcher_open)return;
	layout=&state->desktop_shortcut_layout.page;
	if(page>=layout->page_count||page==layout->page)return;
	state->desktop_shortcut_page=page;
	state->desktop_shortcut_rebuild=true;
	shell_desktop_shortcuts_dirty=true;
	shell_chrome_dirty=true;
}

static void shell_desktop_shortcut_previous(lv_event_t*event){
	(void)event;
	if(shell_main.desktop_shortcut_layout.page.page)
		shell_set_desktop_shortcut_page(
			&shell_main,shell_main.desktop_shortcut_layout.page.page-1U
		);
}

static void shell_desktop_shortcut_next(lv_event_t*event){
	(void)event;
	if(shell_main.desktop_shortcut_layout.page.page+1U<
		shell_main.desktop_shortcut_layout.page.page_count)
		shell_set_desktop_shortcut_page(
			&shell_main,shell_main.desktop_shortcut_layout.page.page+1U
		);
}


static int shell_present_desktop_clock(shell_state*state){
	gui_rect damage;
	lv_area_t area;
	lv_obj_t*target;
	if(!state||!state->window||!state->clock_label){errno=EINVAL;return -1;}
	lv_label_set_text(state->clock_label,shell_clock_text);
	target=state->desktop_clock_box?state->desktop_clock_box:state->clock_label;
	lv_obj_update_layout(target);
	lv_obj_get_coords(target,&area);
	if(area.x2<area.x1||area.y2<area.y1){errno=EINVAL;return -1;}
	damage=(gui_rect){
		.x=area.x1,
		.y=area.y1,
		.width=(uint32_t)(area.x2-area.x1+1),
		.height=(uint32_t)(area.y2-area.y1+1),
	};
	if(aux_lv_window_refresh_rect(state->window,&damage)<0)return -1;
	memcpy(shell_clock_shown,shell_clock_text,sizeof(shell_clock_shown));
	return shell_publish_accessibility(state);
}

static void shell_stock_refresh(aux_lv_window*window){
	lv_obj_t*screen=window?(lv_obj_t*)aux_lv_window_screen(window):NULL;
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	bool invalidation_enabled;
	if(!display)return;
	invalidation_enabled=lv_display_is_invalidation_enabled(display);
	/*
	 * A display that tracks its own damage redraws only what changed: on a
	 * dense screen a whole repaint of the wallpaper costs far more than any
	 * change made to the shell. One that does not track it repaints whole.
	 */
	if(invalidation_enabled){
		lv_refr_now(display);
		return;
	}
	lv_display_enable_invalidation(display,true);
	lv_obj_invalidate(screen);
	lv_refr_now(display);
	lv_display_enable_invalidation(display,false);
}

static bool shell_motion_busy(const shell_state*state){
	if(!state||state->once||state->ui_mode!=SHELL_MODE_MOBILE)return false;
	return lv_anim_count_running()>0||state->home_drag_locked||
		state->shade_dragging||state->mobile_task_scroll.active||
		state->mobile_tasks_exiting||state->launch_waiting||
		(state->wm_transition_quiet_until_ms&&
		 shell_now_ms()<state->wm_transition_quiet_until_ms);
}

/* While something moves the tree waits: the main loop publishes it once the motion ends. */
static int shell_publish_settled_accessibility(shell_state*state){
	if(shell_motion_busy(state)){
		state->accessibility_dirty=true;
		state->accessibility_due_ms=shell_now_ms()+180U;
		return 0;
	}
	return shell_publish_accessibility(state);
}

static int shell_present_blit(aux_lv_window*window){
	if(!window)return 0;
	if(window==shell_main.window){
		if(shell_main.ui_mode!=SHELL_MODE_MOBILE)
			return shell_present_desktop_chrome(false);
		shell_stock_refresh(window);
		if(shell_main.shade_overlay&&shell_main.shade_window){
			lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(shell_main.shade_window);
			/* Only what changed: LVGL clears each redrawn area of an alpha display itself. */
			if(screen)lv_refr_now(lv_obj_get_display(screen));
			if(aux_lv_window_present(shell_main.shade_window)<0)return -1;
		}
			if(shell_main.handheld_overlay_window&&
				shell_main.handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE&&
				aux_lv_window_present(shell_main.handheld_overlay_window)<0)return -1;
	}
	if(aux_lv_window_present(window)<0)return -1;
	return shell_publish_settled_accessibility(&shell_main);
}

static void shell_apply_display_theme(shell_state*state,lv_obj_t*screen){
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	lv_theme_t*theme;
	bool dark;
	if(!state||!display)return;
	(void)aux_lv_fonts_init();
	dark=state->theme_kind!=SHELL_THEME_LIGHT;
	theme=lv_theme_default_init(
		display,state->theme.accent,lv_palette_main(LV_PALETTE_TEAL),
		dark,aux_lv_font_normal()
	);
	if(theme)lv_display_set_theme(display,theme);
	aux_lv_fonts_apply(display);
}

static void shell_finish_ttf_apply(shell_state*state){
	if(!shell_need_ttf_apply||!state||!state->window)return;
	if(!state->once&&state->ui_mode==SHELL_MODE_DESKTOP){
		shell_refresh_clock_text();
		(void)shell_present_desktop_chrome(true);
	}
	shell_need_ttf_apply=false;
}

static const char*shell_app_glyph(const char*program){
	if(!program)return "?";
	if(desktop_shell_program_is(program,"/bin/terminal"))return "T";
	if(desktop_shell_program_is(program,"/bin/file-manager"))return "F";
	if(desktop_shell_program_is(program,"/bin/settings"))return "S";
	if(desktop_shell_program_is(program,"/bin/system-monitor"))return "M";
	if(desktop_shell_program_is(program,"/bin/text-editor"))return "E";
	if(desktop_shell_program_is(program,"/bin/calculator"))return "C";
	if(desktop_shell_program_is(program,"/bin/image-viewer"))return "I";
	if(desktop_shell_program_is(program,"/bin/bootmenu"))return "B";
	return "?";
}

static lv_color_t shell_app_color(const char*program,lv_color_t fallback){
	if(!program)return fallback;
	if(desktop_shell_program_is(program,"/bin/terminal"))return lv_palette_main(LV_PALETTE_GREEN);
	if(desktop_shell_program_is(program,"/bin/file-manager"))return lv_palette_main(LV_PALETTE_ORANGE);
	if(desktop_shell_program_is(program,"/bin/settings"))return lv_palette_main(LV_PALETTE_DEEP_PURPLE);
	if(desktop_shell_program_is(program,"/bin/system-monitor"))return lv_palette_main(LV_PALETTE_TEAL);
	if(desktop_shell_program_is(program,"/bin/text-editor"))return lv_palette_main(LV_PALETTE_BLUE);
	if(desktop_shell_program_is(program,"/bin/calculator"))return lv_palette_main(LV_PALETTE_RED);
	if(desktop_shell_program_is(program,"/bin/image-viewer"))return lv_palette_main(LV_PALETTE_PURPLE);
	if(desktop_shell_program_is(program,"/bin/bootmenu"))return lv_palette_main(LV_PALETTE_INDIGO);
	return fallback;
}

static void shell_signal(int signal_number){
	if(signal_number==SIGCHLD)shell_child_event=1;
	else shell_stopping=1;
}

static void shell_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"LVGL desktop/mobile shell (decorations via window-manager).\n\n"
		"  -d, --display=INDEX      use output INDEX (default: 0)\n"
		"  -w, --wm=PATH            the window manager's bus path (default: %sINDEX)\n"
		"  -i, --input=DEVICE       evdev touch/keyboard device (repeatable)\n"
		"      --input-display=DISPLAY:DEVICE bind input to one display\n"
		"  -a, --app=NAME=PROGRAM   add or replace an application (repeatable)\n"
		"  -m, --mode=MODE          auto, desktop, mobile, handheld, tablet, eink, watch, or car\n"
		"  -t, --theme=THEME        dark, light, or high-contrast\n"
		"      --nav=MODE           buttons or gestures\n"
		"      --dpi=N              display DPI (default from prefs)\n"
		"      --cutout=X,Y,W,H     punch-hole cutout rectangle\n"
		"      --session-pid=PID    desktop-session supervisor PID\n"
		"      --touchpad-wm=PATH   route this screen's touch to a desktop WM\n"
		"      --kiosk=PROGRAM      start one protected fullscreen program\n"
#if defined(AUXILIARYOS_APP_E2E_TEST)
		"      --test-launch=PROGRAM run a shipped app credential test\n"
#endif
		"      --exercise-launcher  exercise mobile launcher input through the WM\n"
		"      --once               render once and exit\n"
		"  -h, --help               display this help and exit\n",
		name,WM_BUS_PREFIX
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

static int shell_parse_theme(const char*text,shell_theme_kind*theme){
	if(!strcmp(text,"dark"))*theme=SHELL_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=SHELL_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=SHELL_THEME_HIGH_CONTRAST;
	else return -1;
	return 0;
}

static int shell_parse_watch_shape(const char*text,gui_watch_shape*shape){
	if(!text||!shape)return -1;
	if(!strcmp(text,"square"))*shape=GUI_WATCH_SHAPE_SQUARE;
	else if(!strcmp(text,"round"))*shape=GUI_WATCH_SHAPE_ROUND;
	else return -1;
	return 0;
}

static int shell_parse_watch_input(const char*text,gui_watch_input*input){
	if(!text||!input)return -1;
	if(!strcmp(text,"touch"))*input=GUI_WATCH_INPUT_TOUCH;
	else if(!strcmp(text,"buttons"))*input=GUI_WATCH_INPUT_BUTTONS;
	else if(!strcmp(text,"mixed"))*input=GUI_WATCH_INPUT_MIXED;
	else return -1;
	return 0;
}

static shell_prefs_theme shell_theme_to_prefs(shell_theme_kind theme){
	if(theme==SHELL_THEME_LIGHT)return SHELL_PREFS_THEME_LIGHT;
	if(theme==SHELL_THEME_HIGH_CONTRAST)return SHELL_PREFS_THEME_HIGH_CONTRAST;
	return SHELL_PREFS_THEME_DARK;
}

static void shell_sync_from_prefs(shell_state*state){
	shell_prefs_mode mode=state->mode_set?state->output_mode:state->prefs.mode;
	state->watch_mode=mode==SHELL_PREFS_MODE_WATCH;
	state->watch_buttons=state->prefs.watch_input!=GUI_WATCH_INPUT_TOUCH;
	state->watch_shape=state->prefs.watch_shape;
	if(mode==SHELL_PREFS_MODE_DESKTOP)
		state->requested_mode=SHELL_MODE_DESKTOP;
	else if(mode==SHELL_PREFS_MODE_MOBILE)
		state->requested_mode=SHELL_MODE_MOBILE;
	else if(mode==SHELL_PREFS_MODE_HANDHELD)
		state->requested_mode=SHELL_MODE_HANDHELD;
	else if(mode==SHELL_PREFS_MODE_EINK)
		state->requested_mode=SHELL_MODE_EINK;
	else if(mode==SHELL_PREFS_MODE_TABLET)
		state->requested_mode=SHELL_MODE_TABLET;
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

static void shell_anim_opa(void*object,int32_t value){
	if(object)lv_obj_set_style_opa(object,(lv_opa_t)value,0);
}

static void shell_anim_translate_x(void*object,int32_t value){
	if(object)lv_obj_set_style_translate_x(object,value,0);
}

static void shell_anim_translate_y(void*object,int32_t value){
	if(object)lv_obj_set_style_translate_y(object,value,0);
}

static void shell_set_recents_scrim(shell_state*state,lv_opa_t opa){
	if(!state)return;
	if(state->wallpaper_object){
		lv_opa_t qopa=opa?(lv_opa_t)(((unsigned)opa+16U)&~31U):LV_OPA_TRANSP;
		if(qopa>LV_OPA_50&&opa<=LV_OPA_50)qopa=LV_OPA_50;
		if(lv_obj_get_style_image_recolor_opa(state->wallpaper_object,0)!=qopa){
			lv_obj_set_style_image_recolor(state->wallpaper_object,lv_color_black(),0);
			lv_obj_set_style_image_recolor_opa(state->wallpaper_object,qopa,0);
		}
		if(state->mobile_workspace&&
			lv_obj_get_style_bg_opa(state->mobile_workspace,0)!=LV_OPA_TRANSP)
			lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_TRANSP,0);
		if(state->mobile_status&&state->mobile_view!=SHELL_MOBILE_APP&&
			lv_obj_get_style_bg_opa(state->mobile_status,0)!=LV_OPA_TRANSP)
			lv_obj_set_style_bg_opa(state->mobile_status,LV_OPA_TRANSP,0);
		if(state->mobile_nav&&state->mobile_view!=SHELL_MOBILE_APP&&
			lv_obj_get_style_bg_opa(state->mobile_nav,0)!=LV_OPA_TRANSP)
			lv_obj_set_style_bg_opa(state->mobile_nav,LV_OPA_TRANSP,0);
		return;
	}
	if(state->mobile_workspace)lv_obj_set_style_bg_opa(state->mobile_workspace,opa,0);
	if(state->mobile_status)lv_obj_set_style_bg_opa(state->mobile_status,opa,0);
	if(state->mobile_nav)lv_obj_set_style_bg_opa(state->mobile_nav,opa,0);
}

static void shell_anim_recents_scrim(void*object,int32_t value){
	shell_set_recents_scrim(object,(lv_opa_t)value);
}

static void shell_anim_mobile_bars_opa(void *object, int32_t value)
{
	shell_state *state = object;
	lv_opa_t opa;

	if (!state)
		return;
	if (value < 0)
		value = 0;
	if (value > LV_OPA_COVER)
		value = LV_OPA_COVER;
	opa = (lv_opa_t)value;
	state->mobile_bars_opa = opa;
	if (state->mobile_status)
		lv_obj_set_style_bg_opa(state->mobile_status, opa, 0);
	if (state->mobile_nav)
		lv_obj_set_style_bg_opa(state->mobile_nav, opa, 0);
}

static int32_t shell_anim_path_quad_out(const lv_anim_t*a);

static bool shell_motion_enabled(const shell_state*state){
	return state&&!state->eink_mode;
}

static void shell_start_animation(
	shell_state*state,lv_obj_t*object,lv_anim_exec_xcb_t callback,
	int32_t from,int32_t to,uint32_t duration
){
	lv_anim_t animation;
	if(!object||!callback)return;
	lv_anim_delete(object,callback);
	if(!shell_motion_enabled(state)){
		callback(object,to);
		return;
	}
	lv_anim_init(&animation);
	lv_anim_set_var(&animation,object);
	lv_anim_set_exec_cb(&animation,callback);
	lv_anim_set_values(&animation,from,to);
	lv_anim_set_duration(&animation,duration);
	lv_anim_set_path_cb(&animation,lv_anim_path_ease_out);
	lv_anim_start(&animation);
}

static void shell_cancel_animation(lv_obj_t*object){
	if(object)lv_anim_delete(object,NULL);
}

static void shell_publish_workarea(shell_state*state,bool force){
	uint32_t top=0,bottom=0,window_id;
	uint64_t now;
	if(!state||!state->window||(state->wm_watching&&!state->wm_available))return;
	/* The manager takes the work area of an attached shell only; attaching publishes it. */
	if(!state->wm_attached)return;
	if(state->ui_mode==SHELL_MODE_DESKTOP){
		int32_t workspace_y=state->desktop_shortcut_layout.workspace.y;
		top=workspace_y>0?(uint32_t)workspace_y:SHELL_PANEL_HEIGHT;
		if(top>state->height)top=state->height;
		bottom=state->dock_occluded?0U:desktop_shell_shortcut_workarea_bottom(
			&state->desktop_shortcut_layout,state->height
		);
	}
	if(state->workarea_published&&state->published_workarea_top==top&&
		state->published_workarea_bottom==bottom)return;
	now=shell_now_ms();
	if(top!=state->failed_workarea_top||bottom!=state->failed_workarea_bottom)
		desktop_shell_backoff_reset(&state->workarea_backoff);
	if(state->workarea_backoff.stopped||
		(!force&&!desktop_shell_backoff_due(&state->workarea_backoff,now)))return;
	window_id=aux_lv_window_id(state->window);
	if(gui_wm_client_set_workarea(
		state->wm_path,window_id,top,bottom
	)<0){
		int error=errno;
		state->failed_workarea_top=top;
		state->failed_workarea_bottom=bottom;
		if(desktop_shell_backoff_turn_failed(&state->workarea_backoff,now))
			fprintf(stderr,"desktop-shell: warning: work area not taken: %s\n",strerror(error));
		return;
	}
	state->published_workarea_top=top;
	state->published_workarea_bottom=bottom;
	desktop_shell_backoff_reset(&state->workarea_backoff);
	state->workarea_published=true;
}

/*
 * A maximised window is meant to own the screen, so the dock stops reserving
 * space for itself and hides until the window is restored. The workarea is
 * republished either way, which is what makes the window grow over it.
 */
/* Hands what the manager says changed to the pollers that care, as the bus delivers it. */
static void shell_wm_changed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	shell_state*state=userdata;
	uint32_t changes=gui_wm_client_changes(message);
	(void)bus,(void)subscription;
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_HANGUP){
		state->wm_available=message->type==IPCBUS_MSG_UP;
		state->wm_attached=false;
		state->kiosk_covered=state->kiosk_left=false;
		desktop_shell_backoff_reset(&state->attach_backoff);
		if(state->kiosk_window_id){
			state->kiosk_window_id=0;
			state->kiosk_window_birth=0;
			state->kiosk_pending=true;
		}
		state->kiosk_window_due_ms=0;
	}
	/* A new manager may be among what was lost: not covered until it says so, and nobody has left. */
	if(message->type==IPCBUS_MSG_LOST)state->kiosk_covered=state->kiosk_left=false;
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_HANGUP||message->type==IPCBUS_MSG_LOST){
		state->task_signature_valid=false;
		state->navigation_state_valid=false;
		state->wm_scene_epoch=state->wm_scene_rev=0;
		state->workarea_published=false;
		desktop_shell_backoff_reset(&state->workarea_backoff);
		shell_rotation_lock_changed(state);
	}
	if(message->type==IPCBUS_MSG_UP)shell_touchpad_retry_ungrab(state);
	if(message->type==IPCBUS_MSG_HANGUP){
		state->active_window_id=0;
		shell_chrome_dirty=true;
	}
	if(message->type==IPCBUS_MSG_EVENT){
		state->wm_available=true;
		int64_t epoch,rev;
		if(ipcbus_view_int(ipcbus_view_get(message->value,"epoch"),&epoch)&&epoch>0&&
			ipcbus_view_int(ipcbus_view_get(message->value,"rev"),&rev)&&rev>0){
			if(epoch!=state->wm_scene_epoch||rev!=state->wm_scene_rev)changes|=WM_CHANGE_SCENE;
			else changes&=~WM_CHANGE_SCENE;
			state->wm_scene_epoch=epoch;
			state->wm_scene_rev=rev;
		}else changes|=WM_CHANGE_SCENE;
	}
	if(changes&(WM_CHANGE_SCENE|WM_CHANGE_WINDOWS|WM_CHANGE_KIOSK))
		state->wm_watch_pending|=SHELL_WM_WATCH_DOCK|SHELL_WM_WATCH_TASKS|SHELL_WM_WATCH_IME;
	if(changes&WM_CHANGE_LOCK){
		state->lock_check=true;
		state->lock_check_ms=0;
	}
	if(changes&WM_CHANGE_PREFS)state->fold_dirty=true;
	if(changes&WM_CHANGE_LAUNCHER)state->wm_watch_pending|=SHELL_WM_WATCH_LAUNCHER;
	if(changes&WM_CHANGE_PREFS)state->wm_watch_pending|=SHELL_WM_WATCH_PREFS;
	if(changes&WM_CHANGE_IME)state->wm_watch_pending|=SHELL_WM_WATCH_IME;
}

static void shell_touchpad_wm_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	shell_state*state=userdata;
	aux_lv_evdev*input;
	int action;
	(void)bus,(void)subscription;
	if(!state||!state->touchpad_wm_path||!message)return;
	if(message->type!=IPCBUS_MSG_UP&&message->type!=IPCBUS_MSG_HANGUP)return;
	state->touchpad_wm_up=message->type==IPCBUS_MSG_UP;
	input=shell_touchpad_input(state,NULL);
	action=desktop_shell_touchpad_wm_action(
		true,message->type==IPCBUS_MSG_UP,
		input&&input->fd>=0,state->touchpad_kernel_grabbed
	);
	if(action<0)shell_touchpad_stop(state,NULL,true);
	else if(action>0&&!state->locked){
		if(state->touchpad_release_pending)shell_touchpad_retry_release(state);
		else (void)shell_touchpad_start(state,input);
	}
}

static void shell_touchpad_lock_changed(shell_state*state,bool locking){
	int action;
	if(!state)return;
	action=desktop_shell_touchpad_lock_action(
		state->touchpad_wm_path!=NULL,locking,
		shell_touchpad_input(state,NULL)!=NULL&&
		shell_touchpad_input(state,NULL)->fd>=0,
		state->touchpad_kernel_grabbed
	);
	if(action<0||(locking&&desktop_shell_touchpad_enabled(&state->touchpad)))
		shell_touchpad_stop(state,NULL,true);
	else if(action>0&&state->touchpad_wm_up){
		if(state->touchpad_release_pending)shell_touchpad_retry_release(state);
		else (void)shell_touchpad_start(state,NULL);
	}
}

static void shell_prefs_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	shell_state*state=userdata;
	(void)bus,(void)subscription;
	if(shell_prefs_changed(message)||message->type==IPCBUS_MSG_LOST)
		state->prefs_due=true;
	if(message->type==IPCBUS_MSG_HANGUP){
		if(state->prefs_watch==subscription)state->prefs_watch=-1;
		(void)ipcbus_close(subscription);
		state->prefs_watch_retry_ms=shell_now_ms()+SHELL_WM_SUBSCRIBE_RETRY_MS;
	}
}

static void shell_prefs_watch_retry(shell_state*state,uint64_t now){
	if(state->prefs_watch>=0||
		(state->prefs_watch_retry_ms&&now<state->prefs_watch_retry_ms))return;
	state->prefs_watch_retry_ms=now+SHELL_WM_SUBSCRIBE_RETRY_MS;
	state->prefs_watch=shell_prefs_watch(gui_bus(),shell_prefs_event,state);
	if(state->prefs_watch>=0){
		state->prefs_watch_retry_ms=0;
		state->prefs_due=true;
	}
}

static void shell_wallpaper_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	shell_state*state=userdata;
	(void)bus,(void)subscription;
	if(!state||!message)return;
	shell_wallpaper_event_handle(&state->wallpaper_state_watch,
		&state->wallpaper_events_watch,&state->wallpaper_due,message);
}

static void shell_wallpaper_watch(shell_state*state,uint64_t now){
	int bus;
	if(!state||state->wallpaper_state_watch>=0)return;
	if(state->wallpaper_watch_retry_ms&&now<state->wallpaper_watch_retry_ms)return;
	state->wallpaper_watch_retry_ms=now+SHELL_WM_SUBSCRIBE_RETRY_MS;
	if((bus=gui_bus())<0)return;
	state->wallpaper_state_watch=gui_wallpaper_watch_state(bus,shell_wallpaper_event,state);
	if(state->wallpaper_state_watch<0)return;
	state->wallpaper_events_watch=gui_wallpaper_watch_events(bus,shell_wallpaper_event,state);
	if(state->wallpaper_events_watch<0){
		(void)ipcbus_close(state->wallpaper_state_watch);
		state->wallpaper_state_watch=-1;
		return;
	}
	state->wallpaper_due=true;
}

static bool shell_wallpaper_override(shell_prefs*prefs){
	gui_wallpaper_state wallpaper;
	int bus;
	if(!prefs||(bus=gui_bus())<0||gui_wallpaper_read(bus,&wallpaper)<0)return false;
	return shell_wallpaper_apply_service_state(prefs,wallpaper.image,wallpaper.preset)==0;
}

static int shell_refresh_wallpaper(shell_state*state){
	gui_wallpaper_state wallpaper;
	lv_obj_t*screen,*next=NULL;
	const lv_image_dsc_t*source;
	int bus;
	if(!state||(bus=gui_bus())<0||gui_wallpaper_read(bus,&wallpaper)<0)return -1;
	if(shell_wallpaper_apply_service_state(
		&state->prefs,wallpaper.image,wallpaper.preset)<0)return -1;
	/* A static transition must invalidate a live frame deadline even before the
	 * window has been created. */
	shell_wallpaper_runtime_reset(&state->wallpaper_runtime);
	state->mobile_home_snapshot_valid=false;
	if(!state->window)return 0;
	if(state->wallpaper_object){
		const lv_image_dsc_t*old=(const lv_image_dsc_t*)lv_image_get_src(state->wallpaper_object);
		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),old?old->data:NULL);
		lv_obj_del(state->wallpaper_object);
		state->wallpaper_object=NULL;
	}
	shell_wallpaper_release();
	screen=(lv_obj_t*)aux_lv_window_screen(state->window);
	if(!screen)return -1;
	source=shell_wallpaper_image(
		state->prefs.wallpaper,state->prefs.theme,state->width,state->height
	);
	if(source){
		next=lv_image_create(screen);
		if(!next)return -1;
		lv_image_set_src(next,source);
		lv_obj_set_size(next,(int32_t)state->width,(int32_t)state->height);
		lv_image_set_inner_align(next,LV_IMAGE_ALIGN_STRETCH);
		lv_obj_add_flag(next,LV_OBJ_FLAG_IGNORE_LAYOUT);
		lv_obj_clear_flag(next,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(next,LV_ALIGN_TOP_LEFT,0,0);
		lv_obj_move_to_index(next,0);
	}
	state->wallpaper_object=next;
	lv_obj_set_style_bg_color(screen,state->theme.background,0);
	lv_obj_set_style_bg_opa(screen,next?LV_OPA_TRANSP:LV_OPA_COVER,0);
	return 0;
}

static void shell_teardown_live_wallpaper(shell_state*state){
	const lv_image_dsc_t*old;
	if(!state)return;
	if(state->wallpaper_object){
		lv_obj_t*screen=state->window?(lv_obj_t*)aux_lv_window_screen(state->window):NULL;
		state->mobile_home_snapshot_valid=false;
		old=(const lv_image_dsc_t*)lv_image_get_src(state->wallpaper_object);
		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),old?old->data:NULL);
		lv_obj_del(state->wallpaper_object);
		state->wallpaper_object=NULL;
		if(screen)lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	}
	shell_wallpaper_release();
}

static int shell_refresh_live_wallpaper(shell_state*state,uint64_t now_ms){
	const lv_image_dsc_t*source;
	shell_wallpaper_power_state power;
	unsigned step;
	if(!state)return 0;
	if(state->prefs.wallpaper!=SHELL_PREFS_WALLPAPER_LIVE||!state->window){
		shell_wallpaper_runtime_reset(&state->wallpaper_runtime);
		return 0;
	}
	if(state->locked){
		state->wallpaper_runtime.next_frame_ms=0;
		shell_teardown_live_wallpaper(state);
		return 0;
	}
	power=(shell_wallpaper_power_state){
		.battery_present=state->battery.present,
		.charging=state->battery.charging,
		.percent=state->battery.percent,
		.thermal_throttled=state->wallpaper_thermal_throttled,
		.display_on=state->wallpaper_display_on,
	};
	step=shell_wallpaper_runtime_step(&state->wallpaper_runtime,now_ms,&power);
	if(!(step&SHELL_WALLPAPER_STEP_DRAW)){
		if(step&SHELL_WALLPAPER_STEP_PAUSED)shell_teardown_live_wallpaper(state);
		return 0;
	}
	source=shell_wallpaper_image_at(
		state->prefs.wallpaper,state->prefs.theme,state->width,state->height,
		now_ms,false
	);
	if(!source){
		shell_teardown_live_wallpaper(state);
		return -1;
	}
	if(!state->wallpaper_object){
		lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(state->window);
		if(!screen){
			shell_teardown_live_wallpaper(state);
			return -1;
		}
		state->wallpaper_object=lv_image_create(screen);
		if(!state->wallpaper_object){
			shell_teardown_live_wallpaper(state);
			return -1;
		}
		lv_obj_set_size(state->wallpaper_object,(int32_t)state->width,(int32_t)state->height);
		lv_image_set_inner_align(state->wallpaper_object,LV_IMAGE_ALIGN_STRETCH);
		lv_obj_add_flag(state->wallpaper_object,LV_OBJ_FLAG_IGNORE_LAYOUT);
		lv_obj_clear_flag(state->wallpaper_object,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(state->wallpaper_object,LV_ALIGN_TOP_LEFT,0,0);
		lv_obj_move_to_index(state->wallpaper_object,0);
		lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	}
	lv_image_set_src(state->wallpaper_object,source);
	lv_obj_invalidate(state->wallpaper_object);
	if(step&SHELL_WALLPAPER_STEP_PRESENT){
		shell_stock_refresh(state->window);
		return aux_lv_window_present(state->window);
	}
	return 0;
}

/*
 * Keep a subscription to the manager's Changed. It outlives the manager: one
 * that goes and comes back says so, and the pollers look at everything then.
 * Until the subscription is made they keep their own pace.
 */
static void shell_watch_wm(shell_state*state,uint64_t now){
	if(state->wm_watching)return;
	if(state->wm_watch_retry_ms&&now<state->wm_watch_retry_ms)return;
	state->wm_watch_retry_ms=now+SHELL_WM_SUBSCRIBE_RETRY_MS;
	if((state->wm_watch=gui_wm_client_watch(state->wm_path,shell_wm_changed,state))<0)return;
	state->wm_watching=true;
	/* Nothing says what changed before the subscription; look at everything once. */
	state->wm_watch_pending=SHELL_WM_WATCH_ALL;
	state->fold_dirty=true;
}

static void shell_touchpad_watch_close(shell_state*state){
	if(!state||!state->touchpad_wm_watching)return;
	(void)ipcbus_close(state->touchpad_wm_watch);
	state->touchpad_wm_watch=-1;
	state->touchpad_wm_watching=false;
}

static void shell_watch_touchpad_wm(shell_state*state,uint64_t now){
	if(!state)return;
	if(!state->touchpad_wm_path){
		shell_touchpad_watch_close(state);
		return;
	}
	if(state->touchpad_wm_watching)return;
	if(state->touchpad_wm_watch_retry_ms&&now<state->touchpad_wm_watch_retry_ms)return;
	state->touchpad_wm_watch_retry_ms=now+SHELL_WM_SUBSCRIBE_RETRY_MS;
	if((state->touchpad_wm_watch=gui_wm_client_watch(
		state->touchpad_wm_path,shell_touchpad_wm_changed,state
	))<0)return;
	state->touchpad_wm_watching=true;
}

static void shell_attach_wm(shell_state*state,uint64_t now){
	gui_window_client*client;
	gui_window_info info;
	if(!state->window||state->wm_attached||state->supervisor_pid<=1||
		!desktop_shell_backoff_due(&state->attach_backoff,now)||
		(state->wm_watching&&!state->wm_available))return;
	client=aux_lv_window_client(state->window);
	if(gui_window_client_get_info(client,&info)<0||
		gui_wm_client_attach_shell(state->wm_path,info.id,info.birth)<0||
		(state->locked&&state->lock.window&&
		gui_wm_client_show_modal(state->wm_path,aux_lv_window_id(state->lock.window))<0)){
		int error=errno;
		/* Refused until the supervisor has authorized this shell, which nothing announces. */
		if(desktop_shell_backoff_turn_failed(&state->attach_backoff,now))
			fprintf(stderr,"desktop-shell: warning: not attached to the manager: %s\n",strerror(error));
		return;
	}
	state->wm_attached=true;
	state->lock_check=true;
	state->lock_check_ms=0;
	/* The manager before this one may have gone with the lock screen on its way out. */
	if(!state->locked&&state->lock.window)
		(void)gui_window_client_set_visible(aux_lv_window_client(state->lock.window),false,2);
	desktop_shell_backoff_reset(&state->lock_backoff);
	desktop_shell_backoff_reset(&state->attach_backoff);
	shell_publish_workarea(state,true);
	shell_update_safe_area(state);
}

static bool shell_wm_due(
	shell_state*state,uint32_t watch,uint64_t now,uint64_t*after,uint64_t pace_ms
){
	if(state->wm_watching){
		if(!(state->wm_watch_pending&watch))return false;
		state->wm_watch_pending&=~watch;
		return true;
	}
	if(*after&&now<*after)return false;
	*after=now+pace_ms;
	return true;
}

static void shell_update_dock_occlusion(shell_state*state,uint64_t now){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	bool occluded=false;
	if(!state||state->ui_mode!=SHELL_MODE_DESKTOP)return;
	if(!shell_wm_due(state,SHELL_WM_WATCH_DOCK,now,&state->dock_poll_after_ms,SHELL_DOCK_POLL_MS))return;
	if(shell_list_windows(state->wm_path,&windows,&count)==0){
		uint32_t desktop=shell_active_desktop_id(state);
		count=shell_filter_task_windows(windows,count,desktop);
		for(size_t index=0;index<count;index++){
			if(!(windows[index].flags&WINDOW_STATE_VISIBLE))continue;
			if(!(windows[index].flags&WM_WINDOW_FLAG_MAXIMIZED))continue;
			occluded=true;
			break;
		}
	}
	free(windows);
	if(occluded==state->dock_occluded)return;
	state->dock_occluded=occluded;
	if(state->desktop_dock){
		if(occluded)lv_obj_add_flag(state->desktop_dock,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_remove_flag(state->desktop_dock,LV_OBJ_FLAG_HIDDEN);
		shell_desktop_shortcuts_dirty=true;
		shell_chrome_dirty=true;
	}
	shell_publish_workarea(state,true);
}


/*
 * Ask the manager for an icon and map it. The result stays mapped for the
 * lifetime of the shell: the pool is shared, so this costs one mapping and no
 * decoding, and the descriptor can be handed straight to LVGL.
 */
static const lv_image_dsc_t*shell_pool_icon(
	shell_state*state,const char*name,uint32_t size
){
	struct wm_icon_info info;
	shell_icon_slot*slot;
	gui_image_view shared;
	void*pixels;
	int fd=-1;
	if(!state||!name||!name[0])return NULL;
	if(!size)size=24U;
	for(size_t index=0;index<state->icon_count;index++){
		slot=&state->icons[index];
		if(slot->size!=size||strcmp(slot->name,name))continue;
		return slot->valid?&slot->descriptor:NULL;
	}
	if(state->icon_count>=SHELL_ICON_CACHE_ENTRIES)return NULL;
	slot=&state->icons[state->icon_count++];
	memset(slot,0,sizeof(*slot));
	strlcpy(slot->name,name,sizeof(slot->name));
	slot->size=size;
	/* imaged's shared segment first; the manager's pool only when imaged is not running. */
	if(gui_image_client_attach(NULL,IMAGED_REQUEST_ICON,name,size,&shared)==0){
		pixels=(void*)shared.pixels;
		info=(struct wm_icon_info){
			.width=shared.width,
			.height=shared.height,
			.stride=(uint32_t)shared.stride,
			.format=WM_ICON_FORMAT_ARGB8888,
			.bytes=shared.bytes,
		};
	}else{
		if(gui_wm_client_icon(state->wm_path,name,size,&info,&fd)<0)return NULL;
		pixels=mmap(NULL,(size_t)info.bytes,PROT_READ,MAP_SHARED,fd,0);
		(void)close(fd);
		if(pixels==MAP_FAILED)return NULL;
	}
	slot->pixels=pixels;
	slot->bytes=(size_t)info.bytes;
	slot->descriptor=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.flags=LV_IMAGE_FLAGS_USER1,
			.w=info.width,
			.h=info.height,
			.stride=info.stride,
			.reserved_2=0,
		},
		.data_size=(uint32_t)info.bytes,
		.data=pixels,
	};
	slot->valid=true;
	return &slot->descriptor;
}

static void shell_refresh_gesture_chrome(shell_state*state);

/*
 * A quick switch has already focused its target: the application view follows it.
 * False while the list does not show that focus yet.
 */
static bool shell_follow_quick_switch(
	shell_state*state,const struct wm_window_info*windows,size_t count,uint32_t id
){
	if(state->ui_mode!=SHELL_MODE_MOBILE||state->mobile_view!=SHELL_MOBILE_APP)return true;
	for(size_t index=0;index<count;index++){
		const struct wm_window_info*window=&windows[index];
		if(window->id!=id||!(window->flags&WINDOW_STATE_FOCUSED))continue;
		state->active_window_id=window->id;
		state->active_window_birth=window->birth;
		strncpy(state->active_title,window->title[0]?window->title:"App",sizeof(state->active_title)-1);
		state->active_title[sizeof(state->active_title)-1]=0;
		return true;
	}
	return false;
}

/* The switch is followed once the scene can be read and shows it, asked for over half a minute. */
static void shell_retry_quick_follow(shell_state*state,uint64_t now){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	bool followed=false;
	if(!state->quick_follow_id||!desktop_shell_backoff_due(&state->quick_follow_backoff,now))return;
	if(shell_list_windows(state->wm_path,&windows,&count)==0)
		followed=shell_follow_quick_switch(state,windows,count,state->quick_follow_id);
	free(windows);
	if(!followed){
		if(desktop_shell_backoff_turn_failed(&state->quick_follow_backoff,now))state->quick_follow_id=0;
		return;
	}
	state->quick_follow_id=0;
	if(state->mobile_view==SHELL_MOBILE_APP)shell_refresh_gesture_chrome(state);
}

/* From Recents to the application the manager has placed. */
static void shell_follow_layout(shell_state*state,uint32_t id){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint64_t birth=0;
	char title[WINDOW_TITLE_MAX]="App";
	if(shell_list_windows(state->wm_path,&windows,&count)==0)
		for(size_t index=0;index<count;index++)if(windows[index].id==id){
			birth=windows[index].birth;
			if(windows[index].title[0])strlcpy(title,windows[index].title,sizeof(title));
		}
	free(windows);
	if(!birth||shell_show_placed(state,id,birth,title)<0)shell_nav_back(NULL);
}

/* A tablet's Recents makes the choice itself, as from the menu of a card; false where it has none. */
static bool shell_split_asked(shell_state*state,uint32_t id,bool right){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint64_t birth=0;
	if(shell_list_windows(state->wm_path,&windows,&count)==0)
		for(size_t index=0;index<count;index++)
			if(windows[index].id==id&&(windows[index].flags&WM_WINDOW_FLAG_LAYOUTS))birth=windows[index].birth;
	free(windows);
	if(!birth)return false;
	if(gui_wm_client_choose_layout(state->wm_path,WM_LAYOUT_MODE_SPLIT,id,0)<0)
		fprintf(stderr,"desktop-shell: take over the split of window %u: %s\n",id,strerror(errno));
	state->layout_chooser_mode=state->layout_chooser_source=0;
	state->split_right=right;
	state->split_back=true;
	state->split_asked_id=id;
	state->split_asked_birth=birth;
	shell_nav_tasks(NULL);
	state->split_asked_id=0;
	state->split_asked_birth=0;
	return true;
}

/*
 * The launcher shortcut is pressed over whatever window has focus, so the
 * manager counts it, says so on the subscription, and the shell picks the
 * count up here.
 */
static void shell_poll_launcher_requests(shell_state*state,uint64_t now){
	gui_wm_navigation_state navigation;
	if(!state||!state->window)return;
	shell_retry_quick_follow(state,now);
	if(!shell_wm_due(
		state,SHELL_WM_WATCH_LAUNCHER,now,&state->launcher_poll_after_ms,SHELL_LAUNCHER_POLL_MS
	))return;
	if(gui_wm_client_navigation_state(state->wm_path,&navigation)<0)return;
	state->navigation_immersive=navigation.immersive;
	state->navigation_handle_visible=navigation.handle_visible;
	state->layout_chooser_mode=navigation.layout_mode;
	state->layout_chooser_source=navigation.layout_source;
	if(!state->navigation_state_valid){
		state->navigation_epoch_seen=navigation.epoch;
		state->navigation_revision_seen=navigation.revision;
		state->navigation_state_valid=true;
		shell_refresh_gesture_chrome(state);
		return;
	}
	if(navigation.epoch!=state->navigation_epoch_seen){
		state->navigation_epoch_seen=navigation.epoch;
		state->navigation_revision_seen=navigation.revision;
		state->quick_follow_id=0;
		shell_refresh_gesture_chrome(state);
		return;
	}
	if(navigation.revision==state->navigation_revision_seen)return;
	state->navigation_revision_seen=navigation.revision;
	/* A newer command replaces a switch still to be followed. */
	state->quick_follow_id=0;
	switch(navigation.action){
	case 1:
		if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_home(NULL);
		else {shell_launcher_want=!state->launcher_open;shell_launcher_want_valid=true;}
	break;
	case 2:
		if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_tasks(NULL);
	break;
	case 3:
		if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_APP){
			state->gesture_chrome_revealed=true;
			state->gesture_chrome_revealed_edge=navigation.edge;
			state->gesture_chrome_revealed_until_ms=shell_now_ms()+3000U;
			shell_refresh_gesture_chrome(state);
			if(navigation.edge==WINDOW_GESTURE_EDGE_TOP&&!state->shade_open)
				shell_set_shade_open(state,true);
			(void)shell_present_blit(state->window);
		}
	break;
		case WM_NAV_ACTION_LAYOUT_SPLIT:
			if(state->ui_mode==SHELL_MODE_MOBILE&&!shell_split_asked(
				state,navigation.window_id,navigation.edge==WINDOW_GESTURE_EDGE_RIGHT
			))shell_nav_tasks(NULL);
		break;
		case WM_NAV_ACTION_LAYOUT_FLOAT:
		case WM_NAV_ACTION_LAYOUT_QUICK:
			if(state->ui_mode==SHELL_MODE_MOBILE)shell_nav_tasks(NULL);
		break;
		case WM_NAV_ACTION_LAYOUT:
			if(state->ui_mode!=SHELL_MODE_MOBILE)break;
			/* The choice was made in Recents: what was placed is on the screen now. */
			if(state->mobile_view==SHELL_MOBILE_TASKS)shell_follow_layout(state,navigation.window_id);
			else shell_nav_tasks(NULL);
		break;
	case WM_NAV_ACTION_QUICK:
		state->quick_follow_id=navigation.window_id;
		desktop_shell_backoff_reset(&state->quick_follow_backoff);
		shell_retry_quick_follow(state,now);
	break;
	default:break;
	}
	if(state->mobile_view==SHELL_MOBILE_APP)
		shell_refresh_gesture_chrome(state);
}

static int shell_watch_set_power(
	shell_state*state,gui_watch_power_state target
){
	gui_watch_power next;
	if(!state||(!state->watch_mode&&target!=GUI_WATCH_POWER_NORMAL))return 0;
	if(gui_watch_power_transition(
		&state->watch_power,target,state->width&&state->height,&next
	)<0)return -1;
	if(state->window){
		(void)aux_lv_window_set_gpu_enabled(state->window,next.gpu);
		aux_lv_window_set_refresh_rate(state->window,next.refresh_hz);
		if(!next.animations)lv_anim_delete_all();
	}
	state->watch_power=next;
	return 0;
}

static void shell_watch_idle_thresholds(
	const shell_state*state,uint64_t*ambient_ms,uint64_t*low_ms
){
	uint64_t timeout=state->prefs.idle_lock_sec?
		(uint64_t)state->prefs.idle_lock_sec*1000U:SHELL_WATCH_LOW_IDLE_MS;
	*ambient_ms=state->prefs.idle_lock_sec?(timeout/2U?:1U):SHELL_WATCH_AMBIENT_IDLE_MS;
	*low_ms=timeout;
}

static uint64_t shell_watch_next_power_deadline(const shell_state*state){
	uint64_t ambient_ms,low_ms;
	if(!state||!state->watch_mode||state->locked||!state->last_input_ms||
		state->watch_power.state==GUI_WATCH_POWER_LOW)return 0;
	shell_watch_idle_thresholds(state,&ambient_ms,&low_ms);
	uint64_t delay=state->watch_power.state==GUI_WATCH_POWER_NORMAL?ambient_ms:low_ms;
	return state->last_input_ms>UINT64_MAX-delay?UINT64_MAX:state->last_input_ms+delay;
}

static void shell_note_window_activity(
	shell_state*state,const struct window_event*event
){
	uint64_t timestamp_ms;
	if(!state||!gui_window_event_is_activity(event))return;
	if(state->watch_mode&&state->watch_power.state!=GUI_WATCH_POWER_NORMAL)
		(void)shell_watch_set_power(state,GUI_WATCH_POWER_NORMAL);
	timestamp_ms=gui_window_event_activity_ms(event);
	if(!timestamp_ms)timestamp_ms=shell_now_ms();
	state->last_input_ms=gui_activity_merge(state->last_input_ms,timestamp_ms);
}

static void shell_session_note_activity(
	void*opaque,const struct window_event*event
){
	shell_note_window_activity(opaque,event);
}

static uint64_t shell_handheld_next_input_sequence(shell_state*state);

static void shell_close_inputs(shell_state*state){
	if(!state)return;
	shell_touchpad_stop(state,NULL,false);
	shell_touchpad_watch_close(state);
	for(size_t index=0;index<state->input_count;index++)
		aux_lv_evdev_close(&state->inputs[index]);
	free(state->inputs);
	state->inputs=NULL;
	state->input_count=0;
	desktop_shell_input_specs_clear(&state->pending_inputs);
}

/* Apply the stored pointer speed to every directly opened evdev seat. */
static void shell_apply_pointer_scale(shell_state*state){
	if(!state||!state->inputs)return;
	for(size_t index=0;index<state->input_count;index++)
		aux_lv_evdev_set_pointer_scale(&state->inputs[index],state->prefs.pointer_speed);
}

static aux_lv_evdev* shell_touchpad_input(
	shell_state*state,aux_lv_evdev*preferred
){
	if(preferred&&preferred->is_touchscreen)return preferred;
	if(!state)return NULL;
	for(size_t index=0;index<state->input_count;index++)
		if(state->inputs[index].is_touchscreen)return &state->inputs[index];
	return NULL;
}

static int shell_touchpad_set_kernel_grab(
	shell_state*state,aux_lv_evdev*preferred,bool grabbed
){
	aux_lv_evdev*input=shell_touchpad_input(state,preferred);
	int r;
	if(!state||!input||input->fd<0){errno=ENODEV;return -1;}
	r=gui_wm_client_touchpad_route(
		state->wm_path,input->device_id.bustype,input->device_id.vendor,
		input->device_id.product,input->device_id.version,grabbed
	);
	if(!r)state->touchpad_kernel_grabbed=grabbed;
	return r;
}

static int shell_touchpad_start(shell_state*state,aux_lv_evdev*input){
	if(!state||state->locked||!state->touchpad_wm_path||
		state->touchpad_release_pending){errno=EINVAL;return -1;}
	if(desktop_shell_touchpad_set_enabled(&state->touchpad,true)<0)return -1;
	if(shell_touchpad_set_kernel_grab(state,input,true)<0){
		int saved=errno;
		(void)desktop_shell_touchpad_set_enabled(&state->touchpad,false);
		state->touchpad_retry_after_ms=shell_now_ms()+500U;
		errno=saved;
		return -1;
	}
	state->touchpad_retry_after_ms=0;
	return 0;
}

static int shell_touchpad_send_events(
	shell_state*state,aux_lv_evdev*input,const char*path,
	const desktop_shell_touchpad_event*events,size_t count
){
	if(!state||!input||!path||!events){errno=EINVAL;return -1;}
	for(size_t index=0;index<count;index++){
		uint64_t timestamp=shell_now_ms();
		int sent=gui_wm_client_send_input(
			path,WINDOW_UAPI_ID_AUTO,WINDOW_INPUT_SOURCE_TOUCHPAD,
			input->device_id.bustype,input->device_id.vendor,
			input->device_id.product,input->device_id.version,
			events[index].type,events[index].code,events[index].value,
			timestamp,shell_handheld_next_input_sequence(state)
		);
		if(sent<0)sent=gui_wm_client_send_input(
			path,WINDOW_UAPI_ID_AUTO,WINDOW_INPUT_SOURCE_TOUCHPAD,
			input->device_id.bustype,input->device_id.vendor,
			input->device_id.product,input->device_id.version,
			events[index].type,events[index].code,events[index].value,
			timestamp,shell_handheld_next_input_sequence(state)
		);
		if(sent<0)return -1;
		desktop_shell_touchpad_event_sent(
			&state->touchpad,&events[index]
		);
	}
	return 0;
}

static uint64_t shell_touchpad_release_backoff_ms(unsigned attempts){
	uint64_t delay=SHELL_TOUCHPAD_RELEASE_RETRY_MS;
	while(attempts--&&delay<SHELL_TOUCHPAD_RELEASE_RETRY_MAX_MS)
		delay=MIN(delay*2U,SHELL_TOUCHPAD_RELEASE_RETRY_MAX_MS);
	return delay;
}

static void shell_touchpad_release_give_up(shell_state*state){
	if(!state)return;
	state->touchpad_release_pending=false;
	state->touchpad_release_clear_route=false;
	state->touchpad_release_attempts=0;
	state->touchpad_release_retry_after_ms=0;
	state->touchpad_release_deadline_ms=0;
	state->touchpad_wm_path=NULL;
	state->touchpad_wm_up=false;
	state->touchpad_retry_after_ms=0;
	(void)desktop_shell_touchpad_set_enabled(&state->touchpad,false);
}

static void shell_touchpad_retry_release_at(shell_state*state,uint64_t now){
	desktop_shell_touchpad_event events[]={
		{.type=EV_KEY,.code=BTN_LEFT,.value=0},
		{.type=EV_SYN,.code=SYN_REPORT,.value=0},
	};
	aux_lv_evdev*input;
	const char*path;
	if(!state||!state->touchpad_release_pending)return;
	if(!state->touchpad_release_deadline_ms)
		state->touchpad_release_deadline_ms=now+SHELL_TOUCHPAD_RELEASE_DEADLINE_MS;
	if(now>=state->touchpad_release_deadline_ms){
		shell_touchpad_release_give_up(state);
		return;
	}
	if(state->touchpad_release_retry_after_ms&&
		now<state->touchpad_release_retry_after_ms)return;
	path=state->touchpad_wm_path;
	input=shell_touchpad_input(state,NULL);
	if(!path||!input||input->fd<0){
		state->touchpad_release_retry_after_ms=now+
			shell_touchpad_release_backoff_ms(state->touchpad_release_attempts++);
		return;
	}
	if(shell_touchpad_send_events(state,input,path,events,ARRAY_SIZE(events))<0){
		state->touchpad_release_attempts++;
		state->touchpad_release_retry_after_ms=MIN(
			now+shell_touchpad_release_backoff_ms(
				state->touchpad_release_attempts
			),state->touchpad_release_deadline_ms
		);
		return;
	}
	state->touchpad_release_pending=false;
	state->touchpad_release_attempts=0;
	state->touchpad_release_retry_after_ms=0;
	state->touchpad_release_deadline_ms=0;
	if(state->touchpad_release_clear_route){
		state->touchpad_release_clear_route=false;
		state->touchpad_wm_path=NULL;
		state->touchpad_wm_up=false;
		state->touchpad_retry_after_ms=0;
	}else if(state->touchpad_wm_up&&!state->locked&&
		!state->touchpad_kernel_grabbed)
		(void)shell_touchpad_start(state,input);
}

static void shell_touchpad_retry_release(shell_state*state){
	shell_touchpad_retry_release_at(state,shell_now_ms());
}

static void shell_touchpad_retry_ungrab(shell_state*state){
	aux_lv_evdev*input;
	if(!state||!state->touchpad_ungrab_pending)return;
	if(state->touchpad_release_pending)shell_touchpad_retry_release(state);
	if(state->touchpad_release_pending)return;
	input=shell_touchpad_input(state,NULL);
	if(!input||input->fd<0)return;
	if(shell_touchpad_set_kernel_grab(state,input,false)<0)return;
	state->touchpad_ungrab_pending=false;
	if(state->touchpad_wm_path&&state->touchpad_wm_up&&!state->locked)
		(void)shell_touchpad_start(state,input);
}

static void shell_touchpad_retry(shell_state*state,uint64_t now){
	aux_lv_evdev*input;
	if(!state)return;
	if(state->locked){
		if(state->touchpad_release_pending)shell_touchpad_retry_release(state);
		return;
	}
	if(state->touchpad_release_pending){
		shell_touchpad_retry_release(state);
		if(state->touchpad_release_pending)return;
	}
	/* The manager refuses a grab for as long as a kiosk runs: it is not asked again. */
	if(shell_kiosk_set(state))return;
	input=shell_touchpad_input(state,NULL);
	if(state->touchpad_wm_up&&input&&input->fd>=0&&desktop_shell_touchpad_retry_due(
		state->touchpad_wm_path!=NULL,state->touchpad_wm_up,true,
		state->touchpad_kernel_grabbed,
		now,state->touchpad_retry_after_ms
	))(void)shell_touchpad_start(state,input);
}

static int shell_touchpad_after_input_reopen(
	shell_state*state,aux_lv_evdev*input,uint64_t now
){
	if(!state||!input||!input->is_touchscreen||state->locked||shell_kiosk_set(state))return 0;
	if(state->touchpad_release_pending)return 0;
	if(!desktop_shell_touchpad_retry_due(
		state->touchpad_wm_path!=NULL,state->touchpad_wm_up,
		input->fd>=0,state->touchpad_kernel_grabbed,
		now,state->touchpad_retry_after_ms
	))return 0;
	if(shell_touchpad_start(state,input)<0){
		aux_lv_evdev_disconnect(input);
		input->retry_after_ms=now+500U;
		return -1;
	}
	return 1;
}

static void shell_touchpad_stop(
	shell_state*state,aux_lv_evdev*input,bool keep_route
){
	desktop_shell_touchpad_event events[DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS];
	size_t count=0;
	const char*path;
	bool release_failed=false;
	if(!state)return;
	path=state->touchpad_wm_path;
	input=shell_touchpad_input(state,input);
	if(path&&input&&input->fd>=0){
		if(state->touchpad_release_pending){
			events[0]=(desktop_shell_touchpad_event){.type=EV_KEY,.code=BTN_LEFT,.value=0};
			events[1]=(desktop_shell_touchpad_event){.type=EV_SYN,.code=SYN_REPORT};
			count=2;
		}else if(desktop_shell_touchpad_release(
			&state->touchpad,events,ARRAY_SIZE(events),&count
		)<0)count=0;
		if(count&&shell_touchpad_send_events(state,input,path,events,count)<0)
			release_failed=true;
		if(release_failed){
			state->touchpad_release_pending=true;
			state->touchpad_release_clear_route|=!keep_route;
			if(!state->touchpad_release_deadline_ms)
				state->touchpad_release_deadline_ms=shell_now_ms()+
					SHELL_TOUCHPAD_RELEASE_DEADLINE_MS;
		}else{
			state->touchpad_release_pending=false;
			state->touchpad_release_attempts=0;
			state->touchpad_release_retry_after_ms=0;
			state->touchpad_release_deadline_ms=0;
			if(state->touchpad_release_clear_route){
				state->touchpad_release_clear_route=false;
				state->touchpad_wm_path=NULL;
				state->touchpad_wm_up=false;
			}
		}
	}else (void)desktop_shell_touchpad_set_enabled(&state->touchpad,false);
	if(state->touchpad_kernel_grabbed){
		if(shell_touchpad_set_kernel_grab(state,input,false)<0){
			state->touchpad_ungrab_pending=true;
			if(errno!=ENODEV&&errno!=ENOENT)
				fprintf(stderr,"desktop-shell: touchpad restore: %s\n",strerror(errno));
		}else state->touchpad_ungrab_pending=false;
	}
	if(!state->touchpad_release_pending&&
		!desktop_shell_touchpad_route_preserved(
		state->touchpad_wm_path!=NULL,keep_route
	)){
		state->touchpad_wm_path=NULL;
		state->touchpad_wm_up=false;
	}
	state->touchpad_retry_after_ms=(keep_route||state->touchpad_release_pending)?
		shell_now_ms()+500U:0;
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
		if(shell_is_handheld(state)||state->touchpad_wm_path)
			aux_lv_evdev_set_event_handler(input,shell_evdev_event,state);
	}
	shell_apply_pointer_scale(state);
	desktop_shell_input_specs_clear(&state->pending_inputs);
	if(shell_is_handheld(state)){
		bool connected=false;
		for(size_t index=0;index<state->input_count;index++)
			if(state->inputs[index].is_gamepad&&state->inputs[index].fd>=0){
				connected=true;
				break;
			}
		if(desktop_shell_handheld_set_controller(&state->handheld,connected)<0)
			return -1;
	}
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
	aux_m3_scheme_for(&state->m3,state->prefs.theme);
}

static void shell_apply_wallpaper(shell_state*state,lv_obj_t*screen){
	const lv_image_dsc_t*src;
	lv_obj_t*img;
	if(!state||!screen)return;
	if (state->wallpaper_object && state->window) {
		const lv_image_dsc_t *old = (const lv_image_dsc_t *)
			lv_image_get_src(state->wallpaper_object);

		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),
					   old ? old->data : NULL);
	}
	state->wallpaper_object=NULL;
	shell_wallpaper_runtime_reset(&state->wallpaper_runtime);
	shell_wallpaper_release();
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
		lv_obj_move_to_index(img,0);
		state->wallpaper_object=img;
	}
	lv_obj_set_style_bg_opa(screen,state->wallpaper_object?LV_OPA_TRANSP:LV_OPA_COVER,0);
}

static shell_prefs_mode shell_read_fold_mode(shell_state*state){
	ipcbus_result layout={0};
	shell_prefs_mode mode=SHELL_PREFS_MODE_AUTO;
	const char*type;
	int bus=gui_bus();
	if(bus>=0&&ipcbus_read_property(bus,state->wm_path,"FoldLayout",&layout)==0){
		type=ipcbus_view_string(ipcbus_view_get(layout.value,"desktopType"),NULL);
		if(type&&!strcmp(type,"phone"))mode=SHELL_PREFS_MODE_MOBILE;
		else if(type&&!strcmp(type,"tablet"))mode=SHELL_PREFS_MODE_TABLET;
		else if(type&&!strcmp(type,"desktop"))mode=SHELL_PREFS_MODE_DESKTOP;
		ipcbus_result_release(bus,&layout);
	}
	return mode;
}

static int shell_apply_eink_policy(aux_lv_window*window,bool enabled){
	if(!window)return 0;
	if(aux_lv_window_set_eink_policy(window,enabled)<0)return -1;
	aux_lv_window_set_disable_animations(window,enabled);
	aux_lv_window_set_present_interval(window,enabled?
		1000U/GUI_EINK_DEFAULT_REFRESH_HZ:0U);
	return 0;
}

static int shell_resolve_mode(shell_state*state){
	shell_prefs_mode mode=state->mode_set?state->output_mode:state->prefs.mode;
	state->car_mode=shell_prefs_mode_is_car(mode);
	state->eink_mode=mode==SHELL_PREFS_MODE_EINK;
	if(shell_apply_eink_policy(state->window,state->eink_mode)<0||
		shell_apply_eink_policy(state->launcher_window,state->eink_mode)<0||
		shell_apply_eink_policy(state->shade_window,state->eink_mode)<0||
		shell_apply_eink_policy(state->lock.window,state->eink_mode)<0||
		shell_apply_eink_policy(state->session_menu.window,state->eink_mode)<0||
		shell_apply_eink_policy(state->ime.window,state->eink_mode)<0)
		return -1;
	state->tv=false;
	if(shell_is_handheld(state)){
		state->ui_mode=SHELL_MODE_MOBILE;
		state->mobile_view=SHELL_MOBILE_HOME;
		state->mobile_app_bars_due_ms=0;
		desktop_shell_mobile_history_clear(&state->mobile_history);
		return 0;
	}
	if(!state->mode_set&&state->prefs.mode==SHELL_PREFS_MODE_HANDHELD&&
		state->form_factor!=WINDOW_FORM_FACTOR_HANDHELD)
		state->prefs.mode=SHELL_PREFS_MODE_AUTO;
	mode=state->mode_set?state->output_mode:state->prefs.mode;
	mode=gui_tv_resolve_mode(mode,state->output_features,state->form_factor);
	state->tv=mode==SHELL_PREFS_MODE_TV;
	if(mode==SHELL_PREFS_MODE_AUTO)mode=state->fold_mode;
	state->ui_mode=shell_prefs_mode_is_mobile(mode,state->width,state->height)?
		SHELL_MODE_MOBILE:SHELL_MODE_DESKTOP;
	if(state->ui_mode==SHELL_MODE_MOBILE){
		state->mobile_view=SHELL_MOBILE_HOME;
		state->mobile_app_bars_due_ms=0;
		desktop_shell_mobile_history_clear(&state->mobile_history);
	}
	return 0;
}

/* The rotation the window manager shows the shell in; the last known one if unreadable. */
static void shell_read_rotation(shell_state*state){
	gui_window_configuration configuration;
	char path[IPCBUS_PATH_MAX];
	uint32_t window_id=state->window?aux_lv_window_id(state->window):0;
	if(!window_id||gui_window_configuration_path(state->wm_path,window_id,path,sizeof(path))<0||
		gui_window_configuration_read(gui_bus(),path,&configuration)<0)return;
	state->rotation=configuration.rotation;
}

static void shell_build_watch_notifications(
	shell_state*state,lv_obj_t*workspace,uint32_t top,uint32_t height
){
	lv_obj_t*panel;
	uint32_t dpi=state->prefs.dpi;
	if(!state->watch_notification_open)return;
	panel=lv_obj_create(workspace);
	state->watch_notification_panel=panel;
	lv_obj_set_size(panel,LV_PCT(100),(int32_t)height);
	lv_obj_align(panel,LV_ALIGN_TOP_MID,0,(int32_t)top);
	lv_obj_set_style_bg_opa(panel,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(panel,0,0);
	lv_obj_set_style_pad_all(panel,0,0);
	lv_obj_set_style_pad_row(panel,(int32_t)shell_prefs_scale(4U,dpi),0);
	lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(panel,LV_DIR_VER);
	lv_obj_set_scrollbar_mode(panel,LV_SCROLLBAR_MODE_OFF);
	memset(state->shade_notification_cards,0,sizeof(state->shade_notification_cards));
	memset(state->shade_notification_closes,0,sizeof(state->shade_notification_closes));
	memset(state->shade_notification_actions,0,sizeof(state->shade_notification_actions));
	memset(state->shade_notification_action_targets,0,
		sizeof(state->shade_notification_action_targets));
	for(size_t index=0;index<state->notifications.count;index++){
		lv_obj_t*card,*title,*body,*close,*actions;
		uint32_t default_action;
		card=lv_obj_create(panel);
		state->shade_notification_cards[index]=card;
		lv_obj_set_width(card,LV_PCT(100));
		lv_obj_set_height(card,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_color(card,state->theme.surface_alt,0);
		lv_obj_set_style_bg_opa(card,LV_OPA_COVER,0);
		lv_obj_set_style_border_width(card,0,0);
		lv_obj_set_style_radius(card,(int32_t)shell_prefs_scale(12U,dpi),0);
		lv_obj_set_style_pad_all(card,(int32_t)shell_prefs_scale(6U,dpi),0);
		lv_obj_set_style_pad_row(card,(int32_t)shell_prefs_scale(2U,dpi),0);
		lv_obj_set_flex_flow(card,LV_FLEX_FLOW_COLUMN);
		default_action=notification_default_action(
			state->notifications.items[index].actions,
			state->notifications.items[index].action_count
		);
		if(default_action!=NOTIFICATION_ACTION_NONE){
			shell_notification_action_target*target=
				&state->shade_notification_action_targets[index][default_action];
			*target=(shell_notification_action_target){
				.id=state->notifications.items[index].id,
				.action_index=default_action,
			};
			lv_obj_add_flag(card,LV_OBJ_FLAG_CLICKABLE);
			lv_obj_add_event_cb(card,shell_activate_notif_action,LV_EVENT_CLICKED,target);
		}
		title=lv_label_create(card);
		lv_label_set_text(title,state->notifications.items[index].title);
		lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
		lv_obj_set_width(title,LV_PCT(100));
		lv_obj_set_style_text_color(title,state->theme.foreground,0);
		body=lv_label_create(card);
		lv_label_set_text(body,state->notifications.items[index].body);
		lv_label_set_long_mode(body,LV_LABEL_LONG_DOT);
		lv_obj_set_width(body,LV_PCT(100));
		lv_obj_set_style_text_color(body,state->theme.muted,0);
		close=lv_button_create(card);
		state->shade_notification_closes[index]=close;
		lv_obj_set_size(close,(int32_t)shell_prefs_scale(28U,dpi),
			(int32_t)shell_prefs_scale(28U,dpi));
		lv_obj_set_style_radius(close,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_bg_opa(close,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(close,0,0);
		lv_label_set_text(lv_label_create(close),LV_SYMBOL_CLOSE);
		lv_obj_center(lv_obj_get_child(close,0));
		lv_obj_add_event_cb(close,shell_dismiss_notif,LV_EVENT_CLICKED,
			(void*)(uintptr_t)index);
		actions=NULL;
		for(uint32_t action_index=0;
			action_index<state->notifications.items[index].action_count;action_index++){
			lv_obj_t*button,*label;
			shell_notification_action_target*target;
			if(action_index==default_action)continue;
			if(!actions){
				actions=lv_obj_create(card);
				lv_obj_set_width(actions,LV_PCT(100));
				lv_obj_set_height(actions,LV_SIZE_CONTENT);
				lv_obj_set_style_bg_opa(actions,LV_OPA_TRANSP,0);
				lv_obj_set_style_border_width(actions,0,0);
				lv_obj_set_style_pad_all(actions,0,0);
				lv_obj_set_flex_flow(actions,LV_FLEX_FLOW_ROW);
			}
			button=lv_button_create(actions);
			label=lv_label_create(button);
			target=&state->shade_notification_action_targets[index][action_index];
			*target=(shell_notification_action_target){
				.id=state->notifications.items[index].id,
				.action_index=action_index,
			};
			lv_obj_set_flex_grow(button,1);
			lv_label_set_text(label,state->notifications.items[index].actions[action_index].label);
			lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
			lv_obj_set_width(label,LV_PCT(100));
			lv_obj_add_event_cb(button,shell_activate_notif_action,LV_EVENT_CLICKED,target);
		}
	}
	if(!state->notifications.count){
		lv_obj_t*empty=lv_label_create(panel);
		lv_label_set_text(empty,_("No notifications"));
		lv_obj_set_style_text_color(empty,state->theme.muted,0);
	}
}

static void shell_build_watch_tasks(
	shell_state*state,lv_obj_t*workspace,uint32_t top,uint32_t height
){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	lv_obj_t*list;
	(void)top;(void)height;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)count=0;
	if(windows){
		size_t visible=0;
		for(size_t index=0;index<count;index++)
			if(!shell_is_shell_surface(windows[index].title))
				windows[visible++]=windows[index];
		count=visible;
	}
	list=lv_obj_create(workspace);
	lv_obj_set_size(list,LV_PCT(100),(int32_t)height);
	lv_obj_set_pos(list,0,(int32_t)top);
	lv_obj_set_style_bg_opa(list,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(list,0,0);
	lv_obj_set_style_pad_all(list,0,0);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list,(int32_t)shell_prefs_scale(4U,state->prefs.dpi),0);
	for(size_t index=0;index<count&&index<2U;index++){
		lv_obj_t*button,*close,*label;
		shell_task_ref*ref;
		button=lv_button_create(list);
		lv_obj_set_width(button,LV_PCT(100));
		lv_obj_set_height(button,(int32_t)shell_prefs_scale(44U,state->prefs.dpi));
		label=lv_label_create(button);
		lv_label_set_text(label,windows[index].title[0]?windows[index].title:_("App"));
		lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
		lv_obj_set_width(label,LV_PCT(100));
		lv_obj_center(label);
		ref=shell_task_ref_attach(button,&windows[index]);
		if(ref)lv_obj_add_event_cb(button,shell_activate_task,LV_EVENT_CLICKED,ref);
		close=lv_button_create(button);
		lv_obj_set_size(close,(int32_t)shell_prefs_scale(28U,state->prefs.dpi),
			(int32_t)shell_prefs_scale(28U,state->prefs.dpi));
		lv_obj_align(close,LV_ALIGN_RIGHT_MID,0,0);
		lv_label_set_text(lv_label_create(close),LV_SYMBOL_CLOSE);
		ref=shell_task_ref_attach(close,&windows[index]);
		if(ref)lv_obj_add_event_cb(close,shell_close_task,LV_EVENT_CLICKED,ref);
	}
	free(windows);
}

static int shell_build_watch_ui(shell_state*state,lv_obj_t*screen){
	gui_watch_display display={
		.width=state->width,.height=state->height,.dpi=state->prefs.dpi,
		.shape=state->watch_shape,.input=state->prefs.watch_input,
	};
	gui_rect output={.width=state->width,.height=state->height};
	gui_watch_layout layout;
	lv_obj_t*workspace,*grid,*header;
	uint32_t padding,gap,header_h,pager_h,grid_h,grid_width,grid_height;
	size_t count;
	desktop_shell_launcher_page page;
	if(gui_watch_layout_make(&display,&output,&layout)<0)return -1;
	padding=shell_prefs_scale(6,state->prefs.dpi);
	gap=shell_prefs_scale(4,state->prefs.dpi);
	shell_filter_apps(state);
	page=desktop_shell_launcher_page_make(
		state->apps.filtered_count,layout.max_visible_apps,state->launcher_page
	);
	pager_h=page.paged?shell_prefs_scale(SHELL_MOBILE_PAGER_HEIGHT,state->prefs.dpi):0;
	header_h=shell_prefs_scale(28U,state->prefs.dpi);
	grid_h=layout.content.height>header_h+pager_h?
		layout.content.height-header_h-pager_h:1U;
	grid_width=layout.content.width>padding*2U?
		layout.content.width-padding*2U:1U;
	grid_height=grid_h>padding*2U?grid_h-padding*2U:1U;
	if(gui_watch_grid_cells(&layout,grid_width,grid_height,0,gap,
		&grid_width,&grid_height)<0)return -1;
	state->watch_content=layout.content;
	workspace=state->mobile_workspace;
	/* What went with the old children; a view without a grid makes none again. */
	state->mobile_app_grid=NULL;
	state->mobile_app_page=NULL;
	if(workspace)shell_clear_children(workspace);
	else if((workspace=lv_obj_create(screen)))
		lv_obj_add_event_cb(workspace,shell_gesture_event,LV_EVENT_ALL,NULL);
	if(!workspace){errno=ENOMEM;return -1;}
	state->mobile_workspace=workspace;
	lv_obj_set_size(workspace,(int32_t)layout.content.width,(int32_t)layout.content.height);
	lv_obj_set_pos(workspace,layout.content.x,layout.content.y);
	lv_obj_set_style_bg_color(workspace,state->theme.background,0);
	lv_obj_set_style_bg_opa(workspace,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(workspace,0,0);
	lv_obj_set_style_pad_all(workspace,(int32_t)padding,0);
	/* The screen owns the one circular clip; a second clip would shrink the safe rect. */
	lv_obj_set_style_radius(workspace,0,0);
	lv_obj_set_style_clip_corner(workspace,false,0);
	lv_obj_clear_flag(workspace,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(workspace,LV_OBJ_FLAG_CLICKABLE);
	shell_harden_chrome(workspace);
	state->watch_notification_panel=NULL;
	state->mobile_status=header=lv_obj_create(workspace);
	lv_obj_set_size(header,LV_PCT(100),(int32_t)header_h);
	lv_obj_align(header,LV_ALIGN_TOP_MID,0,0);
	lv_obj_set_style_bg_opa(header,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(header,0,0);
	lv_obj_set_style_pad_all(header,0,0);
	lv_obj_add_flag(header,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(header,shell_watch_notification_toggle,LV_EVENT_CLICKED,NULL);
	shell_build_status_chrome(state);
	shell_harden_chrome(header);
	shell_build_watch_notifications(state,workspace,header_h,
		layout.content.height>header_h?layout.content.height-header_h:1U);
	if(state->mobile_view==SHELL_MOBILE_APP)return 0;
	if(state->mobile_view==SHELL_MOBILE_TASKS){
		shell_build_watch_tasks(state,workspace,header_h,
			layout.content.height>header_h?layout.content.height-header_h:1U);
		return 0;
	}
	if(state->watch_notification_open)return 0;
	state->launcher_page=page.page;
	state->launcher_layout=(shell_launcher_layout){.page=page};
	/* The helper returns cell dimensions; retain the parent dimensions separately. */
	{
		uint32_t cell_width=grid_width,cell_height=grid_height;
		grid= shell_create_mobile_layer(workspace);
		lv_obj_set_size(grid,LV_PCT(100),(int32_t)grid_h);
		lv_obj_align(grid,LV_ALIGN_TOP_MID,0,(int32_t)header_h);
		lv_obj_set_flex_flow(grid,LV_FLEX_FLOW_ROW_WRAP);
		lv_obj_set_flex_align(grid,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(grid,(int32_t)gap,0);
		lv_obj_set_style_pad_row(grid,(int32_t)gap,0);
		state->mobile_app_grid=grid;
		count=page.shown;
		for(size_t index=0;index<count;index++)
			(void)shell_create_mobile_app(state,grid,
				state->apps.filtered[page.first+index],cell_width,cell_height,false);
	}
	if(page.paged)shell_build_mobile_pager(
		state,workspace,&page,(int32_t)(header_h+grid_h),layout.content.width,pager_h
	);
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(workspace);
		lv_label_set_text(empty,_("No applications"));
		lv_obj_center(empty);
	}
	if(state->watch_buttons&&lv_obj_get_child_count(grid))
		lv_group_focus_obj(lv_obj_get_child(grid,0));
	return 0;
}

static void shell_watch_notification_toggle(lv_event_t*event){
	(void)event;
	if(!shell_main.watch_mode)return;
	shell_main.watch_notification_open=!shell_main.watch_notification_open;
	shell_refresh_mobile_workspace(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_update_safe_area(shell_state*state){
	gui_safe_insets insets={0};
	gui_window_caps caps;
	gui_safe_area area;
	shell_prefs prefs;
	uint32_t dpi,base_status,base_nav,pref_status,pref_nav,gap;
	uint32_t safe_status,safe_nav;
	bool changed;
	if(!state)return;
	shell_read_rotation(state);
	if(shell_is_handheld(state)){
		state->status_h=0;
		state->nav_h=0;
		memset(&state->safe_insets,0,sizeof(state->safe_insets));
		return;
	}
	/* A television has no bars; its launcher stays in what the screen shows. */
	if(state->tv){
		gui_rect output={.width=state->width,.height=state->height};
		state->status_h=0;
		state->nav_h=0;
		memset(&state->safe_insets,0,sizeof(state->safe_insets));
		if(gui_tv_workspace_rect(&output,&state->prefs,state->prefs.dpi,&state->tv_rect)<0)
			state->tv_rect=output;
		return;
	}
	prefs=state->prefs;
	if(state->car_mode&&prefs.dpi<160U)prefs.dpi=160U;
	dpi=prefs.dpi?:SHELL_PREFS_DPI_DEFAULT;
	if(gui_window_output_caps(state->output,&caps)==0&&
		gui_window_caps_safe_area(&caps,&area)==0&&!gui_safe_area_empty(&area))
		(void)gui_safe_area_insets(
			&area,state->rotation,state->width,state->height,&insets
		);
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->height*10U>state->width*19U){
		uint32_t min_top=shell_prefs_scale(36U,dpi);
		if(insets.top<min_top)insets.top=min_top;
	}
	shell_prefs_safe_area(
		&prefs,state->width,state->height,state->rotation,&pref_status,&pref_nav
	);
	base_status=shell_prefs_scale(WM_MOBILE_STATUS_HEIGHT_BASE,prefs.dpi);
	if(pref_status>base_status)base_status=pref_status;
	base_nav=prefs.nav==SHELL_PREFS_NAV_GESTURES?
		shell_prefs_scale(8U,prefs.dpi):
		shell_prefs_scale(WM_MOBILE_NAV_HEIGHT_BASE,prefs.dpi);
	if(pref_nav>base_nav)base_nav=pref_nav;
	gap=shell_prefs_scale(4U,prefs.dpi);
	safe_status=insets.top?insets.top+gap:0U;
	safe_nav=insets.bottom?insets.bottom+gap:0U;
	state->status_h=base_status>safe_status?base_status:safe_status;
	state->nav_h=base_nav>safe_nav?base_nav:safe_nav;
	if(state->height&&state->status_h+state->nav_h>=state->height){
		state->status_h=state->height/5U;
		state->nav_h=state->height/6U;
	}
	changed=!state->safe_area_published||
		memcmp(&state->safe_insets,&insets,sizeof(insets))!=0;
	state->safe_insets=insets;
	if(changed&&state->window&&state->wm_path&&
		(!state->wm_watching||state->wm_available)){
		uint32_t win_id=aux_lv_window_id(state->window);
		if(win_id&&gui_wm_client_set_safe_area(
			state->wm_path,win_id,insets.left,insets.top,insets.right,insets.bottom
		)==0)state->safe_area_published=true;
	}
}

/* The kernel's form factor, or one derived from the output size when it reports none. */
static uint32_t shell_output_form_factor(const gui_window_caps*caps){
	shell_prefs_form_factor detected;
	if(caps->form_factor!=WINDOW_FORM_FACTOR_UNKNOWN)return caps->form_factor;
	detected=shell_prefs_form_factor_from_output(
		caps->width,caps->height,caps->width_mm,caps->height_mm
	);
	if(detected==SHELL_FORM_FACTOR_DESKTOP)return WINDOW_FORM_FACTOR_DESKTOP;
	if(detected==SHELL_FORM_FACTOR_HANDHELD)return WINDOW_FORM_FACTOR_HANDHELD;
	if(detected==SHELL_FORM_FACTOR_TABLET)return WINDOW_FORM_FACTOR_TABLET;
	return caps->form_factor;
}

static int shell_apply_output_caps(shell_state*state,const gui_window_caps*caps){
	uint32_t old_form_factor,old_dpi,old_ui_dpi,old_width,old_height;
	uint32_t old_output_features,old_status_h,old_nav_h,old_rotation;
	shell_mode_kind old_ui_mode;
	shell_prefs old_prefs;
	shell_mobile_view old_mobile_view;
	desktop_shell_mobile_history old_mobile_history;
	gui_rect old_tv_rect;
	gui_safe_insets old_safe_insets;
	bool old_dpi_auto,old_eink_mode,old_car_mode,old_tv,old_safe_area_published;
	uint64_t old_mobile_app_bars_due_ms;
	int saved;
	if(!state||!caps){errno=EINVAL;return -1;}
	old_form_factor=state->form_factor;
	old_dpi=state->output_dpi;
	old_ui_dpi=state->prefs.dpi;
	old_width=state->width;
	old_height=state->height;
	old_output_features=state->output_features;
	old_ui_mode=state->ui_mode;
	old_prefs=state->prefs;
	old_dpi_auto=state->dpi_auto;
	old_eink_mode=state->eink_mode;
	old_car_mode=state->car_mode;
	old_tv=state->tv;
	old_tv_rect=state->tv_rect;
	old_status_h=state->status_h;
	old_nav_h=state->nav_h;
	old_safe_insets=state->safe_insets;
	old_safe_area_published=state->safe_area_published;
	old_rotation=state->rotation;
	old_mobile_view=state->mobile_view;
	old_mobile_history=state->mobile_history;
	old_mobile_app_bars_due_ms=state->mobile_app_bars_due_ms;
	state->width=caps->width;
	state->height=caps->height;
	state->output_features=caps->features;
	state->form_factor=shell_output_form_factor(caps);
	if(gui_window_caps_dpi(caps,&state->output_dpi)<0)state->output_dpi=0;
	/* An automatic dpi follows the new output, not the density resolved for the old one. */
	if(state->dpi_auto)state->prefs.dpi=SHELL_PREFS_DPI_AUTO;
	shell_resolve_dpi(state);
	if(shell_resolve_mode(state)<0){
		saved=errno;
		state->form_factor=old_form_factor;
		state->output_dpi=old_dpi;
		state->prefs=old_prefs;
		state->dpi_auto=old_dpi_auto;
		state->eink_mode=old_eink_mode;
		state->car_mode=old_car_mode;
		state->tv=old_tv;
		state->tv_rect=old_tv_rect;
		state->status_h=old_status_h;
		state->nav_h=old_nav_h;
		state->safe_insets=old_safe_insets;
		state->safe_area_published=old_safe_area_published;
		state->rotation=old_rotation;
		state->ui_mode=old_ui_mode;
		state->mobile_view=old_mobile_view;
		state->mobile_history=old_mobile_history;
		state->mobile_app_bars_due_ms=old_mobile_app_bars_due_ms;
		state->width=old_width;
		state->height=old_height;
		state->output_features=old_output_features;
		shell_prefs_set_ui_dpi(state->prefs.dpi);
		(void)shell_apply_eink_policy(state->window,old_eink_mode);
		(void)shell_apply_eink_policy(state->launcher_window,old_eink_mode);
		(void)shell_apply_eink_policy(state->shade_window,old_eink_mode);
		(void)shell_apply_eink_policy(state->lock.window,old_eink_mode);
		(void)shell_apply_eink_policy(state->session_menu.window,old_eink_mode);
		(void)shell_apply_eink_policy(state->ime.window,old_eink_mode);
		errno=saved;
		return -1;
	}
	/* Resolving the mode starts at home; a shell that stays mobile still shows what it did. */
	if(old_ui_mode==SHELL_MODE_MOBILE&&state->ui_mode==SHELL_MODE_MOBILE){
		state->mobile_view=old_mobile_view;
		state->mobile_history=old_mobile_history;
		state->mobile_app_bars_due_ms=old_mobile_app_bars_due_ms;
	}
	shell_update_safe_area(state);
	return old_form_factor!=state->form_factor||old_dpi!=state->output_dpi||
		old_ui_dpi!=state->prefs.dpi||old_ui_mode!=state->ui_mode||
		old_width!=state->width||old_height!=state->height||
		old_rotation!=state->rotation||old_status_h!=state->status_h||
		old_nav_h!=state->nav_h||
		memcmp(&old_safe_insets,&state->safe_insets,sizeof(old_safe_insets))!=0;
}

static int shell_refresh_output_caps(shell_state*state){
	gui_window_caps caps;
	shell_mobile_view view;
	size_t depth;
	uint64_t bars_due_ms;
	bool shade_open,old_mobile;
	int result,saved;
	if(gui_window_output_caps(state->output,&caps)<0)return -1;
	view=state->mobile_view;
	depth=state->mobile_history.count;
	bars_due_ms=state->mobile_app_bars_due_ms;
	shade_open=state->shade_open;
	old_mobile=state->ui_mode==SHELL_MODE_MOBILE;
	{
		int changed=shell_apply_output_caps(state,&caps);
		if(changed<0){
			state->output_rebuild_due=state->window!=NULL;
			return -1;
		}
		if(!changed&&!state->output_rebuild_due)return 0;
	}
	state->output_rebuild_due=state->window!=NULL;
	if(!state->window)return 0;
	aux_lv_window_set_dpi(state->window,state->prefs.dpi);
	result=shell_build_ui(state);
	saved=errno;
	/* The build starts at home, also when it fails late: show the view again, which the next try then keeps. */
	if(old_mobile&&state->ui_mode==SHELL_MODE_MOBILE){
		state->mobile_view=view;
		state->mobile_history.count=depth;
		state->mobile_app_bars_due_ms=bars_due_ms;
		if(state->mobile_workspace)shell_refresh_mobile_workspace(state);
		shell_set_shade_open(state,shade_open);
	}
	if(result<0){
		errno=saved;
		return -1;
	}
	shell_place_ime(state);
	shell_apply_pointer_scale(state);
	shell_publish_workarea(state,true);
	if(shell_present_blit(state->window)<0)return -1;
	state->output_rebuild_due=false;
	return 0;
}

/* A failed refresh is tried again for a while; the next output event may be far away. */
static void shell_try_output_caps(shell_state*state,uint64_t now){
	if(shell_refresh_output_caps(state)<0){
		int error=errno;
		if(desktop_shell_backoff_turn_failed(&state->output_backoff,now))
			fprintf(stderr,"desktop-shell: output capabilities: %s\n",strerror(error));
		return;
	}
	desktop_shell_backoff_reset(&state->output_backoff);
}

static uint32_t shell_ime_height(const shell_state*state){
	uint32_t dp=state&&state->ime.show_extra_bar?266U:228U;
	uint32_t h=shell_prefs_scale(dp,state->prefs.dpi);
	if(state->height&&h>(state->height*42U)/100U)h=(state->height*42U)/100U;
	return h;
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
	int result;
	if(!state){errno=EINVAL;return -1;}
	if(state->lock.window)return 0;
	result=shell_lock_open(
		&state->lock,state->output,
		state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		&state->prefs
	);
	if(result<0)return result;
	if(shell_apply_eink_policy(state->lock.window,state->eink_mode)<0){
		result=errno;
		shell_lock_close(&state->lock);
		errno=result;
		return -1;
	}
	return 0;
}

/* A locked shell publishes nothing: the shade and its nodes must be gone before that. */
static void shell_lock_shade(shell_state*state){
	bool stale=state->shade_open||state->shade_closing||state->accessibility_dirty;
	shell_close_shade_immediate(state);
	if(!stale||shell_publish_accessibility(state)==0)return;
	fprintf(stderr,"desktop-shell: warning: accessibility at the lock: %s\n",strerror(errno));
	state->accessibility_dirty=true;
	state->accessibility_due_ms=shell_now_ms();
}

/* Has the manager lock the output behind the lock screen, or unlock it. */
static int shell_lock_surface(shell_state*state,bool locked){
#ifdef CONFIG_FULL_SELFTEST
	if(shell_idle_lock_test)return shell_lock_surface_test?shell_lock_surface_test(locked):0;
#endif
	return gui_wm_client_lock_surface(state->wm_path,aux_lv_window_id(state->lock.window),locked);
}

static int shell_lock_pending(shell_state*state,bool*pending){
#ifdef CONFIG_FULL_SELFTEST
	if(shell_idle_lock_test){*pending=shell_lock_pending_test;return 0;}
#endif
	return gui_wm_client_lock_pending(state->wm_path,pending);
}

static int shell_unlock_surface(shell_state*state){
	bool pending;
	if(shell_lock_surface(state,false)==0)return 0;
	if(errno!=EINVAL||shell_lock_pending(state,&pending)<0)return -1;
	if(!pending)return 0;
	/* Locked by a manager now gone: the one since unlocks only from a lock screen it was shown. */
	return shell_lock_surface(state,true)<0?-1:shell_lock_surface(state,false);
}

/* What the manager was asked for last is done, or is to be asked for again. */
static void shell_lock_answered(shell_state*state,bool done,uint64_t now){
	int error=errno;
	uint64_t after=shell_now_ms();
	state->lock_due=!done;
	if(done){
		desktop_shell_backoff_reset(&state->lock_backoff);
		state->lock_failures=0;
		state->lock_held=false;
		return;
	}
	if(++state->lock_failures==SHELL_LOCK_FAILURES)
		fprintf(stderr,"desktop-shell: warning: the output is still not %s: %s\n",
			state->locked?"locked":"unlocked",strerror(error));
	desktop_shell_backoff_failed(&state->lock_backoff,after>now?after:now);
}

/* A kiosk takes no lock screen. */
static bool shell_kiosk_active(shell_state*state){
	gui_wm_kiosk_status kiosk;
#ifdef CONFIG_FULL_SELFTEST
	if(shell_idle_lock_test)return false;
#endif
	return gui_wm_client_kiosk_status(state->wm_path,&kiosk)==0&&kiosk.active;
}

/* Over an output not locked the lock screen itself stays on top and has the keys, which go to an application if not. */
static void shell_lock_hold(shell_state*state){
	gui_window_client*client;
	state->lock_held=true;
	if(!state->lock.window)return;
	client=aux_lv_window_client(state->lock.window);
	(void)gui_window_client_restack(client,WINDOW_RESTACK_RAISE,7);
	if(gui_window_client_take_keyboard_focus(client)<0&&state->lock_failures<=1U)
		fprintf(stderr,"desktop-shell: warning: lock screen focus: %s\n",strerror(errno));
}

/* The keys go back to the window below, before the lock screen that has them goes. */
static void shell_lock_release(shell_state*state){
	gui_window_client*client;
	if(!state->lock_held)return;
	state->lock_held=false;
	if(!state->lock.window)return;
	client=aux_lv_window_client(state->lock.window);
	(void)gui_window_client_set_keyboard_focusable(client,false);
	(void)gui_window_client_set_keyboard_focusable(client,true);
}

/* The desktop's wallpaper, darkened; NULL leaves the lock screen its gradient. */
static lv_image_dsc_t*shell_lock_backdrop(const shell_state*state){
	if(!state->wallpaper_object||state->eink_mode||
		state->prefs.theme==SHELL_PREFS_THEME_HIGH_CONTRAST)return NULL;
	return shell_wallpaper_backdrop(lv_image_get_src(state->wallpaper_object));
}

static int shell_show_lock(shell_state*state){
	bool answered,windowed=true;
	int error;
	if(state->locked)return 0;
#ifdef CONFIG_FULL_SELFTEST
	windowed=!shell_idle_lock_test;
#endif
	if(windowed){
		if(shell_ensure_lock(state)<0)return -1;
		shell_lock_set_backdrop(&state->lock,shell_lock_backdrop(state));
		if(shell_lock_prepare(&state->lock)<0)return -1;
	}
	answered=shell_lock_surface(state,true)==0;
	error=errno;
	if(!answered&&shell_kiosk_active(state)){
		shell_lock_hide(&state->lock,true);
		errno=error;
		return -1;
	}
	/* The manager has shown the window already, unless it did not lock: the lock screen comes up all the same. */
	if(windowed&&shell_lock_show(&state->lock)<0)
		fprintf(stderr,"desktop-shell: warning: lock screen: %s\n",strerror(errno));
	shell_lock_shade(state);
	state->locked=true;
	errno=error;
	shell_lock_answered(state,answered,0);
	if(!answered)shell_lock_hold(state);
	shell_touchpad_lock_changed(state,true);
	if(state->watch_mode){
		uint64_t now=shell_now_ms();
		shell_enter_locked_ambient(state,now);
		shell_check_idle_lock(state,now);
	}
	return 0;
}

/*
 * Takes the lock screen down. Over an output the manager was not known to have
 * locked it goes at once: a lock that was only slow is ended when it answers.
 */
static int shell_hide_lock(shell_state*state){
	bool answered=shell_unlock_surface(state)==0;
	int error=errno;
	if(!answered&&!state->lock_due)return -1;
	shell_lock_release(state);
	shell_lock_hide(&state->lock,!answered);
	state->locked=false;
	state->lock_failures=0;
	desktop_shell_backoff_reset(&state->lock_backoff);
	errno=error;
	shell_lock_answered(state,answered,0);
	/* The manager takes no work area while locked. */
	desktop_shell_backoff_reset(&state->workarea_backoff);
	shell_touchpad_lock_changed(state,false);
	return 0;
}

/* Asks again for the lock the manager did not take, or once unlocked here for its end. */
static void shell_retry_lock(shell_state*state,uint64_t now){
	int r;
	if(!state->lock_due||!desktop_shell_backoff_due(&state->lock_backoff,now))return;
	r=state->locked?shell_lock_surface(state,true):shell_unlock_surface(state);
	shell_lock_answered(state,r==0,now);
	/* Something else may have come up since. */
	if(r<0&&state->locked&&!shell_kiosk_active(state))shell_lock_hold(state);
}

/* An output locked by a shell or manager now gone, or whose lock screen is gone, gets one again. */
static void shell_restore_lock(shell_state*state,uint64_t now){
	bool pending;
	int r;
	if(!state->wm_attached||!state->lock_check||state->lock_due||now<state->lock_check_ms)return;
	r=gui_wm_client_lock_pending(state->wm_path,&pending);
	if(!r&&pending)r=state->locked?
		gui_wm_client_show_modal(state->wm_path,aux_lv_window_id(state->lock.window)):
		shell_show_lock(state);
	if(r<0){
		fprintf(stderr,"desktop-shell: warning: lock screen not restored: %s\n",strerror(errno));
		state->lock_check_ms=now+SHELL_WM_SUBSCRIBE_RETRY_MS;
		return;
	}
	state->lock_check=false;
}

static int shell_handle_session_action(void*opaque,shell_session_action action){
	shell_state*state=opaque;
	if(!state){errno=EINVAL;return -1;}
	switch(action){
	case SHELL_SESSION_ACTION_LOCK:
		if(shell_show_lock(state)<0)return -1;
		state->last_input_ms=shell_now_ms();
		return 0;
	case SHELL_SESSION_ACTION_BOOT_MENU:
		shell_start_app("/bin/bootmenu");
		return 0;
	case SHELL_SESSION_ACTION_LOGOUT:
		/* Only a shell a session started has one to end. */
		if(state->supervisor_pid<=0||state->supervisor_pid==getpid()){
			errno=ENOTSUP;
			return -1;
		}
		return gui_session_logout();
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
	if(shell_apply_eink_policy(
		state->session_menu.window,state->eink_mode
	)<0){
		saved=errno;
		shell_session_menu_close(&state->session_menu);
		errno=saved;
		return -1;
	}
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
	uint32_t ime_h,ime_y,nav_h;
	if(!state){errno=EINVAL;return -1;}
	if(state->ime.window)return 0;
	ime_h=shell_ime_height(state);
	if(!ime_h){errno=EINVAL;return -1;}
	/* Over a phone's navigation bar; a desktop's keyboard lies at the bottom, over the dock. */
	nav_h=state->ui_mode==SHELL_MODE_MOBILE?state->nav_h:0;
	ime_y=state->height>ime_h+nav_h?state->height-nav_h-ime_h:0;
	if(shell_ime_open(
		&state->ime,state->output,state->prefs.dpi,
		state->width,ime_h,ime_y,state->wm_path,
		state->requested_mode==SHELL_MODE_HANDHELD
	)<0)return -1;
	if(shell_apply_eink_policy(state->ime.window,state->eink_mode)<0){
		int saved=errno;
		shell_ime_close(&state->ime);
		errno=saved;
		return -1;
	}
	return 0;
}

static void shell_filter_apps(shell_state*state){
	const char*query=desktop_shell_search_query_text(state->search_query);
	desktop_shell_launcher_apps_filter(
		&state->apps,query
	);
	if(state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_HOME&&
		state->launcher_selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX&&query[0])return;
	if(state->launcher_selection>=state->apps.filtered_count)
		state->launcher_selection=state->apps.filtered_count?
			0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
}

static size_t shell_launcher_selected_app(const shell_state*state){
	if(!state||state->launcher_selection>=state->apps.filtered_count)
		return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	return state->apps.filtered[state->launcher_selection];
}

static size_t shell_mobile_grid_count(const shell_state*state){
	size_t dock_count;
	if(!state)return 0;
	dock_count=state->launcher_layout.dock_count;
	return state->apps.filtered_count>dock_count?
		state->apps.filtered_count-dock_count:0;
}

static size_t shell_mobile_page_selection(
	const shell_state*state,size_t page
){
	size_t dock_count,capacity,first;
	if(!state)return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	dock_count=state->launcher_layout.dock_count;
	capacity=state->launcher_layout.page.capacity;
	if(!capacity||page>SIZE_MAX/capacity)return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	first=page*capacity;
	if(first>=shell_mobile_grid_count(state)||first>SIZE_MAX-dock_count)
		return DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	return dock_count+first;
}

static bool shell_mobile_selection_move(
	const shell_state*state,size_t current,uint16_t code,size_t*result
){
	desktop_shell_keyboard_grid_direction direction;
	size_t dock_count,grid_count,local;
	if(!state||!result)return false;
	switch(code){
	case KEY_LEFT:direction=DESKTOP_SHELL_KEYBOARD_GRID_LEFT;break;
	case KEY_RIGHT:direction=DESKTOP_SHELL_KEYBOARD_GRID_RIGHT;break;
	case KEY_UP:direction=DESKTOP_SHELL_KEYBOARD_GRID_UP;break;
	case KEY_DOWN:direction=DESKTOP_SHELL_KEYBOARD_GRID_DOWN;break;
	default:return false;
	}
	dock_count=state->launcher_layout.dock_count;
	grid_count=shell_mobile_grid_count(state);
	if(!state->apps.filtered_count){
		*result=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		return true;
	}
	if(current>=state->apps.filtered_count)
		current=direction==DESKTOP_SHELL_KEYBOARD_GRID_LEFT||
			direction==DESKTOP_SHELL_KEYBOARD_GRID_UP?
			state->apps.filtered_count-1U:0;
	if(current<dock_count){
		if(direction==DESKTOP_SHELL_KEYBOARD_GRID_UP||!grid_count){
			*result=current;
			return true;
		}
		if(direction==DESKTOP_SHELL_KEYBOARD_GRID_DOWN){
			*result=dock_count+MIN(current,grid_count-1U);
			return true;
		}
		*result=desktop_shell_keyboard_grid_move(
			current,dock_count,dock_count,
			DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,direction
		);
		return true;
	}
	if(!grid_count){
		*result=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		return true;
	}
	local=current-dock_count;
	if(direction==DESKTOP_SHELL_KEYBOARD_GRID_UP&&
		local<state->launcher_layout.columns&&local<dock_count){
		*result=local;
		return true;
	}
	local=desktop_shell_keyboard_grid_move(
		local,grid_count,state->launcher_layout.columns,
		DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,direction
	);
	*result=local==DESKTOP_SHELL_KEYBOARD_NO_INDEX?
		DESKTOP_SHELL_KEYBOARD_NO_INDEX:dock_count+local;
	return true;
}

static lv_obj_t*shell_mobile_app_button(shell_state*state,size_t app_index){
	if(!state)return NULL;
	lv_obj_t*lists[]={state->mobile_dock,state->mobile_app_grid};
	for(size_t list_index=0;list_index<ARRAY_SIZE(lists);list_index++){
		lv_obj_t*list=lists[list_index];
		if(!list)continue;
		for(uint32_t child_index=0;child_index<lv_obj_get_child_count(list);child_index++){
			lv_obj_t*button=lv_obj_get_child(list,(int32_t)child_index);
			uintptr_t stored=(uintptr_t)lv_obj_get_user_data(button);
			if(stored&&stored-1U==app_index)return button;
		}
	}
	return NULL;
}

static int shell_check_mobile_selection(shell_state*state,const char*gate){
	size_t app_index=shell_launcher_selected_app(state);
	lv_obj_t*button=shell_mobile_app_button(state,app_index);
	const gui_accessibility_tree*tree=
		desktop_shell_production_accessibility_tree(
			&state->accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN
		);
	const gui_accessibility_node*node=tree?gui_accessibility_find(
		tree,desktop_shell_production_accessibility_app_id(app_index)
	):NULL;
	if(app_index==DESKTOP_SHELL_KEYBOARD_NO_INDEX||!button||
		!lv_obj_has_state(button,LV_STATE_FOCUS_KEY)||!node||
		!(node->state&GUI_ACCESSIBILITY_STATE_SELECTED)){
		fprintf(stderr,
			"DESKTOP_SHELL_INPUT_FAIL gate=%s selection=%zu focus=%d accessibility=%d\n",
			gate,app_index,button&&lv_obj_has_state(button,LV_STATE_FOCUS_KEY),
			node&&(node->state&GUI_ACCESSIBILITY_STATE_SELECTED)!=0
		);
		errno=EPROTO;
		return -1;
	}
	return 0;
}

static void shell_notifications_changed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	shell_state*state=userdata;
	(void)bus,(void)subscription,(void)message;
	state->notifications_due=true;
	if(state->ambient_ready&&gui_watch_ambient_active(&state->ambient_state)){
		gui_watch_ambient_event event;
		(void)gui_watch_ambient_lvgl_owner_signal(
			&state->ambient_owner,GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION,&event
		);
	}
}

static int shell_watch_notifications(shell_state*state){
	int bus=gui_bus();
	state->notifications_due=true;
	if(bus<0)return -1;
	state->notification_watch=notification_client_watch(
		bus,state->notification_path,shell_notifications_changed,state
	);
	return state->notification_watch<0?-1:0;
}

static bool shell_poll_notifications(shell_state*state){
	size_t count=0;
	bool changed;
	int bus;
	if(!state->notifications_due)return false;
	state->notifications_due=false;
	/* A service not there lists nothing, which is what it shows. */
	if((bus=gui_bus())<0||notification_client_list(
		bus,state->notification_path,state->output,state->notification_scratch,
		DESKTOP_SHELL_NOTIFICATION_CAPACITY,&count
	)<0)count=0;
	if(count>DESKTOP_SHELL_NOTIFICATION_CAPACITY)
		count=DESKTOP_SHELL_NOTIFICATION_CAPACITY;
	if(desktop_shell_notification_store_merge(
		&state->notifications,state->notification_scratch,count,&changed
	)<0)return false;
	return changed;
}

static void shell_refresh_mobile_workspace(shell_state*state);
static void shell_refresh_desktop_launcher(shell_state*state);
static lv_obj_t*shell_create_icon_tile(
	shell_state*state,lv_obj_t*parent,const char*program,
	uint32_t size,uint32_t image_size
);
static void shell_show_launch_overlay(shell_state*state);
static void shell_hide_launch_overlay(shell_state*state);
static void shell_abort_launch(shell_state*state,const char*reason);
static void shell_clear_children(lv_obj_t*obj);
static void shell_refresh_mobile_nav_opts(shell_state *state, bool animate);
static void shell_refresh_mobile_nav(shell_state*state);
static lv_color_t shell_mobile_overlay_color(const shell_state*state);
static void shell_set_shade_open(shell_state*state,bool open);
static void shell_close_shade_immediate(shell_state*state);
static int32_t shell_shade_closed_y(const shell_state*state);
static void shell_shade_apply_progress(shell_state*state,int32_t y);
static void shell_shade_animate_to(shell_state*state,int32_t target_y,bool closing);
static bool shell_refresh_shade(shell_state*state);
static void shell_refresh_status_bar(shell_state*state);
static void shell_build_mobile_nav_buttons(shell_state*state);
static lv_obj_t*shell_create_ime_button(lv_obj_t*parent,int32_t extent);
static int shell_build_ui(shell_state*state);
static int shell_save_prefs(const shell_state*state);
static int shell_toggle_rotation_lock(shell_state*state);

static int shell_ambient_get_brightness(void*opaque,uint32_t*level){
	shell_state*state=opaque;
	if(!state||!level){errno=EINVAL;return -1;}
	if(gui_window_output_panel_brightness(state->output,
		&state->ambient_brightness,&state->ambient_brightness_max)<0)return -1;
	if(!state->ambient_brightness_max){errno=ERANGE;return -1;}
	state->ambient_brightness_percent=(uint64_t)state->ambient_brightness*100U/
		state->ambient_brightness_max;
	*level=state->ambient_brightness_percent;
	return 0;
}

static int shell_ambient_set_brightness(void*opaque,uint32_t level){
	shell_state*state=opaque;
	uint32_t raw;
	if(!state||level>100U){errno=EINVAL;return -1;}
	raw=level==state->ambient_brightness_percent?state->ambient_brightness:
		((uint64_t)level*state->ambient_brightness_max+50U)/100U;
	return gui_window_output_set_panel_brightness(state->output,raw);
}

static int shell_ambient_panel_power(void*opaque,bool on){
	shell_state*state=opaque;
	if(!state){errno=EINVAL;return -1;}
	return gui_window_output_set_panel_power(state->output,on);
}

static int shell_ambient_draw(
	void*opaque,lv_obj_t*screen,const gui_watch_ambient_event*event,
	uint32_t background_argb
){
	shell_state*state=opaque;
	if(!state||!screen){errno=EINVAL;return -1;}
	if(!event&&state->ambient_backdrop){
		lv_obj_del(state->ambient_backdrop);
		state->ambient_backdrop=NULL;
		state->ambient_scene=NULL;
		state->ambient_clock=NULL;
		return 0;
	}
	if(!state->ambient_backdrop){
		state->ambient_backdrop=lv_obj_create(screen);
		if(!state->ambient_backdrop){errno=ENOMEM;return -1;}
		lv_obj_remove_flag(state->ambient_backdrop,LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_size(state->ambient_backdrop,LV_PCT(100),LV_PCT(100));
		lv_obj_set_pos(state->ambient_backdrop,0,0);
		lv_obj_set_style_bg_color(state->ambient_backdrop,
			lv_color_hex(background_argb&UINT32_C(0x00ffffff)),0);
		lv_obj_set_style_bg_opa(state->ambient_backdrop,LV_OPA_COVER,0);
	}
	if(!state->ambient_scene){
		state->ambient_scene=lv_obj_create(state->ambient_backdrop);
		if(!state->ambient_scene){errno=ENOMEM;return -1;}
		lv_obj_remove_flag(state->ambient_scene,LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_style_bg_opa(state->ambient_scene,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(state->ambient_scene,0,0);
		lv_obj_set_style_shadow_width(state->ambient_scene,0,0);
		lv_obj_set_style_pad_all(state->ambient_scene,0,0);
	}
	if(!state->ambient_clock){
		state->ambient_clock=lv_label_create(state->ambient_scene);
		if(!state->ambient_clock){errno=ENOMEM;return -1;}
		lv_obj_set_style_text_font(state->ambient_clock,aux_lv_font_normal(),0);
		lv_obj_set_style_text_color(state->ambient_clock,lv_color_hex(0x99a3aa),0);
		lv_obj_set_style_text_align(state->ambient_clock,LV_TEXT_ALIGN_CENTER,0);
	}
	shell_refresh_clock_text();
	lv_label_set_text(state->ambient_clock,shell_clock_text);
	lv_obj_set_size(state->ambient_scene,
		(int32_t)state->ambient_state.policy.scene_width,
		(int32_t)state->ambient_state.policy.scene_height);
	lv_obj_set_pos(state->ambient_scene,
		event?(int32_t)event->x:(int32_t)state->ambient_state.policy.safe_inset_px,
		event?(int32_t)event->y:(int32_t)state->ambient_state.policy.safe_inset_px);
	lv_obj_center(state->ambient_clock);
	lv_obj_move_foreground(state->ambient_backdrop);
	lv_obj_move_foreground(state->ambient_scene);
	return 0;
}

static void shell_radio_event(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	shell_state*state=userdata;
	(void)bus,(void)subscription,(void)message;
	if(state)state->radio_due=true;
}

static void shell_radio_close(shell_state*state){
	int*handles[]={
		&state->network_events_watch,&state->network_properties_watch,
		&state->network_names_watch,&state->network_wifi_state_watch,
		&state->network_link_state_watch,&state->bluetooth_events_watch,
		&state->bluetooth_state_watch,&state->bluetooth_names_watch,
	};
	for(size_t index=0;index<ARRAY_SIZE(handles);index++){
		if(*handles[index]>=0)(void)ipcbus_close(*handles[index]);
		*handles[index]=-1;
	}
	state->network_wifi_state_watch_path[0]=0;
	state->network_link_state_watch_path[0]=0;
}

static void shell_radio_watch(shell_state*state){
	int bus;
	if(!state)return;
	shell_radio_close(state);
	if((bus=gui_bus())<0)return;
	state->network_events_watch=ipcbus_subscribe(
		bus,SHELL_NETD_PATH "/Wifi","Events",shell_radio_event,state
	);
	state->network_properties_watch=ipcbus_watch_property(
		bus,SHELL_NETD_PATH "/Wifi","Items",shell_radio_event,state
	);
	state->network_names_watch=ipcbus_watch_names(
		bus,SHELL_NETD_PATH "/Wifi",shell_radio_event,state
	);
	state->bluetooth_events_watch=ipcbus_subscribe(
		bus,SHELL_BLUETOOTH_PATH,"Events",shell_radio_event,state
	);
	state->bluetooth_state_watch=ipcbus_watch_property(
		bus,SHELL_BLUETOOTH_PATH,"State",shell_radio_event,state
	);
	state->bluetooth_names_watch=ipcbus_watch_names(
		bus,SHELL_BLUETOOTH_PATH,shell_radio_event,state
	);
	state->radio_due=true;
}

static void shell_radio_watch_wifi_state(shell_state*state){
	int bus;
	if(!state)return;
	if(strcmp(state->network_wifi_state_watch_path,state->wifi_path)){
		if(state->network_wifi_state_watch>=0)
			(void)ipcbus_close(state->network_wifi_state_watch);
		state->network_wifi_state_watch=-1;
		state->network_wifi_state_watch_path[0]=0;
	}
	if(strcmp(state->network_link_state_watch_path,state->wifi_link_path)){
		if(state->network_link_state_watch>=0)
			(void)ipcbus_close(state->network_link_state_watch);
		state->network_link_state_watch=-1;
		state->network_link_state_watch_path[0]=0;
	}
	if((!state->wifi_path[0]&&!state->wifi_link_path[0])||
		(bus=gui_bus())<0)return;
	if(state->wifi_path[0]&&state->network_wifi_state_watch<0){
		state->network_wifi_state_watch=ipcbus_watch_property(
			bus,state->wifi_path,"State",shell_radio_event,state
		);
		if(state->network_wifi_state_watch>=0)
			strlcpy(state->network_wifi_state_watch_path,state->wifi_path,
				sizeof(state->network_wifi_state_watch_path));
	}
	if(state->wifi_link_path[0]&&state->network_link_state_watch<0){
		state->network_link_state_watch=ipcbus_watch_property(
			bus,state->wifi_link_path,"State",shell_radio_event,state
		);
		if(state->network_link_state_watch>=0)
			strlcpy(state->network_link_state_watch_path,state->wifi_link_path,
				sizeof(state->network_link_state_watch_path));
	}
}

static int shell_radio_wifi_rank(
	bool properties_valid,bool authorized,bool link_up,bool blocked
){
	if(!properties_valid)return 0;
	if(authorized&&link_up&&!blocked)return 3;
	return authorized?2:1;
}

static bool shell_radio_wifi_candidate_preferred(int current,int candidate){
	return candidate>current;
}

static bool shell_radio_read_wifi(shell_state*state){
	ipcbus_result result={.timeout_ms=1000};
	bool present=false,enabled=false,connected=false,blocked=false,link_up=false;
	int best_rank=0;
	char id[sizeof(state->wifi_id)]="";
	char path[sizeof(state->wifi_path)]="";
	char link_path[sizeof(state->wifi_link_path)]="";
	int bus;
	if((bus=gui_bus())<0)goto apply;
	if(ipcbus_read_property(bus,SHELL_NETD_PATH "/Wifi","Items",&result)>=0&&
		result.status>=0){
		ipcbus_view items=ipcbus_view_get(result.value,"Items");
		if(ipcbus_view_type(items)==IPCBUS_TYPE_INVALID)items=result.value;
		for(size_t index=0;index<ipcbus_view_count(items);index++){
			ipcbus_view item=ipcbus_view_at(items,index);
			const char*item_id=ipcbus_view_string(
				ipcbus_view_get(item,"id"),NULL
			);
			const char*link=ipcbus_view_string(
				ipcbus_view_get(item,"link"),NULL
			);
			ipcbus_result state_result={.timeout_ms=1000};
			ipcbus_result link_result={.timeout_ms=1000};
			bool state_valid=false,link_valid=false,authorized=false;
			bool candidate_blocked=false,candidate_link_up=false;
			char radio_path[sizeof(path)];
			char candidate_link_path[sizeof(link_path)];
			int rank;
			if(!item_id||!link)continue;
			if(snprintf(radio_path,sizeof(radio_path),
				SHELL_NETD_PATH "/Wifi/%s",item_id)>=(int)sizeof(radio_path))continue;
			if(ipcbus_read_property(bus,radio_path,"State",&state_result)>=0&&
				state_result.status>=0){
				bool soft=false,hard=false;
				if(ipcbus_view_bool(ipcbus_view_get(
					state_result.value,"blocked_soft"),&soft)&&
					ipcbus_view_bool(ipcbus_view_get(
						state_result.value,"blocked_hard"),&hard)){
					state_valid=true;
					candidate_blocked=soft||hard;
				}
				(void)ipcbus_view_bool(ipcbus_view_get(
					state_result.value,"authorized"),&authorized
				);
			}
			{
				if(snprintf(candidate_link_path,sizeof(candidate_link_path),
					SHELL_NETD_PATH "/Links/%s",link)>=
					(int)sizeof(candidate_link_path))candidate_link_path[0]=0;
				if(candidate_link_path[0]&&ipcbus_read_property(
					bus,candidate_link_path,"State",&link_result)>=0&&
					link_result.status>=0)
					link_valid=ipcbus_view_bool(ipcbus_view_get(
						link_result.value,"admin_up"),&candidate_link_up);
			}
			/* Skip incomplete radios and prefer one the user has authorized. */
			rank=shell_radio_wifi_rank(
				state_valid&&link_valid,authorized,candidate_link_up,candidate_blocked
			);
			if(shell_radio_wifi_candidate_preferred(best_rank,rank)){
				best_rank=rank;
				present=true;
				blocked=candidate_blocked;
				link_up=candidate_link_up;
				enabled=!blocked;
				connected=rank==3;
				strlcpy(id,item_id,sizeof(id));
				strlcpy(path,radio_path,sizeof(path));
				strlcpy(link_path,candidate_link_path,sizeof(link_path));
			}
			ipcbus_result_release(bus,&state_result);
			ipcbus_result_release(bus,&link_result);
			if(best_rank==3)break;
		}
	}
	ipcbus_result_release(bus,&result);
apply:
	{
		bool changed=state->wifi_present!=present||state->wifi_enabled!=enabled||
			state->wifi_connected!=connected||state->wifi_blocked!=blocked||
			state->wifi_link_up!=link_up||strcmp(state->wifi_id,id)||
			strcmp(state->wifi_path,path)||strcmp(state->wifi_link_path,link_path);
		state->wifi_present=present;
		state->wifi_enabled=enabled;
		state->wifi_connected=connected;
		state->wifi_blocked=blocked;
		state->wifi_link_up=link_up;
		strlcpy(state->wifi_id,id,sizeof(state->wifi_id));
		strlcpy(state->wifi_path,path,sizeof(state->wifi_path));
		strlcpy(state->wifi_link_path,link_path,sizeof(state->wifi_link_path));
		return changed;
	}
}

static bool shell_status_wifi_visible(const shell_state*state){
	return state&&state->wifi_connected;
}

static bool shell_radio_read_bluetooth(shell_state*state){
	ipcbus_result result={.timeout_ms=1000};
	bool present=false,enabled=false,connected=false,blocked=false;
	char adapter[sizeof(state->bluetooth_adapter)]="";
	int bus;
	if((bus=gui_bus())<0)goto apply;
	if(ipcbus_read_property(bus,SHELL_BLUETOOTH_PATH,"State",&result)>=0&&
		result.status>=0){
		ipcbus_view adapters=ipcbus_view_get(result.value,"Adapters");
		ipcbus_view devices=ipcbus_view_get(result.value,"Devices");
		for(size_t index=0;index<ipcbus_view_count(adapters);index++){
			ipcbus_view item=ipcbus_view_at(adapters,index);
			const char*path=ipcbus_view_string(ipcbus_view_get(item,"Path"),NULL);
			bool powered=false,item_blocked=false;
			if(!path)continue;
			present=true;
			if(!adapter[0])strlcpy(adapter,path,sizeof(adapter));
			(void)ipcbus_view_bool(ipcbus_view_get(item,"Powered"),&powered);
			(void)ipcbus_view_bool(ipcbus_view_get(item,"Blocked"),&item_blocked);
			if(powered&&!item_blocked)enabled=true;
			if(item_blocked)blocked=true;
		}
		for(size_t index=0;index<ipcbus_view_count(devices);index++){
			bool item_connected=false;
			(void)ipcbus_view_bool(ipcbus_view_get(
				ipcbus_view_at(devices,index),"Connected"),&item_connected
			);
			if(item_connected){connected=true;break;}
		}
	}
	ipcbus_result_release(bus,&result);
apply:
	{
		bool changed=state->bluetooth_present!=present||
			state->bluetooth_enabled!=enabled||state->bluetooth_connected!=connected||
			state->bluetooth_blocked!=blocked||strcmp(state->bluetooth_adapter,adapter);
		state->bluetooth_present=present;
		state->bluetooth_enabled=enabled;
		state->bluetooth_connected=connected;
		state->bluetooth_blocked=blocked;
		strlcpy(state->bluetooth_adapter,adapter,sizeof(state->bluetooth_adapter));
		return changed;
	}
}

static bool shell_radio_refresh(shell_state*state){
	bool changed;
	if(!state)return false;
	changed=shell_radio_read_wifi(state);
	shell_radio_watch_wifi_state(state);
	if(shell_radio_read_bluetooth(state))changed=true;
	return changed;
}

static int shell_radio_call_writer(
	const char*path,const char*method,ipcbus_writer*writer
){
	ipcbus_result result={.timeout_ms=3000};
	int bus,r,status;
	if((bus=gui_bus())<0)return -1;
	r=ipcbus_call_method_writer(bus,path,method,writer,&result);
	if(r<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	if(status<0){errno=-status;return -1;}
	return 0;
}

static int shell_radio_set_wifi_blocked(shell_state*state,bool blocked){
	ipcbus_writer writer;
	int result;
	if(!state->wifi_present||!state->wifi_path[0]){errno=ENODEV;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"blocked");ipcbus_write_bool(&writer,blocked);
	ipcbus_write_map_end(&writer);
	result=shell_radio_call_writer(state->wifi_path,"SetBlocked",&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int shell_radio_set_bluetooth(
	shell_state*state,const char*method,bool value
){
	ipcbus_writer writer;
	int result;
	if(!state->bluetooth_present||!state->bluetooth_adapter[0]){errno=ENODEV;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Adapter");ipcbus_write_string(
		&writer,state->bluetooth_adapter
	);
	ipcbus_write_key(&writer,"Arguments");ipcbus_write_bool(&writer,value);
	ipcbus_write_map_end(&writer);
	result=shell_radio_call_writer(SHELL_BLUETOOTH_PATH,method,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int shell_toggle_radio(shell_state*state,uintptr_t which){
	int result;
	if(which==SHELL_QUICK_WIFI)
		result=shell_radio_set_wifi_blocked(state,!state->wifi_blocked);
	else if(which==SHELL_QUICK_BLUETOOTH){
		if(!state->bluetooth_enabled&&state->bluetooth_blocked&&
			shell_radio_set_bluetooth(state,"SetBlocked",false)<0)
			return -1;
		result=shell_radio_set_bluetooth(
			state,"SetPowered",!state->bluetooth_enabled
		);
	}else{errno=EINVAL;return -1;}
	if(result<0)return -1;
	state->radio_error[0]=0;
	state->radio_error_kind=SHELL_QUICK_COUNT;
	/* The service property and channel event, after the driver accepts the
	 * method, are the only source of the new state. */
	state->radio_due=true;
	return 0;
}

static void shell_radio_refresh_ui(shell_state*state){
	if(!state)return;
	shell_refresh_status_bar(state);
	if(state->ui_mode!=SHELL_MODE_MOBILE){
		shell_refresh_clock_text();
		if(state->window)(void)shell_present_desktop_clock(state);
	}
	if(state->shade_open)shell_refresh_shade(state);
	if(state->window)(void)shell_present_blit(state->window);
	(void)shell_publish_accessibility(state);
}

static int shell_show_session_menu(shell_state*state){
	bool main_changed=false;
	if(!state||state->locked||shell_kiosk_set(state)){errno=EBUSY;return -1;}
	if(state->session_menu.active)return 0;
	if(state->launcher_open){
		shell_set_launcher_open(state,false);
		shell_launcher_want=false;
		shell_launcher_want_valid=false;
	}
	if(state->shade_open||state->shade_closing){
		shell_close_shade_immediate(state);
		main_changed=true;
	}
	if(state->ime.visible&&state->ime.window)shell_ime_hide(&state->ime);
	if(main_changed)(void)shell_present_blit(state->window);
	if(shell_ensure_session_menu(state)<0)return -1;
	return shell_session_menu_show(&state->session_menu);
}

static void shell_show_session_menu_event(lv_event_t*event){
	if(shell_main.ui_mode==SHELL_MODE_MOBILE&&event&&(!shell_main.shade_open||shell_main.shade_dragging))return;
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

static int shell_hold_child_signal(sigset_t*previous){
	sigset_t child;
	sigemptyset(&child);
	sigaddset(&child,SIGCHLD);
	return sigprocmask(SIG_BLOCK,&child,previous);
}

static void shell_release_child_signal(const sigset_t*previous){
	int saved=errno;
	(void)sigprocmask(SIG_SETMASK,previous,NULL);
	errno=saved;
}

static void shell_go_home_apply(shell_state*state,bool defer_present){
	if(shell_is_handheld(state)){
		if(state->handheld.phase==DESKTOP_SHELL_HANDHELD_PAUSED&&
			state->handheld.saved_focus){
			sigset_t previous;
			if(shell_hold_child_signal(&previous)<0)return;
			int result=gui_wm_client_handheld_lifecycle(
				state->wm_path,state->handheld.saved_focus,"Resume",
				state->handheld.pause_generation?:1U
			);
			shell_release_child_signal(&previous);
			if(result<0)return;
		}
		shell_handheld_neutralize_inputs(state);
		(void)desktop_shell_handheld_cancel_overlay(&state->handheld);
		shell_destroy_handheld_overlay(state);
	}
	state->mobile_tasks_exiting=false;
	state->mobile_tasks_from_app=false;
	state->recents_origin_window_id=0;
	state->recents_origin_window_birth=0;
	state->app_activate_grace_until_ms=0;
	state->recents_cleanup_due_ms=0;
	lv_anim_delete(state,shell_anim_recents_scrim);
	desktop_shell_mobile_history_clear(&state->mobile_history);
	state->mobile_navigation=(desktop_shell_mobile_navigation){0};
	desktop_shell_mobile_mru_clear(&state->mobile_mru);
	state->mobile_app_recovery_pending=false;
	state->gesture_chrome_revealed=false;
	state->gesture_chrome_revealed_until_ms=0;
	state->gesture_chrome_revealed_edge=0;
	bool from_app=state->mobile_view==SHELL_MOBILE_APP;
	if(!from_app&&state->ime.visible&&state->ime.window)shell_ime_hide(&state->ime);
	if(from_app&&defer_present){
		if(state->ime.visible&&state->ime.window)shell_ime_hide(&state->ime);
		(void)gui_wm_client_ime_hide(state->wm_path,0);
	}
	state->mobile_view=SHELL_MOBILE_HOME;
	state->mobile_app_bars_due_ms=0;
	state->mobile_home_enter_anim=false;
	state->active_task=SIZE_MAX;
	state->active_window_id=0;
	state->active_window_birth=0;
	state->active_title[0]=0;
	/* An open window left before it was seen: there is nothing more to wait for. */
	if(state->launch_window_id)state->launch_window_id=0,state->launch_waiting=false;
	shell_close_shade_immediate(state);
	shell_hide_launch_overlay(state);
	if(from_app&&state->mobile_home_layer&&
		(!lv_obj_has_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN)||
		 (state->mobile_home_snapshot_img&&
		  !lv_obj_has_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN)))&&
		!state->mobile_task_grid&&!state->mobile_task_empty&&
		!state->search_query_length){
		shell_refresh_mobile_nav_opts(state, false);
		shell_refresh_status_bar(state);
	}else{
		shell_refresh_mobile_workspace(state);
	}
	if(from_app&&shell_motion_enabled(state))
		state->wm_transition_quiet_until_ms = shell_now_ms() + 260U;
	if(defer_present){
		state->accessibility_dirty=true;
		state->accessibility_due_ms=shell_now_ms()+180U;
	}else{
		(void)shell_present_blit(state->window);
		(void)gui_wm_client_show_desktop(state->wm_path);
		if(from_app){
			if(state->ime.visible&&state->ime.window)shell_ime_hide(&state->ime);
			(void)gui_wm_client_ime_hide(state->wm_path,0);
		}
	}
}

static void shell_go_home_immediate(shell_state*state){
	shell_go_home_apply(state,false);
}

static void shell_anim_tasks_exit_done(lv_anim_t*anim){
	shell_state*state=anim?anim->var:NULL;
	if(!state||!state->mobile_tasks_exiting)return;
	state->mobile_tasks_exit_done=true;
}

static void shell_go_home(shell_state*state){
	if(!state)return;
	if(state->mobile_view==SHELL_MOBILE_HOME){
		if(state->shade_open){
			shell_set_shade_open(state,false);
			(void)shell_present_blit(state->window);
		}
		if(state->launcher_page>0){
			state->home_page_anim_dir=-1;
			shell_launcher_set_page(state,0);
		}
		return;
	}
	if(state->mobile_view==SHELL_MOBILE_TASKS){
		if(state->mobile_tasks_exiting)return;
		shell_task_menu_close(state);
		if(state->window&&shell_motion_enabled(state)&&
			(state->mobile_task_content||state->mobile_task_empty)){
			lv_obj_t*target=state->mobile_task_content?:state->mobile_task_empty;
			int32_t slide_y=state->mobile_task_content?
				(int32_t)shell_prefs_scale(140U,state->prefs.dpi):
				(int32_t)shell_prefs_scale(88U,state->prefs.dpi);
			int32_t cur_y=lv_obj_get_style_translate_y(target,0);
			int32_t scrim_opa=state->wallpaper_object?
				lv_obj_get_style_image_recolor_opa(state->wallpaper_object,0):
				(state->mobile_workspace?
				lv_obj_get_style_bg_opa(state->mobile_workspace,0):LV_OPA_50);
			lv_anim_t scrim_anim;
			state->mobile_tasks_exiting=true;
			state->recents_origin_window_id=0;
			state->recents_origin_window_birth=0;
			shell_close_shade_immediate(state);
			shell_start_animation(state,target,shell_anim_translate_y,cur_y,slide_y,155U);
			if(!state->mobile_task_content){
				int32_t cur_opa=lv_obj_get_style_opa(target,0);
				shell_start_animation(state,target,shell_anim_opa,cur_opa,LV_OPA_TRANSP,140U);
			}
			lv_anim_delete(state,shell_anim_recents_scrim);
			lv_anim_init(&scrim_anim);
			lv_anim_set_var(&scrim_anim,state);
			lv_anim_set_exec_cb(&scrim_anim,shell_anim_recents_scrim);
			lv_anim_set_values(&scrim_anim,scrim_opa,LV_OPA_TRANSP);
			lv_anim_set_duration(&scrim_anim,155U);
			lv_anim_set_path_cb(&scrim_anim,shell_anim_path_quad_out);
			lv_anim_set_completed_cb(&scrim_anim,shell_anim_tasks_exit_done);
			lv_anim_start(&scrim_anim);
			return;
		}
	}
	shell_go_home_immediate(state);
}

/*
 * Whether the application in front has left it: gone to the background or
 * quit. One just started is known once its process shows a window; until
 * then nothing has left.
 */
static bool shell_mobile_app_gone(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint32_t fallback_id=0;
	uint64_t fallback_birth=0;
	bool shown=false;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return false;
	for(size_t index=0;index<count;index++){
		const struct wm_window_info*window=&windows[index];
		if(!(window->flags&WINDOW_STATE_VISIBLE))continue;
		if(!state->active_window_id){
			if(window->flags&WINDOW_STATE_FOCUSED){
				state->active_window_id=window->id;
				state->active_window_birth=window->birth;
			}else if(!fallback_id){
				fallback_id=window->id;
				fallback_birth=window->birth;
			}
		}
		if(window->id==state->active_window_id&&window->birth==state->active_window_birth)shown=true;
	}
	if(!state->active_window_id&&fallback_id){
		state->active_window_id=fallback_id;
		state->active_window_birth=fallback_birth;
		shown=true;
	}
	free(windows);
	if(shown){
		state->app_activate_grace_until_ms=0;
		return false;
	}
	if(state->active_window_id){
		if(state->app_activate_grace_until_ms&&
			shell_now_ms()<state->app_activate_grace_until_ms)
			return false;
		state->app_activate_grace_until_ms=0;
		state->active_window_id=0;
		state->active_window_birth=0;
		state->active_title[0]=0;
		return true;
	}
	return false;
}

static void shell_flush_recents_cleanup(shell_state*state){
	if(!state||!state->recents_cleanup_due_ms)return;
	state->recents_cleanup_due_ms=0;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_APP&&
		(state->mobile_task_grid||state->mobile_task_empty)){
		shell_refresh_mobile_workspace(state);
		(void)shell_present_blit(state->window);
	}
}

static int shell_go_app(shell_state*state,uint32_t window_id,uint64_t birth,const char*title){
	bool from_recents=state->mobile_view==SHELL_MOBILE_TASKS&&
		(state->mobile_task_grid||state->mobile_task_empty);
	bool from_home=state->mobile_view==SHELL_MOBILE_HOME&&
		!state->launch_overlay&&!state->mobile_task_grid&&!state->mobile_task_empty;
	/* Always return to Home when an application exits, never back to Recents. */
	desktop_shell_mobile_history_clear(&state->mobile_history);
	if(desktop_shell_mobile_history_push(&state->mobile_history,(uint32_t)SHELL_MOBILE_HOME)<0)
		return -1;
	state->mobile_view=SHELL_MOBILE_APP;
	/* Until its window is seen to be gone, also on the way back home: the bars change once. */
	state->mobile_foreground_app=true;
	state->mobile_tasks_exiting=false;
	state->mobile_tasks_from_app=false;
	state->recents_origin_window_id=0;
	state->recents_origin_window_birth=0;
	state->app_activate_grace_until_ms=window_id?shell_now_ms()+350U:0;
	state->gesture_chrome_revealed=false;
	state->gesture_chrome_revealed_until_ms=0;
	state->gesture_chrome_revealed_edge=0;
	state->mobile_app_recovery_pending=false;
	state->active_window_id=window_id;
	state->active_window_birth=birth;
	state->active_title[0]=0;
	if(title){
		strncpy(state->active_title,title,sizeof(state->active_title)-1);
		state->active_title[sizeof(state->active_title)-1]=0;
	}
	if(state->watch_mode&&window_id&&gui_wm_client_activate(
		state->wm_path,window_id,birth
	)<0)return -1;
	bool had_shade = state->shade_open;
	shell_close_shade_immediate(state);
	/* Keep Recents painted behind the zoom; Home restores when leaving the app. */
	if (from_recents && window_id && state->window && shell_motion_enabled(state)) {
		state->recents_cleanup_due_ms = 0;
		state->mobile_app_bars_due_ms = 0;
		if (had_shade)
			(void)shell_present_blit(state->window);
		return 0;
	}
	/* Paint solid status/nav bars once before zoom so shell stays quiet during transition. */
	if(from_home&&window_id&&!state->launch_waiting&&state->window&&shell_motion_enabled(state)){
		state->recents_cleanup_due_ms=0;
		state->mobile_app_bars_due_ms = 0;
		shell_refresh_mobile_nav_opts(state, false);
		(void)shell_present_blit(state->window);
		state->wm_transition_quiet_until_ms = shell_now_ms() + 260U;
		return 0;
	}
	/* Paint solid bars before the launch overlay so they never race the zoom. */
	if (from_home && state->launch_waiting &&
	    state->window && shell_motion_enabled(state)) {
		state->recents_cleanup_due_ms = 0;
		state->mobile_app_bars_due_ms = 0;
		state->mobile_tasks_signature_valid = false;
		shell_refresh_mobile_nav_opts(state, false);
		shell_show_launch_overlay(state);
		return 0;
	}
	state->recents_cleanup_due_ms=0;
	state->mobile_app_bars_due_ms=0;
	shell_refresh_mobile_workspace(state);
	if ((!window_id || had_shade) && !lv_anim_count_running() && state->window)
		(void)shell_present_blit(state->window);
	return 0;
}

/* An open window of program's application, found by the title it opens with. */
static bool shell_open_app_window(const char*program,struct wm_window_info*window){
	struct wm_window_info*windows=NULL;
	const desktop_shell_launcher_app*app=NULL;
	bool found=false;
	size_t count=0;
	uint32_t desktop=shell_active_desktop_id(&shell_main);
	for(size_t index=0;index<shell_main.apps.count&&!app;index++)
		if(!strcmp(shell_main.apps.items[index].program,program))app=&shell_main.apps.items[index];
	if(!app||shell_list_windows(shell_main.wm_path,&windows,&count)<0)return false;
	for(size_t index=0;index<count&&!found;index++){
		const char*window_title=windows[index].title;
		bool identity_match=app->id&&app->id[0]&&windows[index].application[0]&&
			!strcmp(app->id,windows[index].application);
		bool title_match=(!app->name||!strcmp(window_title,app->name))||
			!strcmp(window_title,desktop_shell_launcher_app_title(app));
		if(windows[index].desktop_id!=desktop||
			(app->id&&app->id[0]&&windows[index].application[0]?
				!identity_match:!title_match))continue;
		*window=windows[index];
		found=true;
	}
	free(windows);
	return found;
}

static void shell_send_launch_origin(shell_state*state,bool card){
	if(state->launch_origin_valid)
		(void)gui_wm_client_set_launch_origin(
			state->wm_path,state->launch_origin_x,state->launch_origin_y,
			state->launch_origin_w,state->launch_origin_h,card
		);
}

/*
 * Notes the launch and, on a phone, answers it on the screen: starting the
 * program takes a while, and so does the window's first frame. An open window
 * given is one that has to draw anew.
 */
static void shell_begin_launch(
	shell_state*state,const char*program,const desktop_shell_launcher_app*app,
	const struct wm_window_info*window
){
	state->launch_pid=0;
	strncpy(state->launch_program,program,sizeof(state->launch_program)-1U);
	state->launch_program[sizeof(state->launch_program)-1U]=0;
	state->launch_application[0]=0;
	if(app&&app->id){
		strncpy(state->launch_application,app->id,sizeof(state->launch_application)-1U);
		state->launch_application[sizeof(state->launch_application)-1U]=0;
	}
	state->launch_window_id=window?window->id:0;
	state->launch_window_birth=window?window->birth:0;
	state->launch_wait_frame=window?window->frame:0;
	state->launch_started_ms=shell_now_ms();
	state->launch_card_shown=false;
	state->launch_waiting=state->ui_mode==SHELL_MODE_MOBILE;
	state->launch_measure_logged=false;
	if(!state->launch_waiting)return;
	if(app&&shell_go_app(
		state,state->launch_window_id,state->launch_window_birth,
		window&&window->title[0]?window->title:desktop_shell_launcher_app_title(app)
	)<0)fprintf(stderr,"desktop-shell: mobile history: %s\n",strerror(errno));
	(void)shell_present_blit(state->window);
	shell_send_launch_origin(state,true);
	state->launch_origin_valid=false;
	/* The search that found it is done with the keyboard; an app that types asks again. */
	if(!window)(void)gui_wm_client_ime_hide(state->wm_path,0);
}

static void shell_launch_failed(shell_state*state){
	int saved=errno;
	shell_abort_launch(state,"could not be started");
	state->launch_pid=0;
	state->launch_application[0]=0;
	errno=saved;
}

/* Whether program's open window came to the front, so that nothing has to be started. */
static bool shell_bring_back(const char*program){
	struct wm_window_info window;
	const desktop_shell_launcher_app*app=NULL;
	bool card;
	if(!shell_open_app_window(program,&window))return false;
	card=shell_main.ui_mode==SHELL_MODE_MOBILE&&!shell_main.watch_mode&&
		shell_main.mobile_view==SHELL_MOBILE_HOME&&shell_motion_enabled(&shell_main)&&
		shell_main.launch_origin_valid&&(window.flags&WM_WINDOW_FLAG_STOPPED);
	if(!card){
		shell_send_launch_origin(&shell_main,false);
		shell_main.launch_origin_valid=false;
		if(shell_activate_task_id(window.id,window.birth,window.title)==0)return true;
	}else{
		for(size_t index=0;index<shell_main.apps.count&&!app;index++)
			if(!strcmp(shell_main.apps.items[index].program,program))app=&shell_main.apps.items[index];
		shell_begin_launch(&shell_main,program,app,&window);
		if(gui_wm_client_activate(shell_main.wm_path,window.id,window.birth)==0){
			(void)desktop_shell_mobile_mru_note(&shell_main.mobile_mru,window.id,window.birth);
			return true;
		}
		shell_main.active_window_id=0;
		shell_main.active_window_birth=0;
		shell_launch_failed(&shell_main);
	}
	fprintf(stderr,"desktop-shell: bring back %s: %s\n",program,strerror(errno));
	return false;
}

bool desktop_shell_launch_window_matches(
	const char*application,pid_t owner_pid,
	const char*launch_application,pid_t launch_pid
){
	if(launch_application&&launch_application[0]&&application&&application[0])
		return !strcmp(application,launch_application);
	return launch_pid>0&&owner_pid==launch_pid;
}

bool desktop_shell_launch_wait_expired(
	uint64_t now,uint64_t started,bool launch_waiting
){
	return launch_waiting&&now>=started&&
		now-started>=SHELL_TASKBAR_PENDING_TIMEOUT_MS;
}

bool desktop_shell_launch_timeout_should_abort(
	bool launch_waiting,bool window_present
){
	return launch_waiting&&!window_present;
}

static int shell_drop_app_privileges(uint64_t granted,uint32_t groups){
	return desktop_shell_app_principal(granted,groups);
}

static int shell_esysmgr_scope_call_bus(int bus,
	const char*method,uint64_t scope,pid_t pid,uint64_t*created
){
	ipcbus_writer writer;
	ipcbus_result result={0};
	ipcbus_view value;
	const char*unit;
	char display[16];
	int64_t parsed;
	int saved,status;
	if(!method||(!scope&&!pid&&strcmp(method,"CreateScope"))||
		(created&&scope)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(!strcmp(method,"CreateScope")){
		ipcbus_write_key(&writer,"user");
		ipcbus_write_int(&writer,WINDOW_SESSION_APP_UID);
		ipcbus_write_key(&writer,"leader");
		ipcbus_write_int(&writer,0);
		/* Only the session's shell has a place for applications on a display. */
		if((unit=getenv("ESYSMGR_UNIT"))&&!strcmp(unit,"desktop-session")){
			snprintf(display,sizeof(display),"%u",shell_main.output);
			ipcbus_write_key(&writer,"display");
			ipcbus_write_string(&writer,display);
		}
	}else if(!strcmp(method,"Join")){
		ipcbus_write_key(&writer,"scope");
		ipcbus_write_int(&writer,(int64_t)scope);
		ipcbus_write_key(&writer,"pid");
		ipcbus_write_int(&writer,pid);
	}else if(!strcmp(method,"Remove")){
		ipcbus_write_key(&writer,"scope");
		ipcbus_write_int(&writer,(int64_t)scope);
	}else if(!strcmp(method,"Signal")){
		if(pid<=0||pid>64){
			ipcbus_writer_fini(&writer);
			errno=EINVAL;
			return -1;
		}
		ipcbus_write_key(&writer,"scope");
		ipcbus_write_int(&writer,(int64_t)scope);
		ipcbus_write_key(&writer,"signal");
		ipcbus_write_int(&writer,pid);
	}else{
		ipcbus_writer_fini(&writer);
		errno=EINVAL;
		return -1;
	}
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(
		bus,SHELL_ESYSMGR_SESSIONS,method,&writer,&result
	);
	saved=errno;
	ipcbus_writer_fini(&writer);
	if(status<0){errno=saved;return -1;}
	if(result.status<0){
		saved=(int)-result.status;
		ipcbus_result_release(bus,&result);
		errno=saved;
		return -1;
	}
	if(created){
		value=ipcbus_view_get(result.value,"scope");
		if(!ipcbus_view_int(value,&parsed)||parsed<=0){
			ipcbus_result_release(bus,&result);
			errno=EPROTO;
			return -1;
		}
		*created=(uint64_t)parsed;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}

static int shell_esysmgr_scope_call(
	const char*method,uint64_t scope,pid_t pid,uint64_t*created
){
	int bus=gui_bus();
	if(bus<0)return -1;
	return shell_esysmgr_scope_call_bus(bus,method,scope,pid,created);
}

static int shell_esysmgr_scope_join_child(uint64_t scope,pid_t pid){
	int bus,saved,status;
	if((bus=ipcbus_create())<0)return -1;
	status=shell_esysmgr_scope_call_bus(bus,"Join",scope,pid,NULL);
	saved=errno;
	ipcbus_destroy(bus);
	errno=saved;
	return status;
}

static int shell_app_scope_add(shell_state*state,pid_t pid,uint64_t scope){
	if(!state||pid<0||!scope){errno=EINVAL;return -1;}
	if(state->app_scope_count>=state->app_scope_capacity){errno=EOVERFLOW;return -1;}
	state->app_scopes[state->app_scope_count++]=(typeof(state->app_scopes[0])){
		.pid=pid,.scope=scope,
	};
	return 0;
}

static int shell_app_scope_reserve(shell_state*state){
	typeof(state->app_scopes)grown;
	size_t capacity;
	if(!state){errno=EINVAL;return -1;}
	if(state->app_scope_count<state->app_scope_capacity)return 0;
	capacity=state->app_scope_capacity?:8U;
	if(capacity>SIZE_MAX/2U)capacity=SIZE_MAX/sizeof(*state->app_scopes);
	else capacity*=2U;
	if(capacity<state->app_scope_count+1U||capacity>SIZE_MAX/sizeof(*state->app_scopes)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(grown=realloc(state->app_scopes,capacity*sizeof(*state->app_scopes))))return -1;
	state->app_scopes=grown,state->app_scope_capacity=capacity;
	return 0;
}

static void shell_app_scope_kill_scope(uint64_t scope){
	(void)shell_esysmgr_scope_call("Signal",scope,SIGTERM,NULL);
	(void)usleep(SHELL_APP_SCOPE_GRACE_MS*1000U);
	(void)shell_esysmgr_scope_call("Signal",scope,SIGKILL,NULL);
}

static bool shell_app_scope_leader_exited(pid_t pid){
	siginfo_t info={0};
	if(waitid(P_PID,pid,&info,WEXITED|WNOHANG|WNOWAIT)==0)
		return info.si_pid==pid;
	return errno==ECHILD;
}

static void shell_app_scope_kill_descendants(shell_state*state,size_t index){
	if(!state||index>=state->app_scope_count)return;
	shell_app_scope_kill_scope(state->app_scopes[index].scope);
}

static void shell_app_scope_dispose(uint64_t scope){
	for(unsigned attempt=0;attempt<SHELL_APP_SCOPE_CREATE_RETRIES;attempt++){
		shell_app_scope_kill_scope(scope);
		if(shell_esysmgr_scope_call("Remove",scope,0,NULL)==0||errno==ENOENT)return;
		(void)usleep(SHELL_APP_SCOPE_RETRY_MS*1000U);
	}
}

static bool shell_app_scope_remove_at(shell_state*state,size_t index){
	int saved;
	if(!state||index>=state->app_scope_count)return true;
	if(shell_esysmgr_scope_call("Remove",state->app_scopes[index].scope,0,NULL)==0||
		errno==ENOENT){
		state->app_scopes[index]=state->app_scopes[--state->app_scope_count];
		if(!state->app_scope_count)state->app_scope_retry_after_ms=0;
		return true;
	}
	saved=errno;
	state->app_scope_retry_after_ms=shell_now_ms()+SHELL_APP_SCOPE_RETRY_MS;
	errno=saved;
	return false;
}

static int shell_app_scope_set_pid(shell_state*state,uint64_t scope,pid_t pid){
	if(!state||scope==0||pid<=0){errno=EINVAL;return -1;}
	for(size_t index=0;index<state->app_scope_count;index++)
		if(state->app_scopes[index].scope==scope){
			state->app_scopes[index].pid=pid;
			return 0;
		}
	errno=ENOENT;
	return -1;
}

static void shell_app_scope_abort(shell_state*state,uint64_t scope){
	if(!state||!scope)return;
	for(size_t index=0;index<state->app_scope_count;index++)
		if(state->app_scopes[index].scope==scope){
			shell_app_scope_dispose(scope);
			(void)shell_app_scope_remove_at(state,index);
			return;
		}
}

static void shell_app_scope_remove(shell_state*state,pid_t pid){
	if(!state||pid<=0)return;
	for(size_t index=0;index<state->app_scope_count;index++){
		if(state->app_scopes[index].pid!=pid)continue;
		/* Keep a busy scope until its descendants have left the cgroup. */
		state->app_scopes[index].pid=0;
		shell_app_scope_kill_descendants(state,index);
		(void)shell_app_scope_remove_at(state,index);
		return;
	}
}

static int shell_app_scope_join_ready(int fd){
	struct pollfd ready={.fd=fd,.events=POLLIN};
	char status;
	ssize_t length;
	int result;
	do result=poll(&ready,1,SHELL_APP_SCOPE_JOIN_TIMEOUT_MS);
	while(result<0&&errno==EINTR);
	if(result<=0){
		if(!result)errno=ETIMEDOUT;
		return -1;
	}
	do length=read(fd,&status,1);
	while(length<0&&errno==EINTR);
	if(length!=1||status!='r'){
		if(length>=0)errno=EPROTO;
		return -1;
	}
	return 0;
}

static void shell_app_scopes_retry(shell_state*state,bool force){
	uint64_t now;
	if(!state||!state->app_scope_count)return;
	now=shell_now_ms();
	if(!force&&state->app_scope_retry_after_ms&&
		now<state->app_scope_retry_after_ms)return;
	state->app_scope_retry_after_ms=0;
	for(size_t index=0;index<state->app_scope_count;)
		if(state->app_scopes[index].pid&&
			shell_app_scope_leader_exited(state->app_scopes[index].pid))
			state->app_scopes[index].pid=0;
		else if(state->app_scopes[index].pid)index++;
		else{
			shell_app_scope_kill_descendants(state,index);
			if(!shell_app_scope_remove_at(state,index))index++;
		}
}

static void shell_app_scopes_remove_all(shell_state*state){
	if(!state)return;
	while(state->app_scope_count){
		shell_app_scope_dispose(
			state->app_scopes[state->app_scope_count-1U].scope
		);
		state->app_scope_count--;
	}
	free(state->app_scopes);
	state->app_scopes=NULL,state->app_scope_capacity=0;
}

static int shell_app_scope_create(shell_state*state,uint64_t*created){
	uint64_t scope=0;
	int saved;
	if(!state||!created){errno=EINVAL;return -1;}
	shell_app_scopes_retry(state,true);
	if(shell_app_scope_reserve(state)<0)return -1;
	for(unsigned attempt=0;attempt<SHELL_APP_SCOPE_CREATE_RETRIES;attempt++){
		shell_app_scopes_retry(state,true);
		if(shell_esysmgr_scope_call("CreateScope",0,0,&scope)==0)break;
		if(errno!=ENOSPC||attempt+1U==SHELL_APP_SCOPE_CREATE_RETRIES)return -1;
		(void)usleep(SHELL_APP_SCOPE_RETRY_MS*1000U);
	}
	if(shell_app_scope_add(state,0,scope)<0){
		saved=errno;
		shell_app_scope_dispose(scope);
		errno=saved;
		return -1;
	}
	*created=scope;
	return 0;
}

static int shell_start_emulated_input(void){
	ipcbus_value *args=ipcbus_value_map();
	ipcbus_result result={0};
	int bus=ipcbus_create(),status;
	if(bus<0)return -errno;
	if(!args){
		ipcbus_destroy(bus);
		return -ENOMEM;
	}
	if(ipcbus_value_set(args,"name",ipcbus_value_string(SHELL_EMULATED_INPUT_UNIT))<0){
		ipcbus_value_free(args);
		ipcbus_destroy(bus);
		return -ENOMEM;
	}
	status=ipcbus_call_method(bus,"/system/esysmgr","Start",args,&result);
	if(status<0)status=-errno;
	else if(result.status<0)status=result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)status=result.status?result.status:EIO;
	else status=0;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	ipcbus_destroy(bus);
	return status;
}

static bool shell_is_emulated_input(const char*program){
	return !strcmp(program,"/kifs/bin/emulated-input")||
		!strcmp(program,"/bin/emulated-input")||
		!strcmp(program,"/usr/bin/emulated-input");
}

static void shell_start_app_mode(const char*program,bool fullscreen){
	pid_t child;
	uint64_t scope=0;
	int ready[2];
	bool app_e2e=false;
	const desktop_shell_launcher_app*app=NULL;
	int status;
	#if defined(AUXILIARYOS_APP_E2E_TEST)
	app_e2e=shell_main.app_e2e;
	#endif
	if(shell_kiosk_set(&shell_main)&&!shell_main.kiosk_starting)return;
	if(!program||(!shell_main.wm_attached
#if defined(AUXILIARYOS_APP_E2E_TEST)
		&&!shell_main.app_e2e
#endif
	))return;
	for(size_t index=0;index<shell_main.apps.count;index++)
		if(desktop_shell_program_is(shell_main.apps.items[index].program,program)){
			app=&shell_main.apps.items[index];
			break;
	}
	/* A phone keeps one of each: an application already open comes back to the front. */
	if(!fullscreen&&shell_main.ui_mode==SHELL_MODE_MOBILE&&shell_bring_back(program))return;
	if(shell_is_emulated_input(program)
#if defined(AUXILIARYOS_APP_E2E_TEST)
		&&!shell_main.app_e2e
#endif
	){
		if((status=shell_start_emulated_input())<0){
			errno=-status;
			fprintf(stderr,"desktop-shell: start %s: %s\n",SHELL_EMULATED_INPUT_UNIT,
				strerror(errno));
			return;
		}
		fprintf(stdout,"desktop-shell: start unit %s\n",SHELL_EMULATED_INPUT_UNIT);
		if(shell_main.ui_mode==SHELL_MODE_MOBILE){
			for(size_t index=0;index<shell_main.apps.count;index++)
				if(!strcmp(shell_main.apps.items[index].program,program)){
					app=&shell_main.apps.items[index];
					break;
				}
			if(shell_go_app(&shell_main,0,0,app?desktop_shell_launcher_app_title(app):
			   "Emulated Input")<0)fprintf(stderr,"desktop-shell: mobile history: %s\n",
				strerror(errno));
		}
		shell_chrome_dirty=true;
		return;
	}
	if(!app_e2e)shell_begin_launch(&shell_main,program,app,NULL);
	if(!app_e2e&&shell_app_scope_create(&shell_main,&scope)<0){
		fprintf(stderr,"desktop-shell: app scope %s: %s\n",program,strerror(errno));
		shell_launch_failed(&shell_main);
		return;
	}
	if(!app_e2e&&pipe2(ready,O_CLOEXEC)<0){
		int saved=errno;
		shell_app_scope_abort(&shell_main,scope);
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(saved));
		errno=saved;
		shell_launch_failed(&shell_main);
		return;
	}
	child=fork();
	if(child<0){
		int saved=errno;
		close(ready[0]);
		close(ready[1]);
		shell_app_scope_abort(&shell_main,scope);
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(saved));
		errno=saved;
		if(!app_e2e)shell_launch_failed(&shell_main);
		return;
	}
	if(child==0){
		char output[16];
		const char*application=NULL;
		uint64_t granted=0;
		uint32_t groups=0;
		int length;
		char*arguments[]={
			(char*)program,"--display",output,fullscreen?"--fullscreen":NULL,NULL,NULL,
		};
		if(!app_e2e){
			close(ready[0]);
			if(shell_esysmgr_scope_join_child(scope,getpid())<0){
				(void)write(ready[1],"e",1);
				_exit(127);
			}
			if(write(ready[1],"r",1)!=1)_exit(127);
			close(ready[1]);
		}
		if(setpgid(0,0)<0)_exit(127);
		length=snprintf(output,sizeof(output),"%u",shell_main.output);
		if(length<0||(size_t)length>=sizeof(output))_exit(127);
		for(size_t index=0;index<shell_main.apps.count;index++)
			if(desktop_shell_program_is(shell_main.apps.items[index].program,program)){
				application=shell_main.apps.items[index].id;
				granted=shell_main.apps.items[index].capabilities;
				groups=shell_main.apps.items[index].groups;
				break;
			}
		if(application&&setenv("AUXILIARYOS_APPLICATION_ID",application,1)<0)_exit(127);
#if defined(AUXILIARYOS_APP_E2E_TEST)
		if(shell_main.app_e2e&&(!application||
			setenv("AUXILIARYOS_APP_E2E","1",1)<0))_exit(126);
#endif
		if(shell_drop_app_privileges(granted,groups)<0){
			fprintf(stderr,"desktop-shell: app principal: %s\n",strerror(errno));
			_exit(126);
		}
		if(!strncmp(program,"/bin/pkgd pkg ",14)){
			char*line=strdup(program),*word,*save,*args[8];
			size_t count=0;
			if(!line)_exit(127);
			for(word=strtok_r(line," \t",&save);word&&count<7;
				word=strtok_r(NULL," \t",&save))args[count++]=word;
			args[count]=NULL;
			if(count)execv(args[0],args);
			free(line);
			_exit(127);
		}
		if(!fullscreen&&desktop_shell_program_is(program,"/bin/settings")){
			arguments[3]="--socket";
			arguments[4]=(char*)shell_main.wm_path;
		}
		execv(program,arguments);
		_exit(127);
	}
	#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(app_e2e){
		shell_main.app_e2e_child=child;
		return;
	}
	#endif
	close(ready[1]);
	if(shell_app_scope_join_ready(ready[0])<0){
		int saved=errno;
		close(ready[0]);
		(void)kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
		shell_app_scope_abort(&shell_main,scope);
		fprintf(stderr,"desktop-shell: app scope %s: %s\n",program,strerror(saved));
		errno=saved;
		shell_launch_failed(&shell_main);
		return;
	}
	close(ready[0]);
	if(shell_app_scope_set_pid(&shell_main,scope,child)<0){
		int saved=errno;
		(void)kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
		shell_app_scope_abort(&shell_main,scope);
		fprintf(stderr,"desktop-shell: app scope %s: %s\n",program,strerror(saved));
		errno=saved;
		shell_launch_failed(&shell_main);
		return;
	}
	while(setpgid(child,child)<0){
		if(errno==EINTR)continue;
		if(errno==EACCES||errno==ESRCH)break;
		(void)kill(child,SIGKILL);
		break;
	}
	fprintf(stdout,"desktop-shell: launch %s pid %d\n",program,(int)child);
	shell_main.launch_pid=child;
	desktop_shell_taskbar_launch_add(
		&shell_main.taskbar_launches,program,child,
		shell_now_ms()+SHELL_TASKBAR_PENDING_TIMEOUT_MS
	);
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE&&
		(shell_main.launcher_open||(shell_launcher_want_valid&&shell_launcher_want))){
		shell_launcher_want=false;
		shell_launcher_want_valid=true;
	}
	shell_chrome_dirty=true;
}

/* A package runs as the user pkgd keeps for it. */
static bool shell_app_is_package(const desktop_shell_launcher_app*app){
	return app&&!strncmp(app->program,"/bin/pkgd pkg ",14);
}

static void shell_start_app(const char*program){
	char display[16];
	const desktop_shell_launcher_app*app=NULL;
	int length;
	if(!program)return;
	if(shell_kiosk_set(&shell_main)&&!shell_main.kiosk_starting){
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(EPERM));
		return;
	}
	for(size_t index=0;index<shell_main.apps.count;index++)
		if(desktop_shell_program_is(shell_main.apps.items[index].program,program)){
			app=&shell_main.apps.items[index];break;
		}
	/* A root shell starts the image's own applications, with what their entries ask for. */
	if(!geteuid()&&!shell_app_is_package(app)){
		shell_start_app_mode(program,false);
		return;
	}
	if(shell_main.ui_mode==SHELL_MODE_MOBILE&&shell_bring_back(program))return;
	if(!app||!app->id||!gui_app_registry_id_valid(app->id)){
		errno=EACCES;
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(errno));
		return;
	}
	shell_begin_launch(&shell_main,program,app,NULL);
	length=snprintf(display,sizeof(display),"%u",shell_main.output);
	if(length<0||(size_t)length>=sizeof(display)||
		gui_session_launch_app(display,app->id)<0){
		fprintf(stderr,"desktop-shell: launch %s: %s\n",program,strerror(errno));
		shell_launch_failed(&shell_main);
		return;
	}
	fprintf(stdout,"desktop-shell: launch %s through desktop-session\n",program);
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE&&
		(shell_main.launcher_open||(shell_launcher_want_valid&&shell_launcher_want))){
		shell_launcher_want=false;
		shell_launcher_want_valid=true;
	}
	shell_chrome_dirty=true;
}

static bool shell_kiosk_set(const shell_state*state){
	return state->kiosk_program[0]!=0;
}

/* No key or accessibility command does anything on the desktop then, whichever way it came. */
static bool shell_restricted(const shell_state*state){
	return state->locked||shell_kiosk_set(state);
}

/* Nothing of the desktop is seen or touched below this, also before and after the program. */
static int shell_kiosk_cover(shell_state*state){
	lv_display_t*display=aux_lv_window_display(state->window);
	lv_obj_t*cover=display?lv_obj_create(lv_display_get_layer_top(display)):NULL;
	if(!cover){errno=ENOMEM;return -1;}
	lv_obj_remove_style_all(cover);
	lv_obj_set_size(cover,LV_PCT(100),LV_PCT(100));
	lv_obj_set_style_bg_color(cover,lv_color_black(),0);
	lv_obj_set_style_bg_opa(cover,LV_OPA_COVER,0);
	lv_obj_remove_flag(cover,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(cover,LV_OBJ_FLAG_CLICKABLE);
	if(!(state->kiosk_label=lv_label_create(cover))){errno=ENOMEM;return -1;}
	lv_obj_set_style_text_color(state->kiosk_label,lv_color_white(),0);
	lv_label_set_text(state->kiosk_label,"");
	lv_obj_center(state->kiosk_label);
	return 0;
}

static int shell_kiosk_status(const shell_state*state,gui_wm_kiosk_status*status){
#ifdef CONFIG_FULL_SELFTEST
	if(shell_kiosk_status_test)return shell_kiosk_status_test(status);
#endif
	return gui_wm_client_kiosk_status(state->wm_path,status);
}

static int shell_kiosk_arm(const shell_state*state){
#ifdef CONFIG_FULL_SELFTEST
	if(shell_kiosk_arm_test)return shell_kiosk_arm_test();
#endif
	return gui_wm_client_arm_kiosk(state->wm_path);
}

/* The program is gone or did not start: the cover stays, and it is started again. */
static void shell_kiosk_ended(shell_state*state,uint64_t now,const char*reason){
	fprintf(stderr,"desktop-shell: kiosk %s: %s\n",state->kiosk_program,reason);
	/*
	 * Covered again, not left: the desktop must not show while the program is away.
	 * A kiosk which an administrator has left meanwhile stays left, and one which
	 * cannot be covered now is covered before the program is started again.
	 */
	gui_wm_kiosk_status kiosk;
	if(state->kiosk_window_id&&!shell_kiosk_status(state,&kiosk)&&kiosk.active)
		(void)shell_kiosk_arm(state);
	state->kiosk_window_id=0;
	state->kiosk_window_birth=0;
	state->kiosk_window_due_ms=0;
	state->kiosk_pid=state->kiosk_child=0;
	state->kiosk_application[0]=0;
	state->kiosk_started=false;
	state->kiosk_pending=true;
	desktop_shell_backoff_failed(&state->kiosk_backoff,now);
	if(!state->kiosk_label)return;
	lv_label_set_text_fmt(state->kiosk_label,"%s: %s",state->kiosk_program,reason);
	(void)aux_lv_window_present(state->window);
}

static void shell_kiosk_protect(shell_state*state,uint64_t now){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	bool shown=false;
	if(!state->kiosk_started||shell_list_windows(state->wm_path,&windows,&count)<0)return;
	for(size_t index=0;index<count&&!shown;index++){
		if(!state->kiosk_window_id||windows[index].id!=state->kiosk_window_id)continue;
		/* An id is given out again: another window under it is not the program's. */
		if(state->kiosk_window_birth&&windows[index].birth!=state->kiosk_window_birth)continue;
		shown=true;
		state->kiosk_window_birth=windows[index].birth;
		/* Found again by these should the manager be replaced. */
		state->kiosk_pid=windows[index].owner_pid;
		strlcpy(state->kiosk_application,windows[index].application,sizeof(state->kiosk_application));
	}
	for(size_t index=0;index<count&&!shown&&!state->kiosk_window_id;index++){
		if(!desktop_shell_launch_window_matches(
			windows[index].application,windows[index].owner_pid,
			state->kiosk_application,state->kiosk_pid
		))continue;
		shown=true;
		if(gui_wm_client_enter_kiosk(state->wm_path,windows[index].id)<0){
			fprintf(stderr,"desktop-shell: kiosk window: %s\n",strerror(errno));
			desktop_shell_backoff_failed(&state->kiosk_backoff,now);
			break;
		}
		state->kiosk_window_id=windows[index].id;
		state->kiosk_window_birth=windows[index].birth;
		state->kiosk_pending=false;
		desktop_shell_backoff_reset(&state->kiosk_backoff);
	}
	free(windows);
	if(shown)state->kiosk_window_due_ms=0;
	else if(state->kiosk_window_id)shell_kiosk_ended(state,now,"its window is gone");
	/* The end of a child is told; one the session started may be long gone. */
	else if(!state->kiosk_child){
		if(!state->kiosk_window_due_ms)state->kiosk_window_due_ms=now+SHELL_KIOSK_WINDOW_MS;
		else if(now>=state->kiosk_window_due_ms)shell_kiosk_ended(state,now,"shows no window");
	}
}

/* Starts the program once there is a manager to protect it, and has its window protected. */
static void shell_poll_kiosk(shell_state*state,uint64_t now,bool windows_changed){
	gui_wm_kiosk_status status;
	if(!shell_kiosk_set(state)||!state->wm_attached)return;
	/* Only a change of the windows, as the cover of an entered kiosk is, ends having been left. */
	if(state->kiosk_left&&!windows_changed)return;
	if(state->kiosk_started&&!state->kiosk_pending&&!windows_changed)return;
	if(state->kiosk_pending&&!desktop_shell_backoff_due(&state->kiosk_backoff,now))return;
	state->kiosk_backoff.after_ms=0;
	if(state->kiosk_started){
		shell_kiosk_protect(state,now);
		return;
	}
	/* The one a shell before this started may still be up; what is left of another kiosk goes. */
	if(shell_kiosk_status(state,&status)<0){
		shell_kiosk_ended(state,now,"the screen cannot be checked");
		return;
	}
	if(status.active&&status.window_id){
		state->kiosk_covered=true,state->kiosk_left=false;
		state->kiosk_window_id=status.window_id;
		state->kiosk_window_birth=status.window_birth;
		state->kiosk_pending=false;
		state->kiosk_started=true;
		shell_kiosk_protect(state,now);
		return;
	}
	/* It was covered and this manager still runs, so somebody left the kiosk on purpose. */
	if(!status.active&&state->kiosk_covered){
		state->kiosk_left=true;
		return;
	}
	/* Nothing is started before the manager has covered the output, asked each time. */
	if(shell_kiosk_arm(state)<0){
		shell_kiosk_ended(state,now,"the screen cannot be covered");
		return;
	}
	state->kiosk_covered=true,state->kiosk_left=false;
	state->launch_pid=0;
	state->launch_application[0]=0;
#ifdef CONFIG_FULL_SELFTEST
	shell_kiosk_launches++;
#endif
	state->kiosk_starting=true;
	shell_start_app(state->kiosk_program);
	state->kiosk_starting=false;
	if(!state->launch_pid&&!state->launch_application[0]){
		shell_kiosk_ended(state,now,"cannot be started");
		return;
	}
	state->kiosk_pid=state->kiosk_child=state->launch_pid;
	strcpy(state->kiosk_application,state->launch_application);
	state->kiosk_started=true;
}

static void shell_capture_launch_origin(shell_state*state,lv_obj_t*target){
	lv_obj_t*tile;
	lv_area_t area;
	if(!state)return;
	state->launch_origin_valid=false;
	if(!target||state->ui_mode!=SHELL_MODE_MOBILE)return;
	tile=lv_obj_get_child(target,0)?:target;
	lv_obj_get_coords(tile,&area);
	if(area.x2>area.x1&&area.y2>area.y1){
		state->launch_origin_valid=true;
		state->launch_origin_x=area.x1;
		state->launch_origin_y=area.y1;
		state->launch_origin_w=(uint32_t)(area.x2-area.x1+1);
		state->launch_origin_h=(uint32_t)(area.y2-area.y1+1);
	}
}

static void shell_capture_app_origin(shell_state *state, size_t app_index)
{
	void *tag = (void *)(uintptr_t)(app_index + 1U);
	lv_obj_t *containers[2];
	uint32_t count;

	if (!state || state->ui_mode != SHELL_MODE_MOBILE)
		return;
	containers[0] = state->mobile_app_grid;
	containers[1] = state->mobile_dock;
	for (size_t c = 0; c < 2U; c++) {
		if (!containers[c])
			continue;
		count = lv_obj_get_child_count(containers[c]);
		for (uint32_t i = 0; i < count; i++) {
			lv_obj_t *child = lv_obj_get_child(containers[c], (int32_t)i);

			if (child && lv_obj_get_user_data(child) == tag) {
				shell_capture_launch_origin(state, child);
				return;
			}
		}
	}
}

static void shell_launch(lv_event_t*event){
	if(shell_main.home_drag_suppress_click){
		shell_main.home_drag_suppress_click=false;
		return;
	}
	shell_capture_launch_origin(&shell_main,lv_event_get_current_target(event));
	shell_start_app(lv_event_get_user_data(event));
}

static void shell_launch_taskbar_app(const char*program){
	if(!program||shell_bring_back(program))return;
	if(desktop_shell_taskbar_launch_pending(
		&shell_main.taskbar_launches,program,shell_now_ms()))return;
	shell_start_app(program);
}

static void shell_launch_taskbar(lv_event_t*event){
	shell_launch_taskbar_app(lv_event_get_user_data(event));
}

static int shell_panel_axis_steps(const struct window_event*event){
	if(event->input.input_type&&event->input.input_type!=EV_REL)return 0;
	return desktop_shell_axis_steps(
		&shell_main.vertical_axis_remainder,&shell_main.horizontal_axis_remainder,
		event->input.input_code,event->input.input_value
	);
}

static int shell_panel_page_tasks(int steps){
	desktop_shell_taskbar bar={0};
	struct wm_window_info*windows=NULL;
	shell_taskbar_layout layout;
	size_t count=0,page;
	if(shell_taskbar_snapshot(&shell_main,&bar,&windows,&count)<0){
		desktop_shell_taskbar_clear(&bar);
		return -1;
	}
	layout=shell_taskbar_layout_make(shell_main.width,bar.count,shell_main.task_page);
	desktop_shell_taskbar_clear(&bar);
	free(windows);
	page=desktop_shell_axis_page(shell_main.task_page,layout.page_count,steps);
	if(page==shell_main.task_page)return 0;
	shell_main.task_page=page,shell_main.task_page_follow_active=false;
	shell_chrome_dirty=true;
	return 0;
}

static void shell_panel_axis(const struct window_event*event){
	desktop_shell_tab_layout layout;
	desktop_shell_tab_hit hit;
	gui_watch_focus_action action;
	size_t page,index;
	int32_t x=(int32_t)event->input.local_x;
	int32_t y=(int32_t)event->input.local_y;
	int steps;
	if(shell_main.watch_mode&&shell_main.watch_buttons){
		if(gui_watch_focus_action_for_axis(
			shell_main.prefs.watch_input,(uint16_t)event->input.input_code,
			event->input.input_value,&action)==0&&
			action!=GUI_WATCH_FOCUS_NONE){
			aux_lv_window_inject_key(
				shell_main.window,
				action==GUI_WATCH_FOCUS_PREVIOUS?KEY_UP:KEY_DOWN,1
			);
			aux_lv_window_inject_key(
				shell_main.window,
				action==GUI_WATCH_FOCUS_PREVIOUS?KEY_UP:KEY_DOWN,0
			);
		}
		return;
	}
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
		return;
	}
	if(hit.kind==DESKTOP_SHELL_TAB_HIT_PREVIOUS||hit.kind==DESKTOP_SHELL_TAB_HIT_NEXT){
		page=desktop_shell_axis_page(shell_main.desktop_page,layout.page_count,steps);
		if(page!=shell_main.desktop_page){
			shell_main.desktop_page=page,shell_main.desktop_page_follow_active=false;
			shell_chrome_dirty=true;
		}
		return;
	}
	if(y>=6&&y<34&&x>=layout.end_x&&shell_main.width>layout.right_reserve&&
		x<(int32_t)(shell_main.width-layout.right_reserve)&&
		shell_panel_page_tasks(steps)<0)
		fprintf(stderr,"desktop-shell: scroll tasks: %s\n",strerror(errno));
}


static void shell_launcher_set_page(shell_state *state, size_t page)
{
	const desktop_shell_launcher_page *layout;
	int direction;

	if (!state)
		return;
	layout = &state->launcher_layout.page;
	if (page >= layout->page_count || page == layout->page)
		return;
	if (state->ui_mode == SHELL_MODE_MOBILE &&
	    state->mobile_view == SHELL_MOBILE_HOME &&
	    state->mobile_app_strip && state->home_page_width) {
		int32_t cur_x = lv_obj_get_style_translate_x(state->mobile_app_strip, 0);

		shell_mobile_home_animate_page(state, page, cur_x);
		if(state->accessibility_ready&&shell_publish_accessibility(state)<0){
			state->accessibility_dirty=true;
			state->accessibility_due_ms=shell_now_ms()+180U;
		}
		return;
	}
	direction=page>layout->page?1:-1;
	(void)desktop_shell_car_page_transition(
		state->car_mode,state->mobile_view==SHELL_MOBILE_HOME,
		layout->page,page,layout->page_count,layout->capacity,
		state->apps.filtered_count,&state->launcher_selection
	);
	state->launcher_page = page;
	if (state->ui_mode == SHELL_MODE_MOBILE && state->mobile_view == SHELL_MOBILE_HOME) {
		state->launcher_selection = shell_mobile_page_selection(state, page);
		shell_refresh_mobile_workspace(state);
		shell_motion_page(state,direction);
		(void)shell_present_blit(state->window);
	} else if (state->ui_mode == SHELL_MODE_DESKTOP && state->launcher_open) {
		shell_launcher_needs_refresh = true;
	}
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

static void shell_car_axis(const struct window_event*event){
	int steps;
	size_t selection,page;
	if(!event||!desktop_shell_car_input_allowed(
		shell_main.car_mode,shell_main.mobile_view==SHELL_MOBILE_HOME,
		DESKTOP_SHELL_CAR_INPUT_AXIS,false,false,false
	))return;
	if(event->input.input_type&&event->input.input_type!=EV_REL)return;
	steps=desktop_shell_axis_steps(
		&shell_main.vertical_axis_remainder,&shell_main.horizontal_axis_remainder,
		event->input.input_code,event->input.input_value
	);
	if(!steps||!shell_main.apps.filtered_count)return;
	selection=desktop_shell_axis_wrap(
		shell_main.launcher_selection,shell_main.apps.filtered_count,steps
	);
	if(selection==shell_main.launcher_selection)return;
	shell_main.launcher_selection=selection;
	if(shell_main.car_layout.capacity){
		page=selection/shell_main.car_layout.capacity;
		if(page!=shell_main.launcher_page){
			shell_main.launcher_page=page;
			shell_refresh_mobile_workspace(&shell_main);
		}else shell_refresh_car_selection(&shell_main);
	}
	(void)shell_present_blit(shell_main.window);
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

/*
 * The shell's own windows hand their keys on to the lock screen and the session
 * menu. An injected key those windows would refuse stops here instead.
 */
static bool shell_refuses_injected(const shell_state*state,const struct window_event*event){
	return (event->flags&WINDOW_EVENT_SYNTHETIC)&&
		(event->type==WINDOW_EVENT_KEYBOARD_KEY||event->type==WINDOW_EVENT_GAMEPAD)&&
		(state->locked||(state->session_menu.active&&
			state->session_menu.pending!=SHELL_SESSION_ACTION_NONE));
}

static void shell_observe_launcher_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	shell_state*state=opaque;
	(void)window;
	if(!state||!event||shell_refuses_injected(state,event))return;
	shell_note_window_activity(state,event);
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
		if(shell_handle_accessibility_event(
			state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER,event
		)<0&&errno!=EAGAIN)
			fprintf(
				stderr,"desktop-shell: launcher accessibility action: %s\n",
				strerror(errno)
			);
		return;
	}
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY){
		if(state->watch_mode&&state->watch_buttons)
			(void)shell_evdev_key(
				state,event->input.input_code,event->input.input_value
			);
		else (void)shell_handle_key(
			state,event->input.input_code,event->input.input_value
		);
	}else if(event->type==WINDOW_EVENT_GAMEPAD_RESET){
		/* Held controls are cancelled when the controller stream drops. */
		state->alt_pressed=false;
		state->ctrl_pressed=false;
		state->meta_pressed=false;
		state->shift_pressed=false;
	}else if(event->type==WINDOW_EVENT_GAMEPAD){
		if(event->input.input_type==EV_KEY){
			if(state->watch_mode&&state->watch_buttons)
				(void)shell_evdev_key(
					state,event->input.input_code,event->input.input_value
				);
			else (void)shell_handle_key(
				state,event->input.input_code,event->input.input_value
			);
		}
	}else if(event->type==WINDOW_EVENT_KEYBOARD_RESET){
		state->alt_pressed=false;
		state->ctrl_pressed=false;
		state->meta_pressed=false;
		state->shift_pressed=false;
	}else if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_IN&&state->launcher_open){
		shell_launcher_focused=true;
	}else if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT&&state->launcher_open){
		/*
		 * A tap on any other window took the focus: the drawer closes as a
		 * menu does. The hidden drawer's input waits until it opens again, so
		 * the focus it lost when it last closed only counts once it has had
		 * the focus back.
		 */
		if(shell_launcher_focused){
			shell_launcher_want=false;
			shell_launcher_want_valid=true;
		}
		shell_launcher_focused=false;
	}else if(event->type==WINDOW_EVENT_POINTER_AXIS)shell_launcher_axis(event);
}

static int shell_dispatch_launcher(aux_lv_window*window){
	return window?aux_lv_window_poll(window,0):0;
}

static void shell_raise_overlay_window(aux_lv_window*window){
	gui_window_client*client=window?aux_lv_window_client(window):NULL;
	if(!client||!(client->caps.features&WINDOW_FEATURE_RESTACK))return;
	(void)gui_window_client_restack(client,WINDOW_RESTACK_RAISE,++shell_restack_cookie);
}

static void shell_raise_launcher_window(shell_state*state){
	if(state)shell_raise_overlay_window(state->launcher_window);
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

static void shell_resume_overlay_input(aux_lv_window*window){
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
			if(timer)lv_timer_resume(timer);
		}
		indev=lv_indev_get_next(indev);
	}
}

static int shell_publish_launcher_accessibility(shell_state*state);
static int shell_set_launcher_visible(shell_state*state,bool visible);
static void shell_ensure_desktop_launcher(shell_state*state);

/* Only the Apps button shows whether the drawer is open; repaint it alone rather than the whole bar. */
static void shell_present_apps_button(shell_state*state){
	lv_area_t area;
	gui_rect damage;
	if(!state->desktop_apps||!state->window)return;
	shell_style_desktop_top_button(state->desktop_apps,SHELL_TOP_TONAL,state->launcher_open);
	lv_obj_get_coords(state->desktop_apps,&area);
	damage=(gui_rect){
		area.x1,area.y1,(uint32_t)lv_area_get_width(&area),(uint32_t)lv_area_get_height(&area)
	};
	(void)aux_lv_window_refresh_rect(state->window,&damage);
}

static int shell_paint_launcher(aux_lv_window*window){
	shell_stock_refresh(window);
	return aux_lv_window_present(window);
}

/* The drawer gets the search keys with the focus; the manager may be busy just as the drawer shows. */
static void shell_focus_launcher(shell_state*state){
	for(unsigned tries=0;tries<50U;tries++){
		if(gui_wm_client_activate(state->wm_path,aux_lv_window_id(state->launcher_window),0)==0)return;
		if(errno!=EBUSY&&errno!=EAGAIN&&errno!=ENOENT)break;
		usleep(2000);
	}
	fprintf(stderr,"desktop-shell: launcher focus: %s\n",strerror(errno));
}

/*
 * The drawer is drawn before it shows: making a window over the whole output
 * visible composes all of it, and showing first composed it twice, once with
 * what the drawer held when it last closed. Opening, closing and searching
 * only change the drawer and the Apps button, so neither the rest of the bar
 * nor the desktop's accessibility tree, which asks the manager for every
 * window, is rebuilt for them.
 */
static void shell_apply_pending_launcher(shell_state*state){
	bool toggled=false,paint=false;
	if(!state)return;
	if(shell_launcher_want_valid){
		bool open=shell_launcher_want&&!shell_kiosk_set(state);
		shell_launcher_want_valid=false;
		toggled=open!=state->launcher_open;
		if(toggled&&open){
			state->launcher_open=true;
			shell_launcher_focused=false;
			shell_ensure_desktop_launcher(state);
		}else if(toggled)shell_set_launcher_open(state,false);
	}
	if(state->launcher_open&&shell_launcher_needs_refresh&&state->launcher){
		shell_refresh_desktop_launcher(state);
		shell_launcher_needs_refresh=false;
		paint=true;
	}
	if(state->launcher_open&&state->launcher_window){
		/* A drawer reopened unchanged still holds what it showed; only a change draws it again. */
		if(paint||!shell_launcher_painted)
			shell_launcher_painted=shell_paint_launcher(state->launcher_window)==0;
		if(toggled){
			(void)shell_set_launcher_visible(state,true);
			/* With the focus the drawer gets the search keys, and loses it to a tap anywhere else. */
			shell_focus_launcher(state);
			shell_present_apps_button(state);
		}
		if(paint||toggled)(void)shell_publish_launcher_accessibility(state);
	}else if(toggled){
		shell_present_apps_button(state);
		(void)shell_publish_accessibility(state);
	}
}

static void shell_destroy_desktop_launcher(shell_state*state){
	if(!state)return;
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

/* Where the drawer's panel sits on the output: under the Apps button. */
static void shell_launcher_origin(const shell_state*state,uint32_t width,int32_t*x,int32_t*y){
	uint32_t max_x=state->width>width?state->width-width:0;
	*x=(uint32_t)SHELL_LAUNCHER_X>max_x?(int32_t)max_x:SHELL_LAUNCHER_X;
	*y=(int32_t)SHELL_PANEL_HEIGHT+SHELL_LAUNCHER_PAD;
}

/*
 * The drawer's window is its panel and a margin for the panel's shadow; this
 * is where the panel sits inside it. A window over the whole output, for a
 * scrim to catch taps outside the panel, made the compositor blend all of the
 * output every time the drawer opened. A tap outside now takes the focus away
 * from the drawer, or lands on the shell's own window, and either closes it.
 */
static int32_t shell_launcher_offset_x,shell_launcher_offset_y;

static void shell_ensure_desktop_launcher(shell_state*state){
	struct aux_lv_window_create options;
	aux_m3_scheme scheme;
	lv_obj_t*screen,*panel;
	uint32_t width,height;
	int32_t x,y,margin=(int32_t)shell_prefs_scale(SHELL_LAUNCHER_SHADOW,state?state->prefs.dpi:0);
	if(!state||state->launcher_window||!state->window)return;
	width=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	height=shell_launcher_window_height(state);
	if(!width||!height)return;
	shell_launcher_origin(state,width,&x,&y);
	shell_launcher_offset_x=x<margin?x:margin;
	shell_launcher_offset_y=y<margin?y:margin;
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=x-shell_launcher_offset_x,
		.y=y-shell_launcher_offset_y,
		.width=width+(uint32_t)(shell_launcher_offset_x+margin),
		.height=height+(uint32_t)(shell_launcher_offset_y+margin),
		.dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		.title=SHELL_LAUNCHER_TITLE,
		.role=WINDOW_ROLE_SHELL,
		.decorated=false,
		.disable_keypad=true,
		.disable_cursor=true,
		.start_hidden=true,
		.transparent=true,
		.partial_flush=state->eink_mode,
		.eink_policy=state->eink_mode,
		.disable_animations=state->eink_mode,
		.activity=state->watch_mode,
		.own_accessibility=true,
		.event_observer=shell_observe_launcher_event,
		.event_opaque=state,
	};
	state->launcher_window=aux_lv_window_create(&options);
	if(!state->launcher_window)return;
	if(shell_apply_eink_policy(state->launcher_window,state->eink_mode)<0){
		shell_destroy_desktop_launcher(state);
		return;
	}
	shell_raise_launcher_window(state);
	screen=(lv_obj_t*)aux_lv_window_screen(state->launcher_window);
	if(!screen){
		shell_destroy_desktop_launcher(state);
		return;
	}
	shell_apply_display_theme(state,screen);
	/*
	 * Setting the theme styled the display's first object, its bottom layer,
	 * as an opaque screen; the corners and the shadow's margin stay clear.
	 */
	lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(lv_obj_get_display(screen)),LV_OPA_TRANSP,0);
	aux_m3_scheme_for(&scheme,state->prefs.theme);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	shell_harden_chrome(screen);
	panel=lv_obj_create(screen);
	if(!panel){
		shell_destroy_desktop_launcher(state);
		return;
	}
	lv_obj_set_size(panel,(int32_t)width,(int32_t)height);
	lv_obj_set_pos(panel,shell_launcher_offset_x,shell_launcher_offset_y);
	lv_obj_set_style_bg_color(panel, scheme.surface_container, 0);
	lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(panel,
		(int32_t)shell_prefs_scale(1U, state->prefs.dpi), 0);
	lv_obj_set_style_border_color(panel, scheme.outline_variant, 0);
	lv_obj_set_style_radius(panel,
		(int32_t)shell_prefs_scale(28U, state->prefs.dpi), 0);
	lv_obj_set_style_shadow_width(panel, 0, 0);
	lv_obj_set_style_pad_all(panel,0,0);
	lv_obj_add_flag(panel,LV_OBJ_FLAG_CLICKABLE);
	shell_harden_chrome(panel);
	state->launcher=panel;
	shell_pause_overlay_input(state->launcher_window);
	shell_launcher_needs_refresh=true;
}

/* Show or hide one of the shell's own overlay windows, raised over everything when shown. */
static int shell_set_overlay_visible(aux_lv_window*window,bool visible){
	gui_window_client*client;
	unsigned tries;
	if(!window)return -1;
	client=aux_lv_window_client(window);
	if(!client)return -1;
	if(visible){
		if (window != shell_main.shade_scrim_window)
			aux_lv_window_set_refresh(window, true);
		shell_resume_overlay_input(window);
		shell_raise_overlay_window(window);
	}
	for(tries=0;tries<32U;tries++){
		if(gui_window_client_set_visible(client,visible,++shell_restack_cookie)==0){
			if(!visible){
				aux_lv_window_set_refresh(window,false);
				shell_pause_overlay_input(window);
			}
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

static int shell_set_launcher_visible(shell_state*state,bool visible){
	if(!state)return -1;
	return shell_set_overlay_visible(state->launcher_window,visible);
}

static void shell_reset_launcher(shell_state*state){
	bool changed;
	if(!state)return;
	changed=state->search_query_length||state->launcher_page||
		state->launcher_selection!=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	desktop_shell_search_query_clear(
		state->search_query,&state->search_query_length
	);
	state->launcher_page=0;
	state->launcher_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	shell_filter_apps(state);
	/* The drawer opens again as it closed, already drawn, unless a search, a page or a selection moved it. */
	if(changed)shell_launcher_needs_refresh=true;
}

static void shell_set_launcher_open(shell_state*state,bool open){
	if(!state||(open&&shell_kiosk_set(state)))return;
	state->launcher_open=open;
	if(open){
		shell_ensure_desktop_launcher(state);
		(void)shell_set_launcher_visible(state,true);
	}else{
		shell_reset_launcher(state);
		(void)shell_set_launcher_visible(state,false);
	}
}

static void shell_toggle_launcher(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode==SHELL_MODE_MOBILE)return;
	if(shell_apps_press_valid){
		shell_apps_press_valid=false;
		shell_launcher_want=!shell_apps_press_open;
		shell_launcher_want_valid=true;
		return;
	}
	if(!shell_launcher_want_valid){
		shell_launcher_want=!shell_main.launcher_open;
		shell_launcher_want_valid=true;
	}else shell_launcher_want=!shell_launcher_want;
}

static void shell_set_recents_origin_from_card(shell_state*state,lv_obj_t*card){
	lv_obj_t*preview;
	lv_area_t area;
	if(!state||!card||state->ui_mode!=SHELL_MODE_MOBILE)return;
	preview = lv_obj_get_child(card, 1) ?: lv_obj_get_child(card, 0) ?: card;
	lv_obj_get_coords(preview,&area);
	if(area.x2>area.x1&&area.y2>area.y1){
		(void)gui_wm_client_set_recents_origin(
			state->wm_path,area.x1,area.y1,
			(uint32_t)(area.x2-area.x1+1),(uint32_t)(area.y2-area.y1+1)
		);
	}
}

static void shell_set_recents_origin_for_window(
	shell_state*state,uint32_t id,uint64_t birth
){
	uint32_t count;
	if(!state||!state->mobile_task_content||!id||!birth)return;
	count=lv_obj_get_child_count(state->mobile_task_content);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*row=lv_obj_get_child(state->mobile_task_content,(int32_t)index);
		lv_obj_t*card=row?lv_obj_get_child(row,0):NULL;
		const shell_task_ref*ref=card?lv_obj_get_user_data(card):NULL;
		if(ref&&ref->id==id&&ref->birth==birth){
			shell_set_recents_origin_from_card(state,card);
			return;
		}
	}
}

static int shell_activate_task_id(uint32_t id,uint64_t birth,const char*title){
	struct wm_window_info*windows=NULL;
	char resolved[WINDOW_TITLE_MAX];
	size_t count=0;
	if(!title&&shell_main.ui_mode==SHELL_MODE_MOBILE&&
		shell_list_windows(shell_main.wm_path,&windows,&count)==0){
		for(size_t index=0;index<count;index++)if(windows[index].id==id&&windows[index].birth==birth){
			strncpy(
				resolved,windows[index].title[0]?windows[index].title:"App",
				sizeof(resolved)-1
			);
			resolved[sizeof(resolved)-1]=0;
			title=resolved;
			break;
		}
	}
	if(shell_main.ui_mode==SHELL_MODE_MOBILE){
		if(shell_main.mobile_view==SHELL_MOBILE_TASKS)
			shell_set_recents_origin_for_window(&shell_main,id,birth);
		if(gui_wm_client_activate(shell_main.wm_path,id,birth)<0){
			free(windows);
			return -1;
		}
		if(shell_motion_enabled(&shell_main))
			shell_main.wm_transition_quiet_until_ms=shell_now_ms()+340U;
		if(shell_go_app(&shell_main,id,birth,title?:"App")<0){
			free(windows);
			return -1;
		}
		(void)desktop_shell_mobile_mru_note(
			&shell_main.mobile_mru,id,birth
		);
	}else{
		if(gui_wm_client_activate(shell_main.wm_path,id,birth)<0){
			free(windows);
			return -1;
		}
		(void)desktop_shell_mobile_mru_note(
			&shell_main.mobile_mru,id,birth
		);
		shell_main.active_window_id=id;
		shell_main.active_window_birth=birth;
		shell_main.task_page_follow_active=true;
		shell_chrome_dirty=true;
	}
	free(windows);
	return 0;
}

static const char *shell_task_card_title(lv_obj_t *card)
{
	lv_obj_t *header = card ? lv_obj_get_child(card, 0) : NULL;
	lv_obj_t *title = header ? lv_obj_get_child_by_type(header, 0, &lv_label_class) : NULL;

	if (!title && card)
		title = lv_obj_get_child_by_type(card, 0, &lv_label_class);
	return title ? lv_label_get_text(title) : "App";
}

typedef enum shell_task_menu_entry{
	SHELL_TASK_MENU_SPLIT,
	SHELL_TASK_MENU_FLOAT,
	SHELL_TASK_MENU_CLOSE,
	SHELL_TASK_MENU_COUNT,
}shell_task_menu_entry;

/* The card in that place in Recents: the first child of its row. */
static lv_obj_t*shell_task_card_at(shell_state*state,size_t index){
	lv_obj_t*row=state->mobile_task_content?
		lv_obj_get_child(state->mobile_task_content,(int32_t)index):NULL;
	return row?lv_obj_get_child(row,0):NULL;
}

static const shell_task_ref*shell_task_card_ref(lv_obj_t*card){
	return card?lv_obj_get_user_data(card):NULL;
}

static size_t shell_task_card_count(shell_state*state){
	return state->mobile_task_content?lv_obj_get_child_count(state->mobile_task_content):0;
}

/* Its place, or as many as there are. */
static size_t shell_task_card_find(shell_state*state,uint32_t id){
	size_t index=0,count=shell_task_card_count(state);
	for(;index<count;index++){
		const shell_task_ref*ref=shell_task_card_ref(shell_task_card_at(state,index));
		if(ref&&ref->id==id)break;
	}
	return index;
}

static bool shell_task_menu_allows(shell_state*state,const shell_task_ref*ref,size_t entry){
	size_t count=shell_task_card_count(state);
	if(entry==SHELL_TASK_MENU_CLOSE)return true;
	if(entry==SHELL_TASK_MENU_FLOAT)return (ref->flags&WM_WINDOW_FLAG_FLOATS)!=0;
	if(entry!=SHELL_TASK_MENU_SPLIT||!(ref->flags&WM_WINDOW_FLAG_SPLITS))return false;
	/* A split takes another application. */
	for(size_t index=0;index<count;index++){
		const shell_task_ref*other=shell_task_card_ref(shell_task_card_at(state,index));
		if(other&&other->id!=ref->id&&(other->flags&WM_WINDOW_FLAG_SPLITS))return true;
	}
	return false;
}

static void shell_task_menu_changed(shell_state*state){
	state->accessibility_dirty=true;
	state->accessibility_due_ms=shell_now_ms()+120U;
}

static void shell_task_menu_close(shell_state*state){
	if(!state->task_menu)return;
	lv_obj_delete(state->task_menu);
	state->task_menu=NULL;
	state->task_menu_id=0;
	state->task_menu_birth=0;
	shell_task_menu_changed(state);
}

/* The manager has placed the application: its view takes over from Recents, with Home behind it. */
static int shell_show_placed(shell_state*state,uint32_t id,uint64_t birth,const char*title){
	if(shell_go_app(state,id,birth,title)<0)return -1;
	(void)desktop_shell_mobile_mru_note(&state->mobile_mru,id,birth);
	shell_refresh_mobile_workspace(state);
	if(state->window)(void)shell_present_blit(state->window);
	return 0;
}

/* The application itself where it was asked from, or Recents again without it at the side, and centred on it. */
static void shell_split_cancel(shell_state*state){
	uint32_t id=state->split_source_id;
	uint64_t birth=state->split_source_birth;
	if(!id)return;
	state->split_source_id=0;
	state->split_source_birth=0;
	if(state->split_back&&shell_activate_task_id(id,birth,NULL)==0)return;
	state->active_window_id=id;
	state->active_window_birth=birth;
	shell_refresh_mobile_workspace(state);
	if(state->window)(void)shell_present_blit(state->window);
}

static int shell_task_menu_run(shell_state*state,uint32_t id,uint64_t birth,size_t entry){
	lv_obj_t*card=shell_task_card_at(state,shell_task_card_find(state,id));
	const shell_task_ref*ref=shell_task_card_ref(card);
	char title[WINDOW_TITLE_MAX];
	if(state->mobile_view!=SHELL_MOBILE_TASKS||state->mobile_tasks_exiting||state->split_source_id||
		!ref||ref->birth!=birth){errno=ENOENT;return -1;}
	if(!(ref->flags&WM_WINDOW_FLAG_LAYOUTS)||!shell_task_menu_allows(state,ref,entry)){
		errno=ENOTSUP;
		return -1;
	}
	strlcpy(title,shell_task_card_title(card),sizeof(title));
	shell_task_menu_close(state);
	if(entry==SHELL_TASK_MENU_CLOSE)return shell_close_task_id(state,id,birth);
	if(entry==SHELL_TASK_MENU_FLOAT){
		if(gui_wm_client_float(state->wm_path,id)<0)return -1;
		return shell_show_placed(state,id,birth,title);
	}
	state->split_source_id=id;
	state->split_source_birth=birth;
	state->split_right=state->split_back=false;
	shell_refresh_mobile_workspace(state);
	if(state->window)(void)shell_present_blit(state->window);
	return 0;
}

static void shell_task_menu_try(shell_state*state,size_t entry){
	uint32_t id=state->task_menu_id;
	if(shell_task_menu_run(state,id,state->task_menu_birth,entry)<0)
		fprintf(stderr,"desktop-shell: menu of window %u: %s\n",id,strerror(errno));
}

static void shell_task_menu_event(lv_event_t*event){
	size_t entry=(size_t)(uintptr_t)lv_event_get_user_data(event);
	if(entry<SHELL_TASK_MENU_COUNT)shell_task_menu_try(&shell_main,entry);
	else shell_task_menu_close(&shell_main);
}

static lv_obj_t*shell_task_menu_panel(shell_state*state){
	return state->task_menu?lv_obj_get_child(state->task_menu,0):NULL;
}

/* Marks the item the keys are on. */
static void shell_task_menu_mark(shell_state*state,size_t entry){
	lv_obj_t*panel=shell_task_menu_panel(state);
	state->task_menu_item=entry;
	for(size_t index=0;panel&&index<SHELL_TASK_MENU_COUNT;index++){
		lv_obj_t*item=lv_obj_get_child(panel,(int32_t)index);
		if(index==entry)lv_obj_add_state(item,LV_STATE_FOCUSED);
		else lv_obj_remove_state(item,LV_STATE_FOCUSED);
	}
}

static const char*shell_task_menu_label(size_t entry){
	return entry==SHELL_TASK_MENU_SPLIT?_("Split screen"):
		entry==SHELL_TASK_MENU_FLOAT?_("Floating window"):_("Close");
}

static void shell_task_menu_add(shell_state*state,lv_obj_t*panel,size_t entry,bool allowed){
	uint32_t dpi=state->prefs.dpi;
	lv_obj_t*item=lv_obj_create(panel);
	lv_obj_t*label=lv_label_create(item);
	lv_obj_set_size(item,LV_PCT(100),(int32_t)shell_prefs_scale(48U,dpi));
	lv_obj_set_style_bg_opa(item,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(item,0,0);
	lv_obj_set_style_radius(item,0,0);
	lv_obj_set_style_pad_ver(item,0,0);
	lv_obj_set_style_pad_hor(item,(int32_t)shell_prefs_scale(20U,dpi),0);
	for(lv_state_t mark=LV_STATE_PRESSED;mark;mark=mark==LV_STATE_PRESSED?LV_STATE_FOCUSED:0){
		lv_obj_set_style_bg_color(item,state->theme.accent,mark);
		lv_obj_set_style_bg_opa(item,LV_OPA_COVER,mark);
		lv_obj_set_style_text_color(item,state->theme.accent_text,mark);
	}
	lv_obj_set_style_text_color(item,state->theme.foreground,0);
	lv_obj_set_style_text_font(item,aux_lv_font_normal(),0);
	shell_harden_chrome(item);
	lv_label_set_text(label,shell_task_menu_label(entry));
	lv_obj_align(label,LV_ALIGN_LEFT_MID,0,0);
	if(allowed)lv_obj_add_event_cb(item,shell_task_menu_event,LV_EVENT_CLICKED,(void*)(uintptr_t)entry);
	else{
		lv_obj_add_state(item,LV_STATE_DISABLED);
		lv_obj_remove_flag(item,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_style_text_opa(label,LV_OPA_40,0);
	}
}

/* What a tablet can do with the application of this card, below its title. */
static bool shell_task_menu_open(shell_state*state,lv_obj_t*card){
	const shell_task_ref*ref=shell_task_card_ref(card);
	int32_t margin=(int32_t)shell_prefs_scale(8U,state->prefs.dpi),x,y,right,bottom;
	lv_obj_t*panel;
	lv_area_t header;
	shell_task_menu_close(state);
	if(!ref||!(ref->flags&WM_WINDOW_FLAG_LAYOUTS)||!state->mobile_tasks_layer||
		state->split_source_id||state->layout_chooser_mode||
		state->task_dismissing||state->mobile_tasks_exiting)return false;
	state->task_menu=lv_obj_create(state->mobile_tasks_layer);
	lv_obj_set_size(state->task_menu,(int32_t)state->width,(int32_t)state->height);
	lv_obj_set_style_bg_color(state->task_menu,lv_color_black(),0);
	lv_obj_set_style_bg_opa(state->task_menu,LV_OPA_30,0);
	lv_obj_set_style_border_width(state->task_menu,0,0);
	lv_obj_set_style_radius(state->task_menu,0,0);
	lv_obj_set_style_pad_all(state->task_menu,0,0);
	lv_obj_remove_flag(state->task_menu,LV_OBJ_FLAG_GESTURE_BUBBLE);
	shell_harden_chrome(state->task_menu);
	/* A tap beside the menu puts it away. */
	lv_obj_add_event_cb(
		state->task_menu,shell_task_menu_event,LV_EVENT_CLICKED,(void*)(uintptr_t)SHELL_TASK_MENU_COUNT
	);
	panel=lv_obj_create(state->task_menu);
	lv_obj_set_size(panel,(int32_t)shell_prefs_scale(220U,state->prefs.dpi),LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(panel,state->theme.surface,0);
	lv_obj_set_style_bg_opa(panel,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(panel,0,0);
	lv_obj_set_style_shadow_width(panel,0,0);
	lv_obj_set_style_radius(panel,(int32_t)shell_prefs_scale(12U,state->prefs.dpi),0);
	lv_obj_set_style_pad_hor(panel,0,0);
	lv_obj_set_style_pad_ver(panel,margin,0);
	lv_obj_set_style_pad_row(panel,0,0);
	lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
	shell_harden_chrome(panel);
	for(size_t entry=0;entry<SHELL_TASK_MENU_COUNT;entry++)
		shell_task_menu_add(state,panel,entry,shell_task_menu_allows(state,ref,entry));
	lv_obj_update_layout(state->task_menu);
	lv_obj_get_coords(lv_obj_get_child(card,0)?:card,&header);
	right=(int32_t)state->width-margin-lv_obj_get_width(panel);
	bottom=(int32_t)state->height-(int32_t)state->nav_h-margin-lv_obj_get_height(panel);
	x=header.x1<right?header.x1:right;
	y=header.y2+margin<bottom?header.y2+margin:bottom;
	lv_obj_set_pos(panel,x>margin?x:margin,y>(int32_t)state->status_h?y:(int32_t)state->status_h);
	state->task_menu_id=ref->id;
	state->task_menu_birth=ref->birth;
	state->task_menu_item=SHELL_TASK_MENU_COUNT;
	shell_task_menu_changed(state);
	return true;
}

/* What a card is tapped for: a side of the split, the manager's own choice, or its application. */
static int shell_pick_task(shell_state*state,uint32_t id,uint64_t birth){
	lv_obj_t*card=shell_task_card_at(state,shell_task_card_find(state,id));
	uint32_t source=state->split_source_id;
	uint64_t source_birth=state->split_source_birth;
	int saved;
	if(!source&&state->layout_chooser_mode)return gui_wm_client_choose_layout(
		state->wm_path,state->layout_chooser_mode,state->layout_chooser_source,id
	);
	if(!source)return shell_activate_task_id(id,birth,card?shell_task_card_title(card):NULL);
	if(card&&!(shell_task_card_ref(card)->flags&WM_WINDOW_FLAG_SPLITS)){errno=ENOTSUP;return -1;}
	if(gui_wm_client_split(
		state->wm_path,state->split_right?id:source,state->split_right?source:id,0
	)==0){
		state->split_source_id=0;
		state->split_source_birth=0;
		/* The left side has the focus, and the application this began with is to have it. */
		if(state->split_right)(void)gui_wm_client_activate(state->wm_path,source,source_birth);
		return shell_show_placed(state,source,source_birth,"App");
	}
	saved=errno;
	shell_split_cancel(state);
	errno=saved;
	return -1;
}

/* A tap on the icon or the title, above the picture. */
static bool shell_task_title_tapped(lv_obj_t*card){
	lv_indev_t*indev=lv_indev_active();
	lv_obj_t*header=lv_obj_get_child(card,0);
	lv_point_t point;
	lv_area_t area;
	if(!indev||!header)return false;
	lv_indev_get_point(indev,&point);
	lv_obj_get_coords(header,&area);
	return point.y<=area.y2;
}

static void shell_activate_task(lv_event_t*event){
	if(shell_main.task_drag_suppress_click){
		shell_main.task_drag_suppress_click=false;
		return;
	}
	if(shell_main.task_dismissing||shell_main.mobile_tasks_exiting)return;
	const shell_task_ref ref=*(const shell_task_ref*)lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_current_target(event);
	if(shell_task_title_tapped(target)&&shell_task_menu_open(&shell_main,target))return;
	if(shell_pick_task(&shell_main,ref.id,ref.birth)<0)
		fprintf(stderr,"desktop-shell: activate window %u: %s\n",ref.id,strerror(errno));
}

/* Puts the keys on the card in that place, and the row under them. */
static void shell_task_key_select(shell_state*state,size_t index){
	lv_obj_t*card=shell_task_card_at(state,index);
	lv_obj_t*picture=card?lv_obj_get_child(card,1):NULL;
	const shell_task_ref*ref=shell_task_card_ref(card);
	lv_area_t row,area;
	if(state->task_key_frame)lv_obj_delete(state->task_key_frame);
	state->task_key_frame=NULL;
	state->task_key_id=0;
	if(!picture||!ref)return;
	state->task_key_id=ref->id;
	state->task_key_frame=lv_obj_create(picture);
	lv_obj_set_size(state->task_key_frame,LV_PCT(100),LV_PCT(100));
	lv_obj_set_pos(state->task_key_frame,0,0);
	lv_obj_set_style_bg_opa(state->task_key_frame,LV_OPA_TRANSP,0);
	lv_obj_set_style_radius(state->task_key_frame,lv_obj_get_style_radius(picture,0),0);
	lv_obj_set_style_border_width(state->task_key_frame,(int32_t)shell_prefs_scale(4U,state->prefs.dpi),0);
	lv_obj_set_style_border_color(state->task_key_frame,state->theme.accent,0);
	lv_obj_remove_flag(state->task_key_frame,LV_OBJ_FLAG_CLICKABLE);
	shell_harden_chrome(state->task_key_frame);
	lv_obj_update_layout(state->mobile_task_grid);
	lv_obj_get_coords(state->mobile_task_grid,&row);
	lv_obj_get_coords(card,&area);
	lv_obj_scroll_by_bounded(
		state->mobile_task_grid,(row.x1+row.x2-area.x1-area.x2)/2,0,
		shell_motion_enabled(state)?LV_ANIM_ON:LV_ANIM_OFF
	);
}

static bool shell_task_menu_key(shell_state*state,uint16_t code){
	lv_obj_t*panel=shell_task_menu_panel(state);
	size_t entry=state->task_menu_item;
	bool back=code==KEY_UP;
	if(code==KEY_ENTER||code==KEY_KPENTER||code==KEY_SPACE){
		if(entry<SHELL_TASK_MENU_COUNT)shell_task_menu_try(state,entry);
		return true;
	}
	/* Escape and the system's own keys go on as they do without a menu. */
	if(code!=KEY_DOWN&&code!=KEY_TAB&&!back)return code==KEY_LEFT||code==KEY_RIGHT;
	for(size_t step=0;step<SHELL_TASK_MENU_COUNT;step++){
		if(back)entry=entry&&entry<SHELL_TASK_MENU_COUNT?entry-1U:SHELL_TASK_MENU_COUNT-1U;
		else entry=entry+1U<SHELL_TASK_MENU_COUNT?entry+1U:0;
		if(!lv_obj_has_state(lv_obj_get_child(panel,(int32_t)entry),LV_STATE_DISABLED))break;
	}
	shell_task_menu_mark(state,entry);
	return true;
}

/* A tablet's Recents by keyboard; false for a key that has no use there. */
static bool shell_tasks_key(shell_state*state,uint16_t code){
	size_t index,count=shell_task_card_count(state);
	const shell_task_ref*ref;
	bool menu,step=code==KEY_LEFT||code==KEY_RIGHT||code==KEY_TAB;
	if(state->ui_mode!=SHELL_MODE_MOBILE||state->mobile_view!=SHELL_MOBILE_TASKS||!count||
		state->shade_open||state->mobile_tasks_exiting||state->task_dismissing||
		state->alt_pressed||state->ctrl_pressed||state->meta_pressed)return false;
	ref=shell_task_card_ref(shell_task_card_at(state,0));
	if(!ref||!(ref->flags&WM_WINDOW_FLAG_LAYOUTS))return false;
	if(state->task_menu)return shell_task_menu_key(state,code);
	menu=code==KEY_DOWN||code==KEY_COMPOSE||(code==KEY_F10&&state->shift_pressed);
	if(!menu&&!step&&code!=KEY_ENTER&&code!=KEY_KPENTER&&code!=KEY_SPACE)return false;
	index=state->task_key_id?shell_task_card_find(state,state->task_key_id):count;
	if(index>=count){
		/* The first key shows where the keys are. */
		index=state->active_task<count?state->active_task:0;
		shell_task_key_select(state,index);
		if(step)return true;
	}else if(step){
		if(code==KEY_LEFT||(code==KEY_TAB&&state->shift_pressed))index=index?index-1U:0;
		else if(index+1U<count)index++;
		shell_task_key_select(state,index);
		return true;
	}
	if(menu){
		if(shell_task_menu_open(state,shell_task_card_at(state,index)))
			(void)shell_task_menu_key(state,KEY_DOWN);
		return true;
	}
	ref=shell_task_card_ref(shell_task_card_at(state,index));
	if(ref&&shell_pick_task(state,ref->id,ref->birth)<0)
		fprintf(stderr,"desktop-shell: activate window by key: %s\n",strerror(errno));
	return true;
}

typedef struct shell_taskbar_target{
	shell_state*state;
	uint64_t birth;
}shell_taskbar_target;

static int shell_taskbar_minimize_window(uint32_t id,void*opaque){
	const shell_taskbar_target*target=opaque;
	shell_state*state=target->state;
	if(!state||!id){errno=EINVAL;return -1;}
	return gui_wm_client_minimize(state->wm_path,id,target->birth);
}

static int shell_taskbar_activate_or_minimize_id(
	shell_state*state,uint32_t id,uint64_t birth,uint32_t press_focus_id,bool press_focus_valid
){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	size_t found_index=SIZE_MAX;
	enum desktop_shell_taskbar_action action;
	uint32_t current_focus_id;
	bool did_minimize=false;
	if(!state||!id){errno=EINVAL;return -1;}
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return -1;
	if(!desktop_shell_taskbar_find_window_index(
		windows,count,id,shell_active_desktop_id(state),&found_index
	)||windows[found_index].birth!=birth){
		free(windows);
		errno=ENOENT;
		return -1;
	}
	current_focus_id=shell_taskbar_current_focus_id(state,windows,count);
	/* Pointer-down focus is authoritative when the shell handled the click. */
	if(press_focus_valid){
		shell_taskbar_target target={state,birth};
		if(desktop_shell_taskbar_minimize_if_pressed(
			&(desktop_shell_taskbar_item){.window_index=found_index},windows,count,
			press_focus_id,current_focus_id,shell_taskbar_minimize_window,&target,
			&did_minimize
		)<0){
			free(windows);
			return -1;
		}
		if(did_minimize){
			free(windows);
			state->active_window_id=0;
			state->active_title[0]=0;
			state->task_page_follow_active=false;
			shell_chrome_dirty=true;
			return 0;
		}
		action=DESKTOP_SHELL_TASKBAR_ACTIVATE;
	}else action=desktop_shell_taskbar_action_for(
		&(desktop_shell_taskbar_item){.window_index=found_index},windows,count,
		state->active_window_id
	);
	free(windows);
	if(action==DESKTOP_SHELL_TASKBAR_MINIMIZE){
		if(gui_wm_client_minimize(state->wm_path,id,birth)<0)return -1;
		state->active_window_id=0;
		state->active_title[0]=0;
		state->task_page_follow_active=false;
		shell_chrome_dirty=true;
		return 0;
	}
	return shell_activate_task_id(id,birth,NULL);
}

static uint32_t shell_taskbar_current_focus_id(
	const shell_state*state,const struct wm_window_info*windows,size_t count
){
	uint32_t desktop;
	if(!state||!windows)return 0;
	desktop=shell_active_desktop_id(state);
	for(size_t index=0;index<count;index++){
		const struct wm_window_info*window=&windows[index];
		if(window->desktop_id!=desktop||
			(window->flags&(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))!=
			(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))continue;
		return window->id;
	}
	return 0;
}

static void shell_activate_taskbar_item(lv_event_t*event){
	const shell_task_ref ref=*(const shell_task_ref*)lv_event_get_user_data(event);
	uint32_t press_focus_id=shell_main.focus_before_pointer_id;
	bool press_focus_valid=shell_main.focus_before_pointer_valid;
	shell_main.focus_before_pointer_valid=false;
	if(shell_taskbar_activate_or_minimize_id(
		&shell_main,ref.id,ref.birth,press_focus_id,press_focus_valid
	)<0)
		fprintf(stderr,"desktop-shell: taskbar window %u: %s\n",ref.id,strerror(errno));
}

static int shell_close_task_id(shell_state*state,uint32_t id,uint64_t birth){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	bool asked=false;
	if(!state||!id||!birth){errno=EINVAL;return -1;}
	if(gui_wm_client_request_close(state->wm_path,id,birth)<0)return -1;
	/* A window whose application is asked first is still there, and may stay. */
	if(shell_list_windows(state->wm_path,&windows,&count)==0)
		for(size_t index=0;index<count;index++)
			if(windows[index].id==id&&windows[index].birth==birth)asked=true;
	free(windows);
	if(!asked&&state->active_window_id==id&&state->active_window_birth==birth){
		state->active_window_id=0;
		state->active_window_birth=0;
		state->active_title[0]=0;
	}
	if(!asked&&state->recents_origin_window_id==id&&state->recents_origin_window_birth==birth){
		state->recents_origin_window_id=0;
		state->recents_origin_window_birth=0;
	}
	if(state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_TASKS){
		shell_refresh_mobile_workspace(state);
		(void)shell_present_blit(state->window);
	}
	return 0;
}

static void shell_close_task(lv_event_t*event){
	const shell_task_ref ref=*(const shell_task_ref*)lv_event_get_user_data(event);
	if(shell_close_task_id(&shell_main,ref.id,ref.birth)<0)
		fprintf(stderr,"desktop-shell: close window %u: %s\n",ref.id,strerror(errno));
}

static void shell_anim_task_dismiss_done(lv_anim_t*anim){
	shell_state*state=&shell_main;
	(void)anim;
	if(!state->task_dismissing)return;
	state->task_dismiss_done=true;
}

static void shell_start_task_dismiss_anim(
	shell_state*state,lv_obj_t*task_row,shell_task_ref ref
){
	int32_t cur_y,target_y;
	lv_anim_t anim;
	if(!state||!ref.id||!ref.birth)return;
	if(!task_row||!state->window||!shell_motion_enabled(state)){
		if(shell_close_task_id(state,ref.id,ref.birth)<0)
			fprintf(stderr,"desktop-shell: close window %u: %s\n",ref.id,strerror(errno));
		return;
	}
	if(state->task_dismissing)return;
	state->task_dismissing=true;
	state->task_dismiss_id=ref.id;
	state->task_dismiss_birth=ref.birth;
	cur_y=lv_obj_get_style_translate_y(task_row,0);
	target_y=-(lv_obj_get_height(task_row)+(int32_t)shell_prefs_scale(220U,state->prefs.dpi));
	shell_cancel_animation(task_row);
	lv_anim_init(&anim);
	lv_anim_set_var(&anim,task_row);
	lv_anim_set_exec_cb(&anim,shell_anim_translate_y);
	lv_anim_set_values(&anim,cur_y,target_y);
	lv_anim_set_duration(&anim,150U);
	lv_anim_set_path_cb(&anim,shell_anim_path_quad_out);
	lv_anim_set_completed_cb(&anim,shell_anim_task_dismiss_done);
	lv_anim_start(&anim);
}

static void shell_task_card_drag(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	lv_obj_t*card=lv_event_get_current_target(event);
	lv_indev_t*indev=lv_indev_active();
	lv_point_t point;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE||
		shell_main.mobile_view!=SHELL_MOBILE_TASKS||!card)return;
	if(shell_main.task_dismissing||shell_main.mobile_tasks_exiting)return;
	if(code==LV_EVENT_PRESSED){
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		shell_main.task_drag_active=true;
		shell_main.task_drag_locked=false;
		shell_main.task_drag_suppress_click=false;
		shell_main.task_drag_card=card;
		shell_main.task_drag_row=lv_obj_get_parent(card);
		shell_main.task_drag_start_x=point.x;
		shell_main.task_drag_start_y=point.y;
		shell_main.task_drag_last_y=point.y;
		shell_main.task_drag_last_dy=0;
		shell_main.task_drag_dy=0;
		return;
	}
	if(code==LV_EVENT_LONG_PRESSED){
		/* A finger that has moved scrolls the row or closes the application. */
		if(!shell_main.task_drag_active||shell_main.task_drag_card!=card||shell_main.task_drag_locked||
			!shell_task_menu_open(&shell_main,card))return;
		shell_main.task_drag_active=false;
		shell_main.task_drag_card=NULL;
		shell_main.task_drag_row=NULL;
		lv_obj_remove_state(card,LV_STATE_PRESSED);
		if(indev)lv_indev_wait_release(indev);
		return;
	}
	if(code==LV_EVENT_PRESSING){
		int32_t dx,dy,abs_dx,step_dy,slop;
		if(!shell_main.task_drag_active||shell_main.task_drag_card!=card||!indev)return;
		lv_indev_get_point(indev,&point);
		dx=point.x-shell_main.task_drag_start_x;
		dy=point.y-shell_main.task_drag_start_y;
		abs_dx=dx<0?-dx:dx;
		step_dy=point.y-shell_main.task_drag_last_y;
		if(step_dy!=0)shell_main.task_drag_last_dy=step_dy;
		shell_main.task_drag_last_y=point.y;
		slop=(int32_t)shell_prefs_scale(12U,shell_main.prefs.dpi);
		if(!shell_main.task_drag_locked){
			int32_t abs_dy=dy<0?-dy:dy;
			if(abs_dx>slop&&abs_dx>=abs_dy){
				shell_main.task_drag_active=false;
				return;
			}
			if(dy<-slop&&-dy*2>abs_dx*3){
				shell_main.task_drag_locked=true;
				if(shell_main.mobile_task_grid)
					lv_obj_clear_flag(shell_main.mobile_task_grid,LV_OBJ_FLAG_SCROLLABLE);
				lv_obj_clear_state(card,LV_STATE_PRESSED);
			}
		}
		if(shell_main.task_drag_locked&&shell_main.task_drag_row){
			int32_t clamped=dy<0?dy:dy/4;
			shell_main.task_drag_dy=clamped;
			lv_obj_set_style_translate_y(shell_main.task_drag_row,clamped,0);
		}
		return;
	}
	if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
		bool was_locked;
		lv_obj_t*row;
		int32_t dy_final,last_dy,thresh;
		if(!shell_main.task_drag_active||shell_main.task_drag_card!=card)return;
		was_locked=shell_main.task_drag_locked;
		row=shell_main.task_drag_row;
		dy_final=shell_main.task_drag_dy;
		last_dy=shell_main.task_drag_last_dy;
		shell_main.task_drag_active=false;
		shell_main.task_drag_locked=false;
		shell_main.task_drag_card=NULL;
		shell_main.task_drag_row=NULL;
		if(!was_locked)return;
		if(shell_main.mobile_task_grid)
			lv_obj_add_flag(shell_main.mobile_task_grid,LV_OBJ_FLAG_SCROLLABLE);
		shell_main.task_drag_suppress_click=true;
		thresh=(int32_t)shell_prefs_scale(96U,shell_main.prefs.dpi);
		if(row&&(dy_final<-thresh||(dy_final<-thresh/3&&last_dy<-5))){
			const shell_task_ref ref=*(const shell_task_ref*)lv_event_get_user_data(event);
			shell_start_task_dismiss_anim(&shell_main,row,ref);
		}else if(row){
			shell_start_animation(&shell_main,row,shell_anim_translate_y,dy_final,0,130U);
		}
	}
}

/* A card flicked up closes its application, as Android's recents do. */
static void shell_task_card_gesture(lv_event_t*event){
	lv_indev_t*indev=lv_indev_active();
	lv_obj_t*card=lv_event_get_current_target(event);
	const shell_task_ref ref=*(const shell_task_ref*)lv_event_get_user_data(event);
	if(!indev||lv_indev_get_gesture_dir(indev)!=LV_DIR_TOP)return;
	if(shell_main.task_drag_locked||shell_main.task_dismissing)return;
	lv_indev_wait_release(indev);
	shell_main.task_drag_active=false;
	shell_main.task_drag_card=NULL;
	shell_main.task_drag_row=NULL;
	shell_start_task_dismiss_anim(&shell_main,card?lv_obj_get_parent(card):NULL,ref);
}

/* Bubble clicks from the retained row and classify padding as empty space. */
static desktop_shell_mobile_tap_target shell_mobile_tap_target(lv_obj_t*target){
	if(!target)return DESKTOP_SHELL_MOBILE_TAP_TASK_GRID;
	if(target==shell_main.mobile_workspace||
		target==shell_main.mobile_home_layer||
		target==shell_main.mobile_tasks_layer)
		return DESKTOP_SHELL_MOBILE_TAP_WORKSPACE;
	if(target==shell_main.mobile_task_empty)
		return DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL;
	for(lv_obj_t*object=target;object;object=lv_obj_get_parent(object)){
		if(object==shell_main.mobile_task_grid)
			return DESKTOP_SHELL_MOBILE_TAP_TASK_GRID;
		if(lv_obj_get_user_data(object))
			return DESKTOP_SHELL_MOBILE_TAP_TASK_CARD;
		if(object==shell_main.mobile_workspace)break;
	}
	return DESKTOP_SHELL_MOBILE_TAP_WORKSPACE;
}

/* Scrolling only moves the retained task layer. Accessibility is a structural
 * snapshot, so publishing it for every pointer sample would force a full
 * LVGL layout while the compositor is moving the row. */
static void shell_task_grid_scroll_event(lv_event_t*event){
	lv_event_code_t code;
	int32_t scroll_x;
	desktop_shell_mobile_scroll_phase phase;
	bool republish;
	if(!event)return;
	code=lv_event_get_code(event);
	if(code==LV_EVENT_SCROLL||code==LV_EVENT_SCROLL_BEGIN||code==LV_EVENT_SCROLL_END){
		scroll_x=shell_main.mobile_task_grid?
			lv_obj_get_scroll_x(shell_main.mobile_task_grid):0;
		phase=code==LV_EVENT_SCROLL_BEGIN?
			DESKTOP_SHELL_MOBILE_SCROLL_BEGIN:
			code==LV_EVENT_SCROLL_END?
			DESKTOP_SHELL_MOBILE_SCROLL_END:
			DESKTOP_SHELL_MOBILE_SCROLL_MOTION;
		republish=desktop_shell_mobile_navigation_scroll_update(
			&shell_main.mobile_task_scroll,phase,scroll_x
		);
		if(code==LV_EVENT_SCROLL_BEGIN)
			(void)aux_lv_window_set_accessibility_suspended(shell_main.window,true);
		else if(code==LV_EVENT_SCROLL_END){
			(void)aux_lv_window_set_accessibility_suspended(shell_main.window,false);
			if(republish){
				if(shell_motion_busy(&shell_main)){
					shell_main.accessibility_dirty=true;
					shell_main.accessibility_due_ms=shell_now_ms()+120U;
				}else{
					(void)shell_publish_accessibility(&shell_main);
				}
			}
		}
	}
}

static bool shell_mobile_should_probe_focused(const shell_state*state){
	return state&&state->mobile_view==SHELL_MOBILE_APP&&
		!state->active_window_id&&!state->mobile_app_recovery_pending;
}

static void shell_mobile_test_layout_event(lv_event_t*event){
	unsigned*count=lv_event_get_user_data(event);
	if(count&&lv_event_get_code(event)==LV_EVENT_LAYOUT_CHANGED)(*count)++;
}

static bool shell_mobile_test_waits_for_reveal(void){
	pid_t child=fork();
	int status;
	if(child<0)return false;
	if(!child){
		shell_state*state=calloc(1,sizeof(*state));
		if(!state)_exit(1);
		state->wait_fds=calloc(1,sizeof(*state->wait_fds));
		if(!state->wait_fds)_exit(1);
		state->gesture_chrome_revealed=true;
		state->gesture_chrome_revealed_until_ms=shell_now_ms()+25U;
		_exit(shell_wait(state,0)==0?0:1);
	}
	for(unsigned attempt=0;attempt<80U;attempt++){
		pid_t result=waitpid(child,&status,WNOHANG);
		if(result==child)
			return WIFEXITED(status)&&WEXITSTATUS(status)==0;
		if(result<0)return false;
		usleep(5000);
	}
	(void)kill(child,SIGKILL);
	(void)waitpid(child,&status,0);
	return false;
}

typedef enum shell_mobile_task_change_action{
	SHELL_MOBILE_TASK_CHANGE_NONE,
	SHELL_MOBILE_TASK_CHANGE_REFRESH_RECENTS,
} shell_mobile_task_change_action;

typedef bool (*shell_mobile_task_refresh_fn)(shell_state*state);
typedef void (*shell_mobile_workspace_refresh_fn)(shell_state*state);

static bool shell_mobile_apply_task_change(
	shell_state*state,bool tasks_changed,bool*changed,
	shell_mobile_task_refresh_fn refresh_tasks,
	shell_mobile_workspace_refresh_fn refresh_workspace
);

static shell_mobile_task_change_action shell_mobile_task_change_action_for(
	const shell_state*state,bool tasks_changed
){
	/* App notifications only probe foreground death; Recents waits for shade. */
	if(!state||!tasks_changed||state->shade_open)return SHELL_MOBILE_TASK_CHANGE_NONE;
	if(state->mobile_view==SHELL_MOBILE_TASKS)
		return SHELL_MOBILE_TASK_CHANGE_REFRESH_RECENTS;
	return SHELL_MOBILE_TASK_CHANGE_NONE;
}

typedef struct shell_mobile_task_change_test{
	unsigned refresh_calls;
	unsigned workspace_refresh_calls;
	bool refresh_result;
} shell_mobile_task_change_test;

static shell_mobile_task_change_test*shell_mobile_task_change_test_state;

static bool shell_mobile_test_refresh_tasks(shell_state*state){
	(void)state;
	if(!shell_mobile_task_change_test_state)return false;
	shell_mobile_task_change_test_state->refresh_calls++;
	return shell_mobile_task_change_test_state->refresh_result;
}

static void shell_mobile_test_refresh_workspace(shell_state*state){
	(void)state;
	if(shell_mobile_task_change_test_state)
		shell_mobile_task_change_test_state->workspace_refresh_calls++;
}

static bool shell_mobile_test_app_task_refresh_gate(void){
	shell_state state={.mobile_view=SHELL_MOBILE_APP};
	shell_mobile_task_change_test test={.refresh_result=true};
	bool changed=false,result;
	shell_mobile_task_change_test_state=&test;
	result=shell_mobile_apply_task_change(
		&state,true,&changed,shell_mobile_test_refresh_tasks,
		shell_mobile_test_refresh_workspace
	);
	shell_mobile_task_change_test_state=NULL;
	return !result&&!changed&&!test.refresh_calls;
}

static bool shell_mobile_test_recents_task_refresh_gate(void){
	shell_state state={
		.mobile_view=SHELL_MOBILE_TASKS,
		.shade_open=true,
	};
	shell_mobile_task_change_test test={.refresh_result=true};
	bool changed=false,result;
	shell_mobile_task_change_test_state=&test;
	result=shell_mobile_apply_task_change(
		&state,true,&changed,shell_mobile_test_refresh_tasks,
		shell_mobile_test_refresh_workspace
	);
	if(result||changed||test.refresh_calls){
		shell_mobile_task_change_test_state=NULL;
		return false;
	}
	state.shade_open=false;
	result=shell_mobile_apply_task_change(
		&state,true,&changed,shell_mobile_test_refresh_tasks,
		shell_mobile_test_refresh_workspace
	);
	shell_mobile_task_change_test_state=NULL;
	return result&&changed&&test.refresh_calls==1U&&
		test.workspace_refresh_calls==1U;
}

static bool shell_mobile_test_ignores_stale_reveal(void){
	pid_t child=fork();
	int status;
	if(child<0)return false;
	if(!child){
		shell_state*state=calloc(1,sizeof(*state));
		uint64_t start,elapsed;
		if(!state)_exit(1);
		state->wait_fds=calloc(1,sizeof(*state->wait_fds));
		if(!state->wait_fds)_exit(1);
		state->gesture_chrome_revealed=false;
		state->gesture_chrome_revealed_until_ms=shell_now_ms()-1U;
		start=shell_now_ms();
		if(shell_wait(state,start+50U)<0)_exit(1);
		elapsed=shell_now_ms()-start;
		_exit(elapsed>=35U?0:1);
	}
	for(unsigned attempt=0;attempt<100U;attempt++){
		pid_t result=waitpid(child,&status,WNOHANG);
		if(result==child)
			return WIFEXITED(status)&&WEXITSTATUS(status)==0;
		if(result<0)return false;
		usleep(5000);
	}
	(void)kill(child,SIGKILL);
	(void)waitpid(child,&status,0);
	return false;
}

/* The manager's NavigationState as the shell reads it, on a path of the test's own. */
static void shell_mobile_test_navigation(ipcbus_writer*writer,int64_t revision,uint32_t action,uint32_t window){
	static const char*const flags[]={"immersive","handleVisible","backHandler"};
	const struct{const char*key;int64_t value;}numbers[]={
		{"schema",1},{"epoch",1},{"revision",revision},{"action",action},{"window",window},{"changes",0},
	};
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	for(size_t index=0;index<ARRAY_SIZE(numbers);index++){
		ipcbus_write_key(writer,numbers[index].key);
		ipcbus_write_int(writer,numbers[index].value);
	}
	ipcbus_write_key(writer,"mode");
	ipcbus_write_string(writer,"gestures");
	for(size_t index=0;index<ARRAY_SIZE(flags);index++){
		ipcbus_write_key(writer,flags[index]);
		ipcbus_write_bool(writer,false);
	}
	ipcbus_write_map_end(writer);
}

static void shell_mobile_test_ref(ipcbus_writer*writer,const char*key){
	ipcbus_write_key(writer,key);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"id");ipcbus_write_int(writer,2);
	ipcbus_write_key(writer,"birth");ipcbus_write_int(writer,4);
	ipcbus_write_map_end(writer);
}

/* A Scene of one untitled window, which has the focus. */
static void shell_mobile_test_scene(ipcbus_writer*writer){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"epoch");ipcbus_write_int(writer,1);
	ipcbus_write_key(writer,"rev");ipcbus_write_int(writer,1);
	ipcbus_write_key(writer,"desktop");ipcbus_write_int(writer,0);
	shell_mobile_test_ref(writer,"active");
	ipcbus_write_key(writer,"tasks");
	ipcbus_write_array_begin(writer);
	ipcbus_write_map_begin(writer);
	shell_mobile_test_ref(writer,"ref");
	ipcbus_write_key(writer,"rect");
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"x");ipcbus_write_int(writer,0);
	ipcbus_write_key(writer,"y");ipcbus_write_int(writer,0);
	ipcbus_write_key(writer,"width");ipcbus_write_int(writer,80);
	ipcbus_write_key(writer,"height");ipcbus_write_int(writer,80);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"pid");ipcbus_write_int(writer,1);
	ipcbus_write_key(writer,"frame");ipcbus_write_int(writer,1);
	ipcbus_write_key(writer,"visible");ipcbus_write_bool(writer,true);
	ipcbus_write_key(writer,"placement");ipcbus_write_string(writer,"floating");
	ipcbus_write_key(writer,"title");ipcbus_write_string(writer,"");
	ipcbus_write_map_end(writer);
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
}

/* The shell's own poll: a list that fails is asked for again, for a while, until it shows the switch. */
static bool shell_mobile_test_follows_quick_switch(void){
	static const char path[]="/desktop/test/quick-follow";
	static shell_state state={
		.wm_path=path,.ui_mode=SHELL_MODE_MOBILE,.mobile_view=SHELL_MOBILE_APP,
		.active_window_id=1,.active_window_birth=3,
	};
	ipcbus_writer writer;
	uint64_t now=1000;
	int bus,navigation,scene=-1;
	bool good=false;
	if((bus=ipcbus_create())<0)return false;
	/* The poll only asks that there is a window to show the result in. */
	state.window=(aux_lv_window*)(uintptr_t)1;
	shell_mobile_test_navigation(&writer,1,0,0);
	navigation=ipcbus_create_property_writer(bus,path,"NavigationState",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(navigation<0)goto out;
	shell_poll_launcher_requests(&state,now);
	shell_mobile_test_navigation(&writer,2,WM_NAV_ACTION_QUICK,2);
	if(ipcbus_property_set_writer(navigation,&writer)<0)goto written;
	ipcbus_writer_fini(&writer);
	shell_poll_launcher_requests(&state,now+=200U);
	if(state.active_window_id!=1||state.quick_follow_id!=2)goto out;
	shell_mobile_test_scene(&writer);
	scene=ipcbus_create_property_writer(bus,path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(scene<0)goto out;
	shell_poll_launcher_requests(&state,now+1U);
	if(state.active_window_id!=1)goto out;
	shell_poll_launcher_requests(&state,now+=200U);
	if(state.active_window_id!=2||state.active_window_birth!=4||
		state.quick_follow_id)goto out;
	/* A target the list never shows is given up, and a newer command drops it at once. */
	shell_mobile_test_navigation(&writer,3,WM_NAV_ACTION_QUICK,9);
	if(ipcbus_property_set_writer(navigation,&writer)<0)goto written;
	ipcbus_writer_fini(&writer);
	for(unsigned turn=0;turn<60U;turn++)shell_poll_launcher_requests(&state,now+=2000U);
	if(state.quick_follow_id||state.active_window_id!=2)goto out;
	shell_mobile_test_navigation(&writer,4,WM_NAV_ACTION_QUICK,9);
	if(ipcbus_property_set_writer(navigation,&writer)<0)goto written;
	ipcbus_writer_fini(&writer);
	shell_poll_launcher_requests(&state,now+=200U);
	if(state.quick_follow_id!=9)goto out;
	shell_mobile_test_navigation(&writer,5,0,0);
	if(ipcbus_property_set_writer(navigation,&writer)<0)goto written;
	shell_poll_launcher_requests(&state,now+=200U);
	good=!state.quick_follow_id;
written:
	ipcbus_writer_fini(&writer);
out:
	(void)ipcbus_destroy(bus);
	return good;
}

/* An application the shell did not start comes over the home screen, and Home leaves it again. */
static bool shell_mobile_test_enters_foreign_app(void){
	static const char path[]="/desktop/test/foreign-app";
	static shell_state state={
		.wm_path=path,.ui_mode=SHELL_MODE_MOBILE,.mobile_view=SHELL_MOBILE_HOME,
	};
	ipcbus_writer writer;
	int bus,scene;
	bool good=false;
	if((bus=ipcbus_create())<0)return false;
	shell_mobile_test_scene(&writer);
	scene=ipcbus_create_property_writer(bus,path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(scene<0)goto out;
	(void)shell_refresh_tasks(&state);
	if(state.mobile_view!=SHELL_MOBILE_APP||state.active_window_id!=2||
		state.active_window_birth!=4)goto out;
	/* Its window is still seen for a moment on the way home: that is not another one. */
	state.mobile_view=SHELL_MOBILE_HOME;
	(void)shell_refresh_tasks(&state);
	good=state.mobile_view==SHELL_MOBILE_HOME;
out:
	(void)ipcbus_destroy(bus);
	return good;
}

/* A launch of the shell's own came to nothing: what something else opens next is seen all the same. */
static bool shell_mobile_test_follows_after_abort(void){
	static const char path[]="/desktop/test/aborted-launch";
	static shell_state state={
		.wm_path=path,.ui_mode=SHELL_MODE_MOBILE,.mobile_view=SHELL_MOBILE_HOME,
	};
	ipcbus_writer writer;
	int bus,scene;
	bool good=false;
	if((bus=ipcbus_create())<0)return false;
	shell_mobile_test_scene(&writer);
	scene=ipcbus_create_property_writer(bus,path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(scene<0||shell_go_app(&state,0,0,NULL)<0)goto out;
	/* A home screen that is there already, so that it is not built. */
	if(!(state.mobile_home_layer=lv_obj_create(NULL)))goto out;
	state.launch_waiting=true;
	shell_abort_launch(&state,"in a test");
	lv_obj_delete(state.mobile_home_layer);
	state.mobile_home_layer=NULL;
	if(state.mobile_view!=SHELL_MOBILE_HOME)goto out;
	(void)shell_refresh_tasks(&state);
	good=state.mobile_view==SHELL_MOBILE_APP&&state.active_window_id==2;
out:
	(void)ipcbus_destroy(bus);
	return good;
}

static void shell_anim_launch_expand(void*object,int32_t value);

/* Whether the card is as large as the screen now is, with an icon and nothing in motion. */
static bool shell_mobile_test_card_rests(const shell_state*state,bool titled){
	lv_obj_t*card=state->launch_overlay,*icon=state->launch_overlay_icon;
	lv_obj_t*title=state->launch_overlay_title;
	if(!card||!icon||!title!=!titled)return false;
	lv_obj_update_layout(card);
	return lv_obj_get_width(card)==(int32_t)state->width&&
		lv_obj_get_height(card)==(int32_t)state->height&&
		!lv_anim_get(card,NULL)&&!lv_anim_get(icon,NULL)&&(!title||!lv_anim_get(title,NULL))&&
		!lv_obj_get_style_translate_y(icon,LV_PART_MAIN);
}

/* The output turns with a card up: the new one takes over where that would have come to rest. */
static bool shell_mobile_test_turned_card(lv_obj_t*workspace){
	const uint32_t width=shell_main.width,height=shell_main.height,dpi=shell_main.prefs.dpi;
	lv_obj_t*before=shell_main.mobile_workspace;
	bool good=true;
	shell_main.mobile_workspace=workspace;
	shell_main.prefs.dpi=160;
	strcpy(shell_main.launch_program,"/bin/turned");
	for(unsigned titled=0;titled<2U;titled++){
		shell_main.width=300,shell_main.height=200;
		shell_main.launch_waiting=true;
		shell_main.launch_card_shown=false;
		shell_main.launch_origin_valid=!titled;
		shell_main.launch_origin_x=shell_main.launch_origin_y=40;
		shell_main.launch_origin_w=shell_main.launch_origin_h=48;
		shell_show_launch_overlay(&shell_main);
		good=good&&shell_main.launch_overlay&&shell_main.launch_overlay_icon&&(titled?
			lv_anim_get(shell_main.launch_overlay_icon,shell_anim_translate_y):
			lv_anim_get(shell_main.launch_overlay,shell_anim_launch_expand))!=NULL;
		shell_main.launch_origin_valid=false;
		shell_main.width=200,shell_main.height=300;
		shell_show_launch_overlay(&shell_main);
		good=good&&shell_mobile_test_card_rests(&shell_main,titled!=0);
		shell_main.launch_waiting=false;
		shell_hide_launch_overlay(&shell_main);
	}
	shell_main.launch_program[0]=0;
	shell_main.launch_card_shown=false;
	shell_main.width=width,shell_main.height=height;
	shell_main.prefs.dpi=dpi;
	shell_main.mobile_workspace=before;
	return good;
}

/* An open application that has to draw anew is there with its next frame, and not at all once it closed. */
static bool shell_mobile_test_awaits_frame(void){
	static const char path[]="/desktop/test/awaited-frame";
	static shell_state state={
		.wm_path=path,.ui_mode=SHELL_MODE_MOBILE,.mobile_view=SHELL_MOBILE_HOME,
		.launch_program="/bin/awaited",.launch_waiting=true,
		.launch_window_id=2,.launch_window_birth=4,.launch_wait_frame=1,
	};
	ipcbus_writer writer;
	int bus,scene;
	bool good=false;
	if((bus=ipcbus_create())<0)return false;
	shell_mobile_test_scene(&writer);
	scene=ipcbus_create_property_writer(bus,path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(scene<0||shell_go_app(&state,2,4,NULL)<0)goto out;
	(void)shell_refresh_tasks(&state);
	if(!state.launch_waiting)goto out;
	state.launch_wait_frame=0;
	(void)shell_refresh_tasks(&state);
	if(state.launch_waiting||state.launch_window_id||state.active_window_id!=2||
		state.mobile_view!=SHELL_MOBILE_APP)goto out;
	if(!(state.mobile_home_layer=lv_obj_create(NULL)))goto out;
	state.launch_waiting=true;
	state.launch_window_id=state.active_window_id=3;
	(void)shell_refresh_tasks(&state);
	good=!state.launch_waiting&&!state.launch_window_id&&state.mobile_view==SHELL_MOBILE_HOME;
	lv_obj_delete(state.mobile_home_layer);
	state.mobile_home_layer=NULL;
out:
	(void)ipcbus_destroy(bus);
	return good;
}

#ifdef CONFIG_FULL_SELFTEST
/* A tablet's Recents: the menu of a card by key, and the choice of another application beside it. */
static bool shell_mobile_test_task_menu(lv_obj_t*workspace){
	enum{BOTH=WM_WINDOW_FLAG_LAYOUTS|WM_WINDOW_FLAG_SPLITS|WM_WINDOW_FLAG_FLOATS};
	struct wm_window_info tasks[]={
		{.id=1,.birth=1,.width=320,.height=200,.flags=BOTH,.title="First"},
		{.id=2,.birth=2,.width=320,.height=200,.flags=BOTH|WINDOW_STATE_FOCUSED,.title="Second"},
		{.id=3,.birth=3,.width=320,.height=200,.flags=WM_WINDOW_FLAG_LAYOUTS,.title="Third"},
	};
	shell_state*state=&shell_main;
	const char*wm_path=state->wm_path;
	lv_area_t area;
	bool good=false;
	state->wm_path="/desktop/test/no-manager";
	state->ui_mode=SHELL_MODE_MOBILE;
	state->mobile_view=SHELL_MOBILE_TASKS;
	state->width=320;
	state->height=240;
	state->prefs.dpi=160;
	state->mobile_workspace=workspace;
	shell_test_windows=tasks;
	shell_test_window_count=ARRAY_SIZE(tasks);
	shell_test_skip_task_previews=true;
	shell_build_mobile_tasks(state);
	if(shell_task_card_count(state)!=3U)goto out;
	/* What the application cannot do is there, and does nothing. */
	if(!shell_task_menu_open(state,shell_task_card_at(state,2))||
		!lv_obj_has_state(lv_obj_get_child(shell_task_menu_panel(state),SHELL_TASK_MENU_SPLIT),LV_STATE_DISABLED)||
		!lv_obj_has_state(lv_obj_get_child(shell_task_menu_panel(state),SHELL_TASK_MENU_FLOAT),LV_STATE_DISABLED)||
		lv_obj_has_state(lv_obj_get_child(shell_task_menu_panel(state),SHELL_TASK_MENU_CLOSE),LV_STATE_DISABLED)||
		shell_task_menu_run(state,3,3,SHELL_TASK_MENU_SPLIT)==0||errno!=ENOTSUP)goto out;
	shell_nav_back(NULL);
	if(state->task_menu||state->mobile_view!=SHELL_MOBILE_TASKS)goto out;
	/* The keys start at the application in front. */
	if(!shell_tasks_key(state,KEY_COMPOSE)||state->task_menu_id!=2||state->task_menu_item!=SHELL_TASK_MENU_SPLIT||
		!shell_tasks_key(state,KEY_DOWN)||state->task_menu_item!=SHELL_TASK_MENU_FLOAT||
		!shell_tasks_key(state,KEY_UP)||state->task_menu_item!=SHELL_TASK_MENU_SPLIT||
		shell_tasks_key(state,KEY_ESC)||!shell_tasks_key(state,KEY_ENTER))goto out;
	/* The one that was split is at the side, and the others are left to choose from. */
	if(state->task_menu||state->split_source_id!=2||shell_task_card_count(state)!=2U||
		shell_task_card_find(state,2)!=2U||shell_task_menu_open(state,shell_task_card_at(state,0)))goto out;
	if(shell_pick_task(state,3,3)==0||errno!=ENOTSUP||state->split_source_id!=2)goto out;
	shell_nav_back(NULL);
	if(state->split_source_id||shell_task_card_count(state)!=3U||state->active_window_id!=2||
		state->mobile_view!=SHELL_MOBILE_TASKS)goto out;
	/* A split the manager does not make leaves Recents as it was. */
	if(shell_task_menu_run(state,1,1,SHELL_TASK_MENU_SPLIT)<0||state->split_source_id!=1||
		shell_pick_task(state,2,2)==0||state->split_source_id||shell_task_card_count(state)!=3U||
		state->mobile_view!=SHELL_MOBILE_TASKS)goto out;
	/* There is nothing to choose once the application is gone, or is the only one. */
	if(shell_task_menu_run(state,2,2,SHELL_TASK_MENU_SPLIT)<0)goto out;
	/* One that is to get the right side waits there. */
	lv_obj_get_coords(state->mobile_task_grid,&area);
	if(area.x1!=160||area.x2!=319)goto out;
	state->split_right=true;
	shell_refresh_mobile_workspace(state);
	lv_obj_update_layout(state->mobile_tasks_layer);
	lv_obj_get_coords(state->mobile_task_grid,&area);
	if(state->split_source_id!=2||area.x1||area.x2!=159)goto out;
	shell_test_window_count=1;
	shell_refresh_mobile_workspace(state);
	if(state->split_source_id||shell_task_card_count(state)!=1U||
		shell_task_menu_run(state,1,1,SHELL_TASK_MENU_SPLIT)==0||errno!=ENOTSUP)goto out;
	/* A phone's cards have no menu, and leave the keys alone. */
	shell_test_window_count=ARRAY_SIZE(tasks);
	for(size_t index=0;index<ARRAY_SIZE(tasks);index++)tasks[index].flags&=WINDOW_STATE_FOCUSED;
	shell_refresh_mobile_workspace(state);
	good=!shell_task_menu_open(state,shell_task_card_at(state,0))&&!state->task_menu&&
		!shell_tasks_key(state,KEY_DOWN)&&!shell_tasks_key(state,KEY_ENTER);
out:
	shell_clear_mobile_tasks_layer(state);
	state->split_source_id=0;
	state->wm_path=wm_path;
	state->mobile_view=SHELL_MOBILE_HOME;
	shell_test_skip_task_previews=false;
	shell_test_windows=NULL;
	shell_test_window_count=0;
	return good;
}
#endif

unsigned desktop_shell_mobile_production_selftest(void){
	lv_display_t*display;
	lv_obj_t*screen,*workspace,*grid,*content,*extent,*card,*second,*empty;
	lv_obj_t*snap_a,*snap_b;
	unsigned layout_events=0;
	bool task_view_scrolled=false;
	unsigned failures=0;
	if(aux_lv_init()<0)return 1;
	display=lv_display_create(320,240);
	if(!display)return 1;
	screen=lv_display_get_screen_active(display);
	workspace=lv_obj_create(screen);
	grid=lv_obj_create(workspace);
	content=lv_obj_create(grid);
	extent=lv_obj_create(grid);
	card=lv_obj_create(content);
	second=lv_obj_create(content);
	empty=lv_label_create(workspace);
	snap_a=lv_obj_create(grid);
	snap_b=lv_obj_create(grid);
	if(!screen||!workspace||!grid||!content||!extent||!card||!second||
		!empty||!snap_a||!snap_b){
		lv_display_delete(display);
		return 1;
	}
	lv_obj_set_user_data(card,card);
	lv_obj_add_flag(grid,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_add_flag(content,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_add_flag(empty,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_set_size(grid,100,80);
	lv_obj_set_size(content,220,80);
	lv_obj_set_size(extent,220,80);
	lv_obj_remove_flag(content,LV_OBJ_FLAG_SNAPPABLE);
	lv_obj_remove_flag(extent,LV_OBJ_FLAG_SNAPPABLE);
	lv_obj_set_size(card,40,80);
	lv_obj_set_size(second,40,80);
	lv_obj_set_pos(card,0,0);
	lv_obj_set_pos(second,120,0);
	for(lv_obj_t*snap=snap_a;snap;snap=snap==snap_a?snap_b:NULL){
		lv_obj_set_size(snap,40,80);
		lv_obj_set_style_bg_opa(snap,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(snap,0,0);
		lv_obj_add_flag(snap,LV_OBJ_FLAG_SNAPPABLE|LV_OBJ_FLAG_IGNORE_LAYOUT);
		lv_obj_remove_flag(snap,LV_OBJ_FLAG_CLICKABLE);
	}
	lv_obj_set_pos(snap_a,0,0);
	lv_obj_set_pos(snap_b,120,0);
	lv_obj_move_to_index(extent,0);
	shell_main.mobile_workspace=workspace;
	shell_main.mobile_task_grid=grid;
	shell_main.mobile_task_content=content;
	shell_main.mobile_task_empty=empty;
	lv_obj_update_layout(grid);
	if(shell_mobile_tap_target(workspace)!=DESKTOP_SHELL_MOBILE_TAP_WORKSPACE||
		shell_mobile_tap_target(grid)!=DESKTOP_SHELL_MOBILE_TAP_TASK_GRID||
		shell_mobile_tap_target(content)!=DESKTOP_SHELL_MOBILE_TAP_TASK_GRID||
		shell_mobile_tap_target(card)!=DESKTOP_SHELL_MOBILE_TAP_TASK_CARD||
		shell_mobile_tap_target(empty)!=DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL||
		shell_mobile_tap_target(NULL)!=DESKTOP_SHELL_MOBILE_TAP_TASK_GRID||
		!lv_obj_has_flag(grid,LV_OBJ_FLAG_EVENT_BUBBLE)||
		!lv_obj_has_flag(content,LV_OBJ_FLAG_EVENT_BUBBLE)||
		!lv_obj_has_flag(empty,LV_OBJ_FLAG_EVENT_BUBBLE))
		failures|=1U;
	lv_obj_set_scroll_dir(grid,LV_DIR_HOR);
	lv_obj_set_scroll_snap_x(grid,LV_SCROLL_SNAP_CENTER);
	lv_obj_add_event_cb(grid,shell_mobile_test_layout_event,LV_EVENT_LAYOUT_CHANGED,
		&layout_events);
	lv_obj_add_event_cb(content,shell_mobile_test_layout_event,LV_EVENT_LAYOUT_CHANGED,
		&layout_events);
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL_BEGIN,NULL);
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL,NULL);
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL_END,NULL);
	lv_obj_send_event(grid,LV_EVENT_SCROLL_BEGIN,NULL);
	for(int32_t offset=10;offset<=90;offset+=10){
		lv_obj_scroll_to_x(grid,offset,LV_ANIM_OFF);
		lv_obj_update_layout(grid);
	}
	lv_obj_update_snap(grid,LV_ANIM_OFF);
	lv_obj_scroll_to_x(grid,0,LV_ANIM_OFF);
	lv_obj_scroll_to_view(snap_b,LV_ANIM_OFF);
	task_view_scrolled=lv_obj_get_scroll_x(grid)>0;
	lv_obj_send_event(grid,LV_EVENT_SCROLL_END,NULL);
	if(shell_main.mobile_task_scroll.active||
		shell_main.mobile_task_scroll.accessibility_suspended||
		shell_main.mobile_task_scroll.offset_x<0||
		layout_events||
		lv_obj_has_flag(content,LV_OBJ_FLAG_SNAPPABLE)||
		lv_obj_has_flag(extent,LV_OBJ_FLAG_SNAPPABLE)||
		!lv_obj_has_flag(snap_a,LV_OBJ_FLAG_SNAPPABLE)||
		!lv_obj_has_flag(snap_b,LV_OBJ_FLAG_SNAPPABLE)||
		!task_view_scrolled)
		failures|=2U;
	if(!shell_mobile_test_waits_for_reveal())failures|=4U;
	if(!shell_mobile_test_ignores_stale_reveal())failures|=16U;
	{
		shell_state recovery={
			.ui_mode=SHELL_MODE_MOBILE,
			.mobile_view=SHELL_MOBILE_APP,
			.mobile_app_recovery_pending=true,
		};
		if(shell_mobile_should_probe_focused(&recovery))failures|=8U;
		recovery.mobile_app_recovery_pending=false;
		if(!shell_mobile_should_probe_focused(&recovery))failures|=8U;
	}
	if(!shell_mobile_test_app_task_refresh_gate())failures|=64U;
	if(!shell_mobile_test_recents_task_refresh_gate())failures|=128U;
	{
		struct wm_window_info task={.id=73,.birth=91};
		lv_obj_t*task_ref_object=lv_obj_create(workspace);
		shell_task_ref*ref=task_ref_object?
			shell_task_ref_attach(task_ref_object,&task):NULL;
		if(!task_ref_object||!ref||ref->id!=task.id||ref->birth!=task.birth||
			lv_obj_get_user_data(task_ref_object)!=ref)
			failures|=256U;
		if(task_ref_object)lv_obj_delete(task_ref_object);
	}
	if(!shell_mobile_test_follows_quick_switch())failures|=512U;
	if(!shell_mobile_test_enters_foreign_app())failures|=8192U;
	if(!shell_mobile_test_follows_after_abort())failures|=16384U;
	if(!shell_mobile_test_awaits_frame())failures|=32768U;
	if(!shell_mobile_test_turned_card(workspace))failures|=65536U;
	{
		static const struct wm_window_info untitled={
			.id=2,.birth=4,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
		};
		static shell_state follow={.ui_mode=SHELL_MODE_MOBILE,.mobile_view=SHELL_MOBILE_APP};
		if(!shell_follow_quick_switch(&follow,&untitled,1,2)||
			strcmp(follow.active_title,"App"))failures|=1024U;
	}
#ifdef CONFIG_FULL_SELFTEST
	{
		static const struct wm_window_info tasks[]={
			{.id=1,.birth=1,.width=80,.height=80,.flags=WINDOW_STATE_VISIBLE,
				.title="First"},
			{.id=2,.birth=2,.width=80,.height=80,
				.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,.title="Second"},
		};
		shell_test_windows=tasks;
		shell_test_window_count=2;
		shell_test_skip_task_previews=true;
		shell_main.ui_mode=SHELL_MODE_MOBILE;
		shell_main.width=100;
		shell_main.height=80;
		shell_main.prefs.dpi=160;
		shell_main.active_window_id=2;
		shell_main.mobile_workspace=workspace;
		shell_build_mobile_tasks(&shell_main);
		if(!shell_main.mobile_task_grid||
			lv_obj_get_scroll_x(shell_main.mobile_task_grid)<=0)
			failures|=32U;
		/* Neither window has a picture: the second child of each card shows an icon instead. */
		for(int32_t index=0;index<2;index++){
			lv_obj_t*parent=shell_main.mobile_task_content?:shell_main.mobile_task_grid;
			lv_obj_t*row=parent?lv_obj_get_child(parent,index):NULL;
			lv_obj_t*card=row?lv_obj_get_child(row,0):NULL;
			lv_obj_t*box=card?lv_obj_get_child(card,1):NULL;
			if(!box||lv_obj_get_child_count(box)!=1)failures|=2048U;
		}
		shell_test_skip_task_previews=false;
		shell_test_windows=NULL;
		shell_test_window_count=0;
	}
	if(!shell_mobile_test_task_menu(workspace))failures|=131072U;
#endif
	{
		/* The lock screen has the wallpaper behind it, and its gradient again without one. */
		uint32_t pixels[64];
		lv_image_dsc_t picture={
			.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_XRGB8888,.w=8,.h=8,.stride=32},
			.data_size=sizeof(pixels),.data=(const uint8_t*)pixels,
		};
		static shell_state locking;
		shell_lock lock={.root=lv_obj_create(screen)};
		locking.wallpaper_object=lv_image_create(screen);
		memset(pixels,0x40,sizeof(pixels));
		if(shell_lock_backdrop(&locking))failures|=4096U;
		lv_image_set_src(locking.wallpaper_object,&picture);
		shell_lock_set_backdrop(&lock,shell_lock_backdrop(&locking));
		if(!lock.backdrop_image||!lock.backdrop||lv_image_get_src(lock.backdrop)!=lock.backdrop_image||
			lv_obj_get_index(lock.backdrop)||lv_obj_has_flag(lock.backdrop,LV_OBJ_FLAG_HIDDEN)||
			lv_obj_has_flag(lock.backdrop,LV_OBJ_FLAG_CLICKABLE))failures|=4096U;
		locking.prefs.theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
		shell_lock_set_backdrop(&lock,shell_lock_backdrop(&locking));
		if(lock.backdrop_image||!lock.backdrop||!lv_obj_has_flag(lock.backdrop,LV_OBJ_FLAG_HIDDEN))
			failures|=4096U;
		lv_image_set_src(locking.wallpaper_object,NULL);
	}
	shell_main.mobile_workspace=NULL;
	shell_main.mobile_task_grid=NULL;
	shell_main.mobile_task_content=NULL;
	shell_main.mobile_task_empty=NULL;
	shell_main.mobile_task_scroll=(desktop_shell_mobile_scroll_state){0};
	lv_display_delete(display);
	return failures;
}

static int shell_minimize_active(shell_state*state){
	uint32_t id;
	if(!state){errno=EINVAL;return -1;}
	if(!(id=state->active_window_id))return 0;
	if(gui_wm_client_minimize(state->wm_path,id,state->active_window_birth)<0)return -1;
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
		state->wm_path,state->active_window_id,state->active_window_birth
	);
}

static int shell_snap_active(shell_state*state,bool right){
	if(!state){errno=EINVAL;return -1;}
	if(!state->active_window_id)return 0;
	if(right)return gui_wm_client_snap_right(
		state->wm_path,state->active_window_id,state->active_window_birth
	);
	return gui_wm_client_snap_left(
		state->wm_path,state->active_window_id,state->active_window_birth
	);
}

static int shell_restore_or_minimize_active(shell_state*state){
	uint32_t id;
	bool minimized;
	if(!state){errno=EINVAL;return -1;}
	if(!(id=state->active_window_id))return 0;
	if(gui_wm_client_restore_or_minimize(
		state->wm_path,id,state->active_window_birth,&minimized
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
	if (shell_main.ime.visible) {
		(void)gui_wm_client_ime_request(shell_main.wm_path, false);
		(void)gui_wm_client_ime_hide(shell_main.wm_path, 0);
		shell_ime_hide(&shell_main.ime);
		if (shell_main.mobile_view == SHELL_MOBILE_HOME &&
		    shell_main.search_field) {
			lv_obj_remove_state(shell_main.search_field,
					    LV_STATE_FOCUSED);
			(void)shell_present_blit(shell_main.window);
		}
		return;
	}
	if (shell_main.mobile_view == SHELL_MOBILE_HOME) {
		uint64_t target_birth = 0;
		uint32_t target_id = shell_handheld_focused_window(&shell_main, &target_birth);

		if (target_id && gui_wm_client_send_key(
			shell_main.wm_path, target_id, target_birth, KEY_BACK, true
		) == 0) {
			(void)gui_wm_client_send_key(
				shell_main.wm_path, target_id, target_birth, KEY_BACK, false
			);
		}
		return;
	}
	/*
	 * Back is the application's first, as on Android: it goes back a step
	 * inside itself, or goes to the background, and the shell follows it home.
	 */
	if (shell_main.mobile_view == SHELL_MOBILE_APP) {
		uint64_t target_birth = 0;
		uint32_t target_id;

		shell_flush_recents_cleanup(&shell_main);
		if (shell_mobile_should_probe_focused(&shell_main))
			(void)shell_mobile_app_gone(&shell_main);
		target_id = shell_handheld_focused_window(&shell_main, &target_birth);
		if (!target_id) {
			target_id = shell_main.active_window_id;
			target_birth = shell_main.active_window_birth;
		}
		if (target_id && gui_wm_client_send_key(
			shell_main.wm_path, target_id, target_birth, KEY_BACK, true
		) == 0) {
			(void)gui_wm_client_send_key(
				shell_main.wm_path, target_id, target_birth, KEY_BACK, false
			);
			return;
		}
		shell_go_home_immediate(&shell_main);
		return;
	}
	if(shell_main.mobile_view==SHELL_MOBILE_TASKS){
		if(shell_main.mobile_tasks_exiting)return;
		if(shell_main.task_menu){
			shell_task_menu_close(&shell_main);
			return;
		}
		if(shell_main.split_source_id){
			shell_split_cancel(&shell_main);
			return;
		}
		if(shell_main.recents_origin_window_id&&shell_main.recents_origin_window_birth){
			uint32_t id=shell_main.recents_origin_window_id;
			uint64_t birth=shell_main.recents_origin_window_birth;
			if(shell_activate_task_id(id,birth,NULL)==0)return;
			shell_main.recents_origin_window_id=0;
			shell_main.recents_origin_window_birth=0;
		}
		shell_go_home(&shell_main);
		return;
	}
}

static void shell_nav_home(lv_event_t*event){
	(void)event;
	if(shell_main.ui_mode==SHELL_MODE_MOBILE)shell_go_home(&shell_main);
}

static void shell_nav_tasks(lv_event_t*event){
	desktop_shell_mobile_recents_action action;
	bool from_app;
	(void)event;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	if(shell_main.mobile_view==SHELL_MOBILE_TASKS&&shell_main.mobile_tasks_exiting)return;
	if(desktop_shell_mobile_navigation_recents_tap(
		&shell_main.mobile_navigation,
		shell_main.mobile_view==SHELL_MOBILE_TASKS,shell_now_ms(),&action
	)<0)return;
	if(action==DESKTOP_SHELL_MOBILE_RECENTS_CLOSE){
		shell_nav_back(NULL);
		return;
	}
	if(action==DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS){
		if(shell_cycle_mobile_previous(&shell_main)<0)
			fprintf(stderr,"desktop-shell: switch previous task: %s\n",strerror(errno));
		return;
	}
	if(shell_is_handheld(&shell_main))shell_handheld_neutralize_inputs(&shell_main);
	shell_close_shade_immediate(&shell_main);
	shell_main.recents_cleanup_due_ms=0;
	shell_main.app_activate_grace_until_ms=0;
	if(shell_main.mobile_view==SHELL_MOBILE_APP&&!shell_main.active_window_id)
		(void)shell_mobile_app_gone(&shell_main);
	from_app=shell_main.mobile_view==SHELL_MOBILE_APP&&shell_main.active_window_id!=0;
	shell_main.recents_origin_window_id=from_app?shell_main.active_window_id:0;
	shell_main.recents_origin_window_birth=from_app?shell_main.active_window_birth:0;
	shell_main.mobile_tasks_from_app=from_app;
	shell_main.split_source_id=shell_main.split_asked_id;
	shell_main.split_source_birth=shell_main.split_asked_birth;
	if(shell_push_view(&shell_main,SHELL_MOBILE_TASKS)<0){
		fprintf(stderr,"desktop-shell: mobile history: %s\n",strerror(errno));
		return;
	}
	shell_main.mobile_tasks_enter_anim=true;
	shell_refresh_mobile_workspace(&shell_main);
	if (from_app && shell_motion_enabled(&shell_main))
		shell_main.wm_transition_quiet_until_ms = shell_now_ms() + 260U;
	if(from_app||!lv_anim_count_running())
		(void)shell_present_blit(shell_main.window);
	if(from_app&&shell_main.mobile_tasks_active_w&&shell_main.mobile_tasks_active_h){
		if(gui_wm_client_show_recents(
			shell_main.wm_path,shell_main.mobile_tasks_active_x,
			shell_main.mobile_tasks_active_y,shell_main.mobile_tasks_active_w,
			shell_main.mobile_tasks_active_h
		)<0)fprintf(stderr,"desktop-shell: show recents: %s\n",strerror(errno));
	}else if(gui_wm_client_show_desktop(shell_main.wm_path)<0){
		fprintf(stderr,"desktop-shell: show task switcher: %s\n",strerror(errno));
	}
	shell_show_late_preview(&shell_main);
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
	return desktop_shell_keyboard_char_for_key(code,state->shift_pressed,value);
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
	size_t selection,page,dock_count=0;
	bool mobile_home;
	if(!state)return 0;
	mobile_home=state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_HOME;
	if(state->car_mode){
		if(!desktop_shell_car_input_allowed(
			true,state->mobile_view==SHELL_MOBILE_HOME,
			DESKTOP_SHELL_CAR_INPUT_KEY,state->ctrl_pressed,
			state->alt_pressed,state->meta_pressed
		))
			return 0;
	}else if(!mobile_home&&
		(state->ui_mode!=SHELL_MODE_DESKTOP||!state->launcher_open))return 0;
	if(state->ctrl_pressed||state->alt_pressed||state->meta_pressed)return 0;
	if(code==KEY_ENTER||code==KEY_KPENTER){
		selection=shell_launcher_selected_app(state);
		if(selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX&&mobile_home&&
			state->search_query_length&&state->apps.filtered_count)
			selection=state->apps.filtered[0];
		if(selection<state->apps.count)shell_start_app(state->apps.items[selection].program);
		return 1;
	}
	if(code==KEY_HOME){
		selection=state->apps.filtered_count?0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else if(code==KEY_END){
		selection=state->apps.filtered_count?
			state->apps.filtered_count-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else if(mobile_home){
		if(!shell_mobile_selection_move(
			state,state->launcher_selection,code,&selection
		))return 0;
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
	page=state->launcher_layout.page.page;
	if(selection<state->apps.filtered_count&&state->launcher_layout.page.capacity){
		if(mobile_home&&!state->search_query_length)
			dock_count=state->launcher_layout.dock_count;
		page=selection<dock_count?0:
			(selection-dock_count)/state->launcher_layout.page.capacity;
		if(page!=state->launcher_layout.page.page)state->launcher_page=page;
	}
	if(mobile_home){
		if(state->car_mode&&page==state->launcher_layout.page.page)
			shell_refresh_car_selection(state);
		else
			shell_refresh_mobile_workspace(state);
		(void)shell_present_blit(state->window);
	}else shell_launcher_needs_refresh=true;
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
			state->dock_count,page->capacity,requested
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
		if(state->desktop_shortcut_selection<state->dock_count)
			shell_start_app(state->apps.items[state->desktop_shortcut_selection].program);
		return 1;
	}
	if(code==KEY_HOME){
		selection=state->dock_count?0:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else if(code==KEY_END){
		selection=state->dock_count?
			state->dock_count-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	}else{
		switch(code){
		case KEY_LEFT:direction=DESKTOP_SHELL_KEYBOARD_GRID_LEFT;break;
		case KEY_RIGHT:direction=DESKTOP_SHELL_KEYBOARD_GRID_RIGHT;break;
		case KEY_UP:direction=DESKTOP_SHELL_KEYBOARD_GRID_UP;break;
		case KEY_DOWN:direction=DESKTOP_SHELL_KEYBOARD_GRID_DOWN;break;
		default:return 0;
		}
		selection=desktop_shell_keyboard_grid_move(
			state->desktop_shortcut_selection,state->dock_count,
			state->desktop_shortcut_layout.rows,
			DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,direction
		);
	}
	state->desktop_shortcut_selection=selection;
	shell_desktop_shortcuts_dirty=true;
	if(selection<state->dock_count&&state->desktop_shortcut_layout.page.capacity){
		page=selection/state->desktop_shortcut_layout.page.capacity;
		if(page!=state->desktop_shortcut_layout.page.page){
			state->desktop_shortcut_page=page;
			state->desktop_shortcut_rebuild=true;
		}
	}
	shell_chrome_dirty=true;
	return 1;
}

static int shell_cycle_window(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0,first=SIZE_MAX,current=SIZE_MAX,next=SIZE_MAX;
	uint32_t desktop;
	if(!state){errno=EINVAL;return -1;}
	desktop=shell_active_desktop_id(state);
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		const char*title=windows[index].title;
		if(!title[0]||windows[index].desktop_id!=desktop)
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
		if(title[0]&&windows[index].desktop_id==desktop){
			next=index;
			break;
		}
	}
	if(next==SIZE_MAX){
		free(windows);
		return 0;
	}
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS)
		shell_set_recents_origin_for_window(state,windows[next].id,windows[next].birth);
	if(gui_wm_client_activate(state->wm_path,windows[next].id,windows[next].birth)<0){
		free(windows);
		return -1;
	}
	state->active_window_id=windows[next].id;
	state->active_window_birth=windows[next].birth;
	state->task_page_follow_active=true;
	strncpy(state->active_title,windows[next].title,sizeof(state->active_title)-1);
	state->active_title[sizeof(state->active_title)-1]=0;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS)
		if(shell_go_app(state,state->active_window_id,state->active_window_birth,state->active_title)<0){
			free(windows);
			return -1;
		}
	free(windows);
	return 0;
}

static int shell_cycle_mobile_previous(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint32_t id=0;
	uint64_t birth=0;
	char title[WINDOW_TITLE_MAX]="App";
	if(!state){errno=EINVAL;return -1;}
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return -1;
	if(desktop_shell_mobile_navigation_previous_task(
		&state->mobile_mru,state->active_window_id,state->active_window_birth,
		windows,count,&id,&birth
	)<=0){
		free(windows);
		return shell_cycle_window(state);
	}
	for(size_t index=0;index<count;index++)
		if(windows[index].id==id&&windows[index].birth==birth){
			snprintf(title,sizeof(title),"%s",
				windows[index].title[0]?windows[index].title:"App");
			break;
		}
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS)
		shell_set_recents_origin_for_window(state,id,birth);
	if(gui_wm_client_activate(state->wm_path,id,birth)<0){
		free(windows);
		return -1;
	}
	state->active_window_id=id;
	state->active_window_birth=birth;
	snprintf(state->active_title,sizeof(state->active_title),"%s",title);
	(void)desktop_shell_mobile_mru_note(&state->mobile_mru,id,birth);
	state->task_page_follow_active=true;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS)
		if(shell_go_app(state,id,birth,title)<0){
			free(windows);
			return -1;
		}
	free(windows);
	return 0;
}

static int shell_handle_key(shell_state*state,uint16_t code,int32_t value){
	bool pressed=value!=0;
	bool edge=desktop_shell_handheld_is_press_edge(value);
	aux_lv_window*input_window;
	desktop_shell_handheld_event handheld_event;
	bool restricted;
	if(!state||value<0||value>2){errno=EINVAL;return -1;}
	restricted=shell_restricted(state);
	if(pressed&&!restricted&&state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_HOME&&
		!state->mobile_keyboard_focus_visible&&
		(code==KEY_LEFT||code==KEY_RIGHT||code==KEY_UP||code==KEY_DOWN||
		 code==KEY_TAB||code==KEY_HOME||code==KEY_END||
		 code==KEY_PAGEUP||code==KEY_PAGEDOWN||
		 code==BTN_DPAD_LEFT||code==BTN_DPAD_RIGHT||
		 code==BTN_DPAD_UP||code==BTN_DPAD_DOWN)){
		state->mobile_keyboard_focus_visible=true;
		shell_refresh_mobile_workspace(state);
	}
	if(state->touchpad_wm_path&&desktop_shell_touchpad_escape_key(code,value)){
		shell_touchpad_stop(state,NULL,false);
		return 0;
	}
	input_window=state->window;
	if(state->locked&&state->lock.window)input_window=state->lock.window;
	else if(state->session_menu.active&&state->session_menu.window)
		input_window=state->session_menu.window;
	else if(state->ime.visible&&state->ime.window)input_window=state->ime.window;
	else if(state->handheld_overlay_window&&
		state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE)
		input_window=state->handheld_overlay_window;
	else if(state->shade_overlay&&state->shade_window)
		input_window=state->shade_window;
	if(shell_is_handheld(state)&&
		!desktop_shell_handheld_paused_key_allowed(&state->handheld,code))
		return 0;
	if(shell_is_handheld(state)&&state->mobile_view==SHELL_MOBILE_APP&&
		!state->shade_open&&!state->launcher_open&&
		!state->session_menu.active&&!state->locked&&!state->ime.visible&&
		(code==BTN_DPAD_LEFT||code==BTN_DPAD_RIGHT||code==BTN_DPAD_UP||
		 code==BTN_DPAD_DOWN||code==BTN_SOUTH)){
		uint64_t birth;
		uint32_t target=shell_handheld_focused_window(state,&birth);
		if(target&&gui_wm_client_send_key(state->wm_path,target,birth,code,pressed)==0)
			return 0;
	}
	if(shell_is_handheld(state)&&desktop_shell_handheld_map_input(
		&state->handheld,EV_KEY,code,value,&handheld_event)>0){
		/* The lock screen keeps its focus moves. */
		if(restricted&&(!state->locked||!state->lock.window||
			handheld_event.action==DESKTOP_SHELL_HANDHELD_ACTION_BACK||
			handheld_event.action==DESKTOP_SHELL_HANDHELD_ACTION_HOME||
			handheld_event.action==DESKTOP_SHELL_HANDHELD_ACTION_MENU||
			handheld_event.action==DESKTOP_SHELL_HANDHELD_ACTION_PAUSE))return 0;
		switch(handheld_event.action){
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT:
			aux_lv_window_inject_key(input_window,KEY_LEFT,value);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_RIGHT:
			aux_lv_window_inject_key(input_window,KEY_RIGHT,value);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP:
			aux_lv_window_inject_key(input_window,KEY_UP,value);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_DOWN:
			aux_lv_window_inject_key(input_window,KEY_DOWN,value);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_ACTIVATE:
			aux_lv_window_inject_key(input_window,KEY_ENTER,value);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_BACK:
			if(edge)shell_nav_back(NULL);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_HOME:
			if(edge)shell_nav_home(NULL);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_MENU:
			if(edge)shell_set_shade_open(state,!state->shade_open);
			return 0;
		case DESKTOP_SHELL_HANDHELD_ACTION_PAUSE:
			if(edge){
				if(state->handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE){
					if(desktop_shell_handheld_pause(
						&state->handheld,shell_handheld_pause_ui,state
					)<0)return -1;
				}else if(desktop_shell_handheld_resume(
					&state->handheld,shell_handheld_restore,state
				)<0)
					return -1;
				shell_refresh_handheld_overlay(state);
				(void)aux_lv_window_present(state->window);
			}
			return 0;
		default:break;
		}
	}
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
	if(restricted)return 0;
	if(value==1){
		if(code==KEY_Q&&state->ctrl_pressed&&state->alt_pressed){
			state->running=false;
			shell_stopping=1;
			return 0;
		}
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->alt_pressed){
			if(code==KEY_F4){
				if(!state->active_window_id)return 0;
				return shell_close_task_id(state,state->active_window_id,state->active_window_birth);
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
		if(shell_tasks_key(state,code))return 0;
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
			}else if(state->desktop_shortcut_selection<state->dock_count){
				state->desktop_shortcut_selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
				shell_desktop_shortcuts_dirty=true;
				shell_chrome_dirty=true;
			}
			return 0;
		}
		if(shell_desktop_shortcut_page_key(state,code))return 0;
		if(shell_launcher_page_key(state,code))return 0;
		if(shell_launcher_selection_key(state,code))return 0;
		if(state->ui_mode==SHELL_MODE_DESKTOP&&state->launcher_open&&
			shell_search_key(state,code))return 0;
		if(shell_desktop_shortcut_selection_key(state,code))return 0;
		if(state->ui_mode==SHELL_MODE_MOBILE&&
			desktop_shell_car_input_allowed(
				state->car_mode,state->mobile_view==SHELL_MOBILE_HOME,
				DESKTOP_SHELL_CAR_INPUT_SEARCH,false,false,false
			)&&
			shell_search_key(state,code))return 0;
	}
	return 0;
}

static int shell_evdev_key(void*opaque,uint16_t code,int32_t value){
	shell_state*state=opaque;
	gui_watch_focus_action action=GUI_WATCH_FOCUS_NONE;
	if(state&&state->touchpad_wm_path&&desktop_shell_touchpad_escape_key(code,value)){
		shell_touchpad_stop(state,NULL,false);
		return 0;
	}
	if(state&&shell_restricted(state))return shell_handle_key(state,code,value);
	if(state&&state->session_menu.active&&state->session_menu.window){
		if(value==1&&(code==KEY_ESC||code==KEY_BACK))
			shell_session_menu_cancel(&state->session_menu);
		else aux_lv_window_inject_key(state->session_menu.window,code,value);
		return 0;
	}
	if(state&&state->watch_mode&&state->watch_buttons&&
		gui_watch_focus_action_for_key(
			state->prefs.watch_input,code,value,&action
		)==0){
		if(value==1&&action==GUI_WATCH_FOCUS_BACK){shell_nav_back(NULL);return 0;}
		if(value==1&&action==GUI_WATCH_FOCUS_HOME){shell_nav_home(NULL);return 0;}
		if(value==1&&action==GUI_WATCH_FOCUS_TASKS){shell_nav_tasks(NULL);return 0;}
		aux_lv_window_inject_key(state->window,code,value);
		return 0;
	}
	return shell_handle_key(state,code,value);
}

static uint64_t shell_handheld_next_input_sequence(shell_state*state);

static uint64_t shell_evdev_timestamp_ms(const struct input_event*event){
	uint64_t seconds,milliseconds;
	if(!event||event->input_event_sec<0||event->input_event_usec<0)return 0;
	seconds=(uint64_t)event->input_event_sec;
	if(seconds>UINT64_MAX/1000U)return 0;
	milliseconds=seconds*1000U+(uint64_t)event->input_event_usec/1000U;
	return milliseconds;
}

static int shell_handheld_send_input(
	shell_state*state,aux_lv_evdev*input,uint32_t window_id,uint32_t source_kind,
	uint16_t type,uint16_t code,int32_t value,uint64_t timestamp,uint64_t sequence
){
	if(!state||!input||!window_id){errno=EINVAL;return -1;}
	return gui_wm_client_send_input(
		state->wm_path,window_id,source_kind,input->device_id.bustype,
		input->device_id.vendor,input->device_id.product,input->device_id.version,
		type,code,value,timestamp,sequence
	);
}

static uint64_t shell_handheld_next_input_sequence(shell_state*state){
	state->handheld.input_sequence=
		state->handheld.input_sequence+1U?:1U;
	return state->handheld.input_sequence;
}

static bool shell_evdev_bit(const uint8_t*bits,unsigned code){
	return bits&&(bits[code/8U]&(uint8_t)(1U<<(code%8U)))!=0;
}

static void shell_handheld_neutralize_controller(
	shell_state*state,aux_lv_evdev*input
){
	uint32_t window_id;
	if(!state||!input||!input->is_gamepad)return;
	window_id=input->forwarded_gamepad_window_id;
	if(window_id){
		for(unsigned code=0;code<=KEY_MAX;code++)
			if(shell_evdev_bit(input->gamepad_keys,code)){
				desktop_shell_handheld_event event;
				int mapped=desktop_shell_handheld_map_input(
					&state->handheld,EV_KEY,(uint16_t)code,0,&event
				);
				if(mapped>0&&(
					event.action==DESKTOP_SHELL_HANDHELD_ACTION_HOME||
					event.action==DESKTOP_SHELL_HANDHELD_ACTION_MENU||
					event.action==DESKTOP_SHELL_HANDHELD_ACTION_PAUSE
				))continue;
				uint64_t sequence=shell_handheld_next_input_sequence(state);
				if(shell_handheld_send_input(
					state,input,window_id,WINDOW_INPUT_SOURCE_GAMEPAD,EV_KEY,
					(uint16_t)code,0,shell_now_ms(),sequence
				)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)
					fprintf(stderr,"desktop-shell: release controller key: %s\n",strerror(errno));
			}
		for(unsigned code=0;code<=ABS_MAX;code++)
			if(shell_evdev_bit(input->gamepad_axes,code)){
				uint64_t sequence=shell_handheld_next_input_sequence(state);
				if(shell_handheld_send_input(
					state,input,window_id,WINDOW_INPUT_SOURCE_GAMEPAD,EV_ABS,
					(uint16_t)code,input->gamepad_axis_neutral[code],shell_now_ms(),
					sequence
				)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)
					fprintf(stderr,"desktop-shell: neutralize controller axis: %s\n",strerror(errno));
			}
		{
			uint64_t sequence=shell_handheld_next_input_sequence(state);
		if(shell_handheld_send_input(
			state,input,window_id,WINDOW_INPUT_SOURCE_GAMEPAD,EV_SYN,SYN_REPORT,
			0,shell_now_ms(),sequence
		)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)
			fprintf(stderr,"desktop-shell: finish controller reset: %s\n",strerror(errno));
		}
	}
	input->forwarded_gamepad_window_id=0;
	memset(input->gamepad_keys,0,sizeof(input->gamepad_keys));
	memset(input->gamepad_axes,0,sizeof(input->gamepad_axes));
	memset(input->gamepad_axis_values,0,sizeof(input->gamepad_axis_values));
}

static bool shell_evdev_is_touch_input(
	aux_lv_evdev*input,const struct input_event*event
){
	if(!input->is_touchscreen)return false;
	if(desktop_shell_handheld_is_touch_code(event->type,event->code)&&
		event->type!=EV_SYN)input->touch_frame_active=true;
	if(event->type==EV_SYN&&input->touch_frame_active){
		if(event->code==SYN_REPORT||event->code==SYN_DROPPED)
			input->touch_frame_active=false;
		return true;
	}
	return desktop_shell_handheld_is_touch_code(event->type,event->code);
}

static int shell_evdev_event(
	void*opaque,aux_lv_evdev*input,const struct input_event*raw
){
	shell_state*state=opaque;
	desktop_shell_touchpad_event touchpad_events[DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS];
	desktop_shell_handheld_event event;
	desktop_shell_handheld_route route;
	size_t touchpad_count;
	bool touch,controller,app_focused;
	uint32_t source_kind;
	uint64_t timestamp;
	int mapped,routed;
	if(!state||!input||!raw)return 0;
	if(state->touchpad_wm_path&&state->touchpad_kernel_grabbed&&
		input->is_touchscreen){
		routed=desktop_shell_touchpad_feed(
			&state->touchpad,raw,touchpad_events,
			ARRAY_SIZE(touchpad_events),&touchpad_count
		);
		if(routed<0)return -1;
		if(routed>0){
			for(size_t index=0;index<touchpad_count;index++){
				timestamp=shell_evdev_timestamp_ms(raw);
				if(!timestamp)timestamp=shell_now_ms();
				if(gui_wm_client_send_input(
					state->touchpad_wm_path,WINDOW_UAPI_ID_AUTO,
					WINDOW_INPUT_SOURCE_TOUCHPAD,input->device_id.bustype,
					input->device_id.vendor,input->device_id.product,
					input->device_id.version,touchpad_events[index].type,
					touchpad_events[index].code,touchpad_events[index].value,
					timestamp,shell_handheld_next_input_sequence(state)
				)<0){
					shell_touchpad_stop(state,input,true);
					return 1;
				}
				desktop_shell_touchpad_event_sent(
					&state->touchpad,&touchpad_events[index]
				);
			}
			return 1;
		}
	}
	if(!shell_is_handheld(state))return 0;
	touch=shell_evdev_is_touch_input(input,raw);
	/* Side keys may share a touchscreen node; route those through shell semantics. */
	controller=(input->is_gamepad||(!touch&&raw->type==EV_KEY))&&!touch;
	if(!touch&&!controller)return 0;
	app_focused=state->mobile_view==SHELL_MOBILE_APP&&state->active_window_id&&
		!state->shade_open&&!state->launcher_open&&!state->session_menu.active&&
		!state->locked&&!state->ime.visible;
	if(desktop_shell_handheld_route_input(
		&state->handheld,raw->type,raw->code,raw->value,controller,touch,
		app_focused,&route,&event
	)<0)return -1;
	if(route==DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW){
		uint32_t target=desktop_shell_handheld_input_target(
			shell_handheld_focused_window(state,NULL),state->active_window_id
		);
		if(!target)return 1;
		source_kind=input->is_gamepad?WINDOW_INPUT_SOURCE_GAMEPAD:
			WINDOW_INPUT_SOURCE_TOUCHSCREEN;
		timestamp=shell_evdev_timestamp_ms(raw);
		if(shell_handheld_send_input(
			state,input,target,source_kind,raw->type,raw->code,
			raw->value,timestamp,shell_handheld_next_input_sequence(state)
		)<0){
			if(errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)return -1;
		}else if(controller)
			input->forwarded_gamepad_window_id=target;
		else input->forwarded_touch_window_id=target;
		return 1;
	}
	if(touch)return route==DESKTOP_SHELL_HANDHELD_ROUTE_POINTER?0:1;
	if(route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL&&raw->type==EV_KEY){
		if(shell_handle_key(state,raw->code,raw->value)<0)return -1;
		return 1;
	}
	if(route==DESKTOP_SHELL_HANDHELD_ROUTE_SHELL&&raw->type==EV_ABS){
		aux_lv_window*keys=state->locked?state->lock.window:shell_kiosk_set(state)?NULL:state->window;
		if(!keys)return 1;
		if(raw->value==0&&(raw->code==ABS_HAT0X||raw->code==ABS_HAT0Y)){
			if(raw->code==ABS_HAT0X){
			aux_lv_window_inject_key(keys,KEY_LEFT,0);
			aux_lv_window_inject_key(keys,KEY_RIGHT,0);
		}else{
			aux_lv_window_inject_key(keys,KEY_UP,0);
			aux_lv_window_inject_key(keys,KEY_DOWN,0);
		}
		return 1;
	}
		mapped=desktop_shell_handheld_map_input(
			&state->handheld,raw->type,raw->code,raw->value,&event
		);
		if(mapped<0)return -1;
		if(mapped>0)switch(event.action){
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT:
			aux_lv_window_inject_key(keys,KEY_LEFT,raw->value?1:0);return 1;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_RIGHT:
			aux_lv_window_inject_key(keys,KEY_RIGHT,raw->value?1:0);return 1;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP:
			aux_lv_window_inject_key(keys,KEY_UP,raw->value?1:0);return 1;
		case DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_DOWN:
			aux_lv_window_inject_key(keys,KEY_DOWN,raw->value?1:0);return 1;
		default:break;
		}
	}
	return controller?1:0;
}

struct shell_handheld_focus_wait{
	shell_state*state;
	int bus;
};

static void shell_handheld_focus_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	(void)bus;(void)subscription;(void)message;(void)userdata;
}

static uint64_t shell_handheld_focus_now(void*opaque){
	(void)opaque;
	return shell_now_ms();
}

static int shell_handheld_focus_window(
	void*opaque,uint32_t id,uint64_t birth,bool*found,bool*focused
){
	struct shell_handheld_focus_wait*wait=opaque;
	struct wm_window_info*windows=NULL;
	size_t count=0;
	*found=false;
	*focused=false;
	if(shell_list_windows(wait->state->wm_path,&windows,&count)<0)return -1;
	for(size_t index=0;index<count;index++){
		const struct wm_window_info*window=&windows[index];
		if(window->id!=id||window->birth!=birth)continue;
		*found=true;
		*focused=(window->flags&WINDOW_STATE_FOCUSED)!=0;
		break;
	}
	free(windows);
	return 0;
}

static int shell_handheld_focus_wait_event(void*opaque,uint64_t timeout_ms){
	struct shell_handheld_focus_wait*wait=opaque;
	return ipcbus_poll(wait->bus,(int)timeout_ms);
}

static int shell_wait_handheld_focus(shell_state*state,uint32_t id,uint64_t birth){
	static const desktop_shell_handheld_focus_wait_ops ops={
		.now_ms=shell_handheld_focus_now,
		.window_state=shell_handheld_focus_window,
		.wait_event=shell_handheld_focus_wait_event,
	};
	struct shell_handheld_focus_wait wait={.state=state,.bus=-1};
	int watch,result,saved;
	if(!state||!id||!birth){errno=EINVAL;return -1;}
	if((wait.bus=gui_bus())<0)return -1;
	if((watch=gui_wm_client_watch(
		state->wm_path,shell_handheld_focus_changed,NULL
	))<0)return -1;
	result=desktop_shell_handheld_wait_focus(&ops,&wait,id,birth,5000);
	saved=errno;
	(void)ipcbus_close(watch);
	errno=saved;
	return result;
}

/* The desktop smoke path drives a real app window through the handheld route. */
static int shell_run_handheld_exercise(shell_state*state){
	aux_lv_evdev input={
		.fd=-1,.is_gamepad=true,.device_id={.bustype=3,.vendor=1,.product=1,.version=1},
	};
	struct input_event event={0};
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint32_t app=0;
	uint64_t app_birth=0;
	bool fullscreen=false;
	if(!state||!shell_is_handheld(state)||!state->window){errno=EINVAL;return -1;}
	for(unsigned attempt=0;attempt<200&&!state->wm_attached;attempt++){
		shell_attach_wm(state,shell_now_ms());
		if(!state->wm_attached)usleep(25000);
	}
	if(!state->wm_attached){errno=EACCES;return -1;}
	if(desktop_shell_handheld_set_controller(&state->handheld,true)<0)return -1;
	input.event_handler=shell_evdev_event;
	input.event_handler_opaque=state;
	shell_start_app_mode("/bin/calculator",true);
	for(unsigned attempt=0;attempt<200&&!app;attempt++){
		if(windows){free(windows);windows=NULL;}
		if(shell_list_windows(state->wm_path,&windows,&count)==0)
			for(size_t index=0;index<count;index++){
				const struct wm_window_info*window=&windows[index];
				if(window->title[0]&&!shell_is_shell_surface(window->title)&&
					(window->flags&WINDOW_STATE_VISIBLE)&&
					!strcmp(window->title,"Calculator")){
					app=window->id;
					app_birth=window->birth;
					break;
				}
			}
		if(!app)usleep(25000);
	}
	if(windows)free(windows),windows=NULL;
	if(!app){errno=ENOENT;return -1;}
	for(unsigned attempt=0;attempt<200&&!fullscreen;attempt++){
		if(windows){free(windows);windows=NULL;}
		if(shell_list_windows(state->wm_path,&windows,&count)==0)
			for(size_t index=0;index<count;index++)
				if(windows[index].id==app&&windows[index].birth==app_birth&&
					windows[index].x==0&&windows[index].y==0&&
					windows[index].width==state->width&&windows[index].height==state->height){
					fullscreen=true;
					break;
				}
		if(!fullscreen)usleep(25000);
	}
	if(windows)free(windows);
	if(!fullscreen){errno=EPROTO;return -1;}
	if(shell_wait_handheld_focus(state,app,app_birth)<0)return -1;
	state->mobile_view=SHELL_MOBILE_APP;
	state->active_window_id=app;
	event.type=EV_KEY;event.code=BTN_DPAD_LEFT;event.value=1;
	if(shell_evdev_event(state,&input,&event)!=1){errno=EIO;return -1;}
	if(input.forwarded_gamepad_window_id!=app){errno=EIO;return -1;}
	event.value=0;
	if(shell_evdev_event(state,&input,&event)!=1){errno=EIO;return -1;}
	event.code=BTN_SOUTH;event.value=1;
	if(shell_evdev_event(state,&input,&event)!=1){errno=EIO;return -1;}
	event.value=0;
	if(shell_evdev_event(state,&input,&event)!=1){errno=EIO;return -1;}
	if(desktop_shell_handheld_pause(
		&state->handheld,shell_handheld_pause_ui,state
	)<0)return -1;
	shell_refresh_handheld_overlay(state);
	if(state->handheld.phase!=DESKTOP_SHELL_HANDHELD_PAUSED){errno=EIO;return -1;}
	if(desktop_shell_handheld_resume(
		&state->handheld,shell_handheld_restore,state
	)<0)return -1;
	shell_refresh_handheld_overlay(state);
	if(state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE){errno=EIO;return -1;}
	if(!state->handheld_lifecycle_ok){errno=EPROTO;return -1;}
	fprintf(stderr,"desktop-shell: HANDHELD_EXERCISE_OK app=1 input=1 fullscreen=1 pause=1 paused=1 resume=1 lifecycle=1 ack=1\n");
	return 0;
}

static void shell_search_focus(lv_event_t *event)
{
	uint64_t now;

	(void)event;
	if (!shell_main.window || shell_main.ui_mode != SHELL_MODE_MOBILE)
		return;
	if (gui_wm_client_ime_show(shell_main.wm_path,
				   aux_lv_window_id(shell_main.window)) == 0 &&
	    shell_ensure_ime(&shell_main) == 0) {
		now = shell_now_ms();
		shell_main.ime_poll_after_ms = 0;
		shell_ime_set_terminal(&shell_main.ime, false);
		shell_place_ime(&shell_main);
		shell_ime_show(&shell_main.ime, aux_lv_window_id(shell_main.window), 0);
		(void)now;
	}
}

static void shell_search_defocus(lv_event_t*event){
	(void)event;
	(void)gui_wm_client_ime_hide(shell_main.wm_path,0);
}

typedef enum shell_nav_glyph{
	SHELL_NAV_GLYPH_BACK,
	SHELL_NAV_GLYPH_HOME,
	SHELL_NAV_GLYPH_TASKS,
}shell_nav_glyph;

/*
 * Android's three keys: a back arrow, a ring for home and a rounded square
 * for recents, drawn bare on the bar with a round highlight while pressed.
 */
static lv_obj_t*shell_create_nav_button(lv_obj_t*parent,shell_nav_glyph glyph,lv_event_cb_t cb){
	uint32_t dpi=shell_main.prefs.dpi;
	lv_obj_t*btn=lv_button_create(parent);
	lv_obj_t*mark;
	int32_t width=(int32_t)shell_prefs_scale(SHELL_MOBILE_NAV_BUTTON_WIDTH,dpi);
	lv_obj_set_size(btn,width,LV_PCT(100));
	lv_obj_set_style_radius(btn,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_border_width(btn,0,0);
	lv_obj_set_style_shadow_width(btn,0,0);
	lv_obj_set_style_pad_all(btn,0,0);
	lv_obj_set_style_bg_opa(btn,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(btn,lv_color_white(),LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(btn,LV_OPA_20,LV_STATE_PRESSED);
	shell_harden_chrome(btn);
	if(glyph==SHELL_NAV_GLYPH_BACK){
		mark=lv_label_create(btn);
		aux_lv_label_setup_ttf(mark,aux_lv_font_large(),0,LV_SYMBOL_LEFT);
	}else{
		int32_t size=(int32_t)shell_prefs_scale(glyph==SHELL_NAV_GLYPH_HOME?18U:15U,dpi);
		mark=lv_obj_create(btn);
		lv_obj_set_size(mark,size,size);
		lv_obj_set_style_bg_opa(mark,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(mark,(int32_t)shell_prefs_scale(2U,dpi),0);
		lv_obj_set_style_radius(
			mark,glyph==SHELL_NAV_GLYPH_HOME?LV_RADIUS_CIRCLE:(int32_t)shell_prefs_scale(3U,dpi),0
		);
		lv_obj_set_style_pad_all(mark,0,0);
		lv_obj_clear_flag(mark,LV_OBJ_FLAG_CLICKABLE);
	}
	lv_obj_center(mark);
	lv_obj_add_event_cb(btn,cb,LV_EVENT_CLICKED,NULL);
	return btn;
}

static lv_obj_t*shell_create_launcher_page_button(
	lv_obj_t*parent,const char*symbol,lv_event_cb_t callback,bool enabled,uint32_t extent
){
	lv_obj_t*button=lv_button_create(parent);
	lv_obj_t*icon=lv_label_create(button);
	lv_obj_set_size(button,(int32_t)extent,(int32_t)extent);
	lv_obj_set_style_bg_color(button,shell_main.theme.surface_alt,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_70,0);
	lv_obj_set_style_bg_color(
		button,lv_color_lighten(shell_main.theme.surface_alt,LV_OPA_10),
		LV_STATE_HOVERED
	);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,LV_STATE_HOVERED);
	lv_obj_set_style_bg_color(button,shell_main.theme.accent,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,LV_OPA_30,LV_STATE_PRESSED);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_radius(button,SHELL_PX(6U),0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_text_color(button,shell_main.theme.foreground,0);
	shell_harden_chrome(button);
	lv_label_set_text(icon,symbol);
	lv_obj_set_style_text_color(icon,shell_main.theme.foreground,0);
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

/* Clear every cached object pointer from the LVGL delete event that invalidates it. */
static void shell_owned_object_deleted(lv_event_t*event){
	shell_state*state=lv_event_get_user_data(event);
	lv_obj_t*object=lv_event_get_target(event);
	if(!state||!object)return;
	if(state->mobile_status==object)state->mobile_status=NULL;
	if(state->mobile_nav==object)state->mobile_nav=NULL;
	if(state->mobile_workspace==object)state->mobile_workspace=NULL;
	if(state->mobile_home_snapshot_img==object){
		state->mobile_home_snapshot_img=NULL;
		state->mobile_home_snapshot_restore_pending=false;
	}
	if(state->mobile_home_layer==object){
		state->mobile_home_layer=NULL;
		state->mobile_home_signature_valid=false;
		state->mobile_home_snapshot_valid=false;
		state->mobile_home_snapshot_restore_pending=false;
		state->mobile_app_strip = NULL;
		state->mobile_app_grid=NULL;
		state->mobile_dock=NULL;
		state->mobile_app_previous=NULL;
		state->mobile_app_page=NULL;
		state->mobile_app_next=NULL;
		state->search_field=NULL;
	}
	if(state->mobile_tasks_layer==object){
		state->mobile_tasks_layer=NULL;
		state->mobile_tasks_signature_valid=false;
		state->mobile_task_grid=NULL;
		state->mobile_task_content=NULL;
		state->mobile_task_scroll_extent=NULL;
		state->mobile_task_empty=NULL;
	}
	if(state->mobile_shade==object)state->mobile_shade=NULL;
	if(state->shade_clock==object)state->shade_clock=NULL;
	if(state->shade_panel==object)state->shade_panel=NULL;
	if(state->shade_home==object)state->shade_home=NULL;
	if(state->shade_scrim==object)state->shade_scrim=NULL;
	if(state->launch_overlay==object){
		state->launch_overlay=NULL;
		state->launch_overlay_icon=NULL;
		state->launch_overlay_title=NULL;
	}
}

static void shell_track_owned_object(shell_state*state,lv_obj_t*object){
	if(state&&object)lv_obj_add_event_cb(
		object,shell_owned_object_deleted,LV_EVENT_DELETE,state
	);
}

static void shell_refresh_status_bar(shell_state*state){
	char icons[80];
	char badge[12];
	char battery[32];
	if(!state||!state->status_icons)return;
	shell_battery_text(&state->battery,battery,sizeof(battery));
	snprintf(
		icons,sizeof(icons),"%s%s%s%s%s%s",
		shell_status_wifi_visible(state)?LV_SYMBOL_WIFI " ":"",
		state->bluetooth_present&&state->bluetooth_enabled?LV_SYMBOL_BLUETOOTH " ":"",
		state->prefs.rotation_locked?LV_SYMBOL_LOOP " ":"",
		state->radio_error[0]?LV_SYMBOL_WARNING " ":"",
		battery[0]?"  ":"",battery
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

static void shell_shade_gesture(lv_event_t*event);
static void shell_shade_press_event(lv_event_t*event,bool grab);
static void shell_shade_scrim_clicked(lv_event_t*event);

static void shell_shade_open_settings(lv_event_t *event)
{
	(void)event;
	shell_set_shade_open(&shell_main, false);
	shell_start_app("settings");
}

/* The pull-down panel, sliding from y = 0 with top safe-area clearance. */
static lv_obj_t *shell_create_shade_panel(shell_state *state, lv_obj_t *parent)
{
	uint32_t dpi = state->prefs.dpi;
	uint32_t edge = shell_prefs_scale(SHELL_MOBILE_EDGE, dpi);
	uint32_t safe_top = state->status_h > state->safe_insets.top ?
		state->status_h : state->safe_insets.top;
	uint32_t pad_left = edge > state->safe_insets.left ? edge : state->safe_insets.left;
	uint32_t pad_right = edge > state->safe_insets.right ? edge : state->safe_insets.right;
	lv_obj_t *shade = lv_obj_create(parent);

	lv_obj_set_size(shade, (int32_t)MIN(state->width, shell_prefs_scale(SHELL_MOBILE_SHADE_MAX_WIDTH, dpi)), LV_SIZE_CONTENT);
	lv_obj_set_style_max_height(shade, state->shade_limit, 0);
	lv_obj_align(shade, LV_ALIGN_TOP_MID, 0, -state->shade_limit);
	lv_obj_set_style_bg_color(shade, state->theme.surface, 0);
	/* Opaque: an application's text under it must not read through the tiles. */
	lv_obj_set_style_bg_opa(shade, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(shade, 0, 0);
	lv_obj_set_style_radius(shade, (int32_t)shell_prefs_scale(28, dpi), 0);
	lv_obj_set_style_pad_top(shade, (int32_t)(safe_top + shell_prefs_scale(8U, dpi)), 0);
	lv_obj_set_style_pad_bottom(shade, (int32_t)shell_prefs_scale(10U, dpi), 0);
	lv_obj_set_style_pad_left(shade, (int32_t)pad_left, 0);
	lv_obj_set_style_pad_right(shade, (int32_t)pad_right, 0);
	lv_obj_set_flex_flow(shade, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(shade, (int32_t)shell_prefs_scale(14, dpi), 0);
	lv_obj_set_style_text_color(shade, state->theme.foreground, 0);
	/* A flick on anything in the panel ends at the panel, the first object that does not pass it up. */
	lv_obj_remove_flag(shade, LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_add_event_cb(shade, shell_shade_gesture, LV_EVENT_GESTURE, NULL);
	lv_obj_add_flag(shade, LV_OBJ_FLAG_HIDDEN);
	shell_track_owned_object(state, shade);
	return shade;
}

static lv_obj_t*shell_create_shade_scrim(shell_state*state,lv_obj_t*parent){
	lv_obj_t*scrim=lv_obj_create(parent);
	if(!scrim)return NULL;
	lv_obj_set_size(scrim,(int32_t)state->width,(int32_t)state->height);
	lv_obj_align(scrim,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_set_style_bg_color(scrim,lv_color_black(),0);
	lv_obj_set_style_bg_opa(scrim,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(scrim,0,0);
	lv_obj_set_style_radius(scrim,0,0);
	lv_obj_set_style_pad_all(scrim,0,0);
	lv_obj_add_flag(scrim,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(scrim,shell_shade_scrim_clicked,LV_EVENT_CLICKED,state);
	shell_harden_chrome(scrim);
	shell_track_owned_object(state,scrim);
	return scrim;
}

/*
 * A tap on the dim around the panel closes it; taps on the panel stay with its
 * controls. The window is torn down after its event dispatch, not inside it.
 */
static bool shell_shade_close_pending;

static void shell_shade_scrim_clicked(lv_event_t*event){
	shell_state*state=lv_event_get_user_data(event);
	if(state)shell_set_shade_open(state,false);
}

/* The way a finger lifted from the shade threw it: 1 down, -1 up, 0 for a slow pull, where its place decides. */
static int shell_shade_flick(const shell_state*state,int32_t last_dy){
	if(abs(state->finger_speed)<SHELL_SHADE_FLICK_SPEED||abs(last_dy)<4)return 0;
	return last_dy>0?1:-1;
}

/* Where the finger is on the screen: a local position lags behind the window that moves with the drag. */
static int32_t shell_shade_finger_y(const aux_lv_window*window,lv_indev_t*indev,int32_t window_y){
	int64_t y;
	lv_point_t point;
	if(aux_lv_window_get_global_pointer(window,NULL,&y))return (int32_t)y;
	lv_indev_get_point(indev,&point);
	return point.y+window_y;
}

static void shell_shade_window_drag(lv_event_t*event){
	static bool moved;
	static int32_t start_shade_y,press_screen_y,last_screen_y,last_dy;
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev=lv_indev_active();
	lv_obj_t*target=lv_event_get_target(event);
	lv_obj_t*current=lv_event_get_current_target(event);
	int32_t top = 0, screen_y, y;
	bool is_scrim=lv_event_get_user_data(event)!=NULL;
	const aux_lv_window*window=is_scrim?shell_main.shade_scrim_window:shell_main.shade_window;
	if(!shell_main.mobile_shade||!shell_main.shade_open)return;
	if(target!=current)return;
	if(code==LV_EVENT_PRESSED&&indev){
		shell_cancel_animation(shell_main.mobile_shade);
		start_shade_y=shell_main.shade_overlay?shell_main.shade_y:
			lv_obj_get_y(shell_main.mobile_shade);
		press_screen_y=shell_shade_finger_y(window,indev,is_scrim?0:start_shade_y);
		last_screen_y=press_screen_y;
		last_dy=0;
		moved=false;
	}else if(code==LV_EVENT_PRESSING&&indev){
		screen_y=shell_shade_finger_y(window,indev,is_scrim?0:shell_main.shade_y);
		if(screen_y!=last_screen_y)last_dy=screen_y-last_screen_y;
		last_screen_y=screen_y;
		y=start_shade_y+(screen_y-press_screen_y);
		if(y>top)y=top;
		if(press_screen_y-screen_y>(int32_t)shell_prefs_scale(8U,shell_main.prefs.dpi)||
			screen_y-press_screen_y>(int32_t)shell_prefs_scale(8U,shell_main.prefs.dpi))
			moved=true;
		if(moved)shell_shade_apply_progress(&shell_main,y);
	}else if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
		int32_t cur_y=shell_main.shade_overlay?shell_main.shade_y:
			lv_obj_get_y(shell_main.mobile_shade);
		if(!moved||shell_shade_flick(&shell_main,last_dy)<0||top-cur_y>(int32_t)shell_prefs_scale(28U,shell_main.prefs.dpi)){
			shell_shade_close_pending=true;
			return;
		}
		shell_shade_animate_to(&shell_main,top,false);
	}
}

/*
 * The panel follows a finger pushing its grab strip up. Pushing past a short
 * distance, flicking up, or tapping the strip closes it; short of that it
 * springs back cleanly.
 */
static void shell_shade_grab_event(lv_event_t*event){
	static bool moved;
	static int32_t start_shade_y,press_screen_y,last_screen_y,last_dy;
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev=lv_indev_active();
	int32_t top = 0, screen_y, y;
	const aux_lv_window*window=shell_main.shade_overlay?shell_main.shade_window:shell_main.window;
	if(!shell_main.mobile_shade||!shell_main.shade_open)return;
	if(lv_event_get_target(event)!=lv_event_get_current_target(event))return;
	if(code==LV_EVENT_PRESSED&&indev){
		shell_cancel_animation(shell_main.mobile_shade);
		start_shade_y=shell_main.shade_overlay?shell_main.shade_y:
			lv_obj_get_y(shell_main.mobile_shade);
		press_screen_y=shell_shade_finger_y(window,indev,shell_main.shade_overlay?start_shade_y:0);
		last_screen_y=press_screen_y;
		last_dy=0;
		moved=false;
	}else if(code==LV_EVENT_PRESSING&&indev){
		screen_y=shell_shade_finger_y(window,indev,shell_main.shade_overlay?shell_main.shade_y:0);
		if(screen_y!=last_screen_y)last_dy=screen_y-last_screen_y;
		last_screen_y=screen_y;
		y=start_shade_y+(screen_y-press_screen_y);
		if(y>top)y=top;
		if(top-y>(int32_t)shell_prefs_scale(8U,shell_main.prefs.dpi))moved=true;
		shell_shade_apply_progress(&shell_main,y);
	}else if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST){
		int32_t cur_y=shell_main.shade_overlay?shell_main.shade_y:
			lv_obj_get_y(shell_main.mobile_shade);
		if(shell_shade_flick(&shell_main,last_dy)<0||top-cur_y>(int32_t)shell_prefs_scale(28U,shell_main.prefs.dpi)){
			shell_shade_close_pending=true;
			return;
		}
		shell_shade_animate_to(&shell_main,top,false);
	}else if(code==LV_EVENT_CLICKED&&!moved)shell_shade_close_pending=true;
}

/* A flick up anywhere on the panel, a tile or a card included, puts it away as the grab strip does. */
static void shell_shade_gesture(lv_event_t*event){
	lv_indev_t*indev=lv_indev_active();
	(void)event;
	if(!shell_main.shade_open||shell_main.shade_dragging||!indev||lv_indev_get_gesture_dir(indev)!=LV_DIR_TOP)return;
	/* The finger that flicked must not also press what it lifts from. */
	lv_indev_wait_release(indev);
	shell_shade_close_pending=true;
}

/*
 * An application covers the shell's workspace, and the shade drawn there with
 * it. Over an application the shade opens in a window of its own, raised over
 * everything: a dim across the screen with the panel at the top. A full-screen
 * window and its dim cost far more to make than to show again, so the window
 * is made on the first opening and only hidden after.
 */
/* What did not reach the window is made again by the pull, not tried again until then. */
static void shell_closed_shade_drawn(shell_state*state,bool reached){
	if(reached)return;
	state->shade_stale_signature=state->shade_panel_signature;
	state->shade_stale_drawn=true;
	state->shade_panel_signature_valid=false;
}

/* Draws the panel into its hidden window, so that a pull only has to move it. */
static void shell_paint_closed_shade(shell_state*state){
	int r;
	lv_obj_t*saved_shade=state->mobile_shade;
	state->mobile_shade=state->shade_panel;
	lv_obj_clear_flag(state->shade_panel,LV_OBJ_FLAG_HIDDEN);
	shell_refresh_shade(state);
	lv_obj_set_y(state->shade_panel,0);
	lv_refr_now(lv_obj_get_display(state->shade_panel));
	/* A busy output is no error, but the frame still waits. */
	r=aux_lv_window_present(state->shade_window);
	shell_closed_shade_drawn(state,!r&&!aux_lv_window_needs_present(state->shade_window));
	state->mobile_shade=saved_shade;
}

static int shell_create_shade_window(shell_state*state){
	uint32_t dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT;
	uint32_t panel_w=MIN(state->width,shell_prefs_scale(SHELL_MOBILE_SHADE_MAX_WIDTH,dpi));
	uint32_t panel_h=state->shade_limit>0?(uint32_t)state->shade_limit:state->height;
	uint32_t scrim_h=state->height>state->nav_h?state->height-state->nav_h:state->height;
	struct aux_lv_window_create scrim_opts={
		.output=state->output,
		.width=state->width,
		.height=scrim_h,
		.dpi=dpi,
		.title=SHELL_SHADE_TITLE,
		.role=WINDOW_ROLE_SHELL,
		.decorated=false,
		.disable_keypad = true,
		.disable_cursor = true,
		.no_keyboard_focus = true,
		.transparent = false,
		.partial_flush=false,
		.eink_policy=state->eink_mode,
		.disable_animations=true,
		.start_hidden=true,
		.event_observer=shell_observe_shade_event,
		.event_opaque=state,
	};
	struct aux_lv_window_create options={
		.output=state->output,
		.width=panel_w?:1U,
		.height=panel_h?:1U,
		.dpi=dpi,
		.title=SHELL_SHADE_TITLE,
		.role=WINDOW_ROLE_SHELL,
		.decorated=false,
		.disable_keypad = true,
		.disable_cursor = true,
		.no_keyboard_focus = true,
		.transparent = true,
		.partial_flush=state->eink_mode,
		.eink_policy=state->eink_mode,
		.disable_animations=state->eink_mode,
		.activity=state->watch_mode,
		.start_hidden=true,
		.event_observer=shell_observe_shade_event,
		.event_opaque=state,
	};
	lv_obj_t*screen,*scrim_screen;
	state->shade_window_x=(int32_t)((state->width>panel_w?(state->width-panel_w):0U)/2U);
	state->shade_scrim_opa=0U;
	if(!(state->shade_scrim_window=aux_lv_window_create(&scrim_opts)))return -1;
	if(shell_apply_eink_policy(state->shade_scrim_window,state->eink_mode)<0){
		shell_free_shade_window(state);
		return -1;
	}
	if(!(scrim_screen=(lv_obj_t*)aux_lv_window_screen(state->shade_scrim_window))){
		shell_free_shade_window(state);
		errno=ENODEV;
		return -1;
	}
	lv_obj_set_style_bg_color(scrim_screen,lv_color_black(),0);
	lv_obj_set_style_bg_opa(scrim_screen,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(scrim_screen,0,0);
	lv_obj_set_style_pad_all(scrim_screen,0,0);
	shell_harden_chrome(scrim_screen);
	lv_obj_add_flag(scrim_screen,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(scrim_screen,shell_shade_window_drag,LV_EVENT_ALL,(void*)1);
	lv_refr_now(lv_obj_get_display(scrim_screen));
	/* Only its opacity ever changes: a frame of the slide need not read a screenful of black. */
	(void)aux_lv_window_set_solid(state->shade_scrim_window,&(uint32_t){0xff000000});
	(void)aux_lv_window_present(state->shade_scrim_window);
	(void)gui_window_client_set_opacity(
		aux_lv_window_client(state->shade_scrim_window),0U,++shell_restack_cookie
	);
	if(!(state->shade_window=aux_lv_window_create(&options))){
		shell_free_shade_window(state);
		return -1;
	}
	if(shell_apply_eink_policy(state->shade_window,state->eink_mode)<0){
		shell_free_shade_window(state);
		return -1;
	}
	if(!(screen=(lv_obj_t*)aux_lv_window_screen(state->shade_window))){
		shell_free_shade_window(state);
		errno=ENODEV;
		return -1;
	}
	shell_apply_display_theme(state,screen);
	/* Keep shade_window clear around the rounded panel so shade_scrim_window owns the dim. */
	lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(lv_obj_get_display(screen)),LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	shell_harden_chrome(screen);
	lv_obj_add_flag(screen,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(screen,shell_shade_window_drag,LV_EVENT_ALL,NULL);
	state->shade_panel=shell_create_shade_panel(state,screen);
	if(state->shade_panel)shell_paint_closed_shade(state);
	return 0;
}

static void shell_set_shade_overlay_show(shell_state*state,bool overlay,bool show_now){
	if(overlay==state->shade_overlay)return;
	if(!overlay){
		state->shade_overlay=false;
		state->shade_scrim_opa=0U;
		if(state->shade_home)state->mobile_shade=state->shade_home;
		state->shade_home=NULL;
		if(state->shade_overlay_shown)(void)shell_set_overlay_visible(state->shade_window,false);
		state->shade_overlay_shown=false;
		if(state->shade_window)(void)shell_set_overlay_visible(state->shade_window,false);
		if(state->shade_scrim_window){
			(void)gui_window_client_set_opacity(
				aux_lv_window_client(state->shade_scrim_window),0U,++shell_restack_cookie
			);
			(void)shell_set_overlay_visible(state->shade_scrim_window,false);
		}
		if(state->shade_scrim&&state->shade_open)
			lv_obj_clear_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if(!state->shade_window&&shell_create_shade_window(state)<0){
		fprintf(stderr,"desktop-shell: notification shade window: %s\n",strerror(errno));
		return;
	}
	state->shade_home=state->mobile_shade;
	/* The drag from the status bar pulled out the shell's own panel, under the application. */
	if(state->shade_home)lv_obj_add_flag(state->shade_home,LV_OBJ_FLAG_HIDDEN);
	state->mobile_shade=state->shade_panel;
	state->shade_overlay=true;
	if(state->shade_scrim)lv_obj_add_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
	if(show_now){
		int32_t closed_y=shell_shade_closed_y(state);
		state->shade_y=closed_y;
		state->shade_scrim_opa=0U;
		if(state->shade_scrim_window){
			(void)gui_window_client_set_opacity(
				aux_lv_window_client(state->shade_scrim_window),0U,++shell_restack_cookie
			);
			(void)shell_set_overlay_visible(state->shade_scrim_window,true);
		}
		(void)gui_window_client_move(
			aux_lv_window_client(state->shade_window),state->shade_window_x,
			closed_y,++shell_restack_cookie
		);
		(void)shell_set_overlay_visible(state->shade_window,true);
	}
}

static void shell_set_shade_overlay(shell_state*state,bool overlay){
	shell_set_shade_overlay_show(state,overlay,true);
}

/* A new theme, density or screen size needs a new window. */
static void shell_destroy_shade_window(shell_state*state){
	shell_close_shade_immediate(state);
	shell_free_shade_window(state);
	state->shade_prewarmed=false;
}

static void shell_free_shade_window(shell_state*state){
	if(state->shade_window)aux_lv_window_destroy(state->shade_window);
	if(state->shade_scrim_window)aux_lv_window_destroy(state->shade_scrim_window);
	state->shade_window=NULL;
	state->shade_scrim_window=NULL;
	state->shade_panel=NULL;
	state->shade_signature_valid=false;
	state->shade_panel_signature_valid = false;
	state->shade_scrim_opa=0U;
}

static void shell_shade_set_progress(shell_state*state,int32_t value,bool settled){
	lv_obj_t*panel=state->mobile_shade;
	bool first=!state->shade_progress;
	state->shade_progress=value;
	if(!panel)return;
	/* Over the home screen the dim follows the panel; over an application its window has its own. */
	if(state->shade_scrim&&!state->shade_overlay){
		lv_opa_t dim=(lv_opa_t)(SHELL_SHADE_SCRIM_OPA*value/SHELL_SHADE_PROGRESS);
		if(lv_obj_get_style_opa(state->shade_scrim,0)!=dim)lv_obj_set_style_opa(state->shade_scrim,dim,0);
		if(value)lv_obj_clear_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
	}
	if(!value){
		lv_obj_add_flag(panel,LV_OBJ_FLAG_HIDDEN);
		if(settled&&!state->shade_open)shell_set_shade_overlay(state,false);
		if(settled)(void)shell_publish_accessibility(state);
		return;
	}
	lv_obj_clear_flag(panel,LV_OBJ_FLAG_HIDDEN);
	if(first){lv_obj_update_layout(panel);state->shade_height=lv_obj_get_height(panel)?:1;}
	int64_t distance=(int64_t)state->shade_height+state->status_h;
	int32_t y=(int32_t)((distance*value+SHELL_SHADE_PROGRESS/2)/SHELL_SHADE_PROGRESS-state->shade_height);
	if(lv_obj_get_y(panel)!=y)lv_obj_set_y(panel,y);
	if(state->shade_overlay){
		lv_obj_t*screen=aux_lv_window_screen(state->shade_window);
		lv_opa_t opacity=(lv_opa_t)(LV_OPA_40*value/SHELL_SHADE_PROGRESS);
		if(lv_obj_get_style_bg_opa(screen,0)!=opacity)lv_obj_set_style_bg_opa(screen,opacity,0);
		if(!state->shade_overlay_shown){
			lv_refr_now(lv_obj_get_display(screen));
			if(aux_lv_window_present(state->shade_window)==0)
				state->shade_overlay_shown=shell_set_overlay_visible(state->shade_window,true)==0;
		}
	}
	/* Published once the panel rests, when its open state and the nodes' places are final. */
	if(settled)(void)shell_publish_accessibility(state);
}

static struct gui_motion_key shell_motion_key(const shell_state*state,enum shell_motion_owner owner){
	return (struct gui_motion_key){.owner=owner,.life=state->motion_life[owner],.group=1,.scene=1};
}

static void shell_motion_cancel(shell_state*state,enum shell_motion_owner owner){
	if(state&&state->motion)gui_motion_adapter_cancel(state->motion,shell_motion_key(state,owner));
}

static void shell_motion_snap(shell_state*state,enum shell_motion_owner owner,int32_t value){
	if(owner==SHELL_MOTION_SHADE)shell_shade_set_progress(state,value,true);
	else if(owner==SHELL_MOTION_PAGE&&state->mobile_app_grid)
		lv_obj_set_style_translate_x(state->mobile_app_grid,value,0);
	else if(owner==SHELL_MOTION_TILE&&state->motion_tile)
		lv_obj_set_style_bg_color(state->motion_tile,
			lv_color_mix(state->motion_tile_to,state->motion_tile_from,(uint8_t)value),0);
}

static bool shell_motion_live(void*opaque,uint64_t owner,uint64_t life){
	shell_state*state=opaque;
	if(owner<1||owner>SHELL_MOTION_TILE||state->motion_life[owner]!=life)return false;
	if(owner==SHELL_MOTION_SHADE)return state->mobile_shade!=NULL;
	if(owner==SHELL_MOTION_PAGE)return state->mobile_app_grid!=NULL;
	return state->motion_tile!=NULL;
}

static void shell_motion_apply(void*opaque,uint64_t owner,int32_t value,enum gui_motion_event event){
	shell_state*state=opaque;
	if(event==GUI_MOTION_CANCELLED)return;
	if(owner==SHELL_MOTION_SHADE){
		if(value&&!state->shade_dragging&&!state->shade_overlay&&state->mobile_view==SHELL_MOBILE_APP)
			shell_set_shade_overlay(state,true);
		if(event==GUI_MOTION_DIRECT)state->shade_dirty=true;
		shell_shade_set_progress(state,value,
			event!=GUI_MOTION_SAMPLE&&event!=GUI_MOTION_DIRECT&&!state->shade_dragging);
	}else shell_motion_snap(state,(enum shell_motion_owner)owner,value);
}

static void shell_motion_init(shell_state*state){
	const struct gui_motion_adapter_ops ops={.live=shell_motion_live,.apply=shell_motion_apply};
	state->motion=gui_motion_adapter_create(0,0,&ops,state);
	if(!state->motion)return;
	for(unsigned i=1;i<=SHELL_MOTION_TILE;i++)state->motion_life[i]=gui_motion_adapter_bind(state->motion,i);
}

static void shell_motion_start(shell_state*state,enum shell_motion_owner owner,
	enum gui_motion_token token,int32_t from,int32_t to,uint32_t settle_distance){
	struct gui_motion_action action={
		.key=shell_motion_key(state,owner),.token=token,.from=from,.to=to,
		.settle_distance=settle_distance,
	};
	if(!state->motion||gui_motion_adapter_start(state->motion,&action)<0)
		shell_motion_snap(state,owner,to);
}

static void shell_motion_page(shell_state*state,int direction){
	if(!state->mobile_app_grid)return;
	enum gui_motion_token token=direction>0?GUI_MOTION_PAGE_PUSH:GUI_MOTION_PAGE_POP;
	int32_t offset=(int32_t)shell_prefs_scale(gui_motion_spec(token)->offset_dp,state->prefs.dpi);
	if(lv_obj_get_style_base_dir(state->mobile_app_grid,0)==LV_BASE_DIR_RTL)direction=-direction;
	shell_motion_start(state,SHELL_MOTION_PAGE,token,direction*offset,0,0);
}

static void shell_destroy_fps_overlay(shell_state*state){
	if(!state)return;
	if(state->fps_window)aux_lv_window_destroy(state->fps_window);
	state->fps_window=NULL;
	state->fps_pill=NULL;
	state->fps_label=NULL;
	state->fps_text[0]=0;
	state->fps_poll_after_ms=0;
	state->fps_last_frames_total=0;
	state->fps_self_frames=0;
	state->fps_idle_polls=0;
	state->fps_active_polls=0;
}

static bool shell_resolve_fps_output(shell_state*state,int bus){
	ipcbus_result result={.timeout_ms=100};
	if(!state||bus<0)return false;
	if(state->fps_output_path[0])return true;
	snprintf(state->fps_output_path,sizeof(state->fps_output_path),
		"/kernel/display/output%u",state->output);
	if(ipcbus_read_property(bus,state->fps_output_path,"FrameStats",&result)==0){
		bool ok=result.status==0;
		ipcbus_result_release(bus,&result);
		if(ok)return true;
	}
	state->fps_output_path[0]=0;
	result=(ipcbus_result){.timeout_ms=100};
	if(ipcbus_call_method(bus,"/kernel/display","Outputs",NULL,&result)<0)return false;
	if(result.status==0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_ARRAY){
		size_t n=ipcbus_view_count(result.value);
		for(size_t i=0;i<n;i++){
			ipcbus_view item=ipcbus_view_at(result.value,i);
			const char*path=NULL;
			size_t len=0;
			bool connected=false;
			int64_t id=-1;
			(void)ipcbus_view_bool(ipcbus_view_get(item,"connected"),&connected);
			path=ipcbus_view_string(ipcbus_view_get(item,"path"),&len);
			if(path&&len>0&&len<sizeof(state->fps_output_path)&&(connected||!state->fps_output_path[0])){
				memcpy(state->fps_output_path,path,len);
				state->fps_output_path[len]=0;
				if(connected)break;
			}else if(ipcbus_view_int(ipcbus_view_get(item,"id"),&id)&&id>=0&&
				(connected||!state->fps_output_path[0])){
				snprintf(state->fps_output_path,sizeof(state->fps_output_path),
					"/kernel/display/output%lld",(long long)id);
				if(connected)break;
			}
		}
	}
	ipcbus_result_release(bus,&result);
	return state->fps_output_path[0]!=0;
}

static void shell_present_fps_overlay(shell_state*state,bool present_now){
	lv_display_t*display;
	if(!state||!state->fps_window)return;
	display=(lv_display_t*)aux_lv_window_display(state->fps_window);
	if(display)lv_refr_now(display);
	if(present_now)(void)aux_lv_window_present(state->fps_window);
}

static int shell_create_fps_overlay(shell_state*state){
	lv_group_t*previous_group=lv_group_get_default();
	uint32_t dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT;
	uint32_t pill_w=shell_prefs_scale(168U,dpi);
	uint32_t pill_h=shell_prefs_scale(28U,dpi);
	uint32_t margin=shell_prefs_scale(8U,dpi);
	uint32_t top=state->status_h?state->status_h:state->published_workarea_top;
	int64_t x=state->width>pill_w+margin?(int64_t)(state->width-pill_w-margin):0;
	int64_t y=(int64_t)(top+margin);
	struct aux_lv_window_create options={
		.output=state->output,
		.x=x,
		.y=y,
		.width=pill_w,
		.height=pill_h,
		.dpi=dpi,
		.title=SHELL_FPS_OVERLAY_TITLE,
		.role=WINDOW_ROLE_SHELL,
		.decorated=false,
		.disable_keypad=true,
		.disable_cursor=true,
		.no_input=true,
		.no_keyboard_focus=true,
		.transparent=true,
		.partial_flush=true,
	};
	lv_obj_t*screen,*pill,*label;
	if(state->fps_window)return 0;
	if(!(state->fps_window=aux_lv_window_create(&options))){
		lv_group_set_default(previous_group);
		return -1;
	}
	lv_group_set_default(previous_group);
	if(!(screen=(lv_obj_t*)aux_lv_window_screen(state->fps_window))){
		shell_destroy_fps_overlay(state);
		return -1;
	}
	lv_obj_set_style_bg_opa(
		lv_display_get_layer_bottom(lv_obj_get_display(screen)),
		LV_OPA_TRANSP,0
	);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	lv_obj_set_scrollbar_mode(screen,LV_SCROLLBAR_MODE_OFF);
	pill=lv_obj_create(screen);
	lv_obj_set_size(pill,(int32_t)pill_w,(int32_t)pill_h);
	lv_obj_align(pill,LV_ALIGN_CENTER,0,0);
	lv_obj_set_style_radius(pill,(int32_t)(pill_h/2U),0);
	lv_obj_set_style_bg_color(pill,lv_color_hex(0x0f172a),0);
	lv_obj_set_style_bg_opa(pill,LV_OPA_80,0);
	lv_obj_set_style_border_width(pill,1,0);
	lv_obj_set_style_border_color(pill,lv_color_hex(0x475569),0);
	lv_obj_set_style_border_opa(pill,LV_OPA_70,0);
	lv_obj_set_style_pad_all(pill,0,0);
	lv_obj_set_scrollbar_mode(pill,LV_SCROLLBAR_MODE_OFF);
	label=lv_label_create(pill);
	aux_lv_label_setup_ttf(label,aux_lv_font_small(),0,"0.0 FPS | idle");
	lv_obj_set_style_text_color(label,lv_color_hex(0x94a3b8),0);
	lv_obj_center(label);
	state->fps_pill=pill;
	state->fps_label=label;
	snprintf(state->fps_text,sizeof(state->fps_text),"0.0 FPS | idle");
	shell_present_fps_overlay(state,true);
	state->fps_self_frames=2;
	state->fps_idle_polls=0;
	state->fps_active_polls=0;
	return 0;
}

static void shell_update_fps_overlay(shell_state*state,uint64_t now){
	int bus;
	ipcbus_result result={.timeout_ms=50};
	int64_t fps_millihz=0,fps_x10=0,target_rate=60000,frames_total=0,avg_us=0,jank=0;
	char next_text[48];
	uint32_t color=0x94a3b8;
	if(!state)return;
	if(!state->prefs.show_fps||state->locked){
		if(state->fps_window)shell_destroy_fps_overlay(state);
		return;
	}
	if(state->fps_poll_after_ms&&now<state->fps_poll_after_ms)return;
	if(state->fps_window&&(lv_anim_count_running()>0||state->shade_dragging)){
		state->fps_poll_after_ms=now+200U;
		return;
	}
	if(!state->fps_window){
		if(shell_create_fps_overlay(state)<0){
			state->fps_poll_after_ms=now+1000U;
			return;
		}
		state->fps_poll_after_ms=now+SHELL_FPS_POLL_MS;
		return;
	}
	state->fps_poll_after_ms=now+SHELL_FPS_POLL_MS;
	bus=gui_bus_current();
	if(bus<0||!shell_resolve_fps_output(state,bus))return;
	if(ipcbus_read_property(bus,state->fps_output_path,"FrameStats",&result)<0){
		state->fps_output_path[0]=0;
		return;
	}
	if(result.status!=0){
		ipcbus_result_release(bus,&result);
		state->fps_output_path[0]=0;
		return;
	}
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"fps_millihz"),&fps_millihz);
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"fps_x10"),&fps_x10);
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"target_rate"),&target_rate);
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"frames_total"),&frames_total);
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"avg_frame_us"),&avg_us);
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"jank_frames"),&jank);
	ipcbus_result_release(bus,&result);
	if(target_rate<=0)target_rate=60000;
	uint64_t delta_frames=(uint64_t)frames_total>=state->fps_last_frames_total?
		(uint64_t)frames_total-state->fps_last_frames_total:0;
	bool only_self=delta_frames<=state->fps_self_frames;
	state->fps_last_frames_total=(uint64_t)frames_total;
	state->fps_self_frames=0;
	if(only_self){
		bool flush_completed=state->fps_active_polls>0&&state->fps_idle_polls==0;
		state->fps_active_polls=0;
		if(flush_completed&&fps_x10>0){
			state->fps_idle_polls=1;
		}else{
			if(state->fps_idle_polls<4U)state->fps_idle_polls++;
			if(state->fps_idle_polls<4U)return;
			fps_x10=0;
			fps_millihz=0;
		}
	}else{
		state->fps_idle_polls=0;
		state->fps_active_polls++;
		/* Update at 1 Hz during sustained scrolls so FPS overlay never contends with short bursts. */
		if((state->fps_active_polls&3U)!=0)return;
	}
	if(fps_x10<=0){
		snprintf(next_text,sizeof(next_text),"0.0 FPS | idle");
		color=0x94a3b8;
	}else{
		unsigned tenths=(unsigned)fps_x10;
		unsigned ms_x10=(unsigned)((avg_us+50)/100);
		if(jank>0)
			snprintf(next_text,sizeof(next_text),"%u.%u FPS | %u.%ums!",
				tenths/10U,tenths%10U,ms_x10/10U,ms_x10%10U);
		else
			snprintf(next_text,sizeof(next_text),"%u.%u FPS | %u.%ums",
				tenths/10U,tenths%10U,ms_x10/10U,ms_x10%10U);
		if(fps_millihz*10>=target_rate*9)color=0x4ade80;
		else if(fps_millihz*10>=target_rate*6)color=0xfbbf24;
		else color=0xf87171;
	}
	if(!strcmp(state->fps_text,next_text))return;
	snprintf(state->fps_text,sizeof(state->fps_text),"%s",next_text);
	lv_label_set_text(state->fps_label,state->fps_text);
	lv_obj_set_style_text_color(state->fps_label,lv_color_hex(color),0);
	lv_obj_set_style_border_color(state->fps_pill,lv_color_hex(color),0);
	/* While another surface is animating, upload pixels and piggyback on its next present. */
	shell_present_fps_overlay(state,only_self);
	state->fps_self_frames=only_self?1U:0U;
}

static int32_t shell_shade_panel_height(const shell_state*state){
	int32_t h=0;
	if(!state)return 1;
	if(state->mobile_shade){
		lv_obj_update_layout(state->mobile_shade);
		h=lv_obj_get_height(state->mobile_shade);
	}
	if(h<=0)h=state->shade_height>0?state->shade_height:1;
	if(state->shade_limit>0&&h>state->shade_limit)h=state->shade_limit;
	return h;
}

static int32_t shell_shade_closed_y(const shell_state*state){
	return -shell_shade_panel_height(state);
}

static void shell_shade_apply_progress(shell_state*state,int32_t y){
	int32_t top,bottom,span;
	lv_opa_t opa;
	if(!state||!state->mobile_shade)return;
	top = 0;
	bottom=shell_shade_closed_y(state);
	if(y>top)y=top;
	if(y<bottom)y=bottom;
	state->shade_y=y;
	span=top-bottom;
	opa=span>0?(lv_opa_t)(((int64_t)(y-bottom)*SHELL_SHADE_SCRIM_OPA)/span):0;
	if(state->shade_overlay&&state->shade_window){
		gui_window_client*client=aux_lv_window_client(state->shade_window);
		if (state->shade_scrim_window && opa != state->shade_scrim_opa) {
			state->shade_scrim_opa = opa;
			(void)gui_window_client_set_opacity_deferred(
				aux_lv_window_client(state->shade_scrim_window),
				opa, client != NULL, ++shell_restack_cookie
			);
		}
		if(client)(void)gui_window_client_move(
			client,state->shade_window_x,y,++shell_restack_cookie
		);
		return;
	}
	lv_obj_set_y(state->mobile_shade,y);
	if(state->shade_scrim){
		bool hidden=lv_obj_has_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
		if(opa>0){
			if(hidden)lv_obj_clear_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
		}else if(!hidden){
			lv_obj_add_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
		}
		if(lv_obj_get_style_bg_opa(state->shade_scrim,0)!=opa)
			lv_obj_set_style_bg_opa(state->shade_scrim,opa,0);
	}
}

static void shell_anim_shade_y(void*object,int32_t value){
	if(object&&object==shell_main.mobile_shade)
		shell_shade_apply_progress(&shell_main,value);
	else if(object)lv_obj_set_y(object,value);
}

/* The shade's nodes come and go with it; the main loop publishes them once the panel rests. */
static void shell_shade_nodes_changed(shell_state*state){
	if(state->ui_mode!=SHELL_MODE_MOBILE)return;
	state->accessibility_dirty=true;
	state->accessibility_due_ms=shell_now_ms();
}

static void shell_close_shade_immediate(shell_state*state){
	if(!state)return;
	if(state->shade_open)shell_shade_nodes_changed(state);
	state->shade_open=false;
	state->shade_closing=false;
	state->shade_dragging=false;
	state->shade_drag_moved=false;
	if(state->shade_overlay){
		if(state->mobile_shade)shell_cancel_animation(state->mobile_shade);
		shell_set_shade_overlay(state,false);
		if(state->mobile_shade){
			lv_obj_set_y(state->mobile_shade,shell_shade_closed_y(state));
			lv_obj_add_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
		}
	}else if(state->mobile_shade){
		shell_cancel_animation(state->mobile_shade);
		lv_obj_set_y(state->mobile_shade,shell_shade_closed_y(state));
		lv_obj_add_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
	}
	if(state->shade_scrim){
		shell_cancel_animation(state->shade_scrim);
		lv_obj_set_style_bg_opa(state->shade_scrim,LV_OPA_TRANSP,0);
		lv_obj_add_flag(state->shade_scrim,LV_OBJ_FLAG_HIDDEN);
	}
}

static void shell_shade_close_completed(lv_anim_t*anim){
	shell_state*state=anim?lv_anim_get_user_data(anim):NULL;
	if(!state||state->shade_open)return;
	state->shade_close_done=true;
}

static int32_t shell_anim_path_quad_out(const lv_anim_t*a){
	uint32_t dur=a&&a->duration?a->duration:1U;
	uint32_t t=a&&a->act_time>0?(uint32_t)a->act_time:0U;
	if(!a)return 0;
	if(t>=dur)return a->end_value;
	uint64_t u=((uint64_t)t*1024ULL)/dur;
	uint64_t inv=1024ULL-u;
	uint64_t ease=1024ULL-((inv*inv)>>10);
	int64_t diff=(int64_t)a->end_value-(int64_t)a->start_value;
	return a->start_value+(int32_t)((diff*(int64_t)ease)/1024);
}

static void shell_shade_animate_to(shell_state*state,int32_t target_y,bool closing){
	lv_anim_t anim;
	int32_t cur_y,span,dist;
	uint32_t duration;
	if(!state||!state->mobile_shade)return;
	lv_anim_delete(state->mobile_shade,shell_anim_shade_y);
	cur_y=state->shade_overlay?state->shade_y:lv_obj_get_y(state->mobile_shade);
	span = shell_shade_panel_height(state);
	dist=target_y>=cur_y?target_y-cur_y:cur_y-target_y;
	if(!shell_motion_enabled(state)||dist<=0){
		if(closing)shell_close_shade_immediate(state);
		else shell_shade_apply_progress(state,target_y);
		return;
	}
	if(closing)duration=120U+(uint32_t)((100LL*dist)/(span>0?span:1));
	else duration=140U+(uint32_t)((120LL*dist)/(span>0?span:1));
	lv_anim_init(&anim);
	lv_anim_set_var(&anim,state->mobile_shade);
	lv_anim_set_exec_cb(&anim,shell_anim_shade_y);
	lv_anim_set_values(&anim,cur_y,target_y);
	lv_anim_set_duration(&anim,duration);
	lv_anim_set_path_cb(&anim,shell_anim_path_quad_out);
	lv_anim_set_early_apply(&anim, false);
	if(closing){
		lv_anim_set_user_data(&anim,state);
		lv_anim_set_completed_cb(&anim,shell_shade_close_completed);
	}
	lv_anim_start(&anim);
}

static void shell_set_shade_open(shell_state*state,bool open){
	bool was_visible;
	int32_t prev_y=INT32_MIN;
	int32_t closed_y,panel_h;
	if(!state->mobile_shade||(open&&shell_kiosk_set(state)))return;
	was_visible=state->shade_overlay?true:!lv_obj_has_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
	if(was_visible)prev_y=state->shade_overlay?state->shade_y:lv_obj_get_y(state->mobile_shade);
	shell_shade_nodes_changed(state);
	state->shade_open=open;
	state->shade_dragging=false;
	if(open){
		int32_t start_y;
		bool had_overlay=state->shade_overlay;
		state->shade_closing=false;
		shell_set_shade_overlay_show(state,true,had_overlay);
		/* The shell's own panel stands in where it can be seen, never under an application. */
		if(!state->shade_overlay&&state->mobile_view==SHELL_MOBILE_APP){
			shell_close_shade_immediate(state);
			return;
		}
		if(state->shade_overlay&&!had_overlay)was_visible=false;
		shell_cancel_animation(state->mobile_shade);
		if(state->shade_scrim)shell_cancel_animation(state->shade_scrim);
		bool shade_dirty=false;
		if(lv_obj_has_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN)){
			lv_obj_clear_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
			shade_dirty=true;
		}
		if(shell_refresh_shade(state))shade_dirty=true;
		if(state->shade_overlay&&state->shade_window){
			lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(state->shade_window);
			lv_display_t*disp=screen?lv_obj_get_display(screen):NULL;
			if(lv_obj_get_y(state->mobile_shade)!=0){
				lv_obj_set_y(state->mobile_shade,0);
				shade_dirty=true;
			}
			if(shade_dirty&&disp){
				lv_refr_now(disp);
				(void)aux_lv_window_present(state->shade_window);
			}
		}
		panel_h=shell_shade_panel_height(state);
		closed_y=-panel_h;
		start_y=(was_visible&&prev_y>closed_y)?prev_y:closed_y;
		if (state->shade_overlay && !had_overlay && shell_motion_enabled(state) &&
		    start_y < 0) {
			int32_t first_step = (-start_y) / 12;

			if(first_step<1)first_step=1;
			shell_shade_apply_progress(state,start_y+first_step);
			if(state->shade_scrim_window)
				(void)shell_set_overlay_visible(state->shade_scrim_window,true);
			(void)shell_set_overlay_visible(state->shade_window,true);
		}else{
			shell_shade_apply_progress(state,start_y);
			if(state->shade_overlay&&!had_overlay){
				if(state->shade_scrim_window)
					(void)shell_set_overlay_visible(state->shade_scrim_window,true);
				if(state->shade_window)
					(void)shell_set_overlay_visible(state->shade_window,true);
			}
		}
		shell_shade_animate_to(state, 0, false);
	}else{
		closed_y=shell_shade_closed_y(state);
		if(shell_motion_enabled(state)&&was_visible&&prev_y>closed_y){
			state->shade_closing=true;
			shell_shade_animate_to(state,closed_y,true);
		}else{
			shell_close_shade_immediate(state);
		}
	}
}

static void shell_dismiss_notif(lv_event_t*event){
	uintptr_t index=(uintptr_t)lv_event_get_user_data(event);
	uint32_t id;
	if(!shell_main.shade_open||shell_main.shade_dragging||index>=shell_main.notifications.count)return;
	id=shell_main.notifications.items[index].id;
	if(notification_client_dismiss(
		gui_bus(),shell_main.notification_path,shell_main.output,id
	)<0&&errno!=ENOENT){
		fprintf(stderr,"desktop-shell: dismiss notification: %s\n",strerror(errno));
		return;
	}
	(void)desktop_shell_notification_store_dismiss(&shell_main.notifications,id);
	if(shell_main.watch_mode){
		shell_refresh_mobile_workspace(&shell_main);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static int shell_activate_notification_action(
	shell_state*state,uint32_t id,uint32_t action_index
){
	if(!state||!id||action_index>=NOTIFICATION_ACTION_MAX){errno=EINVAL;return -1;}
	if(notification_client_activate(
		gui_bus(),state->notification_path,state->output,id,action_index
	)<0)return -1;
	if(desktop_shell_notification_store_dismiss(
		&state->notifications,id
	)<0&&errno!=ENOENT)return -1;
	if(state->watch_mode)state->watch_notification_open=false;
	return 0;
}

static void shell_activate_notif_action(lv_event_t*event){
	shell_notification_action_target*target=lv_event_get_user_data(event);
	if(!shell_main.shade_open||shell_main.shade_dragging||!target||!target->id)return;
	if(shell_activate_notification_action(
		&shell_main,target->id,target->action_index
	)<0){
		fprintf(stderr,"desktop-shell: activate notification action: %s\n",strerror(errno));
		return;
	}
	if(shell_main.watch_mode){
		shell_main.watch_notification_open=false;
		shell_refresh_mobile_workspace(&shell_main);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

static void shell_toggle_qs(lv_event_t*event){
	uintptr_t which=(uintptr_t)lv_event_get_user_data(event);
	if(which==SHELL_QUICK_ROTATION){
		if(shell_toggle_rotation_lock(&shell_main)<0){
			fprintf(stderr,"desktop-shell: rotation lock: %s\n",strerror(errno));
			return;
		}
		shell_refresh_status_bar(&shell_main);
		shell_refresh_shade(&shell_main);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	if(shell_toggle_radio(&shell_main,which)<0){
		int saved=errno;
		shell_main.radio_error_kind=which;
		snprintf(shell_main.radio_error,sizeof(shell_main.radio_error),
			"%s",strerror(saved));
		fprintf(stderr,"desktop-shell: radio switch: %s\n",strerror(saved));
		shell_radio_refresh_ui(&shell_main);
		return;
	}
}

/* The window manager holds requested rotations while the preference is on. */
static void shell_publish_rotation_lock(shell_state*state){
	uint32_t window_id;
	uint64_t now=shell_now_ms();
	if(state->rotation_lock_published||!state->window||
		!desktop_shell_backoff_due(&state->rotation_lock_retry,now))return;
	window_id=aux_lv_window_id(state->window);
	if(!window_id||gui_wm_client_set_rotation_lock(
		state->wm_path,window_id,state->prefs.rotation_locked
	)<0){
		desktop_shell_backoff_failed(&state->rotation_lock_retry,now);
		return;
	}
	desktop_shell_backoff_reset(&state->rotation_lock_retry);
	state->rotation_lock_published=true;
}

/* A new preference, a reload or a window manager that came back is sent at once. */
static void shell_rotation_lock_changed(shell_state*state){
	state->rotation_lock_published=false;
	desktop_shell_backoff_reset(&state->rotation_lock_retry);
}

static int shell_toggle_rotation_lock(shell_state*state){
	bool previous=state->prefs.rotation_locked;
	int saved;
	state->prefs.rotation_locked=!previous;
	if(shell_save_prefs(state)<0){
		saved=errno;
		state->prefs.rotation_locked=previous;
		errno=saved;
		return -1;
	}
	shell_rotation_lock_changed(state);
	shell_publish_rotation_lock(state);
	return 0;
}

/* Call on freshly loaded prefs: automatic dpi follows the output, an explicit one is kept. */
static void shell_resolve_dpi(shell_state*state){
	state->dpi_auto=state->prefs.dpi==SHELL_PREFS_DPI_AUTO;
	state->prefs.dpi=gui_tv_resolve_dpi(
		state->mode_set?state->output_mode:state->prefs.mode,
		state->output_features,state->form_factor,state->prefs.dpi,state->output_dpi
	);
	shell_prefs_set_ui_dpi(state->prefs.dpi);
}

/* Save without turning a resolved automatic dpi into a fixed setting. */
static int shell_save_prefs(const shell_state*state){
	shell_prefs stored=state->prefs;
	if(state->dpi_auto)stored.dpi=SHELL_PREFS_DPI_AUTO;
	if(shell_prefs_save(&stored,NULL)<0)return -1;
	return 0;
}

/*
 * Defer rebuilding the shell UI until after LVGL finishes dispatching the click
 * on the shade tile; destroying shade_window mid-event frees the active indev target.
 */
static void shell_cycle_theme(lv_event_t *event)
{
	(void)event;
	if (shell_main.prefs.theme == SHELL_PREFS_THEME_LIGHT)
		shell_main.prefs.theme = SHELL_PREFS_THEME_DARK;
	else
		shell_main.prefs.theme = SHELL_PREFS_THEME_LIGHT;
	snprintf(shell_main.prefs.theme_pack, sizeof(shell_main.prefs.theme_pack),
		 "%s", shell_prefs_theme_pack_default(shell_main.prefs.theme));
	shell_sync_from_prefs(&shell_main);
	(void)shell_save_prefs(&shell_main);
	shell_main.theme_cycle_pending = true;
}

static void shell_apply_pending_theme_cycle(shell_state *state)
{
	shell_mobile_view view;
	size_t depth;
	bool shade_open;

	if (!state || !state->theme_cycle_pending)
		return;
	state->theme_cycle_pending = false;
	view = state->mobile_view;
	depth = state->mobile_history.count;
	shade_open = state->shade_open;
	shell_apply_theme(state);
	if (state->window)
		aux_lv_window_set_dpi(state->window, state->prefs.dpi);
	if (shell_build_ui(state) < 0) {
		state->mobile_view = view;
		state->mobile_history.count = depth;
		return;
	}
	if (state->ui_mode == SHELL_MODE_MOBILE) {
		state->mobile_view = view;
		state->mobile_history.count = depth;
		shell_refresh_mobile_workspace(state);
		shell_set_shade_open(state, shade_open);
	}
	shell_ime_sync_theme(&state->ime);
	shell_place_ime(state);
	shell_destroy_fps_overlay(state);
	(void)shell_present_blit(state->window);
}

static void shell_clear_notifs(lv_event_t*event){
	size_t index=0;
	if(event&&(!shell_main.shade_open||shell_main.shade_dragging))return;
	while(index<shell_main.notifications.count){
		uint32_t id=shell_main.notifications.items[index].id;
		if(notification_client_dismiss(
			gui_bus(),shell_main.notification_path,shell_main.output,id
		)<0&&errno!=ENOENT){
			fprintf(stderr,"desktop-shell: dismiss notification: %s\n",strerror(errno));
			index++;
			continue;
		}
		(void)desktop_shell_notification_store_dismiss(&shell_main.notifications,id);
	}
	if(shell_main.watch_mode){
		shell_main.watch_notification_open=false;
		shell_refresh_mobile_workspace(&shell_main);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	shell_refresh_status_bar(&shell_main);
	shell_refresh_shade(&shell_main);
	(void)shell_present_blit(shell_main.window);
}

/* Theme icons render at the shade's density; the built-in bitmaps are only a fallback. */
static const lv_image_dsc_t*shell_shade_icon(
	shell_state*state,const desktop_shell_notification*item,uint32_t size
){
	const lv_image_dsc_t*icon;
	if(item->icon[0]&&(icon=shell_pool_icon(state,item->icon,size)))return icon;
	if(item->app_icon[0]&&(icon=shell_pool_icon(state,item->app_icon,size)))return icon;
	if(item->app[0]&&(icon=shell_pool_icon(
		state,shell_app_icon_name(state,item->app),size
	)))return icon;
	return shell_icon_for_notification(item->icon,item->app_icon,item->app);
}

static uint64_t shell_shade_state_signature(const shell_state*state){
	uint64_t sig=UINT64_C(1469598103934665603);
	uint32_t bits=(state->wifi_present&&state->wifi_enabled?1U:0U)|
		(state->bluetooth_present&&state->bluetooth_enabled?2U:0U)|
		(state->prefs.rotation_locked?4U:0U)|((uint32_t)state->prefs.theme<<3);
	sig=(sig^bits)*UINT64_C(1099511628211);
	sig=(sig^state->prefs.dpi)*UINT64_C(1099511628211);
	sig=(sig^state->notifications.count)*UINT64_C(1099511628211);
	for(size_t i=0;i<state->notifications.count;i++){
		const desktop_shell_notification*n=&state->notifications.items[i];
		sig=(sig^n->id)*UINT64_C(1099511628211);
		sig=(sig^n->action_count)*UINT64_C(1099511628211);
		for(const char*p=n->title;*p;p++)sig=(sig^(unsigned char)*p)*UINT64_C(1099511628211);
		for(const char*p=n->body;*p;p++)sig=(sig^(unsigned char)*p)*UINT64_C(1099511628211);
	}
	return sig;
}

static bool shell_refresh_shade(shell_state*state){
	lv_obj_t*row,*btn,*label,*list,*grab,*handle;
	uint32_t dpi=state->prefs.dpi;
	uint64_t sig, *cached_sig;
	bool *cached_valid;
	if(!state->mobile_shade)return false;
	if (state->shade_panel && state->mobile_shade == state->shade_panel) {
		cached_sig = &state->shade_panel_signature;
		cached_valid = &state->shade_panel_signature_valid;
	} else {
		cached_sig = &state->shade_signature;
		cached_valid = &state->shade_signature_valid;
	}
	shell_motion_cancel(state,SHELL_MOTION_TILE);
	state->motion_tile=NULL;
	sig=shell_shade_state_signature(state);
	if (*cached_valid && *cached_sig == sig &&
	    lv_obj_get_child_count(state->mobile_shade) > 0)
		return false;
	*cached_sig = sig;
	*cached_valid = true;
	memset(state->shade_quick,0,sizeof(state->shade_quick));
	memset(state->shade_notification_cards,0,sizeof(state->shade_notification_cards));
	memset(state->shade_notification_closes,0,sizeof(state->shade_notification_closes));
	memset(state->shade_notification_actions,0,sizeof(state->shade_notification_actions));
	memset(state->shade_notification_action_targets,0,sizeof(state->shade_notification_action_targets));
	state->shade_clear=NULL;
	state->shade_session=NULL;
	state->shade_clock = NULL;
	shell_clear_children(state->mobile_shade);
	/* Top header: large time and status on left; circular Settings and Power actions on right. */
	{
		lv_obj_t*hdr=lv_obj_create(state->mobile_shade);
		lv_obj_t*left=lv_obj_create(hdr),*right=lv_obj_create(hdr);
		lv_obj_t*clock_lbl,*settings_btn,*power_btn;
		int32_t circle_sz=(int32_t)shell_prefs_scale(40U,dpi);
		lv_obj_set_width(hdr,LV_PCT(100));
		lv_obj_set_height(hdr,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(hdr,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(hdr,0,0);
		lv_obj_set_style_pad_all(hdr,0,0);
		lv_obj_set_flex_flow(hdr,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(hdr,LV_FLEX_ALIGN_SPACE_BETWEEN,
			LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		shell_harden_chrome(hdr);
		lv_obj_set_size(left,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(left,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(left,0,0);
		lv_obj_set_style_pad_all(left,0,0);
		lv_obj_set_flex_flow(left,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(left,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,
			LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(left,(int32_t)shell_prefs_scale(10U,dpi),0);
		shell_harden_chrome(left);
		clock_lbl=lv_label_create(left);
		aux_lv_label_setup_ttf(clock_lbl,aux_lv_font_large(),0,
			shell_clock_text[0]?shell_clock_text:"--:--");
		lv_obj_set_style_text_color(clock_lbl,state->theme.foreground,0);
		state->shade_clock=clock_lbl;
		shell_track_owned_object(state,clock_lbl);
		if(state->status_icons){
			const char*stat_txt=lv_label_get_text(state->status_icons);
			if(stat_txt&&stat_txt[0]){
				lv_obj_t*status=lv_label_create(left);
				aux_lv_label_setup_ttf(status,aux_lv_font_small(),0,stat_txt);
				lv_obj_set_style_text_color(status,state->theme.muted,0);
			}
		}
		lv_obj_set_size(right,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(right,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(right,0,0);
		lv_obj_set_style_pad_all(right,0,0);
		lv_obj_set_flex_flow(right,LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(right,(int32_t)shell_prefs_scale(8U,dpi),0);
		shell_harden_chrome(right);
		settings_btn=lv_button_create(right);
		lv_obj_set_size(settings_btn,circle_sz,circle_sz);
		lv_obj_set_style_radius(settings_btn,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_border_width(settings_btn,0,0);
		lv_obj_set_style_shadow_width(settings_btn,0,0);
		lv_obj_set_style_bg_color(settings_btn,state->theme.surface_alt,0);
		lv_obj_set_style_bg_opa(settings_btn,LV_OPA_COVER,0);
		lv_obj_set_style_text_color(settings_btn,state->theme.foreground,0);
		shell_harden_chrome(settings_btn);
		label=lv_label_create(settings_btn);
		lv_label_set_text(label,LV_SYMBOL_SETTINGS);
		lv_obj_center(label);
		lv_obj_add_event_cb(settings_btn,shell_shade_open_settings,LV_EVENT_CLICKED,NULL);
		power_btn=lv_button_create(right);
		lv_obj_set_size(power_btn,circle_sz,circle_sz);
		lv_obj_set_style_radius(power_btn,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_border_width(power_btn,0,0);
		lv_obj_set_style_shadow_width(power_btn,0,0);
		lv_obj_set_style_bg_color(power_btn,state->theme.surface_alt,0);
		lv_obj_set_style_bg_opa(power_btn,LV_OPA_COVER,0);
		lv_obj_set_style_text_color(power_btn,state->theme.foreground,0);
		shell_harden_chrome(power_btn);
		label=lv_label_create(power_btn);
		lv_label_set_text(label,LV_SYMBOL_POWER);
		lv_obj_center(label);
		lv_obj_add_event_cb(power_btn,shell_show_session_menu_event,LV_EVENT_CLICKED,NULL);
		state->shade_session=power_btn;
		row=lv_obj_create(state->mobile_shade);
		lv_obj_set_width(row,LV_PCT(100));
		lv_obj_set_height(row,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(row,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(row,0,0);
		lv_obj_set_style_pad_all(row,0,0);
		lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(row,(int32_t)shell_prefs_scale(10U,dpi),0);
		{
			static const char*labels[]={N_("WiFi"),N_("Bluetooth"),N_("Rotation lock"),N_("Theme")};
			static const char*symbols[]={LV_SYMBOL_WIFI,LV_SYMBOL_BLUETOOTH,LV_SYMBOL_LOOP,LV_SYMBOL_IMAGE};
			static const uintptr_t ids[]={SHELL_QUICK_WIFI,SHELL_QUICK_BLUETOOTH,SHELL_QUICK_ROTATION,SHELL_QUICK_THEME};
			bool on[]={state->wifi_present&&state->wifi_enabled,
				state->bluetooth_present&&state->bluetooth_enabled,state->prefs.rotation_locked,
				state->prefs.theme==SHELL_PREFS_THEME_LIGHT};
			for(size_t index=0;index<SHELL_QUICK_COUNT;index++){
				if((index==SHELL_QUICK_WIFI&&!state->wifi_present)||
					(index==SHELL_QUICK_BLUETOOTH&&!state->bluetooth_present))continue;
				lv_obj_t*glyph;
				const char*name=index==SHELL_QUICK_THEME?
					(state->prefs.theme==SHELL_PREFS_THEME_LIGHT?N_("Light"):N_("Dark")):labels[index];
				lv_color_t ink=on[index]?state->theme.accent_text:state->theme.foreground;
				btn=lv_button_create(row),state->shade_quick[index]=btn;
				lv_obj_set_flex_grow(btn,1);
				lv_obj_set_height(btn,(int32_t)shell_prefs_scale(72U,dpi));
				lv_obj_set_style_radius(btn,(int32_t)shell_prefs_scale(20U,dpi),0);
				lv_obj_set_style_border_width(btn,0,0);
				lv_obj_set_style_shadow_width(btn,0,0);
				lv_obj_set_style_pad_all(btn,(int32_t)shell_prefs_scale(6U,dpi),0);
				lv_obj_set_style_bg_color(btn,on[index]?state->theme.accent:state->theme.surface_alt,0);
				lv_obj_set_style_bg_opa(btn,LV_OPA_COVER,0);
				lv_obj_set_flex_flow(btn,LV_FLEX_FLOW_COLUMN);
				lv_obj_set_flex_align(btn,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
				lv_obj_set_style_pad_row(btn,(int32_t)shell_prefs_scale(4U,dpi),0);
				shell_harden_chrome(btn);
				glyph=lv_label_create(btn);
				aux_lv_label_setup_ttf(glyph,aux_lv_font_large(),0,symbols[index]);
				lv_obj_set_style_text_color(glyph,ink,0);
				label=lv_label_create(btn);
				aux_lv_label_setup_ttf(label,aux_lv_font_small(),0,_(name));
				lv_obj_set_style_text_color(label,ink,0);
				if(index==SHELL_QUICK_THEME)lv_obj_add_event_cb(btn,shell_cycle_theme,LV_EVENT_CLICKED,NULL);
				else lv_obj_add_event_cb(btn,shell_toggle_qs,LV_EVENT_CLICKED,(void*)ids[index]);
			}
		}
	}
	/* Notifications section header with Clear all pill. */
	{
		lv_obj_t *notif_hdr = lv_obj_create(state->mobile_shade);
		lv_obj_t *sec_lbl;

		lv_obj_set_width(notif_hdr, LV_PCT(100));
		lv_obj_set_height(notif_hdr, LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(notif_hdr, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(notif_hdr, 0, 0);
		lv_obj_set_style_pad_all(notif_hdr, 0, 0);
		lv_obj_set_flex_flow(notif_hdr, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(
			notif_hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER
		);
		shell_harden_chrome(notif_hdr);

		sec_lbl = lv_label_create(notif_hdr);
		aux_lv_label_setup_ttf(sec_lbl, aux_lv_font_small(), 0, _("Notifications"));
		lv_obj_set_style_text_color(sec_lbl, state->theme.muted, 0);

		btn = lv_button_create(notif_hdr);
		lv_obj_set_height(btn, (int32_t)shell_prefs_scale(32U, dpi));
		lv_obj_set_style_pad_hor(btn, (int32_t)shell_prefs_scale(14U, dpi), 0);
		lv_obj_set_style_pad_ver(btn, 0, 0);
		lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		lv_obj_set_style_bg_color(btn, state->theme.surface_alt, 0);
		lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
		lv_obj_set_style_text_color(btn, state->theme.foreground, 0);
		shell_harden_chrome(btn);
		label = lv_label_create(btn);
		aux_lv_label_setup_ttf(label, aux_lv_font_small(), 0, _("Clear all"));
		lv_obj_center(label);
		lv_obj_add_event_cb(btn, shell_clear_notifs, LV_EVENT_CLICKED, NULL);
		if (!state->notifications.count)
			lv_obj_add_state(btn, LV_STATE_DISABLED);
		state->shade_clear = btn;
	}
	list=lv_obj_create(state->mobile_shade);
	lv_obj_set_width(list,LV_PCT(100));
	lv_obj_set_height(list,LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(list,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(list,0,0);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list,(int32_t)shell_prefs_scale(6U,dpi),0);
	state->shade_list=list;
	for(size_t index=0;index<state->notifications.count;index++){
		lv_obj_t*card,*header,*title,*body,*close;
		uint32_t default_action,visible_actions;
		uint32_t icon_size=(uint32_t)shell_prefs_scale(24U,dpi);
		const lv_image_dsc_t*icon=shell_shade_icon(
			state,&state->notifications.items[index],icon_size
		);
		card=lv_obj_create(list);
		state->shade_notification_cards[index]=card;
		lv_obj_set_width(card,LV_PCT(100));
		lv_obj_set_height(card,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_color(card,state->theme.surface_alt,0);
		lv_obj_set_style_border_width(card,0,0);
		lv_obj_set_style_radius(card,(int32_t)shell_prefs_scale(18U,dpi),0);
		lv_obj_set_style_pad_all(card,(int32_t)shell_prefs_scale(12U,dpi),0);
		lv_obj_set_style_pad_row(card,(int32_t)shell_prefs_scale(4U,dpi),0);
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
		lv_obj_set_style_pad_column(header,(int32_t)shell_prefs_scale(8U,dpi),0);
		lv_obj_set_flex_flow(header,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(
			header,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
		if(icon){
			lv_obj_t*image=lv_image_create(header);
			lv_image_set_src(image,icon);
			lv_obj_set_size(image,(int32_t)icon_size,(int32_t)icon_size);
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
			lv_label_set_text(x,LV_SYMBOL_CLOSE);
			lv_obj_set_style_text_color(x,state->theme.muted,0);
			lv_obj_center(x);
		}
		lv_obj_set_size(close,(int32_t)shell_prefs_scale(32U,dpi),(int32_t)shell_prefs_scale(32U,dpi));
		lv_obj_set_style_radius(close,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_bg_opa(close,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(close,0,0);
		lv_obj_set_style_shadow_width(close,0,0);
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
			lv_obj_set_style_pad_column(actions,(int32_t)shell_prefs_scale(6U,dpi),0);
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
				lv_obj_set_height(action_button,(int32_t)shell_prefs_scale(36U,dpi));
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
		lv_label_set_text(empty,_("No notifications"));
		lv_obj_set_style_text_color(empty,state->theme.muted,0);
	}
	lv_obj_add_flag(list,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(list,shell_shade_grab_event,LV_EVENT_ALL,NULL);
	/* Bottom drag handle so a thumb can smoothly pull the shade back up from its lower edge. */
	grab=lv_obj_create(state->mobile_shade);
	handle=lv_obj_create(grab);
	lv_obj_set_size(grab,LV_PCT(100),(int32_t)shell_prefs_scale(28U,dpi));
	lv_obj_set_style_bg_opa(grab,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(grab,0,0);
	lv_obj_set_style_pad_all(grab,0,0);
	shell_harden_chrome(grab);
	lv_obj_add_flag(grab,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(grab,shell_shade_grab_event,LV_EVENT_ALL,NULL);
	lv_obj_set_size(handle,(int32_t)shell_prefs_scale(44U,dpi),(int32_t)shell_prefs_scale(4U,dpi));
	lv_obj_set_style_bg_color(handle,state->theme.muted,0);
	lv_obj_set_style_radius(handle,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_border_width(handle,0,0);
	lv_obj_set_style_pad_all(handle,0,0);
	lv_obj_clear_flag(handle,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_center(handle);
	/* Its height follows the content; the slide in and out goes by what it is now. */
	lv_obj_update_layout(state->mobile_shade);
	state->shade_height=lv_obj_get_height(state->mobile_shade)?:1;
	if(!state->shade_open&&!state->shade_dragging&&!state->shade_closing&&!state->shade_overlay)
		lv_obj_set_y(state->mobile_shade,-state->shade_height);
	return true;
}

/*
 * A notification or a tile that changes while the shade is closed would have
 * the next pull build and draw the whole panel before it moves. True once such
 * a change has held still, for one that keeps changing is not worth drawing.
 */
static bool shell_closed_shade_due(shell_state*state,uint64_t now){
	uint64_t sig;
	bool shown;
	if(state->ui_mode!=SHELL_MODE_MOBILE||state->watch_mode||!state->shade_window||!state->shade_panel||
		state->shade_open||state->shade_closing||state->shade_dragging||state->shade_overlay){
		state->shade_stale_due_ms=0;
		state->shade_stale_dark=state->shade_stale_drawn=false;
		return false;
	}
	sig=shell_shade_state_signature(state);
	shown=state->shade_panel_signature_valid&&state->shade_panel_signature==sig;
	if(shown||(state->shade_stale_drawn&&state->shade_stale_signature==sig)){
		state->shade_stale_due_ms=0;
		state->shade_stale_dark=false;
		state->shade_stale_drawn=!shown;
		return false;
	}
	if(!state->shade_stale_due_ms||state->shade_stale_signature!=sig){
		state->shade_stale_signature=sig;
		state->shade_stale_due_ms=now+SHELL_SHADE_SETTLE_MS;
		state->shade_stale_dark=state->shade_stale_drawn=false;
		return false;
	}
	if(now<state->shade_stale_due_ms)return false;
	if(shell_motion_busy(state)){
		state->shade_stale_due_ms=now+180U;
		return false;
	}
	return true;
}

/*
 * Whether to draw it now. Not under a dark display: nothing is timed until the
 * shell is up for something else and finds it lit. Each change is tried once;
 * what fails is left to the pull.
 */
static bool shell_closed_shade_take(shell_state*state,bool lit){
	state->shade_stale_dark=!lit;
	if(!lit)return false;
	state->shade_stale_due_ms=0;
	state->shade_stale_drawn=true;
	return true;
}

static uint64_t shell_closed_shade_wake(const shell_state*state){
	return state->shade_stale_dark?0:state->shade_stale_due_ms;
}

static void shell_shade_press_event(lv_event_t*event,bool grab){
	shell_state*state=&shell_main;
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev=lv_indev_active();
	lv_point_t point;
	int32_t delta,step_dy;
	(void)state;
	(void)grab;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE||!shell_main.mobile_shade)return;
	indev=lv_indev_active();
	if(code==LV_EVENT_PRESSED){
		if(!indev)return;
		shell_cancel_animation(shell_main.mobile_shade);
		if(shell_main.shade_scrim)shell_cancel_animation(shell_main.shade_scrim);
		lv_indev_get_point(indev,&point);
		shell_main.shade_dragging=true;
		shell_main.shade_drag_moved=false;
		shell_main.shade_press_y=point.y;
		shell_main.shade_drag_last_y=point.y;
		shell_main.shade_drag_last_dy=0;
		return;
	}
	if(code==LV_EVENT_PRESSING&&shell_main.shade_dragging){
		int32_t slop=(int32_t)shell_prefs_scale(6U,shell_main.prefs.dpi);
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		delta=point.y-shell_main.shade_press_y;
		step_dy=point.y-shell_main.shade_drag_last_y;
		if(step_dy!=0)shell_main.shade_drag_last_dy=step_dy;
		shell_main.shade_drag_last_y=point.y;
		if(!shell_main.shade_drag_moved&&(delta>slop||delta<-slop)){
			shell_main.shade_drag_moved=true;
			shell_main.shade_closing=false;
			if(!shell_main.shade_open){
				bool shade_dirty=false;
				shell_set_shade_overlay(&shell_main,true);
				if(lv_obj_has_flag(shell_main.mobile_shade,LV_OBJ_FLAG_HIDDEN)){
					lv_obj_clear_flag(shell_main.mobile_shade,LV_OBJ_FLAG_HIDDEN);
					shade_dirty=true;
				}
				if(shell_refresh_shade(&shell_main))shade_dirty=true;
				if(shell_main.shade_overlay&&shell_main.shade_window){
					lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(shell_main.shade_window);
					lv_display_t*disp=screen?lv_obj_get_display(screen):NULL;
					if(lv_obj_get_y(shell_main.mobile_shade)!=0){
						lv_obj_set_y(shell_main.mobile_shade,0);
						shade_dirty=true;
					}
					if(shade_dirty&&disp){
						lv_refr_now(disp);
						(void)aux_lv_window_present(shell_main.shade_window);
					}
				}
			}
		}
		if(shell_main.shade_drag_moved){
			int32_t panel_h=shell_shade_panel_height(&shell_main);
			int32_t base = shell_main.shade_open ? 0 : -panel_h;
			shell_shade_apply_progress(&shell_main,base+delta);
		}
		return;
	}
	if((code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST)&&shell_main.shade_dragging){
		bool moved=shell_main.shade_drag_moved;
		shell_main.shade_dragging=false;
		if(moved){
			int32_t y=shell_main.shade_overlay?shell_main.shade_y:
				lv_obj_get_y(shell_main.mobile_shade);
			int32_t top = 0;
			int32_t panel_h=shell_shade_panel_height(&shell_main);
			int32_t bottom=-panel_h;
			int32_t pull_min=(int32_t)shell_prefs_scale(96U,shell_main.prefs.dpi);
			int32_t quarter=panel_h/4;
			int32_t open_thresh=bottom+(quarter<pull_min?quarter:pull_min);
			int32_t close_thresh=top-(int32_t)shell_prefs_scale(48U,shell_main.prefs.dpi);
			int flick=shell_shade_flick(&shell_main,shell_main.shade_drag_last_dy);
			bool want_open;
			if(flick)want_open=flick>0;
			else if(shell_main.shade_open)want_open=y>close_thresh;
			else want_open=y>open_thresh;
			shell_set_shade_open(&shell_main,want_open);
		}else if(code==LV_EVENT_PRESS_LOST){
			/* A canceled press still needs to finish the interrupted animation. */
			shell_main.shade_drag_moved=true;
			shell_set_shade_open(&shell_main,shell_main.shade_open);
		}
		return;
	}
	if(code==LV_EVENT_CLICKED&&!shell_main.shade_dragging&&!shell_main.shade_drag_moved){
		shell_set_shade_open(&shell_main,!shell_main.shade_open);
	}
}

static void shell_status_event(lv_event_t*event){
	shell_shade_press_event(event,false);
}

static void shell_gesture_event(lv_event_t*event){
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev;
	lv_point_t point;
	int32_t dx,dy,page;
	if(shell_main.ui_mode!=SHELL_MODE_MOBILE)return;
	if(shell_is_handheld(&shell_main)&&
		!desktop_shell_handheld_shell_gestures_allowed(
			&shell_main.handheld,
			shell_main.mobile_view==SHELL_MOBILE_APP&&shell_main.active_window_id
		)){
		shell_main.dragging_gesture=false;
		shell_main.shade_dragging=false;
		return;
	}
	/* A tap beside an open shade puts it away, as on a phone. */
	if(shell_main.shade_open&&!shell_main.shade_dragging&&code==LV_EVENT_CLICKED){
		shell_set_shade_open(&shell_main,false);
		(void)shell_present_blit(shell_main.window);
		return;
	}
	if(shell_main.shade_open||shell_main.shade_dragging)return;
	if(code==LV_EVENT_CLICKED&&desktop_shell_mobile_navigation_empty_tap(
		shell_main.mobile_view==SHELL_MOBILE_TASKS,
		shell_mobile_tap_target(lv_event_get_target_obj(event))
	)){
		shell_nav_back(NULL);
		return;
	}
	if(shell_main.mobile_view!=SHELL_MOBILE_HOME&&
		shell_main.prefs.nav!=SHELL_PREFS_NAV_GESTURES)return;
	indev=lv_indev_active();
	if(code==LV_EVENT_PRESSED){
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		shell_main.dragging_gesture=true;
		shell_main.home_drag_locked=false;
		shell_main.home_drag_suppress_click=false;
		shell_main.home_drag_dx=0;
		shell_main.press_x=point.x;
		shell_main.press_y=point.y;
		shell_main.press_ms=shell_now_ms();
		if (shell_main.mobile_view == SHELL_MOBILE_HOME && shell_main.mobile_app_strip)
			lv_anim_delete(shell_main.mobile_app_strip, shell_anim_translate_x);
		return;
	}
	if(code==LV_EVENT_PRESSING&&shell_main.dragging_gesture&&
		shell_main.mobile_view==SHELL_MOBILE_HOME){
		int32_t abs_dx,abs_dy,slop;
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		dx=point.x-shell_main.press_x;
		dy=point.y-shell_main.press_y;
		abs_dx=dx<0?-dx:dx;
		abs_dy=dy<0?-dy:dy;
		slop=(int32_t)shell_prefs_scale(12U,shell_main.prefs.dpi);
		if(!shell_main.home_drag_locked&&abs_dx>slop&&abs_dx>abs_dy){
			lv_obj_t*target=lv_event_get_target_obj(event);
			shell_main.home_drag_locked=true;
			if(target)lv_obj_clear_state(target,LV_STATE_PRESSED);
		}
		if (shell_main.home_drag_locked && shell_main.mobile_app_strip) {
			const desktop_shell_launcher_page *lp = &shell_main.launcher_layout.page;
			bool can_turn = (dx < 0 && lp->page + 1U < lp->page_count) ||
					(dx > 0 && lp->page > 0);
			int32_t base_x = -(int32_t)(lp->page * shell_main.home_page_width);
			int32_t visual_dx = can_turn ? dx : dx / 3;

			shell_main.home_drag_dx = visual_dx;
			lv_obj_set_style_translate_x(shell_main.mobile_app_strip,
						     base_x + visual_dx, 0);
		}
		return;
	}
	if(code!=LV_EVENT_RELEASED&&code!=LV_EVENT_PRESS_LOST)return;
	if(!shell_main.dragging_gesture)return;
	{
		bool was_locked=shell_main.home_drag_locked;
		int32_t drag_dx=shell_main.home_drag_dx;
		shell_main.dragging_gesture=false;
		shell_main.home_drag_locked=false;
		shell_main.home_drag_dx=0;
		if(was_locked)shell_main.home_drag_suppress_click=true;
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		dx=point.x-shell_main.press_x;
		dy=point.y-shell_main.press_y;
		/* A sideways swipe across the home screen turns its page live. */
		page=(int32_t)shell_prefs_scale(SHELL_GESTURE_PAGE,shell_main.prefs.dpi);
		if (shell_main.mobile_view == SHELL_MOBILE_HOME && shell_main.mobile_app_strip) {
			const desktop_shell_launcher_page *lp = &shell_main.launcher_layout.page;
			int32_t base_x = -(int32_t)(lp->page * shell_main.home_page_width);
			bool turn = (dx > page || dx < -page) &&
				    (was_locked || (dx > 0 ? dx : -dx) > (dy > 0 ? dy : -dy) * 2);

			if (turn && dx < 0 && lp->page + 1U < lp->page_count) {
				shell_mobile_home_animate_page(&shell_main, lp->page + 1U,
							       base_x + drag_dx);
			} else if (turn && dx > 0 && lp->page > 0) {
				shell_mobile_home_animate_page(&shell_main, lp->page - 1U,
							       base_x + drag_dx);
			} else if (was_locked) {
				shell_start_animation(&shell_main, shell_main.mobile_app_strip,
						      shell_anim_translate_x,
						      base_x + drag_dx, base_x, 150U);
			}
		}
	}
}

/*
 * An application's icon at the tile's size. The theme's icons are pictures
 * of their own and stand bare; only the built-in glyph that stands in when
 * the theme cannot be read sits on a coloured rounded tile. The desktop
 * shortcuts and the mobile home screen share it so one application looks
 * the same in both.
 */
static lv_obj_t*shell_create_icon_tile(
	shell_state*state,lv_obj_t*parent,const char*program,
	uint32_t size,uint32_t image_size
){
	const lv_image_dsc_t*icon=NULL;
	const lv_image_dsc_t*artwork;
	lv_obj_t*tile;
	if(!state||!parent)return NULL;
	if((artwork=shell_pool_icon(state,shell_app_icon_name(state,program),size)))
		icon=artwork,image_size=size;
	else icon=shell_icon_for_program(program);
	if(!(tile=lv_obj_create(parent)))return NULL;
	lv_obj_set_size(tile,(int32_t)size,(int32_t)size);
	lv_obj_set_style_bg_color(
		tile,shell_app_color(program,state->theme.accent),0
	);
	lv_obj_set_style_bg_opa(tile,artwork?LV_OPA_TRANSP:LV_OPA_COVER,0);
	/* A rounded square of the app's own colour, as in the Apps drawer; no outline. */
	lv_obj_set_style_border_width(tile,0,0);
	lv_obj_set_style_radius(tile,SHELL_PX(12U),0);
	lv_obj_set_style_shadow_width(tile,0,0);
	lv_obj_set_style_pad_all(tile,0,0);
	lv_obj_clear_flag(tile,LV_OBJ_FLAG_CLICKABLE);
	shell_harden_chrome(tile);
	if(icon){
		lv_obj_t*image=lv_image_create(tile);
		lv_image_set_src(image,icon);
		lv_obj_set_size(image,(int32_t)image_size,(int32_t)image_size);
		lv_image_set_inner_align(image,LV_IMAGE_ALIGN_CENTER);
		lv_obj_center(image);
		lv_obj_clear_flag(image,LV_OBJ_FLAG_CLICKABLE);
	}else{
		lv_obj_t*glyph=lv_label_create(tile);
		aux_lv_label_setup_ttf(
			glyph,aux_lv_font_normal(),(int32_t)image_size,
			shell_app_glyph(program)
		);
		lv_obj_set_style_text_color(glyph,state->theme.accent_text,0);
		lv_obj_set_style_text_align(glyph,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_center(glyph);
	}
	return tile;
}

/* A clear container for laying out shell chrome over the wallpaper. */
static lv_obj_t*shell_create_mobile_layer(lv_obj_t*parent){
	lv_obj_t*layer=lv_obj_create(parent);
	lv_obj_set_style_bg_opa(layer,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(layer,0,0);
	lv_obj_set_style_radius(layer,0,0);
	lv_obj_set_style_pad_all(layer,0,0);
	/* No theme gap between cells: the cell widths already divide the row. */
	lv_obj_set_style_pad_row(layer,0,0);
	lv_obj_set_style_pad_column(layer,0,0);
	lv_obj_add_flag(layer,LV_OBJ_FLAG_EVENT_BUBBLE);
	shell_harden_chrome(layer);
	return layer;
}

/*
 * One application as a phone lays it out: a rounded icon over its name with
 * nothing behind either, only a soft highlight while it is pressed.
 */
static lv_obj_t*shell_create_mobile_app(
	shell_state*state,lv_obj_t*parent,size_t app_index,uint32_t width,uint32_t height,bool caption
){
	uint32_t dpi=state->car_mode&&state->prefs.dpi<160U?
		160U:state->prefs.dpi;
	const desktop_shell_launcher_app*app=&state->apps.items[app_index];
	int32_t inset=(int32_t)shell_prefs_scale(4U,dpi);
	uint32_t icon_size=shell_prefs_scale(SHELL_MOBILE_ICON_SIZE,dpi);
	uint32_t image_size=shell_prefs_scale(SHELL_MOBILE_ICON_IMAGE_SIZE,dpi);
	lv_obj_t*button=lv_button_create(parent),*tile;
	if(width>inset*2U&&height>inset*2U){
		uint32_t max_icon=MIN(width,height)-(uint32_t)inset*2U;
		if(icon_size>max_icon)icon_size=max_icon;
		if(image_size>icon_size)image_size=icon_size;
	}
	lv_obj_set_size(button,(int32_t)width,(int32_t)height);
	lv_obj_set_style_bg_color(button,lv_color_white(),0);
	lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_20,LV_STATE_PRESSED);
	lv_obj_set_style_outline_color(button,state->theme.accent,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_width(
		button,
		(state->mobile_keyboard_focus_visible||shell_is_handheld(state))?
			SHELL_PX(2U):0,
		LV_STATE_FOCUS_KEY
	);
	lv_obj_set_style_outline_pad(button,SHELL_PX(1U),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_radius(button,(int32_t)shell_prefs_scale(SHELL_MOBILE_ICON_RADIUS+4U,dpi),0);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_pad_all(button,inset,0);
	lv_obj_set_style_pad_row(button,(int32_t)shell_prefs_scale(caption?4U:6U,dpi),0);
	lv_obj_set_flex_flow(button,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(
		button,caption?LV_FLEX_ALIGN_START:LV_FLEX_ALIGN_CENTER,
		LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_user_data(button,(void*)(uintptr_t)(app_index+1U));
	/* A swipe that starts on an icon still turns the page. */
	lv_obj_add_flag(button,LV_OBJ_FLAG_EVENT_BUBBLE);
	shell_harden_chrome(button);
	tile=shell_create_icon_tile(
		state,button,app->program,icon_size,image_size
	);
	if(tile){
		lv_obj_set_style_radius(tile,(int32_t)shell_prefs_scale(SHELL_MOBILE_ICON_RADIUS,dpi),0);
		lv_obj_set_style_border_width(tile,0,0);
	}
	if(caption){
		const lv_font_t*font=aux_lv_font_px(12);
		lv_obj_t*label=lv_label_create(button);
		aux_lv_label_setup_ttf(label,font,(int32_t)width-inset*2,desktop_shell_launcher_app_title(app));
		/* Up to two centered lines; top-aligned flex keeps every icon on the same row. */
		lv_obj_set_height(label,lv_font_get_line_height(font)*2);
		lv_obj_set_style_text_line_space(label,0,0);
		lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_text_color(label,shell_mobile_overlay_color(state),0);
	}
	if(app_index==shell_launcher_selected_app(state))
		lv_obj_add_state(button,LV_STATE_FOCUS_KEY);
	lv_obj_add_event_cb(button,shell_launch,LV_EVENT_CLICKED,(void*)app->program);
	return button;
}

static lv_obj_t*shell_create_car_app(
	shell_state*state,lv_obj_t*parent,size_t app_index,
	uint32_t width,uint32_t height
){
	const desktop_shell_launcher_app*app;
	lv_obj_t*button,*tile,*label;
	uint32_t dpi,pad,icon_size;
	if(!state||!parent||app_index>=state->apps.count)return NULL;
	app=&state->apps.items[app_index];
	dpi=state->prefs.dpi<160U?160U:state->prefs.dpi;
	pad=shell_prefs_scale(12U,dpi);
	icon_size=shell_prefs_scale(64U,dpi);
	if(icon_size>height/2U)icon_size=height/2U;
	button=lv_button_create(parent);
	if(!button)return NULL;
	lv_obj_set_size(button,(int32_t)width,(int32_t)height);
	lv_obj_set_style_bg_color(button,state->theme.surface_alt,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
	lv_obj_set_style_bg_color(button,state->theme.accent,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,LV_OPA_40,LV_STATE_PRESSED);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_outline_width(button,shell_prefs_scale(4U,dpi),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_color(button,state->theme.accent,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_pad(button,shell_prefs_scale(3U,dpi),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_radius(button,shell_prefs_scale(18U,dpi),0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_pad_all(button,(int32_t)pad,0);
	lv_obj_set_style_pad_row(button,(int32_t)shell_prefs_scale(8U,dpi),0);
	lv_obj_set_flex_flow(button,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(
		button,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_user_data(button,(void*)(uintptr_t)(app_index+1U));
	shell_harden_chrome(button);
	tile=shell_create_icon_tile(state,button,app->program,icon_size,icon_size);
	if(tile)lv_obj_set_style_radius(tile,shell_prefs_scale(16U,dpi),0);
	label=lv_label_create(button);
	aux_lv_label_setup_ttf(
		label,aux_lv_font_px(28U),(int32_t)(width>pad*2U?width-pad*2U:width),
		desktop_shell_launcher_app_title(app)
	);
	lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_set_style_text_color(label,state->theme.foreground,0);
	shell_harden_chrome(label);
	lv_obj_add_event_cb(button,shell_launch,LV_EVENT_CLICKED,(void*)app->program);
	return button;
}

static void shell_refresh_car_selection(shell_state*state){
	uint32_t count;
	if(!state||!state->mobile_app_grid)return;
	count=lv_obj_get_child_count(state->mobile_app_grid);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*button=lv_obj_get_child(state->mobile_app_grid,(int32_t)index);
		uintptr_t stored=button?((uintptr_t)lv_obj_get_user_data(button)):0;
		size_t app_index=stored?stored-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		if(app_index<state->apps.count&&app_index==shell_launcher_selected_app(state))
			lv_obj_add_state(button,LV_STATE_FOCUS_KEY);
		else if(button)lv_obj_remove_state(button,LV_STATE_FOCUS_KEY);
	}
}

static void shell_refresh_mobile_selection(shell_state*state){
	lv_obj_t*lists[2];
	if(!state)return;
	lists[0]=state->mobile_dock;
	lists[1]=state->mobile_app_grid;
	for(size_t list_index=0;list_index<ARRAY_SIZE(lists);list_index++){
		lv_obj_t*list=lists[list_index];
		if(!list)continue;
		for(uint32_t child_index=0;child_index<lv_obj_get_child_count(list);child_index++){
			lv_obj_t*button=lv_obj_get_child(list,(int32_t)child_index);
			uintptr_t stored=button?(uintptr_t)lv_obj_get_user_data(button):0;
			size_t app_index=stored?stored-1U:DESKTOP_SHELL_KEYBOARD_NO_INDEX;
			if(button&&app_index==shell_launcher_selected_app(state))
				lv_obj_add_state(button,LV_STATE_FOCUS_KEY);
			else if(button)lv_obj_remove_state(button,LV_STATE_FOCUS_KEY);
		}
	}
}

static void shell_update_mobile_pager_dots(shell_state*state){
	uint32_t dpi,count;
	int32_t dot,pill;
	if(!state||!state->mobile_app_page)return;
	dpi=state->prefs.dpi;
	dot=(int32_t)shell_prefs_scale(7U,dpi);
	pill=(int32_t)shell_prefs_scale(18U,dpi);
	count=lv_obj_get_child_count(state->mobile_app_page);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*mark=lv_obj_get_child(state->mobile_app_page,(int32_t)index);
		bool active=index==state->launcher_page;
		if(!mark)continue;
		lv_obj_set_size(mark,active?pill:dot,dot);
		lv_obj_set_style_bg_opa(mark,active?LV_OPA_COVER:LV_OPA_40,0);
	}
}

static void shell_build_car_home(shell_state*state){
	uint32_t dpi,edge,pager_h,workspace_h,layout_h;
	desktop_shell_launcher_page page;
	lv_obj_t*grid;
	bool search_reset;
	if(!state)return;
	dpi=state->prefs.dpi<160U?160U:state->prefs.dpi;
	edge=shell_prefs_scale(24U,dpi);
	workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1U;
	pager_h=shell_prefs_scale(56U,dpi);
	layout_h=workspace_h>pager_h?workspace_h-pager_h:workspace_h;
	state->search_field=NULL;
	state->mobile_dock=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	shell_clear_children(state->mobile_workspace);
	lv_obj_set_style_bg_color(state->mobile_workspace,state->theme.background,0);
	lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_COVER,0);
	search_reset=state->search_query_length>0;
	(void)desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_CAR,DESKTOP_SHELL_LAUNCHER_CAR,
		0,0,state->apps.filtered_count,state->search_query,
		&state->search_query_length,&state->launcher_selection
	);
	if(search_reset&&!state->search_query_length)shell_filter_apps(state);
	state->car_layout=desktop_shell_car_layout_make(
		state->width,layout_h,state->apps.filtered_count,dpi,state->launcher_page
	);
	page=desktop_shell_launcher_page_make(
		state->apps.filtered_count,state->car_layout.capacity?:1U,
		state->car_layout.page
	);
	state->launcher_page=page.page;
	state->launcher_layout=(shell_launcher_layout){
		.page=page,.columns=state->car_layout.columns
	};
	(void)desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_CAR,DESKTOP_SHELL_LAUNCHER_CAR,
		page.first,page.shown,state->apps.filtered_count,state->search_query,
		&state->search_query_length,&state->launcher_selection
	);
	grid=shell_create_mobile_layer(state->mobile_workspace);
	lv_obj_set_size(
		grid,(int32_t)(state->width>edge*2U?state->width-edge*2U:state->width),
		(int32_t)layout_h
	);
	lv_obj_align(grid,LV_ALIGN_TOP_MID,0,0);
	lv_obj_set_style_pad_row(
		grid,(int32_t)state->car_layout.gap_y,0
	);
	lv_obj_set_style_pad_column(grid,(int32_t)state->car_layout.gap_x,0);
	lv_obj_set_flex_flow(grid,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(grid,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER);
	state->mobile_app_grid=grid;
	for(size_t slot=0;slot<page.shown;slot++){
		size_t filtered=state->apps.filtered[page.first+slot];
		(void)shell_create_car_app(
			state,grid,filtered,state->car_layout.cell_width,
			state->car_layout.cell_height
		);
	}
	if(page.paged)shell_build_mobile_pager(
		state,state->mobile_workspace,&page,(int32_t)layout_h,state->width,pager_h
	);
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(state->mobile_workspace);
		aux_lv_label_setup_ttf(empty,aux_lv_font_large(),0,_("No applications"));
		lv_obj_set_style_text_color(empty,state->theme.foreground,0);
		lv_obj_center(empty);
	}
	shell_refresh_car_selection(state);
}

static void shell_mobile_home_animate_page(shell_state *state, size_t target_page, int32_t from_x)
{
	desktop_shell_launcher_page *lp;
	int32_t target_x;
	size_t grid_count;

	if (!state || !state->mobile_app_strip || !state->home_page_width)
		return;
	lp = &state->launcher_layout.page;
	if (target_page >= lp->page_count)
		return;
	grid_count = state->apps.filtered_count > state->launcher_layout.dock_count ?
		state->apps.filtered_count - state->launcher_layout.dock_count : 0U;
	state->launcher_page = target_page;
	lp->page = target_page;
	lp->first = target_page * lp->capacity;
	lp->shown = lp->first < grid_count ?
		MIN(lp->capacity, grid_count - lp->first) : 0U;
	state->mobile_app_grid = lv_obj_get_child(
		state->mobile_app_strip, (int32_t)target_page
	);
	state->launcher_selection = shell_mobile_page_selection(state, target_page);
	shell_refresh_mobile_selection(state);
	shell_update_mobile_pager_dots(state);
	shell_invalidate_mobile_home_snapshot(state);
	state->mobile_home_signature = shell_mobile_home_signature(state);
	state->mobile_home_signature_valid = true;
	state->accessibility_dirty = true;
	state->accessibility_due_ms = shell_now_ms() + 180U;
	target_x = -(int32_t)(target_page * state->home_page_width);
	if (shell_motion_enabled(state)) {
		lv_anim_t anim;

		lv_anim_delete(state->mobile_app_strip, shell_anim_translate_x);
		lv_anim_init(&anim);
		lv_anim_set_var(&anim, state->mobile_app_strip);
		lv_anim_set_exec_cb(&anim, shell_anim_translate_x);
		lv_anim_set_values(&anim, from_x, target_x);
		lv_anim_set_duration(&anim, 180U);
		lv_anim_set_path_cb(&anim, shell_anim_path_quad_out);
		lv_anim_start(&anim);
	} else {
		lv_obj_set_style_translate_x(state->mobile_app_strip, target_x, 0);
	}
}

/* Clean pill page indicator dots with no arrows, as on modern phones. */
static void shell_build_mobile_pager(
	shell_state *state, lv_obj_t *parent, const desktop_shell_launcher_page *page,
	int32_t y, uint32_t width, uint32_t height
)
{
	uint32_t dpi = state->prefs.dpi;
	lv_color_t ink = shell_mobile_overlay_color(state);
	lv_obj_t *footer = shell_create_mobile_layer(parent), *dots;
	int32_t dot = (int32_t)shell_prefs_scale(7U, dpi);
	int32_t pill = (int32_t)shell_prefs_scale(18U, dpi);

	lv_obj_set_size(footer, (int32_t)width, (int32_t)height);
	lv_obj_align(footer, LV_ALIGN_TOP_MID, 0, y);
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		footer, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER
	);
	dots = shell_create_mobile_layer(footer);
	lv_obj_set_size(dots, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_column(dots, (int32_t)shell_prefs_scale(8U, dpi), 0);
	for (size_t index = 0; index < page->page_count; index++) {
		lv_obj_t *mark = lv_obj_create(dots);
		bool active = index == page->page;

		lv_obj_set_size(mark, active ? pill : dot, dot);
		lv_obj_set_style_radius(mark, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_border_width(mark, 0, 0);
		lv_obj_set_style_bg_color(mark, ink, 0);
		lv_obj_set_style_bg_opa(mark, active ? LV_OPA_COVER : LV_OPA_40, 0);
		lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);
	}
	state->mobile_app_previous = NULL;
	state->mobile_app_page = dots;
	state->mobile_app_next = NULL;
}

static void shell_clear_mobile_tasks_layer(shell_state*state){
	if(!state)return;
	if(state->mobile_tasks_layer){
		lv_obj_delete(state->mobile_tasks_layer);
		state->mobile_tasks_layer=NULL;
	}
	state->task_menu=NULL;
	state->task_menu_id=0;
	state->task_menu_birth=0;
	state->task_key_frame=NULL;
	state->task_key_id=0;
	state->late_preview_box=NULL;
	state->mobile_tasks_signature_valid=false;
	state->mobile_task_grid=NULL;
	state->mobile_task_content=NULL;
	state->mobile_task_scroll_extent=NULL;
	state->mobile_task_empty=NULL;
	state->mobile_task_scroll=(desktop_shell_mobile_scroll_state){0};
}

static uint64_t shell_mobile_home_signature(const shell_state*state){
	uint64_t h=UINT64_C(14695981039346656037);
	const char*query=desktop_shell_search_query_text(state->search_query);
	#define MIX(v) do{h^=(uint64_t)(v);h*=UINT64_C(1099511628211);}while(0)
	MIX(state->width);
	MIX(state->height);
	MIX(state->status_h);
	MIX(state->nav_h);
	MIX(state->prefs.dpi);
	MIX(state->prefs.theme);
	MIX(state->launcher_page);
	MIX(state->launcher_selection);
	MIX(state->mobile_keyboard_focus_visible);
	MIX(state->search_query_length);
	for(size_t i=0;i<state->search_query_length&&query[i];i++)MIX((uint8_t)query[i]);
	MIX(state->apps.count);
	MIX(state->apps.filtered_count);
	for(size_t i=0;i<state->apps.filtered_count;i++)MIX(state->apps.filtered[i]);
	#undef MIX
	return h;
}

/*
 * The home screen as Android and iOS draw it: a search pill, a page of icons
 * straight on the wallpaper, and a frosted dock of favourites at the bottom.
 * A search shows every match in the grid and puts the dock away.
 */
static void shell_invalidate_mobile_home_snapshot(shell_state*state){
	if(!state)return;
	state->mobile_home_snapshot_valid=false;
	state->mobile_home_snapshot_restore_pending=false;
	if(state->mobile_home_snapshot_img)
		lv_obj_add_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
}

static void shell_capture_mobile_home_snapshot(shell_state*state){
	lv_display_t*disp;
	uint32_t workspace_h;
	if(!state||state->ui_mode!=SHELL_MODE_MOBILE||
		state->mobile_view!=SHELL_MOBILE_HOME||!state->window||
		!state->mobile_home_layer||
		lv_obj_has_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN)||
		!state->mobile_home_signature_valid||state->mobile_home_snapshot_valid||
		state->mobile_home_snapshot_restore_pending||
		state->shade_open||state->shade_closing||state->launch_overlay||
		state->search_query_length||state->home_drag_locked||
		state->wallpaper_runtime.next_frame_ms||
		lv_anim_count_running()>0)return;
	disp=aux_lv_window_display(state->window);
	if(!disp||!aux_lv_gfx2d_active(disp)||!aux_lv_gfx2d_display_clean(disp))return;
	workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:0U;
	if(!state->width||!workspace_h)return;
	if(aux_lv_gfx2d_capture_rect(
		disp,0,state->status_h,state->width,workspace_h,
		&state->mobile_home_snapshot_dsc
	)==0){
		state->mobile_home_snapshot_sig=state->mobile_home_signature;
		state->mobile_home_snapshot_valid=true;
		if(state->wm_available&&!state->ime.window&&
			state->requested_mode!=SHELL_MODE_HANDHELD){
			if(shell_ensure_ime(state)==0){
				shell_ime_prewarm(&state->ime);
				aux_lv_window_become_default(state->window);
			}
		}
	}
}

static void shell_build_mobile_home(shell_state*state){
	uint32_t dpi=state->prefs.dpi;
	uint32_t edge=shell_prefs_scale(SHELL_MOBILE_EDGE,dpi);
	uint32_t search_h=shell_prefs_scale(SHELL_MOBILE_SEARCH_HEIGHT,dpi);
	uint32_t pager_h=shell_prefs_scale(SHELL_MOBILE_PAGER_HEIGHT,dpi);
	uint32_t cell_h=shell_prefs_scale(SHELL_MOBILE_CELL_HEIGHT,dpi);
	uint32_t workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1U;
	uint32_t workspace_w=state->tv?state->tv_rect.width:state->width;
	if(state->tv)workspace_h=state->tv_rect.height;
	uint32_t avail=workspace_w>edge*2U?workspace_w-edge*2U:workspace_w;
	uint32_t columns=avail/shell_prefs_scale(SHELL_MOBILE_CELL_WIDTH,dpi);
	uint32_t cell_w,dock_h=0,grid_top,grid_bottom,grid_space;
	bool searching=state->search_query_length>0;
	size_t dock_count,grid_count=0,rows;
	size_t*grid_apps;
	desktop_shell_launcher_page page;
	lv_color_t ink=shell_mobile_overlay_color(state);
	lv_obj_t*home,*grid,*search;
	bool animate_home=state->mobile_home_enter_anim&&shell_motion_enabled(state);
	uint64_t home_sig=shell_mobile_home_signature(state);
	state->mobile_home_enter_anim=false;
	state->home_page_anim_dir=0;
	shell_clear_mobile_tasks_layer(state);
	if(state->window)
		(void)aux_lv_window_set_accessibility_suspended(state->window,false);
	if (state->mobile_home_layer && state->mobile_home_signature_valid &&
	    state->mobile_home_signature == home_sig && !animate_home) {
		if(lv_obj_has_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN)&&
			state->mobile_home_snapshot_valid&&
			state->mobile_home_snapshot_sig==home_sig&&
			!state->search_query_length&&state->mobile_workspace){
			if(!state->mobile_home_snapshot_img){
				state->mobile_home_snapshot_img=lv_image_create(state->mobile_workspace);
				if(state->mobile_home_snapshot_img){
					shell_track_owned_object(state,state->mobile_home_snapshot_img);
					lv_obj_clear_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_CLICKABLE);
					lv_obj_align(state->mobile_home_snapshot_img,LV_ALIGN_TOP_LEFT,0,0);
					lv_obj_move_to_index(state->mobile_home_snapshot_img,0);
				}
			}
			if(state->mobile_home_snapshot_img){
				lv_image_set_src(
					state->mobile_home_snapshot_img,&state->mobile_home_snapshot_dsc
				);
				lv_obj_clear_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
				state->mobile_home_snapshot_restore_pending=true;
				shell_set_recents_scrim(state,LV_OPA_TRANSP);
				return;
			}
		}
		if(state->mobile_home_snapshot_img)
			lv_obj_add_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
		state->mobile_home_snapshot_restore_pending=false;
		lv_obj_clear_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN);
		if (state->mobile_app_strip) {
			lv_obj_set_style_translate_x(
				state->mobile_app_strip,
				-(int32_t)(state->launcher_page * state->home_page_width), 0);
			lv_obj_set_style_translate_y(state->mobile_app_strip, 0, 0);
		}
		shell_set_recents_scrim(state,LV_OPA_TRANSP);
		return;
	}
	shell_invalidate_mobile_home_snapshot(state);
	if(state->mobile_home_layer){
		lv_obj_delete(state->mobile_home_layer);
		state->mobile_home_layer=NULL;
	}
	state->mobile_home_signature_valid=false;
	state->mobile_app_strip = NULL;
	state->mobile_app_grid=NULL;
	state->home_page_width = 0;
	state->mobile_dock=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	if(columns<3U)columns=3U;
	if(columns>6U)columns=6U;
	cell_w=avail/columns?:1U;
	shell_set_recents_scrim(state,LV_OPA_TRANSP);
	home=shell_create_mobile_layer(state->mobile_workspace);
	lv_obj_set_size(home,LV_PCT(100),LV_PCT(100));
	lv_obj_align(home,LV_ALIGN_TOP_LEFT,0,0);
	shell_track_owned_object(state,home);
	state->mobile_home_layer=home;
	search=lv_textarea_create(home);
	lv_obj_set_size(search,(int32_t)MIN(avail,shell_prefs_scale(SHELL_MOBILE_SEARCH_MAX_WIDTH,dpi)),(int32_t)search_h);
	lv_obj_align(search,LV_ALIGN_TOP_MID,0,(int32_t)(edge/2U));
	lv_textarea_set_one_line(search,true);
	lv_obj_set_style_radius(search,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_border_width(search,0,0);
	{
		aux_m3_scheme focus_scheme;

		aux_m3_scheme_for(&focus_scheme, state->prefs.theme);
		lv_obj_set_style_border_color(search, focus_scheme.primary,
					      LV_STATE_FOCUSED);
	}
	lv_obj_set_style_border_width(search, (int32_t)shell_prefs_scale(2U, dpi),
				      LV_STATE_FOCUSED);
	lv_obj_set_style_bg_color(
		search,state->prefs.theme==SHELL_PREFS_THEME_LIGHT?lv_color_white():lv_color_black(),0
	);
	lv_obj_set_style_bg_opa(search,state->prefs.theme==SHELL_PREFS_THEME_LIGHT?LV_OPA_80:LV_OPA_40,0);
	lv_obj_set_style_pad_hor(search,(int32_t)shell_prefs_scale(20U,dpi),0);
	lv_obj_set_style_pad_ver(search,(int32_t)(search_h>shell_prefs_scale(20U,dpi)?
		(search_h-shell_prefs_scale(20U,dpi))/2U:0U),0);
	lv_obj_set_style_text_color(search,ink,0);
	lv_obj_set_style_text_color(search,ink,LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_set_style_text_opa(search,LV_OPA_60,LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),0);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_set_scrollbar_mode(search,LV_SCROLLBAR_MODE_OFF);
	lv_textarea_set_placeholder_text(search,_("Search applications"));
	if(state->search_query_length)lv_textarea_set_text(
		search,desktop_shell_search_query_text(state->search_query)
	);
	lv_obj_add_event_cb(search,shell_search_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_add_event_cb(search,shell_search_focus,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(search, shell_search_focus, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(search,shell_search_defocus,LV_EVENT_DEFOCUSED,NULL);
	state->search_field=search;
	dock_count=searching?0:MIN(MIN((size_t)SHELL_MOBILE_DOCK_SLOTS,(size_t)columns),state->apps.filtered_count);
	if(dock_count){
		lv_obj_t*dock=shell_create_mobile_layer(home);
		uint32_t slot_w=MIN(avail/SHELL_MOBILE_DOCK_SLOTS,shell_prefs_scale(SHELL_MOBILE_DOCK_SLOT_WIDTH,dpi));
		uint32_t dock_vpad=shell_prefs_scale(6U,dpi);
		uint32_t dock_w=MIN(avail,(uint32_t)dock_count*slot_w+edge*2U+dock_vpad*2U);
		dock_h=shell_prefs_scale(SHELL_MOBILE_ICON_SIZE+28U,dpi);
		uint32_t btn_h=dock_h>dock_vpad*2U?dock_h-dock_vpad*2U:dock_h;
		lv_obj_set_size(dock,(int32_t)dock_w,(int32_t)dock_h);
		lv_obj_align(dock,LV_ALIGN_BOTTOM_MID,0,-(int32_t)(edge/2U));
		lv_obj_set_style_radius(dock,(int32_t)shell_prefs_scale(SHELL_MOBILE_DOCK_RADIUS,dpi),0);
		lv_obj_set_style_pad_hor(dock,(int32_t)dock_vpad,0);
		lv_obj_set_style_bg_color(dock,lv_color_white(),0);
		lv_obj_set_style_bg_opa(dock,state->prefs.theme==SHELL_PREFS_THEME_LIGHT?LV_OPA_50:LV_OPA_20,0);
		lv_obj_set_flex_flow(dock,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(dock,LV_FLEX_ALIGN_SPACE_EVENLY,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		for(size_t slot=0;slot<dock_count;slot++)
			(void)shell_create_mobile_app(state,dock,state->apps.filtered[slot],slot_w,btn_h,false);
		state->mobile_dock=dock;
	}
	grid_apps=calloc(state->apps.filtered_count?:1U,sizeof(*grid_apps));
	for(size_t index=dock_count;grid_apps&&index<state->apps.filtered_count;index++)
		grid_apps[grid_count++]=state->apps.filtered[index];
	grid_top=edge/2U+search_h+edge;
	grid_bottom=workspace_h>dock_h+edge?workspace_h-dock_h-edge:workspace_h;
	grid_space=grid_bottom>grid_top?grid_bottom-grid_top:0;
	page=shell_launcher_paginate(grid_count,state->launcher_page,columns,grid_space,0,cell_h,pager_h,&rows);
	state->launcher_page=page.page;
	state->launcher_layout=(shell_launcher_layout){
		.page=page,
		.columns=columns,
		.dock_count=dock_count,
	};
	if(state->car_mode)(void)desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_CAR,DESKTOP_SHELL_LAUNCHER_MOBILE,
		dock_count+page.first,page.shown,state->apps.filtered_count,
		state->search_query,&state->search_query_length,&state->launcher_selection
	);
	{
		int32_t grid_h = (int32_t)MIN((uint64_t)rows * cell_h, (uint64_t)INT32_MAX);
		size_t total_pages = page.page_count ? page.page_count : 1U;
		lv_obj_t *viewport = shell_create_mobile_layer(home);
		lv_obj_t *strip = shell_create_mobile_layer(viewport);

		lv_obj_set_size(viewport, (int32_t)avail, grid_h);
		lv_obj_align(viewport, LV_ALIGN_TOP_MID, 0, (int32_t)grid_top);
		lv_obj_set_style_clip_corner(viewport, true, 0);
		lv_obj_set_size(strip, (int32_t)(total_pages * avail), grid_h);
		lv_obj_align(strip, LV_ALIGN_TOP_LEFT, 0, 0);
		lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(strip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_style_pad_column(strip, 0, 0);
		state->mobile_app_strip = strip;
		state->home_page_width = avail;
		for (size_t p = 0; p < total_pages; p++) {
			size_t first = p * page.capacity;
			size_t shown = first < grid_count ?
				MIN(page.capacity, grid_count - first) : 0U;

			grid = shell_create_mobile_layer(strip);
			lv_obj_set_size(grid, (int32_t)avail, grid_h);
			lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
			lv_obj_set_flex_align(
				grid, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START
			);
			for (size_t slot = 0; grid_apps && slot < shown; slot++) {
				(void)shell_create_mobile_app(
					state, grid, grid_apps[first + slot], cell_w, cell_h, true
				);
			}
			if (p == page.page)
				state->mobile_app_grid = grid;
		}
		lv_obj_set_style_translate_x(strip, -(int32_t)(page.page * avail), 0);
	}
	free(grid_apps);
	if(page.paged)shell_build_mobile_pager(
		state,home,&page,(int32_t)(grid_bottom>pager_h?grid_bottom-pager_h:0),avail,pager_h
	);
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(home);
		aux_lv_label_setup_ttf(empty,aux_lv_font_normal(),0,_("No applications"));
		lv_obj_set_style_text_color(empty,ink,0);
		lv_obj_align(empty,LV_ALIGN_CENTER,0,0);
	}
	state->mobile_home_signature=shell_mobile_home_signature(state);
	state->mobile_home_signature_valid=true;
	if (animate_home && state->mobile_app_strip) {
		int32_t slide_y = (int32_t)shell_prefs_scale(28U, dpi);

		lv_obj_set_style_translate_y(state->mobile_app_strip, slide_y, 0);
		shell_start_animation(state, state->mobile_app_strip,
				      shell_anim_translate_y, slide_y, 0, 200U);
	}
}

/*
 * Children of the drawer are placed in its panel; the rectangles kept for
 * accessibility are in the drawer's window, so they carry the panel's offset in it.
 */
static gui_rect shell_launcher_in_window(gui_rect rect,int32_t x,int32_t y){
	if(rect.width&&rect.height)rect.x+=x,rect.y+=y;
	return rect;
}

static void shell_refresh_desktop_launcher(shell_state*state){
	desktop_shell_launcher_page page;
	shell_launcher_layout layout={0};
	aux_m3_scheme scheme;
	lv_obj_t*search;
	uint32_t panel_w,panel_h,columns,gap,pad,avail,cell,tile_h,footer_h;
	uint32_t button_width,search_h,content_y,grid_space;
	int32_t origin_x,origin_y;
	char placeholder[96];
	if(!state->launcher)return;
	panel_w=state->width>SHELL_LAUNCHER_WIDTH?SHELL_LAUNCHER_WIDTH:state->width;
	panel_h=shell_launcher_window_height(state);
	if(!panel_w||!panel_h)return;
	/* The list may have grown or shrunk since the panel was sized. */
	origin_x=shell_launcher_offset_x,origin_y=shell_launcher_offset_y;
	lv_obj_set_size(state->launcher,(int32_t)panel_w,(int32_t)panel_h);
	lv_obj_set_pos(state->launcher,origin_x,origin_y);
	aux_m3_scheme_for(&scheme,state->prefs.theme);
	columns=shell_launcher_columns(state,panel_w);
	gap=shell_prefs_scale(8,state->prefs.dpi);
	pad=shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_INSET,state->prefs.dpi);
	avail=panel_w>pad*2U?panel_w-pad*2U:panel_w;
	cell=avail>gap*(columns-1U)?
		(avail-gap*(columns-1U))/columns:avail/columns;
	tile_h=shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_TILE_HEIGHT,state->prefs.dpi);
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
	if(state->car_mode)(void)desktop_shell_launcher_state_transition(
		DESKTOP_SHELL_LAUNCHER_CAR,DESKTOP_SHELL_LAUNCHER_DESKTOP,
		page.first,page.shown,state->apps.filtered_count,state->search_query,
		&state->search_query_length,&state->launcher_selection
	);
	state->launcher_layout.query=shell_launcher_in_window(layout.query,origin_x,origin_y);
	state->launcher_layout.previous=shell_launcher_in_window(layout.previous,origin_x,origin_y);
	state->launcher_layout.next=shell_launcher_in_window(layout.next,origin_x,origin_y);
	state->launcher_layout.indicator=shell_launcher_in_window(layout.indicator,origin_x,origin_y);
	shell_clear_children(state->launcher);
	lv_obj_set_style_pad_all(state->launcher,0,0);
	shell_harden_chrome(state->launcher);
	/* Material's search bar: a pill with the magnifier ahead of the prompt. */
	search=lv_textarea_create(state->launcher);
	lv_obj_set_pos(search,layout.query.x,layout.query.y);
	lv_obj_set_size(search,(int32_t)layout.query.width,(int32_t)layout.query.height);
	lv_textarea_set_one_line(search,true);
	snprintf(placeholder,sizeof(placeholder),"\xEF\x80\x82   %s",_("Search applications"));
	lv_textarea_set_placeholder_text(search,placeholder);
	if(state->search_query_length)
		lv_textarea_set_text(search,desktop_shell_search_query_text(state->search_query));
	lv_obj_set_style_bg_color(search,scheme.surface_container_highest,0);
	lv_obj_set_style_bg_opa(search,LV_OPA_COVER,0);
	lv_obj_set_style_border_color(search,scheme.primary,LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(search,0,0);
	lv_obj_set_style_border_width(search,(int32_t)shell_prefs_scale(2U,state->prefs.dpi),LV_STATE_FOCUSED);
	lv_obj_set_style_radius(search,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_pad_hor(search,(int32_t)shell_prefs_scale(20U,state->prefs.dpi),0);
	lv_obj_set_style_pad_ver(search,(int32_t)shell_prefs_scale(12U,state->prefs.dpi),0);
	lv_obj_set_style_shadow_width(search,0,0);
	lv_obj_set_style_outline_width(search,0,0);
	lv_obj_set_style_text_color(search,scheme.on_surface,0);
	lv_obj_set_style_border_color(search,scheme.primary,LV_PART_CURSOR);
	lv_obj_set_style_text_color(
		search,scheme.on_surface_variant,LV_PART_TEXTAREA_PLACEHOLDER
	);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),0);
	lv_obj_set_style_text_font(search,aux_lv_font_normal(),LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_add_event_cb(search,shell_search_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_add_event_cb(search,shell_search_focus,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(search, shell_search_focus, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(search,shell_search_defocus,LV_EVENT_DEFOCUSED,NULL);
	state->search_field=search;
	shell_launcher_tile_count=0;
	for(size_t slot=0;slot<page.shown;slot++){
		size_t app_index=state->apps.filtered[page.first+slot];
		const desktop_shell_launcher_app*app=&state->apps.items[app_index];
		/* An icon over its name, as an app drawer lays them out. */
		int32_t icon_size=(int32_t)shell_prefs_scale(SHELL_DESKTOP_LAUNCHER_ICON,state->prefs.dpi);
		/* The theme's icon fills its place; the built-in glyph sits smaller on the app's colour. */
		const lv_image_dsc_t*artwork=shell_pool_icon(
			state,app->icon?:gui_icon_name_for_program(app->program),(uint32_t)icon_size
		);
		const lv_image_dsc_t*icon=artwork?:shell_icon_for_program(app->program);
		lv_obj_t*button,*image=NULL,*label;
		uint32_t col=(uint32_t)(slot%columns);
		uint32_t row=(uint32_t)(slot/columns);
		int32_t x=(int32_t)(pad+col*(cell+gap));
		int32_t y=(int32_t)(content_y+row*(tile_h+gap));
		int32_t top=(int32_t)shell_prefs_scale(10U,state->prefs.dpi);
		button=lv_button_create(state->launcher);
		if(!button)continue;
		lv_obj_set_pos(button,x,y);
		lv_obj_set_size(button,(int32_t)cell,(int32_t)tile_h);
		lv_obj_set_layout(button,LV_LAYOUT_NONE);
		lv_obj_set_style_pad_all(button,0,0);
		lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
		lv_obj_set_style_bg_color(button,scheme.on_surface,LV_STATE_HOVERED);
		lv_obj_set_style_bg_opa(button,LV_OPA_10,LV_STATE_HOVERED);
		lv_obj_set_style_bg_color(button,scheme.on_surface,LV_STATE_PRESSED);
		lv_obj_set_style_bg_opa(button,LV_OPA_20,LV_STATE_PRESSED);
		lv_obj_set_style_bg_color(button,scheme.secondary_container,LV_STATE_FOCUS_KEY);
		lv_obj_set_style_bg_opa(button,LV_OPA_COVER,LV_STATE_FOCUS_KEY);
		lv_obj_set_style_border_width(button,0,0);
		lv_obj_set_style_radius(button,(int32_t)shell_prefs_scale(16U,state->prefs.dpi),0);
		lv_obj_set_style_shadow_width(button,0,0);
		lv_obj_set_style_outline_width(button,0,LV_STATE_FOCUS_KEY);
		shell_harden_chrome(button);
		if(icon){
			image=lv_image_create(button);
			lv_image_set_src(image,icon);
			lv_obj_set_size(image,icon_size,icon_size);
			lv_obj_align(image,LV_ALIGN_TOP_MID,0,top);
			lv_image_set_inner_align(image,LV_IMAGE_ALIGN_CENTER);
			if(!artwork){
				lv_obj_set_style_bg_color(image,shell_app_color(app->program,scheme.primary),0);
				lv_obj_set_style_bg_opa(image,LV_OPA_COVER,0);
				lv_obj_set_style_radius(image,icon_size*7/24,0);
			}
			lv_obj_clear_flag(image,LV_OBJ_FLAG_CLICKABLE);
			shell_harden_chrome(image);
		}else{
			image=lv_label_create(button);
			aux_lv_label_setup_ttf(image,aux_lv_font_large(),icon_size,shell_app_glyph(app->program));
			lv_obj_set_style_text_align(image,LV_TEXT_ALIGN_CENTER,0);
			lv_obj_set_style_text_color(image,scheme.on_surface,0);
			lv_obj_align(image,LV_ALIGN_TOP_MID,0,top);
			shell_harden_chrome(image);
		}
		label=lv_label_create(button);
		aux_lv_label_setup_ttf(
			label,aux_lv_font_small(),(int32_t)cell-(int32_t)shell_prefs_scale(8U,state->prefs.dpi),
			desktop_shell_launcher_app_title(app)
		);
		lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
		lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_text_color(label,scheme.on_surface,0);
		lv_obj_align(label,LV_ALIGN_TOP_MID,0,top+icon_size+(int32_t)shell_prefs_scale(8U,state->prefs.dpi));
		shell_harden_chrome(label);
		if(app_index==shell_launcher_selected_app(state))
			lv_obj_add_state(button,LV_STATE_FOCUS_KEY);
		lv_obj_add_event_cb(button,shell_launch,LV_EVENT_CLICKED,(void*)app->program);
		if(shell_launcher_tile_count<shell_launcher_tile_capacity){
			shell_launcher_tile*tile=&shell_launcher_tiles[shell_launcher_tile_count++];
			tile->x=x+origin_x;
			tile->y=y+origin_y;
			tile->w=(int32_t)cell;
			tile->h=(int32_t)tile_h;
			tile->app_index=app_index;
		}
	}
	if(page.paged){
		char page_text[32];
		lv_obj_t*previous,*next,*indicator;
		previous=shell_create_launcher_page_button(
			state->launcher,LV_SYMBOL_LEFT,shell_launcher_previous,page.page>0,
			layout.previous.height
		);
		lv_obj_set_pos(previous,layout.previous.x,layout.previous.y);
		lv_obj_set_size(
			previous,(int32_t)layout.previous.width,(int32_t)layout.previous.height
		);
		next=shell_create_launcher_page_button(
			state->launcher,LV_SYMBOL_RIGHT,shell_launcher_next,
			page.page+1U<page.page_count,layout.next.height
		);
		lv_obj_set_pos(next,layout.next.x,layout.next.y);
		lv_obj_set_size(next,(int32_t)layout.next.width,(int32_t)layout.next.height);
		(void)snprintf(
			page_text,sizeof(page_text),"%zu / %zu",page.page+1U,page.page_count
		);
		indicator=lv_label_create(state->launcher);
		aux_lv_label_setup_ttf(
			indicator,aux_lv_font_normal(),(int32_t)layout.indicator.width,page_text
		);
		lv_obj_set_pos(indicator,layout.indicator.x,layout.indicator.y);
		lv_obj_set_height(indicator,(int32_t)layout.indicator.height);
		lv_obj_set_style_text_align(indicator,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_pad_top(indicator,(int32_t)shell_prefs_scale(6U,state->prefs.dpi),0);
	}
	if(!state->apps.filtered_count){
		lv_obj_t*empty=lv_label_create(state->launcher);
		lv_obj_set_pos(empty,(int32_t)pad,(int32_t)(content_y+gap*2U));
		aux_lv_label_setup_ttf(empty,aux_lv_font_normal(),(int32_t)avail,_("No applications"));
		lv_obj_set_style_text_align(empty,LV_TEXT_ALIGN_CENTER,0);
		lv_obj_set_style_text_color(empty,scheme.on_surface_variant,0);
	}
}

static uint64_t shell_mobile_tasks_list_signature(
	const struct wm_window_info*windows,size_t count,uint32_t chooser_mode
){
	uint64_t sig=UINT64_C(1469598103934665603);
	const uint8_t*bytes;
	size_t i,b;
	uint64_t header[2]={count,chooser_mode};
	bytes=(const uint8_t*)header;
	for(b=0;b<sizeof(header);b++)sig=(sig^bytes[b])*UINT64_C(1099511628211);
	for(i=0;i<count;i++){
		const struct wm_window_info*w=&windows[i];
		uint32_t tlen=(uint32_t)strnlen(w->title,sizeof(w->title));
		uint64_t fields[7]={w->id,w->birth,w->desktop_id,w->width,w->height,tlen,
			w->flags&(WM_WINDOW_FLAG_LAYOUTS|WM_WINDOW_FLAG_SPLITS|WM_WINDOW_FLAG_FLOATS)};
		bytes=(const uint8_t*)fields;
		for(b=0;b<sizeof(fields);b++)sig=(sig^bytes[b])*UINT64_C(1099511628211);
		for(b=0;b<tlen;b++)sig=(sig^(uint8_t)w->title[b])*UINT64_C(1099511628211);
	}
	return sig;
}

static const char *shell_task_program_name(
	const shell_state *state, const struct wm_window_info *window
)
{
	if (!window)
		return "";
	if (state) {
		for (size_t i = 0; i < state->apps.count; i++) {
			const desktop_shell_launcher_app *app = &state->apps.items[i];

			if (window->application[0] &&
			    ((app->id && !strcmp(app->id, window->application)) ||
			     (app->program && !strcmp(app->program, window->application))))
				return app->program;
			if (window->title[0] &&
			    ((app->name && !strcmp(app->name, window->title)) ||
			     !strcmp(desktop_shell_launcher_app_title(app), window->title)))
				return app->program;
		}
	}
	return window->application[0] ? window->application : window->title;
}

static desktop_shell_task_preview*shell_get_task_preview(
	shell_state*state,const struct wm_window_info*window,uint32_t width,uint32_t height,
	desktop_shell_task_preview_fetch fetch
){
	desktop_shell_task_preview*preview=desktop_shell_task_preview_cache_get(
		&state->task_previews,window,width,height,fetch,state
	);
	if(!preview&&desktop_shell_task_preview_failed(&state->task_previews,errno))
		fprintf(stderr,"desktop-shell: warning: preview of window %u (%ux%u): %s\n",
			window->id,window->width,window->height,strerror(errno));
	return preview;
}

/* Leaves the picture there may be from before in place. */
static int shell_defer_task_preview(
	void*opaque,uint32_t id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	(void)opaque,(void)id,(void)birth,(void)width,(void)height,(void)pixels,(void)capacity,(void)result;
	errno=EBUSY;
	return -1;
}

/* Puts the picture of the application just left into its card, before it lands on it. */
static void shell_show_late_preview(shell_state*state){
	desktop_shell_task_preview*preview;
	lv_obj_t*box=state->late_preview_box;
	state->late_preview_box=NULL;
	if(!box)return;
	preview=shell_get_task_preview(
		state,&state->late_preview_window,state->late_preview_width,
		state->late_preview_height,shell_fetch_task_preview
	);
	if(!preview||preview->pixels==state->late_preview_shown)return;
	lv_obj_clean(box);
	(void)shell_create_task_preview_image(
		box,preview,state->late_preview_width,state->late_preview_height
	);
	(void)shell_present_blit(state->window);
}

/* Moves the application that waits for another beside it behind the others; false when either has gone. */
static bool shell_split_source_last(shell_state*state,struct wm_window_info*windows,size_t count){
	struct wm_window_info source;
	size_t index=0;
	while(index<count&&(windows[index].id!=state->split_source_id||
		windows[index].birth!=state->split_source_birth))index++;
	if(index>=count||count<2U)return false;
	source=windows[index];
	memmove(&windows[index],&windows[index+1U],(count-index-1U)*sizeof(windows[0]));
	windows[count-1U]=source;
	return true;
}

static bool shell_build_mobile_tasks(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	lv_obj_t *grid, *content, *extent, *tasks_parent;
	uint32_t previous_active=state->active_window_id;
	uint32_t dpi=state->prefs.dpi;
	uint32_t workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1U;
	/*
	 * Recents as Android lays them out: icon + title above a borderless
	 * rounded preview card on a full-screen layer so swipe-up never clips.
	 */
	uint32_t preview_full_h = workspace_h * 12U / 20U ?: 1U;
	uint32_t preview_max_w, row_w=state->width, chooser;
	lv_obj_t*side=NULL;
	size_t listed;
	int32_t header_h = (int32_t)shell_prefs_scale(32U, dpi);
	int32_t header_gap = (int32_t)shell_prefs_scale(10U, dpi);
	uint32_t icon_sz = shell_prefs_scale(28U, dpi);
	int32_t edge=(int32_t)shell_prefs_scale(SHELL_MOBILE_EDGE*2U,dpi),first_w=0,last_w=0;
	int32_t card_gap=(int32_t)shell_prefs_scale(24,dpi),total_content_w=0;
	bool animate=state->mobile_tasks_enter_anim&&shell_motion_enabled(state);
	bool from_app=state->mobile_tasks_from_app;
	uint64_t tasks_sig;
	bool from_test=false;
	state->mobile_tasks_enter_anim=false;
	state->mobile_tasks_from_app=false;
	state->mobile_tasks_active_x=0;
	state->mobile_tasks_active_y=0;
	state->mobile_tasks_active_w=0;
	state->mobile_tasks_active_h=0;
#ifdef CONFIG_FULL_SELFTEST
	if(shell_test_windows){
		from_test=true;
		count=shell_test_window_count;
		windows=malloc(count*sizeof(*windows));
		if(windows)memcpy(windows,shell_test_windows,count*sizeof(*windows));
		else count=0;
	}else
#endif
	if(shell_list_windows(state->wm_path,&windows,&count)<0)count=0;
	listed=count;
	if(state->split_source_id){
		if(shell_split_source_last(state,windows,count)){
			count--;
			row_w/=2U;
		}else{
			state->split_source_id=0;
			state->split_source_birth=0;
		}
	}
	preview_max_w=row_w*4U/5U?:1U;
	chooser=state->split_source_id?WM_LAYOUT_MODE_SPLIT:state->layout_chooser_mode;
	tasks_sig=shell_mobile_tasks_list_signature(windows,listed,chooser);
	/* Skip rebuilding when only visibility flags flipped (e.g. ShowDesktop hiding the app). */
	if(!from_test&&!animate&&state->mobile_tasks_signature_valid&&
		state->mobile_tasks_signature==tasks_sig&&
		(state->mobile_task_content||state->mobile_task_empty)){
		shell_mobile_mru_update(state,windows,listed);
		free(windows);
		return false;
	}
	state->task_drag_active=false;
	state->task_drag_locked=false;
	state->task_drag_card=NULL;
	state->task_drag_row=NULL;
	state->task_dismissing=false;
	state->task_dismiss_id=0;
	state->task_dismiss_birth=0;
	state->mobile_app_bars_due_ms=0;
	shell_hide_launch_overlay(state);
	shell_clear_mobile_tasks_layer(state);
	if(state->mobile_home_snapshot_img)
		lv_obj_add_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
	state->mobile_home_snapshot_restore_pending=false;
	if(state->mobile_home_layer)
		lv_obj_add_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN);
	state->mobile_tasks_signature=tasks_sig;
	state->mobile_tasks_signature_valid=true;
	if(state->window)
		(void)aux_lv_window_set_accessibility_suspended(state->window,false);
	/* Dim the wallpaper directly when present to avoid full-screen alpha-blend overdraw. */
	{
		bool anim_scrim=animate&&!from_app;
		lv_obj_set_style_bg_color(state->mobile_workspace,lv_color_black(),0);
		shell_set_recents_scrim(state,anim_scrim?LV_OPA_TRANSP:LV_OPA_50);
		state->mobile_tasks_scrim_anim=anim_scrim;
	}
	shell_mobile_mru_update(state,windows,listed);
	tasks_parent = lv_obj_get_parent(state->mobile_workspace) ?: state->mobile_workspace;
	state->mobile_tasks_layer = shell_create_mobile_layer(tasks_parent);
	lv_obj_set_size(state->mobile_tasks_layer, (int32_t)state->width, (int32_t)state->height);
	lv_obj_align(state->mobile_tasks_layer,LV_ALIGN_TOP_LEFT,0,0);
	lv_obj_add_flag(state->mobile_tasks_layer, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_tasks_layer, shell_gesture_event, LV_EVENT_ALL, NULL);
	shell_track_owned_object(state,state->mobile_tasks_layer);
	if (state->mobile_status)
		lv_obj_move_foreground(state->mobile_status);
	if (state->mobile_nav)
		lv_obj_move_foreground(state->mobile_nav);
	if (state->shade_scrim)
		lv_obj_move_foreground(state->shade_scrim);
	if (state->mobile_shade)
		lv_obj_move_foreground(state->mobile_shade);
	if(listed!=count){
		/* The application that takes this side; a tap on it goes back, as one beside the cards does. */
		side=shell_create_mobile_layer(state->mobile_tasks_layer);
		lv_obj_set_size(side,(int32_t)(state->width-row_w),LV_PCT(100));
		lv_obj_set_flex_flow(side,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(side,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	}
	grid=lv_obj_create(state->mobile_tasks_layer);
	lv_obj_set_size(grid,side?(int32_t)row_w:LV_PCT(100),LV_PCT(100));
	if(side)lv_obj_align(state->split_right?side:grid,LV_ALIGN_TOP_RIGHT,0,0);
	lv_obj_set_style_bg_opa(grid,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(grid,0,0);
	lv_obj_set_style_pad_hor(grid, edge, 0);
	lv_obj_set_style_pad_ver(grid, 0, 0);
	lv_obj_add_flag(grid,LV_OBJ_FLAG_EVENT_BUBBLE);
	content=lv_obj_create(grid);
	extent=lv_obj_create(grid);
	if(content){
		lv_obj_set_size(content,LV_SIZE_CONTENT,LV_PCT(100));
		lv_obj_set_style_bg_opa(content,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(content,0,0);
		lv_obj_set_style_pad_all(content,0,0);
		lv_obj_set_flex_flow(content,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(
			content,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
		lv_obj_set_style_pad_column(content,(int32_t)shell_prefs_scale(24,dpi),0);
		lv_obj_add_flag(content,LV_OBJ_FLAG_EVENT_BUBBLE);
		lv_obj_remove_flag(content,LV_OBJ_FLAG_SNAPPABLE);
		lv_obj_clear_flag(content,LV_OBJ_FLAG_SCROLLABLE);
	}
	if(extent){
		lv_obj_set_size(extent,LV_PCT(100),LV_PCT(100));
		lv_obj_set_style_bg_opa(extent,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(extent,0,0);
		lv_obj_remove_flag(extent,LV_OBJ_FLAG_SNAPPABLE);
		lv_obj_add_flag(extent,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_EVENT_BUBBLE);
		lv_obj_move_to_index(extent,0);
	}
	state->mobile_task_content=content;
	state->mobile_task_scroll_extent=extent;
	if(chooser){
		lv_obj_t*hint=lv_label_create(state->mobile_tasks_layer);
		lv_label_set_text(hint,
			chooser==WM_LAYOUT_MODE_FLOAT?
				_("Choose an app to float"):
			chooser==WM_LAYOUT_MODE_QUICK?
				_("Choose an app to switch to"):
				_("Choose an app for split screen"));
		lv_obj_align(hint, LV_ALIGN_TOP_MID, 0,
			     (int32_t)(state->status_h + shell_prefs_scale(8, dpi)));
		lv_obj_set_style_text_color(hint, lv_color_white(), 0);
		lv_obj_set_style_text_font(hint,aux_lv_font_normal(),0);
		lv_obj_move_foreground(hint);
	}
	lv_obj_set_flex_align(grid,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scroll_dir(grid,LV_DIR_HOR);
	/* A swipe comes to rest with a card in the middle, as the first and last one start. */
	lv_obj_set_scroll_snap_x(grid,LV_SCROLL_SNAP_CENTER);
	lv_obj_set_scrollbar_mode(grid,LV_SCROLLBAR_MODE_OFF);
	state->mobile_task_grid=grid;
	state->mobile_task_scroll=(desktop_shell_mobile_scroll_state){0};
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL_BEGIN,NULL);
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL,NULL);
	lv_obj_add_event_cb(grid,shell_task_grid_scroll_event,LV_EVENT_SCROLL_END,NULL);
	state->active_task=SIZE_MAX;
	state->active_window_id=0;
	state->active_title[0]=0;
	desktop_shell_task_preview_cache_begin(&state->task_previews);
	for(size_t index=0;index<listed;index++){
		bool aside=index>=count;
		uint32_t source_w=windows[index].width?windows[index].width:state->width;
		uint32_t source_h = windows[index].height ? windows[index].height : workspace_h;
		uint32_t card_source_h = source_h;
		uint32_t preview_w=1U,preview_h=1U;
		desktop_shell_task_preview*preview;
		lv_obj_t*task_row=lv_obj_create(aside?side:content?:grid);
		lv_obj_t*card=lv_obj_create(task_row);
		lv_obj_t *header = lv_obj_create(card);
		lv_obj_t *preview_box = lv_obj_create(card);
		lv_obj_t *title;
		const char *program = shell_task_program_name(state, &windows[index]);
		/* Normalize full-width portrait apps shrunk by IME so cards stay uniform. */
		if (state->height > state->width && source_w >= state->width * 9U / 10U &&
		    card_source_h < workspace_h)
			card_source_h = workspace_h;
		(void)desktop_shell_task_preview_size(
			source_w, card_source_h, preview_max_w, preview_full_h,
			&preview_w, &preview_h);
		if(!aside){
			last_w = (int32_t)preview_w;
			if(!index)first_w=last_w;
			total_content_w+=last_w+(index?card_gap:0);
		}
		preview=NULL;
		#ifdef CONFIG_FULL_SELFTEST
		if(!shell_test_skip_task_previews)
		#endif
		{
		/* The application still covers its card: its picture comes once it is on its way there. */
		bool later=animate&&from_app&&windows[index].id==state->recents_origin_window_id&&
			windows[index].birth==state->recents_origin_window_birth;
		preview=shell_get_task_preview(
			state,&windows[index],preview_w,preview_h,
			later?shell_defer_task_preview:shell_fetch_task_preview
		);
		if(later){
			state->late_preview_box=preview_box;
			state->late_preview_window=windows[index];
			state->late_preview_width=preview_w;
			state->late_preview_height=preview_h;
			state->late_preview_shown=preview?preview->pixels:NULL;
		}
		}
		lv_obj_set_size(task_row,(int32_t)preview_w,LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(task_row,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(task_row,0,0);
		lv_obj_set_style_pad_all(task_row,0,0);
		lv_obj_set_flex_flow(task_row,LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(
			task_row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,
			LV_FLEX_ALIGN_CENTER
		);
		/* A sideways swipe on a card still scrolls the row. */
		lv_obj_add_flag(task_row,LV_OBJ_FLAG_EVENT_BUBBLE);
		lv_obj_add_flag(card,LV_OBJ_FLAG_EVENT_BUBBLE);
		shell_harden_chrome(task_row);
		lv_obj_set_size(card, (int32_t)preview_w,
				(int32_t)preview_h + header_h + header_gap);
		lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(card, 0, 0);
		lv_obj_set_style_radius(card, 0, 0);
		lv_obj_set_style_pad_all(card, 0, 0);
		lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START,
				      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_row(card, header_gap, 0);
		shell_harden_chrome(card);
		if (aside)
			lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
		else
			lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
		shell_task_ref *card_ref = aside ? NULL : shell_task_ref_attach(card, &windows[index]);
		/* One that cannot stand beside another is no choice. */
		if (side && !(windows[index].flags & WM_WINDOW_FLAG_SPLITS))
			lv_obj_set_style_opa(card, LV_OPA_40, 0);

		lv_obj_set_size(header, (int32_t)preview_w, header_h);
		lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(header, 0, 0);
		lv_obj_set_style_pad_all(header, 0, 0);
		lv_obj_set_style_pad_column(header, (int32_t)shell_prefs_scale(10U, dpi), 0);
		lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START,
				      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_remove_flag(header, LV_OBJ_FLAG_CLICKABLE);
		shell_harden_chrome(header);
		(void)shell_create_icon_tile(state, header, program, icon_sz, icon_sz);
		title = lv_label_create(header);
		lv_label_set_text(title,
				  windows[index].title[0] ? windows[index].title : _("App"));
		lv_obj_set_width(title, 0);
		lv_obj_set_flex_grow(title, 1);
		lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
		lv_obj_set_style_text_font(title, aux_lv_font_normal(), 0);
		lv_obj_set_style_text_color(title, lv_color_white(), 0);
		lv_obj_remove_flag(title, LV_OBJ_FLAG_CLICKABLE);
		/* Says that a tap up here opens a menu. */
		if (!chooser && (windows[index].flags & WM_WINDOW_FLAG_LAYOUTS)) {
			lv_obj_t *more = lv_label_create(header);

			lv_label_set_text(more, LV_SYMBOL_DOWN);
			lv_obj_set_style_text_font(more, aux_lv_font_normal(), 0);
			lv_obj_set_style_text_color(more, lv_color_white(), 0);
		}
		lv_obj_set_size(preview_box, (int32_t)preview_w, (int32_t)preview_h);
		lv_obj_set_style_bg_color(preview_box, state->theme.surface, 0);
		lv_obj_set_style_bg_opa(preview_box, LV_OPA_COVER, 0);
		lv_obj_set_style_border_width(preview_box, 0, 0);
		lv_obj_set_style_radius(preview_box, (int32_t)shell_prefs_scale(20U, dpi), 0);
		lv_obj_set_style_clip_corner(preview_box, true, 0);
		lv_obj_set_style_pad_all(preview_box,0,0);
		shell_harden_chrome(preview_box);
		lv_obj_remove_flag(preview_box,LV_OBJ_FLAG_CLICKABLE);
		/* A window without a picture is still told apart by its app's icon. */
		if(!preview||!shell_create_task_preview_image(preview_box,preview,preview_w,preview_h)){
			uint32_t extent=MIN(shell_prefs_scale(72U,dpi),MIN(preview_w,preview_h));
			lv_obj_t*tile=shell_create_icon_tile(state,preview_box,program,extent,extent);
			if(tile)lv_obj_center(tile);
		}
		lv_obj_remove_flag(card,LV_OBJ_FLAG_GESTURE_BUBBLE);
		if(card_ref){
			lv_obj_add_event_cb(card,shell_activate_task,LV_EVENT_CLICKED,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_drag,LV_EVENT_PRESSED,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_drag,LV_EVENT_PRESSING,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_drag,LV_EVENT_RELEASED,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_drag,LV_EVENT_PRESS_LOST,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_drag,LV_EVENT_LONG_PRESSED,card_ref);
			lv_obj_add_event_cb(card,shell_task_card_gesture,LV_EVENT_GESTURE,card_ref);
		}
	}
	desktop_shell_task_preview_cache_finish(&state->task_previews);
	if(state->recents_origin_window_id){
		bool origin_alive=false;
		for(size_t index=0;index<count;index++){
			if(windows[index].id==state->recents_origin_window_id&&
				windows[index].birth==state->recents_origin_window_birth){
				origin_alive=true;
				break;
			}
		}
		if(!origin_alive){
			state->recents_origin_window_id=0;
			state->recents_origin_window_birth=0;
		}
	}
	{
		size_t selected = SIZE_MAX;

		for (size_t index = 0; index < count; index++) {
			if (windows[index].flags & WINDOW_STATE_FOCUSED) {
				selected = index;
				break;
			}
		}
		if (selected == SIZE_MAX && previous_active) {
			for (size_t index = 0; index < count; index++) {
				if (windows[index].id == previous_active) {
					selected = index;
					break;
				}
			}
		}
		if (selected == SIZE_MAX) {
			for (size_t m = 0; m < state->mobile_mru.count && selected == SIZE_MAX; m++) {
				for (size_t index = 0; index < count; index++) {
					if (windows[index].id == state->mobile_mru.items[m].id &&
					    windows[index].birth == state->mobile_mru.items[m].birth) {
						selected = index;
						break;
					}
				}
			}
		}
		if (selected == SIZE_MAX && count)
			selected = count - 1U;
		state->active_task = selected;
	}
	if(state->active_task<count){
		const struct wm_window_info*active=&windows[state->active_task];
		strncpy(
			state->active_title,active->title[0]?active->title:"App",
			sizeof(state->active_title)-1
		);
		state->active_title[sizeof(state->active_title)-1]=0;
		state->active_window_id=active->id;
		state->active_window_birth=active->birth;
	}
	if(count){
		int32_t width=side?(int32_t)row_w:lv_obj_get_content_width(state->mobile_workspace);
		lv_obj_t*active_snap=NULL;
		lv_obj_set_style_pad_left(grid,first_w<width-edge*2?(width-first_w)/2:edge,0);
		lv_obj_set_style_pad_right(grid,last_w<width-edge*2?(width-last_w)/2:edge,0);
		if(content){
			lv_obj_set_width(content,total_content_w);
			if(extent)lv_obj_set_width(extent,total_content_w+edge*2);
		}
		lv_obj_update_layout(grid);
		if(content){
			lv_area_t grid_area,row_area;
			lv_obj_get_coords(grid,&grid_area);
			for(size_t index=0;index<count;index++){
				lv_obj_t*row=lv_obj_get_child(content,(int32_t)index);
				lv_obj_t*snap;
				if(!row)continue;
				lv_obj_get_coords(row,&row_area);
				snap=lv_obj_create(grid);
				if(!snap)continue;
				lv_obj_set_size(snap,lv_obj_get_width(row),lv_obj_get_height(row));
				lv_obj_set_style_bg_opa(snap,LV_OPA_TRANSP,0);
				lv_obj_set_style_border_width(snap,0,0);
				lv_obj_set_style_pad_all(snap,0,0);
				lv_obj_add_flag(snap,LV_OBJ_FLAG_SNAPPABLE|LV_OBJ_FLAG_IGNORE_LAYOUT);
				lv_obj_remove_flag(snap,LV_OBJ_FLAG_CLICKABLE);
				lv_obj_set_pos(
					snap,
					row_area.x1-grid_area.x1-lv_obj_get_style_pad_left(grid,0),
					row_area.y1-grid_area.y1-lv_obj_get_style_pad_top(grid,0)
				);
				if(index==state->active_task)active_snap=snap;
			}
		}
		/* Recents open centered on the most recently active/opened task. */
		lv_obj_update_layout(grid);
		if (active_snap) {
			lv_area_t grid_area, snap_area;
			int32_t target_x;

			lv_obj_get_coords(grid, &grid_area);
			lv_obj_get_coords(active_snap, &snap_area);
			target_x = ((snap_area.x1 + snap_area.x2) -
				    (grid_area.x1 + grid_area.x2)) / 2;
			if (target_x < 0)
				target_x = 0;
			lv_obj_scroll_to_x(grid, target_x, LV_ANIM_OFF);
			lv_obj_update_snap(grid, LV_ANIM_OFF);
			lv_obj_update_layout(grid);
		}
		if(content&&state->active_task<count){
			lv_obj_t*active_row=lv_obj_get_child(content,(int32_t)state->active_task);
			lv_obj_t*active_card=active_row?lv_obj_get_child(active_row,0):NULL;
			lv_obj_t *active_preview = active_card ?
				(lv_obj_get_child(active_card, 1) ?:
				 lv_obj_get_child(active_card, 0) ?: active_card) :
				NULL;
			if(active_preview){
				lv_area_t preview_area;
				lv_obj_get_coords(active_preview,&preview_area);
				if(preview_area.x2>preview_area.x1&&preview_area.y2>preview_area.y1){
					state->mobile_tasks_active_x=preview_area.x1;
					state->mobile_tasks_active_y=preview_area.y1;
					state->mobile_tasks_active_w=(uint32_t)(preview_area.x2-preview_area.x1+1);
					state->mobile_tasks_active_h=(uint32_t)(preview_area.y2-preview_area.y1+1);
				}
			}
		}
		/* Opening from Home rises the cards; opening from an App shrinks the app right into the card. */
		if(animate&&content&&!from_app){
			int32_t slide_y=(int32_t)shell_prefs_scale(88U,dpi);
			lv_obj_set_style_translate_y(content,slide_y,0);
			shell_start_animation(
				state,content,shell_anim_translate_y,slide_y,0,180U
			);
		}
	}
	if(!count){
		lv_obj_t*empty=lv_label_create(state->mobile_tasks_layer);
		state->mobile_task_empty=empty;
		lv_label_set_text(empty,_("No open applications"));
		lv_obj_add_flag(empty,LV_OBJ_FLAG_EVENT_BUBBLE|LV_OBJ_FLAG_CLICKABLE);
		lv_obj_center(empty);
		if(animate){
			int32_t slide_y=(int32_t)shell_prefs_scale(64U,dpi);
			lv_obj_set_style_translate_y(empty,slide_y,0);
			lv_obj_set_style_opa(empty,LV_OPA_TRANSP,0);
			shell_start_animation(
				state,empty,shell_anim_translate_y,slide_y,0,180U
			);
			shell_start_animation(
				state,empty,shell_anim_opa,LV_OPA_TRANSP,LV_OPA_COVER,170U
			);
		}
	}
	free(windows);
	return true;
}

static void shell_build_mobile_app(shell_state*state){
	shell_hide_launch_overlay(state);
	shell_clear_mobile_tasks_layer(state);
	if(state->mobile_home_snapshot_img)
		lv_obj_add_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
	state->mobile_home_snapshot_restore_pending=false;
	if(state->mobile_home_layer)
		lv_obj_clear_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN);
	state->mobile_app_label=NULL;
	if(state->window)
		(void)aux_lv_window_set_accessibility_suspended(state->window,false);
	shell_set_recents_scrim(state,LV_OPA_TRANSP);
}

static void shell_hide_launch_overlay(shell_state*state){
	if(!state)return;
	state->launch_overlay_cleanup_pending=false;
	state->launch_overlay_cleanup_due_ms = 0;
	if(!state->launch_overlay)return;
	shell_cancel_animation(state->launch_overlay);
	shell_cancel_animation(state->launch_overlay_icon);
	lv_obj_delete(state->launch_overlay);
	state->launch_overlay=NULL;
	state->launch_overlay_icon=NULL;
	state->launch_overlay_title=NULL;
	if(state->mobile_home_snapshot_img&&
		!lv_obj_has_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN))
		state->mobile_home_snapshot_restore_pending=true;
}

static void shell_abort_launch(shell_state*state,const char*reason){
	if(!state||!state->launch_waiting)return;
	state->launch_waiting=false;
	state->launch_window_id=0;
	state->launch_measure_logged=true;
	shell_hide_launch_overlay(state);
	fprintf(stderr,"desktop-shell: app launch %s %s\n",
		state->launch_program,reason?reason:"failed before first frame");
	state->launch_pid=0;
	state->launch_application[0]=0;
	if(state->ui_mode==SHELL_MODE_MOBILE&&
		state->mobile_view==SHELL_MOBILE_APP&&!state->active_window_id){
		/* No window of it came: the next application, whoever starts it, is a change. */
		state->mobile_foreground_app=false;
		shell_go_home(state);
	}
}

/* Whether window is the one the launch waits for, with something to be seen in it. */
static bool shell_launch_window_ready(const shell_state*state,const struct wm_window_info*window){
	if(!(window->flags&WINDOW_STATE_VISIBLE)||!window->frame)return false;
	if(state->launch_window_id)
		return window->id==state->launch_window_id&&window->birth==state->launch_window_birth&&
			window->frame>state->launch_wait_frame;
	return desktop_shell_launch_window_matches(
		window->application,window->owner_pid,state->launch_application,state->launch_pid
	);
}

/* The window that was to come back closed instead. */
static bool shell_launch_window_gone(
	const shell_state*state,const struct wm_window_info*windows,size_t count
){
	if(!state->launch_waiting||!state->launch_window_id)return false;
	for(size_t index=0;index<count;index++)
		if(windows[index].id==state->launch_window_id&&
			windows[index].birth==state->launch_window_birth)return false;
	return true;
}

static void shell_anim_launch_expand(void*object,int32_t value){
	lv_obj_t*overlay=object;
	int32_t ws_w,ws_h,ox,oy,ow,oh,r0,x,y,w,h,r;
	if(!overlay||overlay!=shell_main.launch_overlay)return;
	ws_w=(int32_t)shell_main.width;
	ws_h=(int32_t)(shell_main.height>shell_main.status_h+shell_main.nav_h?
		shell_main.height-shell_main.status_h-shell_main.nav_h:shell_main.height);
	ox=shell_main.launch_origin_x;
	oy=shell_main.launch_origin_y-(int32_t)shell_main.status_h;
	ow=(int32_t)shell_main.launch_origin_w;
	oh=(int32_t)shell_main.launch_origin_h;
	r0=(int32_t)shell_prefs_scale(28U,shell_main.prefs.dpi);
	x=ox+(int32_t)(((int64_t)(0-ox)*value)/1024);
	y=oy+(int32_t)(((int64_t)(0-oy)*value)/1024);
	w=ow+(int32_t)(((int64_t)(ws_w-ow)*value)/1024);
	h=oh+(int32_t)(((int64_t)(ws_h-oh)*value)/1024);
	r=r0-(int32_t)(((int64_t)r0*value)/1024);
	if(w<1)w=1;
	if(h<1)h=1;
	if(r<0)r=0;
	lv_obj_set_pos(overlay,x,y);
	lv_obj_set_size(overlay,w,h);
	lv_obj_set_style_radius(overlay,r,0);
}

static void shell_use_mobile_home_snapshot(shell_state *state){
	lv_display_t *disp;
	bool prev_inv;

	if(!state||!state->mobile_workspace||!state->mobile_home_layer||
		!state->mobile_home_snapshot_valid||state->search_query_length||
		!state->mobile_home_signature_valid||
		state->mobile_home_snapshot_sig!=state->mobile_home_signature)
		return;
	disp=state->window?aux_lv_window_display(state->window):NULL;
	prev_inv=disp?lv_display_is_invalidation_enabled(disp):false;
	if(disp)
		lv_display_enable_invalidation(disp,false);
	if(!state->mobile_home_snapshot_img){
		state->mobile_home_snapshot_img=lv_image_create(state->mobile_workspace);
		if(state->mobile_home_snapshot_img){
			shell_track_owned_object(state,state->mobile_home_snapshot_img);
			lv_obj_clear_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_CLICKABLE);
			lv_obj_align(state->mobile_home_snapshot_img,LV_ALIGN_TOP_LEFT,0,0);
			lv_obj_move_to_index(state->mobile_home_snapshot_img,0);
		}
	}
	if(state->mobile_home_snapshot_img){
		lv_obj_add_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN);
		lv_image_set_src(state->mobile_home_snapshot_img,&state->mobile_home_snapshot_dsc);
		lv_obj_clear_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
		state->mobile_home_snapshot_restore_pending=false;
	}
	if(disp)
		lv_display_enable_invalidation(disp,prev_inv);
}

static void shell_show_launch_overlay(shell_state*state){
	lv_obj_t*icon,*title;
	int32_t ws_w,ws_h;
	bool from_icon,again;
	if(!state||!state->mobile_workspace||!state->launch_waiting||
		!state->launch_program[0])return;
	shell_hide_launch_overlay(state);
	/* Swap the cached Home snapshot behind launch_overlay to avoid redrawing 16 icons per frame. */
	shell_use_mobile_home_snapshot(state);
	state->launch_overlay=lv_obj_create(state->mobile_workspace);
	if(!state->launch_overlay)return;
	shell_track_owned_object(state,state->launch_overlay);
	/* Built anew, as the output turned: the window comes in as it would have, over a card at rest. */
	again=state->launch_card_shown;
	from_icon=!again&&shell_motion_enabled(state)&&state->launch_origin_valid&&
		state->launch_origin_w&&state->launch_origin_h;
	if(!again)state->launch_card_titled=!from_icon;
	state->launch_card_shown=true;
	ws_w=(int32_t)state->width;
	ws_h=(int32_t)(state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:state->height);
	if(from_icon){
		shell_anim_launch_expand(state->launch_overlay,SHELL_LAUNCH_CARD_START);
	}else{
		lv_obj_set_size(state->launch_overlay,ws_w,ws_h);
		lv_obj_set_pos(state->launch_overlay,0,0);
		lv_obj_set_style_radius(state->launch_overlay,0,0);
	}
	lv_obj_set_style_bg_color(state->launch_overlay,state->theme.surface,0);
	lv_obj_set_style_bg_opa(state->launch_overlay,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(state->launch_overlay,0,0);
	lv_obj_set_style_pad_all(state->launch_overlay,0,0);
	if(state->launch_card_titled){
		lv_obj_set_flex_flow(state->launch_overlay,LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(
			state->launch_overlay,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
		);
	}
	shell_harden_chrome(state->launch_overlay);
	/* Reuse the already-cached Home icon size to avoid synchronous icon IPC/decode on launch. */
	icon=shell_create_icon_tile(
		state,state->launch_overlay,state->launch_program,
		shell_prefs_scale(SHELL_MOBILE_ICON_SIZE,state->prefs.dpi),
		shell_prefs_scale(32U,state->prefs.dpi)
	);
	state->launch_overlay_icon=icon;
	state->launch_overlay_title=NULL;
	lv_obj_set_style_opa(state->launch_overlay,LV_OPA_COVER,0);
	if(!state->launch_card_titled&&icon)lv_obj_center(icon);
	if(from_icon){
		lv_anim_t anim;
		lv_anim_init(&anim);
		lv_anim_set_var(&anim,state->launch_overlay);
		lv_anim_set_exec_cb(&anim,shell_anim_launch_expand);
		lv_anim_set_values(&anim,SHELL_LAUNCH_CARD_START,1024);
		/* The window comes in when this is over. */
		lv_anim_set_duration(&anim,WM_LAUNCH_CARD_MS);
		lv_anim_set_path_cb(&anim, shell_anim_path_quad_out);
		lv_anim_start(&anim);
	}else if(state->launch_card_titled){
		title=lv_label_create(state->launch_overlay);
		aux_lv_label_setup_ttf(title,aux_lv_font_normal(),0,state->active_title[0]?
			state->active_title:_("Launching application"));
		lv_obj_set_style_text_color(title,state->theme.foreground,0);
		lv_obj_set_style_pad_top(title,(int32_t)shell_prefs_scale(16U,state->prefs.dpi),0);
		state->launch_overlay_title=title;
		if(!again&&shell_motion_enabled(state)){
			int32_t slide_y=(int32_t)shell_prefs_scale(28U,state->prefs.dpi);
			if(icon){
				lv_obj_set_style_translate_y(icon,slide_y,0);
				shell_start_animation(state,icon,shell_anim_translate_y,slide_y,0,180U);
			}
			if(title){
				lv_obj_set_style_translate_y(title,slide_y,0);
				shell_start_animation(state,title,shell_anim_translate_y,slide_y,0,180U);
			}
		}
	}
}

/* Text and marks drawn straight on the wallpaper: dark on light wallpapers, white elsewhere. */
static lv_color_t shell_mobile_overlay_color(const shell_state *state)
{
	if (state->prefs.theme == SHELL_PREFS_THEME_HIGH_CONTRAST)
		return state->theme.foreground;
	if (shell_wallpaper_is_light(state->prefs.wallpaper, state->prefs.theme))
		return lv_color_hex(0x1c1c1e);
	return lv_color_white();
}

/*
 * Over home and recents the bars are clear so the wallpaper runs edge to edge;
 * behind an application they take the theme's surface, as a phone's do.
 */
static void shell_refresh_mobile_nav_opts(shell_state *state, bool animate)
{
	bool solid = state->mobile_view == SHELL_MOBILE_APP ||
		(state->mobile_view == SHELL_MOBILE_HOME &&
		 state->mobile_foreground_app);
	bool recents=state->mobile_view==SHELL_MOBILE_TASKS;
	bool anim_scrim=recents&&state->mobile_tasks_scrim_anim&&shell_motion_enabled(state);
	bool scrim_running=recents&&!anim_scrim&&lv_anim_get(state,shell_anim_recents_scrim)!=NULL;
	lv_color_t ink = solid ? state->theme.foreground :
		(recents ? lv_color_white() : shell_mobile_overlay_color(state));
	lv_color_t bar_bg=(recents&&!state->wallpaper_object)?lv_color_black():state->theme.surface;
	lv_opa_t bar_opa=solid?LV_OPA_COVER:
		((recents&&!state->wallpaper_object)?(anim_scrim?LV_OPA_TRANSP:LV_OPA_50):LV_OPA_TRANSP);
	lv_obj_t*bars[]={state->mobile_status,state->mobile_nav};
	state->mobile_tasks_scrim_anim=false;
	if(!scrim_running)lv_anim_delete(state,shell_anim_recents_scrim);
	lv_anim_delete(state, shell_anim_mobile_bars_opa);
	for (size_t bar = 0; bar < ARRAY_SIZE(bars); bar++) {
		if (!bars[bar])
			continue;
		lv_obj_set_style_bg_color(bars[bar], bar_bg, 0);
	}
	if (!scrim_running) {
		if (animate && shell_motion_enabled(state) &&
		    bar_opa != state->mobile_bars_opa) {
			lv_anim_t anim;

			lv_anim_init(&anim);
			lv_anim_set_var(&anim, state);
			lv_anim_set_exec_cb(&anim, shell_anim_mobile_bars_opa);
			lv_anim_set_values(&anim, state->mobile_bars_opa, bar_opa);
			lv_anim_set_duration(&anim, 180U);
			lv_anim_set_path_cb(&anim, shell_anim_path_quad_out);
			lv_anim_start(&anim);
		} else {
			shell_anim_mobile_bars_opa(state, bar_opa);
		}
	}
	if(anim_scrim){
		lv_anim_t anim;
		lv_anim_init(&anim);
		lv_anim_set_var(&anim,state);
		lv_anim_set_exec_cb(&anim,shell_anim_recents_scrim);
		lv_anim_set_values(&anim,LV_OPA_TRANSP,LV_OPA_50);
		lv_anim_set_duration(&anim,210U);
		lv_anim_set_path_cb(&anim,shell_anim_path_quad_out);
		lv_anim_start(&anim);
	}
	if(state->clock_label)lv_obj_set_style_text_color(state->clock_label,ink,0);
	if(state->status_icons)lv_obj_set_style_text_color(state->status_icons,ink,0);
	if(!state->mobile_nav)return;
	for(uint32_t index=0;index<lv_obj_get_child_count(state->mobile_nav);index++){
		lv_obj_t*child=lv_obj_get_child(state->mobile_nav,(int32_t)index);
		lv_obj_t*mark=child?lv_obj_get_child(child,0):NULL;
		/* The gesture pill is the bar's only child and has no mark of its own. */
		if(!mark){
			if(child)lv_obj_set_style_bg_color(child,ink,0);
			continue;
		}
		lv_obj_set_style_text_color(mark,ink,0);
		lv_obj_set_style_border_color(mark,ink,0);
	}
	shell_refresh_gesture_chrome(state);
}

static void shell_refresh_mobile_nav(shell_state *state)
{
	shell_refresh_mobile_nav_opts(state, true);
}

static void shell_refresh_gesture_chrome(shell_state*state){
	uint64_t now=shell_now_ms();
	lv_obj_t*indicator=NULL;
	bool reveal_status=false,reveal_navigation=false;
	if(state->gesture_chrome_revealed&&state->gesture_chrome_revealed_until_ms&&
		now>=state->gesture_chrome_revealed_until_ms){
		state->gesture_chrome_revealed=false;
		state->gesture_chrome_revealed_until_ms=0;
		state->gesture_chrome_revealed_edge=0;
	}
	(void)desktop_shell_mobile_navigation_reveal_bars(
		state->gesture_chrome_revealed?state->gesture_chrome_revealed_edge:UINT32_MAX,
		&reveal_status,&reveal_navigation
	);
	bool hidden=state->ui_mode==SHELL_MODE_MOBILE&&
		state->prefs.nav==SHELL_PREFS_NAV_GESTURES&&state->navigation_immersive&&
		state->mobile_view==SHELL_MOBILE_APP&&!state->gesture_chrome_revealed;
	if(state->mobile_status){
		if(hidden||state->tv||(
			state->gesture_chrome_revealed&&
			!reveal_status
		))lv_obj_add_flag(state->mobile_status,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_clear_flag(state->mobile_status,LV_OBJ_FLAG_HIDDEN);
	}
	if(state->mobile_nav){
		if(hidden||state->tv||(
			state->gesture_chrome_revealed&&
			!reveal_navigation
		))lv_obj_add_flag(state->mobile_nav,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_clear_flag(state->mobile_nav,LV_OBJ_FLAG_HIDDEN);
		if(state->prefs.nav==SHELL_PREFS_NAV_GESTURES&&
			lv_obj_get_child_count(state->mobile_nav)){
			indicator=lv_obj_get_child(state->mobile_nav,0);
			if(indicator&&shell_prefs_gesture_handle_shown(
				&state->prefs,state->navigation_handle_visible
			))
				lv_obj_clear_flag(indicator,LV_OBJ_FLAG_HIDDEN);
			else if(indicator)lv_obj_add_flag(indicator,LV_OBJ_FLAG_HIDDEN);
		}
	}
}

/* The watch lays out all its views anew; the phone's layers would come to lie over them. */
static void shell_refresh_watch_workspace(shell_state*state){
	shell_hide_launch_overlay(state);
	if(shell_build_watch_ui(state,(lv_obj_t*)aux_lv_window_screen(state->window))<0){
		fprintf(stderr,"desktop-shell: watch workspace: %s\n",strerror(errno));
		return;
	}
	if(state->mobile_view==SHELL_MOBILE_APP&&state->launch_waiting)shell_show_launch_overlay(state);
	(void)shell_update_clock(state);
	shell_refresh_status_bar(state);
}

static void shell_refresh_mobile_workspace(shell_state*state){
	if(state->watch_mode){
		shell_refresh_watch_workspace(state);
		return;
	}
	if(state->mobile_view==SHELL_MOBILE_TASKS&&state->mobile_tasks_exiting)return;
	if(state->mobile_workspace)shell_cancel_animation(state->mobile_workspace);
	if(state->mobile_view!=SHELL_MOBILE_TASKS){
		lv_anim_delete(state,shell_anim_recents_scrim);
		state->mobile_tasks_exiting=false;
		state->task_drag_active=false;
		state->task_drag_locked=false;
		state->task_drag_card=NULL;
		state->task_drag_row=NULL;
		state->task_dismissing=false;
		state->task_dismiss_id=0;
		state->task_dismiss_birth=0;
	}
	if(state->mobile_view!=SHELL_MOBILE_APP){
		state->gesture_chrome_revealed=false;
		state->gesture_chrome_revealed_until_ms=0;
		state->gesture_chrome_revealed_edge=0;
	}
	/* Leaving the application leaves nothing for the shade to sit over. */
	if(state->mobile_view!=SHELL_MOBILE_APP){
		if(!state->shade_open&&!state->shade_closing)
			shell_set_shade_overlay(state,false);
		if(shell_is_handheld(state)){
			(void)desktop_shell_handheld_cancel_overlay(&state->handheld);
			shell_destroy_handheld_overlay(state);
		}
	}
	if(state->mobile_view==SHELL_MOBILE_HOME&&state->car_mode)shell_build_car_home(state);
	else if(state->mobile_view==SHELL_MOBILE_HOME)shell_build_mobile_home(state);
	else if(state->mobile_view==SHELL_MOBILE_TASKS){
		if(!shell_build_mobile_tasks(state))return;
	}else if(state->mobile_task_grid||state->mobile_task_empty)
		shell_build_mobile_home(state);
	else if((!state->active_window_id&&!state->launch_waiting)||
		(state->launch_waiting&&!state->mobile_app_grid))shell_build_mobile_app(state);
	else state->mobile_tasks_signature_valid=false;
	if(state->mobile_view==SHELL_MOBILE_APP&&state->launch_waiting)
		shell_show_launch_overlay(state);
	else shell_hide_launch_overlay(state);
	shell_refresh_mobile_nav(state);
	shell_refresh_status_bar(state);
	return;
}

static void shell_handheld_reset_gestures(shell_state*state){
	if(!state)return;
	state->dragging_gesture=false;
	state->shade_dragging=false;
	state->press_x=0;
	state->press_y=0;
	state->press_ms=0;
	state->shade_press_y=0;
	state->handheld.gesture_generation=
		state->handheld.gesture_generation+1U?:1U;
}

static bool shell_process_stopped(int32_t pid){
	char path[64],buffer[256];
	char*paren;
	int fd,n;
	if(pid<=0)return false;
	if(snprintf(path,sizeof(path),"/proc/%d/stat",pid)<0)return false;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return false;
	n=(int)read(fd,buffer,sizeof(buffer)-1U);
	(void)close(fd);
	if(n<=0)return false;
	buffer[n]=0;
	paren=strrchr(buffer,')');
	return paren&&paren[1]==' '&&(paren[2]=='T'||paren[2]=='t');
}

struct shell_handheld_pause_rollback{
	shell_state*state;
	uint32_t focus;
};

static int shell_handheld_resume_rollback(void*opaque,uint32_t generation){
	struct shell_handheld_pause_rollback*rollback=opaque;
	sigset_t previous;
	int result;
	if(!rollback||!rollback->state||!rollback->focus){errno=EINVAL;return -1;}
	if(shell_hold_child_signal(&previous)<0)return -1;
	result=gui_wm_client_handheld_lifecycle_state(
		rollback->state->wm_path,rollback->focus,"Resume",generation,
		NULL,NULL,NULL);
	if(result>=0)result=gui_wm_client_handheld_lifecycle_ack(
		rollback->state->wm_path,rollback->focus,"Resume",generation
	);
	shell_release_child_signal(&previous);
	return result<0?-1:0;
}

static int shell_handheld_pause_app(shell_state*state,uint32_t focus,uint32_t generation){
	struct shell_handheld_pause_rollback rollback={.state=state,.focus=focus};
	sigset_t previous;
	int32_t owner_pid=0;
	bool paused=false,target_gone=false;
	int result;
	if(shell_hold_child_signal(&previous)<0)return -1;
	result=gui_wm_client_handheld_lifecycle_state(
		state->wm_path,focus,"Pause",generation,
		&paused,&owner_pid,&target_gone
	);
	result=desktop_shell_handheld_pause_validate(
		result,target_gone,paused,owner_pid,
		owner_pid>0&&shell_process_stopped(owner_pid),generation,
		shell_handheld_resume_rollback,&rollback
	);
	if(!result)result=gui_wm_client_handheld_lifecycle_ack(
		state->wm_path,focus,"Pause",generation
	);
	shell_release_child_signal(&previous);
	return result<0?-1:0;
}

static int shell_handheld_pause_ui(void*opaque,uint32_t generation){
	shell_state*state=opaque;
	uint32_t focus;
	uint64_t focus_birth=0;
	(void)generation;
	if(!state){errno=EINVAL;return -1;}
	focus=state->mobile_view==SHELL_MOBILE_APP?
		desktop_shell_handheld_input_target(
			shell_handheld_focused_window(state,&focus_birth),state->active_window_id
		):0;
	if(focus&&!focus_birth&&focus==state->active_window_id)focus_birth=state->active_window_birth;
	if(desktop_shell_handheld_save_context(
		&state->handheld,focus,(uint32_t)state->mobile_view
	)<0)return -1;
	if(focus&&shell_handheld_pause_app(state,focus,generation)<0)return -1;
	if(focus)state->handheld_lifecycle_ok=true;
	state->handheld_saved_birth=focus_birth;
	state->handheld_saved_group=lv_group_get_default();
	state->handheld_saved_focus=state->handheld_saved_group?
		lv_group_get_focused(state->handheld_saved_group):NULL;
	state->handheld_saved_shade_open=state->shade_open;
	shell_handheld_reset_gestures(state);
	shell_handheld_neutralize_inputs(state);
	if(state->shade_open)shell_set_shade_open(state,false);
	return 0;
}

static int shell_handheld_restore_app(
	shell_state*state,uint32_t generation,uint32_t focus,uint32_t view
){
	bool view_changed;
	bool target_gone=false;
	if(focus&&gui_wm_client_handheld_lifecycle_state(
		state->wm_path,focus,"Resume",generation,
		NULL,NULL,&target_gone
	)<0)return -1;
	if(focus)state->handheld_lifecycle_ok=true;
	if(state->handheld_overlay_window)
		(void)shell_set_overlay_visible(state->handheld_overlay_window,false);
	if(view==SHELL_MOBILE_APP&&focus&&gui_wm_client_activate(
		state->wm_path,focus,state->handheld_saved_birth
	)<0)return -1;
	if(view!=SHELL_MOBILE_APP&&gui_wm_client_activate(
		state->wm_path,aux_lv_window_id(state->window),0
	)<0)return -1;
	(void)generation;
	view_changed=state->mobile_view!=(shell_mobile_view)view;
	state->mobile_view=(shell_mobile_view)view;
	state->active_window_id=view==SHELL_MOBILE_APP?focus:0;
	state->active_window_birth=state->active_window_id?state->handheld_saved_birth:0;
	if(view_changed)shell_refresh_mobile_workspace(state);
	if(state->handheld_saved_group){
		lv_group_set_default(state->handheld_saved_group);
		if(state->handheld_saved_focus&&
			lv_obj_is_valid(state->handheld_saved_focus)&&
			lv_obj_get_group(state->handheld_saved_focus)==state->handheld_saved_group)
			lv_group_focus_obj(state->handheld_saved_focus);
	}
	shell_set_shade_open(state,state->handheld_saved_shade_open);
	shell_handheld_reset_gestures(state);
	if(focus&&gui_wm_client_handheld_lifecycle_ack(
		state->wm_path,focus,"Resume",generation
	)<0)return -1;
	return 0;
}

static int shell_handheld_restore(
	void*opaque,uint32_t generation,uint32_t focus,uint32_t view
){
	shell_state*state=opaque;
	sigset_t previous;
	int result;
	if(!state||view>SHELL_MOBILE_TASKS){errno=EINVAL;return -1;}
	if(shell_hold_child_signal(&previous)<0)return -1;
	result=shell_handheld_restore_app(state,generation,focus,view);
	shell_release_child_signal(&previous);
	return result;
}

static int shell_create_handheld_overlay(shell_state*state){
	struct aux_lv_window_create options={
		.output=state->output,
		.width=state->width,
		.height=state->height,
		.dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		.title=SHELL_HANDHELD_OVERLAY_TITLE,
		.role=WINDOW_ROLE_SHELL,
		.decorated=false,
		.fullscreen=true,
		.disable_keypad=false,
		.disable_cursor=true,
		.start_hidden=true,
		.transparent=false,
		.own_accessibility=true,
		.event_observer=shell_observe_window_event,
		.event_opaque=state,
	};
	lv_obj_t*screen;
	if(!state||state->handheld_overlay_window){errno=EINVAL;return -1;}
	state->handheld_overlay_window=aux_lv_window_create(&options);
	if(!state->handheld_overlay_window)return -1;
	screen=(lv_obj_t*)aux_lv_window_screen(state->handheld_overlay_window);
	if(!screen){shell_destroy_handheld_overlay(state);errno=ENODEV;return -1;}
	shell_apply_display_theme(state,screen);
	lv_obj_set_style_bg_color(screen,state->theme.background,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(screen,0,0);
	lv_obj_set_style_pad_all(screen,0,0);
	shell_harden_chrome(screen);
	state->handheld_overlay=screen;
	return 0;
}

static void shell_destroy_handheld_overlay(shell_state*state){
	if(!state)return;
	if(state->handheld_overlay_window)
		aux_lv_window_destroy(state->handheld_overlay_window);
	state->handheld_overlay_window=NULL;
	state->handheld_overlay=NULL;
}

static void shell_refresh_handheld_overlay(shell_state*state){
	lv_obj_t*label;
	const char*text;
	if(!shell_is_handheld(state))return;
	if(state->handheld.phase==DESKTOP_SHELL_HANDHELD_ACTIVE){
		if(state->handheld_overlay_window)
			(void)shell_set_overlay_visible(state->handheld_overlay_window,false);
		return;
	}
	text="Paused";
	if(!state->handheld_overlay_window&&shell_create_handheld_overlay(state)<0)return;
	if(!state->handheld_overlay)return;
	shell_clear_children(state->handheld_overlay);
	label=lv_label_create(state->handheld_overlay);
	if(!label)return;
	aux_lv_label_setup_ttf(label,aux_lv_font_large(),0,text);
	lv_obj_set_style_text_color(label,state->theme.foreground,0);
	lv_obj_center(label);
	if(gui_wm_client_show_fullscreen(
		state->wm_path,aux_lv_window_id(state->handheld_overlay_window)
	)<0)return;
	if(shell_set_overlay_visible(state->handheld_overlay_window,true)<0)return;
	(void)gui_wm_client_activate(
		state->wm_path,aux_lv_window_id(state->handheld_overlay_window),0
	);
	(void)aux_lv_window_present(state->handheld_overlay_window);
}

static void shell_task_signature_add(
	uint64_t*signature,const void*value,size_t length
){
	const unsigned char*bytes=value;
	for(size_t offset=0;offset<length;offset++){
		*signature^=bytes[offset];
		*signature*=UINT64_C(1099511628211);
	}
}

static uint64_t shell_task_signature(
	const struct wm_window_info*windows,size_t count,bool include_geometry,
	uint32_t previous_active
){
	uint64_t signature=UINT64_C(1469598103934665603);
	size_t selected=desktop_shell_taskbar_active_index(
		windows,count,previous_active
	);
	uint32_t active=selected<count?windows[selected].id:0;
	shell_task_signature_add(&signature,&count,sizeof(count));
	shell_task_signature_add(&signature,&active,sizeof(active));
	for(size_t index=0;index<count;index++){
		const struct wm_window_info*window=&windows[index];
		uint32_t flags=window->flags&WINDOW_STATE_VISIBLE;
		uint32_t title_length=(uint32_t)strnlen(window->title,sizeof(window->title));
		shell_task_signature_add(&signature,&window->id,sizeof(window->id));
		shell_task_signature_add(&signature,&window->birth,sizeof(window->birth));
		shell_task_signature_add(
			&signature,&window->desktop_id,sizeof(window->desktop_id)
		);
		shell_task_signature_add(&signature,&flags,sizeof(flags));
		if(include_geometry){
			shell_task_signature_add(&signature,&window->width,sizeof(window->width));
			shell_task_signature_add(&signature,&window->height,sizeof(window->height));
		}
		shell_task_signature_add(&signature,&title_length,sizeof(title_length));
		shell_task_signature_add(&signature,window->title,title_length);
	}
	return signature;
}

static void shell_mobile_mru_update(
	shell_state*state,const struct wm_window_info*windows,size_t count
){
	if(!state||state->ui_mode!=SHELL_MODE_MOBILE||!windows)return;
	for(size_t index=0;index<count;index++)
		if((windows[index].flags&WINDOW_STATE_VISIBLE)&&
			(windows[index].flags&WINDOW_STATE_FOCUSED)){
			(void)desktop_shell_mobile_mru_note(
				&state->mobile_mru,windows[index].id,windows[index].birth
			);
			return;
		}
}

static bool shell_refresh_tasks(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0;
	uint64_t signature;
	if(!state||!state->wm_path)return false;
	if(state->ui_mode==SHELL_MODE_DESKTOP&&shell_sync_desktops(state)<0)
		return false;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return false;
	if(shell_launch_window_gone(state,windows,count)){
		free(windows);
		state->active_window_id=0;
		state->active_window_birth=0;
		shell_abort_launch(state,"closed before it was seen");
		return true;
	}
	if(state->launch_waiting&&
		(state->launch_window_id||state->launch_application[0]||state->launch_pid)){
		for(size_t index=0;index<count;index++){
			const struct wm_window_info*window=&windows[index];
			if(!shell_launch_window_ready(state,window))continue;
			state->launch_window_id=0;
			state->active_window_id=window->id;
			state->active_window_birth=window->birth;
			if(window->title[0]){
				strncpy(state->active_title,window->title,sizeof(state->active_title)-1);
				state->active_title[sizeof(state->active_title)-1]=0;
			}
			state->launch_waiting=false;
			if (shell_motion_enabled(state)) {
				uint64_t now = shell_now_ms();

				state->wm_transition_quiet_until_ms = now + WM_LAUNCH_CARD_MS + WM_LAUNCH_FADE_MS;
				state->launch_overlay_cleanup_due_ms = state->wm_transition_quiet_until_ms + 100U;
			}
			if(!state->launch_measure_logged){
				uint64_t elapsed=shell_now_ms()-state->launch_started_ms;
				fprintf(stderr,"desktop-shell: app first frame %s %llu ms\n",
					state->launch_program,(unsigned long long)elapsed);
				state->launch_measure_logged=true;
			}
			/* The window fades in over the card once that has grown; it goes once it is covered. */
			if(state->launch_overlay&&shell_motion_enabled(state)){
				state->launch_overlay_cleanup_pending=true;
				state->mobile_app_bars_due_ms = 0;
			}else{
				shell_hide_launch_overlay(state);
			}
			break;
		}
	}
	{
		bool has_visible = false;

		for (size_t index = 0; index < count; index++) {
			if ((windows[index].flags & WINDOW_STATE_VISIBLE) &&
			    windows[index].frame) {
				has_visible = true;
				break;
			}
		}
		if (state->ui_mode == SHELL_MODE_MOBILE &&
		    state->mobile_foreground_app != has_visible) {
			state->mobile_foreground_app = has_visible;
			if (has_visible && shell_motion_enabled(state)) {
				uint64_t quiet = shell_now_ms() + 240U;

				if (state->wm_transition_quiet_until_ms < quiet)
					state->wm_transition_quiet_until_ms = quiet;
			}
			if (state->mobile_view == SHELL_MOBILE_HOME &&
			    !state->launch_waiting) {
				/* Something else started or raised it: it is in front all the same. */
				if (has_visible)
					shell_enter_front_app(state);
				else
					shell_refresh_mobile_nav_opts(state, false);
				shell_chrome_dirty = true;
			}
		}
	}
	shell_mobile_mru_update(state,windows,count);
	signature=shell_task_signature(
		windows,count,state->ui_mode==SHELL_MODE_MOBILE,
		state->active_window_id
	);
	free(windows);
	if(state->task_signature_valid&&state->task_signature==signature)return false;
	state->task_signature=signature;
	state->task_signature_valid=true;
	shell_chrome_dirty=true;
	return true;
}

static bool shell_mobile_apply_task_change(
	shell_state*state,bool tasks_changed,bool*changed,
	shell_mobile_task_refresh_fn refresh_tasks,
	shell_mobile_workspace_refresh_fn refresh_workspace
){
	shell_mobile_task_change_action action;
	if(!state||!refresh_tasks||!refresh_workspace)return false;
	action=shell_mobile_task_change_action_for(state,tasks_changed);
	switch(action){
	case SHELL_MOBILE_TASK_CHANGE_REFRESH_RECENTS:
		if(refresh_tasks(state)){
			refresh_workspace(state);
			if(changed)*changed=true;
			return true;
		}
		break;
	default:
		break;
	}
	return false;
}

bool desktop_shell_mobile_launch_refresh_needed(
	bool home,bool tasks_changed,bool launch_waiting
){
	(void)home,(void)launch_waiting;
	return tasks_changed;
}

static bool shell_update_clock(shell_state*state){
	const char*shown;
	if(!state||!state->clock_label)return false;
	shell_refresh_clock_text();
	if(state->ui_mode!=SHELL_MODE_MOBILE)return false;
	shown=lv_label_get_text(state->clock_label);
	if (state->shade_clock)
		lv_label_set_text(state->shade_clock, shell_clock_text);
	if(shown&&!strcmp(shown,shell_clock_text))return false;
	lv_label_set_text(state->clock_label,shell_clock_text);
	return true;
}

/*
 * The clock leads on the left and the status icons trail on the right, as on
 * a phone; a cutout on the left half swaps them so the clock clears it.
 */
static void shell_build_status_chrome(shell_state*state){
	uint32_t dpi=state->car_mode&&state->prefs.dpi<160U?
		160U:state->prefs.dpi;
	uint32_t hpad = shell_prefs_scale(SHELL_MOBILE_EDGE + 4U, dpi);
	uint32_t pad_left, pad_right;
	lv_obj_t*bar=state->mobile_status,*trail;
	bool cutout_left=shell_prefs_cutout_left(&state->prefs,state->width,state->height,
		state->rotation);
	if (state->height * 10U > state->width * 19U) {
		uint32_t corner_pad = shell_prefs_scale(22U, dpi);

		if (hpad < corner_pad)
			hpad = corner_pad;
	}
	pad_left = hpad > state->safe_insets.left ? hpad : state->safe_insets.left;
	pad_right = hpad > state->safe_insets.right ? hpad : state->safe_insets.right;
	lv_obj_set_style_pad_left(bar, (int32_t)pad_left, 0);
	lv_obj_set_style_pad_right(bar, (int32_t)pad_right, 0);
	lv_obj_set_style_pad_ver(bar,0,0);
	lv_obj_set_flex_flow(bar,cutout_left?LV_FLEX_FLOW_ROW_REVERSE:LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bar,LV_FLEX_ALIGN_SPACE_BETWEEN,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	state->clock_label=lv_label_create(bar);
	aux_lv_label_setup_ttf(
		state->clock_label,
		state->car_mode?aux_lv_font_px(28U):aux_lv_font_normal(),0,"--:--"
	);
	lv_obj_clear_flag(state->clock_label,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(state->clock_label,LV_OBJ_FLAG_EVENT_BUBBLE);
	trail=lv_obj_create(bar);
	lv_obj_set_size(trail,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(trail,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(trail,0,0);
	lv_obj_set_style_pad_all(trail,0,0);
	lv_obj_set_style_pad_column(trail,(int32_t)shell_prefs_scale(6U,dpi),0);
	lv_obj_set_flex_flow(trail,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(trail,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_clear_flag(trail,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(trail,LV_OBJ_FLAG_EVENT_BUBBLE);
	state->notif_badge=lv_label_create(trail);
	aux_lv_label_setup_ttf(state->notif_badge,aux_lv_font_small(),0,"");
	lv_obj_clear_flag(state->notif_badge,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(state->notif_badge,LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_set_style_bg_color(state->notif_badge,state->theme.accent,0);
	lv_obj_set_style_bg_opa(state->notif_badge,LV_OPA_COVER,0);
	lv_obj_set_style_text_color(state->notif_badge,state->theme.accent_text,0);
	lv_obj_set_style_radius(state->notif_badge,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_pad_hor(state->notif_badge,(int32_t)shell_prefs_scale(6U,dpi),0);
	state->status_icons=lv_label_create(trail);
	aux_lv_label_setup_ttf(state->status_icons,aux_lv_font_small(),0,"");
	lv_obj_clear_flag(state->status_icons,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(state->status_icons,LV_OBJ_FLAG_EVENT_BUBBLE);
}

static void shell_build_mobile_nav_buttons(shell_state*state){
	if(!state->mobile_nav||state->prefs.nav==SHELL_PREFS_NAV_GESTURES)return;
	shell_clear_children(state->mobile_nav);
	lv_obj_set_flex_flow(state->mobile_nav,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		state->mobile_nav,LV_FLEX_ALIGN_SPACE_EVENLY,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_all(state->mobile_nav,0,0);
	/* Back, home, recents: the order accessibility reads the bar in. */
	shell_create_nav_button(state->mobile_nav,SHELL_NAV_GLYPH_BACK,shell_nav_back);
	shell_create_nav_button(state->mobile_nav,SHELL_NAV_GLYPH_HOME,shell_nav_home);
	shell_create_nav_button(state->mobile_nav,SHELL_NAV_GLYPH_TASKS,shell_nav_tasks);
	shell_refresh_mobile_nav(state);
}

static void shell_build_mobile_ui(shell_state*state,lv_obj_t*screen){
	uint32_t workspace_y;
	uint32_t workspace_h,shade_height,shade_limit;
	shell_update_safe_area(state);
	if(shell_is_handheld(state)){
		state->status_h=0;
		state->nav_h=0;
		state->mobile_status=NULL;
		state->mobile_nav=NULL;
		state->mobile_workspace=lv_obj_create(screen);
		if(!state->mobile_workspace)return;
		lv_obj_set_size(
			state->mobile_workspace,(int32_t)state->width,(int32_t)state->height
		);
		lv_obj_align(state->mobile_workspace,LV_ALIGN_TOP_LEFT,0,0);
		lv_obj_set_style_bg_color(state->mobile_workspace,state->theme.background,0);
		lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(state->mobile_workspace,0,0);
		lv_obj_set_style_radius(state->mobile_workspace,0,0);
		lv_obj_set_style_pad_all(state->mobile_workspace,0,0);
		lv_obj_clear_flag(state->mobile_workspace,LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_scrollbar_mode(state->mobile_workspace,LV_SCROLLBAR_MODE_OFF);
		lv_obj_add_flag(state->mobile_workspace,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(state->mobile_workspace,shell_gesture_event,LV_EVENT_ALL,NULL);
		shell_harden_chrome(state->mobile_workspace);
		state->shade_limit=(int32_t)state->height;
		state->shade_height=(int32_t)state->height;
		state->shade_scrim=shell_create_shade_scrim(state,screen);
		state->mobile_shade=shell_create_shade_panel(state,screen);
		shell_filter_apps(state);
		shell_refresh_mobile_workspace(state);
		shell_refresh_shade(state);
		if(lv_group_get_default()&&
			!lv_group_get_focused(lv_group_get_default()))
			lv_group_focus_next(lv_group_get_default());
		state->handheld_group=lv_group_get_default();
		shell_refresh_handheld_overlay(state);
		return;
	}
	workspace_y=state->status_h;
	workspace_h=state->height>state->status_h+state->nav_h?
		state->height-state->status_h-state->nav_h:1;
	shade_limit = state->height > state->nav_h ? state->height - state->nav_h : state->height;
	shade_height = workspace_h < 160U ? 160U : shade_limit;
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
	shell_build_status_chrome(state);
	shell_harden_chrome(state->mobile_status);
	state->mobile_nav=lv_obj_create(screen);
	lv_obj_set_size(state->mobile_nav,(int32_t)state->width,(int32_t)state->nav_h);
	lv_obj_align(state->mobile_nav,LV_ALIGN_BOTTOM_LEFT,0,0);
	shell_style_panel(state->mobile_nav);
	lv_obj_set_style_pad_all(state->mobile_nav,0,0);
	lv_obj_add_flag(state->mobile_nav,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_nav,shell_gesture_event,LV_EVENT_ALL,NULL);
	shell_harden_chrome(state->mobile_nav);
	if(state->prefs.nav==SHELL_PREFS_NAV_GESTURES){
		/* Keep a stable indicator object so hiding it never falls back to buttons. */
		lv_obj_t*indicator=lv_obj_create(state->mobile_nav);
		lv_obj_set_size(
			indicator,
			(int32_t)shell_prefs_scale(120,state->prefs.dpi),
			(int32_t)shell_prefs_scale(5,state->prefs.dpi)
		);
		lv_obj_set_style_bg_opa(indicator,LV_OPA_COVER,0);
		lv_obj_set_style_radius(indicator,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_border_width(indicator,0,0);
		lv_obj_clear_flag(indicator,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_center(indicator);
		if(!state->prefs.gesture_handle_visible)
			lv_obj_add_flag(indicator,LV_OBJ_FLAG_HIDDEN);
	}else shell_build_mobile_nav_buttons(state);
	/* Off the bar's row, at its right end as Android places its keyboard switch. */
	if((state->ime_button=shell_create_ime_button(state->mobile_nav,(int32_t)state->nav_h))){
		lv_obj_add_flag(state->ime_button,LV_OBJ_FLAG_IGNORE_LAYOUT);
		lv_obj_align(state->ime_button,LV_ALIGN_RIGHT_MID,0,0);
	}
	state->mobile_workspace=lv_obj_create(screen);
	lv_obj_set_size(state->mobile_workspace,(int32_t)state->width,(int32_t)workspace_h);
	lv_obj_align(state->mobile_workspace,LV_ALIGN_TOP_LEFT,0,(int32_t)workspace_y);
	if(state->tv){
		lv_obj_add_flag(state->mobile_status,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(state->mobile_nav,LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_size(
			state->mobile_workspace,(int32_t)state->tv_rect.width,(int32_t)state->tv_rect.height
		);
		lv_obj_align(state->mobile_workspace,LV_ALIGN_TOP_LEFT,state->tv_rect.x,state->tv_rect.y);
	}
	lv_obj_set_style_bg_color(state->mobile_workspace,state->theme.background,0);
	lv_obj_set_style_bg_opa(state->mobile_workspace,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(state->mobile_workspace,0,0);
	lv_obj_set_style_radius(state->mobile_workspace,0,0);
	lv_obj_set_style_pad_all(state->mobile_workspace,0,0);
	lv_obj_clear_flag(state->mobile_workspace,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scrollbar_mode(state->mobile_workspace,LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_flag(state->mobile_workspace,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(state->mobile_workspace,shell_gesture_event,LV_EVENT_ALL,NULL);
	shell_harden_chrome(state->mobile_workspace);
	state->shade_limit=state->shade_height;
	state->shade_scrim=shell_create_shade_scrim(state,screen);
	state->mobile_shade=shell_create_shade_panel(state,screen);
	shell_filter_apps(state);
	shell_refresh_mobile_workspace(state);
	shell_refresh_shade(state);
	shell_refresh_status_bar(state);
	shell_update_clock(state);
	lv_obj_move_foreground(state->mobile_status);
	lv_obj_move_foreground(state->mobile_nav);
	if (state->shade_scrim)
		lv_obj_move_foreground(state->shade_scrim);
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
		if(selected)lv_obj_add_state(button,LV_STATE_FOCUS_KEY);
		else lv_obj_remove_state(button,LV_STATE_FOCUS_KEY);
		if(icon_tile){
			lv_obj_set_style_border_color(icon_tile,state->m3.primary,0);
			lv_obj_set_style_border_width(icon_tile,selected?SHELL_PX(2U):0,0);
		}
	}
}

static lv_obj_t*shell_create_desktop_shortcut_widget(
	shell_state*state,lv_obj_t*parent,const desktop_shell_launcher_app*app,
	uint32_t width,uint32_t height,bool compact
){
	lv_obj_t*button,*icon_tile,*label;
	if(!state||!parent||!app)return NULL;
	button=lv_button_create(parent);
	if(!button)return NULL;
	lv_obj_set_size(button,(int32_t)width,(int32_t)height);
	/* Material state layers: the text colour, faint under the pointer and stronger pressed. */
	lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(button,state->m3.on_surface,LV_STATE_HOVERED);
	lv_obj_set_style_bg_opa(button,LV_OPA_10,LV_STATE_HOVERED);
	lv_obj_set_style_bg_color(button,state->m3.on_surface,LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,LV_OPA_20,LV_STATE_PRESSED);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_radius(button,SHELL_PX(16U),0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_outline_color(button,state->m3.primary,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_width(button,SHELL_PX(2U),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_pad(button,0,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_all(button,SHELL_PX(2U),0);
	lv_obj_set_style_pad_row(button,SHELL_PX(1U),0);
	lv_obj_set_flex_flow(button,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(
		button,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_user_data(button,(void*)app->program);
	shell_harden_chrome(button);
	icon_tile=shell_create_icon_tile(
		state,button,app->program,SHELL_SHORTCUT_ICON_SIZE,
		SHELL_SHORTCUT_IMAGE_SIZE
	);
	if(!icon_tile){
		lv_obj_delete(button);
		return NULL;
	}
	label=lv_label_create(button);
	aux_lv_label_setup_ttf(
		label,aux_lv_font_small(),(int32_t)width>SHELL_PX(4U)?(int32_t)width-SHELL_PX(4U):1,desktop_shell_launcher_app_title(app)
	);
	lv_label_set_long_mode(label,LV_LABEL_LONG_WRAP);
	lv_obj_set_height(label,compact?SHELL_PX(30U):SHELL_PX(34U));
	lv_obj_set_style_text_color(label,state->m3.on_surface,0);
	lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_clear_flag(label,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(button,shell_launch,LV_EVENT_CLICKED,(void*)app->program);
	return button;
}

static int shell_build_desktop_shortcut_widgets(shell_state*state,lv_obj_t*screen){
	desktop_shell_shortcut_layout layout;
	lv_obj_t*workspace,*dock;
	bool compact;
	if(!state||!screen){errno=EINVAL;return -1;}
	layout=desktop_shell_shortcut_layout_make(
		0,(int32_t)SHELL_PANEL_HEIGHT,state->width,
		state->height>SHELL_PANEL_HEIGHT?state->height-SHELL_PANEL_HEIGHT:0,
		state->dock_count,state->desktop_shortcut_page
	);
	state->desktop_shortcut_layout=layout;
	state->desktop_shortcut_page=layout.page.page;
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
	state->desktop_workspace=workspace;
	state->desktop_dock=NULL;
	if(!layout.page.shown||!layout.columns||!layout.rows)return 0;
	compact=layout.compact;
	dock=lv_obj_create(workspace);
	if(!dock){
		lv_obj_delete(workspace);
		state->desktop_workspace=NULL;
		return 0;
	}
	state->desktop_dock=dock;
	if(compact){
		int32_t border=lv_obj_get_style_border_width(dock,0);
		uint64_t dock_width=(uint64_t)layout.columns*layout.tile_width+
			(uint64_t)(layout.columns-1U)*layout.horizontal_gap+
			(uint64_t)SHELL_DOCK_PADDING_X*2U;
		int64_t dock_x=(int64_t)layout.grid_x-layout.workspace.x-
			SHELL_DOCK_PADDING_X;
		int64_t dock_y=(int64_t)layout.grid_y-layout.workspace.y-
			SHELL_DOCK_PADDING_Y;
		if(border<0)border=0;
		dock_width+=(uint64_t)(uint32_t)border*2U;
		dock_x-=border;
		dock_y-=border;
		if(dock_width>INT32_MAX||dock_x<INT32_MIN||dock_x>INT32_MAX||
			dock_y<INT32_MIN||dock_y>INT32_MAX){
			lv_obj_delete(workspace);
			state->desktop_workspace=NULL;
			state->desktop_dock=NULL;
			return 0;
		}
		lv_obj_set_pos(dock,(int32_t)dock_x,(int32_t)dock_y);
		lv_obj_set_size(
			dock,(int32_t)dock_width,
			(int32_t)(layout.tile_height+SHELL_DOCK_PADDING_Y*2U+
				(uint32_t)border*2U)
		);
		lv_obj_set_style_pad_top(dock,(int32_t)SHELL_DOCK_PADDING_Y,0);
		lv_obj_set_style_pad_bottom(dock,(int32_t)SHELL_DOCK_PADDING_Y,0);
		lv_obj_set_style_pad_left(dock,(int32_t)SHELL_DOCK_PADDING_X,0);
		lv_obj_set_style_pad_right(dock,(int32_t)SHELL_DOCK_PADDING_X,0);
		lv_obj_set_style_pad_column(dock,(int32_t)layout.horizontal_gap,0);
		lv_obj_set_flex_flow(dock,LV_FLEX_FLOW_ROW);
		/* A raised Material surface floating over the wallpaper, rounded like a sheet. */
		lv_obj_set_style_bg_color(dock, state->m3.surface_container_high, 0);
		lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, 0);
		lv_obj_set_style_border_width(dock, SHELL_PX(1U), 0);
		lv_obj_set_style_border_color(dock, state->m3.outline_variant, 0);
		lv_obj_set_style_radius(dock, SHELL_PX(24U), 0);
		lv_obj_set_style_shadow_width(dock, 0, 0);
	}else{
		lv_obj_set_pos(dock,0,0);
		lv_obj_set_size(
			dock,(int32_t)layout.workspace.width,(int32_t)layout.workspace.height
		);
		lv_obj_set_style_bg_opa(dock,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(dock,0,0);
		lv_obj_set_style_pad_all(dock,0,0);
	}
	shell_harden_chrome(dock);
	for(size_t slot=0;slot<layout.page.shown;slot++){
		size_t index=layout.page.first+slot;
		const desktop_shell_launcher_app*app=&state->apps.items[index];
		lv_obj_t*button=shell_create_desktop_shortcut_widget(
			state,dock,app,layout.tile_width,layout.tile_height,compact
		);
		if(!button){
			lv_obj_delete(workspace);
			state->desktop_workspace=NULL;
			state->desktop_dock=NULL;
			return 0;
		}
		if(!compact){
			desktop_shell_shortcut_rect rect=desktop_shell_shortcut_layout_rect(
				&layout,index
			);
			lv_obj_set_pos(
				button,rect.x-layout.workspace.x,rect.y-layout.workspace.y
			);
		}
	}
	if(layout.page.paged&&layout.previous.width&&layout.next.width){
		char page_text[32];
		lv_obj_t*previous,*indicator,*next;
		previous=shell_create_launcher_page_button(
			workspace,LV_SYMBOL_LEFT,shell_desktop_shortcut_previous,
			layout.page.page>0,layout.previous.height
		);
		next=shell_create_launcher_page_button(
			workspace,LV_SYMBOL_RIGHT,shell_desktop_shortcut_next,
			layout.page.page+1U<layout.page.page_count,layout.next.height
		);
		if(previous){
			lv_obj_set_pos(
				previous,layout.previous.x-layout.workspace.x,
				layout.previous.y-layout.workspace.y
			);
			lv_obj_set_size(
				previous,(int32_t)layout.previous.width,
				(int32_t)layout.previous.height
			);
		}
		if(next){
			lv_obj_set_pos(
				next,layout.next.x-layout.workspace.x,
				layout.next.y-layout.workspace.y
			);
			lv_obj_set_size(
				next,(int32_t)layout.next.width,(int32_t)layout.next.height
			);
		}
		(void)snprintf(
			page_text,sizeof(page_text),"%zu / %zu",
			layout.page.page+1U,layout.page.page_count
		);
		indicator=lv_label_create(workspace);
		if(indicator){
			aux_lv_label_setup_ttf(
				indicator,aux_lv_font_normal(),
				(int32_t)layout.indicator.width,page_text
			);
			lv_obj_set_pos(
				indicator,layout.indicator.x-layout.workspace.x,
				layout.indicator.y-layout.workspace.y
			);
			lv_obj_set_height(indicator,(int32_t)layout.indicator.height);
			lv_obj_set_style_text_align(indicator,LV_TEXT_ALIGN_CENTER,0);
			lv_obj_set_style_pad_top(indicator,(int32_t)shell_prefs_scale(6U,state->prefs.dpi),0);
		}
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
	/* A Material surface container; its colour alone sets it off from the wallpaper. */
	lv_obj_set_style_bg_color(top,state->m3.surface_container,0);
	lv_obj_set_style_shadow_width(top,0,0);
	shell_harden_chrome(top);
	lv_obj_set_flex_flow(top,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		top,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_all(top,SHELL_PX(4U),0);
	lv_obj_set_style_pad_column(top,SHELL_PX(6U),0);
	state->desktop_top=top;
	state->desktop_workspace=NULL;
	state->desktop_dock=NULL;
	state->desktop_session=NULL;
	state->desktop_clock_box=NULL;
	apps_btn=lv_button_create(top);
	lv_obj_set_size(apps_btn,SHELL_PX(80U),SHELL_PX(32U));
	shell_style_desktop_top_button(apps_btn,SHELL_TOP_TONAL,false);
	shell_harden_chrome(apps_btn);
	lv_obj_remove_flag(apps_btn,LV_OBJ_FLAG_CLICK_FOCUSABLE);
	lv_obj_set_flex_flow(apps_btn,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(
		apps_btn,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER
	);
	lv_obj_set_style_pad_column(apps_btn,SHELL_PX(4U),0);
	{
		lv_obj_t*apps_icon=lv_label_create(apps_btn);
		lv_obj_t*apps_label=lv_label_create(apps_btn);
		aux_lv_label_setup_ttf(apps_icon,aux_lv_font_small(),SHELL_PX(16U),LV_SYMBOL_LIST);
		aux_lv_label_setup_ttf(apps_label,aux_lv_font_normal(),SHELL_PX(48U),_("Apps"));
		/* Sized to their text, so the button's centring places the pair rather than two left-aligned boxes. */
		lv_obj_set_width(apps_icon,LV_SIZE_CONTENT);
		lv_obj_set_width(apps_label,LV_SIZE_CONTENT);
	}
	lv_obj_add_event_cb(apps_btn,shell_toggle_launcher,LV_EVENT_CLICKED,NULL);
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
	lv_obj_set_style_pad_left(state->task_bar,SHELL_PX(6U),0);
	lv_obj_set_style_pad_column(state->task_bar,SHELL_PX(4U),0);
	shell_harden_chrome(state->task_bar);
	if((state->ime_button=shell_create_ime_button(top,SHELL_PX(32U))))
		shell_style_desktop_top_button(state->ime_button,SHELL_TOP_ICON,false);
	session=lv_button_create(top);
	if(session){
		lv_obj_set_size(session,(int32_t)SHELL_PANEL_SESSION_WIDTH,SHELL_PX(32U));
		shell_style_desktop_top_button(session,SHELL_TOP_ICON,false);
		{
			lv_obj_t*label=lv_label_create(session);
			aux_lv_label_setup_ttf(label,aux_lv_font_normal(),SHELL_PX(32U),LV_SYMBOL_POWER);
			lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
			lv_obj_center(label);
		}
		lv_obj_add_event_cb(session,shell_show_session_menu_event,LV_EVENT_CLICKED,NULL);
	}
	state->desktop_session=session;
	clock_box=lv_obj_create(top);
	if(clock_box){
		/* The clock is plain text on the bar; the box only bounds what a new minute repaints. */
		lv_obj_set_size(clock_box,(int32_t)SHELL_PANEL_CLOCK_WIDTH,SHELL_PX(32U));
		lv_obj_set_style_bg_opa(clock_box,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(clock_box,0,0);
		lv_obj_set_style_shadow_width(clock_box,0,0);
		lv_obj_set_style_pad_all(clock_box,0,0);
		shell_harden_chrome(clock_box);
		state->clock_label=lv_label_create(clock_box);
	}else state->clock_label=lv_label_create(top);
	state->desktop_clock_box=clock_box;
	aux_lv_label_setup_ttf(
		state->clock_label,aux_lv_font_normal(),SHELL_PANEL_CLOCK_WIDTH,"--:--"
	);
	lv_obj_set_style_text_color(state->clock_label,state->m3.on_surface,0);
	lv_obj_set_style_text_align(state->clock_label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_center(state->clock_label);
	state->launcher=NULL;
	state->desktop_shortcut_layout=(desktop_shell_shortcut_layout){0};
	state->desktop_shortcut_rebuild=false;
	shell_filter_apps(state);
	(void)shell_build_desktop_shortcut_widgets(state,screen);
	shell_refresh_desktop_top_widgets(state);
	/* Create launcher widgets on first open; keeps desktop --once fast. */
	shell_refresh_tasks(state);
	shell_update_clock(state);
}

static int shell_build_ui(shell_state*state){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(state->window);
	gui_window_info info;
	desktop_shell_handheld previous_handheld=state->handheld;
	shell_mobile_view previous_view=state->mobile_view;
	size_t previous_history_count=state->mobile_history.count;
	bool previous_shade_open=state->shade_open;
	bool retain_handheld=previous_handheld.width!=0&&shell_is_handheld(state);
	if(!screen){errno=EINVAL;return -1;}
	if(gui_window_client_get_info(aux_lv_window_client(state->window),&info)<0)return -1;
		shell_close_shade_immediate(state);
	shell_motion_cancel(state,SHELL_MOTION_PAGE);
	shell_motion_cancel(state,SHELL_MOTION_TILE);
	state->motion_tile=NULL;
	state->width=info.width;
	state->height=info.height;
	if(shell_is_handheld(state)&&state->width<=state->height){
		errno=EINVAL;
		return -1;
	}
	if(shell_is_handheld(state)&&desktop_shell_handheld_init(
		&state->handheld,state->width,state->height,true,true
	)<0)return -1;
	if(shell_is_handheld(state)&&retain_handheld){
		state->handheld=previous_handheld;
		state->handheld.width=state->width;
		state->handheld.height=state->height;
	}
	shell_resolve_mode(state);
	if(state->ui_mode==SHELL_MODE_DESKTOP&&shell_sync_desktops(state)<0)return -1;
	if(retain_handheld){
		state->mobile_view=previous_view;
		state->mobile_history.count=previous_history_count;
	}
	if(shell_sync_desktops(state)<0)return -1;
	if(shell_resolve_mode(state)<0)return -1;
	shell_apply_theme(state);
	shell_update_safe_area(state);
	state->mobile_status=NULL;
	state->watch_notification_panel=NULL;
	state->watch_notification_open=false;
	state->mobile_nav=NULL;
	state->mobile_workspace=NULL;
	state->mobile_app_label=NULL;
	state->mobile_app_strip = NULL;
	state->mobile_app_grid=NULL;
	state->mobile_app_previous=NULL;
	state->mobile_app_page=NULL;
	state->mobile_app_next=NULL;
	state->mobile_task_grid=NULL;
	state->mobile_shade=NULL;
	state->handheld_overlay=NULL;
	state->handheld_group=NULL;
	shell_destroy_handheld_overlay(state);
	state->handheld_saved_group=NULL;
	state->handheld_saved_focus=NULL;
	state->shade_list=NULL;
	state->shade_clear=NULL;
	state->shade_session=NULL;
	memset(state->shade_quick,0,sizeof(state->shade_quick));
	memset(state->shade_notification_cards,0,sizeof(state->shade_notification_cards));
	memset(state->shade_notification_closes,0,sizeof(state->shade_notification_closes));
	state->status_icons=NULL;
	state->notif_badge=NULL;
	state->clock_label=NULL;
	state->desktop_clock_box=NULL;
	state->search_field=NULL;
	state->task_bar=NULL;
	state->ime_button=NULL;
	shell_destroy_desktop_launcher(state);
	state->desktop_top=NULL;
	state->desktop_apps=NULL;
	state->desktop_workspace=NULL;
	state->desktop_dock=NULL;
	/* Release GFX2D cached textures before lv_obj_clean destroys their owners. */
	if (state->wallpaper_object && state->window) {
		const lv_image_dsc_t *old = (const lv_image_dsc_t *)
			lv_image_get_src(state->wallpaper_object);

		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),
					   old ? old->data : NULL);
		state->wallpaper_object = NULL;
	}
	shell_invalidate_mobile_home_snapshot(state);
	if (state->mobile_home_snapshot_dsc.data && state->window)
		aux_lv_gfx2d_release_image(aux_lv_window_display(state->window),
					   state->mobile_home_snapshot_dsc.data);
	state->mobile_bars_opa = LV_OPA_TRANSP;
	state->shade_signature_valid = false;
	state->shade_panel_signature_valid = false;
	/* The shade's window was drawn for the old theme and size; the next opening makes a new one. */
	shell_destroy_shade_window(state);
	state->shade_open=retain_handheld?previous_shade_open:false;
	state->shade_dragging=false;
	state->dragging_gesture=false;
	lv_obj_clean(screen);
	shell_apply_display_theme(state,screen);
	lv_obj_set_style_bg_color(screen,state->theme.background,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	if(state->watch_mode){
		lv_obj_set_style_radius(screen,
			state->watch_shape==GUI_WATCH_SHAPE_ROUND?LV_RADIUS_CIRCLE:0,0);
		lv_obj_set_style_clip_corner(screen,
			state->watch_shape==GUI_WATCH_SHAPE_ROUND,0);
	}else{
		lv_obj_set_style_radius(screen,0,0);
		lv_obj_set_style_clip_corner(screen,false,0);
	}
	shell_apply_wallpaper(state,screen);
	if(state->watch_mode){
		if(shell_build_watch_ui(state,screen)<0)return -1;
	}else if(state->ui_mode==SHELL_MODE_MOBILE)shell_build_mobile_ui(state,screen);
	else shell_build_desktop_ui(state,screen);
	if(retain_handheld&&state->handheld_group&&
		state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE){
		state->handheld_saved_group=state->handheld_group;
		if(state->handheld_saved_focus_index_valid&&
			state->handheld_saved_focus_index<lv_group_get_obj_count(state->handheld_group)){
			state->handheld_saved_focus=lv_group_get_obj_by_index(
				state->handheld_group,state->handheld_saved_focus_index
			);
			lv_group_focus_obj(state->handheld_saved_focus);
		}
	}
	shell_need_ttf_apply=true;
	aux_lv_tick(16);
	aux_lv_timer_handler();
	if(aux_lv_window_present(state->window)<0)return -1;
	if(state->ui_mode!=SHELL_MODE_MOBILE){
		shell_refresh_clock_text();
		if(shell_present_desktop_chrome(true)<0)return -1;
		shell_need_ttf_apply=false;
	}else if(state->watch_mode){
		if(shell_publish_watch_accessibility(state)<0)return -1;
		shell_publish_workarea(state,true);
	}else{
		if(shell_publish_accessibility(state)<0)return -1;
		shell_publish_workarea(state,true);
	}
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

static int shell_accessibility_control_bound(
	shell_state*state,desktop_shell_production_accessibility_surface_kind surface,
	uint64_t id,uint64_t parent,gui_accessibility_role role,gui_rect frame,
	const char*name,const char*value,const char*description,uint32_t node_state,
	uint32_t actions,gui_accessibility_action command_action,
	desktop_shell_production_accessibility_command_kind command,uint64_t command_value,uint64_t birth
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
		.command={.kind=command,.value=command_value,.birth=birth},
	};
	return desktop_shell_production_accessibility_add(
		&state->accessibility,surface,&node
	);
}

static int shell_accessibility_control(
	shell_state*state,desktop_shell_production_accessibility_surface_kind surface,
	uint64_t id,uint64_t parent,gui_accessibility_role role,gui_rect frame,
	const char*name,const char*value,const char*description,uint32_t node_state,
	uint32_t actions,gui_accessibility_action command_action,
	desktop_shell_production_accessibility_command_kind command,uint64_t command_value
){
	return shell_accessibility_control_bound(
		state,surface,id,parent,role,frame,name,value,description,node_state,actions,command_action,command,command_value,0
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
	gui_window_info info;
	struct wm_window_info*windows=NULL;
	desktop_shell_taskbar bar={0};
	desktop_shell_tab_layout tabs;
	shell_taskbar_layout tasks;
	gui_rect panel,workspace,clock,session,tasks_frame;
	uint32_t control_top=shell_prefs_px(6U),control_height=shell_prefs_px(28U);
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
		.y=(int32_t)control_top,
		.width=info.width>SHELL_PANEL_CLOCK_WIDTH?
			SHELL_PANEL_CLOCK_WIDTH:info.width,
		.height=info.height>control_top?
			(info.height-control_top<control_height?info.height-control_top:control_height):0,
	};
	session=shell_panel_session_rect(info.width);
	if(shell_taskbar_snapshot(state,&bar,&windows,&count)==0)
		selected=shell_taskbar_selected(state,&bar,windows,count);
	tasks=shell_taskbar_layout_make(info.width,bar.count,state->task_page);
	if(state->task_page_follow_active&&selected!=SIZE_MAX&&tasks.capacity){
		state->task_page=selected/tasks.capacity;
		tasks=shell_taskbar_layout_make(info.width,bar.count,state->task_page);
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
		(gui_rect){
			.x=SHELL_PX(8U),.y=(int32_t)control_top,
			.width=(uint32_t)SHELL_PX(72U),.height=control_height,
		},"Applications",NULL,NULL,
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
				.y=(int32_t)control_top,
				.width=tabs.item_width,
				.height=control_height,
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
			(gui_rect){
				.x=tabs.previous_x,.y=(int32_t)control_top,
				.width=tabs.page_width,.height=control_height,
			},
			"Previous desktop page",NULL,NULL,
			tabs.page?0:GUI_ACCESSIBILITY_STATE_DISABLED,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_DESKTOP_PREVIOUS,0
		)<0)goto out;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_DESKTOP_NEXT_ID,
			DESKTOP_SHELL_PRODUCTION_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tabs.next_x,.y=(int32_t)control_top,
				.width=tabs.page_width,.height=control_height,
			},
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
		const desktop_shell_taskbar_item*item=&bar.items[index];
		const desktop_shell_launcher_app*app=item->app_index<state->apps.count?
			&state->apps.items[item->app_index]:NULL;
		const struct wm_window_info*window=item->window_index<count?
			&windows[item->window_index]:NULL;
		const char*title=window?(window->title[0]?window->title:"App"):
			(app?desktop_shell_launcher_app_title(app):"App");
		uint64_t node_id=window?
			desktop_shell_production_accessibility_task_id(window->id):
			desktop_shell_production_accessibility_taskbar_app_id(item->app_index);
		desktop_shell_production_accessibility_command_kind command=window?
			DESKTOP_SHELL_PRODUCTION_COMMAND_TASKBAR_WINDOW:
			DESKTOP_SHELL_PRODUCTION_COMMAND_TASKBAR_APP;
		uint64_t command_value=window?window->id:item->app_index;
		if(shell_accessibility_control_bound(
			state,surface,node_id,DESKTOP_SHELL_PRODUCTION_TASKS_ID,
			GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			(gui_rect){
				.x=tasks.x+(int32_t)(slot*tasks.stride),
				.y=(int32_t)control_top,
				.width=tasks.item_width,
				.height=control_height,
			},title,NULL,app?app->program:NULL,
			index==selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,
			focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			command,command_value,window?window->birth:0
		)<0)goto out;
	}
	if(tasks.paged){
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASK_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tasks.previous_x,.y=(int32_t)control_top,
				.width=SHELL_TASK_PAGE_WIDTH,.height=control_height,
			},"Previous task page",NULL,NULL,
			tasks.page?0:GUI_ACCESSIBILITY_STATE_DISABLED,focus_activate,
			GUI_ACCESSIBILITY_ACTION_ACTIVATE,
			DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_PREVIOUS,0
		)<0)goto out;
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASK_NEXT_ID,
			DESKTOP_SHELL_PRODUCTION_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			(gui_rect){
				.x=tasks.next_x,.y=(int32_t)control_top,
				.width=SHELL_TASK_PAGE_WIDTH,.height=control_height,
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
			if(index>=state->dock_count)break;
			if(shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_app_id(index),
				DESKTOP_SHELL_PRODUCTION_SHORTCUTS_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_shortcut_rect(
					desktop_shell_shortcut_layout_rect(layout,index)
				),desktop_shell_launcher_app_title(&state->apps.items[index]),NULL,state->apps.items[index].program,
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
	desktop_shell_taskbar_clear(&bar);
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
	gui_window_info info;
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
			},desktop_shell_launcher_app_title(&state->apps.items[tile->app_index]),NULL,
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
	static const char*names[]={N_("WiFi"),N_("Bluetooth"),N_("Rotation lock"),N_("Theme")};
	static const desktop_shell_production_accessibility_command_kind commands[]={
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_BLUETOOTH,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_ROTATION_LOCK,
		DESKTOP_SHELL_PRODUCTION_COMMAND_CYCLE_THEME,
	};
	bool checked[]={
		state->wifi_present&&state->wifi_enabled,
		state->bluetooth_present&&state->bluetooth_enabled,
		state->prefs.rotation_locked,false
	};
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_DIALOG,
		shell_accessibility_object_rect(state->mobile_shade),
		"Notification shade",NULL,NULL,0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	for(size_t index=0;index<SHELL_QUICK_COUNT;index++){
		bool toggle=index!=SHELL_QUICK_THEME;
		const char*value=NULL;
		if(!state->shade_quick[index])continue;
		if(index==SHELL_QUICK_WIFI){
			if(state->radio_error[0]&&state->radio_error_kind==SHELL_QUICK_WIFI)
				value=N_("Error");
			else value=state->wifi_connected?N_("Connected"):
				checked[index]?N_("Enabled"):N_("Disabled");
		}else if(index==SHELL_QUICK_BLUETOOTH){
			if(state->radio_error[0]&&state->radio_error_kind==SHELL_QUICK_BLUETOOTH)
				value=N_("Error");
			else value=state->bluetooth_connected?N_("Connected"):
				checked[index]?N_("Enabled"):N_("Disabled");
		}
		else if(index==SHELL_QUICK_ROTATION)value=checked[index]?N_("On"):N_("Off");
		else value=state->prefs.theme==SHELL_PREFS_THEME_LIGHT?N_("Light"):N_("Dark");
		if(shell_accessibility_control(
			state,surface,DESKTOP_SHELL_PRODUCTION_QUICK_BASE+index,
			DESKTOP_SHELL_PRODUCTION_MOBILE_SHADE_ID,
			toggle?GUI_ACCESSIBILITY_ROLE_CHECKBOX:GUI_ACCESSIBILITY_ROLE_BUTTON,
			shell_accessibility_object_rect(state->shade_quick[index]),_(names[index]),
			_(value),NULL,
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
	if(!state||!state->mobile_nav)return (gui_rect){0};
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

static int shell_publish_task_menu_accessibility(
	shell_state*state,desktop_shell_production_accessibility_surface_kind surface,uint32_t actions
){
	lv_obj_t*panel=shell_task_menu_panel(state);
	if(!panel)return 0;
	if(shell_accessibility_control(
		state,surface,DESKTOP_SHELL_PRODUCTION_TASK_MENU_ID,
		DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,GUI_ACCESSIBILITY_ROLE_MENU,
		shell_accessibility_object_rect(panel),"Options",NULL,NULL,0,0,
		GUI_ACCESSIBILITY_ACTION_COUNT,DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	for(size_t entry=0;entry<SHELL_TASK_MENU_COUNT;entry++){
		lv_obj_t*item=lv_obj_get_child(panel,(int32_t)entry);
		bool allowed=!lv_obj_has_state(item,LV_STATE_DISABLED);
		if(shell_accessibility_control_bound(
			state,surface,DESKTOP_SHELL_PRODUCTION_TASK_MENU_ID+1U+entry,
			DESKTOP_SHELL_PRODUCTION_TASK_MENU_ID,GUI_ACCESSIBILITY_ROLE_MENU_ITEM,
			shell_accessibility_object_rect(item),shell_task_menu_label(entry),NULL,NULL,
			allowed?0:GUI_ACCESSIBILITY_STATE_DISABLED,allowed?actions:0,
			allowed?GUI_ACCESSIBILITY_ACTION_ACTIVATE:GUI_ACCESSIBILITY_ACTION_COUNT,
			allowed?DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_MENU_ITEM:DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,
			entry,state->task_menu_birth
		)<0)return -1;
	}
	return 0;
}

static int shell_publish_mobile_workspace_accessibility(shell_state*state){
	const desktop_shell_production_accessibility_surface_kind surface=
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN;
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	gui_rect workspace=shell_accessibility_object_rect(state->mobile_workspace);
	size_t selected=shell_launcher_selected_app(state);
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
		/* The page of icons, then the dock; an application sits in one of them only. */
		for(size_t slot=0,container=0;container<2U;slot++){
			lv_obj_t*list=container?state->mobile_dock:state->mobile_app_grid;
			lv_obj_t*button=list?lv_obj_get_child(list,(int32_t)slot):NULL;
			uintptr_t stored;
			size_t index;
			if(!button){
				container++;
				slot=SIZE_MAX;
				continue;
			}
			stored=(uintptr_t)lv_obj_get_user_data(button);
			if(!stored)continue;
			index=(size_t)(stored-1U);
			if(index>=state->apps.count)continue;
			if(shell_accessibility_control(
				state,surface,desktop_shell_production_accessibility_app_id(index),
				DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_object_rect(button),desktop_shell_launcher_app_title(&state->apps.items[index]),
				NULL,state->apps.items[index].program,
				(state->car_mode?index==shell_launcher_selected_app(state):index==selected)?
					GUI_ACCESSIBILITY_STATE_SELECTED:0,focus_activate,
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
			lv_obj_t*task_parent=state->mobile_task_content?:state->mobile_task_grid;
			lv_obj_t*row=lv_obj_get_child(task_parent,(int32_t)index);
			lv_obj_t*card,*close;
			const char*task_title;
			const shell_task_ref*ref;
			uint32_t id;
			if(!row)break;
			card=lv_obj_get_child(row,0);
			close=lv_obj_get_child(row,1);
			if(!card)continue;
			ref=lv_obj_get_user_data(card);
			if(!ref)continue;
			id=ref->id;
			task_title=shell_task_card_title(card);
			if(shell_accessibility_control_bound(
				state,surface,desktop_shell_production_accessibility_task_id(id),
				DESKTOP_SHELL_PRODUCTION_TASKS_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
				shell_accessibility_object_rect(card),
				task_title,NULL,NULL,
				id==state->active_window_id?GUI_ACCESSIBILITY_STATE_SELECTED:0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_TASK,id,ref->birth
			)<0)return -1;
			if(close&&shell_accessibility_control_bound(
				state,surface,desktop_shell_production_accessibility_task_close_id(id),
				desktop_shell_production_accessibility_task_id(id),
				GUI_ACCESSIBILITY_ROLE_BUTTON,shell_accessibility_object_rect(close),
				"Close",NULL,task_title,0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_CLOSE_TASK,id,ref->birth
			)<0)return -1;
			if((ref->flags&WM_WINDOW_FLAG_LAYOUTS)&&!state->split_source_id&&shell_accessibility_control_bound(
				state,surface,desktop_shell_production_accessibility_task_menu_id(id),
				desktop_shell_production_accessibility_task_id(id),
				GUI_ACCESSIBILITY_ROLE_BUTTON,shell_accessibility_object_rect(lv_obj_get_child(card,0)),
				"Options",NULL,task_title,id==state->task_menu_id?GUI_ACCESSIBILITY_STATE_EXPANDED:0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_MENU,id,ref->birth
			)<0)return -1;
		}
		return shell_publish_task_menu_accessibility(state,surface,focus_activate);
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
	char status[128];
	if(screen)lv_obj_update_layout(screen);
	if(desktop_shell_production_accessibility_begin(
		&state->accessibility,surface,state->width,state->height,"Desktop Shell",view
	)<0)return -1;
	(void)snprintf(
		status,sizeof(status),"%zu notification%s%s%s",
		state->notifications.count,state->notifications.count==1?"":"s",
		state->wifi_present?(state->wifi_connected?_("; WiFi connected"):
			state->wifi_enabled?_("; WiFi enabled"):_("; WiFi disabled")):"",
		state->bluetooth_present?(state->bluetooth_connected?
			_("; Bluetooth connected"):state->bluetooth_enabled?
			_("; Bluetooth enabled"):_("; Bluetooth disabled")):""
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

static int shell_publish_watch_accessibility(shell_state*state){
	const uint32_t focus_activate=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	gui_window_client*client;
	char status[48];
	if(!state||!state->accessibility_ready||!state->window)return 0;
	client=aux_lv_window_client(state->window);
	if(desktop_shell_production_accessibility_begin(
		&state->accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		state->width,state->height,"Watch shell",
		state->watch_notification_open?"Notifications":
			state->mobile_view==SHELL_MOBILE_TASKS?"Tasks":"Applications"
	)<0)return -1;
	(void)snprintf(status,sizeof(status),"%zu notification%s",
		state->notifications.count,state->notifications.count==1?"":"s");
	if(shell_accessibility_control(
		state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		DESKTOP_SHELL_PRODUCTION_MOBILE_STATUS_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell_accessibility_object_rect(state->mobile_status),"Notifications",
		status,NULL,state->watch_notification_open?GUI_ACCESSIBILITY_STATE_EXPANDED:0,
		focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_SHADE,0
	)<0)return -1;
	if(shell_accessibility_control(
		state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		shell_accessibility_object_rect(state->mobile_workspace),"Workspace",NULL,NULL,
		0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
		DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
	)<0)return -1;
	if(state->watch_notification_open){
		for(size_t index=0;index<state->notifications.count;index++){
			uint32_t default_action=notification_default_action(
				state->notifications.items[index].actions,
				state->notifications.items[index].action_count);
			if(!state->shade_notification_cards[index])continue;
			if(shell_accessibility_control(
				state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
				DESKTOP_SHELL_PRODUCTION_NOTIFICATION_BASE+index,
				DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
				shell_accessibility_object_rect(state->shade_notification_cards[index]),
				state->notifications.items[index].title,
				state->notifications.items[index].body,NULL,0,
				default_action==NOTIFICATION_ACTION_NONE?0:focus_activate,
				default_action==NOTIFICATION_ACTION_NONE?GUI_ACCESSIBILITY_ACTION_COUNT:
					GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				default_action==NOTIFICATION_ACTION_NONE?
					DESKTOP_SHELL_PRODUCTION_COMMAND_NONE:
					DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION,
				default_action==NOTIFICATION_ACTION_NONE?0:
					((uint64_t)state->notifications.items[index].id<<32)|default_action
			)<0)return -1;
			if(state->shade_notification_closes[index]&&shell_accessibility_control(
				state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
				DESKTOP_SHELL_PRODUCTION_NOTIFICATION_CLOSE_BASE+index,
				DESKTOP_SHELL_PRODUCTION_NOTIFICATION_BASE+index,
				GUI_ACCESSIBILITY_ROLE_BUTTON,
				shell_accessibility_object_rect(state->shade_notification_closes[index]),
				"Dismiss",NULL,state->notifications.items[index].title,0,
				focus_activate,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_DISMISS_NOTIFICATION,index
			)<0)return -1;
		}
	}else if(state->mobile_view==SHELL_MOBILE_TASKS){
		if(shell_accessibility_control(
			state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
			DESKTOP_SHELL_PRODUCTION_TASKS_ID,
			DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,GUI_ACCESSIBILITY_ROLE_LIST,
			shell_accessibility_object_rect(state->mobile_workspace),"Tasks",NULL,NULL,
			0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
			DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)return -1;
	}else{
		if(shell_accessibility_control(
			state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
			DESKTOP_SHELL_PRODUCTION_MOBILE_WORKSPACE_ID,GUI_ACCESSIBILITY_ROLE_LIST,
			shell_accessibility_object_rect(state->mobile_app_grid),"Applications",NULL,NULL,
			0,0,GUI_ACCESSIBILITY_ACTION_COUNT,
			DESKTOP_SHELL_PRODUCTION_COMMAND_NONE,0
		)<0)return -1;
		for(size_t index=0;state->mobile_app_grid&&index<lv_obj_get_child_count(
			state->mobile_app_grid);index++){
			lv_obj_t*button=lv_obj_get_child(state->mobile_app_grid,(int32_t)index);
			uintptr_t stored=(uintptr_t)lv_obj_get_user_data(button);
			size_t app_index=stored?stored-1U:SIZE_MAX;
			if(app_index>=state->apps.count)continue;
			if(shell_accessibility_control(
				state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
				DESKTOP_SHELL_PRODUCTION_APP_BASE+app_index,
				DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
				GUI_ACCESSIBILITY_ROLE_LIST_ITEM,shell_accessibility_object_rect(button),
				desktop_shell_launcher_app_title(&state->apps.items[app_index]),NULL,
				state->apps.items[app_index].program,0,focus_activate,
				GUI_ACCESSIBILITY_ACTION_ACTIVATE,
				DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,app_index
			)<0)return -1;
		}
		if(shell_accessibility_page(
			state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_PREVIOUS_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_PAGE_ID,
			DESKTOP_SHELL_PRODUCTION_MAIN_LAUNCHER_NEXT_ID,
			&state->launcher_layout.page,
			shell_accessibility_object_rect(state->mobile_app_previous),
			shell_accessibility_object_rect(state->mobile_app_page),
			shell_accessibility_object_rect(state->mobile_app_next),"Applications",
			DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_PREVIOUS,
			DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCHER_NEXT
		)<0)return -1;
	}
	return desktop_shell_production_accessibility_publish(
		&state->accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,client
	);
}

static int shell_publish_accessibility(shell_state*state){
	int result;
	if(!state||!state->accessibility_ready||!state->window){
		if(state){state->accessibility_dirty=false;state->accessibility_due_ms=0;}
		return 0;
	}
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_task_scroll.active){
		state->accessibility_due_ms=shell_now_ms()+180U;
		return 0;
	}
	state->accessibility_dirty=false;
	state->accessibility_due_ms=0;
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
	if(shell_restricted(state)){errno=EPERM;return -1;}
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
		shell_capture_app_origin(state, index);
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
		if(state->ui_mode==SHELL_MODE_MOBILE&&state->mobile_view==SHELL_MOBILE_TASKS&&state->split_source_id)
			return shell_pick_task(state,(uint32_t)command->value,command->birth);
		return shell_activate_task_id((uint32_t)command->value,command->birth,NULL);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_MENU:
		if(shell_task_menu_open(
			state,shell_task_card_at(state,shell_task_card_find(state,(uint32_t)command->value))
		))return 0;
		errno=ENOENT;
		return -1;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASK_MENU_ITEM:
		return shell_task_menu_run(state,state->task_menu_id,command->birth,index);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASKBAR_APP:
		if(command->value>=state->apps.count){errno=ENOENT;return -1;}
		shell_launch_taskbar_app(state->apps.items[command->value].program);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TASKBAR_WINDOW:
		return shell_taskbar_activate_or_minimize_id(
			state,(uint32_t)command->value,command->birth,state->active_window_id,false
		);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CLOSE_TASK:
		return shell_close_task_id(state,(uint32_t)command->value,command->birth);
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
		if(shell_list_windows(state->wm_path,&windows,&count)<0)return -1;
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
		if (state->search_field) {
			lv_obj_add_state(state->search_field, LV_STATE_FOCUSED);
			lv_group_focus_obj(state->search_field);
			shell_search_focus(NULL);
		}
		return shell_present_blit(state->window);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_BACK:shell_nav_back(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_HOME:shell_nav_home(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_NAV_TASKS:shell_nav_tasks(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_SHADE:
		if(state->watch_mode){
			state->watch_notification_open=!state->watch_notification_open;
			shell_refresh_mobile_workspace(state);
			return shell_present_blit(state->window);
		}
		shell_set_shade_open(state,!state->shade_open);
		return shell_present_blit(state->window);
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI:
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_BLUETOOTH:
		if(shell_toggle_radio(state,command->kind==
			DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI?
			SHELL_QUICK_WIFI:SHELL_QUICK_BLUETOOTH)<0){
			int saved=errno;
			state->radio_error_kind=command->kind==
				DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_WIFI?
				SHELL_QUICK_WIFI:SHELL_QUICK_BLUETOOTH;
			snprintf(state->radio_error,sizeof(state->radio_error),
				"%s",strerror(saved));
			errno=saved;
			return -1;
		}
		break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_ROTATION_LOCK:
		if(shell_toggle_rotation_lock(state)<0)return -1;
		break;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CYCLE_THEME:shell_cycle_theme(NULL);return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_CLEAR_NOTIFICATIONS:
		shell_clear_notifs(NULL);
		return 0;
	case DESKTOP_SHELL_PRODUCTION_COMMAND_DISMISS_NOTIFICATION:
		if(index>=state->notifications.count){errno=ENOENT;return -1;}
		{
			uint32_t id=state->notifications.items[index].id;
			if(notification_client_dismiss(
				gui_bus(),state->notification_path,state->output,id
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
	if(shell_execute_accessibility_command(state,&command)<0){
		int saved=errno;
		(void)shell_publish_settled_accessibility(state);
		errno=saved;
		return -1;
	}
	if(shell_publish_settled_accessibility(state)<0)return -1;
	return 1;
}

static int shell_reconfigure_output(shell_state*state){
	shell_prefs old_prefs;
	shell_mobile_view old_view;
	size_t old_depth;
	uint32_t old_width,old_height;
	bool old_watch_mode,old_watch_buttons;
	bool old_notification_open;
	gui_watch_shape old_shape;
	gui_watch_power old_power;
	int saved;
	if(!state){errno=EINVAL;return -1;}
	old_prefs=state->prefs;old_view=state->mobile_view;
	old_depth=state->mobile_history.count;
	old_width=state->width;old_height=state->height;
	old_watch_mode=state->watch_mode;old_watch_buttons=state->watch_buttons;
	old_notification_open=state->watch_notification_open;
	old_shape=state->watch_shape;old_power=state->watch_power;
	if(shell_build_ui(state)==0){
		(void)shell_watch_set_power(state,state->watch_mode?
			old_power.state:GUI_WATCH_POWER_NORMAL);
		state->mobile_view=old_view;
		state->mobile_history.count=old_depth;
		state->watch_notification_open=old_notification_open;
		if(state->ui_mode==SHELL_MODE_MOBILE)shell_refresh_mobile_workspace(state);
		return 0;
	}
	saved=errno;
	state->prefs=old_prefs;state->mobile_view=old_view;
	state->mobile_history.count=old_depth;
	state->width=old_width;state->height=old_height;
	state->watch_mode=old_watch_mode;state->watch_buttons=old_watch_buttons;
	state->watch_notification_open=old_notification_open;
	state->watch_shape=old_shape;state->watch_power=old_power;
	shell_prefs_set_ui_dpi(state->prefs.dpi);
	(void)shell_build_ui(state);
	(void)shell_watch_set_power(state,old_watch_mode?
		old_power.state:GUI_WATCH_POWER_NORMAL);
	errno=saved;
	return -1;
}

/* The speed of the finger's last step in pixels a second, by the times the input itself carries. */
static void shell_track_finger(shell_state*state,const struct window_event*event){
	bool stylus=event->type==WINDOW_EVENT_STYLUS_DOWN||event->type==WINDOW_EVENT_STYLUS_MOTION||
		event->type==WINDOW_EVENT_STYLUS_UP;
	/* On the screen: the shade's window moves along with the finger. */
	int32_t y=(int32_t)(stylus?event->stylus.global_y:event->input.global_y);
	uint64_t ms=stylus?event->stylus.timestamp_ms:event->input.timestamp_ms;
	uint32_t type=event->type;
	if(!ms)ms=shell_now_ms();
	if(type==WINDOW_EVENT_POINTER_BUTTON)
		type=event->input.input_value?WINDOW_EVENT_TOUCH_DOWN:WINDOW_EVENT_TOUCH_UP;
	switch(type){
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_STYLUS_DOWN:
		state->finger_speed=0;
		break;
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_STYLUS_UP:
		if(ms>state->finger_ms&&ms-state->finger_ms>SHELL_SHADE_FLICK_REST_MS)state->finger_speed=0;
		return;
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_STYLUS_MOTION:
		/* Steps in the same millisecond count as one. */
		if(y==state->finger_y||ms<=state->finger_ms)return;
		state->finger_speed=(int32_t)((int64_t)(y-state->finger_y)*1000/(int64_t)(ms-state->finger_ms));
		break;
	default:return;
	}
	state->finger_y=y;
	state->finger_ms=ms;
}

static void shell_observe_shade_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	(void)window;
	if(opaque&&event)shell_track_finger(opaque,event);
}

static void shell_observe_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	shell_state*state=opaque;
	(void)window;
	if(!state||!event||shell_refuses_injected(state,event))return;
	/* A restricted desktop takes no touch, pointer or wheel: the lock screen has a window of its own. */
	if(shell_restricted(state)&&window==state->window&&(event->type==WINDOW_EVENT_POINTER_BUTTON||
		event->type==WINDOW_EVENT_POINTER_MOTION||event->type==WINDOW_EVENT_POINTER_AXIS||
		event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP))return;
	if(window==state->window)shell_track_finger(state,event);
	if(event->type==WINDOW_EVENT_CONFIGURE&&window==state->window&&
		event->width&&event->height){
		state->width=event->width;
		state->height=event->height;
		shell_update_safe_area(state);
		if(state->ime.window)shell_place_ime(state);
	}
	shell_note_window_activity(state,event);
	if(event->type==WINDOW_EVENT_TOUCH_CANCEL||event->type==WINDOW_EVENT_POINTER_CANCEL||
		(event->flags&WINDOW_EVENT_OVERFLOW)){
		if(state->shade_dragging){
			state->shade_drag_moved=true;
			shell_set_shade_open(state,state->shade_open);
		}
	}
	/* Another window took the keys: only a newer scene can tell the shell they are free again. */
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT&&window==state->window){
		state->keyboard_focused=state->keyboard_focus_returned=false;
		state->keyboard_focus_tried=true;
		state->keyboard_focus_rev=state->wm_scene_rev;
		/* It may have gone again with no change of the scene to say so. */
		state->keyboard_focus_retries=0;
		state->keyboard_focus_retry_ms=shell_now_ms()+SHELL_FOCUS_SETTLE_MS;
	}
	if((event->type==WINDOW_EVENT_POINTER_BUTTON&&event->input.input_value)||
		event->type==WINDOW_EVENT_TOUCH_DOWN){
		struct wm_window_info*windows=NULL;
		size_t count=0;
		if(shell_list_windows(state->wm_path,&windows,&count)==0){
			state->focus_before_pointer_id=shell_taskbar_current_focus_id(
				state,windows,count
			);
			free(windows);
		}else state->focus_before_pointer_id=state->active_window_id;
		state->focus_before_pointer_valid=state->focus_before_pointer_id!=0;
		/* A press on the bar, the dock or the wallpaper closes an open drawer; Apps toggles it. */
		lv_area_t apps={0};
		if(state->desktop_apps)lv_obj_get_coords(state->desktop_apps,&apps);
		if(state->desktop_apps&&event->input.local_x>=apps.x1&&event->input.local_x<=apps.x2&&
			event->input.local_y>=apps.y1&&event->input.local_y<=apps.y2){
			shell_apps_press_open=state->launcher_open;
			shell_apps_press_valid=true;
		}else if(state->launcher_open){
			shell_launcher_want=false;
			shell_launcher_want_valid=true;
		}
	}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
		if(shell_handle_accessibility_event(
			state,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,event
		)<0&&errno!=EAGAIN)
			fprintf(stderr,"desktop-shell: accessibility action: %s\n",strerror(errno));
	}else if(event->type==WINDOW_EVENT_CONFIGURE){
		if(shell_reconfigure_output(state)<0)
			fprintf(stderr,"desktop-shell: rejected output reconfigure: %s\n",strerror(errno));
		else if(state->ui_mode==SHELL_MODE_MOBILE)
			shell_refresh_mobile_workspace(state);
	}else if(event->type==WINDOW_EVENT_KEYBOARD_KEY){
		if(state->watch_mode&&state->watch_buttons)
			(void)shell_evdev_key(state,event->input.input_code,event->input.input_value);
		else (void)shell_handle_key(
			state,event->input.input_code,event->input.input_value);
	}else if(event->type==WINDOW_EVENT_KEYBOARD_RESET){
		state->alt_pressed=false;
		state->ctrl_pressed=false;
		state->meta_pressed=false;
		state->shift_pressed=false;
	}else if(event->type==WINDOW_EVENT_POINTER_AXIS){
		if(state->car_mode)shell_car_axis(event);
		else shell_panel_axis(event);
	}
}

/*
 * The kernel's boot logo shrinks away, unless the boot menu already took it
 * over, and the painted desktop then shows over the black it leaves. The
 * window is not faded in: that makes the compositor blend the whole screen
 * for every step.
 */
static void shell_take_screen(shell_state*state){
	gui_window_client*client=aux_lv_window_client(state->window);
	char path[IPCBUS_PATH_MAX];
	(void)aux_lv_window_poll(state->window,0);
	(void)gui_window_client_boot_logo(client,WINDOW_BOOT_LOGO_EXIT,0,0,0);
	if(shell_is_handheld(state)&&gui_wm_client_path(
		state->output,path,sizeof(path)
	)==0&&gui_wm_client_show_fullscreen(path,aux_lv_window_id(state->window))==0)
		(void)0;
	else (void)gui_window_client_set_visible(client,true,1);
	if(state->ui_mode==SHELL_MODE_MOBILE)
		aux_lv_window_set_refresh(state->window,true);
	(void)gui_window_client_boot_logo(client,WINDOW_BOOT_LOGO_DONE,0,0,0);
	/* A boot menu that chose the desktop stays up until now; it may go. */
	(void)aux_lv_window_poll(state->window,0);
	(void)gui_session_shown();
}

static int shell_open(shell_state*state){
	struct aux_lv_window_create options;
	gui_window_caps caps;
	int saved;
	if(desktop_shell_production_accessibility_init(&state->accessibility)<0){
		fprintf(stderr,"desktop-shell: accessibility init: %s\n",strerror(errno));
		return -1;
	}
	state->accessibility_ready=true;
	if(gui_window_output_caps(state->output,&caps)<0)goto fail_accessibility;
	state->output_features=caps.features;
	state->form_factor=shell_output_form_factor(&caps);
	/* The kernel shows the wordmark while the desktop gets ready; nothing once the boot menu took it. */
	(void)gui_window_output_boot_logo(state->output,WINDOW_BOOT_LOGO_REVEAL,0,0,0);
	if(gui_window_caps_dpi(&caps,&state->output_dpi)<0)state->output_dpi=0;
	shell_resolve_dpi(state);
	state->eink_mode=state->prefs.mode==SHELL_PREFS_MODE_EINK;
	bool shell_role=shell_ime_window_role_allowed();
	if(!shell_role)fprintf(stderr,"desktop-shell: no desktop role, shown as an ordinary window\n");
	options=(struct aux_lv_window_create){
		.output=state->output,
		.x=0,
		.y=0,
		.width=caps.width,
		.height=caps.height,
		.dpi=state->prefs.dpi?state->prefs.dpi:SHELL_PREFS_DPI_DEFAULT,
		.role=shell_role?WINDOW_ROLE_SHELL:WINDOW_ROLE_NONE,
		.title="Desktop Shell",
		.fullscreen=shell_is_handheld(state),
		.disable_keypad=!shell_is_handheld(state),
		.disable_cursor=shell_is_handheld(state),
		.no_keyboard_focus=!shell_is_handheld(state),
		.partial_flush=state->eink_mode,
		.eink_policy=state->eink_mode,
		.disable_animations=state->eink_mode,
		.activity=state->watch_mode,
		/* Shown once painted, fading in: see shell_take_screen. */
		.start_hidden=true,
		/* Button Watch input needs LVGL's semantic focus navigation. */
		.own_accessibility=true,
		.event_observer=shell_observe_window_event,
		.event_opaque=state,
	};
	if(aux_lv_init()<0)goto fail_accessibility;
	lv_tick_set_cb(shell_lv_tick);
	state->window=aux_lv_window_create(&options);
	if(!state->window){
		fprintf(stderr,"desktop-shell: main window create: %s\n",strerror(errno));
		goto fail_accessibility;
	}
	state->keyboard_focusable=!options.no_keyboard_focus;
	if(state->eink_mode)
		aux_lv_window_set_present_interval(state->window,
			1000U/GUI_EINK_DEFAULT_REFRESH_HZ);
	if(aux_lv_window_client(state->window)->caps.features&WINDOW_FEATURE_RESTACK)
		(void)gui_window_client_restack(
			aux_lv_window_client(state->window),WINDOW_RESTACK_LOWER,1
		);
	state->fold_mode=shell_read_fold_mode(state);
	shell_radio_watch(state);
	(void)shell_radio_refresh(state);
	if((shell_kiosk_set(state)&&shell_kiosk_cover(state)<0)||shell_build_ui(state)<0){
		saved=errno;
		shell_radio_close(state);
		aux_lv_window_destroy(state->window);
		state->window=NULL;
		desktop_shell_desktop_list_clear(&state->desktops);
		desktop_shell_desktop_list_clear(&state->desktop_scratch);
		goto fail_saved;
	}
	if(state->watch_mode&&(shell_watch_set_power(state,GUI_WATCH_POWER_NORMAL)<0)){
		saved=errno;
		aux_lv_window_destroy(state->window);
		state->window=NULL;
		goto fail_saved;
	}
	shell_take_screen(state);
	shell_motion_init(state);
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

static bool shell_has_open_gamepad(const shell_state*state){
	if(!state)return false;
	for(size_t index=0;index<state->input_count;index++)
		if(state->inputs[index].is_gamepad&&state->inputs[index].fd>=0)return true;
	return false;
}

static void shell_handheld_cancel_disconnected_touch(
	shell_state*state,aux_lv_evdev*input
){
	uint32_t window_id=input?input->forwarded_touch_window_id:0;
	if(!state||!input||!window_id||!input->is_touchscreen)return;
	uint64_t sequence=shell_handheld_next_input_sequence(state);
	/* End every active MT contact before the broker drops the source. */
	if(shell_handheld_send_input(
		state,input,window_id,WINDOW_INPUT_SOURCE_TOUCHSCREEN,EV_ABS,
		ABS_MT_SLOT,(int32_t)input->touch_slot,shell_now_ms(),sequence
	)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)return;
	sequence=shell_handheld_next_input_sequence(state);
	if(shell_handheld_send_input(
		state,input,window_id,WINDOW_INPUT_SOURCE_TOUCHSCREEN,EV_ABS,
		ABS_MT_TRACKING_ID,-1,shell_now_ms(),sequence
	)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)return;
	sequence=shell_handheld_next_input_sequence(state);
	if(shell_handheld_send_input(
		state,input,window_id,WINDOW_INPUT_SOURCE_TOUCHSCREEN,EV_SYN,SYN_REPORT,
		0,shell_now_ms(),sequence
	)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)return;
	sequence=shell_handheld_next_input_sequence(state);
	if(shell_handheld_send_input(
		state,input,window_id,WINDOW_INPUT_SOURCE_TOUCHSCREEN,EV_SYN,SYN_DROPPED,
		0,shell_now_ms(),sequence
	)<0&&errno!=EACCES&&errno!=ENOENT&&errno!=EAGAIN)return;
	sequence=shell_handheld_next_input_sequence(state);
	(void)shell_handheld_send_input(
		state,input,window_id,WINDOW_INPUT_SOURCE_TOUCHSCREEN,EV_SYN,SYN_REPORT,
		0,shell_now_ms(),sequence
	);
	input->forwarded_touch_window_id=0;
	input->touch_active=false;
	input->pending_pressed=false;
	input->touch_frame_active=false;
}

static void shell_handheld_neutralize_inputs(shell_state*state){
	if(!state)return;
	for(size_t index=0;index<state->input_count;index++){
		shell_handheld_cancel_disconnected_touch(state,&state->inputs[index]);
		shell_handheld_neutralize_controller(state,&state->inputs[index]);
	}
}

static int shell_poll_inputs_to(shell_state*state,aux_lv_window*window){
	int total=0;
	for(size_t index=0;index<state->input_count;index++){
		aux_lv_evdev*input=&state->inputs[index];
		int count;
		if(input->fd<0){
			if(shell_now_ms()<input->retry_after_ms)continue;
			if(aux_lv_evdev_reopen(input)<0){
				input->retry_after_ms=shell_now_ms()+500U;
				continue;
			}
			if(state->touchpad_ungrab_pending&&input->is_touchscreen)
				shell_touchpad_retry_ungrab(state);
			if(state->touchpad_release_pending&&input->is_touchscreen)
				shell_touchpad_retry_release(state);
			if(shell_touchpad_after_input_reopen(
				state,input,shell_now_ms()
			)<0)continue;
			if(shell_is_handheld(state)&&input->is_gamepad){
				(void)desktop_shell_handheld_set_controller(&state->handheld,true);
				state->dragging_gesture=false;
				state->shade_dragging=false;
			}
		}
		count=aux_lv_evdev_poll(input,window);
		if(count<0&&(errno==EPIPE||errno==ENODEV||errno==EIO||errno==ENXIO)){
			if(state->touchpad_wm_path&&input->is_touchscreen)
				shell_touchpad_stop(state,input,true);
			if(shell_is_handheld(state)){
				shell_handheld_cancel_disconnected_touch(state,input);
				shell_handheld_neutralize_controller(state,input);
				if(input->touch_active||input->pending_pressed)
					aux_lv_window_inject_pointer(
						window,input->pending_x,input->pending_y,false
					);
			}
			aux_lv_evdev_disconnect(input);
			input->retry_after_ms=shell_now_ms()+500U;
			if(shell_is_handheld(state)){
				if(input->is_gamepad)(void)desktop_shell_handheld_set_controller(
					&state->handheld,shell_has_open_gamepad(state)
				);
				state->dragging_gesture=false;
				state->shade_dragging=false;
			}
			continue;
		}
		if(count<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;
		if(count<0)return -1;
		if(count>0)total+=count;
	}
	return total;
}

/*
 * A visible application window, or a dialog over one, may hold the keys: 1 with one up, 0 without, -1
 * and errno when the scene cannot be read. The shell's own windows and the wallpaper are not tasks.
 */
static int shell_scene_has_window(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0,index=0;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return -1;
	while(index<count&&!(windows[index].flags&WINDOW_STATE_VISIBLE))index++;
	free(windows);
	return index<count;
}

static void shell_retry_keyboard_focus(shell_state*state){
	if(!state->keyboard_focus_retries&&errno!=ESTALE)
		fprintf(stderr,"desktop-shell: keyboard focus: %s\n",strerror(errno));
	if(state->keyboard_focus_retries<SHELL_FOCUS_RETRIES)
		state->keyboard_focus_retry_ms=shell_now_ms()+(SHELL_FOCUS_RETRY_MS<<state->keyboard_focus_retries++);
}

/*
 * A layout turned mobile starts at its home screen with the application still over it, so the shell
 * goes to that application's view: the focused one, else the newest one that is up.
 */
static void shell_enter_front_app(shell_state*state){
	struct wm_window_info*windows=NULL;
	size_t count=0,front=SIZE_MAX;
	if(shell_list_windows(state->wm_path,&windows,&count)<0)return;
	for(size_t index=0;index<count;index++){
		if(!(windows[index].flags&WINDOW_STATE_VISIBLE))continue;
		front=index;
		if(windows[index].flags&WINDOW_STATE_FOCUSED)break;
	}
	if(front!=SIZE_MAX&&shell_go_app(state,windows[front].id,windows[front].birth,windows[front].title)<0)
		fprintf(stderr,"desktop-shell: mobile history: %s\n",strerror(errno));
	free(windows);
}

/*
 * Keys reach a window only while it holds focus. The shell takes it when the user leaves an
 * application for its screen, and otherwise only while no application window is up. A change of mode
 * puts the shell's screen up too, but the user has left nothing.
 */
static void shell_update_keyboard_focus(shell_state*state){
	bool wanted,left_app,due;
	int up;
	/* A deadline reached is spent here, whatever follows, or the loop would not sleep again. */
	due=state->keyboard_focus_retry_ms&&shell_now_ms()>=state->keyboard_focus_retry_ms;
	if(due)state->keyboard_focus_retry_ms=0;
	if(!state->window||!state->wm_attached)return;
	if(state->ui_mode==SHELL_MODE_MOBILE&&state->keyboard_view_mode==(int)SHELL_MODE_DESKTOP&&
		state->mobile_view==SHELL_MOBILE_HOME)shell_enter_front_app(state);
	wanted=!state->locked&&!state->session_menu.active&&state->mobile_view!=SHELL_MOBILE_APP&&
		(state->watch_mode||state->ui_mode==SHELL_MODE_MOBILE||state->ui_mode==SHELL_MODE_HANDHELD);
	if(wanted!=state->keyboard_focusable){
		if(gui_window_client_set_keyboard_focusable(aux_lv_window_client(state->window),wanted)<0){
			if(errno!=EBUSY&&errno!=EAGAIN)
				fprintf(stderr,"desktop-shell: keyboard focus: %s\n",strerror(errno));
			return;
		}
		state->keyboard_focusable=wanted;
		state->keyboard_focused=false;
		state->keyboard_focus_tried=false;
		state->keyboard_focus_returned=false;
	}
	left_app=state->keyboard_view_app&&state->mobile_view!=SHELL_MOBILE_APP&&
		state->keyboard_view_mode==(int)state->ui_mode;
	state->keyboard_view_app=state->mobile_view==SHELL_MOBILE_APP;
	state->keyboard_view_mode=(int)state->ui_mode;
	if(left_app&&wanted){
		state->keyboard_focus_returned=true;
		state->keyboard_focus_tried=false;
	}
	/* An application being started is about to take the keys. */
	if(!wanted||state->keyboard_focused||state->launch_waiting||state->mobile_app_recovery_pending)return;
	/* A modal or a lock screen keeps the keys; past the retries, ask again only once something has changed. */
	if(!due){
		if(state->keyboard_focus_tried&&state->keyboard_focus_rev==state->wm_scene_rev&&
			(!state->keyboard_focus_returned||state->keyboard_focus_input_ms==state->last_input_ms))return;
		state->keyboard_focus_retries=0;
		state->keyboard_focus_retry_ms=0;
	}
	state->keyboard_focus_tried=true;
	state->keyboard_focus_rev=state->wm_scene_rev;
	state->keyboard_focus_input_ms=state->last_input_ms;
	up=state->keyboard_focus_returned?0:shell_scene_has_window(state);
	if(up>0)return;
	if(up<0||(state->wm_scene_rev>0?
		gui_wm_client_activate_seen(state->wm_path,aux_lv_window_id(state->window),(uint64_t)state->wm_scene_rev):
		gui_wm_client_activate(state->wm_path,aux_lv_window_id(state->window),0))<0){
		/* An application came up just now: the keys are its own, whatever the user left before it. */
		if(errno==ESTALE)state->keyboard_focus_returned=false;
		shell_retry_keyboard_focus(state);
		return;
	}
	state->keyboard_focused=true;
	state->keyboard_focus_returned=false;
}

static int shell_dispatch(shell_state*state){
	int count,result;
	aux_lv_window*target=state->window;
	if(gui_bus_dispatch()<0&&errno!=EINTR)return -1;
	shell_update_keyboard_focus(state);
	if(state->locked&&state->lock.window)target=state->lock.window;
	else if(state->session_menu.active&&state->session_menu.window)
		target=state->session_menu.window;
	else if(state->ime.visible&&state->ime.window)target=state->ime.window;
	else if(state->handheld_overlay_window&&
		state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE)
		target=state->handheld_overlay_window;
	else if(state->shade_overlay&&state->shade_window&&!state->shade_dragging)
		target=state->shade_window;
	count=shell_poll_inputs_to(state,target);
	if(count>0)state->last_input_ms=gui_activity_merge(
		state->last_input_ms,shell_now_ms()
	);
	if(state->locked){
		result=shell_lock_poll(&state->lock,0);
		return result<0&&errno==EINTR?0:result;
	}
	if(state->session_menu.active){
		result=shell_session_menu_poll(&state->session_menu,0);
		return result<0&&errno==EINTR?0:result;
	}
	if(state->ime.visible)(void)shell_ime_poll(&state->ime,0);
	else aux_lv_window_become_default(state->window);
	if(state->launcher_window&&state->launcher_open)
		(void)shell_dispatch_launcher(state->launcher_window);
	if(state->handheld_overlay_window&&
		state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE)
		(void)shell_dispatch_launcher(state->handheld_overlay_window);
	result=aux_lv_window_poll(state->window,0);
	if(result<0&&errno==EINTR)return 0;
	if(result<0)return result;
	if (state->launch_overlay_cleanup_pending && !state->launch_waiting &&
	    state->window && !shell_motion_busy(state) &&
	    (!state->launch_overlay_cleanup_due_ms ||
	     shell_now_ms() >= state->launch_overlay_cleanup_due_ms)) {
		shell_hide_launch_overlay(state);
		if (state->mobile_view == SHELL_MOBILE_APP) {
			shell_refresh_mobile_nav(state);
			shell_refresh_status_bar(state);
		}
		(void)shell_present_blit(state->window);
	}
	if(state->mobile_home_snapshot_restore_pending&&state->window&&
		!shell_motion_busy(state)){
		lv_display_t*disp=aux_lv_window_display(state->window);
		if(disp&&aux_lv_gfx2d_display_clean(disp)){
			bool prev_inv=lv_display_is_invalidation_enabled(disp);
			state->mobile_home_snapshot_restore_pending=false;
			(void)aux_lv_gfx2d_sync_back_buffer(disp);
			lv_display_enable_invalidation(disp,false);
			if(state->mobile_home_snapshot_img)
				lv_obj_add_flag(state->mobile_home_snapshot_img,LV_OBJ_FLAG_HIDDEN);
			if(state->mobile_home_layer){
				lv_obj_clear_flag(state->mobile_home_layer,LV_OBJ_FLAG_HIDDEN);
				if (state->mobile_app_strip) {
					lv_obj_set_style_translate_x(
						state->mobile_app_strip,
						-(int32_t)(state->launcher_page * state->home_page_width),
						0);
					lv_obj_set_style_translate_y(state->mobile_app_strip, 0, 0);
				}
			}
			lv_display_enable_invalidation(disp,prev_inv);
			state->accessibility_dirty=true;
			state->accessibility_due_ms=shell_now_ms()+120U;
		}
	}
	shell_capture_mobile_home_snapshot(state);
	if (state->shade_overlay && state->shade_scrim_window)
		(void)aux_lv_window_dispatch_input(state->shade_scrim_window);
	if (state->shade_overlay && state->shade_window)
		(void)shell_dispatch_launcher(state->shade_window);
	if(shell_shade_close_pending){
		shell_shade_close_pending=false;
		shell_set_shade_open(state,false);
	}
	if(state->shade_close_done){
		state->shade_close_done=false;
		if(!state->shade_open)shell_close_shade_immediate(state);
	}
	if(state->mobile_tasks_exit_done){
		state->mobile_tasks_exit_done=false;
		if(state->mobile_tasks_exiting){
			state->mobile_tasks_exiting=false;
			shell_go_home_apply(state,true);
			/* Schedule Home on the next vsync so it does not collide with the final Recents frame. */
			if(state->window&&aux_lv_window_schedule_frame(state->window)<0)
				(void)shell_present_blit(state->window);
		}
	}
	if(state->task_dismiss_done){
		uint32_t id=state->task_dismiss_id;
		uint64_t birth=state->task_dismiss_birth;
		state->task_dismiss_done=false;
		state->task_dismissing=false;
		state->task_dismiss_id=0;
		state->task_dismiss_birth=0;
		if(id&&birth&&shell_close_task_id(state,id,birth)<0)
			fprintf(stderr,"desktop-shell: close window %u: %s\n",id,strerror(errno));
	}
	if(state->ui_mode==SHELL_MODE_DESKTOP&&shell_chrome_dirty){
		result=shell_present_desktop_chrome(false);
		return result<0&&errno==EINTR?0:result;
	}
	return result;
}

static int shell_launcher_inject_key(
	shell_state*state,uint16_t code,bool pressed
){
	int saved=ETIMEDOUT;
	for(unsigned attempt=0;attempt<8U;attempt++){
		if(gui_wm_client_inject_key(state->wm_path,code,pressed)==0)return 0;
		saved=errno;
		if(saved!=ETIMEDOUT&&saved!=EAGAIN&&saved!=EWOULDBLOCK)break;
		(void)shell_dispatch(state);
		usleep(50000);
	}
	errno=saved;
	return -1;
}

static int shell_launcher_test_key(shell_state*state,uint16_t code){
	if (!state || shell_launcher_inject_key(state, code, true) < 0)
		return -1;
	if (shell_dispatch(state) < 0)
		return -1;
	/* A key that opened an application leaves its release with no shell window to take it. */
	if (shell_launcher_inject_key(state, code, false) < 0 && state->mobile_view != SHELL_MOBILE_APP)
		return -1;
	if (shell_dispatch(state) < 0)
		return -1;
	if (state->ui_mode == SHELL_MODE_DESKTOP)
		shell_apply_pending_launcher(state);
	return 0;
}

/* Settings comes as a program or as a package, as the image was built. */
static bool shell_first_result_is_settings(const shell_state*state){
	const char*program=state->apps.items[state->apps.filtered[0]].program;
	return desktop_shell_program_is(program,"/bin/settings")||
		!strcmp(program,"/bin/pkgd pkg launch org.auxiliaryos.settings org.auxiliaryos.settings.Main");
}

static int shell_run_launcher_exercise(shell_state*state){
	static const uint16_t search_keys[]={
		KEY_S,KEY_E,KEY_T,KEY_T,KEY_I,KEY_N,KEY_G,KEY_S,
	};
	struct wm_window_info window;
	uint64_t now;
	bool opened=false;
	size_t dock_count,grid_count,expected_page,row_start,row_target,page_capacity;
	if(!state||state->ui_mode!=SHELL_MODE_MOBILE||
		state->mobile_view!=SHELL_MOBILE_HOME){errno=EINVAL;return -1;}
	for(unsigned attempt=0;attempt<400U&&!state->wm_attached;attempt++){
		now=shell_now_ms();
		shell_watch_wm(state,now);
		shell_attach_wm(state,now);
		if(state->wm_attached)break;
		if(shell_dispatch(state)<0)return -1;
		usleep(25000);
	}
	if(!state->wm_attached){errno=EPERM;return -1;}
	/* Takes the keyboard focus its home screen is due before the first key. */
	if(shell_dispatch(state)<0)return -1;
	if(shell_launcher_test_key(state,KEY_HOME)<0)return -1;
	if(state->launcher_selection!=0){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=home selection=%zu\n",
			state->launcher_selection);
		errno=EPROTO;return -1;
	}
	if(shell_launcher_test_key(state,KEY_RIGHT)<0)return -1;
	if(state->launcher_selection!=1){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=right selection=%zu\n",
			state->launcher_selection);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"right-selection")<0)return -1;
	if(!state->launcher_layout.page.capacity||
		state->launcher_layout.page.page_count<2){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=layout capacity=%zu pages=%zu\n",
			state->launcher_layout.page.capacity,state->launcher_layout.page.page_count);
		errno=ENOSPC;return -1;
	}
	dock_count=state->launcher_layout.dock_count;
	grid_count=shell_mobile_grid_count(state);
	row_start=state->launcher_selection;
	page_capacity=state->launcher_layout.page.capacity;
	if((state->mobile_dock?lv_obj_get_child_count(state->mobile_dock):0)!=dock_count||
		!state->launcher_layout.columns||
		state->launcher_layout.columns>SIZE_MAX-row_start||
		dock_count>state->apps.filtered_count||
		grid_count<=state->launcher_layout.columns){
		fprintf(stderr,
			"DESKTOP_SHELL_INPUT_FAIL gate=grid columns=%u dock=%zu grid=%zu\n",
			state->launcher_layout.columns,dock_count,grid_count);
		errno=EPROTO;return -1;
	}
	row_target=dock_count+row_start;
	if(shell_launcher_test_key(state,KEY_DOWN)<0||
		state->launcher_selection!=row_target){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=down selection=%zu expected=%zu\n",
			state->launcher_selection,row_target);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"down-selection")<0)return -1;
	if(shell_launcher_test_key(state,KEY_LEFT)<0||
		state->launcher_selection!=dock_count){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=grid-left selection=%zu expected=%zu\n",
			state->launcher_selection,dock_count);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"grid-left-selection")<0)return -1;
	if(shell_launcher_test_key(state,KEY_UP)<0||
		state->launcher_selection!=0){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=up selection=%zu expected=%zu\n",
			state->launcher_selection,(size_t)0);
		errno=EPROTO;return -1;
	}
	if(shell_launcher_test_key(state,KEY_DOWN)<0||
		state->launcher_selection!=dock_count){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=dock-down selection=%zu expected=%zu\n",
			state->launcher_selection,dock_count);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"dock-down-selection")<0)return -1;
	row_target=dock_count+grid_count-1U;
	if(shell_launcher_test_key(state,KEY_LEFT)<0||
		state->launcher_selection!=row_target){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=grid-edge-left selection=%zu expected=%zu\n",
			state->launcher_selection,row_target);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"grid-edge-left-selection")<0)return -1;
	if(shell_launcher_test_key(state,KEY_RIGHT)<0||
		state->launcher_selection!=dock_count){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=grid-edge-right selection=%zu expected=%zu\n",
			state->launcher_selection,dock_count);
		errno=EPROTO;return -1;
	}
	row_target=dock_count+state->launcher_layout.columns;
	if(shell_launcher_test_key(state,KEY_DOWN)<0||
		state->launcher_selection!=row_target){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=grid-down selection=%zu expected=%zu\n",
			state->launcher_selection,row_target);
		errno=EPROTO;return -1;
	}
	if(shell_check_mobile_selection(state,"grid-down-selection")<0)return -1;
	if(shell_launcher_test_key(state,KEY_UP)<0||
		state->launcher_selection!=dock_count){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=grid-up selection=%zu expected=%zu\n",
			state->launcher_selection,dock_count);
		errno=EPROTO;return -1;
	}
	if(shell_launcher_test_key(state,KEY_END)<0)return -1;
	expected_page=(state->apps.filtered_count-1U-dock_count)/
		state->launcher_layout.page.capacity;
	if(state->launcher_selection!=state->apps.filtered_count-1U||
		state->launcher_page!=expected_page||
		state->launcher_layout.page.page!=expected_page){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=end selection=%zu count=%zu page=%zu expected=%zu\n",
			state->launcher_selection,state->apps.filtered_count,
			state->launcher_page,expected_page);
		errno=EPROTO;
		return -1;
	}
	if(shell_check_mobile_selection(state,"end-selection")<0)return -1;
	if(expected_page&&page_capacity){
		size_t previous_page=expected_page-1U;
		size_t expected_selection=dock_count+previous_page*page_capacity;
		if(shell_launcher_test_key(state,KEY_PAGEUP)<0||
			state->launcher_page!=previous_page||
			state->launcher_selection!=expected_selection){
			fprintf(stderr,
				"DESKTOP_SHELL_INPUT_FAIL gate=page-up page=%zu selection=%zu expected=%zu\n",
				state->launcher_page,state->launcher_selection,expected_selection);
			errno=EPROTO;return -1;
		}
		if(shell_check_mobile_selection(state,"page-up-selection")<0)return -1;
		if(shell_launcher_test_key(state,KEY_PAGEDOWN)<0||
			state->launcher_page!=expected_page||
			state->launcher_selection!=dock_count+expected_page*page_capacity){
			fprintf(stderr,
				"DESKTOP_SHELL_INPUT_FAIL gate=page-down page=%zu selection=%zu\n",
				state->launcher_page,state->launcher_selection);
			errno=EPROTO;return -1;
		}
		if(shell_check_mobile_selection(state,"page-down-selection")<0)return -1;
	}
	for(size_t index=0;index<sizeof(search_keys)/sizeof(search_keys[0]);index++)
		if(shell_launcher_test_key(state,search_keys[index])<0)return -1;
	if(!state->search_query_length||!state->apps.filtered_count||
		state->launcher_selection!=DESKTOP_SHELL_KEYBOARD_NO_INDEX||
		!shell_first_result_is_settings(state)){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=search length=%zu count=%zu selection=%zu\n",
			state->search_query_length,state->apps.filtered_count,
			state->launcher_selection);
		errno=EPROTO;return -1;
	}
	if(shell_launcher_test_key(state,KEY_ENTER)<0)return -1;
	if(state->mobile_view!=SHELL_MOBILE_APP){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=enter view=%d\n",state->mobile_view);
		errno=EPROTO;return -1;
	}
	/* Its window would take the keyboard from the searches below if it came later. */
	for(unsigned attempt=0;attempt<400U&&!opened;attempt++){
		if(shell_dispatch(state)<0)return -1;
		opened=shell_open_app_window(
			state->apps.items[state->apps.filtered[0]].program,&window
		)&&shell_handheld_focused_window(state,NULL)==window.id;
		if(!opened)usleep(25000);
	}
	if(!opened){
		fprintf(stderr,"DESKTOP_SHELL_INPUT_FAIL gate=app-window\n");
		errno=ETIMEDOUT;return -1;
	}
	/* The same key path must keep desktop Apps search's first result usable. */
	desktop_shell_search_query_clear(
		state->search_query, &state->search_query_length
	);
	state->launcher_page = 0;
	state->launcher_selection = DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	/* This transition models the next output's automatic form factor. */
	state->mode_set=false;
	state->output_mode=SHELL_PREFS_MODE_AUTO;
	state->form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	state->mode_set = true;
	state->output_mode = SHELL_PREFS_MODE_DESKTOP;
	state->prefs.mode = SHELL_PREFS_MODE_DESKTOP;
	state->requested_mode = SHELL_MODE_DESKTOP;
	if (shell_build_ui(state) < 0)
		return -1;
	if (state->ui_mode != SHELL_MODE_DESKTOP) {
		fprintf(stderr, "DESKTOP_SHELL_INPUT_FAIL gate=desktop-mode mode=%d\n",
			state->ui_mode);
		errno = EPROTO;
		return -1;
	}
	shell_set_launcher_open(state, true);
	if (!state->launcher_open || !state->launcher_window ||
		gui_wm_client_activate(
			state->wm_path, aux_lv_window_id(state->launcher_window), 0
		) < 0) {
		fprintf(stderr, "DESKTOP_SHELL_INPUT_FAIL gate=desktop-open open=%d\n",
			state->launcher_open);
		errno = EPROTO;
		return -1;
	}
	if (shell_dispatch(state) < 0)
		return -1;
	for (size_t index = 0; index < ARRAY_SIZE(search_keys); index++)
		if (shell_launcher_test_key(state, search_keys[index]) < 0)
			return -1;
	if (state->launcher_selection != 0 || state->apps.filtered_count != 1 ||
		!shell_first_result_is_settings(state)) {
		fprintf(stderr,
			"DESKTOP_SHELL_INPUT_FAIL gate=desktop-search selection=%zu count=%zu query=%s first=%s\n",
			state->launcher_selection, state->apps.filtered_count,
			desktop_shell_search_query_text(state->search_query),
			state->apps.filtered_count ? state->apps.items[state->apps.filtered[0]].program : ""
		);
		errno = EPROTO;
		return -1;
	}
	if (shell_launcher_test_key(state, KEY_ENTER) < 0 || state->launcher_open) {
		fprintf(stderr, "DESKTOP_SHELL_INPUT_FAIL gate=desktop-enter open=%d\n",
			state->launcher_open);
		errno = EPROTO;
		return -1;
	}
	fprintf(stderr,
		"DESKTOP_SHELL_INPUT_OK gate=1 first-result=1 dock=1 page=1 desktop=1\n"
	);
	return 0;
}

static uint32_t shell_lv_tick(void){
	return (uint32_t)shell_now_ms();
}

static uint64_t shell_clock_deadline(uint64_t now){
	struct timespec real;
	if(clock_gettime(CLOCK_REALTIME,&real)<0)return now+60000U;
	return now+(uint64_t)(60-real.tv_sec%60)*1000U-(uint64_t)real.tv_nsec/1000000U;
}

static void shell_limit_wait(int*timeout,uint64_t now,uint64_t deadline){
	int wait;
	if(!deadline)return;
	wait=deadline<=now?0:deadline-now>INT_MAX?INT_MAX:(int)(deadline-now);
	if(*timeout<0||wait<*timeout)*timeout=wait;
}

static bool shell_window_ready(aux_lv_window*window){
	return window&&gui_window_client_has_events(aux_lv_window_client(window));
}

static int shell_wait(shell_state*state,uint64_t clock_due){
	struct pollfd*fds=state->wait_fds;
	size_t count=0;
	struct timespec time;
	sigset_t set,previous;
	int result,timeout=-1,saved;
	uint32_t next_timer,watched;
	uint64_t now;
	/* Window clients and status subscriptions share the GUI bus. */
	fds[count++]=(struct pollfd){.fd=gui_bus_current(),.events=POLLIN};
	next_timer=state->window?aux_lv_timer_next_ms():LV_NO_TIMER_READY;
	now=shell_now_ms();
	{
		bool frame_paced=(state->window&&aux_lv_window_client(state->window)&&
			aux_lv_window_client(state->window)->frame_pending)||
			(state->shade_overlay&&state->shade_window&&
			aux_lv_window_client(state->shade_window)&&
			aux_lv_window_client(state->shade_window)->frame_pending);
		if(next_timer!=LV_NO_TIMER_READY&&!frame_paced)
			shell_limit_wait(&timeout,now,now+next_timer);
	}
	/* A call after its turn in the loop may have brought it. */
	if(state->relaunch_pid&&!state->locked)return 0;
	if(state->locked){
		if(shell_window_ready(state->lock.window))return 0;
		timeout=aux_lv_window_wait_limit(state->lock.window,timeout);
		if(state->watch_mode&&state->ambient_ready)
			shell_limit_wait(&timeout,now,state->ambient_owner.next_deadline_ms);
	}else if(state->session_menu.active){
		if(shell_window_ready(state->session_menu.window))return 0;
		timeout=aux_lv_window_wait_limit(state->session_menu.window,timeout);
	}else{
		aux_lv_window*windows[]={
			state->window,state->ime.visible?state->ime.window:NULL,
			state->launcher_open?state->launcher_window:NULL,
			state->handheld.phase!=DESKTOP_SHELL_HANDHELD_ACTIVE?state->handheld_overlay_window:NULL,
			state->shade_overlay?state->shade_scrim_window:NULL,
			state->shade_overlay?state->shade_window:NULL,
		};
		for(size_t i=0;i<sizeof(windows)/sizeof(windows[0]);i++){
			if(shell_window_ready(windows[i]))return 0;
			if (windows[i] == state->shade_scrim_window)
				continue;
			timeout=aux_lv_window_wait_limit(windows[i],timeout);
		}
	}
	for(size_t i=0;i<state->input_count;i++){
		aux_lv_evdev*input=&state->inputs[i];
		if(input->fd>=0)
			fds[count++]=(struct pollfd){.fd=input->fd,.events=POLLIN};
		else shell_limit_wait(&timeout,now,input->retry_after_ms);
	}
	if(!state->wm_watching)
		shell_limit_wait(&timeout,now,state->wm_watch_retry_ms);
	if(!state->wm_attached&&state->supervisor_pid>1&&!state->attach_backoff.stopped&&
		(!state->wm_watching||state->wm_available))
		shell_limit_wait(&timeout,now,state->attach_backoff.after_ms);
	if(state->wm_attached&&state->kiosk_pending&&!state->locked){
		shell_limit_wait(&timeout,now,state->kiosk_backoff.after_ms);
		shell_limit_wait(&timeout,now,state->kiosk_window_due_ms);
	}
	if(state->lock_due)shell_limit_wait(&timeout,now,state->lock_backoff.after_ms);
	else if(state->wm_attached&&state->lock_check)
		shell_limit_wait(&timeout,now,state->lock_check_ms);
	if(state->output_backoff.delay_ms&&!state->output_backoff.stopped)
		shell_limit_wait(&timeout,now,state->output_backoff.after_ms);
	if(!state->locked){
		shell_limit_wait(&timeout,now,state->prefs_watch_retry_ms);
		shell_limit_wait(&timeout,now,state->prefs_backoff.after_ms);
		shell_limit_wait(&timeout,now,state->status_watch_retry_ms);
		shell_limit_wait(&timeout,now,clock_due);
		shell_limit_wait(&timeout,now,state->wallpaper_power_poll_ms);
		shell_limit_wait(&timeout,now,state->wallpaper_runtime.next_frame_ms);
		if(state->wallpaper_state_watch<0)
			shell_limit_wait(&timeout,now,state->wallpaper_watch_retry_ms);
		if(state->watch_mode)
			shell_limit_wait(&timeout,now,shell_watch_next_power_deadline(state));
		if(state->prefs.lock_enabled&&state->prefs.idle_lock_sec){
			uint64_t expiry=state->last_input_ms+(uint64_t)state->prefs.idle_lock_sec*1000U;
			uint64_t retry=state->last_activity_query_ms+SHELL_ACTIVITY_RETRY_MS;
			shell_limit_wait(&timeout,now,expiry>retry?expiry:retry);
		}
		if(!state->workarea_published&&!state->workarea_backoff.stopped&&
			(!state->wm_watching||state->wm_available))
			shell_limit_wait(&timeout,now,state->workarea_backoff.after_ms);
		if(state->gesture_chrome_revealed)
			shell_limit_wait(&timeout,now,state->gesture_chrome_revealed_until_ms);
		if(state->quick_follow_id&&state->window)
			shell_limit_wait(&timeout,now,state->quick_follow_backoff.after_ms);
		if(state->recents_cleanup_due_ms)
			shell_limit_wait(&timeout,now,state->recents_cleanup_due_ms);
		if(state->mobile_app_bars_due_ms)
			shell_limit_wait(&timeout,now,state->mobile_app_bars_due_ms);
		if(state->accessibility_dirty&&state->accessibility_due_ms){
			uint64_t due=state->accessibility_due_ms;

			if(state->wm_transition_quiet_until_ms>due)
				due=state->wm_transition_quiet_until_ms;
			if(!shell_motion_busy(state))
				shell_limit_wait(&timeout,now,due);
			else if(state->wm_transition_quiet_until_ms>now)
				shell_limit_wait(&timeout,now,state->wm_transition_quiet_until_ms);
		}
		if ((state->mobile_home_snapshot_restore_pending ||
		     state->mobile_present_deferred) &&
		    state->wm_transition_quiet_until_ms > now)
			shell_limit_wait(&timeout, now, state->wm_transition_quiet_until_ms);
		if (state->launch_overlay_cleanup_pending &&
		    state->launch_overlay_cleanup_due_ms > now)
			shell_limit_wait(&timeout, now, state->launch_overlay_cleanup_due_ms);
		shell_limit_wait(&timeout,now,state->ime_poll_after_ms);
		shell_limit_wait(&timeout,now,state->app_scope_retry_after_ms);
		shell_limit_wait(&timeout,now,state->keyboard_focus_retry_ms);
		if(state->prefs.show_fps&&state->fps_poll_after_ms)
			shell_limit_wait(&timeout,now,state->fps_poll_after_ms);
		if(!state->session_menu_prewarmed&&!state->session_menu.window&&
			state->session_menu_prewarm_at)
			shell_limit_wait(&timeout,now,state->session_menu_prewarm_at);
		if(state->ui_mode==SHELL_MODE_MOBILE&&!state->shade_prewarmed&&
			!state->shade_window&&state->session_menu_prewarm_at)
			shell_limit_wait(&timeout,now,state->session_menu_prewarm_at+400U);
		if(shell_closed_shade_wake(state))
			shell_limit_wait(&timeout,now,shell_closed_shade_wake(state));
		watched=SHELL_WM_WATCH_LAUNCHER|SHELL_WM_WATCH_IME|SHELL_WM_WATCH_PREFS;
		if(state->ui_mode==SHELL_MODE_DESKTOP)
			watched|=SHELL_WM_WATCH_DOCK|SHELL_WM_WATCH_TASKS;
		else if(!state->shade_open&&
			(state->mobile_view==SHELL_MOBILE_APP||state->mobile_view==SHELL_MOBILE_TASKS))
			watched|=SHELL_WM_WATCH_TASKS;
		for(size_t i=0;i<state->taskbar_launches.count;i++)
			shell_limit_wait(&timeout,now,state->taskbar_launches.entries[i].deadline_ms);
		if(state->launch_waiting)
			shell_limit_wait(&timeout,now,
				state->launch_started_ms+SHELL_TASKBAR_PENDING_TIMEOUT_MS);
		if((state->wm_watch_pending&watched)||state->prefs_due||state->wallpaper_due||
			state->notifications_due||state->battery_due)return 0;
	}
	timeout=gui_bus_wait_limit(timeout);
	time=(struct timespec){.tv_sec=timeout/1000,.tv_nsec=(timeout%1000)*1000000L};
	/* A signal must wake us even if it arrives just before the wait. */
	sigemptyset(&set);
	sigaddset(&set,SIGCHLD);
	sigaddset(&set,SIGINT);
	sigaddset(&set,SIGTERM);
	if(sigprocmask(SIG_BLOCK,&set,&previous)<0)return -1;
	result=(shell_stopping||shell_child_event)?0:
		ppoll(fds,count,timeout<0?NULL:&time,&previous);
	saved=errno;
	if(sigprocmask(SIG_SETMASK,&previous,NULL)<0)return -1;
	if(result<0&&saved==EINTR)return 0;
	errno=saved;
	return result;
}

/*
 * A phone always types on the screen; a desktop does while the touchscreen is
 * what was used last. Neither does with a keyboard plugged in, unless called up.
 */
static void shell_update_ime(shell_state*state,uint64_t now){
	gui_wm_ime_status status;
	int read_result;
	read_result=shell_ime_status_fetch(
		state->wm_watching,&state->wm_watch_pending,SHELL_WM_WATCH_IME,
		&state->ime_poll_after_ms,now,
		shell_ime_status_read,(void*)state->wm_path,&status
	);
	if(read_result<=0){
		if(state->wm_watching&&!state->wm_available&&state->ime.window)shell_ime_hide(&state->ime);
		return;
	}
	state->ime_poll_after_ms=0;
	if(state->wm_watching)state->wm_watch_pending&=~SHELL_WM_WATCH_IME;
	if(state->ui_mode!=SHELL_MODE_MOBILE&&!status.touch)status.visible=false;
	if(state->ime_button){
		bool offered=status.field&&status.keyboard;
		/* Pressing it takes the field's focus first; stay up for the click. */
		if(!offered&&lv_obj_has_state(state->ime_button,LV_STATE_PRESSED))offered=true;
		if(offered!=!lv_obj_has_flag(state->ime_button,LV_OBJ_FLAG_HIDDEN)){
			if(offered)lv_obj_remove_flag(state->ime_button,LV_OBJ_FLAG_HIDDEN);
			else lv_obj_add_flag(state->ime_button,LV_OBJ_FLAG_HIDDEN);
			shell_chrome_dirty=true;
		}
	}
	if(state->ime.window&&state->ime.controller!=
		(state->requested_mode==SHELL_MODE_HANDHELD)){
		shell_ime_close(&state->ime);
		state->ime_poll_after_ms=0;
	}
	if(status.visible){
		bool was_visible = state->ime.visible;

		if(shell_ensure_ime(state)<0)return;
		shell_ime_set_terminal(&state->ime, status.terminal);
		shell_place_ime(state);
		shell_ime_show(&state->ime,status.window_id,status.birth);
		if (!was_visible && state->launch_overlay_cleanup_pending &&
		    state->launch_overlay_cleanup_due_ms < now + 380U)
			state->launch_overlay_cleanup_due_ms = now + 380U;
		if (!was_visible && state->mobile_app_bars_due_ms &&
		    state->mobile_app_bars_due_ms < now + 260U)
			state->mobile_app_bars_due_ms = now + 260U;
	}else if(state->ime.window)shell_ime_hide(&state->ime);
}

static void shell_ime_button_event(lv_event_t*event){
	(void)event;
	(void)gui_wm_client_ime_request(shell_main.wm_path,!shell_main.ime.visible);
}

static lv_obj_t*shell_create_ime_button(lv_obj_t*parent,int32_t extent){
	lv_obj_t*button=lv_button_create(parent);
	lv_obj_t*mark;
	if(!button)return NULL;
	lv_obj_set_size(button,extent,extent);
	lv_obj_set_style_radius(button,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_pad_all(button,0,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
	lv_obj_set_style_bg_color(button,lv_color_white(),LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(button,LV_OPA_20,LV_STATE_PRESSED);
	shell_harden_chrome(button);
	lv_obj_remove_flag(button,LV_OBJ_FLAG_CLICK_FOCUSABLE);
	lv_obj_add_flag(button,LV_OBJ_FLAG_HIDDEN);
	mark=lv_label_create(button);
	aux_lv_label_setup_ttf(mark,aux_lv_font_normal(),0,LV_SYMBOL_KEYBOARD);
	lv_obj_center(mark);
	lv_obj_add_event_cb(button,shell_ime_button_event,LV_EVENT_CLICKED,NULL);
	return button;
}

/* Shows the settings as they are now; fails only when they could not be read. */
static int shell_check_prefs_reload(shell_state*state){
	shell_prefs fresh;
	shell_prefs old_prefs;
	shell_mobile_view view;
	size_t depth;
	bool shade_open,fresh_auto,old_auto;
	shell_mode_kind old_requested,old_ui;
	bool old_watch_mode,old_watch_buttons;
	bool old_notification_open;
	gui_watch_shape old_watch_shape;
	gui_watch_input old_watch_input;
	gui_watch_power old_power;
	shell_prefs_init(&fresh);
	if(shell_prefs_load(&fresh,NULL)<0)return -1;
	(void)shell_wallpaper_override(&fresh);
	fresh_auto=fresh.dpi==SHELL_PREFS_DPI_AUTO;
	/* Compare densities as used, so an automatic dpi does not read as a change. */
	fresh.dpi=gui_tv_resolve_dpi(
		state->mode_set?state->output_mode:fresh.mode,
		state->output_features,state->form_factor,fresh.dpi,state->output_dpi
	);
	bool ui_changed=fresh_auto!=state->dpi_auto||shell_prefs_ui_changed(&state->prefs,&fresh);
	bool pointer_changed=fresh.pointer_speed!=state->prefs.pointer_speed;
	if(!ui_changed&&!pointer_changed)return 0;
	view=state->mobile_view;
	depth=state->mobile_history.count;
	shade_open=state->shade_open;
	old_prefs=state->prefs;
	old_auto=state->dpi_auto;
	old_requested=state->requested_mode;
	old_ui=state->ui_mode;
	old_watch_mode=state->watch_mode;
	old_watch_buttons=state->watch_buttons;
	old_notification_open=state->watch_notification_open;
	old_watch_shape=state->watch_shape;
	old_watch_input=state->prefs.watch_input;
	old_power=state->watch_power;
	state->prefs=fresh;
	state->dpi_auto=fresh_auto;
	shell_rotation_lock_changed(state);
	shell_prefs_set_ui_dpi(state->prefs.dpi);
	shell_sync_from_prefs(state);
	(void)gui_i18n_set_locale(state->prefs.language);
	if(ui_changed){
		if(state->window)aux_lv_window_set_dpi(state->window,state->prefs.dpi);
		if(shell_build_ui(state)<0){
			state->prefs=old_prefs;
			state->prefs.watch_input=old_watch_input;
			state->dpi_auto=old_auto;
			state->requested_mode=old_requested;
			state->ui_mode=old_ui;
			state->watch_mode=old_watch_mode;
			state->watch_buttons=old_watch_buttons;
			state->watch_notification_open=old_notification_open;
			state->watch_shape=old_watch_shape;
			state->watch_power=old_power;
			state->mobile_view=view;
			state->mobile_history.count=depth;
			shell_prefs_set_ui_dpi(state->prefs.dpi);
			(void)gui_i18n_set_locale(state->prefs.language);
			if(state->window)aux_lv_window_set_dpi(state->window,state->prefs.dpi);
			(void)shell_build_ui(state);
			state->mobile_view=view;
			state->mobile_history.count=depth;
			(void)shell_watch_set_power(state,old_watch_mode?
				old_power.state:GUI_WATCH_POWER_NORMAL);
			return 0;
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
		shell_ime_sync_theme(&state->ime);
		shell_place_ime(state);
		shell_destroy_fps_overlay(state);
	}
	shell_apply_pointer_scale(state);
	(void)shell_present_blit(state->window);
	return 0;
}

/* A change is announced once: settings that could not be read then are read again until they can be. */
static void shell_update_prefs(shell_state*state){
	state->prefs_due=false;
	/* What is there but makes no sense waits for the next change. */
	if(shell_check_prefs_reload(state)<0&&errno!=EINVAL&&errno!=EEXIST&&errno!=ENAMETOOLONG)
		desktop_shell_backoff_failed(&state->prefs_backoff,shell_now_ms());
	else desktop_shell_backoff_reset(&state->prefs_backoff);
}

static void shell_check_fold(shell_state*state){
	shell_prefs_mode mode=shell_read_fold_mode(state);
	state->fold_dirty=false;
	if(mode==state->fold_mode)return;
	state->fold_mode=mode;
	if(state->prefs.mode!=SHELL_PREFS_MODE_AUTO||
		shell_prefs_mode_is_mobile(mode,state->width,state->height)==
		(state->ui_mode==SHELL_MODE_MOBILE))return;
	if(shell_build_ui(state)==0)(void)shell_present_blit(state->window);
}

static void shell_enter_locked_ambient(shell_state*state,uint64_t ms){
	gui_watch_ambient_policy policy;
	gui_window_info info;
	uint32_t inset=8U;
	if(!state||!state->lock.window||
		gui_window_client_get_info(aux_lv_window_client(state->lock.window),&info)<0)
		return;
	if(info.width<4U*inset)inset=info.width/4U;
	if(info.height<4U*inset)inset=info.height/4U;
	policy=(gui_watch_ambient_policy){
		.width=info.width,.height=info.height,
		.scene_width=(info.width-2U*inset)/2U,
		.scene_height=(info.height-2U*inset)/2U,
		.update_period_ms=GUI_WATCH_AMBIENT_DEFAULT_UPDATE_MS,
		.movement_period_ms=GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_MS,
		.movement_step_px=GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_STEP,
		.safe_inset_px=inset,
		.ambient_brightness=GUI_WATCH_AMBIENT_DEFAULT_BRIGHTNESS,
	};
	if(gui_watch_ambient_init(&state->ambient_state,&policy,ms)<0||
		gui_watch_ambient_lvgl_owner_start(
			&state->ambient_owner,&state->ambient_state,state->lock.window,
			shell_ambient_draw,shell_ambient_panel_power,state,gui_bus(),geteuid()
		)<0)return;
	state->ambient_state.surface_id=info.id;
	state->ambient_state.surface_birth=info.birth;
	state->ambient_ready=true;
	state->ambient_owner.binding.keep_window_visible=true;
	if(aux_lv_window_register_scene_timer(state->lock.window,state->lock.ticker)<0||
		gui_watch_ambient_lvgl_set_power_hooks(&state->ambient_owner.binding,
			shell_ambient_get_brightness,shell_ambient_set_brightness,
			shell_ambient_panel_power,state)<0||
		gui_watch_ambient_lvgl_owner_enter(&state->ambient_owner,ms)<0){
		if(!gui_watch_ambient_active(&state->ambient_state))
			(void)shell_ambient_stop(state);
	}
}

static void shell_check_idle_lock(shell_state*state,uint64_t ms){
	uint64_t manager_activity_ms,timeout_ms;
	if(!state->last_input_ms){
		state->last_input_ms=ms;
		if(!state->locked)return;
	}
	if(state->watch_mode){
		uint64_t ambient_ms,low_ms;
		gui_watch_power_state target=GUI_WATCH_POWER_NORMAL;
		shell_watch_idle_thresholds(state,&ambient_ms,&low_ms);
		if(state->locked||gui_activity_expired(ms,state->last_input_ms,low_ms))
			target=GUI_WATCH_POWER_LOW;
		else if(gui_activity_expired(ms,state->last_input_ms,ambient_ms))
			target=GUI_WATCH_POWER_AMBIENT;
		if(target!=state->watch_power.state)
			(void)shell_watch_set_power(state,target);
	}
	if(state->locked||!state->prefs.idle_lock_sec)return;
	timeout_ms=(uint64_t)state->prefs.idle_lock_sec*1000ULL;
	if(!state->prefs.lock_enabled)return;
	if(!gui_activity_expired(ms,state->last_input_ms,timeout_ms))return;
	if(state->last_activity_query_ms&&!gui_activity_expired(
		ms,state->last_activity_query_ms,SHELL_ACTIVITY_RETRY_MS
	))return;
	state->last_activity_query_ms=ms;
#ifdef CONFIG_FULL_SELFTEST
	if(shell_idle_lock_test)manager_activity_ms=0;
	else
#endif
	if(gui_wm_client_activity_status(state->wm_path,&manager_activity_ms)<0)return;
	state->last_input_ms=gui_activity_merge(
		state->last_input_ms,manager_activity_ms
	);
	ms=shell_now_ms();
	if(!gui_activity_expired(ms,state->last_input_ms,timeout_ms))
		return;
	if(shell_show_lock(state)<0)return;
	if(!state->watch_mode)shell_enter_locked_ambient(state,ms);
}

static int shell_invalid_options(const char*name){
	shell_usage(name);
	shell_close_inputs(&shell_main);
	shell_clear_apps(&shell_main);
	return 2;
}

int desktop_shell_main(int argc,char**argv){
	enum{
		SHELL_OPT_ONCE=256,
		SHELL_OPT_INPUT_DISPLAY,
		SHELL_OPT_DPI,
		SHELL_OPT_NAV,
		SHELL_OPT_CUTOUT,
		SHELL_OPT_WATCH_SHAPE,
		SHELL_OPT_WATCH_INPUT,
		SHELL_OPT_SESSION_PID,
		SHELL_OPT_KIOSK,
#if defined(AUXILIARYOS_APP_E2E_TEST)
		SHELL_OPT_TEST_LAUNCH,
#endif
		SHELL_OPT_EXERCISE_HANDHELD,
		SHELL_OPT_TOUCHPAD_WM,
		SHELL_OPT_EXERCISE_LAUNCHER,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"wm",required_argument,NULL,'w'},
		{"input",required_argument,NULL,'i'},
		{"input-display",required_argument,NULL,SHELL_OPT_INPUT_DISPLAY},
		{"app",required_argument,NULL,'a'},
		{"mode",required_argument,NULL,'m'},
		{"theme",required_argument,NULL,'t'},
		{"dpi",required_argument,NULL,SHELL_OPT_DPI},
		{"nav",required_argument,NULL,SHELL_OPT_NAV},
		{"cutout",required_argument,NULL,SHELL_OPT_CUTOUT},
		{"watch-shape",required_argument,NULL,SHELL_OPT_WATCH_SHAPE},
		{"watch-input",required_argument,NULL,SHELL_OPT_WATCH_INPUT},
		{"session-pid",required_argument,NULL,SHELL_OPT_SESSION_PID},
		{"kiosk",required_argument,NULL,SHELL_OPT_KIOSK},
#if defined(AUXILIARYOS_APP_E2E_TEST)
		{"test-launch",required_argument,NULL,SHELL_OPT_TEST_LAUNCH},
#endif
		{"exercise-handheld",no_argument,NULL,SHELL_OPT_EXERCISE_HANDHELD},
		{"touchpad-wm",required_argument,NULL,SHELL_OPT_TOUCHPAD_WM},
		{"exercise-launcher",no_argument,NULL,SHELL_OPT_EXERCISE_LAUNCHER},
		{"once",no_argument,NULL,SHELL_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	unsigned output=0,dpi=0,supervisor_pid=0;
	static char default_wm_path[sizeof(WM_BUS_PREFIX)+16];
	const char*wm_path=NULL;
	bool once=false,have_theme=false,have_nav=false,have_cutout=false;
	bool have_watch_shape=false,have_watch_input=false;
	shell_theme_kind theme=SHELL_THEME_DARK;
	shell_prefs_nav nav=SHELL_PREFS_NAV_BUTTONS;
	gui_watch_shape watch_shape;
	gui_watch_input watch_input=GUI_WATCH_INPUT_TOUCH;
	shell_prefs cutout_prefs;
	int option,result=1,saved;
	uint64_t clock_due=0;
	memset(&shell_main,0,sizeof(shell_main));
	shell_main.wallpaper_display_on=true;
	shell_main.prefs_watch=-1;
	shell_main.battery_watch=-1;
	shell_main.output_caps_watch=-1;
	shell_main.relaunch_watch=-1;
	shell_main.wallpaper_state_watch=-1;
	shell_main.wallpaper_events_watch=-1;
	shell_main.handheld_watch=-1;
	shell_main.volume_watch=-1;
	shell_main.touchpad_wm_watch=-1;
	desktop_shell_task_preview_cache_init(&shell_main.task_previews);
	desktop_shell_task_preview_cache_set_release(
		&shell_main.task_previews,shell_task_preview_release_gpu,&shell_main
	);
	setvbuf(stderr,NULL,_IONBF,0);
	desktop_shell_notification_store_init(&shell_main.notifications);
	shell_main.notification_path=NOTIFICATION_BUS_PATH;
	shell_main.network_events_watch=shell_main.network_properties_watch=
		shell_main.network_names_watch=shell_main.network_wifi_state_watch=
		shell_main.network_link_state_watch=-1;
	shell_main.bluetooth_events_watch=shell_main.bluetooth_state_watch=
		shell_main.bluetooth_names_watch=-1;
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
	while((option=getopt_long(argc,argv,"a:d:w:i:m:t:h",options,NULL))!=-1)switch(option){
	case 'a':
		if(desktop_shell_launcher_apps_add_spec(&shell_main.apps,optarg)<0)
			return shell_invalid_options(argv[0]);
		break;
	case 'd':
		if(shell_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&output)<0)
			return shell_invalid_options(argv[0]);
		break;
	case 'w':
		if(optarg[0]!='/')return shell_invalid_options(argv[0]);
		wm_path=optarg;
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
		if(shell_prefs_parse_mode(optarg,&shell_main.output_mode)<0)
			return shell_invalid_options(argv[0]);
		shell_main.mode_set=true;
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
	case SHELL_OPT_WATCH_SHAPE:
		if(shell_parse_watch_shape(optarg,&watch_shape)<0)
			return shell_invalid_options(argv[0]);
		have_watch_shape=true;
		break;
	case SHELL_OPT_WATCH_INPUT:
		if(shell_parse_watch_input(optarg,&watch_input)<0)
			return shell_invalid_options(argv[0]);
		have_watch_input=true;
		break;
	case SHELL_OPT_SESSION_PID:
		if(shell_parse_unsigned(optarg,INT_MAX,&supervisor_pid)<0||!supervisor_pid)
			return shell_invalid_options(argv[0]);
		break;
	case SHELL_OPT_KIOSK:
		if(optarg[0]!='/'||strlen(optarg)>=sizeof(shell_main.kiosk_program))
			return shell_invalid_options(argv[0]);
		strcpy(shell_main.kiosk_program,optarg);
		shell_main.kiosk_pending=true;
		break;
#if defined(AUXILIARYOS_APP_E2E_TEST)
	case SHELL_OPT_TEST_LAUNCH:
		if(optarg[0]!='/'||strlen(optarg)>=sizeof(shell_main.app_e2e_program))
			return shell_invalid_options(argv[0]);
		strcpy(shell_main.app_e2e_program,optarg);
		shell_main.app_e2e=true;
		break;
#endif
	case SHELL_OPT_ONCE:once=true;break;
	case SHELL_OPT_EXERCISE_HANDHELD:shell_main.exercise_handheld=true;break;
	case SHELL_OPT_TOUCHPAD_WM:
		if(optarg[0]!='/'||strlen(optarg)>=IPCBUS_PATH_MAX)
			return shell_invalid_options(argv[0]);
		shell_main.touchpad_wm_path=optarg;
		break;
	case SHELL_OPT_EXERCISE_LAUNCHER:shell_main.exercise_launcher=true;break;
	case 'h':
		shell_usage(argv[0]);
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		return 0;
	default:return shell_invalid_options(argv[0]);
	}
	if(optind!=argc)return shell_invalid_options(argv[0]);
	if(shell_seed_utilities(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: applications: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(shell_main.exercise_launcher){
		for(size_t index=0;index<32U;index++){
			char name[32],program[64];
			(void)snprintf(name,sizeof(name),"Launcher input tile %zu",index);
			(void)snprintf(program,sizeof(program),
				"/bin/launcher-input-tile-%zu",index
			);
			if(desktop_shell_launcher_apps_add(
				&shell_main.apps,name,program
			)<0){
				saved=errno;
				shell_close_inputs(&shell_main);
				shell_clear_apps(&shell_main);
				errno=saved;
				return 1;
			}
		}
	}
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(shell_main.app_e2e){
		int status=1;
		pid_t child;
		shell_start_app_mode(shell_main.app_e2e_program,false);
		child=shell_main.app_e2e_child;
		if(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status))
			result=WEXITSTATUS(status);
		shell_clear_apps(&shell_main);
		return child>0&&WIFEXITED(status)?result:1;
	}
#endif
	if(have_theme)shell_main.prefs.theme=shell_theme_to_prefs(theme);
	if(have_nav)shell_main.prefs.nav=nav;
	if(dpi)shell_main.prefs.dpi=dpi;
	if(have_cutout){
		shell_main.prefs.cutout_x=cutout_prefs.cutout_x;
		shell_main.prefs.cutout_y=cutout_prefs.cutout_y;
		shell_main.prefs.cutout_w=cutout_prefs.cutout_w;
		shell_main.prefs.cutout_h=cutout_prefs.cutout_h;
	}
	if(have_watch_shape)shell_main.prefs.watch_shape=watch_shape;
	if(have_watch_input)shell_main.prefs.watch_input=watch_input;
	shell_sync_from_prefs(&shell_main);
	(void)shell_wallpaper_override(&shell_main.prefs);
	shell_sync_from_prefs(&shell_main);
	shell_main.watch_shape=have_watch_shape?watch_shape:shell_main.prefs.watch_shape;
	shell_main.watch_buttons=have_watch_input?
		watch_input!=GUI_WATCH_INPUT_TOUCH:
		shell_main.prefs.watch_input!=GUI_WATCH_INPUT_TOUCH;
	(void)textdomain("desktop-shell");
	gui_i18n_init_from_prefs(&shell_main.prefs);
	shell_main.output=output;
	/* Without --wm, the manager of the shell's own display. */
	if(!wm_path&&gui_wm_client_path(output,default_wm_path,sizeof(default_wm_path))==0)wm_path=default_wm_path;
	shell_main.wm_path=wm_path?:WM_BUS_PATH;
	shell_main.supervisor_pid=(pid_t)supervisor_pid;
	shell_main.once=once;
	desktop_shell_touchpad_init(&shell_main.touchpad);
	if(shell_main.touchpad_wm_path&&desktop_shell_touchpad_set_enabled(
		&shell_main.touchpad,true
	)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: touchpad: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(shell_launcher_tiles_reserve(shell_main.apps.count)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: applications: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(signal(SIGINT,shell_signal)==SIG_ERR||signal(SIGTERM,shell_signal)==SIG_ERR||
		signal(SIGCHLD,shell_signal)==SIG_ERR){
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
	if(shell_watch_notifications(&shell_main)<0)
		fprintf(stderr,"desktop-shell: notifications: %s\n",strerror(errno));
	if(shell_main.ui_mode==SHELL_MODE_MOBILE&&shell_poll_notifications(&shell_main)){
		if(shell_main.watch_mode)shell_refresh_mobile_workspace(&shell_main);
		shell_refresh_status_bar(&shell_main);
		if(shell_main.shade_open)shell_refresh_shade(&shell_main);
		(void)shell_present_blit(shell_main.window);
	}
	if(shell_open_inputs(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: input: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		shell_radio_close(&shell_main);
		aux_lv_window_destroy(shell_main.window);
		shell_main.window=NULL;
		gui_motion_adapter_destroy(shell_main.motion);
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
	if(shell_main.touchpad_wm_path&&shell_main.touchpad_wm_up&&
		shell_touchpad_start(&shell_main,NULL)<0)
		fprintf(stderr,"desktop-shell: touchpad grab deferred: %s\n",strerror(errno));
	if(shell_main.exercise_launcher&&shell_run_launcher_exercise(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: launcher exercise: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		aux_lv_window_destroy(shell_main.window);
		shell_main.window=NULL;
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	if(shell_main.exercise_handheld&&shell_run_handheld_exercise(&shell_main)<0){
		saved=errno;
		fprintf(stderr,"desktop-shell: handheld exercise: %s\n",strerror(errno));
		shell_close_inputs(&shell_main);
		aux_lv_window_destroy(shell_main.window);
		shell_main.window=NULL;
		shell_clear_apps(&shell_main);
		errno=saved;
		return 1;
	}
	shell_main.last_input_ms=shell_now_ms();
	shell_main.session_menu_prewarm_at=shell_main.last_input_ms+1500U;
	shell_main.wait_fds=calloc(shell_main.input_count+1,sizeof(*shell_main.wait_fds));
	if(!shell_main.wait_fds){
		fprintf(stderr,"desktop-shell: poll descriptors: %s\n",strerror(errno));
		goto close_shell;
	}
	shell_prefs_watch_retry(&shell_main,shell_now_ms());
	shell_status_watch(&shell_main,shell_now_ms());
	shell_output_caps_watch_retry(&shell_main,shell_now_ms());
	shell_relaunch_watch_retry(&shell_main,shell_now_ms());
	shell_main.battery_due=true;
	shell_main.prefs_due=true;
	shell_wallpaper_watch(&shell_main,shell_now_ms());
	if(once){
		shell_finish_ttf_apply(&shell_main);
		result=0;
	}else while(shell_main.running&&!shell_stopping){
		uint64_t ms;
		bool battery_changed,clock_changed,tasks_changed;
		if(shell_dispatch(&shell_main)<0){
			if(errno==EINTR)continue;
			fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
			break;
		}
		if(shell_main.radio_due){
			bool changed;
			shell_main.radio_due=false;
			changed=shell_radio_refresh(&shell_main);
			if(shell_main.locked)shell_main.radio_ui_due=true;
			else if(changed)shell_radio_refresh_ui(&shell_main);
		}
		ms=shell_now_ms();
		shell_watch_wm(&shell_main,ms);
		shell_attach_wm(&shell_main,ms);
		shell_retry_lock(&shell_main,ms);
		shell_restore_lock(&shell_main,ms);
		shell_prefs_watch_retry(&shell_main,ms);
		shell_status_watch(&shell_main,ms);
		shell_output_caps_watch_retry(&shell_main,ms);
		shell_relaunch_watch_retry(&shell_main,ms);
		if(shell_main.output_caps_due){
			shell_main.output_caps_due=false;
			/* Changed outputs are worth another try at what was given up. */
			desktop_shell_backoff_reset(&shell_main.attach_backoff);
			desktop_shell_backoff_reset(&shell_main.workarea_backoff);
			desktop_shell_backoff_reset(&shell_main.output_backoff);
			shell_try_output_caps(&shell_main,ms);
		}else if(shell_main.output_backoff.delay_ms&&
			desktop_shell_backoff_due(&shell_main.output_backoff,ms))
			shell_try_output_caps(&shell_main,ms);
		if(shell_child_event){
			pid_t child;
			int status;
			shell_child_event=0;
			while((child=waitpid(-1,&status,WNOHANG))>0){
				bool launch_failed=WIFSIGNALED(status)||
					(WIFEXITED(status)&&WEXITSTATUS(status)!=0);
				shell_app_scope_remove(&shell_main,child);
				desktop_shell_taskbar_launch_reap(&shell_main.taskbar_launches,child);
				if(child==shell_main.launch_pid&&shell_main.launch_waiting){
					if(!shell_main.launch_application[0]||launch_failed)
						shell_abort_launch(&shell_main,launch_failed?
							"failed before first frame":"exited before first frame");
					else shell_main.launch_pid=0;
				}
				if(child==shell_main.kiosk_pid)shell_kiosk_ended(&shell_main,ms,"ended");
				else if(child==shell_main.kiosk_child)shell_main.kiosk_child=0;
				if(WIFSIGNALED(status))
					fprintf(stderr,"desktop-shell: pid %d killed by signal %d\n",(int)child,WTERMSIG(status));
				else if(WIFEXITED(status)&&WEXITSTATUS(status))
					fprintf(stderr,"desktop-shell: pid %d exited with status %d\n",(int)child,WEXITSTATUS(status));
			}
		}
		shell_app_scopes_retry(&shell_main,false);
		shell_watch_touchpad_wm(&shell_main,shell_now_ms());
		shell_touchpad_retry_ungrab(&shell_main);
		shell_touchpad_retry(&shell_main,shell_now_ms());
		if(shell_main.locked){
			if(shell_lock_consume_unlock(&shell_main.lock)){
				if(shell_ambient_stop(&shell_main)<0||shell_hide_lock(&shell_main)<0){
					shell_main.lock.unlocked_pending=true;
					continue;
				}
				shell_main.last_input_ms=ms;
				if(shell_main.radio_ui_due){
					shell_main.radio_ui_due=false;
					shell_radio_refresh_ui(&shell_main);
				}
				continue;
			}
			if(shell_wait(&shell_main,0)<0){
				fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
				break;
			}
			result=0;
			continue;
		}
		if(shell_main.radio_ui_due){
			shell_main.radio_ui_due=false;
			shell_radio_refresh_ui(&shell_main);
		}
		if(shell_main.relaunch_pid)shell_raise_relaunched(&shell_main);
		shell_poll_wallpaper_power(&shell_main,ms);
		if(shell_main.fold_dirty)shell_check_fold(&shell_main);
		if(!shell_main.session_menu_prewarmed&&!shell_main.session_menu.window&&
			shell_main.session_menu_prewarm_at&&ms>=shell_main.session_menu_prewarm_at){
			shell_main.session_menu_prewarmed=true;
			(void)shell_ensure_session_menu(&shell_main);
		}
		if(shell_main.ui_mode==SHELL_MODE_MOBILE&&!shell_main.shade_prewarmed&&
			!shell_main.shade_window&&shell_main.session_menu_prewarm_at&&
			ms>=shell_main.session_menu_prewarm_at+400U){
			shell_main.shade_prewarmed=true;
			(void)shell_create_shade_window(&shell_main);
			if(shell_main.window&&shell_main.wallpaper_object){
				static const uint8_t scrim_steps[]={32U,64U,96U,LV_OPA_50};
				const lv_image_dsc_t*wp=(const lv_image_dsc_t*)
					lv_image_get_src(shell_main.wallpaper_object);
				uint32_t black=lv_color_to_u32(lv_color_black());
				void*disp=aux_lv_window_display(shell_main.window);
				if(wp&&wp->data)for(size_t i=0;i<ARRAY_SIZE(scrim_steps);i++)
					aux_lv_gfx2d_prewarm_tint(disp,wp->data,black,scrim_steps[i]);
			}
		}
		shell_update_fps_overlay(&shell_main,ms);
		shell_publish_workarea(&shell_main,false);
		shell_publish_rotation_lock(&shell_main);
		shell_update_dock_occlusion(&shell_main,ms);
		shell_poll_launcher_requests(&shell_main,ms);
		shell_apply_pending_launcher(&shell_main);
		shell_apply_pending_theme_cycle(&shell_main);
		shell_update_ime(&shell_main,ms);
		if(shell_main.prefs_due||shell_wm_due(
			&shell_main,SHELL_WM_WATCH_PREFS,ms,
			&shell_main.prefs_poll_after_ms,SHELL_WM_SUBSCRIBE_RETRY_MS
		)||(shell_main.prefs_backoff.delay_ms&&desktop_shell_backoff_due(&shell_main.prefs_backoff,ms)))
			shell_update_prefs(&shell_main);
		shell_wallpaper_watch(&shell_main,ms);
		if(shell_main.wallpaper_due){
			shell_main.wallpaper_due=false;
			(void)shell_refresh_wallpaper(&shell_main);
		}
		battery_changed=shell_read_battery(&shell_main);
		(void)shell_refresh_live_wallpaper(&shell_main,ms);
		shell_finish_ttf_apply(&shell_main);
		shell_check_idle_lock(&shell_main,ms);
		if(shell_main.locked){
			result=0;
			continue;
		}
		/* The service says when its list changes; the wait above heard it. */
		if(shell_poll_notifications(&shell_main)&&shell_main.ui_mode==SHELL_MODE_MOBILE){
			if(shell_main.watch_mode)shell_refresh_mobile_workspace(&shell_main);
			shell_refresh_status_bar(&shell_main);
			if(shell_main.shade_open)shell_refresh_shade(&shell_main);
			(void)shell_present_blit(shell_main.window);
		}
		clock_changed=ms>=clock_due;
		if(clock_changed)clock_due=shell_clock_deadline(ms);
		tasks_changed=shell_wm_due(
			&shell_main,SHELL_WM_WATCH_TASKS,ms,&shell_main.tasks_poll_after_ms,0
		);
		shell_poll_kiosk(&shell_main,ms,tasks_changed||!shell_main.wm_watching);
		size_t launches=shell_main.taskbar_launches.count;
		desktop_shell_taskbar_launch_reconcile(&shell_main.taskbar_launches,NULL,0,ms);
		if(shell_main.ui_mode==SHELL_MODE_DESKTOP&&launches!=shell_main.taskbar_launches.count)
			shell_chrome_dirty=true;
		if(shell_main.ui_mode==SHELL_MODE_MOBILE){
			if(shell_main.recents_cleanup_due_ms&&ms>=shell_main.recents_cleanup_due_ms)
				shell_flush_recents_cleanup(&shell_main);
			if(shell_main.mobile_app_bars_due_ms&&ms>=shell_main.mobile_app_bars_due_ms){
				shell_main.mobile_app_bars_due_ms=0;
				if(shell_main.mobile_view==SHELL_MOBILE_APP&&!shell_main.launch_waiting){
					shell_refresh_mobile_nav(&shell_main);
					shell_refresh_status_bar(&shell_main);
					(void)shell_present_blit(shell_main.window);
				}
			}
			bool chrome_expired=shell_main.gesture_chrome_revealed&&
				shell_main.gesture_chrome_revealed_until_ms&&
				ms>=shell_main.gesture_chrome_revealed_until_ms;
			if(chrome_expired)shell_refresh_gesture_chrome(&shell_main);
			bool changed=(clock_changed&&shell_update_clock(&shell_main))||
				chrome_expired;
			if(shell_main.launch_waiting&&tasks_changed){
				(void)shell_refresh_tasks(&shell_main);
			}else if(desktop_shell_mobile_launch_refresh_needed(
				shell_main.mobile_view==SHELL_MOBILE_HOME,
				tasks_changed,shell_main.launch_waiting
			)&&shell_main.mobile_view==SHELL_MOBILE_HOME&&!shell_main.shade_open&&
				shell_refresh_tasks(&shell_main))
				changed=true;
			bool app_gone=false;
			if (shell_main.mobile_view == SHELL_MOBILE_APP && tasks_changed &&
			    !shell_main.launch_waiting &&
			    !shell_main.mobile_app_recovery_pending)
				app_gone=shell_mobile_app_gone(&shell_main);
			if(shell_main.mobile_view==SHELL_MOBILE_APP&&
				desktop_shell_mobile_navigation_app_gone(
					true,shell_main.shade_open,app_gone,
					&shell_main.mobile_app_recovery_pending
				)){
				shell_main.mobile_app_recovery_pending=true;
				shell_nav_back(NULL);
				shell_main.mobile_app_recovery_pending=false;
				/* It went before the home screen came: nothing else tells the bars. */
				(void)shell_refresh_tasks(&shell_main);
				changed=false;
			}else (void)shell_mobile_apply_task_change(
				&shell_main,tasks_changed,&changed,
				shell_refresh_tasks,shell_refresh_mobile_workspace
			);
			if(desktop_shell_launch_wait_expired(
				ms,shell_main.launch_started_ms,shell_main.launch_waiting
			)){
				bool window_present=false;
				if(shell_main.launch_waiting){
					(void)shell_refresh_tasks(&shell_main);
					window_present=!shell_main.launch_waiting;
				}
				if(desktop_shell_launch_timeout_should_abort(
					shell_main.launch_waiting,window_present
				)){
					shell_abort_launch(&shell_main,"timed out before first frame");
					changed=true;
				}else if(window_present)changed=true;
			}
			if(battery_changed){
				shell_refresh_status_bar(&shell_main);
				changed=true;
			}
			if (changed || shell_main.mobile_present_deferred) {
				if (shell_main.wm_transition_quiet_until_ms &&
				    ms < shell_main.wm_transition_quiet_until_ms) {
					shell_main.mobile_present_deferred = true;
				} else {
					shell_main.mobile_present_deferred = false;
					(void)shell_present_blit(shell_main.window);
				}
			}
			if(shell_main.accessibility_dirty&&ms>=shell_main.accessibility_due_ms){
				if(shell_motion_busy(&shell_main))
					shell_main.accessibility_due_ms=ms+180U;
				else (void)shell_publish_accessibility(&shell_main);
			}
		}else{
			if(tasks_changed)(void)shell_refresh_tasks(&shell_main);
			if(clock_changed||battery_changed)shell_refresh_clock_text();
			if(shell_chrome_dirty)(void)shell_present_desktop_chrome(false);
			else if(strcmp(shell_clock_shown,shell_clock_text)!=0)
				(void)shell_present_desktop_clock(&shell_main);
		}
		if(shell_closed_shade_due(&shell_main,shell_now_ms())&&shell_closed_shade_take(
			&shell_main,shell_wallpaper_display_on_bus(gui_bus(),shell_main.output)
		))shell_paint_closed_shade(&shell_main);
		if(shell_wait(&shell_main,clock_due)<0){
			fprintf(stderr,"desktop-shell: %s\n",strerror(errno));
			break;
		}
		result=0;
	}
close_shell:
	shell_app_scopes_remove_all(&shell_main);
	(void)shell_ambient_stop(&shell_main);
	free(shell_main.wait_fds);
	if(shell_main.battery_watch>=0)(void)ipcbus_close(shell_main.battery_watch);
	if(shell_main.output_caps_watch>=0)(void)ipcbus_close(shell_main.output_caps_watch);
	if(shell_main.relaunch_watch>=0)(void)ipcbus_close(shell_main.relaunch_watch);
	shell_close_inputs(&shell_main);
	shell_radio_close(&shell_main);
	if(shell_main.wm_watching)(void)ipcbus_close(shell_main.wm_watch);
	if(shell_main.touchpad_wm_watching)
		(void)ipcbus_close(shell_main.touchpad_wm_watch);
	if(shell_main.prefs_watch>=0)(void)ipcbus_close(shell_main.prefs_watch);
	if(shell_main.wallpaper_state_watch>=0)(void)ipcbus_close(shell_main.wallpaper_state_watch);
	if(shell_main.wallpaper_events_watch>=0)(void)ipcbus_close(shell_main.wallpaper_events_watch);
	if(shell_main.notification_watch>=0)(void)ipcbus_close(shell_main.notification_watch);
	shell_ime_close(&shell_main.ime);
	shell_lock_close(&shell_main.lock);
	shell_session_menu_close(&shell_main.session_menu);
	shell_destroy_desktop_launcher(&shell_main);
	shell_destroy_shade_window(&shell_main);
	gui_motion_adapter_destroy(shell_main.motion);
	shell_destroy_fps_overlay(&shell_main);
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

/* Pulls the shade a short way, fast, with events that carry no time; the lift comes late_ms later. */
int desktop_shell_shade_flick_selftest(unsigned late_ms){
	static const int32_t path[]={12,28,44,60};
	shell_state*state=calloc(1,sizeof(*state));
	struct window_event event={0};
	int flick;
	if(!state)return INT_MIN;
	for(size_t index=0;index<ARRAY_SIZE(path);index++){
		event.type=index?WINDOW_EVENT_TOUCH_MOTION:WINDOW_EVENT_TOUCH_DOWN;
		event.input.local_y=event.input.global_y=path[index];
		shell_track_finger(state,&event);
		usleep(10000);
	}
	usleep(late_ms*1000U);
	event.type=WINDOW_EVENT_TOUCH_UP;
	shell_track_finger(state,&event);
	flick=shell_shade_flick(state,path[ARRAY_SIZE(path)-1]-path[ARRAY_SIZE(path)-2]);
	free(state);
	return flick;
}

/* Bits of what went wrong when the content of a closed, open and watch shade changes. */
unsigned desktop_shell_closed_shade_selftest(void){
	shell_state*state=calloc(1,sizeof(*state));
	unsigned failed=0;
	if(!state)return UINT_MAX;
	state->once=true;
	state->ui_mode=SHELL_MODE_MOBILE;
	/* Only looked at for being there. */
	state->shade_window=(aux_lv_window*)state;
	state->shade_panel=(lv_obj_t*)state;
	state->shade_panel_signature=shell_shade_state_signature(state);
	state->shade_panel_signature_valid=true;
	if(shell_closed_shade_due(state,1000)||state->shade_stale_due_ms)failed|=1U;
	state->prefs.rotation_locked=true;
	if(shell_closed_shade_due(state,1000)||
		shell_closed_shade_due(state,999U+SHELL_SHADE_SETTLE_MS))failed|=2U;
	if(state->shade_stale_due_ms!=1000U+SHELL_SHADE_SETTLE_MS)failed|=2U;
	/* Another change starts the wait again. */
	state->wifi_present=state->wifi_enabled=true;
	if(shell_closed_shade_due(state,1000U+SHELL_SHADE_SETTLE_MS))failed|=4U;
	if(!shell_closed_shade_due(state,1000U+2U*SHELL_SHADE_SETTLE_MS))failed|=8U;
	/* Dark, it waits without a timer, whatever else wakes the shell. */
	if(shell_closed_shade_take(state,false)||shell_closed_shade_wake(state)||
		!shell_closed_shade_due(state,3000)||shell_closed_shade_take(state,false)||
		shell_closed_shade_wake(state))failed|=32U;
	if(!shell_closed_shade_due(state,4000)||!shell_closed_shade_take(state,true))failed|=32U;
	/* What was drawn does not match, as when it changed on the way or failed: no second try. */
	if(shell_closed_shade_due(state,4000)||shell_closed_shade_wake(state)||
		shell_closed_shade_due(state,4000U+2U*SHELL_SHADE_SETTLE_MS)||shell_closed_shade_wake(state))failed|=64U;
	/* The next change is. */
	state->bluetooth_present=state->bluetooth_enabled=true;
	if(shell_closed_shade_due(state,6000)||shell_closed_shade_wake(state)!=6000U+SHELL_SHADE_SETTLE_MS||
		!shell_closed_shade_due(state,6000U+SHELL_SHADE_SETTLE_MS))failed|=64U;
	/* Built, but the window did not take it: the pull must not find it current. */
	if(!shell_closed_shade_take(state,true))failed|=128U;
	state->shade_panel_signature=shell_shade_state_signature(state);
	state->shade_panel_signature_valid=true;
	shell_closed_shade_drawn(state,false);
	if(state->shade_panel_signature_valid||shell_closed_shade_due(state,7000)||
		shell_closed_shade_due(state,7000U+2U*SHELL_SHADE_SETTLE_MS)||shell_closed_shade_wake(state))failed|=128U;
	/* So with the first drawing, which no wait came before. */
	state->shade_stale_drawn=false;
	state->shade_panel_signature_valid=true;
	shell_closed_shade_drawn(state,false);
	if(shell_closed_shade_due(state,8000)||shell_closed_shade_wake(state))failed|=128U;
	state->shade_panel_signature_valid=true;
	shell_closed_shade_drawn(state,true);
	if(!state->shade_panel_signature_valid||shell_closed_shade_due(state,8000)||
		shell_closed_shade_wake(state))failed|=128U;
	/* An open shade draws itself. */
	state->shade_open=true;
	if(shell_closed_shade_due(state,9000)||state->shade_stale_due_ms)failed|=16U;
	state->shade_open=false;
	state->watch_mode=true;
	if(shell_closed_shade_due(state,9000)||state->shade_stale_due_ms)failed|=16U;
	free(state);
	return failed;
}

unsigned desktop_shell_radio_policy_selftest(void){
	shell_state state={0};
	unsigned failures=0;
	int untrusted=shell_radio_wifi_rank(true,false,true,false);
	int authorized=shell_radio_wifi_rank(true,true,false,false);
	int connected=shell_radio_wifi_rank(true,true,true,false);
	if(shell_radio_wifi_rank(false,true,true,false)!=0||
		!shell_radio_wifi_candidate_preferred(untrusted,authorized)||
		!shell_radio_wifi_candidate_preferred(authorized,connected))failures++;
	state.wifi_present=true;
	state.wifi_enabled=true;
	state.wifi_connected=false;
	if(shell_status_wifi_visible(&state))failures++;
	state.wifi_connected=true;
	if(!shell_status_wifi_visible(&state))failures++;
	return failures;
}

typedef struct shell_touchpad_test_transport{
	unsigned route_count;
	const char*route_path[8];
	bool route_grabbed[8];
	unsigned input_count;
	const char*input_path[8];
	uint16_t input_type[8];
	uint16_t input_code[8];
	int32_t input_value[8];
	bool fail_ungrab;
	unsigned send_attempts;
	unsigned send_failures;
	unsigned fail_send_number;
	unsigned fail_send_remaining;
}shell_touchpad_test_transport;

static int shell_touchpad_test_send_input(
	const char*path,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,void*opaque
){
	shell_touchpad_test_transport*transport=opaque;
	unsigned attempt;
	(void)window_id,(void)source_kind,(void)source_bustype;
	(void)source_vendor,(void)source_product,(void)source_version;
	if(!transport)return -1;
	attempt=++transport->send_attempts;
	if(attempt>=transport->fail_send_number&&transport->fail_send_remaining){
		transport->fail_send_remaining--;
		transport->send_failures++;
		return -1;
	}
	if(!transport||transport->input_count>=ARRAY_SIZE(transport->input_path))return -1;
	transport->input_path[transport->input_count]=path;
	transport->input_type[transport->input_count]=input_type;
	transport->input_code[transport->input_count]=input_code;
	transport->input_value[transport->input_count++]=input_value;
	return 0;
}

static int shell_touchpad_test_route(
	const char*path,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed,void*opaque
){
	shell_touchpad_test_transport*transport=opaque;
	(void)source_bustype,(void)source_vendor,(void)source_product;
	(void)source_version;
	if(!transport||transport->route_count>=ARRAY_SIZE(transport->route_path))return -1;
	transport->route_path[transport->route_count]=path;
	transport->route_grabbed[transport->route_count++]=grabbed;
	if(!grabbed&&transport->fail_ungrab){
		transport->fail_ungrab=false;
		return -1;
	}
	return 0;
}

static void shell_touchpad_test_state_reset(
	shell_state*state,const char*own_wm,const char*target_wm,aux_lv_evdev*input
){
	memzero(state,sizeof(*state));
	state->wm_path=own_wm;
	state->touchpad_wm_path=target_wm;
	state->touchpad_wm_up=true;
	state->inputs=input;
	state->input_count=1;
}

#ifdef CONFIG_FULL_SELFTEST
/* A manager that fails so many calls, though it may do what they ask, and what it was last asked for. */
static struct shell_lock_test_manager{
	unsigned failing,calls;
	int error;
	bool late,locked,knows,asked;
}shell_lock_test_manager;

static int shell_lock_test_surface(bool locked){
	struct shell_lock_test_manager*manager=&shell_lock_test_manager;
	bool failing=manager->failing>0;
	manager->calls++;
	manager->asked=locked;
	if(failing)manager->failing--;
	if(failing&&!manager->late){errno=manager->error;return -1;}
	if(!locked&&(!manager->locked||!manager->knows)){errno=EINVAL;return -1;}
	manager->locked=manager->knows=locked;
	shell_lock_pending_test=false;
	if(failing){errno=manager->error;return -1;}
	return 0;
}

static void shell_lock_test_reset(shell_state*state,struct shell_lock_test_manager manager){
	memzero(state,sizeof(*state));
	state->last_input_ms=1;
	state->prefs.lock_enabled=true,state->prefs.idle_lock_sec=1;
	shell_lock_test_manager=manager;
	shell_lock_pending_test=false;
	shell_check_idle_lock(state,2002);
}

/* The next time it is due, and not before. */
static void shell_lock_test_retry(shell_state*state){
	unsigned calls=shell_lock_test_manager.calls;
	uint64_t due=state->lock_backoff.after_ms;
	if(due)shell_retry_lock(state,due-1U);
	if(shell_lock_test_manager.calls==calls)shell_retry_lock(state,due);
}

static unsigned shell_lock_selftest(shell_state*state){
	struct shell_lock_test_manager*manager=&shell_lock_test_manager;
	unsigned failures=0;
	bool ok;
	shell_idle_lock_test=true;
	shell_lock_surface_test=shell_lock_test_surface;
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=2,.error=EIO});
	ok=state->locked&&state->lock_due&&!manager->locked;
	/* A longer timeout set meanwhile does not call the lock off. */
	state->prefs.idle_lock_sec=600;
	shell_lock_test_retry(state);
	ok=ok&&state->locked&&state->lock_due&&manager->calls==2;
	shell_lock_test_retry(state);
	ok=ok&&state->locked&&!state->lock_due&&manager->locked&&manager->calls==3;
	shell_retry_lock(state,UINT64_MAX);
	ok=ok&&manager->calls==3&&shell_hide_lock(state)==0&&!state->locked&&!manager->locked&&!state->lock_due;
	/* Locked for certain, it is unlocked only once the manager says so. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){0});
	manager->failing=1,manager->error=EIO;
	ok=ok&&state->locked&&!state->lock_due&&shell_hide_lock(state)<0&&state->locked&&manager->locked;
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_FAILURE;

	/* Only over an output not locked does the lock screen hold the keys by itself. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=2,.error=EIO});
	ok=state->locked&&state->lock_held;
	state->lock_held=false;
	shell_lock_test_retry(state);
	ok=ok&&state->lock_due&&state->lock_held;
	shell_lock_test_retry(state);
	ok=ok&&!state->lock_due&&!state->lock_held&&shell_hide_lock(state)==0;
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=2,.error=EIO});
	ok=ok&&state->lock_held&&shell_hide_lock(state)==0&&!state->lock_held;
	shell_lock_test_reset(state,(struct shell_lock_test_manager){0});
	ok=ok&&state->locked&&!state->lock_held&&shell_hide_lock(state)==0;
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_KEYS;

	/* Neither the lock nor its end is answered in time, and both happen. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=2,.error=ETIMEDOUT,.late=true});
	ok=state->locked&&state->lock_due&&manager->locked;
	ok=ok&&shell_hide_lock(state)==0&&!state->locked&&state->lock_due&&!manager->locked;
	shell_lock_test_retry(state);
	ok=ok&&!state->locked&&!state->lock_due&&!manager->locked&&!manager->asked;
	/* The lock happens only after the user is back in. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=2,.error=ETIMEDOUT});
	ok=ok&&shell_hide_lock(state)==0&&!state->locked&&state->lock_due;
	manager->locked=manager->knows=true;
	shell_lock_test_retry(state);
	ok=ok&&!state->locked&&!state->lock_due&&!manager->locked;
	/* It happened, and the manager was replaced: the new one knows of no lock screen. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=1,.error=ETIMEDOUT,.late=true});
	manager->knows=false,shell_lock_pending_test=true;
	ok=ok&&manager->locked&&shell_hide_lock(state)==0&&!state->locked&&!state->lock_due&&!manager->locked;
	/* It never happened: there is nothing to end. */
	shell_lock_test_reset(state,(struct shell_lock_test_manager){.failing=1,.error=EIO});
	ok=ok&&shell_hide_lock(state)==0&&!state->locked&&!state->lock_due;
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_LATE;
	shell_lock_surface_test=NULL;
	shell_idle_lock_test=false;
	return failures;
}

/* Ctrl+Alt+Q and the menu key as an input device read by the shell itself brings them. */
static bool shell_restricted_test_keys(shell_state*state){
	static const uint16_t codes[]={KEY_LEFTCTRL,KEY_LEFTALT,KEY_Q,KEY_MENU};
	bool untouched;
	state->running=true,state->ui_mode=SHELL_MODE_DESKTOP;
	shell_stopping=0,shell_launcher_want=shell_launcher_want_valid=false;
	for(size_t index=0;index<sizeof(codes)/sizeof(codes[0]);index++)(void)shell_evdev_key(state,codes[index],1);
	untouched=state->running&&!shell_stopping&&!shell_launcher_want_valid;
	shell_stopping=0,shell_launcher_want=shell_launcher_want_valid=false;
	return untouched;
}

/* The first command tells whether the gate is there; the others would do more than a test may. */
static bool shell_restricted_test_commands(shell_state*state){
	static const desktop_shell_production_accessibility_command_kind kinds[]={
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER,
		DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_SHADE,
		DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION,
		DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU,
	};
	bool refused=true;
	shell_launcher_want=shell_launcher_want_valid=false;
	for(size_t index=0;refused&&index<sizeof(kinds)/sizeof(kinds[0]);index++){
		const desktop_shell_production_accessibility_command command={.kind=kinds[index]};
		errno=0;
		refused=shell_execute_accessibility_command(state,&command)<0&&errno==EPERM&&
			!shell_launcher_want_valid&&!state->shade_open;
	}
	shell_launcher_want=shell_launcher_want_valid=false;
	return refused;
}

static bool shell_kiosk_test_given_up(const shell_state*state,uint64_t now){
	return !state->kiosk_started&&state->kiosk_pending&&!state->kiosk_window_id&&
		!state->kiosk_window_due_ms&&state->kiosk_backoff.after_ms>now;
}

static gui_wm_kiosk_status shell_test_kiosk;
static bool shell_test_arm_fails;

static int shell_test_kiosk_status(gui_wm_kiosk_status*status){
	*status=shell_test_kiosk;
	return 0;
}

static int shell_test_kiosk_arm(void){
	if(shell_test_arm_fails){errno=EIO;return -1;}
	shell_test_kiosk=(gui_wm_kiosk_status){.active=true};
	return 0;
}

/* The manager shows one window, 2 born as 4, of process 1. */
static bool shell_kiosk_test_lost(shell_state*state){
	static const char path[]="/desktop/test/kiosk";
	const uint64_t late=1000U+SHELL_KIOSK_WINDOW_MS;
	const ipcbus_message restarted={.type=IPCBUS_MSG_UP};
	ipcbus_writer writer;
	int bus,scene;
	bool good=false;
	if((bus=ipcbus_create())<0)return false;
	shell_mobile_test_scene(&writer);
	scene=ipcbus_create_property_writer(bus,path,"Scene",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(scene<0)goto out;
	/* The session started it, so there is no child, and it went before it had a window. */
	memzero(state,sizeof(*state));
	state->wm_path=path;
	state->wm_attached=state->kiosk_started=state->kiosk_pending=true;
	strcpy(state->kiosk_program,"/bin/no-such-program");
	strcpy(state->kiosk_application,"no.such.program");
	shell_poll_kiosk(state,1000U,true);
	shell_poll_kiosk(state,late-1U,true);
	if(!state->kiosk_started)goto out;
	shell_poll_kiosk(state,late,true);
	if(!shell_kiosk_test_given_up(state,late))goto out;
	/* A child is waited for: its end is told. */
	state->kiosk_started=true,state->kiosk_backoff.after_ms=0;
	state->kiosk_pid=state->kiosk_child=42;
	shell_poll_kiosk(state,late,true);
	shell_poll_kiosk(state,late*2U,true);
	if(!state->kiosk_started)goto out;
	/* Its window stays its own only as long as it is the same one. */
	state->kiosk_window_id=2,state->kiosk_window_birth=4,state->kiosk_pending=false;
	shell_poll_kiosk(state,late,true);
	if(!state->kiosk_started||state->kiosk_window_id!=2||state->kiosk_pid!=1)goto out;
	state->kiosk_window_birth=3;
	shell_poll_kiosk(state,late,true);
	if(!shell_kiosk_test_given_up(state,late))goto out;
	/* It went while the manager was replaced. */
	state->kiosk_started=true,state->kiosk_pending=false,state->kiosk_backoff.after_ms=0;
	state->kiosk_window_id=7,state->kiosk_window_birth=9,state->kiosk_pid=42;
	shell_wm_changed(bus,0,&restarted,state);
	state->wm_attached=true;
	shell_poll_kiosk(state,1000U,true);
	if(!state->kiosk_started||state->kiosk_window_id)goto out;
	shell_poll_kiosk(state,late,true);
	if(!shell_kiosk_test_given_up(state,late))goto out;
	/* A shell started again takes up the window the manager names, not another one under its id. */
	shell_kiosk_status_test=shell_test_kiosk_status;
	shell_kiosk_arm_test=shell_test_kiosk_arm;
	shell_test_arm_fails=false;
	for(uint64_t birth=3;birth<=4;birth++){
		memzero(state,sizeof(*state));
		state->wm_path=path;
		state->wm_attached=state->kiosk_pending=true;
		strcpy(state->kiosk_program,"/bin/no-such-program");
		shell_test_kiosk=(gui_wm_kiosk_status){.active=true,.window_id=2,.window_birth=birth};
		shell_poll_kiosk(state,1000U,true);
		if(birth==3?!shell_kiosk_test_given_up(state,1000U):
			!state->kiosk_started||state->kiosk_window_id!=2||state->kiosk_pid!=1)goto out;
	}
	good=true;
out:
	shell_kiosk_status_test=NULL;
	shell_kiosk_arm_test=NULL;
	(void)ipcbus_destroy(bus);
	return good;
}

/* What is polled after the manager said or did something: how often the program was started. */
static unsigned shell_kiosk_test_poll(shell_state*state,bool windows_changed){
	unsigned launches=shell_kiosk_launches;
	state->kiosk_backoff.after_ms=0;
	shell_poll_kiosk(state,1000,windows_changed);
	return shell_kiosk_launches-launches;
}

/* A kiosk which somebody left stays left, and one a new manager does not know of is covered first. */
static bool shell_kiosk_test_left(shell_state*state){
	const ipcbus_message restarted={.type=IPCBUS_MSG_UP};
	int bus=ipcbus_create();
	bool good;
	if(bus<0)return false;
	memzero(state,sizeof(*state));
	state->wm_path="/desktop/test/no-manager";
	state->wm_attached=state->kiosk_pending=true;
	strcpy(state->kiosk_program,"/bin/no-such-program");
	shell_test_kiosk=(gui_wm_kiosk_status){0};
	shell_test_arm_fails=false;
	shell_kiosk_status_test=shell_test_kiosk_status;
	shell_kiosk_arm_test=shell_test_kiosk_arm;
	good=shell_kiosk_test_poll(state,true)==1;
	shell_test_kiosk=(gui_wm_kiosk_status){0};
	good=good&&!shell_kiosk_test_poll(state,true)&&!shell_kiosk_test_poll(state,false);
	shell_test_kiosk=(gui_wm_kiosk_status){.active=true};
	good=good&&shell_kiosk_test_poll(state,true)==1;
	shell_wm_changed(bus,0,&restarted,state);
	state->wm_attached=true;
	shell_test_kiosk=(gui_wm_kiosk_status){0};
	good=good&&shell_kiosk_test_poll(state,true)==1&&shell_test_kiosk.active;
	/* Messages were lost: a new manager may be among them. */
	const ipcbus_message lost={.type=IPCBUS_MSG_LOST};
	shell_wm_changed(bus,0,&lost,state);
	state->wm_attached=true;
	shell_test_kiosk=(gui_wm_kiosk_status){0};
	good=good&&shell_kiosk_test_poll(state,true)==1&&shell_test_kiosk.active;
	shell_wm_changed(bus,0,&restarted,state);
	state->wm_attached=true;
	shell_test_kiosk=(gui_wm_kiosk_status){0};
	shell_test_arm_fails=true;
	good=good&&!shell_kiosk_test_poll(state,true);
	shell_kiosk_status_test=NULL;
	shell_kiosk_arm_test=NULL;
	(void)ipcbus_destroy(bus);
	return good;
}

/* A kiosk's shell only reports: a press does nothing to the desktop below. */
static bool shell_kiosk_test_press(shell_state*state){
	const struct window_event press={.type=WINDOW_EVENT_POINTER_BUTTON,.input={.input_value=1}};
	memzero(state,sizeof(*state));
	state->wm_path="/desktop/test/no-manager";
	state->launcher_open=true;
	strcpy(state->kiosk_program,"/bin/no-such-program");
	shell_launcher_want=shell_launcher_want_valid=false;
	shell_observe_window_event(state,state->window,&press);
	return !shell_launcher_want_valid;
}

static unsigned shell_restricted_selftest(shell_state*state){
	const desktop_shell_production_accessibility_command command={
		.kind=DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER,
	};
	unsigned failures=0;
	bool ok;
	memzero(state,sizeof(*state));
	ok=!shell_restricted_test_keys(state);
	memzero(state,sizeof(*state));
	state->locked=true;
	ok=ok&&shell_restricted_test_keys(state);
	memzero(state,sizeof(*state));
	strcpy(state->kiosk_program,"/bin/no-such-program");
	ok=ok&&shell_restricted_test_keys(state);
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_RESTRICTED;

	memzero(state,sizeof(*state));
	ok=!shell_restricted_test_commands(state);
	state->locked=true;
	ok=ok&&shell_restricted_test_commands(state);
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_COMMANDS;

	/* Without a manager nothing is started, and nothing of the desktop opens either. */
	memzero(state,sizeof(*state));
	strcpy(state->kiosk_program,"/bin/no-such-program");
	state->kiosk_pending=true;
	shell_poll_kiosk(state,1000,true);
	ok=!state->kiosk_started&&!state->kiosk_backoff.after_ms;
	ok=ok&&shell_execute_accessibility_command(state,&command)<0&&!shell_launcher_want_valid;
	ok=ok&&shell_show_session_menu(state)<0;
	shell_set_launcher_open(state,true);
	ok=ok&&!state->launcher_open;
	/* One that ends is started again later, and the desktop stays covered. */
	state->kiosk_started=true,state->kiosk_pid=42;
	shell_kiosk_ended(state,1000,"ended");
	ok=ok&&shell_kiosk_set(state)&&state->kiosk_pending&&!state->kiosk_started&&!state->kiosk_pid&&
		state->kiosk_backoff.after_ms>1000;
	/* With a manager which cannot cover the screen the program is not started. */
	unsigned launches=shell_kiosk_launches;
	state->wm_attached=true,state->wm_path="/desktop/test/no-manager";
	state->kiosk_backoff.after_ms=0;
	shell_poll_kiosk(state,1000,true);
	ok=ok&&shell_kiosk_launches==launches&&!state->kiosk_started&&state->kiosk_backoff.after_ms>1000;
	ok=ok&&shell_kiosk_test_press(state);
	ok=shell_kiosk_test_left(state)&&ok;
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK;
	if(!shell_kiosk_test_lost(state))failures|=DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK_LOST;
	return failures;
}
#endif

unsigned desktop_shell_touchpad_production_selftest(void){
	static const char*const own_wm="/desktop/wm/0";
	static const char*const target_wm="/desktop/wm/1";
	static shell_touchpad_test_transport transport;
	static shell_state state;
	aux_lv_evdev input={
		.fd=3,.is_touchscreen=true,
		.device_id={.bustype=BUS_VIRTUAL,.vendor=0x4155,.product=0x5443,.version=1},
	};
	ipcbus_message message={0};
	bool ok=true;
	bool send_retry_ok=true;
	unsigned failures=0;

	transport=(shell_touchpad_test_transport){0};
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true;
	transport.fail_ungrab=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	gui_wm_client_test_set_touchpad_hooks(
		shell_touchpad_test_send_input,shell_touchpad_test_route,&transport
	);

	message.type=IPCBUS_MSG_HANGUP;
	shell_touchpad_wm_changed(0,0,&message,&state);
	if(!state.touchpad_kernel_grabbed||!state.touchpad_ungrab_pending||
		transport.route_count!=1)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_UNGRAB_RETRY;
	ok&=!state.touchpad_wm_up&&state.touchpad_kernel_grabbed&&
		state.touchpad_ungrab_pending&&
		!desktop_shell_touchpad_enabled(&state.touchpad)&&
		state.touchpad_wm_path==target_wm&&transport.route_count==1&&
		transport.route_path[0]==own_wm&&!transport.route_grabbed[0]&&
		transport.input_count==2&&transport.input_path[0]==target_wm&&
		transport.input_type[0]==EV_KEY&&transport.input_code[0]==BTN_LEFT&&
		transport.input_value[0]==0;

	/* The shell's own WM coming back must not revive a dead destination route. */
	message.type=IPCBUS_MSG_UP;
	shell_wm_changed(0,0,&message,&state);
	ok&=!state.touchpad_wm_up&&!state.touchpad_kernel_grabbed&&
		!state.touchpad_ungrab_pending&&transport.route_count==2&&
		!transport.route_grabbed[1];

	/* Only the destination WM's UP event may reacquire the route. */
	shell_touchpad_wm_changed(0,0,&message,&state);
	ok&=state.touchpad_wm_up&&state.touchpad_kernel_grabbed&&
		desktop_shell_touchpad_enabled(&state.touchpad)&&
		transport.route_count==3&&transport.route_path[2]==own_wm&&
		transport.route_grabbed[2];

	/* A restart of the shell's own WM is independent of the active target route. */
	message.type=IPCBUS_MSG_HANGUP;
	shell_wm_changed(0,0,&message,&state);
	ok&=state.touchpad_wm_up&&state.touchpad_kernel_grabbed&&
		transport.route_count==3;

	/* Escape is the production disable path and clears the selected destination. */
	message.type=IPCBUS_MSG_UP;
	if(shell_handle_key(&state,KEY_ESC,1)<0)ok=false;
	ok&=!state.touchpad_wm_path&&!state.touchpad_wm_up&&
		!state.touchpad_kernel_grabbed&&
		!desktop_shell_touchpad_enabled(&state.touchpad)&&transport.route_count==4&&
		!transport.route_grabbed[3];

	/* Lock entry releases a held pointer, while unlock reacquires only the target. */
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true,state.locked=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	transport=(shell_touchpad_test_transport){0};
	shell_touchpad_lock_changed(&state,true);
	ok&=!state.touchpad_kernel_grabbed&&
		!desktop_shell_touchpad_enabled(&state.touchpad)&&
		transport.route_count==1&&!transport.route_grabbed[0]&&
		transport.input_count==2&&transport.input_value[0]==0;
	state.locked=false;
	shell_touchpad_lock_changed(&state,false);
	ok&=state.touchpad_kernel_grabbed&&
		desktop_shell_touchpad_enabled(&state.touchpad)&&transport.route_count==2&&
		transport.route_grabbed[1];

	/* Unlock with a disconnected input must wait for reopen before grabbing. */
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	input.fd=-1;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	transport=(shell_touchpad_test_transport){0};
	shell_touchpad_lock_changed(&state,false);
	if(transport.route_count||state.touchpad_kernel_grabbed)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_DISCONNECTED_UNLOCK;
	ok&=transport.route_count==0&&
		!state.touchpad_kernel_grabbed&&desktop_shell_touchpad_enabled(&state.touchpad);

	/* A reopened input stays on the phone until the destination retry deadline. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_retry_after_ms=500;
	transport=(shell_touchpad_test_transport){0};
	if(shell_touchpad_after_input_reopen(&state,&input,499)!=0||
		state.touchpad_kernel_grabbed||transport.route_count)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_BACKOFF;
	if(shell_touchpad_after_input_reopen(&state,&input,500)!=1||
		!state.touchpad_kernel_grabbed||transport.route_count!=1||
		!transport.route_grabbed[0])
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_BACKOFF;

	/* A lock-time release retries while the lock is held, without reacquiring. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true,state.locked=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	transport=(shell_touchpad_test_transport){
		.fail_send_number=1,.fail_send_remaining=2,
	};
	shell_touchpad_lock_changed(&state,true);
	if(!state.touchpad_release_pending||state.touchpad_kernel_grabbed||
		transport.send_failures!=2)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_RETRY;
	transport.fail_send_remaining=0;
	shell_touchpad_retry(&state,500);
	if(state.touchpad_release_pending||state.touchpad.button_down||
		state.touchpad_kernel_grabbed||transport.input_count!=2)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_RETRY;

	/* A reopened input with a pending release stays open until delivery succeeds. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_release_pending=true;
	transport=(shell_touchpad_test_transport){
		.fail_send_number=1,.fail_send_remaining=2,
	};
	if(shell_touchpad_after_input_reopen(&state,&input,500)!=0||input.fd!=3||
		state.touchpad_kernel_grabbed||transport.route_count)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_RELEASE;

	/* A later stop that completes a deferred escape release must clear the route. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_release_pending=true,state.touchpad_release_clear_route=true;
	transport=(shell_touchpad_test_transport){0};
	shell_touchpad_stop(&state,NULL,true);
	if(state.touchpad_release_pending||state.touchpad_release_clear_route||
		state.touchpad_wm_path||state.touchpad_wm_up)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_CLEAR_ROUTE;

	/* A destination that keeps denying release input must stop retrying. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_release_pending=true;
	state.touchpad_release_retry_after_ms=100;
	state.touchpad_release_deadline_ms=500;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	transport=(shell_touchpad_test_transport){
		.fail_send_number=1,.fail_send_remaining=100,
	};
	shell_touchpad_retry_release_at(&state,100);
	if(!state.touchpad_release_pending||state.touchpad_release_attempts!=1)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF;
	shell_touchpad_retry_release_at(&state,150);
	if(transport.send_attempts!=2)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF;
	shell_touchpad_retry_release_at(&state,500);
	if(state.touchpad_release_pending||state.touchpad_wm_path||
		desktop_shell_touchpad_enabled(&state.touchpad)||
		transport.send_attempts!=2)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF;

	/* The live 50 ms poll must also stop retrying a denied destination. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_release_pending=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	transport=(shell_touchpad_test_transport){
		.fail_send_number=1,.fail_send_remaining=1000,
	};
	for(unsigned attempt=0;attempt<120&&state.touchpad_release_pending;attempt++){
		shell_touchpad_retry_release(&state);
		usleep(50000);
	}
	if(state.touchpad_release_pending||transport.send_attempts>30)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF;

	/* A transient destination failure must retry a stop release before route teardown. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	transport=(shell_touchpad_test_transport){
		.fail_send_number=1,.fail_send_remaining=2,
	};
	shell_touchpad_stop(&state,NULL,false);
	send_retry_ok&=transport.send_failures==2&&state.touchpad_release_pending&&
		state.touchpad_kernel_grabbed==false&&state.touchpad_wm_path==target_wm;
	transport.fail_send_remaining=0;
	shell_touchpad_retry_release(&state);
	send_retry_ok&=!state.touchpad_release_pending&&!state.touchpad_wm_path&&
		transport.input_count==2&&transport.input_type[0]==EV_KEY&&
		transport.input_value[0]==0&&transport.input_type[1]==EV_SYN;

	/* A failed frame sync follows a delivered release and needs the same retry. */
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	transport=(shell_touchpad_test_transport){
		.fail_send_number=2,.fail_send_remaining=2,
	};
	shell_touchpad_stop(&state,NULL,false);
	send_retry_ok&=transport.send_failures==2&&state.touchpad_release_pending&&
		!state.touchpad_kernel_grabbed&&state.touchpad_wm_path==target_wm;
	transport.fail_send_remaining=0;
	shell_touchpad_retry_release(&state);
	send_retry_ok&=!state.touchpad_release_pending&&!state.touchpad_wm_path&&
		transport.input_count==3&&transport.input_type[0]==EV_KEY&&
		transport.input_value[0]==0&&transport.input_type[1]==EV_KEY&&
		transport.input_type[2]==EV_SYN;
	if(!send_retry_ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_SEND_RETRY;

#ifdef CONFIG_FULL_SELFTEST
	/* Drive the real idle timeout path; the test seam supplies WM activity. */
	input.fd=3;
	shell_touchpad_test_state_reset(&state,own_wm,target_wm,&input);
	state.touchpad_kernel_grabbed=true,state.last_input_ms=1;
	state.prefs.lock_enabled=true,state.prefs.idle_lock_sec=1;
	(void)desktop_shell_touchpad_set_enabled(&state.touchpad,true);
	state.touchpad.button_down=true;
	transport=(shell_touchpad_test_transport){0};
	shell_idle_lock_test=true;
	shell_check_idle_lock(&state,2002);
	shell_idle_lock_test=false;
	if(!state.locked||state.touchpad_kernel_grabbed||
		transport.route_count!=1||transport.route_grabbed[0]||
		transport.input_count<2||transport.input_value[0]!=0)
		failures|=DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK;
	{
		shell_state*watch=calloc(1,sizeof(*watch));
		if(!watch)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK;
		else{
			watch->watch_mode=true;
			watch->width=1,watch->height=1;
			watch->last_input_ms=1;
			watch->watch_power.state=GUI_WATCH_POWER_NORMAL;
			shell_check_idle_lock(watch,1U+SHELL_WATCH_AMBIENT_IDLE_MS);
			if(watch->locked||watch->watch_power.state!=GUI_WATCH_POWER_AMBIENT)
				failures|=DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK;
			shell_check_idle_lock(watch,1U+SHELL_WATCH_LOW_IDLE_MS);
			if(watch->locked||watch->watch_power.state!=GUI_WATCH_POWER_LOW)
				failures|=DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK;
			watch->locked=true,watch->watch_power.state=GUI_WATCH_POWER_NORMAL;
			shell_check_idle_lock(watch,2);
			if(watch->watch_power.state!=GUI_WATCH_POWER_LOW)
				failures|=DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK;
			free(watch);
		}
	}
	failures|=shell_lock_selftest(&state);
	failures|=shell_restricted_selftest(&state);
#endif

	gui_wm_client_test_set_touchpad_hooks(NULL,NULL,NULL);
	if(!ok)failures|=DESKTOP_SHELL_TOUCHPAD_TEST_OTHER;
	return failures;
}
