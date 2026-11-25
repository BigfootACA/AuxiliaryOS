/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WATCH_AMBIENT_H
#define AUXILIARYOS_GUI_WATCH_AMBIENT_H

#include<stdbool.h>
#include<stdint.h>

/* Ambient keeps a scene alive with at most one update per second. */
#define GUI_WATCH_AMBIENT_MIN_UPDATE_MS 1000U
#define GUI_WATCH_AMBIENT_DEFAULT_UPDATE_MS 60000U
#define GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_MS 600000U
#define GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_STEP 4U
#define GUI_WATCH_AMBIENT_DEFAULT_SAFE_INSET 8U

typedef struct gui_watch_ambient_policy gui_watch_ambient_policy;
typedef struct gui_watch_ambient_state gui_watch_ambient_state;
typedef struct gui_watch_ambient_event gui_watch_ambient_event;

struct gui_watch_ambient_policy{
	uint32_t width;
	uint32_t height;
	uint32_t scene_width;
	uint32_t scene_height;
	uint32_t update_period_ms;
	uint32_t movement_period_ms;
	uint32_t movement_step_px;
	uint32_t safe_inset_px;
};

struct gui_watch_ambient_event{
	bool update;
	bool moved;
	int32_t x;
	int32_t y;
	uint64_t next_update_ms;
	uint64_t next_movement_ms;
};

struct gui_watch_ambient_state{
	gui_watch_ambient_policy policy;
	uint64_t last_ms;
	uint64_t next_update_ms;
	uint64_t next_movement_ms;
	uint32_t phase;
	int32_t x;
	int32_t y;
	bool initialized;
};

/* Initialise a scene. The first tick at now emits its first frame. */
extern int gui_watch_ambient_init(
	gui_watch_ambient_state*state,const gui_watch_ambient_policy*policy,uint64_t now_ms
);
/* Advance the policy; stale clocks fail and due work is coalesced to now. */
extern int gui_watch_ambient_tick(
	gui_watch_ambient_state*state,uint64_t now_ms,gui_watch_ambient_event*event
);
/* The scene's required background, kept opaque to avoid panel leakage. */
extern uint32_t gui_watch_ambient_background_argb(void);
/* True when a point lies inside the scene's burn-in-safe placement range. */
extern bool gui_watch_ambient_position_valid(
	const gui_watch_ambient_state*state,int32_t x,int32_t y
);

#endif
