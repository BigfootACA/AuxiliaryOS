// SPDX-License-Identifier: LGPL-3.0-or-later
/* Delayed IRQ capture uses RAM registers and the real event worker. */
#define TAG "dwc3-events-test"
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>

struct event_fixture {
	dwc3_gadget gadget;
	struct device dev;
	uint32_t registers[(DWC3_DCFG1 + 4) / 4];
	uint32_t buffer[DWC3_EVENT_BUFFER_SIZE / 4];
	uint32_t cache[DWC3_EVENT_BUFFER_SIZE / 4];
};

static struct event_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static bool wait_for_position(dwc3_gadget *g, unsigned int position)
{
	uint64_t deadline = timer_read_milliseconds() + 1000;

	do {
		if (!__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&g->event_pos, __ATOMIC_ACQUIRE) == position &&
		    !(dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK))
			return true;
		task_msleep(1);
	} while (timer_read_milliseconds() < deadline);
	return false;
}

static int dwc3_events_selftest(void)
{
	struct event_fixture *fixture;
	dwc3_gadget *g;
	int r;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	g = &fixture->gadget;
	g->dev = &fixture->dev;
	g->base = (uint8_t *)fixture->registers;
	g->length = sizeof(fixture->registers);
	g->event_buffer = (uint8_t *)fixture->buffer;
	g->event_cache = (uint8_t *)fixture->cache;
	g->event_trace_count = 24;
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	g->event_ready = (completion)completion_initiator("dwc3-event-test");
	fixture->buffer[0] = fixture->buffer[1] = 1;
	r = dwc3_start_event_worker(g);
	check(!r, "start the native DWC3 event worker");
	if (r)
		goto out;
	/* RAM retains the count write, emulating events awaiting a later IRQ. */
	dwc3_writel(g, DWC3_GEVNTCOUNT(0), 4);
	check(dwc3_irq_handler(0, g), "capture the first event with the native IRQ callback");
	check(wait_for_position(g, 4),
	      "finish the captured batch and wait with a new hardware count still pending");
	check(dwc3_irq_handler(0, g), "deliver the delayed second event capture");
	check(wait_for_position(g, 8), "consume the second cache only after IRQ publication");
	r = dwc3_stop_event_worker(g);
	check(!r && !g->event_worker, "stop and join the waiting native worker");
	check(g->event_pos == 8 && !g->event_count && !g->event_pending,
	      "two captured events retire once without an uncaptured cache pass");
out:
	if (g->event_worker) {
		int cleanup = dwc3_stop_event_worker(g);

		if (cleanup) {
			retained = fixture;
			return cleanup;
		}
	}
	free(fixture);
	log_info("DWC3 event worker self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(dwc3_events, "dwc3-events", "DWC3 event worker handoff",
			 dwc3_events_selftest, SELFTEST_DEFAULT);
