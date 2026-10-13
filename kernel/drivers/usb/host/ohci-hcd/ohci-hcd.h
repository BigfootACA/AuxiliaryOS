/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * OHCI HCD private interfaces shared by independent translation units
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_OHCI_HCD_H
#define _KERNEL_DRIVERS_USB_HOST_OHCI_HCD_H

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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/mmio.h>
#include<kernel/usb/usb.h>
#include"../ohci.h"

#define OHCI_REG_REVISION              0x00
#define OHCI_REG_CONTROL               0x04
#define OHCI_REG_COMMAND               0x08
#define OHCI_REG_INTERRUPT_STATUS      0x0c
#define OHCI_REG_INTERRUPT_ENABLE      0x10
#define OHCI_REG_INTERRUPT_DISABLE     0x14
#define OHCI_REG_HCCA                  0x18
#define OHCI_REG_CONTROL_HEAD          0x20
#define OHCI_REG_CONTROL_CURRENT       0x24
#define OHCI_REG_BULK_HEAD             0x28
#define OHCI_REG_BULK_CURRENT          0x2c
#define OHCI_REG_DONE_HEAD             0x30
#define OHCI_REG_FRAME_INTERVAL        0x34
#define OHCI_REG_PERIODIC_START        0x40
#define OHCI_REG_LOW_SPEED_THRESHOLD   0x44
#define OHCI_REG_RH_DESCRIPTOR_A       0x48
#define OHCI_REG_RH_STATUS             0x50
#define OHCI_REG_RH_PORT(n)            (0x54U+((n)-1U)*4U)

#define OHCI_FRAME_INTERVAL            0x2edfU
#define OHCI_LOW_SPEED_THRESHOLD       0x0628U
#define OHCI_RH_POWER_SWITCH_MODE      BIT(8)
#define OHCI_RH_NO_POWER_SWITCHING     BIT(9)
#define OHCI_RH_SET_GLOBAL_POWER       BIT(16)

typedef struct ohci_bounce{
	void*cpu;
	dma_addr_t dma;
	size_t length;
	dma_direction direction;
}ohci_bounce;

typedef struct ohci_transfer{
	void*block;
	dma_addr_t dma;
	size_t block_size;
	ohci_ed*ed;
	ohci_td*tds;
	size_t*lengths;
	unsigned td_count;
	unsigned data_first;
	unsigned data_count;
	unsigned status_index;
	unsigned periodic_step;
	unsigned periodic_phase;
	bool control;
	bool in;
	bool periodic;
	bool isochronous;
}ohci_transfer;

extern uint32_t ohci_readl(ohci_controller*ohci,unsigned offset);
extern void ohci_writel(ohci_controller*ohci,unsigned offset,uint32_t value);
extern uint32_t ohci_cpu_to_hc(ohci_controller*ohci,uint32_t value);
extern uint32_t ohci_hc_to_cpu(ohci_controller*ohci,uint32_t value);
extern uint16_t ohci_cpu_to_hc16(ohci_controller*ohci,uint16_t value);
extern uint16_t ohci_hc16_to_cpu(ohci_controller*ohci,uint16_t value);
extern uint16_t*ohci_psw(ohci_controller*ohci,ohci_td*td,unsigned index);
extern bool ohci_irq_handler(unsigned irq,void*arg);
extern int ohci_wait(ohci_controller*ohci,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_ms);
extern bool ohci_dma32(dma_addr_t dma,size_t size);
extern void ohci_hcca_clear(ohci_controller*ohci);
extern uint16_t ohci_frame_number(ohci_controller*ohci);
extern void ohci_periodic_clear(ohci_controller*ohci);
extern int ohci_start(usb_hcd*hcd);
extern void ohci_enable_interrupts(ohci_controller*ohci);
extern void ohci_stop(usb_hcd*hcd);
extern ohci_device_state*ohci_device_state_get(usb_device*udev,bool allocate);
extern int ohci_reset_root_port(ohci_controller*ohci,unsigned port,usb_speed*speed);
extern int ohci_reset_device(usb_hcd*hcd,usb_device*udev);
extern void ohci_free_device(usb_hcd*hcd,usb_device*udev);
extern int ohci_bounce_map(ohci_controller*ohci,usb_urb*urb,bool in,ohci_bounce*bounce);
extern void ohci_bounce_unmap(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,bool in,bool copy);
extern void ohci_bounce_unmap_iso(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,bool in);
extern size_t ohci_td_chunk(dma_addr_t dma,size_t remaining,unsigned max_packet);
extern unsigned ohci_data_td_count(dma_addr_t dma,size_t length,unsigned max_packet);
extern dma_addr_t ohci_td_dma(ohci_transfer*transfer,unsigned index);
extern void ohci_fill_td(ohci_controller*ohci,ohci_td*td,dma_addr_t buffer,size_t length,uint32_t info,dma_addr_t next);
extern void ohci_fill_itd(ohci_controller*ohci,ohci_td*td,dma_addr_t buffer,size_t length,uint16_t frame,dma_addr_t next,bool interrupt);
extern unsigned ohci_ep0_packet(usb_device*udev);
extern int ohci_fill_ed(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb,unsigned max_packet,ohci_device_state*state);
extern int ohci_prepare_iso_schedule(ohci_controller*ohci,usb_urb*urb,ohci_transfer*transfer);

extern int ohci_alloc_iso_transfer(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,ohci_transfer*transfer,ohci_device_state*state);
extern int ohci_alloc_transfer(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,ohci_transfer*transfer,ohci_device_state*state);
extern void ohci_free_transfer(ohci_controller*ohci,ohci_transfer*transfer);
extern void ohci_quarantine_transfer(ohci_controller*ohci,ohci_transfer*transfer,ohci_bounce*bounce);
extern void ohci_free_quarantine(ohci_controller*ohci);
extern int ohci_schedule(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb,bool enable);
extern int ohci_wait_transfer(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb);
extern void ohci_collect_transfer(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb);
extern void ohci_update_toggle(ohci_controller*ohci,usb_urb*urb,ohci_transfer*transfer,ohci_device_state*state,int result);
extern void ohci_control_state(usb_urb*urb,ohci_device_state*state,int result);

extern const usb_hcd_ops ohci_ops;

#endif
