// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea UDC registration, EP0 control transfers and endpoint mapping. */
#define TAG "chipidea-gadget-test"
#include "../../drivers/usb/chipidea/udc.h"
#include <kernel/tests/selftest.h>

#define TEST_REG_WORDS 0x200
#define TEST_OP_OFFSET 0x140
#define TEST_ENDPOINTS 16
#define TEST_ENDPOINT 1
#define TEST_ADDRESS 7

struct gadget_fixture {
	ci_gadget gadget;
	ci_hdrc hdrc;
	struct device dev;
	usb_gadget_driver driver;
	ci_gadget_ep *bulk_in;
	usb_request *driver_request;
	uint32_t registers[TEST_REG_WORDS];
	uint8_t buffer[512];
	unsigned completions;
	int last_status;
	unsigned queue_mode;
};

static struct gadget_fixture *active_fixture;
static unsigned passed, failed, case_number;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: case %u: %s", case_number, message);
	}
}

static size_t register_index(const void *address)
{
	uintptr_t value = (uintptr_t)address;
	uintptr_t base = (uintptr_t)active_fixture->registers;

	return (value - base) / sizeof(uint32_t);
}

static uint32_t fake_read(void *context, volatile void *address)
{
	struct gadget_fixture *fixture = context;
	size_t index = register_index((const void *)address);

	if (index == (TEST_OP_OFFSET + CI_OP_ENDPTPRIME) / 4 ||
	    index == (TEST_OP_OFFSET + CI_OP_ENDPTFLUSH) / 4 ||
	    index == (TEST_OP_OFFSET + CI_OP_ENDPTSTAT) / 4)
		return 0;
	return fixture->registers[index];
}

static void fake_write(void *context, volatile void *address, uint32_t value)
{
	struct gadget_fixture *fixture = context;
	size_t index = register_index((const void *)address);

	if (index == (TEST_OP_OFFSET + CI_OP_USBCMD) / 4)
		value &= ~CI_USBCMD_RST;
	else if (index == (TEST_OP_OFFSET + CI_OP_ENDPTCOMPLETE) / 4 ||
		 index == (TEST_OP_OFFSET + CI_OP_ENDPTSETUPSTAT) / 4 ||
		 index == (TEST_OP_OFFSET + CI_OP_USBSTS) / 4)
		value = fixture->registers[index] & ~value;
	fixture->registers[index] = value;
}

static void bulk_complete(usb_ep *ep, usb_request *request)
{
	struct gadget_fixture *fixture = request->context;

	(void)ep;
	fixture->completions++;
	fixture->last_status = request->status;
}

static int test_bind(usb_gadget *gadget, usb_gadget_driver *driver)
{
	(void)gadget;
	(void)driver;
	return 0;
}

static void test_unbind(usb_gadget *gadget)
{
	(void)gadget;
}

static int test_setup(usb_gadget *gadget, const usb_ctrlrequest *request)
{
	struct gadget_fixture *fixture = gadget->controller_data;

	if (fixture->queue_mode == 1 &&
	    request->bRequestType == (USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE)) {
		usb_request *queued = usb_ep_alloc_request(gadget->ep0);

		if (!queued)
			return ENOMEM;
		queued->buf = fixture->buffer;
		queued->length = 4;
		queued->complete = bulk_complete;
		queued->context = fixture;
		if (usb_ep_queue(gadget->ep0, queued)) {
			usb_ep_free_request(gadget->ep0, queued);
			return EIO;
		}
		fixture->driver_request = queued;
		return 0;
	}
	if (fixture->queue_mode == 2)
		return USB_GADGET_DELAYED_STATUS;
	return 0;
}

