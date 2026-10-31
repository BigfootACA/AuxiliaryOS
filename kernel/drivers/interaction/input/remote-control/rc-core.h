/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Infrared remote-control device interface, modelled after Linux rc-core. */

#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_REMOTE_CONTROL_RC_CORE_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_REMOTE_CONTROL_RC_CORE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<linux/lirc.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#define RC_MAX_DURATIONS       1024U
#define RC_MAX_DURATION_US     1000000U
#define RC_MAX_FRAME_EDGES     256U
#define RC_RX_QUEUE_DEPTH      512U
#define RC_READER_QUEUE_DEPTH  256U
#define RC_PROTOCOL_MASK(_proto) (UINT64_C(1)<<(_proto))

typedef struct rc_dev rc_dev;
typedef struct rc_reader rc_reader;
typedef struct device device;

typedef struct rc_edge{
	uint32_t duration_us;
	bool pulse;
}rc_edge;

typedef struct rc_reader_event{
	union{
		uint32_t raw;
		struct lirc_scancode scan;
	};
	bool scancode;
}rc_reader_event;

struct rc_reader{
	rc_dev*rc;
	rc_reader*next;
	wait_queue wait;
	spinlock lock;
	rc_reader_event queue[RC_READER_QUEUE_DEPTH];
	uint64_t dropped;
	unsigned head;
	unsigned tail;
	bool revoked;
};

struct rc_dev{
	device*dev;
	const char*device_name;
	const char*driver_name;
	void*priv;
	/* Callbacks return zero on success or a positive errno. */
	int(*tx_ir)(rc_dev*rc,const uint32_t*durations,size_t count);
	int(*set_tx_carrier)(rc_dev*rc,uint32_t carrier_hz);
	int(*set_tx_duty_cycle)(rc_dev*rc,uint32_t duty_percent);
	int(*set_tx_mask)(rc_dev*rc,uint32_t mask);
	uint64_t protocols;
	uint32_t carrier_hz;
	uint32_t duty_percent;
	uint32_t timeout_us;
	uint32_t transmitter_mask;
	uint32_t protocol;
	uint32_t receive_mode;
	uint32_t transmit_mode;
	bool timeout_reports;
	bool can_receive;
	bool can_transmit;
	mutex lock;
	spinlock reader_lock;
	rc_reader*readers;
	spinlock rx_lock;
	rc_edge rx_queue[RC_RX_QUEUE_DEPTH];
	unsigned rx_head;
	unsigned rx_tail;
	uint64_t rx_dropped;
	work_struct rx_work;
	rc_edge frame[RC_MAX_FRAME_EDGES];
	unsigned frame_length;
	bool frame_active;
	bool rx_pending;
	struct rc_ipcbus_object*ipcbus;
	char cdev_name[32];
	unsigned index;
	unsigned open_count;
	bool registered;
	bool published;
};

extern int rc_register_device(rc_dev*rc);
extern int rc_unregister_device(rc_dev*rc);
/* Both are safe from interrupt context and defer all work to a task. */
extern int rc_rx_pulse(rc_dev*rc,uint32_t duration_us,bool pulse);
extern int rc_rx_timeout(rc_dev*rc);
extern const char*rc_protocol_name(uint32_t protocol);
extern int rc_protocol_parse(const char*name,uint32_t*protocol);
extern int rc_transmit(rc_dev*rc,const uint32_t*durations,size_t count,
	const uint32_t*carrier_hz,const uint32_t*duty_percent);
extern int rc_config_set(rc_dev*rc,uint32_t protocol,uint32_t carrier_hz,
	uint32_t duty_percent,uint32_t timeout_us,uint32_t receive_mode,
	uint32_t transmit_mode,uint32_t transmitter_mask);
extern int rc_ipcbus_connect(rc_dev*rc);
extern void rc_ipcbus_disconnect(rc_dev*rc);
extern int rc_ipcbus_path(rc_dev*rc,char*buffer,size_t size);
extern void rc_ipcbus_raw(rc_dev*rc,uint64_t sequence,uint64_t monotonic_ns,
	bool pulse,uint32_t duration_us);
extern void rc_ipcbus_scancode(rc_dev*rc,uint64_t sequence,
	uint64_t monotonic_ns,uint16_t flags,uint32_t protocol,
	uint64_t scancode,uint32_t duration_us);

#endif
