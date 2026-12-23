// SPDX-License-Identifier: LGPL-3.0-or-later
/* Request boundaries and retirement use native helpers with RAM MMIO. */
#define TAG "dwc3-transfers-test"
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>

#define TEST_REQUEST_DMA UINT64_C(0x1234fffff000)
#define TEST_RING_DMA UINT64_C(0x5678abcdef00)
#define TEST_BOUNCE_DMA UINT64_C(0x9abc12345000)
#define TEST_COMMAND_SENTINEL 0x5a5a0000U

struct transfer_fixture {
	dwc3_gadget gadget;
	struct device dev;
	uint32_t registers[(DWC3_DEPCMD(3) + 4) / 4];
	uint32_t events[DWC3_EVENT_BUFFER_SIZE / 4];
	uint32_t cache[DWC3_EVENT_BUFFER_SIZE / 4];
	dwc3_trb trbs[DWC3_TRB_COUNT];
	dwc3_request request;
	dwc3_request pending[3];
};

static struct transfer_fixture *retained;
static unsigned int passed, failed, case_number;
static uint32_t command_phy_observed;

static void clear_command_fault(dwc3_gadget*g)
{
	g->command_failure.valid=false;
	g->command_fault=false;
	g->command_recovery_failed=false;
}

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: case %u: %s", case_number, message);
	}
}

static dwc3_ep *prepare(struct transfer_fixture *fixture, unsigned int type,
			bool in, size_t length, bool zero, bool short_not_ok)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = &g->eps[in ? 3 : 2];
	dwc3_request *request = &fixture->request;

	case_number++;
	memzero(ep, sizeof(*ep));
	memzero(request, sizeof(*request));
	ep->gadget = g;
	ep->ep.gadget = &g->gadget;
	ep->physical = in ? 3 : 2;
	ep->direction_in = in;
	ep->type = type;
	ep->desired_packet = 512;
	ep->trbs = fixture->trbs;
	ep->trbs_dma = TEST_RING_DMA;
	request->dep = ep;
	request->direction_in = in;
	request->transfer_length = length;
	request->request.ep = &ep->ep;
	request->request.dma = TEST_REQUEST_DMA;
	request->request.length = length;
	request->request.zero = zero;
	request->request.short_not_ok = short_not_ok;
	return ep;
}

static void allocation_requests(struct transfer_fixture *fixture)
{
	static const size_t sizes[] = {
		DWC3_EVENT_BUFFER_SIZE, 2 * sizeof(dwc3_trb), DWC3_SETUP_BUFFER_SIZE,
		DWC3_BOUNCE_SIZE, 30 * sizeof(dwc3_trb) * DWC3_TRB_COUNT,
		256, PAGE_SIZE + 37, 65536,
	};
	dwc3_gadget *g = &fixture->gadget;

	g->dma_dev = &fixture->dev;
	g->address_width = 64;
	for (unsigned int i = 0; i < ARRAY_SIZE(sizes); i++) {
		dma_addr_t dma;
		size_t alignment = PAGE_SIZE;
		void *cpu = dma_alloc_coherent(g->dma_dev, sizes[i], &dma);

		case_number++;
		while (alignment < sizes[i])
			alignment *= 2;
		check(cpu && !(dma & (alignment - 1)),
		      "USB event, TRB and request allocations preserve coherent order alignment");
		if (!cpu)
			continue;
		for (unsigned int in = 0; in < 2; in++) {
			dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, in,
					      sizes[i], false, false);
			dwc3_request *request = &fixture->request;
			int r;

			request->request.buf = cpu;
			r = dwc3_map_request(ep, request, in);
			check(!r && request->request.dma == dma && request->mapped_owned,
			      "USB request aliases the complete coherent buffer in either direction");
			if (!r) {
				if (in)
					check(dma_free_coherent_checked(g->dma_dev, sizes[i], cpu, dma) == EBUSY,
					      "a mapped USB request pins its coherent backing");
				dwc3_unmap_request(g, request);
				check(!request->request.dma_mapped && !request->mapped_owned,
				      "USB completion releases its DMA alias");
			}
		}
		check(!dma_free_coherent_checked(g->dma_dev, sizes[i], cpu, dma) &&
		      !dma_device_has_mappings(g->dma_dev),
		      "USB buffer retirement leaves no allocation or request mapping");
	}
}

static void rejected_requests(struct transfer_fixture *fixture)
{
	char buffer[4] = { 0 };
	dwc3_gadget *g = &fixture->gadget;
	const int errors[] = { ESHUTDOWN, EINVAL, EOVERFLOW };

	for (unsigned int in = 0; in < 2; in++) {
		for (unsigned int i = 0; i < ARRAY_SIZE(errors); i++) {
			dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, in,
					      sizeof(buffer), false, false);
			dwc3_request *request = &fixture->request;

			request->request.buf = i == 1 ? NULL : buffer;
			fixture->dev.dma_stopped = i == 0;
			fixture->dev.dma_mask = i == 2 ? 1 : 0;
			check(dwc3_map_request(ep, request, in) == errors[i] && errno == errors[i],
			      "request mapping preserves the original DMA rejection errno");
			check(request->request.dma == UINT64_MAX && !request->mapped_owned &&
			      !request->request.dma_mapped && !dma_device_has_mappings(g->dma_dev),
			      "a rejected request has no DMA ownership to retire");
		}
	}
	fixture->dev.dma_stopped = false;
	fixture->dev.dma_mask = 0;
}

static void check_link(dwc3_ep *ep, unsigned int used)
{
	dwc3_trb *link = &ep->trbs[DWC3_TRB_USABLE];

	check(link->bpl == (uint32_t)TEST_RING_DMA &&
	      link->bph == (uint32_t)(TEST_RING_DMA >> 32) && !link->size &&
	      link->ctrl == (DWC3_TRBCTL_LINK | DWC3_TRB_CTRL_HWO),
	      "preserve the reserved link TRB and full ring DMA address");
	if (used < DWC3_TRB_USABLE) {
		dwc3_trb *next = &ep->trbs[used];

		check(!next->bpl && !next->bph && !next->size && !next->ctrl,
		      "leave the first unused TRB outside the request");
	}
}

