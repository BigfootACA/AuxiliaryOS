/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Common state for the emulated serial ports.  The register models stay
 * separate; this is the bounded FIFO pair and the cancellable host side.
 */
#ifndef KERNEL_VIRT_DEVICES_SERIAL_PRIVATE_H
#define KERNEL_VIRT_DEVICES_SERIAL_PRIVATE_H

#include<kernel/virt/device.h>
#include<kernel/virt/console.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/sync.h>
#include<poll.h>

#define VIRT_UART_FIFO 16U

typedef struct virt_uart virt_uart;

typedef struct virt_uart_options{
	uint64_t clock_hz;
	uint64_t baud;
	unsigned reg_shift;
	unsigned io_width;
}virt_uart_options;

typedef struct virt_uart_backend{
	file*input;
	file*output;
	virt_console*console;
	bool null;
}virt_uart_backend;

typedef struct virt_uart_ops{
	/* Called with the UART lock held by reset. */
	void(*reset)(virt_uart*);
	/* The model's current interrupt level, also with the lock held. */
	bool(*irq_level)(virt_uart*);
	/* Time from the last received byte to the receive timeout. */
	uint64_t(*timeout_ns)(virt_uart*);
}virt_uart_ops;

struct virt_uart{
	virt_device*dev;
	const virt_uart_ops*ops;
	virt_uart_backend backend;
	virt_uart_options options;
	spinlock lock;
	uint8_t rx[VIRT_UART_FIFO];
	uint8_t tx[VIRT_UART_FIFO];
	size_t rx_head,rx_count;
	size_t tx_head,tx_count;
	/* How much of tx is being written out, or 0 once the guest emptied it meanwhile. */
	size_t tx_sending;
	unsigned rx_limit,tx_limit;
	uint64_t last_rx_ns;
	uint64_t rx_bytes,tx_bytes;
	uint64_t rx_dropped,tx_dropped;
	uint64_t tx_busy;
	bool rx_enabled,tx_enabled;
	bool rx_timeout_latched;
	bool rx_eof;
	bool stopping,stopped;
	bool failed;
	int error;
	delayed_work work;
};

extern int virt_uart_parse_backend(const virt_device_open*open,
	virt_uart_backend*backend);
extern void virt_uart_put_backend(virt_uart_backend*backend);
extern int virt_uart_parse_options(const virt_device_open*open,bool ns16550,
	virt_uart_options*options);
extern void virt_uart_init(virt_uart*uart,const virt_uart_ops*ops,
	const virt_uart_options*options,const virt_uart_backend*backend);
extern void virt_uart_quiesce(virt_uart*uart);
extern void virt_uart_destroy(virt_uart*uart);
extern void virt_uart_reset(virt_uart*uart);
extern void virt_uart_kick(virt_uart*uart);
extern void virt_uart_update_irq(virt_uart*uart);
/* The lock must be held.  Newest bytes are dropped when it is full. */
extern size_t virt_uart_rx_push_locked(virt_uart*uart,const uint8_t*data,
	size_t len);
extern size_t virt_uart_rx_pop_locked(virt_uart*uart,uint8_t*dst,size_t len);
extern size_t virt_uart_tx_push_locked(virt_uart*uart,const uint8_t*data,
	size_t len);
extern void virt_uart_tx_clear_locked(virt_uart*uart);
extern bool virt_uart_tx_full_locked(virt_uart*uart);
#ifdef CONFIG_SELFTEST
/* Runs in the work after it wrote to the backend, without the lock. */
extern void(*virt_uart_test_written)(void);
#endif
extern unsigned virt_uart_tx_count_locked(virt_uart*uart);
extern unsigned virt_uart_rx_count_locked(virt_uart*uart);
extern bool virt_uart_rx_timeout_locked(virt_uart*uart);

#endif
