/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_OHCI_H
#define _KERNEL_DRIVERS_USB_HOST_OHCI_H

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

#define OHCI_MAX_ROOT_PORTS 15
#define OHCI_PERIODIC_SLOTS 32

#define OHCI_CONTROL_PERIODIC_ENABLE BIT(2)
#define OHCI_CONTROL_ISO_ENABLE      BIT(3)
#define OHCI_CONTROL_CONTROL_ENABLE  BIT(4)
#define OHCI_CONTROL_BULK_ENABLE     BIT(5)
#define OHCI_CONTROL_STATE_MASK      (3U<<6)
#define OHCI_CONTROL_RESET           (0U<<6)
#define OHCI_CONTROL_RESUME          (1U<<6)
#define OHCI_CONTROL_OPERATIONAL     (2U<<6)
#define OHCI_CONTROL_SUSPEND         (3U<<6)
#define OHCI_CONTROL_IR              BIT(8)
#define OHCI_CONTROL_RWC             BIT(9)

#define OHCI_COMMAND_RESET           BIT(0)
#define OHCI_COMMAND_CONTROL_FILLED  BIT(1)
#define OHCI_COMMAND_BULK_FILLED     BIT(2)
#define OHCI_COMMAND_OWNERSHIP       BIT(3)

#define OHCI_INTERRUPT_DONE_HEAD     BIT(1)
#define OHCI_INTERRUPT_RESUME        BIT(3)
#define OHCI_INTERRUPT_FATAL         BIT(4)
#define OHCI_INTERRUPT_ROOT_HUB      BIT(6)
#define OHCI_INTERRUPT_MASTER        BIT(31)
#define OHCI_INTERRUPT_EVENTS        (OHCI_INTERRUPT_DONE_HEAD|\
	OHCI_INTERRUPT_RESUME|OHCI_INTERRUPT_FATAL|OHCI_INTERRUPT_ROOT_HUB)

#define OHCI_ED_HALTED               BIT(0)
#define OHCI_ED_CARRY                BIT(1)
#define OHCI_ED_DIRECTION_OUT        (1U<<11)
#define OHCI_ED_DIRECTION_IN         (2U<<11)
#define OHCI_ED_LOW_SPEED            BIT(13)
#define OHCI_ED_SKIP                 BIT(14)
#define OHCI_ED_ISO                  BIT(15)

#define OHCI_TD_CC_NOT_ACCESSED      (0xfU<<28)
#define OHCI_TD_DELAY_INTERRUPT(n)   (((uint32_t)(n)&7U)<<21)
#define OHCI_TD_TOGGLE_DATA0         (2U<<24)
#define OHCI_TD_TOGGLE_DATA1         (3U<<24)
#define OHCI_TD_DIRECTION_SETUP      (0U<<19)
#define OHCI_TD_DIRECTION_OUT        (1U<<19)
#define OHCI_TD_DIRECTION_IN         (2U<<19)
#define OHCI_TD_ROUNDING             BIT(18)

#define OHCI_ITD_PSW_NOT_ACCESSED    (0xeU<<12)
#define OHCI_ITD_PSW_CC(psw)         (((psw)>>12)&0xfU)
#define OHCI_ITD_PSW_LENGTH(psw)     ((psw)&0x3ffU)

#define OHCI_PORT_CONNECT            BIT(0)
#define OHCI_PORT_ENABLE             BIT(1)
#define OHCI_PORT_RESET              BIT(4)
#define OHCI_PORT_POWER              BIT(8)
#define OHCI_PORT_LOW_SPEED          BIT(9)
#define OHCI_PORT_CONNECT_CHANGE     BIT(16)
#define OHCI_PORT_ENABLE_CHANGE      BIT(17)
#define OHCI_PORT_SUSPEND_CHANGE     BIT(18)
#define OHCI_PORT_OVERCURRENT_CHANGE BIT(19)
#define OHCI_PORT_RESET_CHANGE       BIT(20)
#define OHCI_PORT_CHANGE_MASK        (OHCI_PORT_CONNECT_CHANGE|\
	OHCI_PORT_ENABLE_CHANGE|OHCI_PORT_SUSPEND_CHANGE|\
	OHCI_PORT_OVERCURRENT_CHANGE|OHCI_PORT_RESET_CHANGE)

typedef struct ohci_ed{
	uint32_t info;
	uint32_t tail;
	uint32_t head;
	uint32_t next;
}__attribute__((aligned(16)))ohci_ed;

typedef struct ohci_td{
	uint32_t info;
	uint32_t cbp;
	uint32_t next;
	uint32_t be;
	uint16_t psw[2];
}__attribute__((aligned(32)))ohci_td;

typedef struct ohci_hcca{
	uint32_t interrupt_table[OHCI_PERIODIC_SLOTS];
	uint32_t frame_number;
	uint32_t done_head;
	uint8_t reserved[120];
}__attribute__((aligned(256)))ohci_hcca;

static_assert(sizeof(ohci_hcca)==256,"OHCI HCCA size mismatch");

typedef struct ohci_device_state{
	uint16_t toggle[2];
}ohci_device_state;

typedef struct ohci_controller{
	usb_hcd hcd;
	device*dev;
	pci_dev*pdev;
	uint8_t*base;
	size_t length;
	uint8_t revision;
	unsigned max_ports;
	ohci_hcca*hcca;
	dma_addr_t hcca_dma;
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
	bool no_big_frame_no;
	bool remote_wakeup_connected;
	bool amd756;
}ohci_controller;

extern int ohci_controller_init(
	ohci_controller*ohci,device*dev,pci_dev*pdev,void*base,size_t length,const char*name,
	bool big_endian_mmio,bool big_endian_desc,bool no_big_frame_no,unsigned port_override,bool remote_wakeup_connected
);
extern int ohci_controller_destroy(ohci_controller*ohci);
extern int ohci_scan_ports(ohci_controller*ohci);

#endif
