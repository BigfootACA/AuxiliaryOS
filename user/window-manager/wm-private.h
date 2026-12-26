/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_WINDOW_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_WINDOW_MANAGER_PRIVATE_H

#define WM_NAVIGATION_EDGE_API 1

#include<gui/image.h>
#include<gui/image-client.h>
#include<gui/form-factor.h>
#include<gui/gesture.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/tablet-shell.h>
#include<gui/tv-shell.h>
#include<gui/watch-shell.h>
#include<gui/window-configuration.h>
#include<gui/wm-client.h>
#include<gui/wm-protocol.h>
#include<ipcbus.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<sys/window.h>
#include"kiosk-policy.h"

#define WM_INITIAL_FRAME_CAPACITY 8U
#define WM_BUS_ERROR "org.auxiliaryos.wm.Error."
#define WM_BUS_PATH_MAX 256U
/* How long an operation waits for the output event that retires its EBUSY. */
#define WM_OUTPUT_EVENT_TIMEOUT_MS 2000U
/* How many such events one operation waits through before its EBUSY stands. */
#define WM_OUTPUT_BUSY_ROUNDS 8U
#define WM_RESIZE_PREVIEW_RETRY_API 1

#define WM_RESTORE_RESULT_RESTORED  1U
#define WM_RESTORE_RESULT_MINIMIZED 2U

/* What a frame is asked to do, by a call on the bus. */
enum wm_frame_request{
	WM_FRAME_REQUEST_MINIMIZE=1,
	WM_FRAME_REQUEST_TOGGLE_MAXIMIZE,
	WM_FRAME_REQUEST_SNAP_LEFT,
	WM_FRAME_REQUEST_SNAP_RIGHT,
	WM_FRAME_REQUEST_SNAP_TOP_LEFT,
	WM_FRAME_REQUEST_SNAP_TOP_RIGHT,
	WM_FRAME_REQUEST_SNAP_BOTTOM_LEFT,
	WM_FRAME_REQUEST_SNAP_BOTTOM_RIGHT,
	WM_FRAME_REQUEST_RESTORE_OR_MINIMIZE,
};
#define WM_DOUBLE_CLICK_MS 400U
/* Pixel sizes below are given at SHELL_PREFS_DPI_DEFAULT and follow the ui dpi. */
#define WM_EDGE_SNAP_THRESHOLD shell_prefs_px(16U)
#define WM_MIN_VISIBLE_TITLEBAR_WIDTH shell_prefs_px(64U)
#define WM_MIN_CLIENT_WIDTH shell_prefs_px(96U)
#define WM_MIN_CLIENT_HEIGHT shell_prefs_px(64U)
/* Desktops the manager will consider for a switching shortcut. */
/* How close to the bottom edge counts as asking for the launcher. */
#define WM_BOTTOM_EDGE_REVEAL 2
#define WM_DESKTOP_LIST_MAX 16U
#define WM_SWITCH_CAPACITY 16U
#define WM_MIGRATION_CLIENT_MAX 16U
#define WM_FULLSCREEN_MAX 8U
#define WM_CUTOUT_EXTEND_MAX 16U
#define WM_MINIMIZED_MAX 64U
#define WM_TRANSIENT_MAX 64U
#define WM_ICON_POOL_ENTRIES 24U
#define WM_ICON_DEFAULT_SIZE shell_prefs_px(16U)
#define WM_ICON_MAX_SIZE 128U
#define WM_SHOW_QUEUE_MAX 32U
#define WM_KIOSK_HIDDEN_MAX 128U
#define WM_HANDHELD_PAUSE_MAX 16U
#define WM_HANDHELD_PAUSE_INTENT_PAUSE_PENDING 1U
#define WM_HANDHELD_PAUSE_INTENT_PAUSED 2U
#define WM_HANDHELD_PAUSE_INTENT_RESUME_PENDING 3U
#define WM_HANDHELD_PAUSE_INTENT_ACKNOWLEDGED UINT32_C(0x80000000)
#define WM_HANDHELD_PAUSE_STORE_MAGIC 0x57504c31U
#define WM_HANDHELD_PAUSE_STORE_VERSION 3U
#define WM_HANDHELD_PAUSE_STORE_PATH "/run/auxiliaryos/handheld-pauses-%u"
#define WM_HANDHELD_PAUSE_STORE_DIR "/run/auxiliaryos"
#define WM_TITLEBAR_RADIUS shell_prefs_px(12U)
/* A chrome length given at SHELL_PREFS_DPI_DEFAULT, as an LVGL coordinate. */
#define WM_PX(value) ((int32_t)shell_prefs_px(value))
#define WM_RESIZE_HIT_WIDTH shell_prefs_px(20U)
#define WM_TITLEBAR_RESIZE_HIT_HEIGHT shell_prefs_px(5U)
#define WM_RESIZE_PREVIEW_LINE_WIDTH shell_prefs_px(2U)
#define WM_APPS_LAUNCHER_TITLE "Apps Launcher"
#define WM_RESIZE_PREVIEW_TITLE "Resize Preview"
#define WM_TABLET_SPLIT_DIVIDER shell_prefs_px(12U)
#define WM_TABLET_SPLIT_RATIO_DEFAULT 5000U
#define WM_HINGE_STABILITY_MS 100U
/* How long a window takes to go, and the lock screen. */
#define WM_CLOSE_DURATION_MS 175U
/* How long a settings change that failed waits for its next try, from the first to the longest. */
#define WM_PREFS_RETRY_MIN_MS 50U
#define WM_PREFS_RETRY_MAX_MS 8000U
#define WM_TITLEBAR_OVERLAP WM_BORDER_WIDTH
#define WM_TITLEBAR_CLIENT_OFFSET (WM_TITLEBAR_HEIGHT-WM_TITLEBAR_OVERLAP)
#define WM_TITLEBAR_CAP_HEIGHT (WM_TITLEBAR_RADIUS*2U)
#define WM_DEFAULT_WORKAREA_TOP_INSET WM_DESKTOP_PANEL_HEIGHT
#define WM_DEFAULT_WORKAREA_BOTTOM_INSET shell_prefs_px(104U)
#define WM_NAV_ACTION_NONE 0U
#define WM_NAV_ACTION_HOME 1U
#define WM_NAV_ACTION_TASKS 2U
#define WM_NAV_ACTION_REVEAL 3U
#define WM_LAYOUT_MODE_QUICK 3U
#define WM_LAYOUT_TARGET_MAX 8U

