/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-fastboot"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/task/workqueue.h>
#include <kernel/usb/usb-composite.h>
#include "fastboot.h"

#define FASTBOOT_BUFFER_SIZE 65536U

typedef struct fastboot_state {
	usb_function *function;
	usb_request *out_request, *in_request;
	usb_endpoint_descriptor out_descriptor, in_descriptor;
	uint8_t out_buffer[FASTBOOT_BUFFER_SIZE], in_buffer[FASTBOOT_BUFFER_SIZE];
	fastboot_session session;
	work_struct work;
	size_t out_length;
	bool configured, in_pending;
} fastboot_state;

typedef struct fastboot_descriptors {
	usb_interface_descriptor interface;
	usb_endpoint_descriptor bulk_out, bulk_in;
} cdecl_attr_packed fastboot_descriptors;

static int fastboot_reply(void *private, const char *data, size_t length)
{
	fastboot_state *state = private;
	if (length > sizeof(state->in_buffer) || state->in_pending)
		return EBUSY;
	memcpy(state->in_buffer, data, length);
	state->in_request->buf = state->in_buffer;
	state->in_request->length = length;
	state->in_request->zero = false;
	state->in_request->short_not_ok = false;
	state->in_pending = true;
	int error = usb_ep_queue(state->function->endpoints[1], state->in_request);
	if (error)
		state->in_pending = false;
	return error;
}

static int fastboot_default_getvar(void *private, const char *name,
				   char *value, size_t capacity)
{
	(void)private;
	if (!strcmp(name, "version")) {
		if (capacity < 4) return ENOSPC;
		strcpy(value, "0.4");
		return 0;
	}
	if (!strcmp(name, "product")) {
		if (capacity < 5) return ENOSPC;
		strcpy(value, "aux");
		return 0;
	}
	return ENOENT;
}

/*
 * Storage is supplied by the installation service. Keeping the transport
 * backend separate lets it enforce its manifest and partition policy before
 * a stream reaches block I/O.
 */
static const fastboot_backend fastboot_default_backend = {
	.getvar = fastboot_default_getvar,
};

static int fastboot_queue_out(fastboot_state *state)
{
	if (!state->configured || state->in_pending)
		return ESHUTDOWN;
	state->out_request->buf = state->out_buffer;
	state->out_request->length = sizeof(state->out_buffer);
	state->out_request->zero = false;
	state->out_request->short_not_ok = false;
	return usb_ep_queue(state->function->endpoints[0], state->out_request);
}

static void fastboot_in_complete(usb_ep *ep, usb_request *request)
{
	fastboot_state *state = request ? request->context : NULL;
	(void)ep;
	if (!state)
		return;
	state->in_pending = false;
	if (state->configured)
		(void)fastboot_queue_out(state);
}

static void fastboot_process_work(work_struct *work)
{
	fastboot_state *state = container_of(work, fastboot_state, work);
	size_t length = state->out_length;
	int error;
	state->out_length = 0;
	if (!state->configured || !length)
		return;
	error = state->session.downloading ?
		fastboot_data(&state->session, state->out_buffer, length) :
		fastboot_command(&state->session, state->out_buffer, length);
	if (error && !state->in_pending)
		(void)fastboot_reply(state, "FAILtransport", 13);
	if (!state->in_pending)
		(void)fastboot_queue_out(state);
}

static void fastboot_out_complete(usb_ep *ep, usb_request *request)
{
	fastboot_state *state = request ? request->context : NULL;
	(void)ep;
	if (!state || !state->configured)
		return;
	if (request->status) {
		if (request->status != ESHUTDOWN && request->status != ECONNRESET)
			(void)fastboot_reply(state, "FAILtransport", 13);
		return;
	}
	if (request->actual) {
		state->out_length = request->actual;
		if (!schedule_work(&state->work))
			(void)fastboot_queue_out(state);
	} else
		(void)fastboot_queue_out(state);
}

static int fastboot_disable(fastboot_state *state)
{
	int first = 0, error;
	state->configured = false;
	(void)cancel_work_sync(&state->work);
	state->in_pending = false;
	if ((error = usb_ep_disable(state->function->endpoints[1]))) first = error;
	if ((error = usb_ep_disable(state->function->endpoints[0])) && !first) first = error;
	return first;
}

static void fastboot_prepare_endpoints(fastboot_state *state, usb_speed speed)
{
	uint16_t packet = speed >= USB_SPEED_SUPER ? 1024 :
		speed == USB_SPEED_HIGH ? 512 : 64;
	state->out_descriptor = (usb_endpoint_descriptor) {
		.bLength = sizeof(state->out_descriptor),
		.bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = state->function->endpoints[0]->address,
		.bmAttributes = USB_ENDPOINT_XFER_BULK,
		.wMaxPacketSize = usb_cpu_to_le16(packet),
	};
	state->in_descriptor = state->out_descriptor;
	state->in_descriptor.bEndpointAddress = state->function->endpoints[1]->address;
}

