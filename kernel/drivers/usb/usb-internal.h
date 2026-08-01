/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_INTERNAL_H
#define _KERNEL_DRIVERS_USB_INTERNAL_H
#include<kernel/usb.h>

extern int usb_allocate_address(usb_bus*bus,uint8_t*address);
extern void usb_release_address(usb_device*udev);
extern int usb_bind_interface(usb_interface*interface);

#endif
