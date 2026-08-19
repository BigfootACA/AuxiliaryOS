/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_SERIAL_VIRTIO_CONSOLE_H
#define _KERNEL_DRIVERS_SERIAL_VIRTIO_CONSOLE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>
#include"virtio-console-protocol.h"

#define VIRTIO_CONSOLE_MAX_PORTS       256U
#define VIRTIO_CONSOLE_RX_RING_SIZE    8192U
#define VIRTIO_CONSOLE_TRANSFER_SIZE   4096U
#define VIRTIO_CONSOLE_CONTROL_SIZE    256U
#define VIRTIO_CONSOLE_TTY_MAJOR       229U
#define VIRTIO_CONSOLE_TTY_COUNT       256U

typedef struct virtio_console_controller virtio_console_controller;
typedef struct virtio_console_port virtio_console_port;

struct virtio_console_port{
	virtio_console_controller*controller;
	device*backend;
	virtio_queue*input_queue;
	virtio_queue*output_queue;
	completion tx_complete;
	spinlock rx_lock;
	wait_queue rx_wait;
	uint8_t rx_ring[VIRTIO_CONSOLE_RX_RING_SIZE];
	uint8_t rx_transfer[VIRTIO_CONSOLE_TRANSFER_SIZE];
	uint8_t tx_transfer[VIRTIO_CONSOLE_TRANSFER_SIZE];
	size_t rx_head;
	size_t rx_tail;
	unsigned id;
	unsigned tty_index;
	bool active;
	bool host_open;
	bool console;
	bool input_posted;
	bool tty_registered;
};

struct virtio_console_controller{
	virtio_device*vdev;
	virtio_queue**input_queues;
	virtio_queue**output_queues;
	virtio_console_port**ports;
	virtio_queue*control_input_queue;
	virtio_queue*control_output_queue;
	completion receive_event;
	completion control_tx_complete;
	mutex control_tx_lock;
	task*worker;
	virtio_console_control control_output;
	uint8_t control_input[VIRTIO_CONSOLE_CONTROL_SIZE];
	uint32_t max_ports;
	unsigned instance;
	bool multiport;
	bool control_input_posted;
	bool stopping;
};

extern int virtio_console_wait_used(
	virtio_console_controller*controller,virtio_queue*queue,
	completion*event,void*expected,uint32_t*used
);
extern bool virtio_console_control_message_valid(const void*data,size_t length);
extern unsigned virtio_console_queue_port(uint16_t index);
extern bool virtio_console_queue_input(uint16_t index);
extern int virtio_console_port_add(virtio_console_controller*controller,unsigned id);
extern void virtio_console_port_remove(virtio_console_controller*controller,unsigned id);
extern void virtio_console_port_disconnect_all(virtio_console_controller*controller);
extern int virtio_console_port_drain_input(virtio_console_port*port);
extern void virtio_console_port_tx_wake(virtio_console_port*port);

#endif
