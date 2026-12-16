// SPDX-License-Identifier: LGPL-3.0-or-later
/* Deactivating a running DWC3 gadget ends its transfers before the controller halts. */
#define TAG "dwc3-deactivate-test"
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/tests/selftest.h>

#define DEACTIVATE_EPS    4U
#define DEACTIVATE_WINDOW 0x10000U

struct deactivate_fixture {
	dwc3_gadget gadget;
	struct device dev;
	uint8_t *registers;
	/* transfers the controller still runs; DEVCTRLHLT waits for none */
	unsigned int live;
	unsigned int events, end_transfer[DEACTIVATE_EPS], run_stop_cleared;
};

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

static void deactivate_write(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	struct deactivate_fixture *f = container_of(g, struct deactivate_fixture, gadget);

	if (offset >= DWC3_DEPCMD(0) && offset < DWC3_DEPCMD(g->num_eps) && !((offset - DWC3_DEPCMD(0)) % 16U)) {
		unsigned int ep = (offset - DWC3_DEPCMD(0)) / 16U;

		if ((value & 0xfU) == DWC3_DEPCMD_ENDTRANSFER && (f->live & BIT(ep))) {
			f->live &= ~BIT(ep);
			f->end_transfer[ep] = ++f->events;
		}
		value &= ~(DWC3_DEPCMD_CMDACT | (0xfU << 12));
	}
	mmio_write32(g->base + offset, value);
	if (offset == DWC3_DCTL) {
		uint32_t status = dwc3_readl(g, DWC3_DSTS) & ~DWC3_DSTS_DEVCTRLHLT;

		if (!(value & DWC3_DCTL_RUN_STOP)) {
			if (!f->run_stop_cleared)
				f->run_stop_cleared = ++f->events;
			/* An active transfer keeps the core from halting. */
			if (!f->live)
				status |= DWC3_DSTS_DEVCTRLHLT;
		}
		mmio_write32(g->base + DWC3_DSTS, status);
	}
}

static void fixture_reset(struct deactivate_fixture *f, bool running)
{
	dwc3_gadget *g = &f->gadget;
	uint8_t *registers = f->registers;

	memset(registers, 0, DEACTIVATE_WINDOW);
	memset(g, 0, sizeof(*g));
	f->live = f->events = f->run_stop_cleared = 0;
	memset(f->end_transfer, 0, sizeof(f->end_transfer));
	g->base = registers;
	g->length = DEACTIVATE_WINDOW;
	g->dev = &f->dev;
	g->snpsid = 0x5533300aU;
	g->revision = 0x300aU;
	g->write_reg = deactivate_write;
	g->num_eps = DEACTIVATE_EPS;
	g->active = true;
	g->running = running;
	g->gadget.controller_data = g;
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	spinlock_init(&g->gadget.state_lock);
	completion_init(&g->event_ready, "dwc3-deactivate-events");
	for (unsigned int i = 0; i < g->num_eps; i++) {
		g->eps[i].gadget = g;
		g->eps[i].physical = i;
		g->eps[i].hw_enabled = true;
	}
	/* ADB keeps a bulk OUT and a bulk IN transfer queued. */
	for (unsigned int i = 2; i < g->num_eps; i++) {
		g->eps[i].transfer_started = true;
		g->eps[i].resource_index = i + 1U;
		g->eps[i].type = USB_ENDPOINT_XFER_BULK;
		f->live |= BIT(i);
	}
	dwc3_writel(g, DWC3_DCTL, DWC3_DCTL_RUN_STOP);
}

static void deactivate_cases(struct deactivate_fixture *f)
{
	dwc3_gadget *g = &f->gadget;
	int r;

	fixture_reset(f, true);
	r = dwc3_gadget_deactivate(g);
	check(!r && !g->active && !g->running && !f->live,
	      "deactivating a running gadget with live transfers halts the controller");
	check(f->end_transfer[2] && f->end_transfer[3] && f->run_stop_cleared &&
	      f->end_transfer[2] < f->run_stop_cleared && f->end_transfer[3] < f->run_stop_cleared,
	      "every live transfer ends before RUN_STOP is cleared");
	check(!f->end_transfer[0] && !f->end_transfer[1] && !g->eps[2].transfer_started &&
	      !g->eps[3].transfer_started,
	      "control endpoints keep their state and no transfer stays marked started");
	check(dwc3_readl(g, DWC3_DSTS) & DWC3_DSTS_DEVCTRLHLT, "the controller reports DEVCTRLHLT");

	/* activation failed before the gadget ran: halt without touching transfers */
	fixture_reset(f, false);
	f->live = 0;
	r = dwc3_gadget_deactivate(g);
	check(!r && !g->active && !f->end_transfer[2] && !f->end_transfer[3] &&
	      (dwc3_readl(g, DWC3_DSTS) & DWC3_DSTS_DEVCTRLHLT),
	      "a gadget that never ran still halts through RUN_STOP alone");
}

static int dwc3_deactivate_selftest(void)
{
	struct deactivate_fixture *f = zalloc(sizeof(*f));

	if (!f)
		return ENOMEM;
	f->registers = zalloc(DEACTIVATE_WINDOW);
	if (!f->registers) {
		free(f);
		return ENOMEM;
	}
	strlcpy(f->dev.id, "dwc3-deactivate", sizeof(f->dev.id));
	passed = failed = 0;
	deactivate_cases(f);
	free(f->registers);
	free(f);
	log_info("DWC3 gadget deactivate self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dwc3_deactivate, "dwc3-deactivate", "DWC3 gadget deactivate ends live transfers",
			 dwc3_deactivate_selftest, SELFTEST_DEFAULT);
