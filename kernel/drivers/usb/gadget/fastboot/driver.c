/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-fastboot"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/workqueue.h>
#include <kernel/usb/usb-composite.h>
#include "fastboot.h"

#define FASTBOOT_BUFFER_SIZE 65536U
/* 512-byte value with one non-empty byte per line plus the final reply. */
#define FASTBOOT_REPLY_QUEUE 260U

#ifdef CONFIG_SELFTEST
static bool test_fastboot_allow_bind;
#endif

typedef struct fastboot_reply_slot {
	size_t length;
	char data[FASTBOOT_REPLY_MAX];
} fastboot_reply_slot;

typedef struct fastboot_state {
	usb_function *function;
	usb_request *out_request, *in_request;
	usb_endpoint_descriptor out_descriptor, in_descriptor;
	uint8_t out_buffer[FASTBOOT_BUFFER_SIZE] usb_dma_aligned;
	uint8_t in_buffer[FASTBOOT_REPLY_MAX] usb_dma_aligned;
	fastboot_reply_slot replies[FASTBOOT_REPLY_QUEUE] usb_dma_aligned;
	fastboot_session session;
	work_struct work;
	spinlock reply_lock;
	unsigned reply_head, reply_count;
	size_t out_length;
	bool configured, in_pending, out_pending;
} fastboot_state;

USB_DMA_OWN_LINES(fastboot_state, out_buffer, in_buffer);
USB_DMA_OWN_LINES(fastboot_state, in_buffer, replies);

typedef struct fastboot_descriptors {
	usb_interface_descriptor interface;
	usb_endpoint_descriptor bulk_out, bulk_in;
} cdecl_attr_packed fastboot_descriptors;

static int fastboot_queue_out(fastboot_state *);
static void fastboot_transport_fail(fastboot_state *);

static int fastboot_kick_in_locked(fastboot_state *state)
{
	fastboot_reply_slot *slot;
	int error;
	if (!state->configured || state->in_pending || !state->reply_count)
		return 0;
	slot = &state->replies[state->reply_head];
	memcpy(state->in_buffer, slot->data, slot->length);
	state->in_request->buf = state->in_buffer;
	state->in_request->length = slot->length;
	state->in_request->zero = false;
	state->in_request->short_not_ok = false;
	state->in_pending = true;
	error = usb_ep_queue(state->function->endpoints[1], state->in_request);
	if (error) {
		state->in_pending = false;
		state->reply_head = state->reply_count = 0;
	}
	return error;
}

static int fastboot_reply(void *private, const char *data, size_t length)
{
	fastboot_state *state = private;
	unsigned slot;
	uintn_t flags;
	int error = 0;
	bool recover = false;
	if (length > FASTBOOT_REPLY_MAX)
		return E2BIG;
	flags = spinlock_lock_irqsave(&state->reply_lock);
	if (state->reply_count >= FASTBOOT_REPLY_QUEUE) {
		error = ENOBUFS;
		goto out;
	}
	slot = (state->reply_head + state->reply_count) %
		FASTBOOT_REPLY_QUEUE;
	memcpy(state->replies[slot].data, data, length);
	state->replies[slot].length = length;
	state->reply_count++;
	if (!state->in_pending) {
		int queue_error = fastboot_kick_in_locked(state);
		if (!state->in_pending)
			error = EIO;
		if (queue_error) {
			error = queue_error;
			recover = true;
		}
	}
out:
	spinlock_unlock_irqrestore(&state->reply_lock, flags);
	if (recover) {
		fastboot_transport_fail(state);
	}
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

#ifdef CONFIG_SELFTEST
static const fastboot_backend *fastboot_test_backend;
static fastboot_state *fastboot_test_state;

void fastboot_bridge_test_set_backend(const fastboot_backend *backend)
{
	fastboot_test_backend = backend;
}

void fastboot_bridge_test_authorize(const char *const *names, size_t count)
{
	if (fastboot_test_state)
		fastboot_session_authorize(&fastboot_test_state->session, names,
					   count);
}
#endif

static const fastboot_backend *fastboot_active_backend(void)
{
#ifdef CONFIG_SELFTEST
	if (fastboot_test_backend)
		return fastboot_test_backend;
#endif
	return fastboot_bridge_claimed() ? fastboot_bridge_backend() :
		&fastboot_default_backend;
}

static int fastboot_dispatch_getvar(void *private, const char *name,
				    char *value, size_t capacity)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	return backend->getvar(backend->private, name, value, capacity);
}