static void check_actual(dwc3_ep *ep, dwc3_request *request)
{
	check(!dwc3_request_actual_locked(ep, request),
	      "an untouched descriptor reports no completed data");
	for (unsigned int i = 0; i < request->total_trbs; i++) {
		ep->trbs[i].size &= ~DWC3_TRB_SIZE_MASK;
		ep->trbs[i].ctrl |= DWC3_TRB_CTRL_HWO;
	}
	check(dwc3_request_actual_locked(ep, request) == request->request.length,
	      "count payload bytes without adding OUT padding or IN ZLP");
	for (unsigned int i = 0; i < request->total_trbs; i++)
		check(!(ep->trbs[i].ctrl & DWC3_TRB_CTRL_HWO),
		      "actual accounting retires ownership of every request TRB");
}

static void finite_layout(struct transfer_fixture *fixture, unsigned int type,
			  bool in, size_t length, bool zero, bool short_not_ok)
{
	dwc3_ep *ep = prepare(fixture, type, in, length, zero, short_not_ok);
	dwc3_request *request = &fixture->request;
	unsigned int data = length / DWC3_TRB_SIZE_MASK +
			    !!(length % DWC3_TRB_SIZE_MASK);
	bool extra = !in ? !length || !!(length % 512) :
		     length && zero && !(length % 512);
	unsigned int total;
	size_t offset = 0;
	int r;

	if (!length && in)
		data = 1;
	total = data + extra;
	r = dwc3_prepare_request_trbs_locked(ep, request, 0);
	check(!r && request->data_trbs == data && request->total_trbs == total,
	      "prepare the payload and optional short-packet boundary");
	if (r)
		return;
	for (unsigned int i = 0; i < data; i++) {
		dwc3_trb *trb = &ep->trbs[i];
		dma_addr_t dma = length ? TEST_REQUEST_DMA + offset : TEST_BOUNCE_DMA;
		size_t amount = MIN(length - offset, (size_t)DWC3_TRB_SIZE_MASK);
		uint32_t control = DWC3_TRBCTL_NORMAL | DWC3_TRB_CTRL_HWO;

		if (!in) {
			control |= DWC3_TRB_CTRL_CSP;
			if (short_not_ok)
				control |= DWC3_TRB_CTRL_ISP_IMI;
		}
		check(trb->bpl == (uint32_t)dma && trb->bph == (uint32_t)(dma >> 32) &&
		      trb->size == amount, "encode each bounded payload span including DMA carry");
		if (i + 1 < total)
			control |= DWC3_TRB_CTRL_CHN;
		else
			control |= DWC3_TRB_CTRL_IOC;
		check(trb->ctrl == control,
		      "chain payload TRBs with Linux OUT continuation and interrupt flags");
		offset += amount;
	}
	if (extra) {
		dwc3_trb *trb = &ep->trbs[data];

		check(trb->bpl == (uint32_t)TEST_BOUNCE_DMA &&
		      trb->bph == (uint32_t)(TEST_BOUNCE_DMA >> 32) &&
		      trb->size == (in ? 0 : 512 - length % 512),
		      "use bounce storage for OUT padding or the IN zero packet");
		check(trb->ctrl == (DWC3_TRBCTL_NORMAL | DWC3_TRB_CTRL_HWO |
				    DWC3_TRB_CTRL_IOC | (!in ? DWC3_TRB_CTRL_CSP : 0) |
				    (!in && short_not_ok ? DWC3_TRB_CTRL_ISP_IMI : 0)),
		      "the extra terminal TRB keeps the Linux OUT continuation flags");
	}
	check_link(ep, total);
	check_actual(ep, request);
}

static void preserved_layout(struct transfer_fixture *fixture, bool in,
			     bool streams, bool mst, size_t length)
{
	dwc3_ep *ep = prepare(fixture, streams ? USB_ENDPOINT_XFER_BULK :
			      USB_ENDPOINT_XFER_ISOC, in, length, true, !in);
	dwc3_gadget *g = &fixture->gadget;
	dwc3_request *request = &fixture->request;
	unsigned int data = length / DWC3_TRB_SIZE_MASK +
			    !!(length % DWC3_TRB_SIZE_MASK);
	size_t offset = 0;
	int r;

	ep->stream_capable = streams;
	g->mst_capable = mst;
	request->request.zero = !streams;
	request->request.stream_id = 7;
	r = dwc3_prepare_request_trbs_locked(ep, request, 37);
	check(!r && request->data_trbs == data && request->total_trbs == data,
	      "preserve stream and isochronous descriptor counts");
	if (r)
		return;
	for (unsigned int i = 0; i < data; i++) {
		dwc3_trb *trb = &ep->trbs[i];
		dma_addr_t dma = TEST_REQUEST_DMA + offset;
		size_t amount = MIN(length - offset, (size_t)DWC3_TRB_SIZE_MASK);
		uint32_t control = DWC3_TRB_CTRL_HWO;
		uint32_t size = amount;

		if (streams)
			control |= DWC3_TRBCTL_NORMAL | DWC3_TRB_CTRL_SID_SOFN(7);
		else if (!i) {
			control |= DWC3_TRBCTL_ISOCHRONOUS_FIRST |
				   DWC3_TRB_CTRL_SID_SOFN(37);
			size |= DWC3_TRB_SIZE_PCM1(length <= 512 ? 0 :
						 length <= 1024 ? 1 : 2);
		} else
			control |= DWC3_TRBCTL_ISOCHRONOUS;
		if ((streams && mst) || (!streams && !in))
			control |= DWC3_TRB_CTRL_CSP;
		if (!in)
			control |= DWC3_TRB_CTRL_ISP_IMI;
		if (i + 1 < data)
			control |= DWC3_TRB_CTRL_CHN;
		else {
			control |= DWC3_TRB_CTRL_IOC;
			if (streams && !mst)
				control |= DWC3_TRB_CTRL_LST;
		}
		check(trb->ctrl == control && trb->size == size &&
		      trb->bpl == (uint32_t)dma && trb->bph == (uint32_t)(dma >> 32),
		      "retain legacy stream LST, MST CSP and ISO frame/mult rules");
		offset += amount;
	}
	check_link(ep, data);
	check_actual(ep, request);
	g->mst_capable = false;
}

