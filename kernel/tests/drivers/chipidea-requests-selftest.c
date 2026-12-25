// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea request queues, descriptor layout and exact-once retirement. */
#define TAG "chipidea-requests-test"
#include "../../drivers/usb/chipidea/udc.h"
#include <kernel/tests/selftest.h>

#define TEST_REG_COUNT 0x80
#define TEST_ENDPOINT 2

struct request_fixture {
	ci_gadget gadget;
	ci_hdrc hdrc;
	struct device dev;
	uint32_t registers[TEST_REG_COUNT];
	uint8_t buffer[512];
	unsigned int completions;
	int last_status;
	size_t last_actual;
	unsigned int primes;
	bool prime_busy;
	bool flush_stuck;
	bool stops_late;
};

static struct request_fixture *active_fixture;
static struct request_fixture *retained;
static unsigned int passed, failed, case_number;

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
	uintptr_t base = (uintptr_t)active_fixture->registers;

	return ((uintptr_t)address - base) / sizeof(uint32_t);
}

static uint32_t fake_read(void *context, volatile void *address)
{
	struct request_fixture *fixture = context;
	size_t index = register_index((const void *)address);

	if (index == CI_OP_ENDPTPRIME / 4) {
		if (fixture->prime_busy)
			return fixture->registers[index];
		return 0;
	}
	if (index == CI_OP_ENDPTFLUSH / 4)
		return 0;
	if (index == CI_OP_USBCMD / 4 && fixture->stops_late &&
	    (fixture->registers[index] & CI_USBCMD_ATDTW)) {
		fixture->stops_late = false;
		fixture->registers[index] &= ~CI_USBCMD_ATDTW;
		fixture->registers[CI_OP_ENDPTSTAT / 4] = 0;
	}
	return fixture->registers[index];
}

static void fake_write(void *context, volatile void *address, uint32_t value)
{
	struct request_fixture *fixture = context;
	size_t index = register_index((const void *)address);

	fixture->registers[index] = value;
	if (index == CI_OP_ENDPTPRIME / 4 && !fixture->prime_busy) {
		fixture->registers[CI_OP_ENDPTSTAT / 4] |= value;
		fixture->primes++;
	} else if (index == CI_OP_ENDPTFLUSH / 4 && !fixture->flush_stuck) {
		fixture->registers[CI_OP_ENDPTSTAT / 4] &= ~value;
	}
}

static void request_complete(usb_ep *ep, usb_request *request)
{
	struct request_fixture *fixture = request->context;

	(void)ep;
	fixture->completions++;
	fixture->last_status = request->status;
	fixture->last_actual = request->actual;
}

static ci_request *new_request(struct request_fixture *fixture, ci_gadget_ep *ep,
			       void *buffer, size_t length, bool zero,
			       bool short_not_ok)
{
	usb_request *request = usb_ep_alloc_request(&ep->ep);

	if (!request)
		return NULL;
	request->buf = buffer;
	request->length = length;
	request->zero = zero;
	request->short_not_ok = short_not_ok;
	request->complete = request_complete;
	request->context = fixture;
	return ci_request_from_usb(request);
}

static void mark_done(ci_request *request, size_t actual)
{
	size_t remaining = request->request.length - MIN(actual, request->request.length);

	for (size_t i = 0; i < request->td_count; i++) {
		size_t used = MIN(remaining, request->tds[i].length);
		uint32_t token = request->tds[i].ptr->token;

		token &= ~CI_TD_STATUS_ACTIVE;
		token &= ~CI_TD_TOTAL_BYTES_MASK;
		token |= CI_TD_TOTAL_BYTES(used);
		request->tds[i].ptr->token = token;
		remaining -= used;
	}
}