typedef struct wm_frame wm_frame;
typedef struct wm_state wm_state;
typedef struct wm_icon_entry wm_icon_entry;
typedef struct wm_icon_pool wm_icon_pool;
typedef struct wm_frame_geometry wm_frame_geometry;
typedef struct wm_border_drag wm_border_drag;
typedef struct wm_snapshot wm_snapshot;
typedef struct wm_tablet_split wm_tablet_split;
typedef struct wm_window_ref wm_window_ref;

struct wm_window_ref{
	uint32_t id;
	uint64_t birth;
};

struct wm_handheld_pause{
	uint32_t window_id;
	uint64_t birth;
	int32_t owner_pid;
	int32_t process_group;
	uint64_t owner_starttime;
	uint32_t intent;
	uint32_t generation;
	bool acknowledged;
	uint32_t shell_id;
	uint64_t shell_birth;
	int32_t shell_owner_pid;
};

struct wm_handheld_pause_store{
	uint32_t magic;
	uint32_t version;
	uint32_t output;
	uint32_t count;
	struct wm_handheld_pause entries[WM_HANDHELD_PAUSE_MAX];
};

struct wm_transient{
	wm_window_ref child;
	wm_window_ref parent;
	bool modal;
	bool fill_parent;
};

struct wm_kiosk_hidden_window{
	wm_window_ref target;
	bool visible;
	bool fullscreen;
};

#define WM_TOUCHPAD_GRAB_MAX 4U

/* A touchpad grabbed on someone's behalf, and the bus it was granted to. */
struct wm_touchpad_grab{
	uint64_t bus;
	/* The process it was granted to, to tell whether it is still there to have it back. */
	int pidfd;
	uint16_t bustype,vendor,product,version;
	/* Suspended: let go in the kernel for a restriction, to be taken again after it. */
	bool held,suspended;
};

struct wm_kiosk_restore_window{
	wm_window_ref target;
	uint32_t width;
	uint32_t height;
	int64_t x;
	int64_t y;
	bool visible;
	bool fullscreen;
	bool valid;
};

typedef struct wm_show_request{
	ipcbus_call*call;
	uint32_t id;
	uint64_t birth,bus;
	uid_t uid;
	pid_t tgid;
}wm_show_request;

typedef struct wm_scene wm_scene;
#define WM_TRUST_SHELL_DOUBTS 8U

typedef struct wm_trust{
	int supervisor_fd,shell_fd,touchpad_fd;
	pid_t supervisor_tgid,shell_tgid,touchpad_tgid;
	uid_t shell_uid;
	gid_t shell_gid;
	uint32_t shell_id;
	/* Times in a row that the attached shell's window could not be looked up. */
	unsigned shell_doubts;
	uint64_t supervisor_bus,shell_bus,touchpad_bus,shell_birth;
	bool delegated;
}wm_trust;

typedef enum wm_frame_snap{
	WM_FRAME_SNAP_NONE,
	WM_FRAME_SNAP_LEFT,
	WM_FRAME_SNAP_RIGHT,
	WM_FRAME_SNAP_TOP_LEFT,
	WM_FRAME_SNAP_TOP_RIGHT,
	WM_FRAME_SNAP_BOTTOM_LEFT,
	WM_FRAME_SNAP_BOTTOM_RIGHT,
}wm_frame_snap;

struct wm_frame_geometry{
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
};

typedef struct wm_gesture_extra{
	uint64_t back_birth;
	uint32_t back_id;
	uint8_t back_opacity;
	bool back_opacity_valid;
	uint32_t split_ids[2];
	wm_frame_geometry split_saved[2];
	uint32_t split_border[2];
	uint32_t float_id;
	wm_frame_geometry float_saved;
	uint32_t float_border;
	wm_frame_geometry float_geometry;
	uint32_t layout_pending;
	uint32_t layout_pending_ids[2];
	uint32_t layout_source_id;
	uint32_t layout_selected_id;
	/* The side a tablet's split keeps for the source: WINDOW_GESTURE_EDGE_RIGHT, or the left one. */
	uint32_t layout_edge;
	uint32_t layout_targets[WM_LAYOUT_TARGET_MAX];
	size_t layout_target_count;
	bool back_waiting;
	uint64_t back_wait_gesture;
	uint64_t back_wait_revision;
	uint32_t back_wait_edge;
	uint32_t back_wait_window;
	uint64_t back_wait_deadline_ms;
}wm_gesture_extra;

struct wm_border_drag{
	wm_frame_geometry origin;
	uint32_t client_id;
	uint32_t region;
	uint32_t slot;
	int64_t pointer_x;
	int64_t pointer_y;
	int64_t current_x;
	int64_t current_y;
	bool active;
};

struct wm_tablet_split{
	bool by_hinge;
	bool tabletop;
	uint32_t left_id;
	uint32_t right_id;
	uint32_t ratio;
	uint32_t drag_slot;
	uint32_t drag_origin_ratio;
	int64_t drag_x;
	bool active;
	bool dragging;
};
struct wm_frame{
	int32_t owner_pid;
	uint32_t client_id;
	uint64_t client_birth;
	uint32_t frame_id;
	uint64_t frame_birth;
	aux_lv_window*window;
	lv_obj_t*title_bar;
	lv_obj_t*title_cap;
	lv_obj_t*title_body;
	lv_obj_t*title_label;
	lv_obj_t*minimize_btn;
	lv_obj_t*maximize_btn;
	lv_obj_t*maximize_label;
	lv_obj_t*maximize_back;
	lv_obj_t*app_icon;
	lv_obj_t*close_btn;
	char title[WINDOW_TITLE_MAX];
	int64_t client_x;
	int64_t client_y;
	uint32_t client_width;
	uint32_t client_height;
	uint32_t client_border_width;
	wm_frame_geometry normal;
	bool normal_valid;
	bool minimized;
	bool maximized;
	bool focused;
	unsigned pressed_button;
	unsigned hovered_button;
	wm_frame_snap snap;
	bool visible;
	/* Made hidden, so the activation every new window gets waits until it shows. */
	bool activate_on_show;
	/* Set floating on a tablet, whose other windows fill the screen without a frame. */
	bool floating;
	/* The changed output has no place for it: the next sync takes it away and sizes the window. */
	bool leaving;
	bool chrome_pending;
	bool dragging;
	bool resizing;
	bool pressing;
	bool drag_moved;
	int64_t drag_pointer_x;
	int64_t drag_pointer_y;
	int64_t drag_origin_x;
	int64_t drag_origin_y;
	uint64_t last_title_click_ms;
	bool alive;
	bool input_ready;
};

