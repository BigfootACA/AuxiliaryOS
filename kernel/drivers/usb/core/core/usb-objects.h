/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_CORE_CORE_USB_OBJECTS_H
#define _KERNEL_DRIVERS_USB_CORE_CORE_USB_OBJECTS_H

#include<kernel/usb/usb.h>

extern void usb_objects_added(usb_device*udev);
extern void usb_objects_removed(usb_device*udev);

#endif