static ci_gadget_ep *prepare_endpoint(struct request_fixture *fixture, bool in)
{
	usb_endpoint_descriptor descriptor = {
		.bLength = sizeof(descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = in ? USB_DIR_IN | TEST_ENDPOINT : TEST_ENDPOINT,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = 512,
	};
	ci_gadget_ep *ep = ci_udc_ep_init(&fixture->gadget, TEST_ENDPOINT, in,
					  USB_ENDPOINT_XFER_BULK, 512);

	if (!ep)
		return NULL;
	if (usb_ep_enable(&ep->ep, &descriptor, NULL))
		return NULL;
	return ep;
}

static void descriptor_layout(void)
{
	case_number++;
	check(sizeof(ci_hw_td) == 28, "dTD is seven 32-bit words");
	check(sizeof(ci_td_slot) == 64 && _Alignof(ci_td_slot) == 64,
	      "allocate standalone dTDs in aligned 64-byte pool slots");
	check(sizeof(ci_hw_qh) == 64, "dQH is one 64-byte endpoint slot");
	check(offsetof(ci_hw_td, next) == 0 && offsetof(ci_hw_td, token) == 4 &&
	      offsetof(ci_hw_td, page) == 8, "dTD link, token and page order");
	check(offsetof(ci_hw_qh, cap) == 0 && offsetof(ci_hw_qh, curr) == 4 &&
	      offsetof(ci_hw_qh, td) == 8 && offsetof(ci_hw_qh, setup) == 40,
	      "dQH overlay order");
	check((uint32_t)CI_TD_ADDR_MASK == 0xffffffc0U,
	      "dTD links keep the aligned address");
	check(CI_TD_TOTAL_BYTES(0x7fff) == 0x7fff0000U &&
	      CI_QH_MAX_PKT(1024) == 0x04000000U, "token and capability fields");
}

static bool multi_td_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	size_t length = 25000;
	uint8_t *buffer = zalloc(length);
	ci_request *request;
	size_t total = 0;
	int r = 0;

	case_number++;
	if (!buffer)
		return false;
	request = new_request(fixture, ep, buffer, length, false, false);
	if (!request) {
		check(false, "allocate a request larger than one descriptor");
		free(buffer);
		return false;
	}
	r = usb_ep_queue(&ep->ep, &request->request);
	if (r) {
		check(false, "queue a request larger than one transfer descriptor");
		free(buffer);
		return false;
	}
	check(request->td_count >= 2, "split a request whose buffer spans dTD pages");
	for (size_t i = 0; i < request->td_count; i++) {
		uint32_t next = request->tds[i].ptr->next;

		total += request->tds[i].length;
		check(!(request->tds[i].dma & 63U) &&
		      !((uintptr_t)request->tds[i].ptr & 63U),
		      "align every standalone descriptor without rounding its address");
		if (i + 1 < request->td_count)
			check(next == (uint32_t)request->tds[i + 1].dma,
			      "chain each dTD to the next aligned descriptor");
		else
			check(next == CI_TD_TERMINATE, "terminate the final dTD");
		check(!(request->tds[i].ptr->page[0] & 0xfffU) ||
		      request->tds[i].length < CI_UDC_PAGE_SIZE,
		      "page zero contains the low payload address");
	}
	check(total == length, "cover the complete buffer exactly once");
	check(ep->qh->td.next == (uint32_t)request->tds[0].dma,
	      "prime the queue head with the first dTD");
	mark_done(request, length);
	check(ci_udc_complete_next(ep, 0) == 0, "retire a fully completed request");
	check(fixture->completions == 1 && fixture->last_status == 0 &&
	      fixture->last_actual == length, "report the full transfer once");
	check(ci_udc_complete_next(ep, 0) == ENOENT, "do not retire the request twice");
	usb_ep_free_request(&ep->ep, &request->request);
	free(buffer);
	return true;
}