static void config_events(struct transfer_fixture *fixture, unsigned int type,
			  bool in, bool streams, bool mst)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, type, in, 512, false, false);
	usb_endpoint_descriptor descriptor = {
		.bmAttributes = type,
		.wMaxPacketSize = 512,
	};
	usb_ss_endpoint_comp_descriptor companion = {
		.bmAttributes = streams ? 1 : 0,
	};
	uint32_t events = DWC3_DEPCFG_XFER_IN_PROGRESS_EN;
	uint32_t parameter;
	int r;

	g->mst_capable = mst;
	if (type == USB_ENDPOINT_XFER_ISOC)
		events |= DWC3_DEPCFG_XFER_NOT_READY_EN;
	if (streams)
		events |= DWC3_DEPCFG_XFER_COMPLETE_EN;
	if (streams)
		events |= DWC3_DEPCFG_STREAM_CAPABLE | DWC3_DEPCFG_STREAM_EVENT_EN;
	r = dwc3_hw_enable_ep_locked(ep, &descriptor, streams ? &companion : NULL,
				     DWC3_DEPCFG_ACTION_INIT);
	check(r == ETIMEDOUT && !ep->hw_enabled,
	      "RAM configuration does not invent hardware command completion");
	parameter = dwc3_readl(g, DWC3_DEPCMDPAR1(ep->physical));
	check(parameter == (events | DWC3_DEPCFG_EP_NUMBER(ep->physical)),
	      "enable Linux progress events and completion only for stream requests");
	clear_command_fault(g);
	g->mst_capable = false;
}

static void fifo_resize(struct transfer_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, true, 24, false, false);
	usb_endpoint_descriptor descriptor = {
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = 512,
	};
	uint32_t fifo;

	g->tx_fifo_resize = true;
	g->num_in_eps = 1;
	g->hwparams0 = 64U << 8;
	g->hwparams7 = 4096U;
	/* SuperSpeed bulk burst sizing is expressed as desired_burst + one packet. */
	g->gadget.speed = USB_SPEED_SUPER;
	dwc3_writel(g, DWC3_GTXFIFOSIZ(0), 32U);
	dwc3_clear_tx_fifos_locked(g);
	check(g->last_fifo_depth == 32U && !g->fifo_resized && !ep->fifo_resized,
	      "reset TX FIFO allocation from the EP0 depth");
	check(!dwc3_resize_tx_fifo_locked(ep, &descriptor),
	      "allocate a bulk IN FIFO when the device tree requests resizing");
	fifo = dwc3_readl(g, DWC3_GTXFIFOSIZ(1));
	check((fifo & 0xffffU) > 130U && (fifo >> 16) == 32U &&
	      ep->fifo_resized && g->fifo_resized,
	      "program a two-packet FIFO after the EP0 allocation");
	dwc3_writel(g, DWC3_GTXFIFOSIZ(1), TEST_COMMAND_SENTINEL);
	check(!dwc3_resize_tx_fifo_locked(ep, &descriptor) &&
	      dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) == TEST_COMMAND_SENTINEL,
	      "do not resize an endpoint FIFO twice");
	dwc3_clear_tx_fifos_locked(g);
	check(!dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) && !ep->fifo_resized,
	      "clear endpoint FIFOs and their resize state on controller reset");
	check(dwc3_burst_limit(g, 3U) == 5U, "cap the IN burst at six FIFO packets");
	g->hwparams7 = 427U;
	check(dwc3_burst_limit(g, 3U) == 2U, "limit the IN burst to what the FIFO RAM holds");
	check(!dwc3_resize_tx_fifo_locked(ep, &descriptor), "allocate a one-packet FIFO");
	uint32_t single = dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) & 0xffffU;
	dwc3_clear_tx_fifos_locked(g);
	g->gadget.speed = USB_SPEED_SUPER;
	ep->desired_burst = 2U;
	check(!dwc3_resize_tx_fifo_locked(ep, &descriptor) &&
	      (dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) & 0xffffU) - 1U == 3U * (single - 1U),
	      "back every packet of the advertised burst with FIFO space");
	/* A burst endpoint and a plain one (ADB) must both fit in either order. */
	dwc3_ep *plain = &g->eps[5];
	memzero(plain, sizeof(*plain));
	plain->gadget = g;
	plain->physical = 5;
	plain->direction_in = true;
	unsigned int endpoints = g->num_eps;
	g->num_eps = 6;
	g->num_in_eps = 3;
	g->hwparams7 = 32U + 3U * single + 1U + 2U * (single - 1U);
	check(dwc3_burst_limit(g, 3U) == 2U, "reserve a packet for every other IN endpoint");
	for (unsigned int first = 0; first < 2; first++) {
		dwc3_clear_tx_fifos_locked(g);
		ep->desired_burst = 2U;
		check(!dwc3_resize_tx_fifo_locked(first ? plain : ep, &descriptor) &&
		      !dwc3_resize_tx_fifo_locked(first ? ep : plain, &descriptor),
		      "allocate both IN FIFOs without running out of RAM");
		check((dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) & 0xffffU) - 1U == 3U * (single - 1U) &&
		      (dwc3_readl(g, DWC3_GTXFIFOSIZ(2)) & 0xffffU) == single,
		      "keep the whole burst beside a one-packet FIFO");
	}
	dwc3_clear_tx_fifos_locked(g);
	g->num_eps = endpoints;
	g->num_in_eps = 1;
	g->hwparams7 = 427U;
	ep->desired_burst = 0;
	g->gadget.speed = USB_SPEED_HIGH;
	g->tx_fifo_resize = false;
	dwc3_writel(g, DWC3_GTXFIFOSIZ(1), 394U);
	check(dwc3_burst_limit(g, 3U) == 2U, "take the IN burst from a fixed FIFO");
}

static void command_completion(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	if (offset == DWC3_DEPCMD(3))
		command_phy_observed = dwc3_readl(g, DWC3_GUSB2PHYCFG(0));
	if ((offset == DWC3_DEPCMD(2) || offset == DWC3_DEPCMD(3)) &&
	    (value & DWC3_DEPCMD_CMDACT))
		value &= ~DWC3_DEPCMD_CMDACT;
	mmio_write32(g->base + offset, value);
}

