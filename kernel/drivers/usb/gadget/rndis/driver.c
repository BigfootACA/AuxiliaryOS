// SPDX-License-Identifier: GPL-2.0-or-later
#define TAG "usb-rndis"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <net/if_arp.h>
#include <kernel/core/log.h>
#include <kernel/mm/memory.h>
#include <kernel/net/ethernet.h>
#include "rndis.h"

static bool rndis_connected(struct rndis_state *state)
{
	return state->configured && state->protocol.initialized &&
	       state->protocol.filter;
}

static void rndis_update_carrier(struct rndis_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&state->lock);
	bool connected = rndis_connected(state);

	spinlock_unlock_irqrestore(&state->lock, flags);
	(void)netdev_set_carrier(state->netdev, connected);
}

static void rndis_notify(struct rndis_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&state->lock);
	int r;

	if (!state->configured || state->notify_busy || !state->notifications) {
		spinlock_unlock_irqrestore(&state->lock, flags);
		return;
	}
	state->notify_busy = true;
	spinlock_unlock_irqrestore(&state->lock, flags);
	/* RESPONSE_AVAILABLE is two little-endian words, 1 and 0. */
	state->notify_request->buf = state->notification;
	state->notify_request->length = 8;
	r = usb_ep_queue(state->function->endpoints[0], state->notify_request);
	if (r) {
		flags = spinlock_lock_irqsave(&state->lock);
		state->notify_busy = false;
		spinlock_unlock_irqrestore(&state->lock, flags);
		if (r != ESHUTDOWN)
			log_warn(
				"queue RNDIS notification failed: %s (queued %u allocated %u)",
				strerror(r), state->notify_request->queued,
				state->notify_request->allocated);
	}
}

static void rndis_notify_complete(usb_ep *ep, usb_request *request)
{
	struct rndis_state *state = request->context;
	uintn_t flags;

	(void)ep;
	flags = spinlock_lock_irqsave(&state->lock);
	state->notify_busy = false;
	if (!request->status && state->notifications)
		state->notifications--;
	spinlock_unlock_irqrestore(&state->lock, flags);
	if (!request->status)
		rndis_notify(state);
}

static int rndis_queue_out(struct rndis_state *state)
{
	if (!state->configured)
		return ESHUTDOWN;
	state->out_request->buf = state->out_buffer;
	state->out_request->length = RNDIS_BUFFER_SIZE;
	return usb_ep_queue(state->function->endpoints[1], state->out_request);
}

static void rndis_out_complete(usb_ep *ep, usb_request *request)
{
	struct rndis_state *state = request->context;
	const void *frame;
	size_t used, frame_length, offset = 0;
	uintn_t flags;
	bool connected;
	int r;

	(void)ep;
	if (!state->configured)
		return;
	flags = spinlock_lock_irqsave(&state->lock);
	connected = rndis_connected(state);
	spinlock_unlock_irqrestore(&state->lock, flags);
	if (!request->status && connected) {
		while (offset < request->actual) {
			/* Some hosts append one zero byte instead of a bulk ZLP. */
			if (request->actual - offset == 1 &&
			    !state->out_buffer[offset])
				break;
			r = rndis_packet_next(state->out_buffer + offset,
					      request->actual - offset, &used,
					      &frame, &frame_length);
			if (r)
				break;
			(void)ethernet_receive(state->netdev, frame,
					       frame_length);
			offset += used;
		}
	}
	if (request->status == ESHUTDOWN || request->status == ECONNRESET)
		return;
	r = rndis_queue_out(state);
	if (r && r != ESHUTDOWN)
		log_warn(
			"queue RNDIS receive failed: %s (queued %u allocated %u)",
			strerror(r), state->out_request->queued,
			state->out_request->allocated);
}

static void rndis_tx_release(struct rndis_tx_slot *slot)
{
	struct rndis_state *state = slot->state;
	uintn_t flags = spinlock_lock_irqsave(&state->lock);

	if (slot->busy) {
		slot->busy = false;
		state->tx_count--;
	}
	(void)netdev_tx_wake(state->netdev);
	spinlock_unlock_irqrestore(&state->lock, flags);
}

static void rndis_in_complete(usb_ep *ep, usb_request *request)
{
	(void)ep;
	rndis_tx_release(request->context);
}

static struct rndis_state *rndis_net_state(net_device *dev)
{
	return *(struct rndis_state **)netdev_priv(dev);
}

static int rndis_net_open(net_device *dev)
{
	rndis_update_carrier(rndis_net_state(dev));
	return 0;
}