static bool fixture_init(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;
	ci_gadget_ep *ep0;
	usb_ep *previous;
	int r;

	memzero(fixture, sizeof(*fixture));
	active_fixture = fixture;
	snprintf(fixture->dev.id, sizeof(fixture->dev.id), "chipidea-gadget-test");
	fixture->hdrc.dev = &fixture->dev;
	fixture->hdrc.base = (volatile uint8_t *)fixture->registers;
	fixture->hdrc.base_length = sizeof(fixture->registers);
	fixture->hdrc.op = (volatile uint8_t *)fixture->registers + TEST_OP_OFFSET;
	fixture->hdrc.op_length = sizeof(fixture->registers) - TEST_OP_OFFSET;
	fixture->hdrc.read32 = fake_read;
	fixture->hdrc.write32 = fake_write;
	fixture->hdrc.io_context = fixture;
	fixture->registers[(CI_CAP_OFFSET + CI_CAP_DCCPARAMS) / 4] =
		CI_DCCPARAMS_DC | (TEST_ENDPOINTS / 2);
	if (dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX))
		return false;
	if (ci_udc_init(g, &fixture->hdrc, &fixture->dev, TEST_ENDPOINTS))
		return false;
	ep0 = ci_udc_ep_init_control(g, CI_UDC_EP0_MAXPACKET);
	if (!ep0)
		return false;
	previous = &ep0->ep;
	for (unsigned number = 1; number < TEST_ENDPOINTS / 2; number++)
		for (unsigned direction = 0; direction < 2; direction++) {
			ci_gadget_ep *ep = ci_udc_ep_init(g, number, direction != 0,
							  USB_ENDPOINT_XFER_BULK, 512);

			if (!ep)
				return false;
			previous->next = &ep->ep;
			previous = &ep->ep;
			if (number == TEST_ENDPOINT && direction)
				fixture->bulk_in = ep;
		}
	g->gadget.name = g->gadget_name;
	snprintf(g->gadget_name, sizeof(g->gadget_name), "chipidea-gadget-test");
	g->gadget.ops = &ci_gadget_ops;
	g->gadget.ep0 = &ep0->ep;
	g->gadget.endpoints = ep0->ep.next;
	g->gadget.controller_data = g;
	g->gadget.max_speed = USB_SPEED_HIGH;
	g->ep0_data = usb_ep_alloc_request(&ep0->ep);
	g->ep0_status = usb_ep_alloc_request(&ep0->ep);
	if (!g->ep0_data || !g->ep0_status)
		return false;
	fixture->driver = (usb_gadget_driver){
		.name = "chipidea-gadget-test-function",
		.udc_name = g->gadget_name,
		.max_speed = USB_SPEED_HIGH,
		.bind = test_bind,
		.unbind = test_unbind,
		.setup = test_setup,
	};
	g->registered = true;
	r = usb_gadget_register_driver(&fixture->driver);
	if (r)
		return false;
	r = usb_add_gadget_udc(&fixture->dev, &g->gadget);
	return r == 0 && g->gadget.registered && g->active;
}

static void fixture_cleanup(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;

	if (fixture->driver.registered)
		(void)usb_gadget_unregister_driver(&fixture->driver);
	if (g->gadget.registered)
		(void)usb_del_gadget_udc(&g->gadget);
	if (g->ep0_status)
		usb_ep_free_request(g->gadget.ep0, g->ep0_status);
	if (g->ep0_data)
		usb_ep_free_request(g->gadget.ep0, g->ep0_data);
	if (g->initialized)
		(void)ci_udc_destroy(g);
	active_fixture = NULL;
}

static void offset_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;
	unsigned count = 0;

	case_number++;
	check(ci_core_hw_ep_count(&fixture->hdrc, &count) == 0 &&
	      count == TEST_ENDPOINTS,
	      "read DCCPARAMS outside the operational register window");
	check(CI_OP_USBCMD == 0x00 && CI_OP_ENDPTLISTADDR == 0x18 &&
	      CI_OP_ENDPTSETUPSTAT == 0x6c && CI_OP_ENDPTCTRL == 0x80,
	      "operational registers are relative to CAPLENGTH");
	check(ci_core_device_mode(&fixture->hdrc) == 0 && g->ci == &fixture->hdrc,
	      "enter device mode through the mapped operation window");
	check(ci_udc_activate(g, true) == 0,
	      "restore the endpoint list after a controller reset");
	check(fixture->registers[(TEST_OP_OFFSET + CI_OP_USBMODE) / 4] &
	      CI_USBMODE_CM_DC,
	      "write USBMODE inside the operation window");
	check(fixture->registers[(TEST_OP_OFFSET + 0x140) / 4] == 0,
	      "do not write a second CAPLENGTH past the operation window");
}

