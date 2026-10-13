/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom iProc SDHCI variant data and driver registration. */
#include "bcm2711-emmc2.h"

#include <errno.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define IPROC_SDHCI_DEFAULT_HZ 100000000U
#define IPROC_SDHCI_MIN_HZ     400000U
#define BCM2711_EMMC2_MIN_HZ   200000U

typedef struct iproc_sdhci_variant iproc_sdhci_variant;

struct iproc_sdhci_variant{
	unsigned min_clock;
	bool broken_cd;
};

static const iproc_sdhci_variant iproc_sdhci_default={.min_clock=IPROC_SDHCI_MIN_HZ};
static const iproc_sdhci_variant bcm2835_sdhci={.min_clock=IPROC_SDHCI_MIN_HZ,.broken_cd=true};
static const iproc_sdhci_variant bcm2711_emmc2_variant_data={.min_clock=BCM2711_EMMC2_MIN_HZ};

static int bcm2711_emmc2_probe(device*dev)
{
	bcm2711_emmc2*d;
	const iproc_sdhci_variant*variant;
	fdt tree;
	int len;
	uint64_t rate;
	uint32_t dt_hz,hz=IPROC_SDHCI_DEFAULT_HZ;
	unsigned irq;
	irq_type type;
	int r;

	if(!dev||!(d=dev->data)||!dev->res||dev->res->next||dev->res->length<0x100)return EINVAL;
	variant=dev->of.match?dev->of.match->data:&iproc_sdhci_default;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->min_clock=variant->min_clock;
	errno=0;
	d->clock=clk_get_optional(dev,NULL);
	if(errno)return errno;
	if(d->clock&&(r=clk_prepare_enable(d->clock))!=0){
		clk_put(d->clock);
		d->clock=NULL;
		return r;
	}
	if(d->clock&&(rate=clk_get_rate(d->clock))!=0&&rate<=UINT32_MAX)hz=(uint32_t)rate;
	if(of_read_u32(&dev->of,"clock-frequency",&dt_hz)==0&&dt_hz)hz=dt_hz;
	d->input_hz=hz;
	tree=of_node_get_fdt(&dev->of);
	d->broken_cd=variant->broken_cd||(tree&&fdt_getprop(tree,dev->of.node,"broken-cd",&len));
	spinlock_init(&d->state_lock);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail_clock;
	if((r=irq_register(irq,bcm2711_emmc2_irq,d,"bcm2711-emmc2"))!=0)goto fail_clock;
	d->irq=irq;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail_irq;
	if((r=bcm2711_emmc2_prepare(d))!=0)goto fail_irq;
	d->host=(mmc_host){
		.name=dev->id,
		.dev=dev,
		.ops=&bcm2711_emmc2_ops,
		.f_min=d->min_clock,
		.f_max=hz,
		.max_req_size=512U*0xffffU,
		.max_blk_size=512U,
		.max_blk_count=0xffffU,
		.bus_width=4,
	};
	if((r=mmc_add_host(&d->host))!=0)goto fail_irq;
	irq_enable(d->irq);
	dev_info(dev,"Broadcom iProc SDHCI at 0x%" FMT_H64 " (%u Hz, IRQ %u, PIO)",dev->res->real,hz,irq);
	return 0;
fail_irq:
	irq_unregister_handler(d->irq,bcm2711_emmc2_irq,d);
fail_clock:
	if(d->clock){
		clk_disable_unprepare(d->clock);
		clk_put(d->clock);
	}
	return r;
}

static of_match bcm2711_emmc2_of_match[]={
	{"brcm,bcm2835-sdhci",&bcm2835_sdhci},
	{"brcm,bcm2711-emmc2",&bcm2711_emmc2_variant_data},
	{"brcm,sdhci-iproc-cygnus",&iproc_sdhci_default},
	{"brcm,sdhci-iproc",&iproc_sdhci_default},
	{"brcm,bcm7211a0-sdhci",&iproc_sdhci_default},
	{NULL,NULL},
};

static driver bcm2711_emmc2_driver={
	.id="bcm2711-emmc2",
	.name="Broadcom iProc SDHCI",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bcm2711_emmc2),
	.probe=bcm2711_emmc2_probe,
	.of=bcm2711_emmc2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(bcm2711_emmc2_driver);
