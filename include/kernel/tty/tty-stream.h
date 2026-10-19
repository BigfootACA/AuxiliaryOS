/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TTY_STREAM_H
#define KERNEL_TTY_STREAM_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/tty/serial-config.h>

#define TTY_STREAM_NAME_MAX 256
#define TTY_RX_FIFO_MAX 65536U
#define TTY_RX_SUBSCRIBERS_MAX 64U

typedef struct tty_endpoint tty_endpoint;
typedef struct tty_rx_subscription tty_rx_subscription;
struct file;

typedef struct tty_record{
	uint64_t id;
	uint64_t backend_id;
	uint64_t generation;
	dev_t dev;
	char name[TTY_STREAM_NAME_MAX];
	char backend_name[64];
	char driver_name[64];
	bool input;
	bool output;
	bool console;
	bool connected;
}tty_record;

typedef struct tty_rx_state{
	size_t available;
	uint64_t dropped;
	bool disconnected;
}tty_rx_state;

typedef void(*tty_inventory_observer)(uint64_t generation);

/* Task-context inventory callbacks may sleep and run outside TTY locks. */
#define REGISTER_TTY_OBSERVER(_name,_callback) \
	INITDATA(tty_observer_##_name,INITDATA_TTY_OBSERVER,_callback)

/* Raw RX wake runs under the port lock: only queue/wake, never allocate or do I/O. */
typedef void(*tty_rx_wake)(void*context);

extern int tty_inventory_snapshot(tty_record*records,size_t capacity,size_t*written,size_t*total);
extern uint64_t tty_inventory_generation(void);
extern tty_endpoint*tty_endpoint_get_by_id(uint64_t id);
extern tty_endpoint*tty_endpoint_get_for_file(struct file*file);
/* A port's register window: its physical base and the backend's mapping. */
typedef struct tty_mmio_window{
	uint64_t physical;
	void*registers;
	uint64_t length;
}tty_mmio_window;
/* The endpoint whose port registers contain physical, and that window, so a
 * second user can share the port through the TTY instead of the hardware. */
extern tty_endpoint*tty_endpoint_get_by_mmio(uint64_t physical,tty_mmio_window*window);
extern tty_endpoint*tty_endpoint_ref(tty_endpoint*endpoint);
extern void tty_endpoint_put(tty_endpoint*endpoint);
extern int tty_endpoint_record_get(tty_endpoint*endpoint,tty_record*record);
extern int tty_endpoint_write(tty_endpoint*endpoint,bool nonblock,const void*data,size_t bytes,size_t*written);
extern int tty_endpoint_drain(tty_endpoint*endpoint);
/* Lends the port hardware to firmware until reclaimed; ENOTSUP if the
 * backing driver cannot step aside. */
extern int tty_endpoint_lend(tty_endpoint*endpoint,bool lent);
/* Whether the borrower of a lent port may run; output is held only then. */
extern int tty_endpoint_lent_active(tty_endpoint*endpoint,bool active);
extern int tty_endpoint_get_configuration(tty_endpoint*endpoint,serial_configuration*configuration);
extern int tty_endpoint_set_configuration(tty_endpoint*endpoint,const serial_configuration*requested,serial_configuration*actual);
extern int tty_endpoint_get_control(tty_endpoint*endpoint,uint32_t*control);
extern int tty_endpoint_set_control(tty_endpoint*endpoint,uint32_t control);
/* Wake may run before successful subscribe returns; initialize context first. */
extern int tty_rx_subscribe(tty_endpoint*endpoint,size_t capacity,tty_rx_wake wake,void*context,tty_rx_subscription**out);
extern int tty_rx_read(tty_rx_subscription*subscription,void*data,size_t capacity,size_t*read);
extern int tty_rx_reset(tty_rx_subscription*subscription);
extern int tty_rx_status(tty_rx_subscription*subscription,tty_rx_state*state);
/* Interruptible guarded wait; timeout is in milliseconds, and callers retain the subscription. */
extern int tty_rx_wait(tty_rx_subscription*subscription,uint64_t timeout_ms);
/*
 * Synchronously drains wake callbacks before freeing. The caller owns the
 * subscription and must stop its own concurrent readers before unsubscribe.
 */
extern void tty_rx_unsubscribe(tty_rx_subscription*subscription);
/*
 * Device removal calls this after publishing DEVICE_REMOVING and before
 * releasing backend data/device memory. Registration callers own their backend.
 * EBUSY retains backing ownership until receiver and active I/O have drained.
 * Disconnected endpoints/subscriptions can outlive successful backend removal.
 */
extern int tty_unregister_backend(device*backend);

#endif
