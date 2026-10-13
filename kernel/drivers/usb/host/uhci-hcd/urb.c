/* SPDX-License-Identifier: GPL-2.0 */
/* Linux UHCI transfer classes adapted to the synchronous local URB contract. */

#define TAG "uhci-hcd"
#include"uhci-hcd.h"

static int uhci_submit_urb(usb_hcd*hcd,usb_urb*urb){
	uhci_controller*uhci=hcd?hcd->data:NULL;
	uhci_device_state*state;
	uhci_bounce bounce;
	uhci_transfer transfer;
	bool in;
	int r;
	int stop_r;
	if(unlikely(!uhci||!urb||!uhci->running))RET(ENODEV);
	if(urb->type!=USB_TRANSFER_CONTROL&&urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT&&urb->type!=USB_TRANSFER_ISOCHRONOUS)
		RET(ENOTSUP);
	if(unlikely(!(state=uhci_device_state_get(urb->dev,true))))RET(ENOMEM);
	in=urb->type==USB_TRANSFER_CONTROL?
		!!(urb->setup_packet.bRequestType&USB_DIR_IN):
		!!(urb->endpoint_address&USB_DIR_IN);
	if((r=uhci_bounce_map(uhci,urb,in,&bounce))!=0)return r;
	if((r=uhci_alloc_transfer(uhci,urb,&bounce,&transfer,state))!=0)goto done;
	if((r=uhci_schedule(uhci,&transfer,urb,true))==0)r=uhci_wait_transfer(uhci,&transfer,urb);
	stop_r=uhci_schedule(uhci,&transfer,urb,false);
	if(stop_r&&!r)r=stop_r;
	uhci_collect_transfer(uhci,&transfer,urb);
	uhci_update_toggle(uhci,urb,&transfer,state,r);
	if(urb->type==USB_TRANSFER_CONTROL)uhci_control_state(urb,state,r);
	uhci_free_transfer(uhci,&transfer);
done:
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)uhci_bounce_unmap_iso(uhci,urb,&bounce,in);
	else uhci_bounce_unmap(uhci,urb,&bounce,in,true);
	return r;
}

static int uhci_hcd_scan_ports(usb_hcd*hcd){
	uhci_controller*uhci=hcd?hcd->data:NULL;
	return uhci_scan_ports(uhci);
}

const usb_hcd_ops uhci_ops={
	.start=uhci_start,
	.stop=uhci_stop,
	.submit_urb=uhci_submit_urb,
	.reset_device=uhci_reset_device,
	.scan_ports=uhci_hcd_scan_ports,
	.free_device=uhci_free_device,
};