static int rndis_net_stop(net_device *dev)
{
	return netdev_set_carrier(dev, false);
}

static int rndis_net_mtu(net_device *dev, uint32_t mtu)
{
	(void)dev;
	return mtu >= 68 && mtu <= 1500 ? 0 : EINVAL;
}

static int rndis_xmit_locked(net_device *dev, const void *frame, size_t length)
{
	struct rndis_state *state = rndis_net_state(dev);
	uintn_t flags = spinlock_lock_irqsave(&state->lock);
	uint32_t filter = state->protocol.filter;
	const uint8_t *dest = frame;
	struct rndis_tx_slot *slot = NULL;
	size_t used;
	int r;

	if (!rndis_connected(state)) {
		spinlock_unlock_irqrestore(&state->lock, flags);
		return ENETDOWN;
	}
	if (!frame || length < 14 || length > RNDIS_FRAME_SIZE) {
		spinlock_unlock_irqrestore(&state->lock, flags);
		return EMSGSIZE;
	}
	if (!(filter & RNDIS_PACKET_TYPE_PROMISCUOUS)) {
		bool broadcast = !memcmp(dest, "\xff\xff\xff\xff\xff\xff", 6);
		bool accept =
			broadcast ?
				filter & RNDIS_PACKET_TYPE_BROADCAST :
			(dest[0] & 1) ?
				filter & (RNDIS_PACKET_TYPE_MULTICAST |
					  RNDIS_PACKET_TYPE_ALL_MULTICAST) :
				(filter & RNDIS_PACKET_TYPE_DIRECTED) &&
					!memcmp(dest, state->protocol.host_mac,
						6);

		if (!accept) {
			spinlock_unlock_irqrestore(&state->lock, flags);
			return 0;
		}
	}
	for (unsigned int i = 0; i < RNDIS_TX_DEPTH; i++) {
		if (!state->tx[i].busy) {
			slot = &state->tx[i];
			break;
		}
	}
	if (!slot) {
		spinlock_unlock_irqrestore(&state->lock, flags);
		return EAGAIN;
	}
	slot->busy = true;
	if (++state->tx_count == RNDIS_TX_DEPTH)
		(void)netdev_tx_stop(dev);
	spinlock_unlock_irqrestore(&state->lock, flags);
	r = rndis_packet_wrap(slot->buffer, RNDIS_FRAME_SIZE + sizeof(rndis_data_header),
			      frame, length, &used);
	if (!r) {
		slot->request->buf = slot->buffer;
		slot->request->length = used;
		slot->request->zero = true;
		r = usb_ep_queue(state->function->endpoints[2], slot->request);
	}
	if (r)
		rndis_tx_release(slot);
	return r;
}

static int rndis_xmit(net_device *dev, const void *frame, size_t length)
{
	struct rndis_state *state = rndis_net_state(dev);
	int r;

	/* Completion callbacks may transmit while endpoint disable drains them. */
	if (mutex_trylock(&state->io_lock))
		return EAGAIN;
	r = rndis_xmit_locked(dev, frame, length);
	mutex_unlock(&state->io_lock);
	return r;
}

static const net_device_ops rndis_net_ops = {
	.open = rndis_net_open,
	.stop = rndis_net_stop,
	.start_xmit = rndis_xmit,
	.set_mtu = rndis_net_mtu,
};

static void rndis_command_complete(usb_ep *ep, usb_request *request)
{
	struct rndis_state *state = request->context;
	uintn_t flags;
	unsigned int before;
	int r;

	(void)ep;
	if (request->status || !state->configured)
		return;
	flags = spinlock_lock_irqsave(&state->lock);
	before = state->protocol.count;
	r = rndis_command(&state->protocol, state->command, request->actual);
	if (!r && state->protocol.count > before)
		state->notifications++;
	spinlock_unlock_irqrestore(&state->lock, flags);
	if (r)
		log_warn("RNDIS command rejected: %s", strerror(r));
	rndis_update_carrier(state);
	rndis_notify(state);
}