static void command_phy_policy(struct transfer_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, true, 24, false, false);
	uint32_t bits = DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM;
	uint32_t original = bits | BIT(20);
	unsigned int commands[] = { DWC3_DEPCMD_STARTTRANSFER, DWC3_DEPCMD_ENDTRANSFER };

	g->write_reg = command_completion;
	for (usb_speed speed = USB_SPEED_HIGH; speed <= USB_SPEED_SUPER; speed++) {
		g->gadget.speed = speed;
		for (unsigned int i = 0; i < ARRAY_SIZE(commands); i++) {
			bool clear = speed <= USB_SPEED_HIGH ||
				     commands[i] == DWC3_DEPCMD_ENDTRANSFER;

			dwc3_writel(g, DWC3_GUSB2PHYCFG(0), original);
			command_phy_observed = UINT32_MAX;
			check(!dwc3_dep_command_locked(ep, commands[i], 0, 0, 0),
			      "issue the native command under USB2 PHY suspend policy");
			check(command_phy_observed == (clear ? original & ~bits : original),
			      "clear PHY suspend and sleep before HS commands and EndTransfer");
			check(dwc3_readl(g, DWC3_GUSB2PHYCFG(0)) == original,
			      "restore the exact USB2 PHY policy after command completion");
		}
	}
	g->gadget.speed = USB_SPEED_HIGH;
	g->write_reg = NULL;
}

static void zero_resource(struct transfer_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, false, 24, false, false);
	int r;

	ep->hw_enabled = true;
	g->write_reg = command_completion;
	r = dwc3_start_request_locked(ep, &fixture->request);
	check(!r && ep->active == &fixture->request && ep->transfer_started &&
	      !ep->resource_index,
	      "accept a completed StartTransfer whose first resource index is zero");
	check(!dwc3_end_transfer_locked(ep, true) && !ep->transfer_started,
	      "use resource index zero for the matching EndTransfer");
	g->write_reg = NULL;
}

static void low_power_queue(struct transfer_fixture *fixture, usb_speed speed,
			    unsigned int link, bool in, bool resume)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, in, 24, false, false);
	dwc3_request *request = &fixture->request;
	bool suspended = link == DWC3_LINK_STATE_U3;
	dma_addr_t dma;
	void *buffer;
	int r;

	g->gadget.speed = speed;
	g->running = g->connected = true;
	g->suspended = false;
	g->write_reg = command_completion;
	ep->ep.ops = &dwc3_ep_ops;
	ep->ep.address = (ep->physical >> 1) | (in ? USB_DIR_IN : 0);
	ep->ep.enabled = true;
	ep->configured = ep->hw_enabled = true;
	buffer = dma_alloc_coherent(g->dma_dev, 24, &dma);
	check(buffer != NULL, "allocate a real bulk payload for link-power queueing");
	if (!buffer)
		return;
	request->request.buf = buffer;
	request->request.allocated = true;
	if (resume)
		dwc3_device_event(g, DWC3_DEVICE_EVENT_LINK_STATUS, DWC3_LINK_STATE_U3);
	dwc3_device_event(g, DWC3_DEVICE_EVENT_LINK_STATUS, link);
	check(g->suspended == suspended,
	      "only U3 or USB2 L2 suspends transfer submission");
	g->suspended = !suspended;
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	r = usb_ep_queue(&ep->ep, &request->request);
	if (suspended) {
		check(!r && request->request.queued && !request->started && !ep->active &&
		      ep->pending_head == request &&
		      dwc3_readl(g, DWC3_DEPCMD(ep->physical)) == TEST_COMMAND_SENTINEL,
		      "U3 and USB2 L2 defer StartTransfer even without a suspend notification");
		dwc3_device_event(g, resume ? DWC3_DEVICE_EVENT_WAKEUP :
				  DWC3_DEVICE_EVENT_LINK_STATUS, DWC3_LINK_STATE_U0);
	}
	check(!r && request->request.queued && request->started && ep->active == request,
	      "start native bulk transfers in U0, U1, U2 and USB2 L1");
	if (request->request.queued)
		r = usb_ep_dequeue(&ep->ep, &request->request);
	check(!r && !request->request.queued && !ep->active && !ep->pending_head,
	      "retire the native link-power request without losing ownership");
	check(!dma_free_coherent_checked(g->dma_dev, 24, buffer, dma),
	      "release the link-power payload after native DMA cleanup");
	g->suspended = false;
	g->link_state = DWC3_LINK_STATE_U0;
	g->gadget.speed = USB_SPEED_HIGH;
	g->write_reg = NULL;
}

static bool wait_for_position(dwc3_gadget *g, unsigned int position)
{
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) && __atomic_load_n(&g->event_pos, __ATOMIC_ACQUIRE) == position && !(dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK)",__FILE__,__LINE__);
		do {
			if (!__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) &&
			    __atomic_load_n(&g->event_pos, __ATOMIC_ACQUIRE) == position &&
			    !(dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK))
				return true;
			task_msleep(1);
		} while (((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool inject_event(struct transfer_fixture *fixture, unsigned int event,
			 unsigned int status)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = fixture->request.dep;
	unsigned int position = (g->event_pos + 4) % DWC3_EVENT_BUFFER_SIZE;
	uintn_t flags;
	bool captured;
	int r;

	if (g->event_worker) {
		check(false, "capture a RAM event only after its previous consumer joined");
		return false;
	}
	fixture->events[g->event_pos / 4] = (ep->physical << 1) | (event << 6) |
						 (status << 12);
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 4);
	flags = spinlock_lock_irqsave(&g->lock);
	captured = dwc3_irq_handler(0, g);
	/* RAM needs an explicit acknowledgment before the worker can drain it. */
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 0);
	spinlock_unlock_irqrestore(&g->lock, flags);
	check(captured, "publish an endpoint event through the native RAM IRQ");
	r = dwc3_start_event_worker(g);
	check(!r, "start the real worker with an already captured event batch");
	if (r)
		return false;
	if (!wait_for_position(g, position)) {
		check(false, "finish the native endpoint event batch");
		return false;
	}
	check(true, "finish the native endpoint event batch");
	r = dwc3_stop_event_worker(g);
	check(!r && !g->event_worker, "join the event consumer before preparing the next request");
	return !r;
}

