/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INTERACTION_INPUT_STREAM_H
#define KERNEL_INTERACTION_INPUT_STREAM_H

#include<kernel/interaction/input/input.h>
#include<kernel/core/initdata.h>

#define INPUT_STREAM_NAME_MAX 128U
#define INPUT_STREAM_CAPACITY_MAX 65536U
#define INPUT_STREAM_SUBSCRIBERS_MAX 64U

typedef struct input_endpoint input_endpoint;
typedef struct input_subscription input_subscription;

typedef struct input_record{
	uint64_t id;
	uint64_t generation;
	char name[INPUT_STREAM_NAME_MAX];
	char phys[INPUT_STREAM_NAME_MAX];
	char uniq[INPUT_STREAM_NAME_MAX];
	input_id identity;
	input_device_kind kind;
	uint32_t ime_roles;
	uint32_t properties;
	uint64_t evbit[INPUT_BITMAP_WORDS(EV_MAX)];
	uint64_t keybit[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t relbit[INPUT_BITMAP_WORDS(REL_MAX)];
	uint64_t absbit[INPUT_BITMAP_WORDS(ABS_MAX)];
	uint64_t ledbit[INPUT_BITMAP_WORDS(LED_MAX)];
	input_absinfo absinfo[ABS_MAX+1];
	unsigned mt_slot_count;
	bool connected;
}input_record;

typedef struct input_stream_state{
	uint64_t keys[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t leds[INPUT_BITMAP_WORDS(LED_MAX)];
	int32_t absolute[ABS_MAX+1];
	unsigned mt_slot_count;
	unsigned mt_slot;
	int mt_tracking_id[INPUT_MT_MAX_SLOTS];
	int mt_values[INPUT_MT_MAX_SLOTS][INPUT_MT_VALUE_COUNT];
	/* Next original event sequence, sampled atomically with the future subscription cursor. */
	uint64_t sequence;
	bool disconnected;
}input_stream_state;

typedef struct input_subscription_status{
	size_t available;
	uint64_t dropped;
	bool disconnected;
}input_subscription_status;

typedef void(*input_inventory_observer)(uint64_t generation);

/* Registration/removal observers run in task context outside all input locks. */
#define REGISTER_INPUT_OBSERVER(_name,_callback) \
	INITDATA(input_observer_##_name,INITDATA_INPUT_OBSERVER,_callback)

/*
 * Wake runs synchronously under the publication lock, possibly in IRQ context.
 * Only queue/wake: never allocate, sleep, perform I/O or reenter input/inventory/stream APIs.
 * Initialize context before subscribe; wake may run before successful subscribe returns.
 */
typedef void(*input_stream_wake)(void*context);

struct ipcbus_kcall;
/* Whether the caller may inject: kernel, input services, the input group or full admin. */
extern bool input_inject_authorized(const struct ipcbus_kcall*call);
extern uint64_t input_inventory_generation(void);
extern int input_inventory_snapshot(input_record*records,size_t capacity,size_t*written,size_t*total);
extern input_endpoint*input_endpoint_get_by_id(uint64_t id);
extern input_endpoint*input_endpoint_ref(input_endpoint*endpoint);
extern void input_endpoint_put(input_endpoint*endpoint);
/* A held device reference; NULL once the hardware has gone. */
extern input_dev*input_endpoint_device(input_endpoint*endpoint);
/* Whether this endpoint still backs dev, without pinning the device. */
extern bool input_endpoint_is_device(input_endpoint*endpoint,input_dev*dev);
/* Metadata remains readable after unplug; no endpoint reference pins hardware. */
extern int input_endpoint_record_get(input_endpoint*endpoint,input_record*record);
/* Publish live attachment eligibility without changing endpoint identity. */
extern void input_stream_set_attached(input_dev*dev,bool attached);
extern int input_endpoint_state_get(input_endpoint*endpoint,input_stream_state*state);
extern int input_endpoint_output(input_endpoint*endpoint,unsigned type,unsigned code,int value);
extern int input_stream_subscribe(
	input_endpoint*endpoint,size_t capacity,input_stream_wake wake,void*context,
	input_subscription**out,input_stream_state*initial_state
);
/* Only completed SYN_REPORT frames are available. Reads may split an already completed frame. */
extern int input_stream_read(input_subscription*subscription,input_event_data*events,size_t capacity,size_t*read);
extern int input_stream_status(input_subscription*subscription,input_subscription_status*status);
/*
 * After SYN_DROPPED, reset atomically snapshots real state and drops pending
 * input for the selected event types. UINT32_MAX selects every type.
 */
extern int input_stream_reset(input_subscription*subscription,uint32_t types,
	input_stream_state*state_out);
/* Interruptible guarded wait. Zero timeout checks readiness; caller retains subscription. */
extern int input_stream_wait(input_subscription*subscription,uint64_t timeout_ms);
/* Stops/drains synchronous wakes; caller must first stop its concurrent readers/waiters. */
extern void input_stream_unsubscribe(input_subscription*subscription);

#endif
