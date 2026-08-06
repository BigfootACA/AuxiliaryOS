/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom BCM2835 PM watchdog and reset controller. */
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <libfdt.h>
#include <kernel/fdt.h>
#include <kernel/of.h>
#include <kernel/log.h>
#include <kernel/sections.h>
#include <kernel/initdata.h>
#include <kernel/driver.h>
#include <kernel/mmio.h>
#include <kernel/watchdog.h>

#define PM_RSTC 0x1c
#define PM_RSTS 0x20
#define PM_WDOG 0x24
#define PM_PASSWORD 0x5a000000U
#define PM_WDOG_TIME_SET 0x000fffffU
#define PM_RSTC_WRCFG_CLR 0xffffffcfU
#define PM_RSTC_WRCFG_FULL_RESET 0x00000020U
#define PM_RSTC_RESET 0x00000102U
#define WDOG_TICKS(sec) ((uint32_t)(sec) << 16)
#define WDOG_SECONDS(ticks) ((uint32_t)(ticks) >> 16)

struct bcm2835_wdt {
	uintn_t base;
	watchdog_device wdog;
};

static inline struct bcm2835_wdt *bcm2835_from_wdog(watchdog_device *wd)
{
	return (struct bcm2835_wdt *)((char *)wd - offsetof(struct bcm2835_wdt, wdog));
}

static int bcm2835_wdt_start(watchdog_device *wd)
{
	struct bcm2835_wdt *d = bcm2835_from_wdog(wd);
	uint32_t rstc;
	if (!d || !d->base || !wd->timeout) return EINVAL;
	mmio_write32((void *)(d->base + PM_WDOG),
		PM_PASSWORD | (WDOG_TICKS(wd->timeout) & PM_WDOG_TIME_SET));
	rstc = mmio_read32((void *)(d->base + PM_RSTC));
	rstc &= PM_RSTC_WRCFG_CLR;
	rstc |= PM_PASSWORD | PM_RSTC_WRCFG_FULL_RESET;
	mmio_write32((void *)(d->base + PM_RSTC), rstc);
	return 0;
}

static int bcm2835_wdt_stop(watchdog_device *wd)
{
	struct bcm2835_wdt *d = bcm2835_from_wdog(wd);
	if (!d || !d->base) return EINVAL;
	/* The password plus RESET value clears the watchdog reset mode. */
	mmio_write32((void *)(d->base + PM_RSTC), PM_PASSWORD | PM_RSTC_RESET);
	return 0;
}

static int bcm2835_wdt_ping(watchdog_device *wd)
{
	struct bcm2835_wdt *d = bcm2835_from_wdog(wd);
	if (!d || !d->base || !wd->timeout) return EINVAL;
	mmio_write32((void *)(d->base + PM_WDOG),
		PM_PASSWORD | (WDOG_TICKS(wd->timeout) & PM_WDOG_TIME_SET));
	return 0;
}

static int bcm2835_wdt_set_timeout(watchdog_device *wd, uint32_t seconds)
{
	struct bcm2835_wdt *d;
	if (!wd || seconds < wd->min_timeout || seconds > wd->max_timeout)
		return EINVAL;
	if (wd->running) {
		d = bcm2835_from_wdog(wd);
		if (!d || !d->base) return EINVAL;
		mmio_write32((void *)(d->base + PM_WDOG),
			PM_PASSWORD | (WDOG_TICKS(seconds) & PM_WDOG_TIME_SET));
	}
	return 0;
}

static int bcm2835_wdt_get_timeleft(watchdog_device *wd, uint32_t *seconds)
{
	struct bcm2835_wdt *d = bcm2835_from_wdog(wd);
	if (!d || !d->base || !seconds) return EINVAL;
	*seconds = WDOG_SECONDS(mmio_read32((void *)(d->base + PM_WDOG)) &
		PM_WDOG_TIME_SET);
	return 0;
}

static const watchdog_ops bcm2835_wdt_ops = {
	.start = bcm2835_wdt_start,
	.stop = bcm2835_wdt_stop,
	.ping = bcm2835_wdt_ping,
	.set_timeout = bcm2835_wdt_set_timeout,
	.get_timeleft = bcm2835_wdt_get_timeleft,
};

static int bcm2835_wdt_probe(device *dev)
{
	struct bcm2835_wdt *d;
	uint32_t current;
	int r;
	if (!dev || !(d = dev->data) || !dev->res || dev->res->length < 0x28)
		return EINVAL;
	d->base = dev->res->base;
	current = mmio_read32((void *)(d->base + PM_WDOG)) & PM_WDOG_TIME_SET;
	d->wdog = (watchdog_device){
		.name = dev->id, .dev = dev, .ops = &bcm2835_wdt_ops,
		.min_timeout = 1, .max_timeout = PM_WDOG_TIME_SET >> 16,
		.timeout = WDOG_SECONDS(current) ?: 15,
	};
	r = watchdog_register(&d->wdog);
	if (r) return r;
	dev_info(dev, "Broadcom BCM2835 watchdog at 0x%" FMT_HN,
		(uintn_t)d->base);
	return 0;
}

static of_match bcm2835_wdt_of_match[] = {
	{"brcm,bcm2835-pm-wdt", NULL},
	{"brcm,bcm2835-wdt", NULL},
	{NULL, NULL},
};

static driver bcm2835_wdt_driver = {
	.id = "bcm2835-wdt", .name = "Broadcom BCM2835 Watchdog",
	.type = DRIVER_WATCHDOG, .data_size = sizeof(struct bcm2835_wdt),
	.probe = bcm2835_wdt_probe, .of = bcm2835_wdt_of_match,
	.features = {.mmio = true, .translatable = true},
};

REGISTER_DRIVER(bcm2835_wdt_driver);
