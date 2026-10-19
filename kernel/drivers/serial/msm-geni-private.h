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
#include"ring.h"

#define MSM_GENI_UART_START_READ     1U
#define MSM_GENI_UART_PARAM_RFR_OPEN BIT(7)
#define MSM_GENI_UART_FIFO_BYTES     4U
#define MSM_GENI_UART_FIFO_DEPTH     16U
#define MSM_GENI_UART_FIFO_MAX_DEPTH 256U

typedef struct geni_uart_desc{
	const char*name;
	bool debug;
	bool console;
	bool rfr_open;
}geni_uart_desc;

typedef struct geni_port{
	geni_se se;
	clk*extra_clocks[GENI_MAX_WRAPPER_CLOCKS];
	bool extra_clock_on[GENI_MAX_WRAPPER_CLOCKS];
	bool wrapper_clock_on[GENI_MAX_WRAPPER_CLOCKS];
	spinlock control_lock;
	spinlock rx_lock;
	wait_queue rx_event;
	serial_ring rx;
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
}geni_port;

extern int msm_geni_uart_prepare_runtime(device*dev,geni_port*port);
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

#endif