static bool boundary_case(struct request_fixture *fixture, ci_gadget_ep *ep_in)
{
	ci_gadget_ep *ep_out = ci_udc_ep_init(&fixture->gadget, 3, false,
					      USB_ENDPOINT_XFER_BULK, 512);
	usb_endpoint_descriptor descriptor = {
		.bLength = sizeof(descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = 3,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = 512,
	};
	ci_request *request;
	uint8_t buffer[512] = {0};
	unsigned int before;

	case_number++;
	if (!ep_out || usb_ep_enable(&ep_out->ep, &descriptor, NULL)) {
		check(false, "prepare an OUT endpoint");
		return false;
	}
	request = new_request(fixture, ep_in, fixture->buffer, 0, true, false);
	if (!request || usb_ep_queue(&ep_in->ep, &request->request)) {
		check(false, "queue a zero-length IN request");
		return false;
	}
	check(request->td_count == 1 && !request->tds[0].length,
	      "zero-length IN uses one zero-byte dTD");
	mark_done(request, 0);
	check(!ci_udc_complete_next(ep_in, 0) && fixture->last_actual == 0,
	      "zero-length completion reports no payload");
	usb_ep_free_request(&ep_in->ep, &request->request);

	request = new_request(fixture, ep_in, buffer, 512, true, false);
	if (!request || usb_ep_queue(&ep_in->ep, &request->request)) {
		check(false, "queue an exact-maxpacket IN request");
		return false;
	}
	check(request->td_count == 2 && !request->tds[1].length,
	      "exact-maxpacket IN appends the terminating zero packet");
	mark_done(request, 512);
	check(!ci_udc_complete_next(ep_in, 0) && fixture->last_actual == 512,
	      "exact-maxpacket completion counts payload without the zero packet");
	usb_ep_free_request(&ep_in->ep, &request->request);

	before = fixture->completions;
	request = new_request(fixture, ep_out, buffer, 100, false, true);
	if (!request || usb_ep_queue(&ep_out->ep, &request->request)) {
		check(false, "queue a short-not-ok OUT request");
		return false;
	}
	mark_done(request, 80);
	check(!ci_udc_complete_next(ep_out, 0) &&
	      fixture->completions == before + 1 &&
	      fixture->last_status == EREMOTEIO && fixture->last_actual == 80,
	      "reject a short OUT transfer and report completed bytes");
	usb_ep_free_request(&ep_out->ep, &request->request);
	return true;
}

static bool prime_retry_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *request = new_request(fixture, ep, fixture->buffer, 0, false, false);
	unsigned int before = fixture->completions + 1;
	int r;

	case_number++;
	if (!request) {
		check(false, "allocate a request for prime retry");
		return false;
	}
	fixture->prime_busy = true;
	r = usb_ep_queue(&ep->ep, &request->request);
	check(r == ETIMEDOUT, "report a prime timeout instead of losing the queue");
	fixture->prime_busy = false;
	check(!ep->active && !request->request.queued && !ep->requests.count,
	      "roll back a request that never reached hardware");
	check(!fixture->gadget.td_bitmap, "return dTDs after a failed prime");
	r = usb_ep_queue(&ep->ep, &request->request);
	check(!r && ep->active == request, "retry the same request after the endpoint frees");
	if (!r)
		check(!ci_udc_nuke(ep, ESHUTDOWN) && fixture->completions == before,
		      "retire the retried request exactly once");
	usb_ep_free_request(&ep->ep, &request->request);
	return true;
}

static bool cancellation_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *request = new_request(fixture, ep, fixture->buffer, 64, false, false);
	unsigned int before = fixture->completions + 1;

	case_number++;
	if (!request || usb_ep_queue(&ep->ep, &request->request)) {
		check(false, "queue a request for cancellation");
		return false;
	}
	mark_done(request, 64);
	check(!usb_ep_dequeue(&ep->ep, &request->request),
	      "cancel a completed-but-unretired request");
	check(fixture->completions == before && fixture->last_status == ECONNRESET &&
	      fixture->last_actual == 64, "cancellation wins the completion race once");
	check(ci_udc_complete_next(ep, 0) == ENOENT && fixture->completions == before,
	      "a later interrupt cannot complete the cancelled request");
	usb_ep_free_request(&ep->ep, &request->request);

	request = new_request(fixture, ep, fixture->buffer, 64, false, false);
	before = fixture->completions + 1;
	if (!request || usb_ep_queue(&ep->ep, &request->request)) {
		check(false, "queue a request for interrupt completion");
		return false;
	}
	mark_done(request, 64);
	check(!ci_udc_complete_next(ep, 0), "complete the request from its interrupt");
	check(fixture->completions == before && usb_ep_dequeue(&ep->ep,
	      &request->request) == EINVAL, "completion wins the race only once");
	usb_ep_free_request(&ep->ep, &request->request);
	return true;
}

