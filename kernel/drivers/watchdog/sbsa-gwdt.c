// SPDX-License-Identifier: LGPL-3.0-or-later
/* ARM SBSA generic watchdog, adapted from Linux sbsa_gwdt.c. */

#define TAG "sbsa-gwdt"
#include <defines.h>
#include <errno.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/reboot.h>
#include <kernel/core/sections.h>
#include <kernel/mm/mmio.h>
#include <kernel/soc/watchdog.h>
#include <platform.h>
#include <stdint.h>
#include <string.h>

#define SBSA_GWDT_WRR 0x000U
#define SBSA_GWDT_WCS 0x000U
#define SBSA_GWDT_WOR 0x008U
#define SBSA_GWDT_WCV 0x010U
#define SBSA_GWDT_W_IIDR 0xfccU
#define SBSA_GWDT_WCS_EN BIT(0)
#define SBSA_GWDT_WCS_WS0 BIT(1)
#define SBSA_GWDT_WCS_WS1 BIT(2)
#define SBSA_GWDT_VERSION_MASK 0x000fU
#define SBSA_GWDT_VERSION_SHIFT 16U
#define SBSA_GWDT_DEFAULT_TIMEOUT 10U
#define SBSA_GWDT_RESTART_MS 128U

struct sbsa_gwdt {
	device *dev;
	uint8_t *refresh;
	uint8_t *control;
	uint32_t rate;
	unsigned int version;
	unsigned int ws0_irq;
	unsigned int reboot_registered;
	unsigned int bark_pending;
	watchdog_pretimeout diagnostic;
	watchdog_device watchdog;
	bool irq_registered;
	bool diagnostic_registered;
};

static uint64_t sbsa_gwdt_wor(struct sbsa_gwdt *wdt)
{
	if (!wdt->version)
		return mmio_read32(wdt->control + SBSA_GWDT_WOR);
	return (uint64_t)mmio_read32(wdt->control + SBSA_GWDT_WOR) |
	       (uint64_t)mmio_read32(wdt->control + SBSA_GWDT_WOR + 4U) << 32;
}

static void sbsa_gwdt_write_wor(struct sbsa_gwdt *wdt, uint64_t value)
{
	mmio_write32(wdt->control + SBSA_GWDT_WOR, (uint32_t)value);
	if (wdt->version)
		mmio_write32(wdt->control + SBSA_GWDT_WOR + 4U, (uint32_t)(value >> 32));
}

static uint64_t sbsa_gwdt_ticks(struct sbsa_gwdt *wdt, uint32_t timeout)
{
	uint64_t ticks = (uint64_t)wdt->rate * timeout / 2U;

	if (wdt->version)
		ticks = MIN(ticks, ULL(0x0000ffffffffffff));
	else
		ticks = MIN(ticks, (uint64_t)UINT32_MAX);
	return MAX(ticks, 1U);
}

static uint32_t sbsa_gwdt_max_timeout(struct sbsa_gwdt *wdt)
{
	uint64_t max_ticks = wdt->version ? ULL(0x0000ffffffffffff) : (uint64_t)UINT32_MAX;
	uint64_t timeout = max_ticks / wdt->rate * 2U;

	return (uint32_t)MIN(timeout, (uint64_t)UINT32_MAX);
}

static void sbsa_gwdt_program(struct sbsa_gwdt *wdt, uint32_t timeout)
{
	/* WS0 fires halfway; WS1 resets after the full requested timeout. */
	sbsa_gwdt_write_wor(wdt, sbsa_gwdt_ticks(wdt, timeout));
}

static int sbsa_gwdt_start(watchdog_device *watchdog)
{
	struct sbsa_gwdt *wdt = container_of(watchdog, struct sbsa_gwdt, watchdog);

	sbsa_gwdt_program(wdt, watchdog->timeout);
	mmio_write32(wdt->control + SBSA_GWDT_WCS, SBSA_GWDT_WCS_EN);
	if (wdt->irq_registered)
		irq_enable(wdt->ws0_irq);
	return mmio_read32(wdt->control + SBSA_GWDT_WCS) & SBSA_GWDT_WCS_EN ? 0 : EIO;
}

static int sbsa_gwdt_stop(watchdog_device *watchdog)
{
	struct sbsa_gwdt *wdt = container_of(watchdog, struct sbsa_gwdt, watchdog);

	mmio_write32(wdt->control + SBSA_GWDT_WCS, 0);
	if (wdt->irq_registered)
		irq_disable(wdt->ws0_irq);
	return 0;
}

static int sbsa_gwdt_ping(watchdog_device *watchdog)
{
	struct sbsa_gwdt *wdt = container_of(watchdog, struct sbsa_gwdt, watchdog);

	mmio_write32(wdt->refresh + SBSA_GWDT_WRR, 0);
	if (wdt->irq_registered)
		irq_enable(wdt->ws0_irq);
	return 0;
}

static int sbsa_gwdt_set_timeout(watchdog_device *watchdog, uint32_t timeout)
{
	struct sbsa_gwdt *wdt = container_of(watchdog, struct sbsa_gwdt, watchdog);

	if (timeout < watchdog->min_timeout || timeout > watchdog->max_timeout)
		return ERANGE;
	watchdog->timeout = timeout;
	sbsa_gwdt_program(wdt, timeout);
	return 0;
}

