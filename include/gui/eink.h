/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_EINK_H
#define AUXILIARYOS_GUI_EINK_H

#include<stdbool.h>
#include<stdint.h>

typedef struct gui_eink_policy gui_eink_policy;
typedef struct gui_eink_state gui_eink_state;
typedef struct gui_eink_output gui_eink_output;

#define GUI_EINK_DEFAULT_REFRESH_HZ 1U
#define GUI_EINK_DEFAULT_PARTIAL_LIMIT 3U
#define GUI_EINK_DEFAULT_UPDATE_MS 120U
#define GUI_EINK_PROVIDER_GENERATION 1

struct gui_eink_policy{
	uint32_t width,height;
	uint32_t refresh_hz;
	uint32_t partial_limit;
	uint32_t update_ms;
	bool animations;
};

struct gui_eink_state{
	uint64_t submitted,completed;
	uint64_t pending_cookie;
	uint64_t pending_generation;
	uint64_t complete_ms,last_complete_ms;
	uint32_t partial_updates,full_updates;
	bool pending,pending_full;
};

/* One state machine is shared by every window submitted to an output. */
struct gui_eink_output{
	gui_eink_policy policy;
	gui_eink_state state;
	uint64_t generation;
	void*pending_owner;
	uint32_t waveform;
	uint32_t power_profile;
	int32_t temperature_millidegrees;
	bool capable;
	bool enabled;
};

extern int gui_eink_output_init(
	gui_eink_output*output,uint32_t width,uint32_t height,bool capable
);

extern int gui_eink_policy_init(
	gui_eink_policy*policy,uint32_t width,uint32_t height
);
extern bool gui_eink_full_refresh_due(
	const gui_eink_policy*policy,const gui_eink_state*state
);
extern int gui_eink_begin(
	const gui_eink_policy*policy,gui_eink_state*state,
	int32_t x,int32_t y,uint32_t width,uint32_t height,bool full,
	uint64_t frame,uint64_t now_ms
);
extern int gui_eink_complete(
	const gui_eink_policy*policy,gui_eink_state*state,uint64_t now_ms
);
extern int gui_eink_complete_event(
	const gui_eink_policy*policy,gui_eink_state*state,bool full,uint64_t now_ms
);
extern int gui_eink_note_present(
	const gui_eink_policy*policy,gui_eink_state*state,bool full,
	uint64_t frame,uint64_t now_ms
);
extern int gui_eink_can_present(
	const gui_eink_policy*policy,const gui_eink_state*state,bool full,
	uint64_t frame,uint64_t now_ms
);
extern int gui_eink_cancel(
	const gui_eink_policy*policy,gui_eink_state*state
);
extern int gui_eink_merge(
	const gui_eink_policy*policy,gui_eink_state*state
);
extern int gui_eink_retire(
	const gui_eink_policy*policy,gui_eink_state*state
);

#endif
