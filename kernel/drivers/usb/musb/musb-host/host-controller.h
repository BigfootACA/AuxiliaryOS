/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_MUSB_HOST_CONTROLLER_H
#define _KERNEL_DRIVERS_USB_MUSB_HOST_CONTROLLER_H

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
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../musb.h"

#define SUNXI_MUSB_ROOT_PORT             1U
#define SUNXI_MUSB_RESET_HOLD_MS         50U
#define SUNXI_MUSB_RESET_RECOVERY_MS     10U
#define SUNXI_MUSB_NAK_LIMIT             16U
#define SUNXI_MUSB_HOST_BUS_INTERRUPTS   (MUSB_INTR_SUSPEND|MUSB_INTR_RESUME|\
	MUSB_INTR_BABBLE|MUSB_INTR_CONNECT|MUSB_INTR_DISCONNECT|\
	MUSB_INTR_SESSREQ|MUSB_INTR_VBUSERROR)

typedef struct sunxi_musb_deadline{
	uint64_t expires;
}sunxi_musb_deadline;

typedef struct sunxi_musb_route{
	uint8_t function;
	uint8_t hub;
	uint8_t port;
}sunxi_musb_route;

extern sunxi_musb_device_state*sunxi_musb_device_state_get(usb_device*udev,bool allocate);
extern sunxi_musb_deadline sunxi_musb_deadline_start(const usb_urb*urb);
extern unsigned sunxi_musb_deadline_remaining(const sunxi_musb_deadline*deadline);
extern int sunxi_musb_bus_result(sunxi_musb*musb,uint8_t status);
extern int sunxi_musb_wait(sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,uint16_t tx,uint16_t rx,uint8_t*bus_status);
extern uint8_t sunxi_musb_speed_type(usb_speed speed);
extern unsigned sunxi_musb_ep0_packet(const usb_device*udev);
extern unsigned sunxi_musb_hardware_endpoint(const sunxi_musb*musb,unsigned target);
extern int sunxi_musb_route_device(usb_device*udev,sunxi_musb_route*route);
extern void sunxi_musb_program_route(sunxi_musb*musb,unsigned endpoint,bool in,const sunxi_musb_route*route);
extern uint8_t sunxi_musb_interval(const usb_urb*urb);
extern int sunxi_musb_endpoint_parameters(sunxi_musb*musb,usb_urb*urb,unsigned*endpoint,unsigned*packet,unsigned*mult,uint16_t*maxp);
extern int sunxi_musb_program_data_endpoint(
	sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state,
	unsigned hardware,unsigned target,unsigned packet,uint16_t maxp,bool in
);
extern void sunxi_musb_save_toggle(sunxi_musb*musb,sunxi_musb_device_state*state,unsigned hardware,unsigned target,bool in);
extern void sunxi_musb_abort_data(sunxi_musb*musb,unsigned hardware,bool in);
extern int sunxi_musb_tx_packet(
	sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,
	unsigned hardware,const void*buffer,size_t length,uint16_t*status
);
extern int sunxi_musb_rx_packet(
	sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,
	unsigned hardware,void*buffer,size_t capacity,size_t*actual,bool iso
);
extern void sunxi_musb_abort_ep0(sunxi_musb*musb);
extern int sunxi_musb_control_transfer(sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state);

#endif
