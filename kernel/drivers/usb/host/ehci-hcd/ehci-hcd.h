/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * EHCI HCD private interfaces shared by independent translation units
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_EHCI_HCD_H
#define _KERNEL_DRIVERS_USB_HOST_EHCI_HCD_H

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
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include"../ehci.h"

#define EHCI_CAP_LENGTH                0x00
#define EHCI_CAP_HCS_PARAMS            0x04
#define EHCI_CAP_HCC_PARAMS            0x08
#define EHCI_OP_COMMAND                0x00
#define EHCI_OP_STATUS                 0x04
#define EHCI_OP_INTERRUPT              0x08
#define EHCI_OP_FRAME_INDEX            0x0c
#define EHCI_OP_SEGMENT                0x10
#define EHCI_OP_PERIODIC               0x14
#define EHCI_OP_ASYNC                  0x18
#define EHCI_OP_CONFIGURED             0x40
#define EHCI_OP_PORTSC(n)              (0x44U+((n)-1U)*4U)

#define EHCI_ISO_UFRAMES               (EHCI_PERIODIC_FRAMES*8U)
#define EHCI_ISO_UFRAME_MASK           (EHCI_ISO_UFRAMES-1U)
#define EHCI_ISO_HALF_WINDOW           (EHCI_ISO_UFRAMES/2U)
#define EHCI_ISO_MISSED_GRACE          8U

#define EHCI_ITD_ACTIVE                BIT(31)
#define EHCI_ITD_BUFFER_ERROR          BIT(30)
#define EHCI_ITD_BABBLE                BIT(29)
#define EHCI_ITD_TRANSACTION_ERROR     BIT(28)
#define EHCI_ITD_LENGTH(v)             (((v)>>16)&0xfffU)
#define EHCI_ITD_PAGE(v)               (((v)&7U)<<12)
#define EHCI_ITD_IOC                   BIT(15)

#define EHCI_SITD_IOC                  BIT(31)
#define EHCI_SITD_LENGTH(v)            (((v)>>16)&0x3ffU)
#define EHCI_SITD_ACTIVE               BIT(7)
#define EHCI_SITD_ERROR                BIT(6)
#define EHCI_SITD_BUFFER_ERROR         BIT(5)
#define EHCI_SITD_BABBLE               BIT(4)
#define EHCI_SITD_TRANSACTION_ERROR    BIT(3)
#define EHCI_SITD_MISSED_MICROFRAME    BIT(2)

#define PCI_VENDOR_ID_AMD               0x1022
#define PCI_VENDOR_ID_ASPEED            0x1a03
#define PCI_VENDOR_ID_ATI               0x1002
#define PCI_VENDOR_ID_INTEL             0x8086
#define PCI_VENDOR_ID_NETMOS            0x9710
#define PCI_VENDOR_ID_NVIDIA            0x10de
#define PCI_VENDOR_ID_TDI               0x192e
#define PCI_DEVICE_ID_INTEL_CE4100_USB  0x2e70
#define PCI_DEVICE_ID_TDI_EHCI          0x0101

typedef struct ehci_bounce{
	void*cpu;
	dma_addr_t dma;
	size_t length;
	dma_direction direction;
}ehci_bounce;

typedef struct ehci_transfer{
	void*block;
	dma_addr_t dma;
	size_t block_size;
	ehci_qh*qh;
	ehci_qtd*qtds;
	size_t*lengths;
	unsigned qtd_count;
	unsigned data_first;
	unsigned data_count;
	unsigned status_index;
	bool control;
	bool in;
	bool periodic;
}ehci_transfer;

typedef struct ehci_iso_transfer{
	void*block;
	dma_addr_t dma;
	size_t block_size;
	size_t descriptor_size;
	uint64_t*due;
	unsigned count;
	unsigned scheduled;
	unsigned base_uframe;
	bool high_speed;
	bool linked;
}ehci_iso_transfer;

