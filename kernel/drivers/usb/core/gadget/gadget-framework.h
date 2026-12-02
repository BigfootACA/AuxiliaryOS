/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_CORE_GADGET_FRAMEWORK_H
#define _KERNEL_DRIVERS_USB_CORE_GADGET_FRAMEWORK_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/usb/usb.h>
#include<kernel/time/timer.h>

extern mutex gadget_registry_lock;
extern usb_gadget*udcs;
extern usb_gadget_driver*gadget_drivers;

extern usb_gadget_driver*gadget_driver_get(usb_gadget*gadget);
extern void gadget_driver_put(usb_gadget*gadget);
extern void gadget_wait_for_callbacks(usb_gadget*gadget);
extern int gadget_disconnect_driver(usb_gadget*gadget,usb_gadget_driver*driver);
extern void gadget_clear_pair_locked(usb_gadget*gadget,usb_gadget_driver*driver);
extern int gadget_unbind_pair(usb_gadget*gadget,usb_gadget_driver*driver);
extern usb_device_state gadget_protocol_state_locked(const usb_gadget*gadget);
extern void gadget_draw(usb_gadget*gadget,unsigned milliamps);
extern int gadget_record_delayed_status(usb_gadget*gadget,const usb_ctrlrequest*request);

#endif