static int fastboot_dispatch_download_begin(void *private, uint64_t size,
					    uint64_t token)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->download_begin(backend->private, size, token);
}

static int fastboot_dispatch_download_data(void *private, const void *data,
					   size_t length, uint64_t token)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->download_data(backend->private, data, length, token);
}

static int fastboot_dispatch_download_end(void *private, uint64_t token,
					  uint64_t size)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->download_end(backend->private, token, size);
}

static int fastboot_dispatch_download_abort(void *private, uint64_t token)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return 0;
	return backend->download_abort ?
		backend->download_abort(backend->private, token) : 0;
}

static int fastboot_dispatch_flash(void *private, const char *name,
				   uint64_t token, uint64_t size)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->flash(backend->private, name, token, size);
}

static int fastboot_dispatch_erase(void *private, const char *name)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->erase(backend->private, name);
}

static int fastboot_dispatch_reboot(void *private, const char *target)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->reboot(backend->private, target);
}

static int fastboot_dispatch_oem(void *private, const char *command,
				 char *value, size_t capacity, uint64_t token)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend) return ENOTCONN;
	return backend->oem(backend->private, command, value, capacity, token);
}

static const char *fastboot_dispatch_last_error(void *private)
{
	const fastboot_backend *backend = fastboot_active_backend();
	(void)private;
	if (backend == &fastboot_default_backend || !backend->last_error)
		return NULL;
	return backend->last_error(backend->private);
}

static const fastboot_backend fastboot_dispatch_backend = {
	.getvar = fastboot_dispatch_getvar,
	.download_begin = fastboot_dispatch_download_begin,
	.download_data = fastboot_dispatch_download_data,
	.download_end = fastboot_dispatch_download_end,
	.download_abort = fastboot_dispatch_download_abort,
	.flash = fastboot_dispatch_flash,
	.erase = fastboot_dispatch_erase,
	.reboot = fastboot_dispatch_reboot,
	.oem = fastboot_dispatch_oem,
	.last_error = fastboot_dispatch_last_error,
};

static int fastboot_queue_out(fastboot_state *state)
{
	size_t length = sizeof(state->out_buffer);
	if (!state->configured)
		return ESHUTDOWN;
	if (state->out_pending || state->in_pending || state->reply_count)
		return EBUSY;
	if (state->session.downloading && state->session.expected >
	    state->session.received) {
		uint64_t left = state->session.expected - state->session.received;
		if (left < length) length = (size_t)left;
	}
	state->out_request->buf = state->out_buffer;
	state->out_request->length = length;
	state->out_request->zero = false;
	state->out_request->short_not_ok = false;
	int error = usb_ep_queue(state->function->endpoints[0], state->out_request);
	if (!error) state->out_pending = true;
	return error;
}

static bool fastboot_queue_error(int error)
{
	return error && error != EBUSY && error != ESHUTDOWN;
}

static void fastboot_transport_fail(fastboot_state *state)
{
	uintn_t flags;
	int error;
	fastboot_session_discard(&state->session);
	if (state->in_request && state->in_request->queued)
		(void)usb_ep_dequeue(state->function->endpoints[1],
				     state->in_request);
	if (state->out_request && state->out_request->queued)
		(void)usb_ep_dequeue(state->function->endpoints[0],
				     state->out_request);
	flags = spinlock_lock_irqsave(&state->reply_lock);
	state->in_pending = false;
	state->out_pending = false;
	state->reply_head = state->reply_count = 0;
	spinlock_unlock_irqrestore(&state->reply_lock, flags);
	if (!state->configured)
		return;
	error = fastboot_queue_out(state);
	if (error && error != EBUSY) {
		state->configured = false;
		if (error != ESHUTDOWN && error != ECONNRESET)
			log_error("fastboot transport rearm failed: %s",
				  strerror(error));
	}
}

