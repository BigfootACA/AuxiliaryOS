/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_EHCI_H
#define _KERNEL_DRIVERS_USB_HOST_EHCI_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include<kernel/usb/usb.h>
#include"hcd-platform.h"

#define EHCI_MAX_ROOT_PORTS 15
#define EHCI_PERIODIC_FRAMES 1024

#define EHCI_CMD_RUN                 BIT(0)
#define EHCI_CMD_RESET               BIT(1)
#define EHCI_CMD_PERIODIC_ENABLE     BIT(4)
#define EHCI_CMD_ASYNC_ENABLE        BIT(5)
#define EHCI_STS_USB_INTERRUPT       BIT(0)
#define EHCI_STS_USB_ERROR           BIT(1)
#define EHCI_STS_PORT_CHANGE         BIT(2)
#define EHCI_STS_FATAL               BIT(4)
#define EHCI_STS_IRQ_MASK            (EHCI_STS_USB_INTERRUPT|\
	EHCI_STS_USB_ERROR|EHCI_STS_PORT_CHANGE|EHCI_STS_FATAL)
#define EHCI_STS_HALTED              BIT(12)
#define EHCI_STS_PERIODIC            BIT(14)
#define EHCI_STS_ASYNC               BIT(15)
#define EHCI_CONFIGURED_FLAG         BIT(0)

#define EHCI_PORT_CONNECT            BIT(0)
#define EHCI_PORT_CONNECT_CHANGE     BIT(1)
#define EHCI_PORT_ENABLE             BIT(2)
#define EHCI_PORT_ENABLE_CHANGE      BIT(3)
#define EHCI_PORT_OVERCURRENT_CHANGE BIT(5)
#define EHCI_PORT_RESET              BIT(8)
#define EHCI_PORT_LINE_STATUS        (3U<<10)
#define EHCI_PORT_POWER              BIT(12)
#define EHCI_PORT_OWNER              BIT(13)
#define EHCI_PORT_SPEED_MASK         (3U<<26)
#define EHCI_PORT_SPEED_LOW          (1U<<26)
#define EHCI_PORT_SPEED_HIGH         (2U<<26)
#define EHCI_PORT_CHANGE_MASK        (EHCI_PORT_CONNECT_CHANGE|\
	EHCI_PORT_ENABLE_CHANGE|EHCI_PORT_OVERCURRENT_CHANGE)
#define EHCI_PORT_NEUTRAL(value)     ((value)&~EHCI_PORT_CHANGE_MASK)

#define EHCI_LINK_END                1U
#define EHCI_LINK_ITD                0U
#define EHCI_LINK_QH                 2U
#define EHCI_LINK_SITD               4U
#define EHCI_QH_HEAD                 BIT(15)
#define EHCI_QH_TOGGLE_CONTROL       BIT(14)
#define EHCI_QH_CONTROL_ENDPOINT     BIT(27)
#define EHCI_QH_SPEED_LOW            (1U<<12)
#define EHCI_QH_SPEED_HIGH           (2U<<12)

#define EHCI_QTD_TOGGLE              BIT(31)
#define EHCI_QTD_IOC                 BIT(15)
#define EHCI_QTD_ACTIVE              BIT(7)
#define EHCI_QTD_HALTED              BIT(6)
#define EHCI_QTD_DATA_BUFFER_ERROR   BIT(5)
#define EHCI_QTD_BABBLE              BIT(4)
#define EHCI_QTD_TRANSACTION_ERROR   BIT(3)
#define EHCI_QTD_MISSED_MICROFRAME   BIT(2)
#define EHCI_QTD_PID_OUT             0U
#define EHCI_QTD_PID_IN              1U
#define EHCI_QTD_PID_SETUP           2U

typedef struct ehci_qtd{
	uint32_t next;
	uint32_t alternate;
	uint32_t token;
	uint32_t buffer[5];
	uint32_t buffer_hi[5];
}__attribute__((aligned(32)))ehci_qtd;

typedef struct ehci_qh{
	uint32_t next;
	uint32_t info1;
	uint32_t info2;
	uint32_t current;
	uint32_t qtd_next;
	uint32_t alternate;
	uint32_t token;
	uint32_t buffer[5];
	uint32_t buffer_hi[5];
}__attribute__((aligned(32)))ehci_qh;

typedef struct ehci_itd{
	uint32_t next;
	uint32_t transaction[8];
	uint32_t buffer[7];
	uint32_t buffer_hi[7];
}__attribute__((aligned(32)))ehci_itd;

typedef struct ehci_sitd{
	uint32_t next;
	uint32_t fullspeed_ep;
	uint32_t uframe;
	uint32_t results;
	uint32_t buffer[2];
	uint32_t backpointer;
	uint32_t buffer_hi[2];
}__attribute__((aligned(32)))ehci_sitd;

typedef struct ehci_device_state{
	uint16_t toggle[2];
}ehci_device_state;

typedef struct ehci_io{
	uint32_t(*read32)(void*context,volatile void*address);
	void(*write32)(void*context,volatile void*address,uint32_t value);
	void*context;
}ehci_io;

typedef struct ehci_controller{
	usb_hcd hcd;
	device*dev;
	pci_dev*pdev;
	uint8_t*base;
	uint8_t*op;
	size_t length;
	ehci_io io;
	int(*reset_done)(struct ehci_controller*ehci);
	uint32_t hcs_params;
	uint32_t hcc_params;
	uint16_t version;
	unsigned max_ports;
	ehci_qh*async_head;
	dma_addr_t async_dma;
	ehci_qh*dummy;
	dma_addr_t dummy_dma;
	uint32_t*periodic;
	dma_addr_t periodic_dma;
	uint32_t segment;
	void*quarantine_schedule;
	void*quarantine_buffer;
	dma_addr_t quarantine_schedule_dma;
	dma_addr_t quarantine_buffer_dma;
	size_t quarantine_schedule_size;
	size_t quarantine_buffer_size;
	usb_hcd_resources resources;
	usb_hcd_irq irq;
	bool running;
	bool dma_quiesced;
	bool irq_ready;
	bool platform_resources;
	bool pci_enabled;
	bool big_endian_mmio;
	bool big_endian_desc;
	bool force_31bit_dma;
	bool has_tt;
	bool use_dummy_qh;
	bool frame_index_bug;
	bool is_aspeed;
	bool quark;
}ehci_controller;

extern int ehci_controller_init(
	ehci_controller*ehci,device*dev,pci_dev*pdev,void*base,size_t length,const char*name,
	bool big_endian_mmio,bool big_endian_desc,bool has_tt,bool is_aspeed,
	int(*reset_done)(ehci_controller*ehci),const ehci_io*io
);
extern int ehci_controller_destroy(ehci_controller*ehci);
extern int ehci_scan_ports(ehci_controller*ehci);

#endif
