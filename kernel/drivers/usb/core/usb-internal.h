/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_USB_CORE_USB_INTERNAL_H
#define _KERNEL_DRIVERS_USB_CORE_USB_INTERNAL_H
#include<kernel/usb/usb.h>
#include<sys/stat.h>

extern spinlock usb_lock;

typedef struct usb_callback_guard{
	usb_hcd*hcd;
	usb_device*udev;
	task*owner;
	struct usb_callback_guard*next;
}usb_callback_guard;

extern int usb_allocate_address(usb_bus*bus,uint8_t*address);
extern void usb_release_address(usb_device*udev);
extern bool usb_block_new_devices;
extern int usb_set_authorized(usb_device*udev,bool allowed);
extern int usb_bind_interface(usb_interface*interface);
extern int usb_disconnect_interface(usb_interface*interface);
extern int usb_disconnect_claim_interface(usb_interface*interface,void*owner,bool if_driver,bool except_driver,const char*driver,size_t driver_length);
extern int usb_replace_configuration(usb_device*udev,usb_device*replacement);
extern int usb_choose_configuration(usb_device*udev,uint8_t*configuration);
extern unsigned usb_configuration_match_score(usb_device*udev);
extern void usb_release_parsed_configuration(usb_device*udev);
extern int usb_set_configuration_unclaimed(usb_device*udev,uint8_t configuration);
extern void usb_release_bos_descriptor(usb_device*udev);
extern usb_device*usb_get_device_by_devt(dev_t dev);
extern int usbdev_register_device(usb_device*udev);
extern int usbdev_unregister_device(usb_device*udev);
extern int usb_unregister_children(usb_device*udev);
extern int usb_hcd_acquire_device(usb_device*udev,usb_hcd**hcd);
extern void usb_hcd_release_device(usb_hcd*hcd,usb_device*udev);
extern int usb_hcd_begin_enumeration(usb_hcd*hcd);
extern void usb_hcd_end_enumeration(usb_hcd*hcd);
extern int usb_hcd_acquire_urb(usb_urb*urb,usb_hcd**hcd,usb_device**udev);
extern void usb_hcd_release_urb(usb_hcd*hcd,usb_device*udev);
extern void usb_cancel_device_urbs(usb_device*udev);
extern void usb_callback_guard_enter(usb_callback_guard*guard,usb_hcd*hcd,usb_device*udev);
extern void usb_callback_guard_exit(usb_callback_guard*guard);
extern bool usb_callback_conflicts_hcd(usb_hcd*hcd);
extern bool usb_callback_conflicts_device(usb_device*udev);
extern int usb_device_begin_configuration(usb_device*udev,usb_interface*owned_probe);
extern int usb_device_begin_interface_configuration(usb_device*udev,usb_interface*owned_probe);
extern int usb_device_begin_unclaimed_configuration(usb_device*udev);
extern void usb_device_end_configuration(usb_device*udev);
extern int usb_device_begin_configuration_read(usb_device*udev);
extern void usb_device_end_configuration_read(usb_device*udev);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*usbdev_close_test_hook)(usb_device*udev,void*private);
extern void usbdev_set_close_test_hook(usbdev_close_test_hook hook,void*private);
typedef void(*usbdev_close_before_read_test_hook)(usb_device*udev,void*private);
extern void usbdev_set_close_before_read_test_hook(
	usbdev_close_before_read_test_hook hook,void*private
);
typedef void(*usbdev_close_retry_test_hook)(usb_device*udev,void*private);
extern void usbdev_set_close_retry_test_hook(
	usbdev_close_retry_test_hook hook,void*private
);
typedef void(*usbdev_disconnect_claim_test_hook)(usb_device*udev,void*private);
extern void usbdev_set_disconnect_claim_test_hook(
	usbdev_disconnect_claim_test_hook hook,void*private
);
typedef void(*usbdev_claim_test_hook)(usb_device*udev,void*private);
extern void usbdev_set_claim_test_hook(usbdev_claim_test_hook hook,void*private);
extern bool usbdev_test_global_lock_available(void);
extern bool usbdev_test_claim_lock_available(void*private);
typedef void(*usb_configuration_test_hook)(usb_device*udev,void*private);
extern void usb_set_configuration_test_hook(usb_configuration_test_hook hook,void*private);
#endif
extern int usb_device_disconnect_configuration(usb_device*udev);

#endif