struct wm_snapshot{
	struct wm_snapshot_info info;
	/* mapped from fd, a sealed memfd of capacity bytes */
	uint8_t*pixels;
	size_t capacity;
	int fd;
};

struct wm_icon_entry{
	char name[WM_ICON_NAME_MAX];
	uint32_t size;
	struct wm_icon_info info;
	/* sealed memfd copy for Icon callers, made only when one asks; -1 until then. */
	int fd;
	/* Pixels come from imaged's shared segment, or from a local decode without it. */
	gui_image_view view;
	gui_image*image;
	lv_image_dsc_t descriptor;
};

struct wm_icon_pool{
	wm_icon_entry entries[WM_ICON_POOL_ENTRIES];
	size_t count;
};

struct wm_configuration_entry{
	uint32_t id;
	gui_window_configuration_bus bus;
};

#define WM_WINDOW_ORIGIN_CAPACITY 16U

/*
 * How long after the manager first sees an application's instance its first
 * window may take the focus. It looks when the kernel reports that a control
 * group filled or emptied, so an idle manager sees a launch as it happens.
 */
#define WM_LAUNCH_FOCUS_MS 60000U
/* Launches pending on one display; more than that and the oldest lose their chance. */
#define WM_LAUNCH_CAPACITY 32U
/* Windows remembered to have had the focus, the latest first. */
#define WM_FOCUS_HELD_CAPACITY 64U

struct wm_launch{
	uint64_t instance;
	uint64_t seen_ms;
};

/* A window that had the focus, and its application instance, 0 if none. */
struct wm_focus_held{
	wm_window_ref window;
	uint64_t instance;
};

/* Which application launches may still take the focus with their first window. */
struct wm_launch_focus{
	/* Instances up to this one have had it or may not: their ids only grow. */
	uint64_t floor;
	/*
	 * The application the user was in last, 0 after the desktop: a system
	 * dialog or a lock screen on top of it leaves it in place.
	 */
	uint64_t focused;
	/* The display whose applications these are. */
	unsigned display;
	/* Those above the floor that there are now. */
	struct wm_launch launches[WM_LAUNCH_CAPACITY];
	size_t count;
	/* The window given it, until it has the focus. */
	wm_window_ref window;
	uint64_t window_seen_ms;
	/*
	 * Which windows may get the focus back when the focused one goes. They are
	 * kept here by window, as a window's frame may be made anew. A full list
	 * gives up the oldest of the application with the most in it.
	 */
	struct wm_focus_held held[WM_FOCUS_HELD_CAPACITY];
	size_t held_count;
	/* No group events: launches cannot be timed, see wm_focus_admits(). */
	bool degraded;
	/* wm_app_lookup() and wm_app_list() when unset; tests stand in for them. */
	int(*lookup)(pid_t pid,uint64_t*instance);
	size_t(*list)(unsigned display,uint64_t above,uint64_t*instances,size_t capacity,uint64_t*left);
};

struct wm_launch_origin{
	bool valid;
	bool cold;
	bool recents;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	uint64_t stamp_ms;
};

