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

static void hub_case(xhci_controller *xhci, xhci_device *xdev,
		     uint16_t version, bool multi_tt, unsigned int command_type)
{
	xhci_ring *commands = &xhci->command_ring;
	unsigned int enqueue = commands->enqueue;
	dma_addr_t command_dma = commands->dma + enqueue * sizeof(xhci_trb);
	xhci_trb pending = {
		.parameter_lo = (uint32_t)command_dma,
		.parameter_hi = (uint32_t)(command_dma >> 32),
		.status = (uint32_t)XHCI_COMP_SUCCESS << 24,
		.control = XHCI_TRB_TYPE(XHCI_TRB_COMMAND_COMPLETION) |
			   ((uint32_t)xdev->slot_id << 24),
	};
	uint32_t *out = xdev->device_context;
	uint32_t *slot = (void *)((uint8_t *)xdev->input_context +
				 xhci->context_size);
	uint32_t *control = xdev->input_context;
	int error;

	xhci->version = version;
	memzero(out, PAGE_SIZE);
	out[0] = BIT(27) | (3U << 20) | BIT(25) | 3U;
	out[1] = 0x123456U;
	out[2] = 0x5ac00002U;
	out[3] = 0xf812007fU;
	xhci->pending_events = &pending;
	xhci->pending_event_count = 1;
	error = xhci_configure_hub(xhci, xdev, 4, 2, multi_tt);
	check(!error && !xhci->pending_event_count,
	      "Hub update consumes the matching command completion");
	check(XHCI_TRB_GET_TYPE(commands->trbs[enqueue].control) == command_type &&
	      XHCI_TRB_SLOT(commands->trbs[enqueue].control) == xdev->slot_id,
	      "Hub updates use the command required by the xHCI revision");
	check(control[0] == 0 && control[1] == BIT(0) && slot[3] == 0,
	      "Hub input context adds only the Slot and clears device state");
	check(slot[0] == (((out[0] | BIT(26)) & ~BIT(25)) |
			 (multi_tt ? BIT(25) : 0)),
	      "Hub and multi-TT flags retain the existing route and speed");
	check(slot[1] == (out[1] | (4U << 24)) &&
	      slot[2] == ((out[2] & ~(3U << 16)) | (2U << 16)),
	      "Hub port count and TT think time retain unrelated Slot fields");
	xhci->pending_events = NULL;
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
	xdev->device_context = dma_alloc_coherent(NULL, PAGE_SIZE, &xdev->device_dma);
	if (!check(xdev->device_context != NULL, "allocate a Hub output context"))
		goto done;
	for (unsigned int i = 0; i < ARRAY_SIZE(context_sizes); i++) {
		xhci->context_size = context_sizes[i];
		hub_case(xhci, xdev, 0x95, false, XHCI_TRB_EVALUATE_CONTEXT);
		hub_case(xhci, xdev, 0x96, true, XHCI_TRB_CONFIGURE_ENDPOINT);
		hub_case(xhci, xdev, 0x100, false, XHCI_TRB_CONFIGURE_ENDPOINT);
		hub_case(xhci, xdev, 0x110, true, XHCI_TRB_CONFIGURE_ENDPOINT);
	}
done:
	if(xhci)xhci_ring_free(xhci,&xhci->command_ring);
	if (xdev && xdev->device_context)
		dma_free_coherent(NULL, PAGE_SIZE, xdev->device_context, xdev->device_dma);
	if(xdev&&xdev->input_context)dma_free_coherent(NULL,PAGE_SIZE,xdev->input_context,xdev->input_dma);
	free(doorbells);
	free(udev);
	free(xdev);
	free(xhci);
	log_info("xHCI address context self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xhci_address,"xhci-address","EP0 Address Device dequeue ownership",selftest,SELFTEST_DEFAULT);