static int sbsa_gwdt_get_timeleft(watchdog_device *watchdog, uint32_t *seconds)
{
	struct sbsa_gwdt *wdt = container_of(watchdog, struct sbsa_gwdt, watchdog);
	uint64_t deadline, now;
	uint32_t status;

	if (!seconds)
		return EINVAL;
	deadline = (uint64_t)mmio_read32(wdt->control + SBSA_GWDT_WCV) |
		   (uint64_t)mmio_read32(wdt->control + SBSA_GWDT_WCV + 4U) << 32;
	now = arm_read_cntpct();
	status = mmio_read32(wdt->control + SBSA_GWDT_WCS);
	*seconds = deadline > now ? (uint32_t)((deadline - now) / wdt->rate) : 0;
	if (!(status & SBSA_GWDT_WCS_WS0))
		*seconds += (uint32_t)(sbsa_gwdt_wor(wdt) / wdt->rate);
	return 0;
}

static const watchdog_ops sbsa_gwdt_ops = {
	.start = sbsa_gwdt_start,
	.stop = sbsa_gwdt_stop,
	.ping = sbsa_gwdt_ping,
	.set_timeout = sbsa_gwdt_set_timeout,
	.get_timeleft = sbsa_gwdt_get_timeleft,
};

static bool sbsa_gwdt_bark(unsigned int irq, void *arg)
{
	struct sbsa_gwdt *wdt = arg;
	(void)irq;
	if (!wdt)
		return false;
	irq_disable(wdt->ws0_irq);
	__atomic_add_fetch(&wdt->bark_pending, 1, __ATOMIC_RELEASE);
	(void)watchdog_pretimeout_notify();
	return true;
}

static int sbsa_gwdt_diagnostic(void *arg)
{
	struct sbsa_gwdt *wdt = arg;
	unsigned int count = __atomic_exchange_n(&wdt->bark_pending, 0, __ATOMIC_ACQ_REL);

	if (count)
		log_warn("SBSA watchdog %s: %u first-stage timeouts", wdt->watchdog.name, count);
	return 0;
}

static void sbsa_gwdt_reboot(kern_reboot_notify_data *data)
{
	struct sbsa_gwdt *wdt = data ? data->data : NULL;
	watchdog_reboot_operation operation;

	if (!wdt)
		return;
	__atomic_store_n(&wdt->watchdog.supervisor_stop, true, __ATOMIC_RELEASE);
	operation =
	    watchdog_reboot_action(data->mode, data->priority >= REBOOT_PRIO_POST, data->flags);
	if (operation == WDOG_REBOOT_KEEP)
		return;
	mmio_write32(wdt->control + SBSA_GWDT_WCS, 0);
	if (operation == WDOG_REBOOT_RESTART) {
		uint64_t ticks = MAX((uint64_t)wdt->rate * SBSA_GWDT_RESTART_MS / 1000U, 1U);

		sbsa_gwdt_write_wor(wdt, ticks);
		mmio_write32(wdt->control + SBSA_GWDT_WCS, SBSA_GWDT_WCS_EN);
	}
	mem_barrier();
}

static const uint64_t sbsa_gwdt_reboot_priorities[] = {
	REBOOT_PRIO_ACTION - 1U,
	REBOOT_PRIO_POST,
};

static int sbsa_gwdt_cleanup(struct sbsa_gwdt *wdt)
{
	int r;

	if (!wdt)
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(sbsa_gwdt_reboot_priorities); i++) {
		if (!(wdt->reboot_registered & BIT(i)))
			continue;
		r = kern_reboot_notify_unregister(sbsa_gwdt_reboot_priorities[i], sbsa_gwdt_reboot,
						  wdt);
		if (r && r != ENOENT)
			return r;
		wdt->reboot_registered &= ~BIT(i);
	}
	if (wdt->diagnostic_registered) {
		r = watchdog_pretimeout_unregister(&wdt->diagnostic);
		if (r && r != ENOENT)
			return r;
		wdt->diagnostic_registered = false;
	}
	if (wdt->irq_registered) {
		irq_disable(wdt->ws0_irq);
		r = irq_unregister_handler(wdt->ws0_irq, sbsa_gwdt_bark, wdt);
		if (r && r != ENOENT)
			return r;
		wdt->irq_registered = false;
	}
	return 0;
}

static int sbsa_gwdt_remove(device *dev)
{
	struct sbsa_gwdt *wdt = dev ? dev->data : NULL;
	int r;

	if (!wdt)
		return EINVAL;
	if (wdt->watchdog.registered) {
		r = watchdog_stop(&wdt->watchdog);
		if (r)
			return r;
		r = watchdog_unregister(&wdt->watchdog);
		if (r)
			return r;
	}
	return sbsa_gwdt_cleanup(wdt);
}