static bool retirement_event(struct transfer_fixture *fixture, unsigned int type,
			     bool in, bool streams, bool short_not_ok)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, type, in, in ? 512 : 24, in, short_not_ok);
	dwc3_request *request = &fixture->request;
	uint32_t command = DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_PARAM(9) |
			   DWC3_DEPCMD_HIPRI_FORCERM | DWC3_DEPCMD_CMDACT;
	unsigned int status = !in ? DWC3_DEPEVT_STATUS_SHORT : 0;
	size_t actual = in ? 512 : 17;
	int r;

	ep->stream_capable = streams;
	g->mst_capable = streams;
	r = dwc3_prepare_request_trbs_locked(ep, request, 0);
	check(!r, "prepare a real request before injecting endpoint completion");
	if (r)
		return false;
	ep->active = request;
	ep->transfer_started = true;
	ep->resource_index = 9;
	request->started = true;
	request->request.allocated = true;
	request->request.queued = true;
	request->request.status = EINPROGRESS;
	ep->trbs[0].size = in ? 0 : 7;
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	dwc3_writel(g, DWC3_GUSB2PHYCFG(0), DWC3_GUSB2PHYCFG_SUSPHY |
		    DWC3_GUSB2PHYCFG_ENBLSLPM);
	if (!inject_event(fixture, DWC3_DEPEVT_XFERINPROGRESS, status))
		return false;
	check(!ep->active && !ep->transfer_started && !ep->resource_index &&
	      !request->started && !request->request.queued && request->request.allocated,
	      "retire the resource and give the allocated request back exactly once");
	check(request->request.actual == actual &&
	      request->request.status == (!in && short_not_ok ? EREMOTEIO : 0),
	      "report actual payload and OUT short-not-ok status through native giveback");
	check(dwc3_readl(g, DWC3_DEPCMD(ep->physical)) ==
	      command, "progress retires the finite transfer resource with EndTransfer");
	check(dwc3_readl(g, DWC3_GUSB2PHYCFG(0)) ==
	      (DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM),
	      "preserve PHY sleep policy after retirement");
	for (unsigned int i = 0; i < request->total_trbs; i++)
		check(!(ep->trbs[i].ctrl & DWC3_TRB_CTRL_HWO),
		      "clear owned payload and bounce descriptors before request reuse");
	check_link(ep, request->total_trbs);
	g->mst_capable = false;
	return true;
}

static bool fault_event(struct transfer_fixture *fixture, unsigned int type,
			bool in, bool progress)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, type, in, 24, false, true);
	dwc3_request *request = &fixture->request;
	dwc3_request *late = &fixture->pending[2];
	usb_endpoint_descriptor descriptor = {
		.bmAttributes = type,
		.wMaxPacketSize = 512,
	};
	uint32_t command = DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_PARAM(9) |
			   DWC3_DEPCMD_HIPRI_FORCERM | DWC3_DEPCMD_CMDACT;
	int r;

	ep->ep.ops = &dwc3_ep_ops;
	ep->ep.address = (ep->physical >> 1) | (in ? USB_DIR_IN : 0);
	ep->ep.enabled = true;
	ep->configured = ep->hw_enabled = true;
	g->running = g->connected = true;
	r = dwc3_prepare_request_trbs_locked(ep, request, 0);
	check(!r, "prepare an owned finite request before a hardware bus error");
	if (r)
		return false;
	ep->active = request;
	ep->transfer_started = true;
	ep->resource_index = 9;
	request->started = true;
	request->request.allocated = request->request.queued = true;
	request->request.status = EINPROGRESS;
	ep->trbs[0].size = 7;
	memzero(fixture->pending, sizeof(fixture->pending));
	for (unsigned int i = 0; i < ARRAY_SIZE(fixture->pending); i++) {
		dwc3_request *pending = &fixture->pending[i];

		pending->dep = ep;
		pending->request.ep = &ep->ep;
		pending->request.allocated = true;
		pending->request.status = EINPROGRESS;
		if (i < 2) {
			pending->request.length = 10 + i;
			pending->request.queued = true;
			dwc3_pending_append(ep, pending);
		}
	}
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	if (!inject_event(fixture, progress ? DWC3_DEPEVT_XFERINPROGRESS :
			  DWC3_DEPEVT_XFERCOMPLETE, DWC3_DEPEVT_STATUS_BUSERR))
		return false;
	check(ep->transfer_fault && !ep->active && !ep->transfer_started &&
	      !ep->resource_index && !ep->pending_head && !ep->pending_tail,
	      "latch finite BUSERR and drain ownership without starting the next request");
	check(!request->started && !request->request.queued &&
	      request->request.status == EIO && request->request.actual == 17,
	      "BUSERR overrides short-not-ok while returning the completed payload count");
	for (unsigned int i = 0; i < 2; i++) {
		dwc3_request *pending = &fixture->pending[i];

		check(!pending->started && !pending->request.queued && !pending->next &&
		      pending->request.status == EIO && !pending->request.actual,
		      "return every pending request with EIO and no fabricated DMA progress");
	}
	check(dwc3_readl(g, DWC3_DEPCMD(ep->physical)) ==
	      (progress ? command : TEST_COMMAND_SENTINEL),
	      "BUSERR progress synchronously stops while terminal BUSERR is already retired");
	check(usb_ep_queue(&ep->ep, &late->request) == ESHUTDOWN &&
	      !late->request.queued && !late->started && !ep->active && !ep->pending_head,
	      "the latched endpoint rejects a real generic queue before mapping or start");
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	dwc3_pending_append(ep, late);
	check(!dwc3_start_next_locked(ep) && !ep->active && ep->pending_head == late &&
	      !late->started && dwc3_readl(g, DWC3_DEPCMD(ep->physical)) == TEST_COMMAND_SENTINEL,
	      "the start helper leaves pending ownership intact behind the fault gate");
	dwc3_pending_remove(ep, late);
	for (unsigned int i = 0; i < 3; i++)
		dwc3_writel(g, DWC3_DEPCMDPAR2(ep->physical) + i * 4, TEST_COMMAND_SENTINEL);
	check(dwc3_hw_enable_ep_locked(ep, &descriptor, NULL, DWC3_DEPCFG_ACTION_INIT) == EIO,
	      "hardware endpoint re-enable cannot bypass a latched transfer fault");
	for (unsigned int i = 0; i < 4; i++)
		check(dwc3_readl(g, DWC3_DEPCMDPAR2(ep->physical) + i * 4) == TEST_COMMAND_SENTINEL,
		      "faulted endpoint configuration leaves every command register untouched");
	dwc3_writel(g, DWC3_DEPCMD(0), TEST_COMMAND_SENTINEL);
	check(dwc3_start_configuration_locked(g, 2) == EIO && ep->transfer_fault &&
	      dwc3_readl(g, DWC3_DEPCMD(0)) == TEST_COMMAND_SENTINEL,
	      "configuration two cannot erase a fault or issue an endpoint command");
	check(dwc3_start_configuration_locked(g, 0) == ETIMEDOUT && ep->transfer_fault,
	      "an uncompleted configuration zero cannot clear the fault fence");
	clear_command_fault(g);
	if (!inject_event(fixture, DWC3_DEPEVT_XFERCOMPLETE, 0))
		return false;
	check(ep->transfer_fault && !ep->active && !ep->pending_head &&
	      !late->request.queued && late->request.status == ESHUTDOWN &&
	      request->request.status == EIO && fixture->pending[0].request.status == EIO &&
	      fixture->pending[1].request.status == EIO &&
	      dwc3_readl(g, DWC3_DEPCMD(ep->physical)) == TEST_COMMAND_SENTINEL,
	      "a late terminal event cannot complete a rejected request or erase the fault fence");
	return true;
}