static void mapping_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;

	case_number++;
	check(ci_udc_qh_index(g, 0, false) == 0 &&
	      ci_udc_qh_index(g, 0, true) == 1,
	      "place EP0 IN directly after EP0 OUT in the DMA list");
	check(ci_udc_qh_index(g, 3, false) == 6 &&
	      ci_udc_qh_index(g, 3, true) == 7,
	      "interleave OUT and IN hardware queue heads");
	ci_udc_ep_set_dir(g->ep0, true);
	check((uint8_t *)g->ep0->qh == (uint8_t *)g->qh + 64 &&
	      g->ep0->qh_dma == g->qh_dma + 64 &&
	      (g->qh[1].cap & (0x7ffU << 16)) == (64U << 16),
	      "use the hardware EP0 IN address independently of software indexing");
	ci_udc_ep_set_dir(g->ep0, false);
	check(ci_udc_prime_bit(3, false) == 3 &&
	      ci_udc_prime_bit(3, true) == 19,
	      "prime and flush bits use the fixed direction offset");
	check(ci_udc_complete_bit(g, 3) == 3 &&
	      ci_udc_complete_bit(g, TEST_ENDPOINTS / 2) == 16 &&
	      ci_udc_complete_bit(g, TEST_ENDPOINTS / 2 + 3) == 19,
	      "complete bits compact the IN half for smaller controllers");
}

static void put_setup(struct gadget_fixture *fixture, uint8_t type, uint8_t request,
		      uint16_t value, uint16_t index, uint16_t length)
{
	usb_ctrlrequest setup = {
		.bRequestType = type,
		.bRequest = request,
		.wValue = usb_cpu_to_le16(value),
		.wIndex = usb_cpu_to_le16(index),
		.wLength = usb_cpu_to_le16(length),
	};

	memcpy((void *)&fixture->gadget.qh[0].setup, &setup, sizeof(setup));
	fixture->registers[(TEST_OP_OFFSET + CI_OP_USBCMD) / 4] |= CI_USBCMD_SUTW;
}

static void finish_request(struct gadget_fixture *fixture, usb_request *request)
{
	ci_request *ci_request = ci_request_from_usb(request);

	for (size_t i = 0; i < ci_request->td_count; i++) {
		uint32_t token = ci_request->tds[i].ptr->token;

		token &= ~CI_TD_STATUS_ACTIVE;
		token &= ~CI_TD_TOTAL_BYTES_MASK;
		ci_request->tds[i].ptr->token = token;
	}
	check(ci_udc_complete_next(fixture->gadget.ep0, 0) == 0,
	      "retire one completed control request");
}

static void control_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;
	ci_request *status;

	case_number++;
	put_setup(fixture, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_SET_ADDRESS, TEST_ADDRESS, 0, 0);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_STATUS,
	      "queue the SET_ADDRESS status phase");
	status = ci_request_from_usb(g->ep0_status);
	check(status->set_address && status->address == TEST_ADDRESS &&
	      !(fixture->registers[(TEST_OP_OFFSET + CI_OP_DEVICEADDR) / 4] &
		CI_DEVICEADDR_USBADR),
	      "defer the device address until status completion");
	finish_request(fixture, g->ep0_status);
	check((fixture->registers[(TEST_OP_OFFSET + CI_OP_DEVICEADDR) / 4] &
	       CI_DEVICEADDR_USBADR) == (uint32_t)TEST_ADDRESS << 25 &&
	      g->gadget.state == USB_STATE_ADDRESS && g->ep0_phase == CI_EP0_IDLE,
	      "apply the address after status and enter the address state");

	put_setup(fixture, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_GET_STATUS, 0, 0, 2);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_DATA &&
	      g->ep0->direction_in && g->ep0->active == ci_request_from_usb(g->ep0_data),
	      "dispatch an internal GET_STATUS response as EP0 IN data");
	finish_request(fixture, g->ep0_data);
	check(g->ep0_phase == CI_EP0_STATUS && !g->ep0->direction_in,
	      "follow an IN data phase with an OUT status phase");
	finish_request(fixture, g->ep0_status);
	check(g->ep0_phase == CI_EP0_IDLE, "finish a three-stage control transfer");

	put_setup(fixture, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_SET_CONFIGURATION, 1, 0, 0);
	check(ci_udc_control_setup(g) == 0 && g->gadget.configuration == 1 &&
	      g->gadget.state == USB_STATE_CONFIGURED && g->ep0_phase == CI_EP0_STATUS,
	      "configure the device and queue the no-data status phase");
	finish_request(fixture, g->ep0_status);
	check(g->ep0_phase == CI_EP0_IDLE, "complete configuration status");
}

static bool ep0_stalled(struct gadget_fixture *fixture)
{
	uint32_t control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL) / 4];

	return (control & (CI_ENDPTCTRL_RXS | CI_ENDPTCTRL_TXS)) ==
	       (CI_ENDPTCTRL_RXS | CI_ENDPTCTRL_TXS);
}

