/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SERIAL_MSM_UARTDM_H
#define KERNEL_DRIVERS_SERIAL_MSM_UARTDM_H

#include<stdint.h>

typedef struct uartdm_layout{
	const char*name;
	uint32_t tx_fifo;
	uint32_t rx_fifo;
	uint32_t status;
	uint32_t interrupt;
	uint32_t tx_count;
}uartdm_layout;

#endif
