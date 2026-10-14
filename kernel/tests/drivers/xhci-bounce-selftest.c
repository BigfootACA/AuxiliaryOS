/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "xhci-bounce-test"
#include"../../drivers/usb/host/xhci-transfer/xhci-transfer.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void reuse_tests(xhci_controller*xhci,usb_device*udev){
	xhci_device*xdev=udev->hcd_data;
	uint8_t data[16];
	xhci_bounce bounce;
	usb_urb urb={.dev=udev,.type=USB_TRANSFER_CONTROL,.transfer_buffer=data,.transfer_buffer_length=4};
	memset(data,0x73,sizeof(data));
	if(!check(!xhci_bounce_map(xhci,&urb,false,&bounce),"map a small control request"))return;
	void*cpu=bounce.cpu;
	dma_addr_t dma=bounce.dma;
	check(bounce.endpoint_owned&&xdev->endpoints[1].bounce_cpu==cpu&&!memcmp(cpu,data,4),"control DMA is endpoint-owned and contains the outbound bytes");
	xhci_bounce_unmap(xhci,&urb,&bounce,true);
	check(dma_is_coherent_allocation(xhci->dev,dma,PAGE_SIZE),"completion retains the whole coherent page");
	for(unsigned i=0;i<32;i++){
		urb.transfer_buffer_length=sizeof(data);
		if(!check(!xhci_bounce_map(xhci,&urb,true,&bounce),"remap a recurring port-status request"))return;
		check(bounce.cpu==cpu&&bounce.dma==dma&&bounce.endpoint_owned,"recurring requests reuse the exact same physical DMA page");
		uint8_t expected[sizeof(data)]={0};
		check(!memcmp(cpu,expected,sizeof(expected)),"an inbound reuse starts without stale report contents");
		memset(cpu,0x31,sizeof(data));
		memset(data,0x73,sizeof(data));
		urb.actual_length=3;
		xhci_bounce_unmap(xhci,&urb,&bounce,true);
		check(data[0]==0x31&&data[2]==0x31&&data[3]==0x73,"a short report copies only the completed bytes");
	}
	if(!check(!xhci_bounce_map(xhci,&urb,true,&bounce),"map a failed inbound request"))return;
	memset(bounce.cpu,0x55,sizeof(data));
	memset(data,0x73,sizeof(data));
	urb.actual_length=sizeof(data);
	xhci_bounce_unmap(xhci,&urb,&bounce,false);
	check(data[0]==0x73&&data[15]==0x73,"failed inbound DMA never overwrites caller memory");
	urb.type=USB_TRANSFER_INTERRUPT;
	urb.endpoint_address=0x81;
	if(!check(!xhci_bounce_map(xhci,&urb,true,&bounce),"map an interrupt endpoint"))return;
	check(bounce.endpoint_owned&&bounce.cpu!=cpu&&bounce.dma!=dma,"interrupt and control endpoints cannot share their bounce page");
	xhci_bounce_unmap(xhci,&urb,&bounce,true);
	xhci_clear_endpoint_state(xhci,&xdev->endpoints[1]);
	check(!dma_is_coherent_allocation(xhci->dev,dma,PAGE_SIZE)&&!xdev->endpoints[1].bounce_cpu,"retiring the control endpoint releases its cached DMA page");
}

static void transient_tests(xhci_controller*xhci,usb_device*udev){
	uint8_t*data=malloc(PAGE_SIZE+1);
	xhci_bounce bounce;
	if(!check(data!=NULL,"allocate a large request fixture"))return;
	usb_urb urb={.dev=udev,.transfer_buffer=data,.transfer_buffer_length=8};
	const usb_transfer_type types[]={USB_TRANSFER_BULK,USB_TRANSFER_ISOCHRONOUS,USB_TRANSFER_CONTROL};
	for(unsigned i=0;i<ARRAY_SIZE(types);i++){
		urb.type=types[i];
		urb.transfer_buffer_length=urb.type==USB_TRANSFER_CONTROL?PAGE_SIZE+1:8;
		if(!check(!xhci_bounce_map(xhci,&urb,true,&bounce),"map an uncached transfer class or size"))continue;
		dma_addr_t dma=bounce.dma;
		check(!bounce.endpoint_owned,"bulk, isochronous and large requests stay transient");
		xhci_bounce_unmap(xhci,&urb,&bounce,false);
		check(!dma_is_coherent_allocation(xhci->dev,dma,1),"transient requests release their actual DMA allocation");
	}
	urb.transfer_buffer_length=0;
	check(!xhci_bounce_map(xhci,&urb,true,&bounce)&&!bounce.cpu,"zero-length requests allocate no DMA storage");
	free(data);
}

static int selftest(void){
	passed=failed=0;
	device dev={0};
	xhci_controller*xhci=zalloc(sizeof(*xhci));
	xhci_device*xdev=zalloc(sizeof(*xdev));
	usb_device*udev=zalloc(sizeof(*udev));
	if(!check(xhci&&xdev&&udev,"allocate independent DMA lifecycle fixtures"))goto done;
	xhci->dev=&dev;
	xhci->hcc_params=BIT(0);
	udev->hcd_data=xdev;
	xdev->udev=udev;
	reuse_tests(xhci,udev);
	transient_tests(xhci,udev);
	/* A failed Stop Endpoint leaves controller DMA unconfirmed. The complete
	 * device, including its cached page, must stay pinned until host halt. */
	dma_addr_t retained=xdev->endpoints[3].bounce_dma;
	bool cached=xdev->endpoints[3].bounce_cpu!=NULL;
	xhci_free_usb_device(xhci,udev);
	check(!udev->hcd_data&&xhci->quarantined_devices==xdev,"unconfirmed DMA quarantines the complete device");
	check(cached&&dma_is_coherent_allocation(xhci->dev,retained,PAGE_SIZE),"quarantine keeps the endpoint-owned page live");
	xdev=NULL;
	xhci->dma_quiesced=true;
	xhci_free_quarantined_devices(xhci);
	check(!xhci->quarantined_devices&&!dma_is_coherent_allocation(xhci->dev,retained,1),"confirmed host halt retires the cached page exactly once");
done:
	if(xhci&&xdev){
		for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++)xhci_clear_endpoint_state(xhci,&xdev->endpoints[i]);
	}
	free(udev);
	free(xdev);
	free(xhci);
	log_info("xHCI bounce self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xhci_bounce,"xhci-bounce","Endpoint DMA reuse and quarantine lifetime",selftest,SELFTEST_DEFAULT);
