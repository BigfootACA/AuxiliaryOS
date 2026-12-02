// SPDX-License-Identifier: LGPL-3.0-or-later
#include <string.h>
#include <kernel/core/initdata.h>
#include <kernel/task/task-api.h>
#include "../../../drivers/usb/gadget/adb/adb.h"
#include "usb-selftest-private.h"
#include <kernel/core/log.h>

struct adb_halt_ep {
	usb_ep ep;
	usb_request *pending;
};

struct adb_halt_test {
	usb_gadget gadget;
	usb_function function;
	struct adb_halt_ep out, in;
	unsigned int warnings;
};

static int adb_halt_enable(usb_ep *ep, const usb_endpoint_descriptor *desc,
			   const usb_ss_endpoint_comp_descriptor *comp)
{
	(void)ep;
	(void)desc;
	(void)comp;
	return 0;
}

static int adb_halt_disable(usb_ep *ep)
{
	struct adb_halt_ep *endpoint = container_of(ep, struct adb_halt_ep, ep);
	usb_request *request = __atomic_exchange_n(&endpoint->pending, NULL, __ATOMIC_ACQ_REL);

	if (request)
		usb_gadget_giveback_request(ep, request, ESHUTDOWN, 0);
	return 0;
}

static int adb_halt_queue(usb_ep *ep, usb_request *request)
{
	struct adb_halt_ep *endpoint = container_of(ep, struct adb_halt_ep, ep);
	usb_request *empty = NULL;

	return __atomic_compare_exchange_n(&endpoint->pending, &empty, request,
					   false, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ?
	       0 : EBUSY;
}

static const usb_ep_ops adb_halt_ops = {
	.enable = adb_halt_enable,
	.disable = adb_halt_disable,
	.queue = adb_halt_queue,
};

static usb_request *adb_halt_wait(struct adb_halt_ep *endpoint)
{
	for (unsigned int i = 0; i < 1000; i++) {
		usb_request *request = __atomic_load_n(&endpoint->pending, __ATOMIC_ACQUIRE);

		if (request)
			return request;
		task_msleep(1);
	}
	return NULL;
}

/* Completes the armed OUT request as the controller does, with status and no data. */
static bool adb_halt_fail_out(struct adb_halt_test *test, int status)
{
	if (!adb_halt_wait(&test->out))
		return false;
	usb_request *request = __atomic_exchange_n(&test->out.pending, NULL, __ATOMIC_ACQ_REL);

	usb_gadget_giveback_request(&test->out.ep, request, status, 0);
	return adb_halt_wait(&test->out) != NULL;
}

static bool adb_halt_transfer(struct adb_halt_ep *endpoint, void *data, size_t length)
{
	if (!adb_halt_wait(endpoint))
		return false;
	usb_request *request = __atomic_exchange_n(&endpoint->pending, NULL, __ATOMIC_ACQ_REL);
	bool in = endpoint->ep.address & USB_DIR_IN;
	bool ok = length <= request->length;

	if (ok && in)
		memcpy(data, request->buf, length);
	else if (ok)
		memcpy(request->buf, data, length);
	usb_gadget_giveback_request(&endpoint->ep, request, ok ? 0 : EIO,
				    ok ? (in ? request->length : length) : 0);
	return ok;
}

static bool adb_halt_capture(log_level level, const char *str, size_t length, void *data)
{
	struct adb_halt_test *test = data;

	(void)length;
	if (level == LOG_WARNING &&
	    (strstr(str, "ADB receive failed") || strstr(str, "ADB connection reset")))
		test->warnings++;
	return true;
}

/* A host clearing the OUT halt resets the connection quietly; CNXN then resumes it. */
void test_usb_adb_halt(void)
{
	struct adb_halt_test test = {
		.gadget = { .speed = USB_SPEED_HIGH },
		.out.ep = { .ops = &adb_halt_ops, .address = 1,
			    .caps = { .type_bulk = true, .dir_out = true } },
		.in.ep = { .ops = &adb_halt_ops, .address = USB_DIR_IN | 1,
			   .caps = { .type_bulk = true, .dir_in = true } },
	};
	const usb_function_driver *driver = NULL;
	log_backend *backend = NULL;
	adb_state *state;
	adb_message cnxn = {
		.command = usb_cpu_to_le32(ADB_COMMAND_CNXN),
		.arg0 = usb_cpu_to_le32(ADB_PROTOCOL_VERSION),
		.arg1 = usb_cpu_to_le32(ADB_MAX_PAYLOAD),
		.magic = usb_cpu_to_le32(ADB_COMMAND_CNXN ^ UINT32_MAX),
	}, reply;
	int r;

	FOREACH_INITDATA(INITDATA_USB_FUNCTION, item) {
		const usb_function_driver *candidate = item.data->value;

		if (!strcmp(candidate->name, "adb"))
			driver = candidate;
	}
	check(driver, "find the registered ADB gadget function for the halt test");
	if (!driver)
		return;
	test.function = (usb_function){
		.gadget = &test.gadget, .driver = driver, .endpoint_count = 2,
		.endpoints = { &test.out.ep, &test.in.ep },
	};
	r = driver->bind(&test.function);
	check(!r, "bind the ADB gadget for the halt test");
	if (r)
		return;
	state = test.function.private;
	state->no_auth = true;
	r = driver->set_configuration(&test.function, 1);
	check(!r, "configure the ADB halt test endpoints");
	if (r)
		goto unbind;
	backend = log_register_flush_cb_no_replay("usb-adb-halt-test", LOG_INFO,
						  adb_halt_capture, &test);
	check(backend != NULL, "capture ADB receive warnings");
	check(adb_halt_fail_out(&test, EPIPE),
	      "the OUT request is armed again after the host clears its halt");
	check(state->resync && !state->rx_received,
	      "a cleared OUT halt resets the protocol and waits for CNXN");
	check(!test.warnings, "a cleared OUT halt is not reported as a receive failure");
	check(adb_halt_transfer(&test.out, &cnxn, sizeof(cnxn)) &&
	      adb_halt_transfer(&test.in, &reply, sizeof(reply)) &&
	      usb_get_le32(&reply.command) == ADB_COMMAND_CNXN && !state->resync,
	      "CNXN after a cleared halt reconnects the host");
	check(adb_halt_fail_out(&test, EIO) && test.warnings,
	      "any other OUT failure is still reported as a warning");
	if (backend)
		(void)log_unregister_flush_cb(backend);
	(void)driver->set_configuration(&test.function, 0);
unbind:
	driver->unbind(&test.function);
}
