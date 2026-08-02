/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_INTERNAL_H
#define _KERNEL_DRIVERS_USB_INTERNAL_H
#include<kernel/usb.h>
#include<sys/stat.h>

extern int usb_allocate_address(usb_bus*bus,uint8_t*address);
extern void usb_release_address(usb_device*udev);
extern int usb_bind_interface(usb_interface*interface);
extern int usb_disconnect_interface(usb_interface*interface);
extern int usb_disconnect_claim_interface(usb_interface*interface,void*owner,
	bool if_driver,bool except_driver,const char*driver,size_t driver_length);
extern int usb_replace_configuration(usb_device*udev,usb_device*replacement);
extern void usb_release_parsed_configuration(usb_device*udev);
extern usb_device*usb_get_device_by_devt(dev_t dev);
extern int usbdev_register_device(usb_device*udev);
extern int usbdev_unregister_device(usb_device*udev);

#endif