static int rndis_setup(usb_function *function, const usb_ctrlrequest *request)
{
	struct rndis_state *state = function->private;
	uint16_t length = usb_get_le16(&request->wLength);
	uintn_t flags;
	size_t used;
	int r;

	if (!state || !state->configured)
		return ESHUTDOWN;
	if (usb_get_le16(&request->wIndex) !=
		    usb_function_interface(function, 0) ||
	    usb_get_le16(&request->wValue))
		return EINVAL;
	if (request->bRequest == USB_CDC_SEND_ENCAPSULATED_COMMAND &&
	    request->bRequestType == 0x21) {
		if (length < 8 || length > RNDIS_CONTROL_BUFFER_SIZE)
			return EINVAL;
		return usb_composite_ep0_queue(function, state->command, length,
					       rndis_command_complete, state);
	}
	if (request->bRequest != USB_CDC_GET_ENCAPSULATED_RESPONSE ||
	    request->bRequestType != 0xa1 || !length)
		return ENOTSUP;
	flags = spinlock_lock_irqsave(&state->lock);
	r = rndis_response_get(&state->protocol, state->response,
			       MIN((size_t)length, RNDIS_RESPONSE_SIZE), &used);
	spinlock_unlock_irqrestore(&state->lock, flags);
	if (r)
		return r;
	return usb_composite_ep0_queue(function, state->response, used, NULL,
				       NULL);
}

static int rndis_disable_locked(struct rndis_state *state)
{
	uintn_t flags = spinlock_lock_irqsave(&state->lock);
	int first = 0, r;

	state->configured = false;
	spinlock_unlock_irqrestore(&state->lock, flags);
	(void)netdev_set_carrier(state->netdev, false);
	for (unsigned int i = 0; i < 3; i++) {
		r = usb_ep_disable(state->function->endpoints[i]);
		if (r && !first)
			first = r;
	}
	if (first)
		return first;
	flags = spinlock_lock_irqsave(&state->lock);
	if (state->tx_count) {
		spinlock_unlock_irqrestore(&state->lock, flags);
		return EBUSY;
	}
	rndis_protocol_reset(&state->protocol);
	state->notify_busy = false;
	state->notifications = 0;
	spinlock_unlock_irqrestore(&state->lock, flags);
	(void)netdev_tx_wake(state->netdev);
	return 0;
}

static int rndis_disable(struct rndis_state *state)
{
	int r = mutex_lock_uninterruptible(&state->io_lock);

	if (r)
		return r;
	r = rndis_disable_locked(state);
	mutex_unlock(&state->io_lock);
	return r;
}

static int rndis_configure(usb_function *function, uint8_t configuration)
{
	struct rndis_state *state = function->private;
	usb_speed speed = function->gadget->speed;
	uint16_t packet = speed >= USB_SPEED_SUPER ? 1024 :
			  speed == USB_SPEED_HIGH  ? 512 :
						     64;
	struct usb_endpoint_descriptor *descriptors[3];
	int r;

	if (!state || configuration > 1)
		return EINVAL;
	r = rndis_disable(state);
	if (r || !configuration)
		return r;
	state->protocol.speed = speed >= USB_SPEED_HIGH ? 480000000 : 12000000;
	descriptors[0] = &state->notify_desc;
	descriptors[1] = &state->out_desc;
	descriptors[2] = &state->in_desc;
	for (unsigned int i = 0; i < 3; i++) {
		*descriptors[i] = (usb_endpoint_descriptor) {
			.bLength = sizeof(usb_endpoint_descriptor),
			.bDescriptorType = USB_DT_ENDPOINT,
			.bEndpointAddress = function->endpoints[i]->address,
			.bmAttributes = i ? USB_ENDPOINT_XFER_BULK :
					    USB_ENDPOINT_XFER_INT,
			.wMaxPacketSize = usb_cpu_to_le16(i ? packet : 8),
			.bInterval = i			     ? 0 :
				     speed >= USB_SPEED_HIGH ? 9 :
							       32,
		};
		r = usb_ep_enable(function->endpoints[i], descriptors[i], NULL);
		if (r) {
			(void)rndis_disable(state);
			return r;
		}
	}
	state->configured = true;
	r = rndis_queue_out(state);
	if (r)
		(void)rndis_disable(state);
	return r;
}

static int rndis_set_interface(usb_function *function, uint8_t interface,
			       uint8_t alternate)
{
	if (alternate || interface < function->first_interface ||
	    interface >= function->first_interface + 2)
		return EINVAL;
	return 0;
}