extern uint32_t ehci_readl(ehci_controller*ehci,unsigned offset);
extern void ehci_writel(ehci_controller*ehci,unsigned offset,uint32_t value);
extern uint32_t ehci_cap_readl(ehci_controller*ehci,unsigned offset);
extern uint32_t ehci_cpu_to_hc(ehci_controller*ehci,uint32_t value);
extern uint32_t ehci_hc_to_cpu(ehci_controller*ehci,uint32_t value);
extern bool ehci_irq_handler(unsigned irq,void*arg);
extern int ehci_wait(ehci_controller*ehci,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_ms);
extern bool ehci_dma32(ehci_controller*ehci,dma_addr_t dma,size_t size);
extern bool ehci_schedule_dma(ehci_controller*ehci,dma_addr_t dma,size_t size);
extern uint32_t ehci_qh_link(dma_addr_t dma);
extern uint32_t ehci_periodic_end(ehci_controller*ehci);
extern unsigned ehci_frame_index(ehci_controller*ehci);
extern void ehci_init_schedules(ehci_controller*ehci);
extern int ehci_start(usb_hcd*hcd);
extern void ehci_enable_interrupts(ehci_controller*ehci);
extern void ehci_stop(usb_hcd*hcd);
extern ehci_device_state*ehci_device_state_get(usb_device*udev,bool allocate);
extern int ehci_reset_root_port(ehci_controller*ehci,unsigned port);
extern int ehci_reset_device(usb_hcd*hcd,usb_device*udev);
extern void ehci_free_device(usb_hcd*hcd,usb_device*udev);
extern int ehci_bounce_map(ehci_controller*ehci,usb_urb*urb,bool in,ehci_bounce*bounce);
extern void ehci_bounce_unmap(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,bool in,bool copy);
extern int ehci_iso_bounce_map(ehci_controller*ehci,usb_urb*urb,bool in,ehci_bounce*bounce);
extern void ehci_iso_bounce_unmap(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,bool in);
extern size_t ehci_qtd_chunk(dma_addr_t address,size_t remaining,unsigned max_packet);
extern unsigned ehci_data_qtd_count(dma_addr_t dma,size_t length,unsigned max_packet);
extern dma_addr_t ehci_qtd_dma(ehci_transfer*transfer,unsigned index);
extern void ehci_fill_qtd(ehci_controller*ehci,ehci_qtd*qtd,dma_addr_t buffer,size_t length,uint32_t token);
extern unsigned ehci_ep0_packet(usb_device*udev);
extern int ehci_tt_info(ehci_controller*ehci,usb_device*udev,uint8_t*hub,uint8_t*port);

extern int ehci_alloc_transfer(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,ehci_transfer*transfer,ehci_device_state*state);
extern void ehci_free_transfer(ehci_controller*ehci,ehci_transfer*transfer);
extern void ehci_quarantine_transfer(ehci_controller*ehci,ehci_transfer*transfer,ehci_bounce*bounce);
extern void ehci_quarantine_iso(ehci_controller*ehci,ehci_iso_transfer*transfer,ehci_bounce*bounce);
extern void ehci_free_quarantine(ehci_controller*ehci);
extern int ehci_schedule(ehci_controller*ehci,ehci_transfer*transfer,usb_urb*urb,bool enable);
extern int ehci_wait_transfer(ehci_controller*ehci,ehci_transfer*transfer,usb_urb*urb);
extern size_t ehci_transfer_actual(ehci_controller*ehci,ehci_transfer*transfer);
extern void ehci_update_toggle(ehci_controller*ehci,usb_urb*urb,ehci_transfer*transfer,ehci_device_state*state,int result);
extern void ehci_control_state(usb_urb*urb,ehci_device_state*state,int result);
extern dma_addr_t ehci_iso_descriptor_dma(const ehci_iso_transfer*transfer,unsigned index);
extern void ehci_iso_free_transfer(ehci_controller*ehci,ehci_iso_transfer*transfer);
extern int ehci_iso_alloc_transfer(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer,bool high_speed);
extern int ehci_iso_timing(ehci_controller*ehci,usb_urb*urb,ehci_iso_transfer*transfer,int64_t*first,unsigned*period,unsigned*lead);
extern int ehci_submit_iso(ehci_controller*ehci,usb_urb*urb);

extern const usb_hcd_ops ehci_ops;

#endif
