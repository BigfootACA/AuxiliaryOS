/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_GESTURE_H
#define AUXILIARYOS_GUI_GESTURE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/shell-prefs.h>
#include<sys/window.h>

enum wm_gesture_action{
	WM_GESTURE_NONE,
	WM_GESTURE_HOME,
	WM_GESTURE_RECENTS,
	WM_GESTURE_QUICK_PREVIOUS,
	WM_GESTURE_QUICK_NEXT,
	WM_GESTURE_BACK_BEGIN,
	WM_GESTURE_BACK_PROGRESS,
	WM_GESTURE_BACK_CANCEL,
	WM_GESTURE_BACK_COMMIT,
	WM_GESTURE_REVEAL,
	WM_GESTURE_SPLIT,
	WM_GESTURE_FLOAT,
};

enum wm_gesture_sensitivity{
	WM_GESTURE_SENSITIVITY_LOW,
	WM_GESTURE_SENSITIVITY_MEDIUM,
	WM_GESTURE_SENSITIVITY_HIGH,
};

typedef window_gesture_exclusion wm_gesture_rect;

typedef struct wm_gesture_config{
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	uint32_t edge_width_dp;
	uint32_t bottom_height_dp;
	enum wm_gesture_sensitivity sensitivity;
	shell_prefs_nav nav;
	bool immersive;
	bool handle_visible;
}wm_gesture_config;

typedef struct wm_gesture_result{
	enum wm_gesture_action action;
	uint64_t gesture;
	uint64_t revision;
	uint64_t exclusion_epoch;
	uint64_t exclusion_revision;
	uint32_t edge;
	uint32_t slot;
	uint32_t peer_slot;
	uint32_t progress_milli;
}wm_gesture_result;

#define WM_GESTURE_EXCLUSION_MAX WINDOW_GESTURE_EXCLUSION_MAX

typedef struct wm_gesture_contact{
	bool active;
	uint32_t slot;
	uint16_t source_bustype;
	uint16_t source_vendor;
	uint16_t source_product;
	uint16_t source_version;
	uint64_t source_instance;
	uint64_t source_generation;
	int64_t x;
	int64_t y;
	int64_t start_x;
	int64_t start_y;
	uint64_t down_ms;
}wm_gesture_contact;

typedef struct wm_gesture_state{
	wm_gesture_config config;
	uint64_t revision;
	wm_gesture_rect exclusions[WM_GESTURE_EXCLUSION_MAX];
	size_t exclusion_count;
	wm_gesture_contact contacts[2];
	uint32_t primary_slot;
	uint64_t next_gesture;
	uint64_t gesture;
	uint64_t reveal_until_ms;
	uint64_t exclusion_epoch;
	uint64_t exclusion_revision;
	uint64_t recents_since_ms;
	uint32_t exclusion_window_id;
	int64_t recents_x;
	int64_t recents_y;
	bool active;
	bool claimed;
	bool two_finger;
	bool top_edge;
	bool bottom_edge;
	bool side_edge;
	bool from_left;
	bool recents_armed;
	bool revealed;
}wm_gesture_state;

extern void wm_gesture_config_default(
	wm_gesture_config*config,uint32_t width,uint32_t height,uint32_t dpi
);
extern int wm_gesture_init(
	wm_gesture_state*state,const wm_gesture_config*config
);
extern int wm_gesture_set_config(
	wm_gesture_state*state,const wm_gesture_config*config
);
extern int wm_gesture_set_exclusions(
	wm_gesture_state*state,const wm_gesture_rect*rects,size_t count,
	uint64_t epoch,uint64_t revision
);
extern void wm_gesture_reset(wm_gesture_state*state);
extern int wm_gesture_feed(
	wm_gesture_state*state,const struct window_event*event,
	wm_gesture_result*result
);

/* Reusable two-finger pinch-to-zoom and pan recognizer for applications. */
typedef enum gui_pinch_phase {
	GUI_PINCH_NONE,
	GUI_PINCH_BEGIN,
	GUI_PINCH_UPDATE,
	GUI_PINCH_END,
} gui_pinch_phase;

typedef struct gui_pinch_contact {
	bool active;
	uint32_t slot;
	int64_t x;
	int64_t y;
} gui_pinch_contact;

typedef struct gui_pinch_state {
	gui_pinch_contact contacts[2];
	bool active;
	double start_distance;
	double last_distance;
	int64_t last_center_x;
	int64_t last_center_y;
} gui_pinch_state;

typedef struct gui_pinch_result {
	gui_pinch_phase phase;
	double scale;
	double delta_scale;
	int64_t center_x;
	int64_t center_y;
	int64_t delta_x;
	int64_t delta_y;
} gui_pinch_result;

extern void gui_pinch_init(gui_pinch_state *state);
extern void gui_pinch_reset(gui_pinch_state *state);
extern bool gui_pinch_feed(
	struct gui_pinch_state *state, const struct window_event *event,
	struct gui_pinch_result *result
);

#endif
