// SPDX-License-Identifier: LGPL-3.0-or-later
/* Before a boot debugger takes DWC3 over, EP1 IN gets a TX FIFO right after FIFO 0. */
#define TAG "dwc3-debug-fifo-test"
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include "../../drivers/usb/dwc3/dwc3-gadget.h"
#include <kernel/tests/selftest.h>

#define FIFO_WINDOW 0x10000U
#define FIFO_EPS    8U
/* 64-bit RAM interface, 4096 words of TX RAM, FIFO 0 at word 0 with 0x42 words */
#define FIFO_HWPARAMS0 (64U << 8)
#define FIFO_HWPARAMS7 4096U
#define FIFO_ZERO      0x42U
/* two packets of 1024 bytes over 8-byte words, plus one */
#define FIFO_EP1_DEPTH (2U * ((1024U + 8U) / 8U + 1U) + 1U)

struct fifo_fixture {
	dwc3_gadget gadget;
	struct device dev;
	uint8_t *registers;
	unsigned int writes;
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

static void fifo_write(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	struct fifo_fixture *f = container_of(g, struct fifo_fixture, gadget);

	if (offset >= DWC3_GTXFIFOSIZ(0) && offset < DWC3_GTXFIFOSIZ(FIFO_EPS / 2U))
		f->writes++;
	mmio_write32(g->base + offset, value);
}

static void fixture_reset(struct fifo_fixture *f, bool resize)
{
	dwc3_gadget *g = &f->gadget;

	memset(f->registers, 0, FIFO_WINDOW);
	memset(g, 0, sizeof(*g));
	f->writes = 0;
	g->base = f->registers;
	g->length = FIFO_WINDOW;
	g->dev = &f->dev;
	g->snpsid = 0x5533300aU;
	g->revision = 0x300aU;
	g->hwparams0 = FIFO_HWPARAMS0;
	g->hwparams7 = FIFO_HWPARAMS7;
	g->num_eps = FIFO_EPS;
	g->tx_fifo_resize = resize;
	g->write_reg = fifo_write;
	spinlock_init(&g->lock);
	for (unsigned int i = 0; i < g->num_eps; i++) {
		g->eps[i].gadget = g;
		g->eps[i].physical = i;
	}
	g->eps[3].fifo_resized = true;
	/* The gadget had cleared FIFO 1; stale sizes of higher FIFOs overlap it. */
	dwc3_writel(g, DWC3_GTXFIFOSIZ(0), FIFO_ZERO);
	dwc3_writel(g, DWC3_GTXFIFOSIZ(2), 0x00100200U);
	dwc3_writel(g, DWC3_GTXFIFOSIZ(3), 0x00300400U);
	f->writes = 0;
}

static void fifo_cases(struct fifo_fixture *f)
{
	dwc3_gadget *g = &f->gadget;

	fixture_reset(f, true);
	dwc3_gadget_prepare_debug_fifos(g);
	check(dwc3_readl(g, DWC3_GTXFIFOSIZ(1)) == ((FIFO_ZERO << 16) | FIFO_EP1_DEPTH),
	      "EP1 IN gets a two-packet TX FIFO starting right after FIFO 0");
	check(!dwc3_readl(g, DWC3_GTXFIFOSIZ(2)) && !dwc3_readl(g, DWC3_GTXFIFOSIZ(3)),
	      "the higher TX FIFOs are cleared so nothing overlaps FIFO 1");
	check(dwc3_readl(g, DWC3_GTXFIFOSIZ(0)) == FIFO_ZERO && g->last_fifo_depth == FIFO_ZERO + FIFO_EP1_DEPTH &&
	      !g->eps[3].fifo_resized,
	      "FIFO 0 stays as it was and the allocation is recorded");

	fixture_reset(f, false);
	dwc3_gadget_prepare_debug_fifos(g);
	check(!f->writes && !dwc3_readl(g, DWC3_GTXFIFOSIZ(1)),
	      "a controller that keeps its fixed FIFO layout is left alone");

	/* no TX RAM left beyond FIFO 0 */
	fixture_reset(f, true);
	g->hwparams7 = FIFO_ZERO + 1U;
	dwc3_gadget_prepare_debug_fifos(g);
	check(!f->writes, "no FIFO is programmed without room after FIFO 0");
}

/* The IOMMU closes the streams of a stopped device unless the device is marked retained. */
static void handoff_cases(struct fifo_fixture *f)
{
	dwc3_gadget *g = &f->gadget;
	int r;

	fixture_reset(f, true);
	g->dma_dev = &f->dev;
	r = dwc3_gadget_handoff_register(g);
	check(!r, "the controller takes part in the handoff");
	if (r)
		return;
	dwc3_writel(g, DWC3_GCTL, DWC3_GCTL_PRTCAP_DEVICE << 12);
	dwc3_writel(g, DWC3_DSTS, DWC3_DSTS_DEVCTRLHLT);
	dwc3_writel(g, DWC3_DCTL, DWC3_DCTL_RUN_STOP);
	r = g->handoff.stop(&f->dev);
	check(!r && !(dwc3_readl(g, DWC3_DCTL) & DWC3_DCTL_RUN_STOP) && !f->dev.dma_handoff_retained,
	      "a controller of the running system is halted and its streams may close");
	dwc3_writel(g, DWC3_DCTL, DWC3_DCTL_RUN_STOP);
	dwc3_gadget_set_yielded(g, true);
	r = g->handoff.stop(&f->dev);
	check(!r && (dwc3_readl(g, DWC3_DCTL) & DWC3_DCTL_RUN_STOP) && f->dev.dma_handoff_retained,
	      "a controller left to a boot debugger keeps running with its streams open");
	dwc3_gadget_set_yielded(g, false);
	check(!f->dev.dma_handoff_retained, "a controller taken back no longer asks for open streams");
	check(!dwc3_gadget_handoff_unregister(g), "the controller leaves the handoff");
}

static int dwc3_debug_fifo_selftest(void)
{
	struct fifo_fixture *f = zalloc(sizeof(*f));

	if (!f)
		return ENOMEM;
	f->registers = zalloc(FIFO_WINDOW);
	if (!f->registers) {
		free(f);
		return ENOMEM;
	}
	strlcpy(f->dev.id, "dwc3-debug-fifo", sizeof(f->dev.id));
	passed = failed = 0;
	fifo_cases(f);
	handoff_cases(f);
	free(f->registers);
	free(f);
	log_info("DWC3 debug TX FIFO self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dwc3_debug_fifo, "dwc3-debug-fifo", "DWC3 EP1 IN TX FIFO before a debugger",
			 dwc3_debug_fifo_selftest, SELFTEST_DEFAULT);