struct wm_window_origin{
	wm_window_ref target;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

struct wm_window_transition{
	bool active;
	bool closing;
	bool recents;
	/* The lock screen, over an output already unlocked. */
	bool leaving;
	bool finishing;
	bool waiting_first_frame;
	uint64_t wait_frame;
	/* When the shell's card has grown to the window's place, or 0 without one. */
	uint64_t card_there_ms;
	wm_window_ref target;
	int64_t start_x;
	int64_t start_y;
	int64_t end_x;
	int64_t end_y;
	int64_t reset_x;
	int64_t reset_y;
	int64_t last_x;
	int64_t last_y;
	uint32_t start_w;
	uint32_t start_h;
	uint32_t end_w;
	uint32_t end_h;
	uint32_t last_w;
	uint32_t last_h;
	uint32_t start_radius;
	uint32_t end_radius;
	uint32_t last_radius;
	uint8_t start_opacity;
	uint8_t end_opacity;
	uint8_t last_opacity;
	uint64_t start_ms;
	uint64_t next_frame_ms;
	uint32_t duration_ms;
	uint64_t first_cookie;
	uint64_t last_move_cookie;
	uint64_t last_opacity_cookie;
	uint64_t frame_cookie;
};

struct wm_state{
	unsigned output;
	char bus_path[WM_BUS_PATH_MAX];
	gui_window_client manager;
	uint64_t cookie;
	uint64_t manager_generation;
	uint64_t last_activity_ms;
	uint32_t output_width;
	uint32_t output_height;
	uint32_t output_features;
	uint64_t output_generation;
	uint32_t rotation;
	/* While the user locks it, a requested rotation waits here for the unlock. */
	bool rotation_locked;
	bool rotation_pending;
	uint32_t rotation_requested;
	/* Reads the output's rotation and, given one, stores it as its setting; a test's stand-in. */
	int(*turn_output)(wm_state*state,const uint32_t*rotation,uint32_t*shown);
	uint64_t output_check_ms;
	bool output_check_pending;
	/* A manager snapshot taken during output reflow may still carry old geometry. */
	bool output_reflow_pending;
	/* Density the output reports, 0 when unknown; resolves an automatic prefs.dpi. */
	uint32_t output_dpi;
	uint32_t output_width_mm;
	uint32_t output_height_mm;
	/* Stored preference value before automatic output-density resolution. */
	uint32_t configured_dpi;
	shell_prefs prefs;
	gui_watch_policy watch_policy;
	gui_display_info display_info;
	gui_fold_posture hinge_posture;
	gui_fold_posture hinge_selection;
	gui_fold_posture hinge_pending;
	uint64_t hinge_pending_deadline_ms;
	char hinge_path[64];
	bool hinge_dirty;
	bool arrange_fold;
	uint32_t hinge_gap;
	int fold_property;
	gui_rect fold_regions[2];
	gui_form_factor fold_factor;
	gui_fold_posture fold_shown;
	gui_form_factor form_factor;
	gui_form_factor_policy form_policy;
	shell_prefs_mode output_mode;
	bool mode_set;
	uint32_t status_h;
	uint32_t nav_h;
	uint32_t status_chrome_h;
	uint32_t nav_chrome_h;
	uint32_t safe_left;
	uint32_t safe_top;
	uint32_t safe_right;
	uint32_t safe_bottom;
	bool safe_area_published;
	uint32_t ime_h;
	/* A window fills the screen and opens, closes and switches with a transition: all but Desktop. */
	bool mobile_layout;
	/* A mobile layout whose windows can still be framed, side by side or floating. */
	bool tablet_layout;
	/* A tablet's split or floating window ended, and its frames are still to go. */
	bool frames_stale;
	/* The newest window there was as frames came back: up to it a window gets one, but not the focus. */
	uint64_t unframed_birth;
	/* Such frames were made on top, and are still to be put to their windows. */
	bool frames_unstacked;
	bool fullscreen_nav_override;
	bool ime_visible;
	bool ime_terminal;
	uint32_t ime_target;
	uint64_t ime_target_birth;
	bool ime_target_active;
	bool ime_focus_active;
	/* The touchscreen was last used, not a keyboard or a mouse: text fields want the on-screen keyboard. */
	bool touch_typing;
	/* Plugged-in typing keyboards: while there is one a text field does not bring up the on-screen keyboard. */
	uint32_t keyboards;
	/* The user called the on-screen keyboard up, so it shows even with a keyboard plugged in. */
	bool ime_requested;
	/* The window whose field asked for the keyboard last, kept once the field lets go. */
	uint32_t ime_last_target;
	uint64_t ime_last_birth;
	/* The on-screen keyboard's window, kept over the applications while it shows. */
	uint32_t ime_window_id;
	uint64_t ime_window_birth;
	uint32_t ime_window_role;
	/* Only the process that owns the IME window may broker targeted key input. */
	int32_t ime_owner_pid;
	bool ime_window_shown;
	uint32_t shell_window_id;
	uint64_t shell_window_birth;
	uint32_t shell_window_role;
	/* The desktop shell is a separate trusted broker for shell navigation keys. */
	int32_t shell_owner_pid;
	bool shell_window_shown;
	uint32_t apps_launcher_id;
	uint32_t workarea_top;
	uint32_t workarea_bottom;
	bool workarea_published;
	bool locked;
	/* The kernel's word that the output is locked, which may be from before this manager. */
	bool output_locked;
	wm_kiosk_policy kiosk;
	struct wm_kiosk_hidden_window*kiosk_hidden;
	size_t kiosk_hidden_count;
	size_t kiosk_hidden_capacity;
	struct wm_kiosk_restore_window kiosk_restore;
	struct wm_touchpad_grab touchpad_grabs[WM_TOUCHPAD_GRAB_MAX];
	/* The black surface under a kiosk, and whether its shell may show its report over it. */
	aux_lv_window*kiosk_cover;
	uint32_t kiosk_cover_width,kiosk_cover_height;
	bool kiosk_shows_shell;
	/* The lock screen this manager shows, 0 when it has none. */
	uint32_t lock_id;
	uint64_t lock_birth;
	/* The lock screen this manager locked the output behind, shown or not. */
	wm_window_ref lock_holder;
	/* The lock screen unlocked last, until it is out of sight. */
	wm_window_ref lock_leaving;
	uint32_t modal_id;
	uint64_t modal_birth;
	/* What had the focus before the lock screen or the modal. */
	wm_window_ref lock_return,modal_return;
	wm_border_drag border_drag;
	wm_tablet_split tablet_split;
	wm_tablet_split tablet_hinge_saved;
	wm_gesture_state*gesture;
	aux_lv_window*resize_preview_window;
	uint32_t resize_preview_id;
	wm_frame_geometry resize_preview_geometry;
	uint32_t resize_preview_border_width;
	bool resize_preview_visible;
	bool resize_preview_pending_present;
	bool resize_preview_pending_hide;
	uint64_t resize_preview_retry_ms;
	uint32_t resize_preview_retry_backoff_ms;
	wm_frame_geometry resize_preview_pending_geometry;
	uint32_t resize_preview_pending_border_width;
	wm_frame**frames;
	size_t frame_count;
	size_t frame_capacity;
	struct wm_configuration_entry*configurations;
	size_t configuration_count;
	size_t configuration_capacity;
	uint64_t configuration_revision;
	/* Clients that asked for the whole output: no frame, no inset, over the chrome. */
	wm_window_ref fullscreen_refs[WM_FULLSCREEN_MAX];
	size_t fullscreen_count;
	wm_window_ref minimized_refs[WM_MINIMIZED_MAX];
	size_t minimized_count;
	uint32_t cutout_extend_ids[WM_CUTOUT_EXTEND_MAX];
	size_t cutout_extend_count;
	struct wm_transient transients[WM_TRANSIENT_MAX];
	size_t transient_count;
	/* Process groups stopped by HandheldLifecycle, released on every owner loss. */
	struct wm_handheld_pause handheld_pauses[WM_HANDHELD_PAUSE_MAX];
	size_t handheld_pause_count;
	/* The on-disk lease has been read or created by this manager instance. */
	bool handheld_pause_persistence_loaded;
	/* The manager's own bus, which serves its methods; -1 until open. */
	int bus;
	int changed_channel;
	int handheld_lifecycle_channel;
	void*bus_methods;
	wm_trust trust;
	wm_scene*scene;
	int scene_property;
	/* scene_shown_rev: the last one to tell of another window that is up. */
	uint64_t scene_epoch,scene_rev,scene_shown_rev;
	bool scene_dirty;
	/* The opening step in progress, which names the failure when it ends. */
	const char*open_step;
	/* When opening has to be done by, WM_OPEN_BUDGET_MS from its start; 0 for no limit. */
	uint64_t open_deadline;
	/* Output events seen while waiting for a commit or claim handoff. */
	int output_event_subscription;
	uint32_t output_events;
	uint64_t output_event_serial;
	/* The settings' change subscription, and when a change or a subscription that failed is tried again, 0 for none. */
	int prefs_watch;
	uint32_t prefs_retry_delay_ms;
	uint64_t prefs_retry_ms;
	/* Where windows may go, as others read it: the Workarea property, and what it says. */
	int workarea_property;
	uint32_t workarea_shown_top;
	uint32_t workarea_shown_bottom;
	int safe_area_property;
	gui_safe_insets safe_area_shown;
	int activity_property;
	uint64_t activity_shown_ms;
	uint64_t activity_events;
	uint64_t activity_shown_events;
	int ime_property;
	uint32_t ime_shown_target;
	uint64_t ime_shown_birth;
	bool ime_shown_visible;
	bool ime_shown_touch;
	bool ime_shown_field;
	bool ime_shown_keyboard;
	bool ime_shown_terminal;
	int navigation_property;
	uint64_t navigation_epoch;
	uint64_t navigation_revision;
	uint64_t navigation_shown_revision;
	uint32_t navigation_action;
	uint32_t navigation_window;
	uint32_t navigation_edge;
	uint32_t gesture_window_id;
	uint64_t gesture_exclusion_epoch;
	uint64_t gesture_exclusion_revision;
	bool navigation_immersive;
	bool navigation_handle_visible;
	bool navigation_back_handler;
	wm_gesture_extra*gesture_extra;
	aux_lv_window*cursor_window;
	lv_obj_t*cursor_image;
	uint32_t cursor_id;
	uint32_t fps_overlay_id;
	uint32_t fps_overlay_z;
	int64_t cursor_x;
	int64_t cursor_y;
	bool cursor_ready;
	/* Shown only while a pointing device, not touch, moves the pointer. */
	bool cursor_shown;
	bool cursor_restack_pending;
	bool launcher_restack_pending;
	uint64_t cursor_restack_ms;
	uint32_t raised_focus_id;
	wm_show_request shows[WM_SHOW_QUEUE_MAX];
	size_t show_count;
	/* WM_CHANGE_* bits seen this step, sent to every subscriber when it ends. */
	uint32_t changes;
	/* The kernel focus subscribers were last told about. */
	uint32_t reported_focus_id;
	bool activity_pending;
	/* Modifier state of the global key stream, for window shortcuts. */
	bool alt_pressed;
	/* What Alt+Tab goes through while Alt is held, and where it is; empty before the first Tab. */
	wm_window_ref switch_refs[WM_SWITCH_CAPACITY];
	size_t switch_count,switch_at;
	bool meta_pressed;
	bool gesture_touches_cancelled;
	bool bottom_edge_armed;
	bool ctrl_pressed;
	struct wm_window_transition transition;
	struct wm_launch_origin launch_origin;
	struct wm_launch_focus launch_focus;
	struct wm_window_origin window_origins[WM_WINDOW_ORIGIN_CAPACITY];
	size_t window_origin_next;
	bool running;
	bool once;
	gui_window_client migration_clients[WM_MIGRATION_CLIENT_MAX];
	bool migration_client_used[WM_MIGRATION_CLIENT_MAX];
};

/* Configuration hooks are also used by the in-tree manager selftest. */
extern int wm_configuration_test_update(
	wm_state*state,const gui_window_manager_window*window
);
extern void wm_configuration_test_clear(wm_state*state);
/* Turns the output, by a sensor or tool, through its system setting: held while the lock is on. */
extern int wm_state_request_rotation(wm_state*state,uint32_t rotation);
extern int wm_state_set_rotation_lock(wm_state*state,bool locked);
extern int wm_watch_route_axis(wm_state*state,const struct window_event*event);
extern bool wm_send_input_authorized(
	const gui_window_manager_window*shell,pid_t caller_tgid,uint8_t caller_role
);
extern int32_t wm_on_send_input(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
);
extern int32_t wm_on_inject_key(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
);
extern bool wm_is_global_chrome(const gui_window_manager_window*window);
extern bool wm_window_is_fullscreen(const wm_state*state,uint32_t id,uint64_t birth);
extern int wm_exit_fullscreen_window(wm_state*state,uint32_t id);

/* Validate and return an application's process group before stopping it. */
extern int wm_handheld_pause_group_for(
	pid_t owner_pid,pid_t shell_pid,pid_t*process_group
);
extern int wm_handheld_pause_intent_next(
	uint32_t intent,bool signal_done,uint32_t*next
);
extern bool wm_handheld_pause_recovery_keep(
	uint32_t intent,bool acknowledged,bool shell_live
);
extern int wm_handheld_pause_process_starttime(pid_t pid,uint64_t*starttime);
extern void wm_handheld_pause_recover(wm_state*state);
/* Resume and forget every lease it can, keeping those whose resume failed. */
extern void wm_handheld_pause_release_all(wm_state*state);
/* Resume and forget the leases whose window or shell is gone. */
extern void wm_handheld_pause_reconcile(
	wm_state*state,const gui_window_manager_window*windows,uint32_t count
);

/* The shell mode of this output: the one it was started with, else the saved preference. */
static inline shell_prefs_mode wm_effective_mode(const wm_state*state){
	return state->mode_set?state->output_mode:state->prefs.mode;
}

/* Whether this layout has a work area to put framed windows in. */
static inline bool wm_state_allows_frames(const wm_state*state){
	return !state->mobile_layout||state->tablet_layout;
}

/* bus_path: where on the bus to serve, WM_BUS_PREFIX and the output's index for NULL. */
extern int wm_state_open(wm_state*state,unsigned output,const char*bus_path,bool once,const shell_prefs_mode*mode);
extern int wm_state_publish_ready(wm_state*state);
extern uint64_t wm_now_ms(void);
extern int wm_bus_open(wm_state*state);
extern void wm_bus_ime_update(wm_state*state);
extern void wm_ime_status_test_hook(bool touch);
extern void wm_ime_request_test_hook(bool requested);
extern bool wm_dismiss_ime_if_visible(wm_state *state);
extern void wm_state_close(wm_state*state);
extern int wm_state_step(wm_state*state,int timeout_ms);
extern int wm_test_show_window(wm_state*state,uint32_t id);
extern void wm_test_focus_observe(wm_state*state,uint32_t id,bool user);
extern void wm_test_cgroup_changed(wm_state*state);
extern bool wm_test_focus_admits(wm_state*state,uint32_t id);
extern void wm_focus_remember(wm_state*state,wm_window_ref window);
/* The focus the kernel reports as the manager starts was rightfully had. */
extern void wm_focus_restore(wm_state*state);
/* Follow the groups' events; without them the manager runs on, degraded. */
extern void wm_launch_watch(wm_state*state,const char*path);
extern void wm_state_note_output_event(
	wm_state*state,const struct window_event*event
);
extern int wm_state_wait_output_event(
	wm_state*state,uint32_t mask,uint64_t serial,uint64_t deadline
);
/* Run once, wait for the output commit or handoff that raised EBUSY, then run once more. */
extern int wm_state_wait_busy(wm_state*state,int(*operation)(wm_state*));
/* Claim the output, waiting for a previous manager's release if it is still closing. */
extern int wm_claim_output(wm_state*state);
extern int wm_refresh_output(wm_state*state);
extern int wm_state_watch_outputs(wm_state*state,const char*path);
extern int wm_state_refresh_pending_output(wm_state*state);
extern int wm_state_poll_timeout(const wm_state*state,int timeout_ms);
/* Retry an E-ink preview after the output's provider completion event. */
extern int wm_resize_preview_retry(wm_state*state);
extern int wm_state_reload_prefs(wm_state*state);
/* The settings' change callback, and the retry of what it could not do. */
extern void wm_prefs_saved(int bus,int watch,const ipcbus_message*message,void*userdata);
extern void wm_state_dispatch_prefs(wm_state*state);
extern void wm_state_note_activity(
	wm_state*state,const struct window_event*event
);
extern void wm_state_apply_layout(wm_state*state);
extern int wm_state_bind_hinge(wm_state*state,const char*path,uint32_t gap);
extern void wm_state_dispatch_hinge(wm_state*state);
extern gui_fold_posture wm_fold_selected_posture(const wm_state*state);
extern bool wm_fold_tabletop_active(const wm_state*state);
extern bool wm_tabletop_arrange(wm_state*state,
	const gui_window_manager_window*windows,size_t count,uint32_t desktop);
extern wm_window_ref wm_state_transient_modal_leaf(const wm_state*state,wm_window_ref parent);
extern void wm_state_transient_remove(wm_state*state,uint32_t id);
extern void wm_state_forget_window(wm_state*state,wm_window_ref target);
extern void wm_state_transient_position(
	int64_t parent_x,int64_t parent_y,uint32_t parent_width,uint32_t parent_height,
	uint32_t child_width,uint32_t child_height,int64_t*x,int64_t*y
);
extern int wm_state_set_workarea(
	wm_state*state,uint32_t top,uint32_t bottom
);
extern int wm_state_reset_workarea(wm_state*state);
extern int wm_state_reflow_output(wm_state*state);
/* The insets windows keep clear of now: the shell's, or the defaults until it says. */
extern void wm_state_workarea(const wm_state*state,uint32_t*top,uint32_t*bottom);
extern int wm_state_set_safe_area(wm_state*state,const gui_safe_insets*insets);
extern int wm_state_set_cutout_extend(wm_state*state,uint32_t id,bool extend);
extern bool wm_state_cutout_extended(const wm_state*state,uint32_t id);
extern void wm_ime_sync_focus(
	wm_state*state,uint32_t previous_ime_window_id,
	uint32_t focused_id,bool focused_ime_window
);
/* The target rectangle for a normal window, or a fullscreen one. 1 means leave it alone. */
extern int wm_safe_area_window_geometry(
	const wm_state*state,const gui_window_manager_window*window,bool fullscreen,
	wm_frame_geometry*geometry
);
/* The density a television's UI is drawn at. */
extern uint32_t wm_tv_ui_dpi(const wm_state*state);
/* Keeps geometry inside what the television shows. */
extern void wm_tv_clip_geometry(const wm_state*state,wm_frame_geometry*geometry);
extern int wm_frame_reserve(wm_state*state,size_t needed);
extern int wm_dispatch_frame_request(wm_state*state,uint32_t type,uint32_t id);
extern int wm_dispatch_frame_request_as(
	wm_state*state,uint32_t type,uint32_t id,const ipcbus_message*message
);
extern int wm_authorize_window_request(
	wm_state*state,int32_t owner_pid,const ipcbus_message*message
);
extern int wm_state_reflow_frames(wm_state*state);
extern int wm_frame_compute_geometry(
	const gui_window_manager_window*client,int64_t*fx,int64_t*fy,
	uint32_t*fw,uint32_t*fh,int64_t*cx,int64_t*cy
);
extern bool wm_frame_size_allows_decoration(uint32_t width,uint32_t height);
extern bool wm_frame_decoration_fits(
	const wm_state*state,const gui_window_manager_window*window
);
extern int wm_frame_clamp_position(
	const wm_state*state,const wm_frame*frame,int64_t*x,int64_t*y
);
extern int wm_frame_constrain_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_geometry*geometry
);
extern int wm_frame_constrain_observed_geometry(
	const wm_state*state,const wm_frame*frame,wm_frame_geometry*geometry
);
extern uint32_t wm_frame_outer_width(const wm_frame*frame);
extern void wm_desktop_keep_below_panel(
	const wm_state*state,int64_t*fx,int64_t*fy,int64_t*cx,int64_t*cy
);
extern void wm_frame_capture_normal(wm_frame*frame);
extern void wm_style_chrome_surfaces(lv_obj_t*cap,lv_obj_t*body);
extern void wm_update_chrome_layout(wm_frame*frame);
extern void wm_frame_observe_client(
	const wm_state*state,wm_frame*frame,const gui_window_manager_window*client
);
extern int wm_frame_workspace_geometry(
	const wm_state*state,wm_frame_geometry*geometry
);
extern bool wm_frame_title_click(wm_frame*frame,uint64_t timestamp_ms);
extern int wm_frame_move_geometry(
	const wm_state*state,const wm_frame*frame,int64_t x,int64_t y,
	wm_frame_geometry*geometry
);
extern int wm_move_frame(wm_state*state,wm_frame*frame,int64_t nx,int64_t ny);
extern int wm_manager_move_deferred(
	wm_state*state,uint32_t id,int64_t x,int64_t y,bool defer
);
extern int wm_frame_set_visible(wm_state*state,wm_frame*frame,bool visible);
extern int wm_frame_minimize(wm_state*state,wm_frame*frame);
extern int wm_frame_restore(wm_state*state,wm_frame*frame);
extern int wm_frame_restore_placement(wm_state*state,wm_frame*frame);
extern int wm_frame_restore_or_minimize(wm_state*state,wm_frame*frame);
extern int wm_frame_toggle_maximize(wm_state*state,wm_frame*frame);
extern int wm_frame_toggle_snap(
	wm_state*state,wm_frame*frame,wm_frame_snap snap
);
extern int wm_frame_snap_at_edge(
	wm_state*state,wm_frame*frame,int64_t pointer_x,int64_t pointer_y
);
extern int wm_frame_resize_border(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*origin,
	uint32_t region,int64_t delta_x,int64_t delta_y
);
extern int wm_frame_apply_geometry(
	wm_state*state,wm_frame*frame,const wm_frame_geometry*geometry
);
extern int wm_tablet_split_begin(
	wm_state*state,uint32_t left_id,uint32_t right_id,uint32_t ratio
);
/* What wm_reveal_window() changed, for wm_reveal_undo(). */
typedef struct wm_reveal{
	wm_window_ref window;
	bool hidden,minimized;
}wm_reveal;
/* Shows an application's window that was put away, with neither the focus nor an entry of its own. */
extern int wm_reveal_window(wm_state*state,uint32_t id,uint32_t capability,wm_reveal*before);
/* Puts it away again; errno stays as it is. */
extern void wm_reveal_undo(wm_state*state,const wm_reveal*before);
/* Whether windows fill the screen unframed, unless they are given a side of it or float. */
extern bool wm_tablet_unframed(const wm_state*state);
/* The WM_SCENE_LAYOUT_* bits of what wm_tablet_split_open() and wm_tablet_float_open() have the policy and room for. */
extern uint32_t wm_tablet_layouts(wm_state*state);
/* These two show the windows first where a tablet has them put away; the split gives source_id the focus. */
extern int wm_tablet_split_open(
	wm_state*state,uint32_t left_id,uint32_t right_id,uint32_t source_id,uint32_t ratio
);
extern int wm_tablet_float_open(wm_state*state,uint32_t client_id);
/* An arrow with Meta held, for the application with the focus on a tablet without frames. */
extern int wm_tablet_key(wm_state*state,uint32_t client_id,uint16_t code);
extern int wm_tablet_split_set_ratio(wm_state*state,uint32_t ratio);
extern int wm_tablet_split_apply(wm_state*state);
extern bool wm_tablet_split_contains(const wm_state*state,uint32_t client_id);
/* A window that fills the screen may be over the other side: raises that along with this one. */
extern void wm_tablet_split_raise(wm_state*state,uint32_t client_id);
/* Whether a tablet frames this window: it has a side of the split, or floats. */
extern bool wm_tablet_window_framed(const wm_state*state,uint32_t client_id);
/* The window's frame, made for it when a tablet shows it without one; the focus stays where it is. */
extern wm_frame*wm_frame_obtain(wm_state*state,uint32_t client_id);
/* Takes back a frame that came to nothing, and lets the window fill the screen again. */
extern void wm_frame_release(wm_state*state,uint32_t client_id);
extern void wm_tablet_split_reconcile(wm_state*state);
extern void wm_tablet_split_forget(wm_state*state,uint32_t client_id);
extern int wm_tablet_float_begin(wm_state*state,uint32_t client_id);
extern bool wm_tablet_split_input(
	wm_state*state,const struct window_event*event
);
extern int wm_frame_resize_geometry(
	const wm_state*state,const wm_frame*frame,
	const wm_frame_geometry*origin,uint32_t region,
	int64_t delta_x,int64_t delta_y,wm_frame_geometry*geometry
);
extern int wm_border_resize_begin(
	wm_state*state,wm_frame*frame,uint32_t region,uint32_t slot,
	int64_t pointer_x,int64_t pointer_y
);
extern int wm_border_resize_update(
	wm_state*state,uint32_t slot,int64_t pointer_x,int64_t pointer_y
);
extern int wm_border_resize_end(wm_state*state,uint32_t slot);
extern void wm_border_resize_cancel(wm_state*state,uint32_t slot);
extern int wm_resize_preview_open(wm_state*state);
extern void wm_resize_preview_close(wm_state*state);
extern int wm_resize_preview_show(
	wm_state*state,const wm_frame*frame,const wm_frame_geometry*geometry
);
extern bool wm_resize_preview_present_deferred(int error);
extern void wm_resize_preview_hide(wm_state*state);
extern int wm_handle_global_input(wm_state*state,const struct window_event*event);
extern int wm_handle_gesture(wm_state*state,const struct window_event*event);
extern void wm_gesture_abort(wm_state*state);
extern void wm_navigation_publish(wm_state*state,uint32_t action,uint32_t window_id);
extern void wm_navigation_publish_edge(
	wm_state*state,uint32_t action,uint32_t window_id,uint32_t edge
);
extern void wm_navigation_sync_window(
	wm_state*state,const gui_window_manager_window*window
);
extern void wm_gesture_back_timeout(wm_state*state);
extern wm_gesture_state*wm_gesture_state_get(wm_state*state,bool create);
extern wm_gesture_extra*wm_gesture_extra_get(wm_state*state,bool create);
extern int wm_handle_gesture_notice(wm_state*state,const struct window_event*event);
extern int wm_gesture_apply_config(wm_state*state);
extern int wm_gesture_apply_regions(wm_state*state);
extern int wm_gesture_update_exclusions(wm_state*state,uint32_t window_id);
extern int wm_gesture_quick_switch(wm_state*state,bool next);
extern int wm_gesture_choose_layout(
	wm_state*state,uint32_t mode,uint32_t source_id,uint32_t target_id
);
extern int wm_gesture_split_windows(wm_state*state);
/* The same for the window with the focus, floating or not, which gets the side it names. */
extern int wm_gesture_split_beside(wm_state*state,bool right);
extern int wm_gesture_float_window(wm_state*state);
extern int wm_gesture_choose_layout(
	wm_state*state,uint32_t mode,uint32_t source_id,uint32_t target_id
);
extern int wm_gesture_clear_layout(wm_state*state);
extern int wm_manager_move(wm_state*state,uint32_t id,int64_t x,int64_t y);
extern int wm_manager_resize(
	wm_state*state,uint32_t id,uint32_t width,uint32_t height
);
extern int wm_manager_set_opacity(wm_state*state,uint32_t id,uint8_t opacity);
extern int wm_manager_set_visible(wm_state*state,uint32_t id,bool visible);
extern void wm_note_bottom_edge(wm_state*state,int64_t global_y);
/* The shell.s own surfaces and overlays, which the manager neither frames nor moves. */
extern bool wm_is_shell_chrome(const gui_window_manager_window*window);
extern bool wm_is_frame_window(const wm_state*state,uint32_t id);
extern bool wm_is_system_window(const gui_window_manager_window*window,const char*title);
extern bool wm_window_holds_screen(const wm_state*state,const gui_window_manager_window*window);
extern wm_frame*wm_focus_successor(wm_state*state);
extern int wm_sync_all(wm_state*state);
extern int wm_kiosk_enforce(wm_state*state);
extern bool wm_kiosk_takes_input(wm_state*state,uint32_t id);
/* Covers the output and takes its input before there is a program to show, or again after it ended. */
extern int wm_kiosk_arm(wm_state*state,bool shows_shell);
extern int32_t wm_on_arm_kiosk(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_enter_kiosk(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_exit_kiosk(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
/* What KioskStatus answers. */
extern void wm_kiosk_status_write(const wm_state*state,ipcbus_writer*writer);
extern bool wm_gesture_navigation_blocked(wm_state*state);
extern void wm_modal_restore(wm_state*state);
extern bool wm_system_caller(wm_state*state,const ipcbus_message*message);
extern bool wm_list_window(wm_state*state,const gui_window_manager_window*window,bool system,uint32_t*flags);
extern bool wm_scene_task_window(const wm_state*state,const gui_window_manager_window*window);
extern int wm_scene_open(wm_state*state);
extern int wm_scene_publish(wm_state*state);
/* 0 if the Scene at rev tells of every window that is up, -1 and ESTALE if one has come up since. */
extern int wm_scene_known(wm_state*state,uint64_t rev);
extern void wm_trust_init(wm_state*state);
extern int wm_trust_delegate(wm_state*state,pid_t session);
extern bool wm_trust_supervisor_identity(const wm_trust*trust,const ipcbus_message*message,bool in_session);
extern void wm_trust_fini(wm_state*state);
extern void wm_trust_check_shell(wm_state*state);
extern bool wm_pidfd_alive(int fd);
/* Lets the touchpad grabs go while the desktop is restricted and takes them again after. */
extern void wm_touchpad_sync(wm_state*state);
extern bool wm_owner_matches(const ipcbus_message*message,const gui_window_manager_window*window);
extern bool wm_trust_shell(wm_state*state,const ipcbus_message*message);
/* The application instance pid belongs to, 0 for a process that is none. */
extern int wm_app_lookup(pid_t pid,uint64_t*instance);
/*
 * The newest of a display's application instances above one, as many as fit;
 * left gets the newest of those that did not, 0 when all did.
 */
extern size_t wm_app_list(unsigned display,uint64_t above,uint64_t*instances,size_t capacity,uint64_t*left);
extern bool wm_trust_touchpad(const wm_state*state,const ipcbus_message*message);
extern int wm_owned_window(wm_state*state,const ipcbus_message*message,uint32_t id,gui_window_manager_window*window);
extern int32_t wm_on_authorize_shell(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_authorize_touchpad(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_attach_shell(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_activate(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_minimize(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_show_modal(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_hide_modal(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_set_workarea(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_focus_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_route_input(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_migrate_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_move_window(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_freeze_input(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_placeholder(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_touchpad_route(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_enter_kiosk(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_exit_kiosk(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_choose_layout(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_split(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_set_split_ratio(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
extern int32_t wm_on_float(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata);
/* Presses and releases code for window id, which takes the keyboard focus to get it. */
	extern int wm_tap_key(wm_state*state,wm_window_ref target,uint32_t code);
extern bool wm_send_key_allowed(
	const wm_state*state,const gui_window_manager_window*window,
	int32_t caller_pid
);
extern int wm_handle_global_key(wm_state*state,const struct window_event*event);
extern int wm_manager_activate(wm_state*state,uint32_t id,bool activate_desktop);
extern int wm_manager_activate_ref(wm_state*state,wm_window_ref target,bool activate_desktop);
extern int wm_manager_restack_ref(wm_state*state,wm_window_ref target);
extern int wm_restack_frame(wm_state*state,wm_frame*frame);
extern int wm_icon_pool_get(
	const char*name,uint32_t size,struct wm_icon_info*info,int*fd
);
extern const lv_image_dsc_t*wm_icon_pool_descriptor(
	const char*name,uint32_t size
);
extern void wm_icon_pool_destroy(void);
extern int wm_snapshot_capture(
	wm_state*state,uint32_t id,uint32_t width,uint32_t height,
	wm_snapshot*snapshot
);
extern int wm_screenshot_capture(wm_state*state,wm_snapshot*snapshot);
extern void wm_sleep_ms(int milliseconds);
extern void wm_snapshot_release(wm_snapshot*snapshot);

#endif
