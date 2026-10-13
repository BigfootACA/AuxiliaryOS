/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "xhci-address-test"
#include"../../drivers/usb/host/xhci.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void address_case(xhci_controller*xhci,xhci_device*xdev,unsigned producer,unsigned cycle,bool bsr,uint64_t expected){
	xhci_endpoint*ep=&xdev->endpoints[1];
	xhci_ring*commands=&xhci->command_ring;
	xhci_trb pending={
		.parameter_lo=(uint32_t)(commands->dma+commands->enqueue*sizeof(xhci_trb)),
		.parameter_hi=(uint32_t)(commands->dma>>32),
		.status=(uint32_t)XHCI_COMP_SUCCESS<<24,
		.control=XHCI_TRB_TYPE(XHCI_TRB_COMMAND_COMPLETION)|((uint32_t)xdev->slot_id<<24),
	};
	xhci->pending_events=&pending;
	xhci->pending_event_count=1;
	ep->ring.enqueue=producer,ep->ring.cycle=cycle;
	uint32_t*control=xdev->input_context;
	uint32_t*context=(void*)((uint8_t*)xdev->input_context+2U*xhci->context_size);
	int error=xhci_address_device(xhci,xdev,bsr);
	check(!error&&!xhci->pending_event_count&&ep->configured,"Address Device consumes the real matching command completion");
	uint64_t dequeue=(uint64_t)context[2]|((uint64_t)context[3]<<32);
	check(
		dequeue==expected,
		"EP0 resumes at the producer and retains the current DCS, including a wrapped zero cycle"
	);
	check(
		control[1]==(BIT(0)|BIT(1))&&(context[1]>>16)==64,
		"Address Device still supplies Slot/EP0 add flags and the discovered max packet size"
	);
	xhci->pending_events=NULL;
}

static int selftest(void){
	passed=failed=0;
	xhci_controller*xhci=zalloc(sizeof(*xhci));
	xhci_device*xdev=zalloc(sizeof(*xdev));
	usb_device*udev=zalloc(sizeof(*udev));
	uint32_t*doorbells=zalloc(2U*sizeof(*doorbells));
	if(!check(xhci&&xdev&&udev&&doorbells,"allocate an isolated command/context fixture"))goto done;
	xhci->running=true;
	xhci->hcc_params=BIT(0);
	xhci->doorbells=(void*)doorbells;
	mutex_init(&xhci->command_lock,"xhci-address-command");
	mutex_init(&xhci->event_lock,"xhci-address-events");
	xdev->udev=udev;
	xdev->slot_id=1;
	xdev->speed_id=3;
	udev->port=1;
	udev->speed=USB_SPEED_HIGH;
	udev->descriptor.bMaxPacketSize0=64;
	xdev->input_context=dma_alloc_coherent(NULL,PAGE_SIZE,&xdev->input_dma);
	if(!check(xdev->input_context&&!xhci_ring_alloc(xhci,&xhci->command_ring,true),"allocate actual DMA input context and command ring"))goto done;
	/* The EP0 ring need not be executed by this mock controller. Keep its
	 * physical address above4GiB to also verify the high dequeue word. */
	xdev->endpoints[1].ring.dma=UINT64_C(0x123450000);
	xdev->endpoints[1].ring.count=XHCI_TRBS_PER_RING-1U;
	const unsigned context_sizes[]={32,64};
	const struct{
		unsigned producer,cycle;
		bool bsr;
		uint64_t expected;
	}cases[]={
		{0,1,true,UINT64_C(0x123450001)},
		{6,1,false,UINT64_C(0x123450061)},
		{XHCI_TRBS_PER_RING-1U,1,false,UINT64_C(0x123450ff1)},
		{3,0,false,UINT64_C(0x123450030)},
	};
	for(unsigned i=0;i<ARRAY_SIZE(context_sizes);i++){
		xhci->context_size=context_sizes[i];
		for(unsigned j=0;j<ARRAY_SIZE(cases);j++)
			address_case(xhci,xdev,cases[j].producer,cases[j].cycle,cases[j].bsr,cases[j].expected);
	}
done:
	if(xhci)xhci_ring_free(xhci,&xhci->command_ring);
	if(xdev&&xdev->input_context)dma_free_coherent(NULL,PAGE_SIZE,xdev->input_context,xdev->input_dma);
	free(doorbells);
	free(udev);
	free(xdev);
	free(xhci);
	log_info("xHCI address context self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xhci_address,"xhci-address","EP0 Address Device dequeue ownership",selftest,SELFTEST_DEFAULT);
