/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ohci-toggle-selftest"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb.h>
#include"../../drivers/usb/host/ohci-hcd/ohci-hcd.h"

#define TEST_PACKET 64U
#define TEST_TOGGLE_IN_TD BIT(25)
#define TEST_TOGGLE_VALUE BIT(24)

struct toggle_fixture{
	device dev;
	ohci_controller ohci;
	usb_device udev;
	usb_endpoint endpoint;
	ohci_device_state state;
	uint8_t*buffer;
	dma_addr_t dma;
	unsigned toggle;
	bool matched;
};

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

/* what the controller does to an endpoint: every packet flips the toggle and the last one is left in the ED */
static void run_schedule(struct toggle_fixture*fixture,ohci_transfer*transfer,bool control){
	ohci_controller*ohci=&fixture->ohci;
	uint32_t head=ohci_hc_to_cpu(ohci,transfer->ed->head);
	unsigned carry=!!(head&OHCI_ED_CARRY);
	for(unsigned i=0;i<transfer->td_count;i++){
		uint32_t info=ohci_hc_to_cpu(ohci,transfer->tds[i].info);
		unsigned packets=MAX((unsigned)((transfer->lengths[i]+TEST_PACKET-1U)/TEST_PACKET),1U);
		if(info&TEST_TOGGLE_IN_TD)carry=!!(info&TEST_TOGGLE_VALUE);
		if(control)fixture->toggle=i>0;
		if(carry!=(fixture->toggle&1U))fixture->matched=false;
		carry^=packets&1U;
		fixture->toggle^=packets&1U;
	}
	head=ohci_hc_to_cpu(ohci,transfer->ed->tail)|(carry?OHCI_ED_CARRY:0);
	transfer->ed->head=ohci_cpu_to_hc(ohci,head);
}

static bool transfer_once(struct toggle_fixture*fixture,usb_transfer_type type,uint8_t endpoint,size_t length,unsigned flags){
	ohci_bounce bounce={.cpu=fixture->buffer,.dma=length?fixture->dma:0,.length=length};
	ohci_transfer transfer;
	usb_urb urb={
		.dev=&fixture->udev,.endpoint=&fixture->endpoint,.type=type,.endpoint_address=endpoint,
		.transfer_buffer=fixture->buffer,.transfer_buffer_length=length,.transfer_flags=flags,
	};
	if(type==USB_TRANSFER_CONTROL)urb.setup_packet.bRequestType=endpoint&USB_DIR_IN;
	if(ohci_alloc_transfer(&fixture->ohci,&urb,&bounce,&transfer,&fixture->state))return false;
	fixture->matched=true;
	run_schedule(fixture,&transfer,type==USB_TRANSFER_CONTROL);
	ohci_update_toggle(&fixture->ohci,&urb,&transfer,&fixture->state,0);
	ohci_free_transfer(&fixture->ohci,&transfer);
	return fixture->matched;
}

static void endpoint_case(struct toggle_fixture*fixture,usb_transfer_type type,uint8_t endpoint){
	fixture->toggle=0;
	memzero(&fixture->state,sizeof(fixture->state));
	check(transfer_once(fixture,type,endpoint,TEST_PACKET,0),"start a fresh endpoint with DATA0");
	check(transfer_once(fixture,type,endpoint,13,0),"go on with DATA1 after one packet");
	check(transfer_once(fixture,type,endpoint,3U*TEST_PACKET,0),"go on with DATA0 after two packets");
	check(transfer_once(fixture,type,endpoint,0,0),"go on with DATA1 in an empty transfer");
	check(transfer_once(fixture,type,endpoint,2U*TEST_PACKET,0),"count an empty transfer as a packet");
	check(transfer_once(fixture,type,endpoint,TEST_PACKET,0),"keep the toggle over an even transfer");
}

static int ohci_toggle_selftest(void){
	struct toggle_fixture*fixture=zalloc(sizeof(*fixture));
	int r;
	if(!fixture)return ENOMEM;
	passed=failed=0;
	if((r=dma_set_mask_and_coherent(&fixture->dev,UINT32_MAX)))goto out;
	fixture->ohci.dev=&fixture->dev;
	fixture->udev.speed=USB_SPEED_FULL;
	fixture->udev.address=1;
	fixture->udev.descriptor.bMaxPacketSize0=TEST_PACKET;
	fixture->endpoint.max_packet_size=TEST_PACKET;
	fixture->buffer=dma_alloc_coherent(&fixture->dev,4U*TEST_PACKET,&fixture->dma);
	if(!fixture->buffer){
		r=ENOMEM;
		goto out;
	}
	endpoint_case(fixture,USB_TRANSFER_BULK,1);
	endpoint_case(fixture,USB_TRANSFER_BULK,USB_DIR_IN|1);
	endpoint_case(fixture,USB_TRANSFER_INTERRUPT,USB_DIR_IN|2);
	fixture->toggle=0;
	memzero(&fixture->state,sizeof(fixture->state));
	check(transfer_once(fixture,USB_TRANSFER_BULK,1,TEST_PACKET,USB_ZERO_PACKET)&&!fixture->toggle,
		"end a full bulk transfer with an empty DATA1 packet");
	check(transfer_once(fixture,USB_TRANSFER_BULK,1,TEST_PACKET,0)&&fixture->toggle,
		"start with DATA0 after the empty packet");
	check(transfer_once(fixture,USB_TRANSFER_CONTROL,USB_DIR_IN,18,0)&&
		transfer_once(fixture,USB_TRANSFER_CONTROL,0,0,0),
		"open every control transfer with DATA0 and go on with DATA1");
	check(fixture->state.toggle[0]==BIT(1),"leave the bulk toggle alone in a control transfer");
	dma_free_coherent(&fixture->dev,4U*TEST_PACKET,fixture->buffer,fixture->dma);
out:
	free(fixture);
	log_info("OHCI toggle self test done: %u passed, %u failed",passed,failed);
	return r?r:(failed?EIO:0);
}

REGISTER_DRIVER_SELFTEST(
	ohci_toggle,"ohci-toggle",
	"OHCI data toggle across transfers",ohci_toggle_selftest,SELFTEST_DEFAULT
);
