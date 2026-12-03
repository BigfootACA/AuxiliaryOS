/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_INTERACTION_DISPLAY_PRESENT_H
#define KERNEL_INTERACTION_DISPLAY_PRESENT_H

#include<kernel/interaction/display/display-frame.h>
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/interaction/display/gfx2d.h>

typedef struct display_fence display_fence;
typedef struct display_fence_callback display_fence_callback;
typedef struct gfx2d_queue gfx2d_queue;
struct display_fence_callback{
	display_fence_callback*next;
	void(*signal)(display_fence_callback*callback);
};

typedef struct display_fence_state{
	uint64_t timestamp_ns,sequence,generation;
	display_frame_source source;
	int error;
	bool complete;
}display_fence_state;

extern display_fence*display_fence_create(void);
extern void display_fence_get(display_fence*fence);
extern void display_fence_put(display_fence*fence);
extern int display_fence_get_state(display_fence*fence,display_fence_state*state);
/* Task context: -1 waits indefinitely; zero polls. Bus WaitFence is 0..1000ms. */
extern int display_fence_wait(display_fence*fence,int timeout_ms);
/* Signal exactly once; callbacks only enqueue work and may run in IRQ context. */
extern int display_fence_signal(display_fence*fence,const display_fence_state*state);
/* EALREADY means the caller must observe the already completed fence. */
extern int display_fence_add_callback(display_fence*fence,display_fence_callback*callback);
extern void display_fence_set_producer(display_fence*fence,gfx2d_queue*queue,
	uint64_t sequence);
extern bool display_fence_covers_writer(display_fence*fence,gfx2d_queue*queue,
	uint64_t sequence);

typedef struct display_present_queue display_present_queue;
typedef struct display_present display_present;

/* One two-credit FIFO per output; returned queues and fences are referenced. */
extern display_present_queue*display_present_queue_get(display_endpoint*endpoint);
extern void display_present_queue_put(display_present_queue*queue);
extern int display_present_submit(display_present_queue*queue,uint64_t generation,
	gfx_bo*bo,const area*damage,display_fence*acquire,uint64_t target_sequence,
	uint64_t cookie,display_present**present);
/* Kernel compositor submits use the same FIFO and credits without an IPC owner. */
extern int display_present_submit_scene(display_present_queue*queue,uint64_t generation,
	gfx_bo*bo,const area*damage,display_fence*acquire,uint64_t target_sequence,
	uint64_t cookie,display_present**present);
extern void display_present_get(display_present*present);
extern void display_present_put(display_present*present);
extern display_fence*display_present_fence(display_present*present,bool release);
extern uint64_t display_present_id(display_present*present);
extern uint64_t display_present_cookie(display_present*present);
extern bool display_present_missed(display_present*present);
/* Cancel only unsent work; release still waits for an outstanding producer. */
extern int display_present_cancel(display_present*present);
extern void display_present_queue_flush(display_present_queue*queue);
/* Driver has stopped all hardware reads; never call merely on a timeout.
 * Unregister refuses retained sources without this proof or present_stop. */
extern void display_present_quiesced(device*dev);

#endif
