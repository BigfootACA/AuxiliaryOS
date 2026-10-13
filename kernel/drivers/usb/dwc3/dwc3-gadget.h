/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synopsys DWC3 device-controller integration
 */

#ifndef KERNEL_DRIVERS_USB_DWC3_GADGET_H
#define KERNEL_DRIVERS_USB_DWC3_GADGET_H

#include<defines.h>
#include<stdint.h>
#include<kernel/core/driver.h>

typedef struct dwc3_gadget dwc3_gadget;

/* The caller owns the MMIO mapping and the surrounding clock/reset/PHY state. */
extern dwc3_gadget*dwc3_gadget_create(device*dev,void*base,size_t length);
extern int dwc3_gadget_activate(dwc3_gadget*gadget);
extern int dwc3_gadget_deactivate(dwc3_gadget*gadget);
extern int dwc3_gadget_destroy(dwc3_gadget*gadget);

#endif