static bool nuke_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *requests[3];
	unsigned int before = fixture->completions;

	case_number++;
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++) {
		requests[i] = new_request(fixture, ep, fixture->buffer, 512, false, false);
		if (!requests[i] || usb_ep_queue(&ep->ep, &requests[i]->request)) {
			check(false, "queue three requests for nuke");
			return false;
		}
	}
	check(requests[0]->tds[requests[0]->td_count - 1].ptr->next ==
	      ((uint32_t)requests[1]->tds[0].dma & CI_TD_ADDR_MASK) &&
	      requests[1]->tds[requests[1]->td_count - 1].ptr->next ==
	      ((uint32_t)requests[2]->tds[0].dma & CI_TD_ADDR_MASK),
	      "chain queued requests without an interrupt");
	check(requests[1]->hardware_owned && requests[2]->hardware_owned,
	      "mark chained requests as already hardware-owned");
	check(!ci_udc_nuke(ep, ESHUTDOWN), "nuke active and pending requests");
	check(fixture->completions == before + 3 && fixture->last_status == ESHUTDOWN,
	      "give every unwound request back exactly once");
	check(!ep->active && list_queue_empty(&ep->requests) && !fixture->gadget.td_bitmap,
	      "leave no queue, active pointer or dTD allocated");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	return true;
}

static uint32_t first_td(ci_request *request)
{
	return (uint32_t)request->tds[0].dma & CI_TD_ADDR_MASK;
}

static uint32_t last_link(ci_request *request)
{
	return request->tds[request->td_count - 1].ptr->next;
}

static bool queue_all(ci_gadget_ep *ep, ci_request **requests, unsigned int count)
{
	for (unsigned int i = 0; i < count; i++)
		if (!requests[i] || usb_ep_queue(&ep->ep, &requests[i]->request))
			return false;
	return true;
}

static bool unlink_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *requests[4];
	unsigned int before = fixture->completions, primes;

	case_number++;
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		requests[i] = new_request(fixture, ep, fixture->buffer, 64, false, false);
	if (!queue_all(ep, requests, ARRAY_SIZE(requests))) {
		check(false, "queue four requests to cancel some of them");
		return false;
	}
	primes = fixture->primes;
	check(!usb_ep_dequeue(&ep->ep, &requests[1]->request) &&
	      fixture->completions == before + 1 && fixture->last_status == ECONNRESET,
	      "cancel a request in the middle of the queue");
	check(last_link(requests[0]) == first_td(requests[2]),
	      "lead the controller past the cancelled request");
	check(fixture->primes == primes + 1 && ep->active == requests[0] &&
	      ep->qh->td.next == first_td(requests[0]),
	      "start the endpoint again after the flush");
	check(!usb_ep_dequeue(&ep->ep, &requests[3]->request) &&
	      last_link(requests[2]) == CI_TD_TERMINATE,
	      "end the list where the cancelled last request was");

	check(!usb_ep_queue(&ep->ep, &requests[1]->request), "queue a cancelled request again");
	mark_done(requests[0], 64);
	primes = fixture->primes;
	before = fixture->completions;
	check(!usb_ep_dequeue(&ep->ep, &requests[1]->request) &&
	      fixture->primes == primes + 1 && ep->active == requests[2] &&
	      ep->qh->td.next == first_td(requests[2]),
	      "do not run a finished request again after the flush");
	check(fixture->completions == before + 2 && !requests[0]->request.status &&
	      requests[0]->request.actual == 64 && fixture->last_status == ECONNRESET,
	      "complete the finished request before the cancelled one");
	check(ci_udc_complete_next(ep, 0) == EAGAIN && ep->active == requests[2] &&
	      fixture->primes == primes + 1,
	      "leave the running request alone in the late interrupt");
	check(!ci_udc_nuke(ep, ESHUTDOWN) && !fixture->gadget.td_bitmap,
	      "return every dTD after the cancellations");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	return true;
}

static bool rollback_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *requests[3];

	case_number++;
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		requests[i] = new_request(fixture, ep, fixture->buffer, 64, false, false);
	if (!requests[2] || !queue_all(ep, requests, 2)) {
		check(false, "queue two requests before a failing one");
		return false;
	}
	fixture->prime_busy = true;
	check(!usb_ep_dequeue(&ep->ep, &requests[0]->request) && !ep->active &&
	      requests[1]->request.queued, "keep the next request when it cannot start");
	check(usb_ep_queue(&ep->ep, &requests[2]->request) == ETIMEDOUT &&
	      !requests[2]->request.queued, "report a request which cannot start");
	fixture->prime_busy = false;
	check(last_link(requests[1]) == CI_TD_TERMINATE,
	      "do not leave the failed request linked");
	check(!ci_udc_nuke(ep, ESHUTDOWN) && !fixture->gadget.td_bitmap,
	      "return every dTD after the failed request");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	return true;
}

