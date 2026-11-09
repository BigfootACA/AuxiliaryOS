// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "xhci-transfer-test"
#include "../../drivers/usb/host/xhci-transfer/xhci-transfer.h"
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

struct transfer_case {
	const char *name;
	unsigned int first, pointer;
	uint32_t status, control;
	size_t requested;
	int error;
	size_t actual;
	bool completed, running;
};

static const struct transfer_case cases[] = {
	{ "status stall with undefined residual", 0x40, 0x50,
	  0x0601fff0, 0x02018001, 18, EPIPE, 0, true, true },
	{ "no-data status stall", 0x50, 0x50,
	  0x0601fff0, 0x02018001, 0, EPIPE, 0, true, true },
	{ "status stall with zero residual", 0x40, 0x50,
	  0x06000000, 0x02018001, 18, EPIPE, 0, true, true },
	{ "event data cannot identify a status TRB", 0x40, 0x50,
	  0x0601fff0, 0x02018005, 18, EPROTO, 0, false, false },
	{ "unaligned status pointer", 0x40, 0x53,
	  0x0601fff0, 0x02018001, 18, EPROTO, 0, false, false },
	{ "stall outside the submitted TD", 0x40, 0x30,
	  0x0601fff0, 0x02018001, 18, EPROTO, 0, false, false },
	{ "data stage retains residual validation", 0x40, 0x40,
	  0x0601fff0, 0x02018001, 18, EPROTO, 0, false, false },
	{ "data stall with a valid residual", 0x40, 0x40,
	  0x06000012, 0x02018001, 18, EPIPE, 0, true, true },
	{ "success retains status residual validation", 0x40, 0x50,
	  0x0101fff0, 0x02018001, 18, EPROTO, 0, false, false },
	{ "successful control transfer", 0x40, 0x50,
	  0x01000000, 0x02018001, 18, 0, 18, true, true },
	{ "short control data event in its TD", 0x40, 0x40,
	  0x0d00000e, 0x02018001, 18, 0, 4, true, true },
};

static void transfer_case(xhci_controller *xhci, xhci_device *xdev,
			  const struct transfer_case *test)
{
	xhci_ring *ring = &xdev->endpoints[1].ring;
	xhci_trb event = {
		.parameter_lo = (uint32_t)(ring->dma + test->pointer),
		.parameter_hi = (uint32_t)(ring->dma >> 32),
		.status = test->status,
		.control = test->control,
	};
	size_t actual = 0;
	bool completed = false;
	int error;

	memzero(ring->trbs, PAGE_SIZE);
	ring->trbs[4] = (xhci_trb){ 0xa77bc000, 0, 0x12, 0x10c15 };
	ring->trbs[5] = (xhci_trb){ 0, 0, 0, 0x1021 };
	xhci->running = true;
	xhci->pending_events = &event;
	xhci->pending_event_count = 1;
	error = xhci_wait_td(xhci, xdev, ring, 1, ring->dma + test->first,
			     ring->dma + 0x50, ring->dma + 0x50, test->requested,
			     &actual, &completed, NULL, USB_DEFAULT_TIMEOUT_MS);
	check(error == test->error, test->name);
	check(actual == test->actual && completed == test->completed,
	      "TD length and completion ownership match the completion code");
	check(xhci->running == test->running,
	      "a device stall preserves the controller and malformed TDs stop it");
	check(!xhci->pending_event_count,
	      "the real matching pending event completed without register access");
	xhci->pending_events = NULL;
}

static int selftest(void)
{
	xhci_controller *xhci = zalloc(sizeof(*xhci));
	xhci_device *xdev = zalloc(sizeof(*xdev));
	xhci_ring *ring = xdev ? &xdev->endpoints[1].ring : NULL;

	passed = 0;
	failed = 0;
	if (!check(xhci && xdev, "allocate isolated controller and device state"))
		goto done;
	ring->trbs = zalloc(PAGE_SIZE);
	if (!check(ring->trbs, "allocate a software-only transfer ring"))
		goto done;
	ring->dma = 0xa77ba000;
	ring->count = XHCI_TRBS_PER_RING - 1U;
	ring->enqueue = 6;
	ring->cycle = 1;
	xdev->slot_id = 2;
	mutex_init(&xhci->event_lock, "xhci-transfer-events");
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++)
		transfer_case(xhci, xdev, &cases[i]);
done:
	if (ring)
		free(ring->trbs);
	free(xdev);
	free(xhci);
	log_info("xHCI transfer self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(xhci_transfer, "xhci-transfer",
			 "Transfer completion validation and stall isolation",
			 selftest, SELFTEST_DEFAULT);
