/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_INTERACTION_INPUT_VIRTIO_INPUT_H
#define _KERNEL_DRIVERS_INTERACTION_INPUT_VIRTIO_INPUT_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/interaction/input/input.h>
#include"virtio-input-protocol.h"

#define VIRTIO_INPUT_EVENT_BUFFERS 64U
#define VIRTIO_INPUT_NAME_LENGTH   128U
#define VIRTIO_INPUT_SERIAL_LENGTH 128U
#define VIRTIO_INPUT_BITMAP_BYTES  128U

typedef struct virtio_input virtio_input;
typedef struct virtio_input_status virtio_input_status;

struct virtio_input_status{
	virtio_input_event event;
	virtio_input_status*next;
};

struct virtio_input{
	virtio_device*vdev;
	input_dev input;
	virtio_queue*event_queue;
	virtio_queue*status_queue;
	completion work_ready;
	completion poll_idle;
	mutex drain_lock;
	spinlock status_lock;
	task*worker;
	virtio_input*list_next;
	virtio_input_event events[VIRTIO_INPUT_EVENT_BUFFERS];
	char name[VIRTIO_INPUT_NAME_LENGTH];
	char serial[VIRTIO_INPUT_SERIAL_LENGTH];
	char phys[64];
	virtio_input_status*status_pending;
	unsigned event_count;
	unsigned poll_refs;
	uint64_t poll_generation;
	bool stopping;
	bool worker_started;
	bool input_registered;
	bool remove_prepared;
	bool ready;
};

#endif
