#define TAG "ohci-hcd"
#include"ohci-hcd.h"

static void ohci_discard_unsafe_in(usb_urb*urb,int status){
	if(!urb)return;
	urb->actual_length=0;
	if(urb->type!=USB_TRANSFER_ISOCHRONOUS||!(urb->endpoint_address&USB_DIR_IN))return;
	if(!status)status=EIO;
	for(unsigned i=0;i<urb->number_of_packets;i++)if(urb->iso_frame_desc[i].actual_length){
		urb->iso_frame_desc[i].actual_length=0;
		if(!urb->iso_frame_desc[i].status)urb->iso_frame_desc[i].status=status;
	}
}

static int ohci_submit_urb(usb_hcd*hcd,usb_urb*urb){
	ohci_controller*ohci=hcd?hcd->data:NULL;
	ohci_device_state*state;
	ohci_bounce bounce;
	ohci_transfer transfer;
	bool in;
	bool dma_safe=true;
	int r;
	int stop_r;
	if(unlikely(!ohci||!urb||!ohci->running))RET(ENODEV);
	if(urb->type!=USB_TRANSFER_CONTROL&&urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT&&urb->type!=USB_TRANSFER_ISOCHRONOUS)RET(ENOTSUP);
	if(unlikely(!(state=ohci_device_state_get(urb->dev,true))))RET(ENOMEM);
	in=urb->type==USB_TRANSFER_CONTROL?
		!!(urb->setup_packet.bRequestType&USB_DIR_IN):
		!!(urb->endpoint_address&USB_DIR_IN);
	if((r=ohci_bounce_map(ohci,urb,in,&bounce))!=0)return r;
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)
		r=ohci_alloc_iso_transfer(ohci,urb,&bounce,&transfer,state);
	else r=ohci_alloc_transfer(ohci,urb,&bounce,&transfer,state);
	if(r!=0)goto done;
	if((r=ohci_schedule(ohci,&transfer,urb,true))==0)
		r=ohci_wait_transfer(ohci,&transfer,urb);
	stop_r=ohci_schedule(ohci,&transfer,urb,false);
	if(stop_r){
		ohci->running=false;
		dma_safe=false;
		if(!r)r=stop_r;
	}
	if(!dma_safe){
		ohci_discard_unsafe_in(urb,r);
		ohci_quarantine_transfer(ohci,&transfer,&bounce);
		return r;
	}
	ohci_collect_transfer(ohci,&transfer,urb);
	ohci_update_toggle(ohci,urb,&transfer,state,r);
	if(urb->type==USB_TRANSFER_CONTROL)ohci_control_state(urb,state,r);
	ohci_free_transfer(ohci,&transfer);
done:
	if(dma_safe){
		if(urb->type==USB_TRANSFER_ISOCHRONOUS)
			ohci_bounce_unmap_iso(ohci,urb,&bounce,in);
		else ohci_bounce_unmap(ohci,urb,&bounce,in,true);
	}
	return r;
}

static int ohci_hcd_scan_ports(usb_hcd*hcd){
	ohci_controller*ohci=hcd?hcd->data:NULL;
	return ohci_scan_ports(ohci);
}

const usb_hcd_ops ohci_ops={
	.start=ohci_start,
	.stop=ohci_stop,
	.submit_urb=ohci_submit_urb,
	.reset_device=ohci_reset_device,
	.scan_ports=ohci_hcd_scan_ports,
	.free_device=ohci_free_device,
};
