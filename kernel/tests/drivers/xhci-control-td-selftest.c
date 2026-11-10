// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "xhci-control-td-test"
#include "../../drivers/usb/host/xhci-transfer/xhci-transfer.h"
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

struct control_case {
	dma_addr_t dma;
	size_t length;
	unsigned int packet, start, cycle, version;
	bool in;
};

#define CONTROL_RING_COUNT (XHCI_TRBS_PER_RING - 1U)

static const struct control_case cases[] = {
	{ 0x100000, 8, 8, 0, 1, 0x100, true },
	{ 0x100000, 18, 8, 0, 1, 0x100, true },
	{ 0x100000, 18, 8, 0, 1, 0x100, false },
	{ 0, 0, 8, 0, 1, 0x100, true },
	{ 0, 0, 8, 0, 1, 0x100, false },
	{ 0x10fffd, 18, 8, 0, 1, 0x100, true },
	{ 0x10fff0, 32, 8, 0, 1, 0x100, false },
	{ 0x10fffd, 0x20010, 64, 0, 1, 0x100, true },
	{ 0x100000, 18, 8, CONTROL_RING_COUNT - 1U, 1, 0x100, true },
	{ 0x10fffd, 18, 8, CONTROL_RING_COUNT - 2U, 1, 0x100, true },
	{ 0x100000, 18, 8, CONTROL_RING_COUNT - 2U, 1, 0x100, false },
	{ 0x10fffd, 18, 8, CONTROL_RING_COUNT - 2U, 0, 0x100, true },
	{ 0x100000, 8, 8, CONTROL_RING_COUNT, 1, 0x100, true },
	{ 0x100000, 2048, 64, 0, 1, 0x95, true },
	{ 0x10fffd, 4096, 64, CONTROL_RING_COUNT - 2U, 0, 0x96, false },
	{ 0x10fffd, 2048, 512, 0, 1, 0x110, true },
};