static int cancellation_cache(struct transfer_fixture *fixture, unsigned int type, bool in)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep;
	dwc3_request *old = &fixture->request;
	dwc3_request *next = &fixture->pending[0];
	unsigned int position = (g->event_pos + 4) % DWC3_EVENT_BUFFER_SIZE;
	uint32_t raw;
	uintn_t flags;
	int r;

	memzero(&g->eps[2], 2 * sizeof(*ep));
	ep = prepare(fixture, type, in, 24, false, false);
	raw = (ep->physical << 1) | (DWC3_DEPEVT_XFERCOMPLETE << 6);
	ep->ep.ops = &dwc3_ep_ops;
	ep->ep.address = (ep->physical >> 1) | (in ? USB_DIR_IN : 0);
	ep->ep.enabled = true;
	ep->configured = ep->hw_enabled = true;
	g->running = g->connected = true;
	r = dwc3_prepare_request_trbs_locked(ep, old, 0);
	check(!r, "prepare the old transfer before caching its terminal event");
	if (r)
		return r;
	ep->active = old;
	ep->transfer_started = true;
	ep->resource_index = 9;
	old->started = true;
	old->request.allocated = old->request.queued = true;
	old->request.status = EINPROGRESS;
	ep->trbs[0].size = 7;
	memzero(fixture->pending, sizeof(fixture->pending));
	next->dep = ep;
	next->request.ep = &ep->ep;
	next->request.allocated = true;
	check(!usb_ep_queue(&ep->ep, &next->request) && ep->active == old &&
	      ep->pending_head == next && next->request.queued && !next->started,
	      "queue a second real request behind the active hardware resource");
	fixture->events[g->event_pos / 4] = raw;
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 4);
	flags = spinlock_lock_irqsave(&g->lock);
	check(dwc3_irq_handler(0, g), "cache the old terminal event through the real IRQ");
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 0);
	spinlock_unlock_irqrestore(&g->lock, flags);
	check(g->event_pending && g->event_count == 4 &&
	      fixture->cache[g->event_pos / 4] == raw,
	      "retain the captured terminal batch while its consumer has not started");
	r = usb_ep_dequeue(&ep->ep, &old->request);
	check(!r && !old->request.queued && !old->started &&
	      old->request.status == ECONNRESET && old->request.actual == 17,
	      "cancel the old request through the generic and native dequeue path");
	check(ep->restart_pending && !ep->active && !ep->transfer_started &&
	      !ep->resource_index && ep->pending_head == next && ep->pending_tail == next &&
	      next->request.queued && next->request.status == EINPROGRESS && !next->started,
	      "cancellation fences the queued successor before cached events can retire it");
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	check(dwc3_start_configuration_locked(g, 2) == EBUSY && ep->restart_pending,
	      "configuration two preserves queued ownership behind the restart fence");
	/* Prevent a real START command after the worker releases the software fence. */
	ep->hw_enabled = false;
	r = dwc3_start_event_worker(g);
	check(!r, "start the real consumer with an IRQ batch and cancellation already pending");
	if (r)
		return r;
	if (!wait_for_position(g, position)) {
		check(false, "drain the cached old completion before releasing the restart fence");
		return EIO;
	}
	check(!ep->restart_pending && !ep->active && ep->pending_head == next &&
	      ep->pending_tail == next && next->request.queued && !next->started &&
	      next->request.status == EINPROGRESS && !next->request.actual &&
	      old->request.status == ECONNRESET && !g->event_count && !g->event_pending &&
	      !dwc3_readl(g, DWC3_GEVNTCOUNT(0)),
	      "the worker drains old completion without giving back the queued successor");
	check(dwc3_readl(g, DWC3_DEPCMD(ep->physical)) == TEST_COMMAND_SENTINEL,
	      "the cache drain neither repeats EndTransfer nor starts disabled hardware");
	check(!usb_ep_dequeue(&ep->ep, &next->request) && !next->request.queued &&
	      next->request.status == ECONNRESET && !ep->pending_head && !ep->pending_tail,
	      "cancel the preserved successor through its real pending queue cleanup");
	r = dwc3_stop_event_worker(g);
	check(!r && !g->event_worker, "join the cached completion worker before fixture reuse");
	return r;
}