static void fail_request(usb_request *request)
{
	ci_request *ci_request = ci_request_from_usb(request);

	for (size_t i = 0; i < ci_request->td_count; i++) {
		ci_request->tds[i].ptr->token &= ~CI_TD_STATUS_ACTIVE;
		ci_request->tds[i].ptr->token |= CI_TD_STATUS_TR_ERR;
	}
}

static void control_error_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;
	uint32_t *address = &fixture->registers[(TEST_OP_OFFSET + CI_OP_DEVICEADDR) / 4];
	uint32_t before = *address;

	case_number++;
	put_setup(fixture, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_GET_STATUS, 0, 0, 2);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_DATA,
	      "start a data phase which fails");
	fail_request(g->ep0_data);
	check(ci_udc_complete_next(g->ep0, 0) == 0 && !g->ep0->active &&
	      g->ep0_phase == CI_EP0_IDLE && ep0_stalled(fixture),
	      "stall after a failed data phase instead of queueing its status");
	check(ci_udc_set_halt(g->ep0, false) == 0, "clear the OUT stall");
	ci_udc_ep_set_dir(g->ep0, true);
	check(ci_udc_set_halt(g->ep0, false) == 0, "clear the IN stall");

	put_setup(fixture, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_GET_STATUS, 0, 0, 2);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_DATA,
	      "start a data phase which is cancelled");
	check(ci_udc_nuke(g->ep0, ESHUTDOWN) == 0 && !g->ep0->active &&
	      list_queue_empty(&g->ep0->requests) && !ep0_stalled(fixture),
	      "neither stall nor queue a status phase after a cancelled data phase");

	put_setup(fixture, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_SET_ADDRESS, TEST_ADDRESS + 1, 0, 0);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_STATUS,
	      "start a SET_ADDRESS which is cancelled");
	check(ci_udc_nuke(g->ep0, ECONNRESET) == 0 && *address == before,
	      "keep the address when the SET_ADDRESS status phase is cancelled");

	put_setup(fixture, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_SET_ADDRESS, TEST_ADDRESS + 1, 0, 0);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_STATUS,
	      "start a SET_ADDRESS which fails");
	fail_request(g->ep0_status);
	check(ci_udc_complete_next(g->ep0, 0) == 0 && *address == before &&
	      g->ep0_phase == CI_EP0_IDLE && ep0_stalled(fixture),
	      "keep the address when the SET_ADDRESS status phase fails");
	check(ci_udc_set_halt(g->ep0, false) == 0, "clear the OUT stall again");
	ci_udc_ep_set_dir(g->ep0, true);
	check(ci_udc_set_halt(g->ep0, false) == 0, "clear the IN stall again");
	ci_udc_ep_set_dir(g->ep0, false);
}

static void malformed_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;
	uint32_t control;

	case_number++;
	put_setup(fixture, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_GET_STATUS, 0, 0, 3);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_IDLE,
	      "stall a malformed standard request instead of queueing data");
	control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL) / 4];
	check((control & (CI_ENDPTCTRL_RXS | CI_ENDPTCTRL_TXS)) ==
	      (CI_ENDPTCTRL_RXS | CI_ENDPTCTRL_TXS),
	      "stall both directions of the control endpoint");
	check(ci_udc_set_halt(g->ep0, false) == 0 && g->ep0_phase == CI_EP0_IDLE,
	      "allow recovery after an EP0 stall");
}

