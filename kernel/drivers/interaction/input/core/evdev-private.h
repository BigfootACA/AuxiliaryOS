/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_INTERACTION_INPUT_CORE_EVDEV_PRIVATE_H
#define _KERNEL_DRIVERS_INTERACTION_INPUT_CORE_EVDEV_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<time.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/interaction/input/evdev.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/sync.h>
#include<kernel/task/poll.h>

#define EVDEV_MAJOR 13
#define EVDEV_CLIENT_QUEUE_LEN 128U

typedef struct evdev_client evdev_client;
typedef struct evdev_device evdev_device;

struct evdev_client{
	evdev_device*device;
	evdev_client*next;
	spinlock lock;
	/* Serializes writes/FF mutations with revoke and close. */
	mutex operation_lock;
	wait_queue wait;
	evdev_event events[EVDEV_CLIENT_QUEUE_LEN];
	unsigned tail;
	unsigned count;
	unsigned ready_count;
	/* A consumed frame prefix still needs its final SYN_REPORT after state filtering. */
	bool frame_started;
	uint64_t dropped_events;
	uint64_t*masks[EV_CNT];
	clockid_t clock_id;
	bool clock_available;
	bool revoked;
	bool disconnected;
};

struct evdev_device{
	spinlock lock;
	input_dev*input;
	evdev_client*clients;
	evdev_client*grab;
	unsigned index;
	unsigned refs;
	char name[32];
	bool registered;
	bool disconnected;
};

/* evdev is exposed only for real devices; virtual injectors stay on IPCBUS. */
static inline bool evdev_input_mutable(const input_dev*input){
	return input&&input->virtual_touch;
}

extern input_handler evdev_handler;
extern evdev_device*evdev_device_get(evdev_device*device);
extern void evdev_device_put(evdev_device*device);
extern bool evdev_client_queue_locked(evdev_client*client,const evdev_event*event);
extern size_t evdev_client_read_locked(evdev_client*client,evdev_event*events,size_t count);
extern void evdev_client_flush_type_locked(evdev_client*client,unsigned type);
extern void evdev_client_queue_dropped_locked(evdev_client*client,const evdev_event*dropped);
extern void evdev_event_init(
	evdev_client*client,evdev_event*event,unsigned type,unsigned code,int value
);
extern int evdev_event_init_clock(
	clockid_t clock,evdev_event*event,unsigned type,unsigned code,int value
);
extern evdev_event evdev_client_clock_event_locked(
	const evdev_client*client,const evdev_event*monotonic,
	const evdev_event*realtime,const evdev_event*boottime
);
extern unsigned evdev_mask_count(unsigned type);
extern bool evdev_client_event_allowed_locked(evdev_client*client,unsigned type,unsigned code);
extern int evdev_client_set_clock(evdev_client*client,clockid_t clock);
extern int evdev_client_set_grab(evdev_client*client,bool grab);
extern int evdev_client_revoke(evdev_client*client,uint64_t value);
extern int evdev_ioctl(file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result);

#endif
