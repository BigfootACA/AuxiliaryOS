/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Local state for the Linux-derived RNDIS host driver.
 */

#ifndef _KERNEL_DRIVERS_NET_USB_RNDIS_HOST_H
#define _KERNEL_DRIVERS_NET_USB_RNDIS_HOST_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/net/netdevice.h>
#include<kernel/usb/usb.h>
#include"rndis-protocol.h"

#define RNDIS_HOST_POLL_STATUS BIT(0)
#define RNDIS_HOST_ZTE_FIXUP   BIT(1)

typedef struct rndis_host{
	usb_interface*control;
	usb_interface*data;
	usb_host_interface*data_alternate;
	usb_endpoint*bulk_in;
	usb_endpoint*bulk_out;
	usb_endpoint*status;
	net_device*netdev;
	task*rx_worker;
	task*status_worker;
	usb_urb rx_urb;
	usb_urb status_urb;
	mutex control_lock;
	mutex tx_lock;
	uint8_t*rx_buffer;
	size_t rx_buffer_size;
	size_t max_segment_size;
	uint32_t xid;
	uint32_t driver_flags;
	uint8_t status_buffer[16];
	bool claimed;
	bool connected;
	bool admin_up;
	bool stopping;
}rndis_host;

extern int rndis_host_initialize(rndis_host*host);
extern int rndis_host_set_filter(rndis_host*host,uint32_t filter);
extern int rndis_host_halt(rndis_host*host);

#endif
