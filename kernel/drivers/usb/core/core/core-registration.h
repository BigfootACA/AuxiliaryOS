/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_CORE_CORE_REGISTRATION_H
#define _KERNEL_DRIVERS_USB_CORE_CORE_REGISTRATION_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../usb-internal.h"

#define USB_HCD_POLL_INTERVAL_MS 250

extern spinlock usb_lock;
extern usb_hcd*hcds;
extern usb_device*devices;
extern usb_interface*interfaces;
extern usb_driver*usb_drivers;

#endif