static int rndis_bind(usb_function *function)
{
	static const uint8_t mac[] = { 0x02, 0, 0, 0, 0, 4 };
	static const uint8_t host[] = { 0x02, 0, 0, 0, 0, 5 };
	struct rndis_state *state;
	int r = ENOMEM;

	state = zalloc(sizeof(*state));
	if (!state)
		return ENOMEM;
	state->function = function;
	/* Each DMA direction owns complete cache lines. */
	state->io_buffer = memalign(PAGE_SIZE, (7 + RNDIS_TX_DEPTH) * PAGE_SIZE);
	if (!state->io_buffer)
		goto fail;
	memzero(state->io_buffer, (7 + RNDIS_TX_DEPTH) * PAGE_SIZE);
	state->notification = state->io_buffer;
	state->command = state->io_buffer + PAGE_SIZE;
	state->response = state->io_buffer + 2 * PAGE_SIZE;
	state->out_buffer = state->io_buffer + 3 * PAGE_SIZE;
	spinlock_init(&state->lock);
	mutex_init(&state->io_lock, "rndis-io");
	memcpy(state->protocol.host_mac, host, sizeof(host));
	state->notification[0] = 1;
	state->notify_request = usb_ep_alloc_request(function->endpoints[0]);
	state->out_request = usb_ep_alloc_request(function->endpoints[1]);
	if (!state->notify_request || !state->out_request)
		goto fail;
	for (unsigned int i = 0; i < RNDIS_TX_DEPTH; i++) {
		struct rndis_tx_slot *slot = &state->tx[i];

		slot->state = state;
		slot->buffer = state->io_buffer + (7 + i) * PAGE_SIZE;
		slot->request = usb_ep_alloc_request(function->endpoints[2]);
		if (!slot->request)
			goto fail;
		slot->request->complete = rndis_in_complete;
		slot->request->context = slot;
	}
	state->notify_request->complete = rndis_notify_complete;
	state->notify_request->context = state;
	state->out_request->complete = rndis_out_complete;
	state->out_request->context = state;
	state->netdev = netdev_alloc(sizeof(state), "rndis%d", &rndis_net_ops);
	if (!state->netdev)
		goto fail;
	*(struct rndis_state **)netdev_priv(state->netdev) = state;
	state->netdev->type = ARPHRD_ETHER;
	state->netdev->usb = true;
	state->netdev->flags = NETDEV_F_BROADCAST | NETDEV_F_MULTICAST;
	state->netdev->mtu = 1500;
	r = netdev_set_address(state->netdev, mac, sizeof(mac));
	if (!r)
		r = netdev_register(state->netdev);
	if (r)
		goto fail;
	function->private = state;
	return 0;
fail:
	if (state->netdev)
		netdev_put(state->netdev);
	if (state->notify_request)
		usb_ep_free_request(function->endpoints[0],
				    state->notify_request);
	if (state->out_request)
		usb_ep_free_request(function->endpoints[1], state->out_request);
	for (unsigned int i = 0; i < RNDIS_TX_DEPTH; i++)
		if (state->tx[i].request)
			usb_ep_free_request(function->endpoints[2], state->tx[i].request);
	free(state->io_buffer);
	free(state);
	return r;
}

static void rndis_unbind(usb_function *function)
{
	struct rndis_state *state = function->private;
	int r;

	if (!state)
		return;
	r = rndis_disable(state);
	if (!r && state->netdev->registered)
		r = netdev_unregister(state->netdev);
	if (r) {
		log_error("release RNDIS function failed: %s", strerror(r));
		return;
	}
	netdev_put(state->netdev);
	usb_ep_free_request(function->endpoints[0], state->notify_request);
	usb_ep_free_request(function->endpoints[1], state->out_request);
	for (unsigned int i = 0; i < RNDIS_TX_DEPTH; i++)
		usb_ep_free_request(function->endpoints[2], state->tx[i].request);
	function->private = NULL;
	free(state->io_buffer);
	free(state);
}

static const usb_function_endpoint rndis_endpoints[] = {
	{ .direction = USB_DIR_IN, .type = USB_ENDPOINT_XFER_INT },
	{ .direction = USB_DIR_OUT, .type = USB_ENDPOINT_XFER_BULK },
	{ .direction = USB_DIR_IN, .type = USB_ENDPOINT_XFER_BULK },
};

static const usb_os_descriptor rndis_os_descriptor = {
	.compatible_id = "RNDIS",
	.sub_compatible_id = "5162001",
};

static const usb_function_driver rndis_driver = {
	.name = "rndis",
	.order = 5,
	.interface_count = 2,
	.has_iad = true,
	.endpoints = rndis_endpoints,
	.endpoint_count = ARRAY_SIZE(rndis_endpoints),
	.os = &rndis_os_descriptor,
	.bind = rndis_bind,
	.unbind = rndis_unbind,
	.describe = rndis_describe,
	.setup = rndis_setup,
	.set_configuration = rndis_configure,
	.set_interface = rndis_set_interface,
};

REGISTER_USB_FUNCTION(rndis_function, &rndis_driver);
