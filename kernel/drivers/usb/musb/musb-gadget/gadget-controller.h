/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_MUSB_GADGET_CONTROLLER_H
#define _KERNEL_DRIVERS_USB_MUSB_GADGET_CONTROLLER_H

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
#include<kernel/soc/dma.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../musb.h"

extern const usb_ep_ops sunxi_musb_ep_ops;
extern const usb_ep_ops sunxi_musb_ep0_ops;
extern const usb_gadget_ops sunxi_musb_gadget_ops;

extern void sunxi_musb_gadget_flush_locked(sunxi_musb*musb);
extern sunxi_musb_request*sunxi_musb_first_request(sunxi_musb_ep*ep);
extern void sunxi_musb_done_append(sunxi_musb_request**head,sunxi_musb_request**tail,sunxi_musb_request*request,int status,size_t actual);
extern void sunxi_musb_finish_requests(sunxi_musb_request*head);
extern void sunxi_musb_detach_request_locked(
	sunxi_musb_ep*ep,sunxi_musb_request*request,int status,
	sunxi_musb_request**head,sunxi_musb_request**tail
);
extern void sunxi_musb_detach_endpoint_locked(sunxi_musb_ep*ep,int status,sunxi_musb_request**head,sunxi_musb_request**tail);
extern void sunxi_musb_detach_all_locked(sunxi_musb*musb,int status,sunxi_musb_request**head,sunxi_musb_request**tail);
extern void sunxi_musb_ep0_abort_locked(sunxi_musb*musb,sunxi_musb_ep0_state state);
extern uint16_t sunxi_musb_tx_preserve(uint16_t csr);
extern uint16_t sunxi_musb_rx_preserve(uint16_t csr);
extern int sunxi_musb_configure_endpoint_locked(sunxi_musb_ep*ep);
extern void sunxi_musb_kick_in_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail);
extern void sunxi_musb_kick_out_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail);
extern int sunxi_musb_ep_enable_op(usb_ep*usb_ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc);
extern int sunxi_musb_ep_disable_op(usb_ep*usb_ep);
extern usb_request*sunxi_musb_ep_alloc_request_op(usb_ep*usb_ep);
extern void sunxi_musb_ep_free_request_op(usb_ep*usb_ep,usb_request*usb_request);
extern int sunxi_musb_ep_queue_op(usb_ep*usb_ep,usb_request*usb_request);
extern int sunxi_musb_ep_dequeue_op(usb_ep*usb_ep,usb_request*usb_request);
extern int sunxi_musb_ep0_load_in_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail);
extern void sunxi_musb_ep0_finish_status_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail,bool*complete_delayed);
extern void sunxi_musb_ep0_kick_out_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail);
extern void sunxi_musb_ep0_start_status(sunxi_musb*musb);
extern void sunxi_musb_ep0_stall_locked(sunxi_musb*musb);
extern void sunxi_musb_ep0_interrupt(sunxi_musb*musb,uint64_t role_generation);
extern void sunxi_musb_tx_interrupt_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail);

#endif
