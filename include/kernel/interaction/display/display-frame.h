/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_INTERACTION_DISPLAY_FRAME_H
#define KERNEL_INTERACTION_DISPLAY_FRAME_H

#include<kernel/interaction/display/display-core.h>

typedef enum display_frame_source{
	DISPLAY_FRAME_NONE,
	DISPLAY_FRAME_VBLANK,
	DISPLAY_FRAME_TE,
	DISPLAY_FRAME_SOFTWARE,
}display_frame_source;

typedef enum display_frame_event{
	DISPLAY_FRAME_GRANT,
	DISPLAY_FRAME_DONE,
	DISPLAY_FRAME_CHANGED,
	DISPLAY_FRAME_DISCONNECTED,
	DISPLAY_FRAME_TIMING_LOST,
}display_frame_event;

typedef struct display_frame_state{
	uint64_t generation,sequence,event_sequence,timestamp_ns,done_count,done_ns;
	uint64_t power_generation;
	uint32_t rate_millihz,mode_id;
	display_frame_source source;
	int error;
	bool connected,power_on;
}display_frame_state;

typedef struct display_frame_listener display_frame_listener;
struct display_frame_listener{
	display_frame_listener*next;
	struct display_frame_clock*clock;
	void(*notify)(display_frame_listener*listener,display_frame_event event,
		const display_frame_state*state,uint64_t cookie);
	void*private;
	uint64_t cookie,earliest_ns,requested_sequence,delivered_event,delivered_done,delivered_generation;
	bool pending;
};

	/* Refresh timing is expressed in millihertz. A zero rate has no interval;
	 * software-source requests are granted on demand, while hardware-source
	 * requests are rejected with EAGAIN because no pulse interval is known. */
extern int display_frame_interval_ns(uint32_t rate_millihz,uint64_t*out);
extern int display_frame_delay_ms(uint32_t rate_millihz,bool hardware,uint64_t*out);

typedef struct display_frame_stats{
	uint64_t frames_total;
	uint64_t window_frames;
	uint64_t window_ns;
	uint64_t last_frame_ns;
	uint64_t avg_frame_ns;
	uint64_t max_frame_ns;
	uint64_t jank_frames;
	uint32_t fps_millihz;
	uint32_t target_rate_millihz;
	uint64_t timestamp_ns;
}display_frame_stats;

/* Callers hold output lifetime; listeners outlive successful unlisten. */
extern int display_frame_listen(device*dev,display_frame_listener*listener);
extern void display_frame_unlisten(display_frame_listener*listener);
extern int display_frame_request(display_frame_listener*listener,uint64_t generation,
	uint64_t cookie,uint64_t earliest_ns);
extern void display_frame_cancel(display_frame_listener*listener,uint64_t cookie);
extern int display_frame_get(device*dev,display_frame_state*state);
extern int display_frame_stats_get(device*dev,display_frame_stats*stats);
/* Publish the output-specific panel/backlight power state without touching scanout. */
extern int display_frame_power_set(device*dev,bool on);
/* Notify present clients that the active output rate changed at a safe boundary. */
extern void display_frame_rate_changed(device*dev,uint32_t rate_millihz);
/* IRQ-safe; a timing pulse and completed consumption are separate inputs. */
extern void display_frame_tick(device*dev,display_frame_source source,uint64_t timestamp_ns);
extern void display_frame_done(device*dev,uint64_t timestamp_ns,int error);
extern uint64_t display_frame_now_ns(void);

#endif
