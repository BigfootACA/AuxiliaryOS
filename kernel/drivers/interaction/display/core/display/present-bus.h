/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DISPLAY_PRESENT_BUS_H
#define KERNEL_DISPLAY_PRESENT_BUS_H

#include<kernel/interaction/display/display-present.h>
#include<kernel/ipc/ipcbus.h>

typedef struct display_present_bus display_present_bus;
extern display_present_bus*display_present_bus_create(device*dev,uint64_t bus,uint64_t client,
	ipcbus_kchannel*events);
extern int display_present_bus_call(display_present_bus*client,const char*method,ipcbus_kcall*call);
extern void display_present_bus_close(display_present_bus*client);

#endif
