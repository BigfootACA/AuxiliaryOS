/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SERIAL_MSM_GENI_PRIVATE_H
#define KERNEL_DRIVERS_SERIAL_MSM_GENI_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/serial-config.h>
#include"ring.h"

#define MSM_GENI_UART_START_READ     1U
#define MSM_GENI_UART_PARAM_RFR_OPEN BIT(7)
#define MSM_GENI_UART_FIFO_BYTES     4U
#define MSM_GENI_UART_FIFO_DEPTH     16U
#define MSM_GENI_UART_FIFO_MAX_DEPTH 256U
#define MSM_GENI_RX_DMA_SIZE         2048U
#define MSM_GENI_TX_DMA_MIN          64U
#define MSM_GENI_DMA_TIMEOUT_MS      20U

typedef struct geni_uart_desc{
	const char*name;
	bool debug;
	bool console;
	bool rfr_open;
	geni_se_xfer_mode mode;
}geni_uart_desc;

typedef struct geni_port geni_port;
typedef struct geni_uart_dma_ops geni_uart_dma_ops;

typedef struct geni_buffer{
	uint8_t*data;
	uint32_t head,tail;
	unsigned size;
}geni_buffer;

static inline unsigned geni_buffer_count(const geni_buffer*b){return b->head-b->tail;}
static inline bool geni_buffer_put(geni_buffer*b,uint8_t value){
	if(geni_buffer_count(b)==b->size)return false;
	b->data[b->head++&(b->size-1)]=value;
	return true;
}
static inline uint8_t geni_buffer_get(geni_buffer*b){
	assert(geni_buffer_count(b));
	return b->data[b->tail++&(b->size-1)];
}

struct geni_port{
	geni_se se;
	clk*extra_clocks[GENI_MAX_WRAPPER_CLOCKS];
	bool extra_clock_on[GENI_MAX_WRAPPER_CLOCKS];
	bool wrapper_clock_on[GENI_MAX_WRAPPER_CLOCKS];
	spinlock control_lock;
	spinlock rx_lock;
	wait_queue rx_event;
	serial_ring rx;
	mutex tx_write_lock;
	mutex configuration_lock;
	struct serdev_controller*serdev;
	delayed_work receive_work;
	geni_buffer rx_buffer,tx_buffer;
	unsigned baud_rate,tx_remaining;
	unsigned rx_overruns;
	unsigned rx_parity_errors;
	unsigned rx_breaks;
	uint8_t*rx_dma_buf;
	dma_addr_t rx_dma_addr;
	size_t rx_dma_size;
	unsigned tx_dma_generation;
	uint32_t tx_dma_status;
	const geni_uart_dma_ops*dma_ops;
	void*dma_data;
	bool dma_mode;
	bool dma_capable;
	bool rx_dma_active;
	bool tx_dma_active;
	int io_error;
	bool io_active,tx_active,flow,rts,rx_throttled,changing;
	uint64_t runtime_retry_at;
	uint64_t irq_retry_at;
	uint32_t clock_config;
	unsigned clock_index;
	unsigned tx_fifo_depth;
	unsigned rx_fifo_depth;
	unsigned irq;
	irq_type irq_type;
	bool resources_on;
	bool se_clock_on;
	/* The QUP interconnect paths are held, and voted while resources are on. */
	bool icc_ready;
	bool icc_on;
	bool early_configured;
	bool pinctrl_ready;
	bool runtime_setup;
	bool runtime_ready;
	bool rfr_open;
	bool rx_recovering;
	bool rx_events_enabled;
	bool rx_poll_fallback_reported;
	bool irq_claimed;
	bool irq_armed;
	int runtime_error;
	int irq_error;
	/* Lent to firmware: no RX or reconfiguration; output is held back while
	 * the borrower is active, sent politely while it is stopped. */
	bool lent;
	bool borrower_active;
	uint8_t*held;
	size_t held_length;
	size_t held_dropped;
	uint32_t lent_clock[3];
};

struct geni_uart_dma_ops{
	int(*alloc_rx)(geni_port*port,size_t size,uint8_t**cpu,dma_addr_t*address);
	void(*free_rx)(geni_port*port,size_t size,void*cpu,dma_addr_t address);
	void(*sync_rx)(geni_port*port,dma_addr_t address,size_t size,dma_direction dir);
	int(*map_tx)(geni_port*port,void*buffer,size_t length,dma_addr_t*address);
	void(*unmap_tx)(geni_port*port,dma_addr_t address,size_t length);
};

extern bool msm_geni_uart_dma_enabled(
	const geni_uart_desc*desc,bool early,bool console
);
extern bool msm_geni_uart_fifo_required(const geni_port*port);
extern bool msm_geni_uart_setup_tx(geni_port*port,uint32_t length);
extern bool msm_geni_uart_cancel_tx(geni_port*port);
extern int msm_geni_uart_prepare_runtime(device*dev,geni_port*port);
extern int msm_geni_uart_dma_init(geni_port*port);
extern void msm_geni_uart_dma_release(geni_port*port);
extern int msm_geni_uart_dma_start_rx(geni_port*port);
extern void msm_geni_uart_dma_stop_rx(geni_port*port,bool flush);
extern bool msm_geni_uart_dma_service_rx_locked(geni_port*port,bool*wake);
extern bool msm_geni_uart_dma_service_tx_locked(geni_port*port,bool*wake);
extern int msm_geni_uart_dma_tx(
	geni_port*port,uint8_t*buffer,size_t length,size_t*completed
);
extern int msm_geni_uart_prepare_resources(geni_port*port);
extern void msm_geni_uart_release_resources(geni_port*port);
extern bool msm_geni_uart_abort_rx(geni_port*port);
extern void msm_geni_uart_irq_quiesce(geni_port*port);
extern void msm_geni_uart_rx_events_enable(geni_port*port);
extern void msm_geni_uart_runtime_init(geni_port*port);
extern void msm_geni_uart_runtime_remove(geni_port*port);
extern void msm_geni_uart_rx_reset(geni_port*port);
extern int msm_geni_uart_rx_wait(device*dev,bool nonblock);
extern int msm_geni_uart_rx_event_wait(device*dev,bool nonblock);
extern void msm_geni_uart_rx_event_cancel(device*dev);
extern int msm_geni_uart_getc(device*dev,bool nonblock,uint8_t*character);
extern bool msm_geni_uart_irq_start(geni_port*port);
extern int msm_geni_uart_serdev_add(geni_port*port);
/*
 * After setup: reserve the UART's tty name in both modes, then make it a
 * serdev controller when it has children or a legacy rule names it. When
 * that fails before any client exists, it stays a tty, root's only. It fails
 * when a serdev UART gets no name, or another controller owns the host.
 */
extern int msm_geni_uart_attach(geni_port*port);
extern int msm_geni_uart_serdev_remove(geni_port*port);
extern int msm_geni_uart_start_io(geni_port*port);
extern int msm_geni_uart_stop_io(geni_port*port);
extern bool msm_geni_uart_service_tx_locked(geni_port*port,bool*wake);
extern bool msm_geni_uart_store_rx_locked(geni_port*port,uint8_t value);
extern void msm_geni_uart_update_rfr_locked(geni_port*port);
extern int msm_geni_uart_set_baud(geni_port*port,unsigned baud);
bool msm_geni_uart_state_ready(device *dev);
extern int msm_geni_uart_get_configuration(device*dev,serial_configuration*configuration);
extern int msm_geni_uart_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual);
extern int msm_geni_uart_get_control(device*dev,uint32_t*control);
extern int msm_geni_uart_set_control(device*dev,uint32_t control);

#endif
