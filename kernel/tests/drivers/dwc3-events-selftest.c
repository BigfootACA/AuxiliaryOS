// SPDX-License-Identifier: LGPL-3.0-or-later
/* Late events use RAM registers and the real event worker. */
#define TAG "dwc3-events-test"
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/tests/selftest.h>
#include <kernel/mm/memory.h>
#include <kernel/time/timer.h>

struct event_fixture {
	dwc3_gadget gadget;
	struct device dev;
	uint32_t registers[(DWC3_DEV_IMOD(0) + 4) / 4];
	uint32_t buffer[DWC3_EVENT_BUFFER_SIZE / 4];
	uint32_t cache[DWC3_EVENT_BUFFER_SIZE / 4];
	fdt tree;
	uint8_t tree_data[1024];
	unsigned int acknowledged;
	unsigned int rearmed;
	bool after_ack;
	bool after_unmask;
	bool after_ehb;
};

static struct event_fixture *retained;
static unsigned int passed, failed;

static void event_write(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	struct event_fixture *fixture = container_of(g, struct event_fixture, gadget);
	uint32_t *count = &fixture->registers[DWC3_GEVNTCOUNT(0) / 4];

	if (offset == DWC3_GEVNTCOUNT(0)) {
		if (value & DWC3_GEVNTCOUNT_EHB) {
			fixture->rearmed++;
			if (fixture->after_ehb) {
				fixture->after_ehb = false;
				*count += 4;
			}
		}
		value &= DWC3_GEVNTCOUNT_MASK;
		*count -= MIN(*count, value);
		fixture->acknowledged += value;
		if (fixture->after_ack) {
			fixture->after_ack = false;
			*count += 4;
		}
		return;
	}
	mmio_write32(g->base + offset, value);
	if (offset == DWC3_DCTL) {
		uint32_t status = dwc3_readl(g, DWC3_DSTS);

		status &= ~DWC3_DSTS_DEVCTRLHLT;
		if (!(value & DWC3_DCTL_RUN_STOP))
			status |= DWC3_DSTS_DEVCTRLHLT;
		mmio_write32(g->base + DWC3_DSTS, status);
	}
	if (offset == DWC3_GEVNTSIZ(0) && !(value & DWC3_GEVNTSIZ_INTMASK) &&
	    fixture->after_unmask) {
		fixture->after_unmask = false;
		*count += 4;
	}
}

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static void setup_event_moderation(struct event_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;

	g->snpsid = 0x5533300aU;
	g->revision = 0x290aU;
	dwc3_setup_event_moderation(g);
	check(!fixture->rearmed && !dwc3_readl(g, DWC3_DEV_IMOD(0)),
	      "unaffected revisions leave interrupt moderation untouched");
	g->revision = 0x300aU;
	dwc3_setup_event_moderation(g);
	check(fixture->rearmed == 1 && dwc3_readl(g, DWC3_DEV_IMOD(0)) == 1U,
	      "affected revision starts with a rearmed moderated interrupt");
}