/* the first of several dTDs fails, so the endpoint stops while the others are still active */
static bool failed_td_case(struct request_fixture *fixture, ci_gadget_ep *ep, bool cancel)
{
	size_t length = 25000;
	uint8_t *buffer = zalloc(length);
	ci_request *requests[3] = {0};
	unsigned int before = fixture->completions, primes;
	bool ready;

	case_number++;
	if (buffer)
		for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
			requests[i] = new_request(fixture, ep, i ? fixture->buffer : buffer,
						  i ? 64 : length, false, false);
	ready = buffer && queue_all(ep, requests, ARRAY_SIZE(requests)) &&
		requests[0]->td_count > 1;
	check(ready, "queue requests behind one with several descriptors");
	if (!ready)
		return false;
	requests[0]->tds[0].ptr->token &= ~CI_TD_STATUS_ACTIVE;
	requests[0]->tds[0].ptr->token |= CI_TD_STATUS_HALTED;
	ep->qh->curr = first_td(requests[0]);
	fixture->registers[CI_OP_ENDPTSTAT / 4] = 0;
	primes = fixture->primes;
	if (cancel)
		check(!usb_ep_dequeue(&ep->ep, &requests[1]->request) &&
		      requests[1]->request.status == ECONNRESET, "cancel a request behind the failed one");
	else
		check(!ci_udc_complete_next(ep, 0), "take the interrupt of the failed one");
	check(fixture->completions == before + (cancel ? 2 : 1) && !requests[0]->request.queued &&
	      requests[0]->request.status == EPIPE && !requests[0]->request.actual,
	      "complete the failed request although it has active descriptors");
	check(fixture->primes == primes + 1 && ep->active == requests[cancel ? 2 : 1] &&
	      ep->qh->td.next == first_td(requests[cancel ? 2 : 1]),
	      "start again at the next request and not in the failed one");
	check(!ci_udc_nuke(ep, ESHUTDOWN) && fixture->completions == before + 3 &&
	      !fixture->gadget.td_bitmap, "give each request back once after the failure");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	free(buffer);
	return true;
}

/* a request finished, the next failed and the endpoint cannot be flushed at first */
static bool failed_flush_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	size_t length = 25000;
	uint8_t *buffer = zalloc(length);
	ci_request *requests[3] = {0};
	unsigned int before = fixture->completions, primes;
	uint32_t second;
	bool ready;

	case_number++;
	if (buffer)
		for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
			requests[i] = new_request(fixture, ep, i == 1 ? buffer : fixture->buffer,
						  i == 1 ? length : 64, false, false);
	ready = buffer && queue_all(ep, requests, ARRAY_SIZE(requests)) &&
		requests[1]->td_count > 1;
	check(ready, "queue requests around one with several descriptors");
	if (!ready)
		return false;
	mark_done(requests[0], 64);
	requests[1]->tds[0].ptr->token &= ~CI_TD_STATUS_ACTIVE;
	requests[1]->tds[0].ptr->token |= CI_TD_STATUS_TR_ERR;
	second = requests[1]->tds[1].ptr->token;
	primes = fixture->primes;
	fixture->flush_stuck = true;
	check(ci_udc_complete_next(ep, 0) == ETIMEDOUT, "report an endpoint which does not stop");
	check(fixture->completions == before + 1 && !requests[0]->request.queued &&
	      !requests[0]->request.status, "still complete the request before the failed one");
	check(ep->active == requests[1] && requests[1]->request.queued &&
	      requests[1]->td_count > 1 && requests[1]->tds[1].ptr->token == second,
	      "keep descriptors the controller may still read");
	check(fixture->primes == primes && requests[2]->request.queued,
	      "do not start the next request meanwhile");
	check(ci_udc_nuke(ep, ESHUTDOWN) == ETIMEDOUT && fixture->completions == before + 1,
	      "keep them as well when the endpoint is shut down too early");
	fixture->flush_stuck = false;
	check(!ci_udc_nuke(ep, ESHUTDOWN) && fixture->completions == before + 3 &&
	      requests[1]->request.status == ESHUTDOWN && requests[2]->request.status == ESHUTDOWN &&
	      !ep->active && !fixture->gadget.td_bitmap,
	      "give each request back once when the endpoint has stopped");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	free(buffer);
	return true;
}