static void control_case(xhci_controller *xhci, xhci_device *xdev,
			 const struct control_case *test, xhci_trb *saved)
{
	xhci_ring *ring = &xdev->endpoints[1].ring;
	struct xhci_control_td td;
	usb_ctrlrequest request = { 0 };
	uint8_t *bytes = (void *)&request;
	unsigned int start = test->start % ring->count;
	unsigned int cycle = test->cycle ^ (test->start == ring->count);
	unsigned int index = start, data_trbs = 0;
	size_t offset = 0;
	xhci_trb *trb;
	uint64_t setup;
	int error;

	xhci_reinitialize_ring(xhci, ring);
	ring->enqueue = test->start;
	ring->cycle = test->cycle;
	xhci->version = test->version;
	xdev->endpoints[1].max_packet = test->packet;
	bytes[0] = test->in ? USB_DIR_IN : USB_DIR_OUT;
	bytes[1] = USB_REQ_GET_DESCRIPTOR;
	bytes[3] = USB_DT_DEVICE;
	bytes[6] = (uint8_t)test->length;
	bytes[7] = (uint8_t)(test->length >> 8);
	memcpy(&setup, &request, sizeof(setup));
	error = xhci_build_control_td(xhci, xdev, &request, test->dma, test->length, &td);
	if (!check(!error, "queue control stages into the actual DMA ring"))
		return;
	check(td.setup == ring->dma + start * sizeof(*trb), "setup address follows producer wrap");
	trb = &ring->trbs[index];
	check(trb->parameter_lo == (uint32_t)setup && trb->parameter_hi == (uint32_t)(setup >> 32),
	      "setup keeps all eight immediate request bytes");
	check(trb->status == 8 && trb->control == (XHCI_TRB_TYPE(XHCI_TRB_SETUP) |
	      XHCI_TRB_IDT | ((!cycle) ? XHCI_TRB_CYCLE : 0) |
	      ((test->version >= 0x100 && test->length ? test->in ? 3U : 2U : 0) << 16)),
	      "setup is a staged standalone TD with versioned TRT and zero reserved bits");
	while (offset < test->length) {
		size_t chunk = MIN(test->length - offset,
				   0x10000U - (size_t)((test->dma + offset) & 0xffffU));
		size_t hint;
		bool more = chunk < test->length - offset;
		uint32_t control = XHCI_TRB_TYPE(data_trbs ? XHCI_TRB_NORMAL : XHCI_TRB_DATA);
		dma_addr_t address;

		if (++index == ring->count)
			index = 0, cycle ^= 1U;
		trb = &ring->trbs[index];
		address = (dma_addr_t)trb->parameter_lo | ((dma_addr_t)trb->parameter_hi << 32);
		if (test->version < 0x100)
			hint = (test->length - offset) >> 10;
		else if (more)
			hint = (test->length - 1U) / test->packet + 1U -
				(offset + chunk) / test->packet;
		else
			hint = 0;
		if (cycle)
			control |= XHCI_TRB_CYCLE;
		if (more)
			control |= XHCI_TRB_CHAIN;
		if (test->in)
			control |= XHCI_TRB_ISP | (data_trbs ? 0 : XHCI_TRB_DIR_IN);
		check(address == test->dma + offset && trb->status ==
		      ((uint32_t)chunk | ((uint32_t)MIN(hint, 31U) << 17)),
		      "data fragments respect 64K boundaries and versioned TD Size");
		check(trb->control == control,
		      "only the first payload TRB is DATA and only payload continuations chain");
		if (!data_trbs)
			check(td.first_data == ring->dma + index * sizeof(*trb),
			      "first data address identifies the DATA stage");
		if (test->dma == 0x10fffd && test->length == 18 && !data_trbs &&
		    test->version >= 0x100)
			check(((trb->status >> 17) & 31U) == 3,
			      "a three-byte first fragment does not consume a complete USB packet");
		offset += chunk;
		data_trbs++;
	}
	if (++index == ring->count)
		index = 0, cycle ^= 1U;
	trb = &ring->trbs[index];
	check(td.status == ring->dma + index * sizeof(*trb) && !trb->parameter_lo &&
	      !trb->parameter_hi && !trb->status && trb->control ==
	      (XHCI_TRB_TYPE(XHCI_TRB_STATUS) | XHCI_TRB_IOC |
	       ((!test->length || !test->in) ? XHCI_TRB_DIR_IN : 0) |
	       (cycle ? XHCI_TRB_CYCLE : 0)), "status is a separate TD with the reverse direction");
	check(test->length || !td.first_data, "no-data requests have no payload address");
	if (ring->cycle != test->cycle)
		check((ring->trbs[ring->count].control & XHCI_TRB_CHAIN) ==
		      (ring->trbs[ring->count - 1U].control & XHCI_TRB_CHAIN),
		      "the link inherits only the preceding TD's chain state");
	memcpy(saved, ring->trbs, PAGE_SIZE);
	saved[start].control ^= XHCI_TRB_CYCLE;
	check(!xhci_ring_publish(xhci, ring, td.setup) && !memcmp(saved, ring->trbs, PAGE_SIZE),
	      "publishing changes only the setup ownership cycle after all stages exist");
}