static int sbsa_gwdt_setup_irq(struct sbsa_gwdt *wdt)
{
	irq_type type;
	uint32_t iidr;
	int r;

	iidr = mmio_read32(wdt->control + SBSA_GWDT_W_IIDR);
	wdt->version = (iidr >> SBSA_GWDT_VERSION_SHIFT) & SBSA_GWDT_VERSION_MASK;
	if (wdt->version > 1U)
		return EINVAL;
	r = of_irq_get(&wdt->dev->of, 0, &wdt->ws0_irq, &type);
	if (r)
		return r == ENOENT || r == ENODEV ? 0 : r;
	if (type == IRQ_TYPE_NONE)
		type = IRQ_TYPE_LEVEL_HIGH;
	r = irq_set_type(wdt->ws0_irq, type);
	if (r && r != ENOTSUP)
		return r;
	r = irq_register(wdt->ws0_irq, sbsa_gwdt_bark, wdt, "sbsa-gwdt");
	if (r)
		return r;
	wdt->irq_registered = true;
	return 0;
}

static int sbsa_gwdt_probe(device *dev)
{
	struct sbsa_gwdt *wdt;
	device_mem *refresh;
	uint32_t status, timeout = SBSA_GWDT_DEFAULT_TIMEOUT;
	bool running, expired;
	int r;

	if (unlikely(!dev || !(wdt = dev->data) || !dev->of.match || !dev->res))
		return EINVAL;
	/* The binding lists the control frame before the refresh frame. */
	refresh = dev->res->next;
	if (!refresh)
		return ENODEV;
	if (dev->res->length < SBSA_GWDT_W_IIDR + sizeof(uint32_t) ||
	    refresh->length < sizeof(uint32_t))
		return ERANGE;
	wdt->dev = dev;
	wdt->control = (uint8_t *)(uintptr_t)dev->res->base;
	wdt->refresh = (uint8_t *)(uintptr_t)refresh->base;
	wdt->rate = arm_read_cntfrq();
	if (!wdt->rate)
		return EINVAL;
	if ((r = sbsa_gwdt_setup_irq(wdt)))
		goto fail;
	wdt->watchdog = (watchdog_device){
	    .name = dev->id,
	    .dev = dev,
	    .ops = &sbsa_gwdt_ops,
	    .min_timeout = 1,
	    .max_timeout = sbsa_gwdt_max_timeout(wdt),
	};
	if (of_read_u32(&dev->of, "timeout-sec", &timeout))
		timeout = SBSA_GWDT_DEFAULT_TIMEOUT;
	wdt->watchdog.timeout =
	    MIN(MAX(timeout, wdt->watchdog.min_timeout), wdt->watchdog.max_timeout);
	if ((r = sbsa_gwdt_set_timeout(&wdt->watchdog, wdt->watchdog.timeout)))
		goto fail;
	status = mmio_read32(wdt->control + SBSA_GWDT_WCS);
	running = !!(status & SBSA_GWDT_WCS_EN);
	expired = !!(status & SBSA_GWDT_WCS_WS1);
	if (running)
		wdt->watchdog.options |= WDOG_ACTIVE;
	if ((r = watchdog_register(&wdt->watchdog)))
		goto fail;
	for (unsigned int i = 0; i < ARRAY_SIZE(sbsa_gwdt_reboot_priorities); i++) {
		r = kern_reboot_notify_register(sbsa_gwdt_reboot_priorities[i], sbsa_gwdt_reboot,
						wdt);
		if (r) {
			(void)watchdog_stop(&wdt->watchdog);
			(void)watchdog_unregister(&wdt->watchdog);
			goto fail;
		}
		wdt->reboot_registered |= BIT(i);
	}
	if (wdt->irq_registered) {
		wdt->diagnostic = (watchdog_pretimeout){
		    .dump = sbsa_gwdt_diagnostic,
		    .data = wdt,
		};
		if ((r = watchdog_pretimeout_register(&wdt->diagnostic))) {
			(void)watchdog_stop(&wdt->watchdog);
			(void)watchdog_unregister(&wdt->watchdog);
			goto fail;
		}
		wdt->diagnostic_registered = true;
		irq_enable(wdt->ws0_irq);
	}
	dev_info(dev, "SBSA watchdog v%u at %u Hz, %u second timeout%s%s", wdt->version, wdt->rate,
		 wdt->watchdog.timeout, running ? ", already running" : "",
		 expired ? ", previous reset" : "");
	return 0;
fail:
	return sbsa_gwdt_cleanup(wdt) ?: r;
}

static of_match sbsa_gwdt_matches[] = {
	OF_MATCH("arm,sbsa-gwdt", NULL),
	{NULL, NULL},
};

static driver sbsa_gwdt_driver = {
	.id = "sbsa-gwdt",
	.name = "ARM SBSA generic watchdog",
	.type = DRIVER_WATCHDOG,
	.data_size = sizeof(struct sbsa_gwdt),
	.probe = sbsa_gwdt_probe,
	.remove = sbsa_gwdt_remove,
	.of = sbsa_gwdt_matches,
	.features = {
		.mmio = true,
		.translatable = true,
		.irq = true,
	},
};
REGISTER_DRIVER(sbsa_gwdt_driver);