static bool isoc_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	static const struct {
		uint32_t errors;
		int status;
		const char *message;
	} cases[] = {
		{ 0, 0, "take a short isochronous packet as it is" },
		{ CI_TD_STATUS_TR_ERR, 0, "take a lost isochronous packet as it is" },
		{ CI_TD_STATUS_DT_ERR, EPROTO, "report a buffer error of an isochronous request" },
		{ CI_TD_STATUS_HALTED, EPIPE, "report a halted isochronous request" },
	};
	uint8_t type = ep->type;
	bool ready = true;

	case_number++;
	ep->type = USB_ENDPOINT_XFER_ISOC;
	for (unsigned int i = 0; ready && i < ARRAY_SIZE(cases); i++) {
		ci_request *request = new_request(fixture, ep, fixture->buffer, 512, false, false);

		ready = request && !usb_ep_queue(&ep->ep, &request->request);
		check(ready, "queue an isochronous request");
		if (!ready)
			break;
		mark_done(request, 100);
		request->tds[0].ptr->token |= cases[i].errors;
		check(!ci_udc_complete_next(ep, 0) && fixture->last_status == cases[i].status &&
		      fixture->last_actual == 100, cases[i].message);
		usb_ep_free_request(&ep->ep, &request->request);
	}
	ep->type = type;
	return ready;
}

static bool append_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	uint32_t *stat = &fixture->registers[CI_OP_ENDPTSTAT / 4];
	ci_request *requests[5];
	unsigned int before = fixture->completions, primes;

	case_number++;
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		requests[i] = new_request(fixture, ep, fixture->buffer, 64, false, false);
	if (!requests[2] || !requests[3] || !requests[4] || !queue_all(ep, requests, 1)) {
		check(false, "queue a request before the ones added to it");
		return false;
	}
	primes = fixture->primes;
	check(!usb_ep_queue(&ep->ep, &requests[1]->request) && requests[1]->hardware_owned &&
	      fixture->primes == primes, "leave a running endpoint alone");
	check(!(fixture->registers[CI_OP_USBCMD / 4] & CI_USBCMD_ATDTW),
	      "clear the tripwire afterwards");

	/* the controller finished both and stopped just before the next one was linked */
	mark_done(requests[0], 64);
	mark_done(requests[1], 64);
	ep->qh->curr = first_td(requests[1]);
	*stat = 0;
	check(!usb_ep_queue(&ep->ep, &requests[2]->request) && fixture->primes == primes + 1 &&
	      ep->qh->td.next == first_td(requests[2]),
	      "prime a stopped endpoint for the added request");
	check(!ci_udc_complete_next(ep, 0) && fixture->completions == before + 2 &&
	      ep->active == requests[2] && fixture->primes == primes + 1,
	      "do not prime the added request twice");

	/* it stops while the endpoint status is read */
	mark_done(requests[2], 64);
	ep->qh->curr = first_td(requests[2]);
	fixture->stops_late = true;
	check(!usb_ep_queue(&ep->ep, &requests[3]->request) && fixture->primes == primes + 2 &&
	      ep->qh->td.next == first_td(requests[3]),
	      "read the endpoint status again when the tripwire was cleared");
	fixture->stops_late = false;

	/* it stopped on an error in the request before the last one */
	mark_done(requests[3], 0);
	requests[3]->tds[0].ptr->token |= CI_TD_STATUS_TR_ERR;
	ep->qh->curr = first_td(requests[2]);
	*stat = 0;
	check(!usb_ep_queue(&ep->ep, &requests[4]->request) && !requests[4]->hardware_owned &&
	      fixture->primes == primes + 2, "leave an endpoint with an error to its interrupt");
	check(!ci_udc_complete_next(ep, 0) && fixture->last_status == EILSEQ &&
	      ep->active == requests[4] && fixture->primes == primes + 3,
	      "start the added request when the failed one completes");
	check(!ci_udc_nuke(ep, ESHUTDOWN) && fixture->completions == before + 5 &&
	      !fixture->gadget.td_bitmap, "give every added request back once");
	for (unsigned int i = 0; i < ARRAY_SIZE(requests); i++)
		usb_ep_free_request(&ep->ep, &requests[i]->request);
	return true;
}