static int fastboot_set_configuration(usb_function *function, uint8_t configuration)
{
	fastboot_state *state = function ? function->private : NULL;
	int error;
	if (!state || configuration > 1) return EINVAL;
	if ((error = fastboot_disable(state))) return error;
	if (!configuration) return 0;
	fastboot_prepare_endpoints(state, function->gadget->speed);
	if ((error = usb_ep_enable(function->endpoints[0], &state->out_descriptor, NULL)))
		return error;
	if ((error = usb_ep_enable(function->endpoints[1], &state->in_descriptor, NULL))) {
		(void)usb_ep_disable(function->endpoints[0]);
		return error;
	}
	state->configured = true;
	fastboot_session_init(&state->session,
			      fastboot_bridge_claimed() ? fastboot_bridge_backend() :
			      &fastboot_default_backend,
			      true, fastboot_reply, state);
	fastboot_bridge_bind_session(&state->session);
	if ((error = fastboot_queue_out(state))) {
		(void)fastboot_disable(state);
		return error;
	}
	return 0;
}

static int fastboot_describe(usb_function *function, usb_speed speed,
			     bool other_speed, void *buffer, size_t capacity,
			     size_t *length)
{
	fastboot_descriptors descriptor;
	uint16_t packet;
	if (!function || !buffer || !length || capacity < sizeof(descriptor))
		return EINVAL;
	if (other_speed)
		speed = speed == USB_SPEED_HIGH ? USB_SPEED_FULL : USB_SPEED_HIGH;
	packet = speed >= USB_SPEED_SUPER ? 1024 : speed == USB_SPEED_HIGH ? 512 : 64;
	memzero(&descriptor, sizeof(descriptor));
	descriptor.interface.bLength = sizeof(descriptor.interface);
	descriptor.interface.bDescriptorType = USB_DT_INTERFACE;
	descriptor.interface.bInterfaceNumber = usb_function_interface(function, 0);
	descriptor.interface.bNumEndpoints = 2;
	descriptor.interface.bInterfaceClass = USB_CLASS_VENDOR_SPEC;
	descriptor.interface.bInterfaceSubClass = 0x42;
	descriptor.interface.bInterfaceProtocol = 0x03;
	descriptor.bulk_out.bLength = sizeof(descriptor.bulk_out);
	descriptor.bulk_out.bDescriptorType = USB_DT_ENDPOINT;
	descriptor.bulk_out.bEndpointAddress = function->endpoints[0]->address;
	descriptor.bulk_out.bmAttributes = USB_ENDPOINT_XFER_BULK;
	descriptor.bulk_out.wMaxPacketSize = usb_cpu_to_le16(packet);
	descriptor.bulk_in = descriptor.bulk_out;
	descriptor.bulk_in.bEndpointAddress = function->endpoints[1]->address;
	memcpy(buffer, &descriptor, sizeof(descriptor));
	*length = sizeof(descriptor);
	return 0;
}

static int fastboot_bind(usb_function *function)
{
	fastboot_state *state;
	char mode[16];
	if (!cmdline_get_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot"))
		return EPERM;
	if (!function || function->endpoint_count != 2 ||
	    !(state = zalloc(sizeof(*state))))
		return EINVAL;
	state->function = function;
	function->private = state;
	INIT_WORK(&state->work, fastboot_process_work);
	if (!(state->out_request = usb_ep_alloc_request(function->endpoints[0])) ||
	    !(state->in_request = usb_ep_alloc_request(function->endpoints[1])))
		goto fail;
	state->out_request->complete = fastboot_out_complete;
	state->out_request->context = state;
	state->in_request->complete = fastboot_in_complete;
	state->in_request->context = state;
	return 0;
fail:
	if (state->in_request) usb_ep_free_request(function->endpoints[1], state->in_request);
	if (state->out_request) usb_ep_free_request(function->endpoints[0], state->out_request);
	free(state);
	function->private = NULL;
	return ENOMEM;
}

static void fastboot_unbind(usb_function *function)
{
	fastboot_state *state = function ? function->private : NULL;
	if (!state) return;
	(void)fastboot_disable(state);
	fastboot_bridge_unbind_session(&state->session);
	if (state->in_request) usb_ep_free_request(function->endpoints[1], state->in_request);
	if (state->out_request) usb_ep_free_request(function->endpoints[0], state->out_request);
	free(state);
	function->private = NULL;
}

static const usb_function_endpoint fastboot_endpoints[] = {
	{ .direction = USB_DIR_OUT, .type = USB_ENDPOINT_XFER_BULK },
	{ .direction = USB_DIR_IN, .type = USB_ENDPOINT_XFER_BULK },
};

static const usb_function_driver fastboot_driver = {
	.name = "fastboot",
	.order = 11,
	.interface_count = 1,
	.endpoints = fastboot_endpoints,
	.endpoint_count = ARRAY_SIZE(fastboot_endpoints),
	.bind = fastboot_bind,
	.unbind = fastboot_unbind,
	.describe = fastboot_describe,
	.set_configuration = fastboot_set_configuration,
};

REGISTER_USB_FUNCTION(fastboot_function, &fastboot_driver);