static void fastboot_in_complete(usb_ep *ep, usb_request *request)
{
	fastboot_state *state = request ? request->context : NULL;
	bool abort = false;
	int queue_error = 0;
	(void)ep;
	if (!state)
		return;
	if (request->status && request->status != ESHUTDOWN &&
	    request->status != ECONNRESET)
		abort = true;
	uintn_t flags = spinlock_lock_irqsave(&state->reply_lock);
	state->in_pending = false;
	if (abort) {
		state->reply_head = state->reply_count = 0;
	} else if (state->reply_count) {
		state->reply_head = (state->reply_head + 1) % FASTBOOT_REPLY_QUEUE;
		state->reply_count--;
		queue_error = fastboot_kick_in_locked(state);
	}
	spinlock_unlock_irqrestore(&state->reply_lock, flags);
	if (queue_error)
		fastboot_transport_fail(state);
	else if (abort)
		fastboot_session_discard(&state->session);
	if (!queue_error && state->configured && !state->reply_count &&
	    fastboot_queue_error(fastboot_queue_out(state)))
		fastboot_transport_fail(state);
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
	if (!state->in_pending &&
	    fastboot_queue_error(fastboot_queue_out(state)))
		fastboot_transport_fail(state);
}

static void fastboot_out_complete(usb_ep *ep, usb_request *request)
{
	fastboot_state *state = request ? request->context : NULL;
	(void)ep;
	if (!state || !state->configured)
		return;
	state->out_pending = false;
	if (request->status) {
		fastboot_session_discard(&state->session);
		if (request->status != ESHUTDOWN && request->status != ECONNRESET)
			(void)fastboot_reply(state, "FAILtransport", 13);
		if (state->configured && request->status != ESHUTDOWN &&
		    fastboot_queue_error(fastboot_queue_out(state)))
			fastboot_transport_fail(state);
		return;
	}
	if (request->actual) {
		state->out_length = request->actual;
		if (!schedule_work(&state->work) &&
		    fastboot_queue_error(fastboot_queue_out(state)))
			fastboot_transport_fail(state);
	} else if (fastboot_queue_error(fastboot_queue_out(state)))
		fastboot_transport_fail(state);
}

