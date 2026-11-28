/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INPUT_STREAM_PRIVATE_H
#define KERNEL_INPUT_STREAM_PRIVATE_H

#include<kernel/interaction/input/input-stream.h>

struct input_subscription{
	input_endpoint*endpoint;
	input_subscription*next;
	input_stream_wake wake;
	void*context;
	input_event_data*events;
	size_t capacity;
	size_t head;
	size_t count;
	size_t available;
	uint64_t dropped;
	bool overflowing;
	wait_queue ready;
};

struct input_endpoint{
	/* Publication takes dev->event_lock then this lock; it never takes the registry lock. */
	spinlock lock;
	unsigned references;
	unsigned subscriber_count;
	input_subscription*subscribers;
	input_endpoint*next;
	/* Backing is protected only by inventory lock; output pins it before dropping that lock. */
	input_dev*backing;
	input_record record;
	input_stream_state state;
	uint64_t timestamp_ms;
	bool paused;
	bool published;
	bool detached;
};

extern input_endpoint*input_stream_prepare(void);
extern void input_stream_bind_locked(input_dev*dev,input_endpoint*endpoint);
extern int input_stream_register(input_endpoint*endpoint);
extern void input_stream_unregister(input_endpoint*endpoint);
extern void input_stream_set_attached(input_dev*dev,bool attached);
extern void input_stream_publish_locked(input_dev*dev,const input_event_data*event);
extern void input_stream_disconnect_locked(input_dev*dev);
extern void input_stream_grab_locked(input_dev*dev,bool paused);
extern void input_stream_signal_locked(input_subscription*subscription);
extern void input_stream_resync_locked(input_subscription*subscription,uint64_t timestamp,uint64_t sequence);

#endif