static int selftest(void)
{
	xhci_controller *xhci = zalloc(sizeof(*xhci));
	xhci_device *xdev = zalloc(sizeof(*xdev));
	xhci_trb *saved = zalloc(PAGE_SIZE);
	xhci_ring *ring = xdev ? &xdev->endpoints[1].ring : NULL;
	struct xhci_control_td td;
	usb_ctrlrequest request = { 0 };
	dma_addr_t second;

	passed = 0;
	failed = 0;
	if (!check(xhci && xdev && saved, "allocate isolated controller, device and ring snapshot"))
		goto done;
	xhci->hcc_params = BIT(0);
	if (!check(!xhci_ring_alloc(xhci, ring, true), "allocate an actual coherent DMA ring"))
		goto done;
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++)
		control_case(xhci, xdev, &cases[i], saved);
	xhci_reinitialize_ring(xhci, ring);
	ring->enqueue = ring->count - 1U;
	ring->cycle = 1;
	check(xhci_ring_enqueue_staged(xhci, ring, 0, 0,
				      XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC,
				      &td.setup) != NULL &&
	      xhci_ring_trb_is_staged(ring, td.setup, 1),
	      "a tail TRB starts in the opposite producer cycle");
	check(xhci_ring_enqueue(xhci, ring, 0, 0,
				XHCI_TRB_TYPE(XHCI_TRB_NORMAL), &second) != NULL &&
	      ring->enqueue == 1 && ring->cycle == 0 &&
	      xhci_ring_trb_is_staged(ring, td.setup, 1) &&
	      !xhci_ring_trb_is_staged(ring, second, ring->cycle),
	      "the second TRB crosses the Link TRB and advances the producer cycle");
	check((ring->trbs[ring->count].control &
	       (XHCI_TRB_TOGGLE | XHCI_TRB_CYCLE)) ==
	      (XHCI_TRB_TOGGLE | XHCI_TRB_CYCLE),
	      "the crossed Link TRB carries the producer cycle and toggle");
	check(!xhci_ring_publish(xhci, ring, td.setup) &&
	      !xhci_ring_trb_is_staged(ring, td.setup, 1) &&
	      !xhci_ring_trb_is_staged(ring, second, ring->cycle),
	      "publishing a cross-Link TD hands every staged and wrapped TRB to the HC");
	xhci_reinitialize_ring(xhci, ring);
	ring->enqueue = ring->count - 1U;
	ring->cycle = 1;
	check(xhci_ring_enqueue_staged(xhci, ring, 0, 0,
				      XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC,
				      &td.setup) != NULL &&
	      xhci_ring_enqueue(xhci, ring, 0, 0,
				XHCI_TRB_TYPE(XHCI_TRB_NORMAL), NULL) != NULL &&
	      ring->enqueue == 1 && ring->cycle == 0 &&
	      xhci_ring_trb_is_staged(ring, td.setup, 1),
	      "the first TRB remains staged after the producer crosses the Link");
	xhci_ring_rollback(xhci, ring, ring->count - 1U, 1, td.setup, 2);
	check(ring->enqueue == ring->count - 1U && ring->cycle == 1 &&
	      xhci_ring_trb_is_staged(ring, td.setup, 1),
	      "rollback rewinds the producer and keeps the first TRB software-owned");
	check(!(ring->trbs[ring->count].control & XHCI_TRB_CYCLE) &&
	      (ring->trbs[0].control & XHCI_TRB_CYCLE),
	      "rollback also hides the wrapped tail and Link TRB from the HC");
	check(xhci_ring_enqueue_staged(xhci, ring, 0, 0,
				      XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC,
				      &td.first_data) != NULL &&
	      td.first_data == td.setup &&
	      xhci_ring_trb_is_staged(ring, td.first_data, 1) &&
	      !xhci_ring_publish(xhci, ring, td.first_data) &&
	      !xhci_ring_trb_is_staged(ring, td.first_data, 1),
	      "the next transfer reuses the rolled-back slot before publish");
	xhci_reinitialize_ring(xhci, ring);
	ring->enqueue = ring->count;
	ring->cycle = 1;
	check(xhci_ring_enqueue_staged(xhci, ring, 0, 0,
				      XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC,
				      &td.setup) != NULL &&
	      ring->enqueue == 1 && ring->cycle == 0 &&
	      xhci_ring_trb_is_staged(ring, td.setup, 0),
	      "a first TRB after the Link uses the post-wrap producer cycle");
	check(!xhci_ring_publish(xhci, ring, td.setup) &&
	      !xhci_ring_trb_is_staged(ring, td.setup, 0),
	      "publishing a post-Link first TRB clears its staged state");
	xhci_reinitialize_ring(xhci, ring);
	memcpy(saved, ring->trbs, PAGE_SIZE);
	ring->count = 3;
	memset(&td, 0xa5, sizeof(td));
	check(xhci_build_control_td(xhci, xdev, &request, 0x100000, 18, &td) == EMSGSIZE &&
	      !td.setup && !td.first_data && !td.status && !memcmp(saved, ring->trbs, PAGE_SIZE),
	      "the original strict capacity rejection leaves initialized outputs and ring untouched");
	check(xhci_build_control_td(xhci, NULL, &request, 0, 0, &td) == EINVAL &&
	      !td.setup && !td.first_data && !td.status,
	      "invalid devices leave empty output addresses");
done:
	if (xhci && ring)
		xhci_ring_free(xhci, ring);
	free(saved);
	free(xdev);
	free(xhci);
	log_info("xHCI control TD self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(xhci_control_td, "xhci-control-td",
			 "Control TD stages, packet hints and staged publication",
			 selftest, SELFTEST_DEFAULT);
