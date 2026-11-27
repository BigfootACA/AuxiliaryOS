/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_HOST_XHCI_TRANSFER_H
#define KERNEL_DRIVERS_USB_HOST_XHCI_TRANSFER_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <platform.h>
#include <kernel/core/kernel.h>
#include <kernel/soc/dma.h>
#include <kernel/mm/mmio.h>
#include <kernel/time/timer.h>
#include <kernel/usb/usb.h>
#include "../xhci.h"

typedef struct xhci_bounce{
	void*cpu;
	dma_addr_t dma;
	size_t length;
	dma_direction direction;
	bool endpoint_owned;
}xhci_bounce;

struct xhci_control_td {
	dma_addr_t setup;
	dma_addr_t first_data;
	dma_addr_t status;
};

int xhci_build_control_td(xhci_controller *xhci, xhci_device *xdev,
			  const usb_ctrlrequest *request, dma_addr_t dma,
			  size_t length, struct xhci_control_td *td);

#define XHCI_ISO_MAX_TRBS 2U
#define XHCI_ISO_CFC_DELAY 10U
#define XHCI_ISO_FRAME_MASK 0x7ffU
#define XHCI_ISO_FRAME_WINDOW (895U*8U)

typedef struct xhci_iso_td{
	size_t trb_length[XHCI_ISO_MAX_TRBS];
	unsigned first;
	unsigned trbs;
	bool queued;
	bool done;
	bool error_mid_td;
}xhci_iso_td;

typedef struct xhci_iso_deadline{
	uint64_t expires;
	unsigned timeout;
	bool timed;
}xhci_iso_deadline;

extern int xhci_bounce_map(xhci_controller*xhci,usb_urb*urb,bool in,xhci_bounce*bounce);
extern void xhci_bounce_unmap(xhci_controller*xhci,usb_urb*urb,xhci_bounce*bounce,bool success);
extern int xhci_submission_begin(xhci_controller*xhci);
extern void xhci_submission_end(xhci_controller*xhci);
extern size_t xhci_trb_chunk(dma_addr_t dma,size_t remaining);
extern unsigned xhci_trb_count(dma_addr_t dma,size_t length);
extern int xhci_wait_td(
	xhci_controller*xhci,xhci_device*xdev,xhci_ring*ring,uint8_t dci,dma_addr_t first,dma_addr_t last,dma_addr_t expected,
	size_t requested,size_t*actual,bool*completed,usb_urb*urb,unsigned timeout_ms
);
extern bool xhci_recover_transfer(xhci_controller*xhci,xhci_device*xdev,uint8_t dci,unsigned stream_id,bool completed);
extern int xhci_submit_isochronous(xhci_controller*xhci,xhci_device*xdev,usb_urb*urb);

#endif