static int overflow_fence(struct transfer_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, false, 0, false, false);
	dwc3_request *request = &fixture->request;
	uintn_t flags;
	bool captured;
	int r;

	ep->ep.ops = &dwc3_ep_ops;
	ep->ep.address = 1;
	ep->ep.enabled = true;
	ep->configured = ep->hw_enabled = true;
	ep->restart_pending = true;
	g->running = g->connected = true;
	request->request.allocated = true;
	check(!usb_ep_queue(&ep->ep, &request->request) && request->request.queued &&
	      ep->pending_head == request && !ep->active,
	      "queue a real request behind the restart fence before event overflow");
	dwc3_writel(g, DWC3_DEPCMD(ep->physical), TEST_COMMAND_SENTINEL);
	dwc3_writel(g, DWC3_GEVNTSIZ(0), DWC3_EVENT_BUFFER_SIZE);
	g->expected_event_overflow = 2 * DWC3_EVENT_BUFFER_SIZE;
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 2 * DWC3_EVENT_BUFFER_SIZE);
	flags = spinlock_lock_irqsave(&g->lock);
	captured = dwc3_irq_handler(0, g);
	spinlock_unlock_irqrestore(&g->lock, flags);
	check(captured && g->event_fault && g->event_pending &&
	      g->event_overflow == 2 * DWC3_EVENT_BUFFER_SIZE && !g->event_count,
	      "capture an oversized hardware count as a fault without copying beyond the cache");
	check(dwc3_readl(g, DWC3_GEVNTCOUNT(0)) == 2 * DWC3_EVENT_BUFFER_SIZE &&
	      (dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK),
	      "leave the unknown event count unacknowledged and mask further interrupts");
	log_debug("inject deliberate RAM event count overflow");
	r = dwc3_start_event_worker(g);
	check(!r, "start the real worker with a captured overflow fault");
	if (r)
		return r;
	selftest_wait_while(__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE))
		task_msleep(1);
	check(!__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) && !g->event_overflow &&
	      !g->expected_event_overflow,
	      "consume the overflow report without inventing a valid event batch");
	r = dwc3_stop_event_worker(g);
	check(!r && !g->event_worker, "join the overflow consumer before inspecting its fence");
	if (r)
		return r;
	check(g->event_fault && ep->restart_pending && !ep->active &&
	      ep->pending_head == request && request->request.queued && !request->started &&
	      request->request.status == EINPROGRESS && !request->request.actual &&
	      dwc3_readl(g, DWC3_DEPCMD(ep->physical)) == TEST_COMMAND_SENTINEL,
	      "overflow retains the fence and pending request without starting hardware");
	check(dwc3_readl(g, DWC3_GEVNTCOUNT(0)) == 2 * DWC3_EVENT_BUFFER_SIZE &&
	      (dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK),
	      "the worker neither acknowledges unknown events nor unmasks a faulted ring");
	check(!usb_ep_dequeue(&ep->ep, &request->request) && !request->request.queued &&
	      request->request.status == ECONNRESET && !ep->pending_head && !ep->pending_tail,
	      "clean up the still-pending request through native dequeue without controller recovery");
	return 0;
}

static void end_settling(struct transfer_fixture *fixture, bool classic)
{
	dwc3_gadget *g = &fixture->gadget;
	dwc3_ep *ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, true, 0, false, false);
	uint64_t start, elapsed, frequency = timer_read_freq();
	uint64_t settling = frequency / 1000 + !!(frequency % 1000);
	int r;

	g->snpsid = classic ? 0x5533300aU : 0x33313130U;
	g->revision = 0x300aU;
	ep->transfer_started = true;
	ep->resource_index = 9;
	start = timer_read_tick();
	r = dwc3_end_transfer_locked(ep, true);
	elapsed = timer_read_tick() - start;
	check(!r && !ep->transfer_started && !ep->resource_index,
	      "retire a synchronous stop on classic DWC3 and DWC31");
	check(frequency && elapsed >= settling,
	      "the real synchronous EndTransfer retains its one millisecond settling");
	check(dwc3_readl(g, DWC3_DEPCMD(ep->physical)) ==
	      (DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_PARAM(9) |
	       DWC3_DEPCMD_HIPRI_FORCERM | DWC3_DEPCMD_CMDACT),
	      "EndTransfer uses the owned resource without asynchronous CMDIOC");
}

static void control_mapping_failure(struct transfer_fixture *fixture)
{
	static const size_t lengths[] = {1, 8, 64};
	static const int errors[] = {ESHUTDOWN, EINVAL, EOVERFLOW};
	dwc3_gadget *g = &fixture->gadget;
	dwc3_request *request = &fixture->request;
	uint8_t data[68] = {0};

	g->dma_dev = &fixture->dev;
	g->ep0_trbs = fixture->trbs;
	g->ep0_state = DWC3_EP0_DATA;
	g->running = g->connected = true;
	for (unsigned int i = 0; i < 2; i++) {
		g->eps[i].gadget = g;
		g->eps[i].physical = i;
	}
	for (unsigned int in = 0; in < 2; in++)
		for (unsigned int error = 0; error < ARRAY_SIZE(errors); error++)
			for (unsigned int l = 0; l < ARRAY_SIZE(lengths); l++) {
				case_number++;
				memzero(request, sizeof(*request));
				request->dep = &g->eps[0];
				request->request.buf = error == 1 ? NULL : data + 3;
				request->request.length = lengths[l];
				g->ep0_expect_in = in;
				fixture->dev.dma_stopped = error == 0;
				fixture->dev.dma_mask = error == 2 ? 1 : UINT64_MAX;
				fixture->trbs[0].ctrl = fixture->trbs[1].ctrl = TEST_COMMAND_SENTINEL;
				dwc3_writel(g, DWC3_DEPCMD(0), TEST_COMMAND_SENTINEL);
				dwc3_writel(g, DWC3_DEPCMD(1), TEST_COMMAND_SENTINEL);
				check(dwc3_ep0_ops.queue(&g->eps[0].ep, &request->request) == errors[error],
				      "EP0 propagates the DMA mapping errno to the control request");
				check(!g->ep0_request && !request->request.dma_mapped &&
				      !request->mapped_owned && !request->started,
				      "failed control mapping creates no request or DMA ownership");
				check(fixture->trbs[0].ctrl == TEST_COMMAND_SENTINEL &&
				      fixture->trbs[1].ctrl == TEST_COMMAND_SENTINEL &&
				      dwc3_readl(g, DWC3_DEPCMD(0)) == TEST_COMMAND_SENTINEL &&
				      dwc3_readl(g, DWC3_DEPCMD(1)) == TEST_COMMAND_SENTINEL,
				      "failed EP0 mapping submits no TRB or endpoint command");
			}
	fixture->dev.dma_stopped = false;
	fixture->dev.dma_mask = 0;
	g->dma_dev = NULL;
	g->running = g->connected = false;
	g->ep0_state = DWC3_EP0_UNCONNECTED;
}