static int fastboot_disable(fastboot_state *state)
{
	int first = 0, error;
	state->configured = false;
#ifdef CONFIG_SELFTEST
	if (fastboot_test_state == state)
		fastboot_test_state = NULL;
#endif
	fastboot_bridge_cancel_session(&state->session);
	(void)cancel_work_sync(&state->work);
	fastboot_session_discard(&state->session);
	fastboot_bridge_unbind_session(&state->session);
	spinlock_lock(&state->reply_lock);
	state->in_pending = false;
	state->out_pending = false;
	state->reply_head = state->reply_count = 0;
	spinlock_unlock(&state->reply_lock);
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
	fastboot_session_init(&state->session, &fastboot_dispatch_backend, true,
			      fastboot_reply, state);
#ifdef CONFIG_SELFTEST
	fastboot_test_state = state;
#endif
	if ((error = fastboot_bridge_bind_session(&state->session))) {
		(void)fastboot_disable(state);
		return error;
	}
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

static bool fastboot_install_mode(void)
{
	char mode[16];
	return cmdline_get_value(mode, sizeof(mode), "install_mode") &&
		!strcmp(mode, "fastboot");
}

static int fastboot_bind(usb_function *function)
{
	fastboot_state *state;
	bool allowed = fastboot_install_mode();
#ifdef CONFIG_SELFTEST
	allowed = allowed || test_fastboot_allow_bind;
#endif
	if (!allowed)
		return EPERM;
	if (!function || function->endpoint_count != 2 ||
	    !(state = memalign(USB_DMA_ALIGN, sizeof(*state))))
		return EINVAL;
	memzero(state, sizeof(*state));
	state->function = function;
	spinlock_init(&state->reply_lock);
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
	.optional = true,
	.by_default = fastboot_install_mode,
	.bind = fastboot_bind,
	.unbind = fastboot_unbind,
	.describe = fastboot_describe,
	.set_configuration = fastboot_set_configuration,
};

REGISTER_USB_FUNCTION(fastboot_function, &fastboot_driver);

#ifdef CONFIG_SELFTEST
static usb_ep test_fastboot_in, test_fastboot_out;
static unsigned test_fastboot_in_queued, test_fastboot_out_queued,
	test_fastboot_queue_fail, test_fastboot_queue_fail_out;
static unsigned test_fastboot_aborts;

static int test_fastboot_enable(usb_ep *ep,
				const usb_endpoint_descriptor *desc,
				const usb_ss_endpoint_comp_descriptor *comp)
{
	(void)ep; (void)desc; (void)comp;
	return 0;
}

static int test_fastboot_disable(usb_ep *ep)
{
	(void)ep;
	return 0;
}

static usb_request *test_fastboot_alloc(usb_ep *ep)
{
	(void)ep;
	return zalloc(sizeof(usb_request));
}

static void test_fastboot_free(usb_ep *ep, usb_request *request)
{
	(void)ep;
	free(request);
}

static int test_fastboot_queue(usb_ep *ep, usb_request *request)
{
	if (ep == &test_fastboot_in && test_fastboot_queue_fail) {
		test_fastboot_queue_fail--;
		return -EIO;
	}
	if (ep == &test_fastboot_out && test_fastboot_queue_fail_out) {
		test_fastboot_queue_fail_out--;
		return -EIO;
	}
	if (ep == &test_fastboot_in)
		test_fastboot_in_queued++;
	else
		test_fastboot_out_queued++;
	(void)request;
	return 0;
}

static const usb_ep_ops test_fastboot_ep_ops = {
	.enable = test_fastboot_enable,
	.disable = test_fastboot_disable,
	.alloc_request = test_fastboot_alloc,
	.free_request = test_fastboot_free,
	.queue = test_fastboot_queue,
};

static int test_fastboot_abort(void *private, uint64_t token)
{
	(void)private;
	(void)token;
	test_fastboot_aborts++;
	return 0;
}

static const fastboot_backend test_fastboot_backend = {
	.download_abort = test_fastboot_abort,
};

static int fastboot_driver_usb_selftest(void)
{
	usb_gadget gadget = { .speed = USB_SPEED_HIGH };
	usb_function function = {
		.gadget = &gadget,
		.endpoints = { &test_fastboot_out, &test_fastboot_in },
		.endpoint_count = 2,
	};
	fastboot_state *state;
	static const char reply[] = "INFO";
	int error = 0;
	test_fastboot_in = (usb_ep) {
		.ops = &test_fastboot_ep_ops, .address = 0x81, .enabled = true,
	};
	test_fastboot_out = (usb_ep) {
		.ops = &test_fastboot_ep_ops, .address = 0x01, .enabled = true,
	};
	test_fastboot_in_queued = test_fastboot_out_queued = 0;
	test_fastboot_aborts = 0;
	test_fastboot_queue_fail_out = 0;
	if (!(state = memalign(USB_DMA_ALIGN, sizeof(*state))))
		return -ENOMEM;
	memzero(state, sizeof(*state));
	state->function = &function;
	state->configured = true;
	spinlock_init(&state->reply_lock);
	state->in_request = usb_ep_alloc_request(&test_fastboot_in);
	state->out_request = usb_ep_alloc_request(&test_fastboot_out);
	if (!state->in_request || !state->out_request) {
		error = -ENOMEM;
		goto out;
	}
	state->in_request->context = state;
	state->out_request->context = state;
	fastboot_session_init(&state->session, &test_fastboot_backend, true,
			      fastboot_reply, state);
	for (unsigned i = 0; i < FASTBOOT_REPLY_QUEUE; i++) {
		if (fastboot_reply(state, reply, strlen(reply))) {
			log_info("fastboot usb selftest reply %u failed", i);
			error = -EIO;
			goto out;
		}
	}
	for (unsigned i = 0; i < FASTBOOT_REPLY_QUEUE; i++) {
		if (!test_fastboot_in_queued) {
			log_info("fastboot usb selftest missing reply %u", i);
			error = -EIO;
			goto out;
		}
		test_fastboot_in_queued = 0;
		state->in_request->queued = false;
		state->in_request->status = 0;
		fastboot_in_complete(&test_fastboot_in, state->in_request);
	}
	state->session.downloading = true;
	state->session.ready = false;
	state->in_pending = true;
	state->out_pending = false;
	state->out_request->queued = false;
	test_fastboot_in_queued = 0;
	test_fastboot_out_queued = 0;
	test_fastboot_aborts = 0;
	state->in_request->status = EIO;
	fastboot_in_complete(&test_fastboot_in, state->in_request);
	if (state->session.downloading || test_fastboot_aborts != 1) {
		log_info("fastboot usb selftest in-error stuck=%u aborts=%u",
			 state->session.downloading, test_fastboot_aborts);
		error = -EIO;
		goto out;
	}
	if (test_fastboot_in_queued) {
		test_fastboot_in_queued = 0;
		state->in_request->queued = false;
		state->in_request->status = 0;
		fastboot_in_complete(&test_fastboot_in, state->in_request);
	}
	if (!test_fastboot_out_queued) {
		log_info("fastboot usb selftest in-error did not requeue OUT "
			 "out_pending=%u in_pending=%u replies=%u configured=%u",
			 state->out_pending, state->in_pending,
			 state->reply_count, state->configured);
		error = -EIO;
		goto out;
	}
	state->out_pending = false;
	state->in_pending = false;
	state->reply_count = 0;
	test_fastboot_out_queued = 0;
	test_fastboot_queue_fail_out = 1;
	state->out_request->status = 0;
	state->out_request->actual = 0;
	state->out_request->queued = false;
	fastboot_out_complete(&test_fastboot_out, state->out_request);
	if (!state->configured || !state->out_pending ||
	    !test_fastboot_out_queued) {
		log_info("fastboot usb selftest OUT rearm recovery failed");
		error = -EIO;
		goto out;
	}
	test_fastboot_queue_fail_out = 0;
	state->session.downloading = true;
	test_fastboot_aborts = 0;
	state->out_request->status = EIO;
	fastboot_out_complete(&test_fastboot_out, state->out_request);
	if (state->session.downloading || test_fastboot_aborts != 1) {
		log_info("fastboot usb selftest abort stuck=%u aborts=%u",
			 state->session.downloading, test_fastboot_aborts);
		error = -EIO;
	}
out:
	free(state->in_request);
	free(state->out_request);
	free(state);
	return error;
}

typedef struct fastboot_gadget_backend_state {
	uint64_t size, received;
	bool flashed, erased, fail_end, saw_ready;
} fastboot_gadget_backend_state;

static fastboot_gadget_backend_state gadget_backend_state;
static fastboot_state *gadget_state;

static int gadget_backend_getvar(void *private, const char *name,
				 char *value, size_t capacity)
{
	(void)private;
	if (!strcmp(name, "product") && capacity >= 5) {
		strcpy(value, "aux");
		return 0;
	}
	if (!strcmp(name, "version") && capacity >= 4) {
		strcpy(value, "0.4");
		return 0;
	}
	return ENOENT;
}

static int gadget_backend_download_begin(void *private, uint64_t size,
					 uint64_t token)
{
	(void)private;
	(void)token;
	gadget_backend_state.size = size;
	gadget_backend_state.received = 0;
	return 0;
}

static int gadget_backend_download_data(void *private, const void *data,
					size_t length, uint64_t token)
{
	(void)private;
	(void)data;
	(void)token;
	gadget_backend_state.received += length;
	return 0;
}

static int gadget_backend_download_end(void *private, uint64_t token,
				       uint64_t size)
{
	(void)private;
	(void)token;
	(void)size;
	gadget_backend_state.saw_ready = gadget_state &&
		gadget_state->session.ready;
	if (gadget_backend_state.fail_end)
		return EBADMSG;
	return gadget_backend_state.received == gadget_backend_state.size ?
		0 : EINVAL;
}

static int gadget_backend_download_abort(void *private, uint64_t token)
{
	(void)private;
	(void)token;
	test_fastboot_aborts++;
	gadget_backend_state.received = 0;
	return 0;
}

static int gadget_backend_flash(void *private, const char *name, uint64_t token,
				uint64_t size)
{
	(void)private;
	(void)name;
	(void)token;
	(void)size;
	gadget_backend_state.flashed = true;
	return 0;
}

static int gadget_backend_erase(void *private, const char *name)
{
	(void)private;
	(void)name;
	gadget_backend_state.erased = true;
	return 0;
}

static const fastboot_backend gadget_backend = {
	.getvar = gadget_backend_getvar,
	.download_begin = gadget_backend_download_begin,
	.download_data = gadget_backend_download_data,
	.download_end = gadget_backend_download_end,
	.download_abort = gadget_backend_download_abort,
	.flash = gadget_backend_flash,
	.erase = gadget_backend_erase,
};

static int gadget_host_out(const void *data, size_t length)
{
	if (!gadget_state || !gadget_state->configured ||
	    gadget_state->in_pending || gadget_state->reply_count)
		return -EBUSY;
	gadget_state->out_request->status = 0;
	gadget_state->out_request->actual = length;
	gadget_state->out_request->queued = false;
	memcpy(gadget_state->out_buffer, data, length);
	fastboot_out_complete(&test_fastboot_out, gadget_state->out_request);
	flush_work(&gadget_state->work);
	return 0;
}

static int gadget_host_reply(char *value, size_t capacity)
{
	size_t length;
	if (!gadget_state || !test_fastboot_in_queued)
		return -EAGAIN;
	length = gadget_state->in_request->length;
	if (length >= capacity)
		return -E2BIG;
	memcpy(value, gadget_state->in_request->buf, length);
	value[length] = 0;
	test_fastboot_in_queued = 0;
	gadget_state->in_request->queued = false;
	gadget_state->in_request->status = 0;
	fastboot_in_complete(&test_fastboot_in, gadget_state->in_request);
	return 0;
}

static int gadget_host_command(const char *command, char *value, size_t length)
{
	int error = gadget_host_out(command, strlen(command));
	if (error)
		return error;
	return gadget_host_reply(value, length);
}

static const char *gadget_allowlist[] = { "system" };

static int fastboot_driver_gadget_selftest(void)
{
	usb_gadget gadget = { .speed = USB_SPEED_HIGH };
	usb_function function = {
		.driver = &fastboot_driver,
		.gadget = &gadget,
		.endpoints = { &test_fastboot_out, &test_fastboot_in },
		.endpoint_count = 2,
	};
	char value[FASTBOOT_REPLY_MAX];
	uint8_t data[16];
	int error = -EIO;
	memzero(&gadget_backend_state, sizeof(gadget_backend_state));
	test_fastboot_in = (usb_ep) {
		.ops = &test_fastboot_ep_ops, .address = 0x81,
		.maxpacket_limit = 1024,
		.caps = { .type_bulk = true, .dir_in = true },
	};
	test_fastboot_out = (usb_ep) {
		.ops = &test_fastboot_ep_ops, .address = 0x01,
		.maxpacket_limit = 1024,
		.caps = { .type_bulk = true, .dir_out = true },
	};
	test_fastboot_in_queued = test_fastboot_out_queued = 0;
	test_fastboot_allow_bind = true;
	error = fastboot_driver.bind(&function);
	test_fastboot_allow_bind = false;
	if (error) {
		log_info("fastboot gadget selftest bind failed");
		return -EIO;
	}
	gadget_state = function.private;
	if (!gadget_state || fastboot_driver.set_configuration(&function, 1)) {
		log_info("fastboot gadget selftest configure failed");
		goto unbind;
	}
	gadget_state->session.backend = &gadget_backend;
	fastboot_session_authorize(&gadget_state->session, gadget_allowlist, 1);
	if (gadget_host_command("getvar:product", value, sizeof(value)) ||
	    strcmp(value, "OKAYaux")) {
		log_info("fastboot gadget selftest getvar=%s", value);
		goto unbind;
	}
	if (gadget_host_command("download:00000010", value, sizeof(value)) ||
	    strncmp(value, "DATA", 4)) {
		log_info("fastboot gadget selftest download=%s", value);
		goto unbind;
	}
	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (uint8_t)i;
	if (gadget_host_out(data, sizeof(data)) ||
	    gadget_host_reply(value, sizeof(value)) || strcmp(value, "OKAY")) {
		log_info("fastboot gadget selftest data=%s", value);
		goto unbind;
	}
	if (gadget_host_command("flash:system", value, sizeof(value)) ||
	    strcmp(value, "OKAY") || !gadget_backend_state.flashed) {
		log_info("fastboot gadget selftest flash=%s", value);
		goto unbind;
	}
	if (gadget_host_command("erase:system", value, sizeof(value)) ||
	    strcmp(value, "OKAY") || !gadget_backend_state.erased) {
		log_info("fastboot gadget selftest erase=%s", value);
		goto unbind;
	}
	test_fastboot_out_queued = 0;
	gadget_state->out_pending = false;
	gadget_state->out_request->queued = false;
	gadget_state->in_request->queued = false;
	if (fastboot_driver.set_configuration(&function, 0) ||
	    fastboot_driver.set_configuration(&function, 1)) {
		log_info("fastboot gadget selftest reconnect failed");
		goto unbind;
	}
	gadget_state->session.backend = &gadget_backend;
	fastboot_session_authorize(&gadget_state->session, gadget_allowlist, 1);
	if (gadget_state->session.ready || gadget_state->session.downloading ||
	    !test_fastboot_out_queued) {
		log_info("fastboot gadget selftest reconnect left stale state");
		goto unbind;
	}
	if (gadget_host_command("getvar:product", value, sizeof(value)) ||
	    strcmp(value, "OKAYaux")) {
		log_info("fastboot gadget selftest reconnect getvar=%s", value);
		goto unbind;
	}
	gadget_state->session.downloading = true;
	gadget_state->session.expected = 1536;
	gadget_state->session.received = 1024;
	gadget_state->out_pending = false;
	gadget_state->in_pending = false;
	gadget_state->reply_count = 0;
	if (fastboot_queue_out(gadget_state) ||
	    gadget_state->out_request->length != 512) {
		log_info("fastboot gadget selftest tail request length=%zu",
			 gadget_state->out_request->length);
		goto unbind;
	}
	gadget_state->out_pending = false;
	gadget_state->session.downloading = false;
	test_fastboot_queue_fail = 1;
	test_fastboot_in_queued = test_fastboot_out_queued = 0;
	if (!fastboot_reply(gadget_state, "OKAY", 4) ||
	    gadget_state->reply_count || gadget_state->in_pending ||
	    !test_fastboot_out_queued) {
		log_info("fastboot gadget selftest queue error did not reset");
		goto unbind;
	}
	test_fastboot_queue_fail = 0;
	if (gadget_host_command("getvar:product", value, sizeof(value)) ||
	    strcmp(value, "OKAYaux")) {
		log_info("fastboot gadget selftest queue recovery=%s", value);
		goto unbind;
	}
	test_fastboot_aborts = 0;
	test_fastboot_out_queued = 0;
	gadget_state->out_pending = false;
	gadget_state->out_request->queued = false;
	gadget_state->session.downloading = true;
	gadget_state->in_request->status = EIO;
	test_fastboot_in_queued = 0;
	fastboot_in_complete(&test_fastboot_in, gadget_state->in_request);
	if (gadget_state->session.downloading || test_fastboot_aborts != 1 ||
	    !test_fastboot_out_queued) {
		log_info("fastboot gadget selftest in-error did not reset");
		goto unbind;
	}
	fastboot_session_authorize(&gadget_state->session, gadget_allowlist, 1);
	gadget_backend_state.fail_end = true;
	gadget_backend_state.saw_ready = false;
	if (gadget_host_command("download:00000004", value, sizeof(value)) ||
	    strncmp(value, "DATA", 4)) {
		log_info("fastboot gadget selftest fail-end begin=%s", value);
		goto unbind;
	}
	if (gadget_host_out((const uint8_t[]){ 1, 2, 3, 4 }, 4) ||
	    gadget_host_reply(value, sizeof(value)) ||
	    strncmp(value, "FAIL", 4)) {
		log_info("fastboot gadget selftest fail-end reply=%s", value);
		goto unbind;
	}
	if (gadget_state->session.ready || gadget_backend_state.saw_ready) {
		log_info("fastboot gadget selftest fail-end exposed ready");
		goto unbind;
	}
	if (gadget_host_command("flash:system", value, sizeof(value)) ||
	    !strncmp(value, "OKAY", 4)) {
		log_info("fastboot gadget selftest fail-end flash=%s", value);
		goto unbind;
	}
	gadget_backend_state.fail_end = false;
	error = 0;
unbind:
	fastboot_driver.unbind(&function);
	gadget_state = NULL;
	return error;
}

int fastboot_driver_selftest(void)
{
	char value[16];
	fastboot_bridge_test_set_backend(NULL);
	if (fastboot_dispatch_getvar(NULL, "product", value, sizeof(value)) ||
	    strcmp(value, "aux"))
		return -EIO;
	if (fastboot_dispatch_flash(NULL, "system", 1, 1) != ENOTCONN)
		return -EIO;
	if (fastboot_driver_usb_selftest())
		return -EIO;
	if (fastboot_driver_gadget_selftest())
		return -EIO;
	return 0;
}
#endif
