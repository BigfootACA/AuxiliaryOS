/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom VC4 MIPI-DSI host, adapted from Linux vc4_dsi.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/soc/clock.h>
#include<platform.h>
#include"vc4.h"

#define DSI_CTRL          0x00
#define DSI_TXPKT1C       0x04
#define DSI_TXPKT1H       0x08
#define DSI0_RXPKT1H      0x0c
#define DSI1_RXPKT1H      0x14
#define DSI0_CMD_FIFO     0x14
#define DSI1_CMD_FIFO     0x1c
#define DSI0_INT_STAT     0x24
#define DSI0_INT_EN       0x28
#define DSI1_INT_STAT     0x30
#define DSI1_INT_EN       0x34
#define DSI_CMD_EN        BIT(0)
#define DSI_CMD_LONG      BIT(2)
#define DSI_CMD_LP        BIT(3)
#define DSI_CMD_RX        BIT(4)
#define DSI0_DONE         (3U<<23)
#define DSI1_DONE         BIT(1)
#define DSI0_ERROR        (0xfU<<7)
#define DSI1_ERROR        (0xfU<<10)
#define DSI_CMD_FIFO_BYTES 60U

typedef struct vc4_dsi_variant{
	unsigned port;
	unsigned max_lanes;
}vc4_dsi_variant;

typedef struct vc4_dsi{
	device*dev;
	uint8_t*base;
	clk*phy_clock;
	clk*escape_clock;
	clk*pixel_clock;
	spinlock lock;
	completion complete;
	unsigned irq;
	unsigned port;
	unsigned max_lanes;
	unsigned lanes;
	uint32_t format;
	uint32_t mode_flags;
	int result;
	bool active;
	display_mipi_dsi_host host;
}vc4_dsi;