static void driver_request_case(struct gadget_fixture *fixture)
{
	ci_gadget *g = &fixture->gadget;

	case_number++;
	fixture->queue_mode = 1;
	put_setup(fixture, USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
		  0x42, 0, 0, 16);
	check(ci_udc_control_setup(g) == 0 && fixture->driver_request &&
	      g->ep0_phase == CI_EP0_DATA &&
	      ci_request_from_usb(fixture->driver_request)->control_data,
	      "accept EP0 data queued by the gadget driver");
	finish_request(fixture, fixture->driver_request);
	check(g->ep0_phase == CI_EP0_STATUS && !g->ep0->direction_in,
	      "queue the status phase after driver data");
	finish_request(fixture, g->ep0_status);
	check(g->ep0_phase == CI_EP0_IDLE, "finish the driver-queued transfer");
	usb_ep_free_request(g->gadget.ep0, fixture->driver_request);
	fixture->driver_request = NULL;
	fixture->queue_mode = 0;

	fixture->queue_mode = 2;
	put_setup(fixture, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
		  USB_REQ_SET_CONFIGURATION, 0, 0, 0);
	check(ci_udc_control_setup(g) == 0 && g->ep0_phase == CI_EP0_DELAYED &&
	      g->gadget.delayed_status_pending,
	      "hold the status stage for a delayed request");
	fixture->queue_mode = 0;
	{
		usb_request *queued = usb_ep_alloc_request(g->gadget.ep0);

		if (!queued) {
			check(false, "allocate the delayed status request");
			return;
		}
		queued->length = 0;
		queued->complete = bulk_complete;
		queued->context = fixture;
		check(usb_ep_queue(g->gadget.ep0, queued) == 0 &&
		      g->ep0_phase == CI_EP0_STATUS &&
		      ci_request_from_usb(queued)->control_status,
		      "treat a delayed zero-length EP0 request as status");
		finish_request(fixture, queued);
		check(g->ep0_phase == CI_EP0_IDLE && !g->gadget.delayed_status_pending &&
		      g->gadget.configuration == 0 &&
		      g->gadget.state == USB_STATE_ADDRESS,
		      "commit the delayed configuration after status");
		usb_ep_free_request(g->gadget.ep0, queued);
	}
}

static bool enable_bulk_in(struct gadget_fixture *fixture)
{
	usb_endpoint_descriptor descriptor = {
		.bLength = sizeof(descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = USB_DIR_IN | TEST_ENDPOINT,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = 512,
	};

	return fixture->bulk_in &&
	       usb_ep_enable(&fixture->bulk_in->ep, &descriptor, NULL) == 0;
}

static void halt_case(struct gadget_fixture *fixture)
{
	uint32_t control;

	case_number++;
	check(enable_bulk_in(fixture), "enable the test bulk IN endpoint");
	control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
				      TEST_ENDPOINT * sizeof(uint32_t)) / 4];
	check(!(control & CI_ENDPTCTRL_TXS) && (control & CI_ENDPTCTRL_TXE),
	      "enable bulk IN without asserting STALL");
	check(usb_ep_set_halt(&fixture->bulk_in->ep, true) == 0,
	      "halt a bulk endpoint");
	control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
				      TEST_ENDPOINT * sizeof(uint32_t)) / 4];
	check(control & CI_ENDPTCTRL_TXS, "reflect the halt in ENDPTCTRL");
	check(usb_ep_set_halt(&fixture->bulk_in->ep, false) == 0 &&
	      !(fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
				   TEST_ENDPOINT * sizeof(uint32_t)) / 4] &
		CI_ENDPTCTRL_TXS),
	      "clear a bulk endpoint halt");
	fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
			   TEST_ENDPOINT * sizeof(uint32_t)) / 4] |=
		CI_ENDPTCTRL_RXS | CI_ENDPTCTRL_TXS;
	check(!ci_udc_ep_hw_enable(fixture->bulk_in),
	      "re-enable a previously stalled IN endpoint");
	control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
				      TEST_ENDPOINT * sizeof(uint32_t)) / 4];
	check(!(control & CI_ENDPTCTRL_TXS) && (control & CI_ENDPTCTRL_RXS) &&
	      (control & CI_ENDPTCTRL_TXR) && (control & CI_ENDPTCTRL_TXE),
	      "clear IN STALL and reset its toggle while preserving OUT state");
	check(!ci_udc_ep_hw_enable(ci_udc_ep_for_index(&fixture->gadget, TEST_ENDPOINT)),
	      "enable the corresponding OUT endpoint");
	control = fixture->registers[(TEST_OP_OFFSET + CI_OP_ENDPTCTRL +
				      TEST_ENDPOINT * sizeof(uint32_t)) / 4];
	check(!(control & (CI_ENDPTCTRL_TXS | CI_ENDPTCTRL_RXS)) &&
	      (control & CI_ENDPTCTRL_RXR) && (control & CI_ENDPTCTRL_RXE) &&
	      (control & CI_ENDPTCTRL_TXE),
	      "enable OUT without STALL while retaining the enabled IN direction");
}

