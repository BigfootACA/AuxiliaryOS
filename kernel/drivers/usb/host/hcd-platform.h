/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_HOST_PLATFORM_H
#define _KERNEL_DRIVERS_USB_HOST_PLATFORM_H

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
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include<kernel/soc/clock.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/phy.h>

typedef struct usb_hcd_resources{
	device*dev;
	clk**clocks;
	phy**phys;
	uint8_t *phy_stages;
	reset_control*reset;
	regulator*vbus;
	unsigned clock_count;
	unsigned phy_count;
	phy_mode mode;
	unsigned submode;
	bool reset_deasserted;
	bool vbus_enabled;
	bool mode_set;
	bool releasing;
}usb_hcd_resources;

typedef struct usb_hcd_irq{
	usb_hcd*hcd;
	pci_dev*pdev;
	irq_handler handler;
	void*arg;
	unsigned irq;
	bool registered;
	bool vectors;
	bool shared;
}usb_hcd_irq;

/* Zero initialize; failed cleanup retains the record for release retry. */
extern int usb_hcd_resources_prepare(device*dev,usb_hcd_resources*resources,const char*const*phy_names,unsigned phy_name_count);
extern int usb_hcd_resources_prepare_mode(
	device*dev,usb_hcd_resources*resources,const char*const*phy_names,unsigned phy_name_count,phy_mode mode,bool enable_vbus
);
extern int usb_hcd_resources_prepare_mode_ext(
	device*dev,usb_hcd_resources*resources,
	const char*const*phy_names,unsigned phy_name_count,
	phy_mode mode,unsigned submode,bool enable_vbus
);
extern int usb_hcd_resources_set_mode(usb_hcd_resources*resources,phy_mode mode);
extern int usb_hcd_resources_set_mode_ext(usb_hcd_resources*resources,phy_mode mode,unsigned submode);
extern int usb_hcd_resources_set_vbus(usb_hcd_resources*resources,bool enable);
extern int usb_hcd_resources_release_checked(usb_hcd_resources *resources);
extern void usb_hcd_resources_release(usb_hcd_resources*resources);
extern int usb_hcd_wait32(volatile void*reg,uint32_t mask,uint32_t expected,unsigned timeout_ms);
extern void usb_hcd_delay_ms(unsigned milliseconds);
extern void usb_hcd_wait_event(usb_hcd*hcd,unsigned milliseconds);
extern int usb_hcd_result_from_cc(unsigned code);
extern int usb_hcd_irq_register_of(usb_hcd_irq*state,usb_hcd*hcd,device*dev,unsigned index,irq_handler handler,void*arg,const char*name);
extern int usb_hcd_irq_register_pci(usb_hcd_irq*state,usb_hcd*hcd,pci_dev*pdev,unsigned flags,irq_handler handler,void*arg,const char*name);
extern void usb_hcd_irq_release(usb_hcd_irq*state);

#endif