static inline uint32_t dsi_read(vc4_dsi*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void dsi_write(vc4_dsi*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

static unsigned vc4_dsi_int_stat(vc4_dsi*d){
	return d->port?DSI1_INT_STAT:DSI0_INT_STAT;
}

static unsigned vc4_dsi_int_en(vc4_dsi*d){
	return d->port?DSI1_INT_EN:DSI0_INT_EN;
}

static bool vc4_dsi_irq(unsigned irq,void*arg){
	vc4_dsi*d=arg;
	uint32_t status,done,error;
	bool wake=false;
	(void)irq;
	if(unlikely(!d))return false;
	status=dsi_read(d,vc4_dsi_int_stat(d));
	if(!status)return false;
	dsi_write(d,vc4_dsi_int_stat(d),status);
	done=d->port?DSI1_DONE:DSI0_DONE;
	error=d->port?DSI1_ERROR:DSI0_ERROR;
	spinlock_lock(&d->lock);
	if(d->active&&(status&(done|error))){
		d->result=(status&error)?EIO:0;
		d->active=false;
		wake=true;
	}
	spinlock_unlock(&d->lock);
	if(wake)complete(&d->complete);
	return true;
}

static int vc4_dsi_attach(display_mipi_dsi_host*host,unsigned lanes,uint32_t format,uint32_t mode_flags){
	vc4_dsi*d=host?host->private:NULL;
	int r;
	if(unlikely(!d||!lanes||lanes>d->max_lanes))RET(EINVAL);
	if(d->lanes)RET(EBUSY);
	if((r=clk_prepare_enable(d->phy_clock))!=0)return r;
	if((r=clk_prepare_enable(d->escape_clock))!=0)goto fail_phy;
	if((r=clk_prepare_enable(d->pixel_clock))!=0)goto fail_escape;
	d->lanes=lanes;
	d->format=format;
	d->mode_flags=mode_flags;
	dsi_write(d,DSI_CTRL,BIT(0));
	return 0;
fail_escape:
	clk_disable_unprepare(d->escape_clock);
fail_phy:
	clk_disable_unprepare(d->phy_clock);
	return r;
}

static void vc4_dsi_detach(display_mipi_dsi_host*host){
	vc4_dsi*d=host?host->private:NULL;
	if(!d||!d->lanes)return;
	dsi_write(d,DSI_CTRL,0);
	d->lanes=0;
	clk_disable_unprepare(d->pixel_clock);
	clk_disable_unprepare(d->escape_clock);
	clk_disable_unprepare(d->phy_clock);
}

static int vc4_dsi_transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
			    const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	vc4_dsi *d = host ? host->private : NULL;
	const uint8_t *bytes = tx;
	uint8_t *out = rx;
	uint32_t word, header, control, status, done, error;
	uintn_t flags;
	unsigned fifo;
	int r;
	if (unlikely(!d || !d->lanes || channel > 3 || tx_len > DSI_CMD_FIFO_BYTES || rx_len > 2 ||
		     (!tx && tx_len) || (!rx && rx_len)))
		return -EINVAL;
	flags = spinlock_lock_irqsave(&d->lock);
	if (d->active) {
		spinlock_unlock_irqrestore(&d->lock, flags);
		return -EBUSY;
	}
	completion_reinit(&d->complete);
	d->active = true;
	d->result = 0;
	fifo = d->port ? DSI1_CMD_FIFO : DSI0_CMD_FIFO;
	for (size_t at = 0; at < tx_len; at += 4) {
		word = 0;
		for (size_t i = 0; i < 4 && at + i < tx_len; i++)
			word |= (uint32_t)bytes[at + i] << (8 * i);
		dsi_write(d, fifo, word);
	}
	header = (uint32_t)type | ((uint32_t)channel << 6) | ((uint32_t)tx_len << 8) |
		 ((uint32_t)tx_len << 24);
	dsi_write(d, DSI_TXPKT1H, header);
	control = DSI_CMD_EN | (tx_len > 2 ? DSI_CMD_LONG : 0) |
		  (d->mode_flags & MIPI_DSI_MODE_LPM ? DSI_CMD_LP : 0) | (rx_len ? DSI_CMD_RX : 0);
	dsi_write(d, DSI_TXPKT1C, control);
	spinlock_unlock_irqrestore(&d->lock, flags);
	if (sched_is_enabled() && timer_is_initialized() && irq_enabled())
		r = wait_for_completion_timeout(&d->complete, 100);
	else {
		done = d->port ? DSI1_DONE : DSI0_DONE;
		error = d->port ? DSI1_ERROR : DSI0_ERROR;
		r = ETIMEDOUT;
		for (unsigned int timeout = 1000000; timeout; timeout--) {
			status = dsi_read(d, vc4_dsi_int_stat(d));
			if (status & (done | error)) {
				dsi_write(d, vc4_dsi_int_stat(d), status);
				r = (status & error) ? EIO : 0;
				break;
			}
			cpu_relax();
		}
	}
	flags = spinlock_lock_irqsave(&d->lock);
	if (!r)
		r = d->result;
	d->active = false;
	if (!r && rx_len) {
		word = dsi_read(d, d->port ? DSI1_RXPKT1H : DSI0_RXPKT1H);
		for (size_t i = 0; i < rx_len; i++)
			out[i] = (uint8_t)(word >> (8 * (i + 1)));
	}
	spinlock_unlock_irqrestore(&d->lock, flags);
	return r ? -r : (int)(rx_len ?: tx_len);
}

static const display_mipi_dsi_host_ops vc4_dsi_host_ops={
	.attach=vc4_dsi_attach,
	.detach=vc4_dsi_detach,
	.transfer=vc4_dsi_transfer,
};

static int vc4_dsi_probe(device*dev){
	const vc4_dsi_variant*variant;
	vc4_dsi*d;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match))RET(ENODEV);
	variant=dev->of.match->data;
	if(unlikely(!variant||!dev->res||dev->res->length<0x78))RET(ENODEV);
	d->dev=dev;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->port=variant->port;
	d->max_lanes=variant->max_lanes;
	d->phy_clock=clk_get(dev,"phy");
	d->escape_clock=clk_get(dev,"escape");
	d->pixel_clock=clk_get(dev,"pixel");
	if(!d->phy_clock||!d->escape_clock||!d->pixel_clock)
		RET(errno?:EPROBE_DEFER);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	spinlock_init(&d->lock);
	completion_init(&d->complete,"vc4-dsi");
	if((r=irq_register(irq,vc4_dsi_irq,d,"vc4-dsi"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	d->irq=irq;
	dsi_write(d,vc4_dsi_int_stat(d),UINT32_MAX);
	dsi_write(d,vc4_dsi_int_en(d),(d->port?DSI1_DONE:DSI0_DONE)|(d->port?DSI1_ERROR:DSI0_ERROR));
	irq_enable(irq);
	d->host=(display_mipi_dsi_host){
		.dev=dev,
		.ops=&vc4_dsi_host_ops,
		.private=d,
	};
	CHKRET(display_mipi_dsi_host_register(&d->host));
	dev_info(
		dev,"VC4 DSI%u host, %u lanes, IRQ %u",
		d->port,d->max_lanes,irq
	);
	return 0;
}

static const vc4_dsi_variant vc4_dsi0={0,2};
static const vc4_dsi_variant vc4_dsi1={1,4};

static const of_match vc4_dsi_of_match[]={
	{"brcm,bcm2835-dsi0",&vc4_dsi0},
	{"brcm,bcm2711-dsi1",&vc4_dsi1},
	{"brcm,bcm2835-dsi1",&vc4_dsi1},
	{NULL,NULL},
};

static driver vc4_dsi_driver={
	.id="vc4-dsi",
	.name="Broadcom VC4 MIPI-DSI",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(vc4_dsi),
	.probe=vc4_dsi_probe,
	.of=(of_match*)vc4_dsi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(vc4_dsi_driver);