static void reset_case(struct gadget_fixture *fixture)
{
	usb_request *request;

	case_number++;
	request = usb_ep_alloc_request(&fixture->bulk_in->ep);
	if (!request) {
		check(false, "allocate a queued bulk request");
		return;
	}
	request->buf = fixture->buffer;
	request->length = 16;
	request->complete = bulk_complete;
	request->context = fixture;
	check(usb_ep_queue(&fixture->bulk_in->ep, request) == 0,
	      "queue a bulk request before controller teardown");
	fixture->completions = 0;
	check(fixture->gadget.gadget.ops->udc_stop(&fixture->gadget.gadget) == 0,
	      "stop the UDC with a bulk request in flight");
	check(fixture->completions == 1 && fixture->last_status == ESHUTDOWN,
	      "retire a queued request exactly once with ESHUTDOWN");
	usb_ep_free_request(&fixture->bulk_in->ep, request);
}

static bool prepare_retained(struct gadget_fixture *fixture, ci_gadget_ep **out)
{
	ci_gadget *g = &fixture->gadget;
	usb_endpoint_descriptor descriptor = {
		.bLength = sizeof(descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = USB_DIR_IN | TEST_ENDPOINT,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = 512,
	};
	ci_gadget_ep *ep;

	if (dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX))
		return false;
	if (ci_udc_init(g, &fixture->hdrc, &fixture->dev, TEST_ENDPOINTS))
		return false;
	ep = ci_udc_ep_init(g, TEST_ENDPOINT, true, USB_ENDPOINT_XFER_BULK, 512);
	if (!ep)
		return false;
	if (usb_ep_enable(&ep->ep, &descriptor, NULL))
		return false;
	if (ci_udc_activate(g, true))
		return false;
	*out = ep;
	return true;
}

static void remove_retry_case(void)
{
	struct gadget_fixture *fixture;
	ci_gadget *g;
	ci_gadget_ep *ep = NULL;
	usb_request *request;

	case_number++;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture) {
		check(false, "allocate retained-removal fixture");
		return;
	}
	active_fixture = fixture;
	fixture->hdrc.dev = &fixture->dev;
	fixture->hdrc.base = (volatile uint8_t *)fixture->registers;
	fixture->hdrc.base_length = sizeof(fixture->registers);
	fixture->hdrc.op = (volatile uint8_t *)fixture->registers + TEST_OP_OFFSET;
	fixture->hdrc.op_length = sizeof(fixture->registers) - TEST_OP_OFFSET;
	fixture->hdrc.read32 = fake_read;
	fixture->hdrc.write32 = fake_write;
	fixture->hdrc.io_context = fixture;
	g = &fixture->gadget;
	if (!prepare_retained(fixture, &ep)) {
		check(false, "prepare retained-removal endpoint");
		goto out;
	}
	request = usb_ep_alloc_request(&ep->ep);
	if (!request) {
		check(false, "allocate retained-removal request");
		goto out;
	}
	request->buf = fixture->buffer;
	request->length = 32;
	request->complete = bulk_complete;
	request->context = fixture;
	if (usb_ep_queue(&ep->ep, request)) {
		check(false, "queue retained-removal request");
		usb_ep_free_request(&ep->ep, request);
		goto out;
	}
	check(ci_udc_destroy(g) == EBUSY && g->initialized,
	      "retain UDC state when teardown finds a queued request");
	check(ci_udc_nuke(ep, ESHUTDOWN) == 0,
	      "nuke the retained endpoint request");
	usb_ep_free_request(&ep->ep, request);
	check(ci_udc_destroy(g) == 0 && !g->initialized,
	      "retry UDC teardown after draining requests");
out:
	active_fixture = NULL;
	free(fixture);
}

static int chipidea_gadget_selftest(void)
{
	struct gadget_fixture *fixture = zalloc(sizeof(*fixture));

	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	case_number = 0;
	if (!fixture_init(fixture)) {
		check(false, "initialize the in-memory ChipIdea gadget");
		fixture_cleanup(fixture);
		free(fixture);
		return EIO;
	}
	offset_case(fixture);
	mapping_case(fixture);
	control_case(fixture);
	control_error_case(fixture);
	malformed_case(fixture);
	driver_request_case(fixture);
	halt_case(fixture);
	reset_case(fixture);
	fixture_cleanup(fixture);
	free(fixture);
	remove_retry_case();
	log_info("ChipIdea gadget self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(chipidea_gadget, "chipidea-gadget",
			 "ChipIdea UDC, EP0 control and endpoint mapping",
			 chipidea_gadget_selftest, SELFTEST_DEFAULT);
