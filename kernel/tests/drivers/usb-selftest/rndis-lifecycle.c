// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdlib.h>
#include <string.h>
#include <net/if_arp.h>
#include "../../../drivers/usb/gadget/rndis/rndis.h"
#include "usb-selftest-private.h"

struct rndis_test_endpoint {
	usb_ep ep;
	usb_request *pending;
	usb_request *requests[RNDIS_TX_DEPTH];
	unsigned int count;
	int queue_error;
	int disable_error;
};

static int rndis_test_enable(usb_ep *ep, const usb_endpoint_descriptor *desc,
			     const usb_ss_endpoint_comp_descriptor *comp)
{
	(void)ep;
	(void)desc;
	(void)comp;
	return 0;
}

static usb_request *rndis_test_pop(struct rndis_test_endpoint *test)
{
	usb_request *request = test->pending;

	if (request) {
		test->count--;
		memmove(test->requests, test->requests + 1, test->count * sizeof(request));
		test->pending = test->count ? test->requests[0] : NULL;
	}
	return request;
}

static int rndis_test_disable(usb_ep *ep)
{
	struct rndis_test_endpoint *test = ep->driver_data;
	usb_request *request;

	if (test->disable_error)
		return test->disable_error;
	while ((request = rndis_test_pop(test)))
		usb_gadget_giveback_request(ep, request, ESHUTDOWN, 0);
	return 0;
}

static int rndis_test_queue(usb_ep *ep, usb_request *request)
{
	struct rndis_test_endpoint *test = ep->driver_data;

	if (test->queue_error)
		return test->queue_error;
	if (test->count == RNDIS_TX_DEPTH)
		return ENOSPC;
	test->requests[test->count++] = request;
	if (test->count == 1)
		test->pending = request;
	return 0;
}

static const usb_ep_ops rndis_test_ops = {
	.enable = rndis_test_enable,
	.disable = rndis_test_disable,
	.queue = rndis_test_queue,
};

void test_usb_rndis_lifecycle(void)
{
	const usb_function_driver *driver = NULL;
	struct rndis_test_endpoint endpoints[3] = { 0 };
	usb_gadget gadget = { .speed = USB_SPEED_HIGH };
	usb_function function = { .gadget = &gadget, .endpoint_count = 3 };
	struct rndis_state *state;
	uint8_t frame[60] = { 0 };
	usb_request *request;
	int r;

	FOREACH_INITDATA(INITDATA_USB_FUNCTION, item) {
		const usb_function_driver *candidate = item.data->value;

		if (candidate && !strcmp(candidate->name, "rndis"))
			driver = candidate;
	}
	if (!driver) {
		check(false, "find the RNDIS gadget for lifecycle validation");
		return;
	}
	function.driver = driver;
	for (unsigned int i = 0; i < 3; i++) {
		endpoints[i].ep = (usb_ep) {
			.ops = &rndis_test_ops,
			.address = i == 1 ? 1 : USB_DIR_IN | (i ? 2 : 1),
			.maxpacket_limit = 1024,
			.caps = { .type_bulk = true, .type_int = true,
				  .dir_in = i != 1, .dir_out = i == 1 },
			.driver_data = &endpoints[i],
		};
		function.endpoints[i] = &endpoints[i].ep;
	}
	r = driver->bind(&function);
	check(!r && function.private, "bind actual RNDIS requests and a native network device");
	if (r)
		return;
	state = function.private;
	/* Keep automatic IPv6 traffic out of this raw transmit fixture. */
	uintn_t flags = spinlock_lock_irqsave(&state->netdev->lock);
	state->netdev->type = ARPHRD_NONE;
	spinlock_unlock_irqrestore(&state->netdev->lock, flags);
	r = driver->set_configuration(&function, 1);
	check(!r && endpoints[1].pending == state->out_request,
	      "configure the actual RNDIS function and arm Ethernet reception");
	if (r)
		goto done;
	state->protocol.initialized = true;
	state->protocol.filter = RNDIS_DEFAULT_FILTER;
	memcpy(frame, state->protocol.host_mac, 6);
	frame[6] = 2;
	check(!netdev_set_up(state->netdev, true), "open the RNDIS network interface");
	{
		bool accepted = true;

		for (unsigned int i = 0; i < RNDIS_TX_DEPTH; i++) {
			frame[14] = i;
			accepted &= !netdev_xmit(state->netdev, frame, sizeof(frame));
		}
		for (unsigned int i = 0; i < endpoints[2].count; i++) {
			usb_request *queued = endpoints[2].requests[i];

			accepted &= queued->length == sizeof(rndis_data_header) + sizeof(frame) &&
				((uint8_t *)queued->buf)[sizeof(rndis_data_header) + 14] == i;
		}
		check(accepted && state->tx_count == RNDIS_TX_DEPTH &&
		      endpoints[2].count == RNDIS_TX_DEPTH && state->netdev->tx_stopped &&
		      netdev_xmit(state->netdev, frame, sizeof(frame)) == EAGAIN,
		      "queue bounded RNDIS packets and stop producers only when all slots are owned");
	}
	request = rndis_test_pop(&endpoints[2]);
	if (request)
		usb_gadget_giveback_request(&endpoints[2].ep, request, 0, request->length);
	check(request && !state->netdev->tx_stopped && state->tx_count == RNDIS_TX_DEPTH - 1,
	      "wake network producers after a RNDIS completion releases a transmit slot");
	while ((request = rndis_test_pop(&endpoints[2])))
		usb_gadget_giveback_request(&endpoints[2].ep, request, 0, request->length);
	endpoints[2].queue_error = EIO;
	check(netdev_xmit(state->netdev, frame, sizeof(frame)) == EIO &&
	      !state->netdev->tx_stopped && !state->tx_count,
	      "release transmit ownership after an injected endpoint queue failure");
	endpoints[2].queue_error = 0;
	check(!netdev_xmit(state->netdev, frame, sizeof(frame)),
	      "retry RNDIS transmission after a recoverable queue failure");
	endpoints[2].disable_error = EIO;
	check(driver->set_configuration(&function, 0) == EIO &&
	      endpoints[2].pending && state->tx[0].request->allocated,
	      "retain live RNDIS request storage when endpoint disable fails");
	endpoints[2].disable_error = 0;
	check(!driver->set_configuration(&function, 0) && !endpoints[1].pending &&
	      !endpoints[2].pending && !state->tx_count &&
	      netdev_xmit(state->netdev, frame, sizeof(frame)) == ENETDOWN,
	      "retry checked disable and reject traffic after RNDIS disconnect");
 done:
	driver->unbind(&function);
	check(!function.private, "release RNDIS network and request ownership after quiescence");
}