static int dwc3_transfers_selftest(void)
{
	static const size_t lengths[] = { 0, 1, 24, 511, 512, 513, 4096, 16384,
		(size_t)DWC3_TRB_SIZE_MASK + 513 };
	static const unsigned int types[] = { USB_ENDPOINT_XFER_BULK, USB_ENDPOINT_XFER_INT };
	struct transfer_fixture *fixture;
	dwc3_gadget *g;
	dwc3_ep *ep;
	int r = 0;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = case_number = 0;
	g = &fixture->gadget;
	g->dev = &fixture->dev;
	g->base = (uint8_t *)fixture->registers;
	g->length = sizeof(fixture->registers);
	g->event_buffer = (uint8_t *)fixture->events;
	g->event_cache = (uint8_t *)fixture->cache;
	g->event_trace_count = 24;
	g->bounce_dma = TEST_BOUNCE_DMA;
	g->active = true;
	g->num_eps = 4;
	g->eps[0].gadget = g;
	g->gadget.speed = USB_SPEED_HIGH;
	fifo_resize(fixture);
	zero_resource(fixture);
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	g->event_ready = (completion)completion_initiator("dwc3-transfer-test");
	command_phy_policy(fixture);
	control_mapping_failure(fixture);
	allocation_requests(fixture);
	spinlock_init(&g->gadget.state_lock);
	for (unsigned int resume = 0; resume < 2; resume++) {
		for (unsigned int in = 0; in < 2; in++) {
			low_power_queue(fixture, USB_SPEED_HIGH, DWC3_LINK_STATE_U2, in, resume);
			low_power_queue(fixture, USB_SPEED_HIGH, DWC3_LINK_STATE_U3, in, resume);
			for (usb_speed speed = USB_SPEED_SUPER;
			     speed <= USB_SPEED_SUPER_PLUS; speed++) {
				low_power_queue(fixture, speed, DWC3_LINK_STATE_U1, in, resume);
				low_power_queue(fixture, speed, DWC3_LINK_STATE_U2, in, resume);
				low_power_queue(fixture, speed, DWC3_LINK_STATE_U3, in, resume);
			}
		}
	}
	rejected_requests(fixture);
	for (unsigned int t = 0; t < ARRAY_SIZE(types); t++) {
		for (unsigned int in = 0; in < 2; in++) {
			for (unsigned int i = 0; i < ARRAY_SIZE(lengths); i++) {
				finite_layout(fixture, types[t], in, lengths[i], false, false);
				finite_layout(fixture, types[t], in, lengths[i], in, !in);
			}
			config_events(fixture, types[t], in, false, false);
		}
	}
	for (unsigned int in = 0; in < 2; in++) {
		for (unsigned int mst = 0; mst < 2; mst++) {
			preserved_layout(fixture, in, true, mst, 512);
			preserved_layout(fixture, in, true, mst, (size_t)DWC3_TRB_SIZE_MASK + 513);
			config_events(fixture, USB_ENDPOINT_XFER_BULK, in, true, mst);
		}
		preserved_layout(fixture, in, false, false, 24);
		preserved_layout(fixture, in, false, false, 1024);
		preserved_layout(fixture, in, false, false, 1536);
		preserved_layout(fixture, in, false, false, (size_t)DWC3_TRB_SIZE_MASK + 513);
		config_events(fixture, USB_ENDPOINT_XFER_ISOC, in, false, false);
	}
	finite_layout(fixture, USB_ENDPOINT_XFER_BULK, true,
		      (size_t)DWC3_TRB_SIZE_MASK * DWC3_TRB_USABLE, false, false);
	ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, true,
		     (size_t)DWC3_TRB_SIZE_MASK * (DWC3_TRB_USABLE + 1U), false, false);
	ep->trbs[0].ctrl = TEST_COMMAND_SENTINEL;
	check(dwc3_prepare_request_trbs_locked(ep, &fixture->request, 0) == EMSGSIZE &&
	      ep->trbs[0].ctrl == TEST_COMMAND_SENTINEL,
	      "reject payload overflow before changing the descriptor ring");
	ep = prepare(fixture, USB_ENDPOINT_XFER_BULK, false,
		     (size_t)DWC3_TRB_SIZE_MASK * DWC3_TRB_USABLE, false, false);
	check(dwc3_prepare_request_trbs_locked(ep, &fixture->request, 0) == EMSGSIZE &&
	      ep->trbs[0].ctrl == TEST_COMMAND_SENTINEL,
	      "reserve room for OUT padding before accepting a full payload ring");
	end_settling(fixture, true);
	end_settling(fixture, false);
	for (unsigned int t = 0; t < ARRAY_SIZE(types); t++)
		for (unsigned int in = 0; in < 2; in++)
			for (unsigned int short_not_ok = 0; short_not_ok < 2;
			     short_not_ok++)
				if (!retirement_event(fixture, types[t], in, false,
						      short_not_ok)) {
					r = EIO;
					goto out;
				}
	for (unsigned int streams = 0; streams < 2; streams++)
		for (unsigned int in = 0; in < 2; in++)
			for (unsigned int short_not_ok = 0; short_not_ok < 2; short_not_ok++)
				if (!retirement_event(fixture, streams ? USB_ENDPOINT_XFER_BULK :
						      USB_ENDPOINT_XFER_ISOC, in, streams,
						      short_not_ok)) {
					r = EIO;
					goto out;
				}
	for (unsigned int t = 0; t < ARRAY_SIZE(types); t++)
		for (unsigned int in = 0; in < 2; in++)
			for (unsigned int progress = 0; progress < 2; progress++)
				if (!fault_event(fixture, types[t], in, progress)) {
					r = EIO;
					goto out;
				}
	for (unsigned int t = 0; t < ARRAY_SIZE(types); t++)
		for (unsigned int in = 0; in < 2; in++) {
			r = cancellation_cache(fixture, types[t], in);
			if (r)
				goto out;
		}
	r = overflow_fence(fixture);
out:
	if (g->event_worker) {
		int cleanup = dwc3_stop_event_worker(g);

		check(!cleanup && !g->event_worker,
		      "stop and join the native transfer event worker");
		if (cleanup) {
			retained = fixture;
			return cleanup;
		}
	}
	free(fixture);
	log_info("DWC3 transfer self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(dwc3_transfers, "dwc3-transfers", "DWC3 finite request retirement",
			 dwc3_transfers_selftest, SELFTEST_DEFAULT);