static bool wait_for_position(dwc3_gadget *g, unsigned int position)
{
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) && __atomic_load_n(&g->event_pos, __ATOMIC_ACQUIRE) == position && !(dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK)",__FILE__,__LINE__);
		do {
			if (!__atomic_load_n(&g->event_pending, __ATOMIC_ACQUIRE) &&
			    __atomic_load_n(&g->event_pos, __ATOMIC_ACQUIRE) == position &&
			    !(dwc3_readl(g, DWC3_GEVNTSIZ(0)) & DWC3_GEVNTSIZ_INTMASK))
				return true;
			task_msleep(1);
		} while (((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void setup_write(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	if (offset == DWC3_GEVNTCOUNT(0))
		value = 0;
	if (offset == DWC3_DEPCMD(0) || offset == DWC3_DEPCMD(1))
		value = (value & ~DWC3_DEPCMD_CMDACT) | DWC3_DEPCMD_PARAM(1);
	mmio_write32(g->base + offset, value);
}

static int setup_payload(struct event_fixture *fixture)
{
	dwc3_gadget *g = &fixture->gadget;
	int r = ENOMEM;

	fixture->tree = fixture->tree_data;
	r = fdt_create_empty_tree(fixture->tree, sizeof(fixture->tree_data));
	if (r)
		return EINVAL;
	g->dev->of.node = fdt_add_subnode(fixture->tree, 0, "usb");
	if (g->dev->of.node < 0)
		return EINVAL;
	g->dev->of.fdt = &fixture->tree;
	g->dma_dev = &fixture->dev;
	check(!dma_is_coherent(g->dma_dev), "exercise noncoherent DT allocation policy");
	r = ENOMEM;
	g->ep0_trbs = dma_alloc_coherent(g->dma_dev, 2 * sizeof(dwc3_trb), &g->ep0_trbs_dma);
	g->control = dma_alloc_coherent(g->dma_dev, PAGE_SIZE, &g->control_dma);
	g->setup_buffer = dma_alloc_coherent(g->dma_dev, DWC3_SETUP_BUFFER_SIZE, &g->setup_dma);
	if (!g->ep0_trbs || !g->control || !g->setup_buffer)
		goto out;
	check((uintn_t)g->control != mm_phys_to_virt(mm_virt_to_phys((uintn_t)g->control)),
	      "noncoherent SETUP uses the allocator's uncached CPU alias");
	check(g->control_dma / PAGE_SIZE != g->ep0_trbs_dma / PAGE_SIZE &&
	      g->control_dma / PAGE_SIZE != g->setup_dma / PAGE_SIZE &&
	      !(g->control_dma % PAGE_SIZE), "SETUP payload has a separate aligned coherent page");
	g->write_reg = setup_write;
	g->num_eps = 2;
	g->active = g->running = g->connected = g->bound = true;
	g->gadget.speed = USB_SPEED_SUPER;
	g->gadget.state = USB_STATE_DEFAULT;
	spinlock_init(&g->gadget.state_lock);
	for (unsigned int i = 0; i < 2; i++) {
		g->eps[i].gadget = g;
		g->eps[i].physical = i;
		g->eps[i].direction_in = i;
	}
	r = dwc3_ep0_arm_setup_locked(g);
	check(!r && g->ep0_trbs[0].bpl == dwc3_dma_low(g->control_dma) &&
	      g->ep0_trbs[0].bph == dwc3_dma_high(g->control_dma),
	      "SETUP TRB targets the payload rather than its own descriptor");
	if (r)
		goto out;
	*g->control = (usb_ctrlrequest){ .bRequest = USB_REQ_SET_ADDRESS,
		.wValue = usb_cpu_to_le16(23) };
	memset(g->setup_buffer, 0xa5, DWC3_SETUP_BUFFER_SIZE);
	g->ep0_trbs[0].ctrl &= ~DWC3_TRB_CTRL_HWO;
	g->ep0_trbs[0].size = 0;
	g->event_pos = 0;
	fixture->buffer[0] = 0xc040;
	r = dwc3_start_event_worker(g);
	if (r)
		goto out;
	mmio_write32(g->base + DWC3_GEVNTCOUNT(0), 4);
	check(dwc3_irq_handler(0, g) && wait_for_position(g, 4), "process SETUP through the event worker");
	check((dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_DEVADDR_MASK) == DWC3_DCFG_DEVADDR(23) &&
	      g->ep0_state == DWC3_EP0_STATUS,
	      "SETUP dispatch reads device payload despite unrelated descriptor and IN data bytes");
	r = dwc3_stop_event_worker(g);
	if (r)
		return r;
	dwc3_device_event(g, DWC3_DEVICE_EVENT_RESET, 0);
	check(g->ep0_state == DWC3_EP0_SETUP && g->eps[0].transfer_started &&
	      g->ep0_trbs[0].bpl == dwc3_dma_low(g->control_dma) &&
	      g->ep0_trbs[0].bph == dwc3_dma_high(g->control_dma) &&
	      g->control->bRequest == USB_REQ_SET_ADDRESS,
	      "reset rearm preserves SETUP payload storage and restores its DMA pointer");
	fixture->buffer[1] = 0xc040;
	r = dwc3_start_event_worker(g);
	if (r)
		goto out;
	mmio_write32(g->base + DWC3_GEVNTCOUNT(0), 4);
	check(dwc3_irq_handler(0, g) && wait_for_position(g, 8), "deliver an old completion after reset rearm");
	check(g->ep0_state == DWC3_EP0_SETUP && g->eps[0].transfer_started &&
	      g->stale_setup_count == 1 &&
	      !(dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_DEVADDR_MASK),
	      "an old completion cannot consume a hardware-owned replacement SETUP transfer");
	g->control->wValue = usb_cpu_to_le16(29);
	g->ep0_trbs[0].ctrl &= ~DWC3_TRB_CTRL_HWO;
	g->ep0_trbs[0].size = 0;
	fixture->buffer[2] = 0xc040;
	mmio_write32(g->base + DWC3_GEVNTCOUNT(0), 4);
	check(dwc3_irq_handler(0, g) && wait_for_position(g, 12), "complete the replacement SETUP DMA");
	check(g->ep0_state == DWC3_EP0_STATUS &&
	      (dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_DEVADDR_MASK) == DWC3_DCFG_DEVADDR(29),
	      "the real replacement completion dispatches its new SETUP packet once");
	r = dwc3_stop_event_worker(g);
	if (r)
		return r;
out:
	if (g->ep0_trbs)
		dma_free_coherent(g->dma_dev, 2 * sizeof(dwc3_trb), g->ep0_trbs, g->ep0_trbs_dma);
	if (g->control)
		dma_free_coherent(g->dma_dev, PAGE_SIZE, g->control, g->control_dma);
	if (g->setup_buffer)
		dma_free_coherent(g->dma_dev, DWC3_SETUP_BUFFER_SIZE, g->setup_buffer, g->setup_dma);
	return r;
}

static int test_stuck_superspeed(dwc3_gadget *g)
{
	int r;

	g->active = g->running = true;
	g->connected = false;
	g->gadget.max_speed = USB_SPEED_SUPER;
	g->hardware_max_speed = USB_SPEED_SUPER;
	g->gadget.controller_data = g;
	g->write_reg = event_write;
	dwc3_writel(g, DWC3_DCFG, DWC3_DCFG_SUPERSPEED);
	dwc3_writel(g, DWC3_DCTL, DWC3_DCTL_RUN_STOP);
	dwc3_writel(g, DWC3_DSTS, DWC3_LINK_STATE_POLLING << 18);
	check(!dwc3_gadget_ops.vbus_session(&g->gadget, true),
	      "report the attached cable to the DWC3 gadget");
	r = dwc3_start_event_worker(g);
	if (r)
		return r;
	/* Sample several failed attempts without leaving training in one state. */
	task_msleep(1600);
	dwc3_writel(g, DWC3_DSTS, DWC3_LINK_STATE_RECOVERY << 18);
	task_msleep(1250);
	dwc3_writel(g, DWC3_DSTS, DWC3_LINK_STATE_POLLING << 18);
	task_msleep(1150);
	dwc3_writel(g, DWC3_DSTS, DWC3_LINK_STATE_RESET << 18);
	task_msleep(1250);
	r = dwc3_stop_event_worker(g);
	check((dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_HIGHSPEED &&
	      (dwc3_readl(g, DWC3_DCTL) & DWC3_DCTL_RUN_STOP),
	      "restart DWC3 at high speed after cycling through failed training states");
	check(!dwc3_gadget_ops.vbus_session(&g->gadget, false) &&
	      (dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED &&
	      g->gadget.max_speed == USB_SPEED_SUPER,
	      "restore the configured DWC3 speed when the cable detaches");
	g->active = g->running = false;
	return r;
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
	g->write_reg = event_write;
	setup_event_moderation(fixture);
	for (unsigned int i = 0; i < 4; i++)
		fixture->buffer[i] = 1;
	fixture->after_ack = fixture->after_unmask = true;
	fixture->after_ehb = true;
	fixture->registers[DWC3_GEVNTCOUNT(0) / 4] = 4;
	check(dwc3_irq_handler(0, g), "capture the first event with the native IRQ callback");
	r = dwc3_start_event_worker(g);
	check(!r, "start the native DWC3 event worker");
	if (r)
		goto out;
	check(wait_for_position(g, 16),
	      "drain events arriving during ack and rearm without another IRQ");
	/* A restart empties the event buffer under both locks, with the worker about. */
	for (unsigned int i = 0; i < 20000; i++) {
		uintn_t flags;

		complete(&g->event_ready);
		flags = spinlock_lock_irqsave(&g->lock);
		spinlock_lock(&g->event_lock);
		spinlock_unlock(&g->event_lock);
		spinlock_unlock_irqrestore(&g->lock, flags);
	}
	check(true, "take the locks in the order of a restart while the worker runs");
	r = dwc3_stop_event_worker(g);
	check(!r && !g->event_worker, "stop and join the waiting native worker");
	if (!r) {
		check(!fixture->registers[DWC3_GEVNTCOUNT(0) / 4] && fixture->acknowledged == 16,
		      "acknowledge each late event exactly once");
		check(g->event_pos == 16 && !g->event_count && !g->event_pending && fixture->rearmed == 3,
		      "retire all four events and rearm each time the worker unmasks");
	}
	if (!r)
		r = setup_payload(fixture);
	if (!r)
		r = test_stuck_superspeed(g);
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