static bool flush_retained_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	ci_request *request = new_request(fixture, ep, fixture->buffer, 32, false, false);
	unsigned int before = fixture->completions;
	int r;

	case_number++;
	if (!request || usb_ep_queue(&ep->ep, &request->request)) {
		check(false, "queue a request for flush timeout");
		return false;
	}
	fixture->flush_stuck = true;
	r = usb_ep_dequeue(&ep->ep, &request->request);
	check(r == ETIMEDOUT, "report a bounded flush timeout");
	check(ep->active == request && request->request.queued &&
	      fixture->completions == before, "retain the request when hardware will not stop");
	fixture->flush_stuck = false;
	check(!ci_udc_nuke(ep, ECONNRESET) && fixture->completions == before + 1,
	      "retry cleanup after the flush timeout clears");
	usb_ep_free_request(&ep->ep, &request->request);
	return true;
}

static bool bounce_case(struct request_fixture *fixture, ci_gadget_ep *ep)
{
	uint8_t buffer[64];
	ci_request *request = new_request(fixture, ep, buffer, sizeof(buffer), false, false);
	int r;

	case_number++;
	if (!request)
		return false;
	for (size_t i = 0; i < sizeof(buffer); i++)
		buffer[i] = (uint8_t)i;
	request->ep = ep;
	request->direction_in = true;
	request->request.dma = UINT64_C(0x1234567890);
	request->request.dma_mapped = true;
	r = ci_udc_map_request(request);
	check(!r && request->bounce && request->dma <= CI_UDC_DMA_LIMIT,
	      "bounce a mapped request outside the 32-bit dTD address space");
	check(request->bounce && !memcmp(request->bounce, buffer, sizeof(buffer)),
	      "copy IN payload into the low DMA bounce buffer");
	ci_udc_unmap_request(request, false);
	check(!request->bounce && request->request.dma_mapped,
	      "release the bounce without unmapping the caller's request");
	usb_ep_free_request(&ep->ep, &request->request);
	return true;
}

static int chipidea_requests_selftest(void)
{
	struct request_fixture *fixture;
	ci_gadget_ep *ep_in;
	int r = 0, cleanup;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	active_fixture = fixture;
	fixture->hdrc.dev = &fixture->dev;
	fixture->hdrc.op = (volatile uint8_t *)fixture->registers;
	fixture->hdrc.op_length = sizeof(fixture->registers);
	fixture->hdrc.read32 = fake_read;
	fixture->hdrc.write32 = fake_write;
	fixture->hdrc.io_context = fixture;
	r = dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	if (r)
		goto out;
	r = ci_udc_init(&fixture->gadget, &fixture->hdrc, &fixture->dev, 32);
	if (r)
		goto out;
	r = ci_udc_activate(&fixture->gadget, true);
	if (r)
		goto destroy;
	ep_in = prepare_endpoint(fixture, true);
	if (!ep_in) {
		r = EINVAL;
		goto destroy;
	}
	passed = failed = 0;
	descriptor_layout();
	if (!multi_td_case(fixture, ep_in) || !boundary_case(fixture, ep_in) ||
	    !prime_retry_case(fixture, ep_in) || !cancellation_case(fixture, ep_in) ||
	    !nuke_case(fixture, ep_in) || !unlink_case(fixture, ep_in) ||
	    !rollback_case(fixture, ep_in) || !append_case(fixture, ep_in) ||
	    !failed_td_case(fixture, ep_in, true) || !failed_td_case(fixture, ep_in, false) ||
	    !failed_flush_case(fixture, ep_in) || !isoc_case(fixture, ep_in) ||
	    !flush_retained_case(fixture, ep_in) ||
	    !bounce_case(fixture, ep_in))
		r = EIO;
destroy:
	cleanup = ci_udc_destroy(&fixture->gadget);
	if (cleanup) {
		retained = fixture;
		active_fixture = retained;
		return cleanup;
	}
out:
	active_fixture = NULL;
	free(fixture);
	log_info("ChipIdea request self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(chipidea_requests, "chipidea-requests",
			 "ChipIdea gadget dTD queues and request retirement",
			 chipidea_requests_selftest, SELFTEST_DEFAULT);
