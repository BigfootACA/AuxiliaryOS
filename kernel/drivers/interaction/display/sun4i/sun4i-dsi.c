/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner sun6i MIPI-DSI host, adapted from Linux sun6i_mipi_dsi.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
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
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>

#define DSI_CTL          0x000
#define DSI_BASIC_CTL0   0x010
#define DSI_TRANS_START  0x060
#define DSI_CMD_CTL      0x200
#define DSI_CMD_RX(n)    (0x240U+(n)*4U)
#define DSI_CMD_TX(n)    (0x300U+(n)*4U)
#define DSI_CTL_ENABLE   BIT(0)
#define DSI_INST_START   BIT(0)
#define DSI_ECC_ENABLE   BIT(16)
#define DSI_CRC_ENABLE   BIT(17)
#define DSI_RX_OVERFLOW  BIT(26)
#define DSI_RX_FLAG      BIT(25)
#define DSI_TX_FLAG      BIT(9)
#define DSI_MAX_PAYLOAD  1020U

typedef struct sun6i_dsi_variant{
	bool has_module_clock;
	bool set_module_clock;
	const char*name;
}sun6i_dsi_variant;

typedef struct sun6i_dsi{
	device*dev;
	uint8_t*base;
	clk*bus;
	clk*mod;
	reset_control*reset;
	unsigned irq;
	spinlock lock;
	completion complete;
	int result;
	bool active;
	unsigned lanes;
	uint32_t format;
	uint32_t mode_flags;
	display_mipi_dsi_host host;
	const sun6i_dsi_variant*variant;
}sun6i_dsi;

static inline uint32_t dsi_read(sun6i_dsi*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void dsi_write(sun6i_dsi*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

static int sun6i_dsi_attach(
	display_mipi_dsi_host*host,unsigned lanes,uint32_t format,uint32_t mode_flags
){
	sun6i_dsi*d=host?host->private:NULL;
	if(unlikely(!d||lanes<1||lanes>4))RET(EINVAL);
	if(d->lanes)RET(EBUSY);
	d->lanes=lanes,d->format=format,d->mode_flags=mode_flags;
	dsi_write(d,DSI_CTL,DSI_CTL_ENABLE);
	dsi_write(d,DSI_BASIC_CTL0,DSI_ECC_ENABLE|DSI_CRC_ENABLE);
	dsi_write(d,DSI_TRANS_START,10);
	return 0;
}

static void sun6i_dsi_detach(display_mipi_dsi_host*host){
	sun6i_dsi*d=host?host->private:NULL;
	if(!d)return;
	dsi_write(d,DSI_CTL,0),d->lanes=0;
}

static bool sun6i_dsi_irq(unsigned irq,void*arg){
	sun6i_dsi*d=arg;
	uint32_t status;
	bool wake=false;
	(void)irq;
	if(unlikely(!d))return false;
	spinlock_lock(&d->lock);
	status=dsi_read(d,DSI_CMD_CTL);
	if(!(status&(DSI_TX_FLAG|DSI_RX_FLAG|DSI_RX_OVERFLOW))){
		spinlock_unlock(&d->lock);
		return false;
	}
	if(d->active){
		d->result=(status&DSI_RX_OVERFLOW)?EOVERFLOW:0;
		d->active=false,wake=true;
	}
	dsi_write(d,DSI_CMD_CTL,status&(DSI_TX_FLAG|DSI_RX_FLAG|DSI_RX_OVERFLOW));
	spinlock_unlock(&d->lock);
	if(wake)complete(&d->complete);
	return true;
}

static int sun6i_dsi_transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
			      const void *tx, size_t tx_len, void *rx, size_t rx_len)
{
	sun6i_dsi *d = host ? host->private : NULL;
	const uint8_t *bytes = tx;
	uint8_t *out = rx;
	uint32_t header, word, status;
	uintn_t flags;
	int r = 0;
	bool finished = false;
	bool invalid = !d || channel > 3 || tx_len > DSI_MAX_PAYLOAD || rx_len > DSI_MAX_PAYLOAD;

	invalid |= (!tx && tx_len) || (!rx && rx_len) || (!d || !d->lanes);
	if (unlikely(invalid))
		return -EINVAL;
	flags = spinlock_lock_irqsave(&d->lock);
	if (d->active) {
		spinlock_unlock_irqrestore(&d->lock, flags);
		return -EBUSY;
	}
	completion_reinit(&d->complete);
	d->active = true;
	d->result = 0;
	dsi_write(d, DSI_CMD_CTL, DSI_TX_FLAG | DSI_RX_FLAG | DSI_RX_OVERFLOW);
	header = (uint32_t)type | ((uint32_t)channel << 6) | ((uint32_t)tx_len << 8);
	dsi_write(d, DSI_CMD_TX(0), header);
	for (size_t at = 0; at < tx_len; at += 4) {
		word = 0;
		for (size_t i = 0; i < 4 && at + i < tx_len; i++)
			word |= (uint32_t)bytes[at + i] << (8 * i);
		dsi_write(d, DSI_CMD_TX(1 + at / 4), word);
	}
	dsi_write(d, DSI_CMD_CTL, (uint32_t)(tx_len + 3));
	dsi_write(d, DSI_BASIC_CTL0, dsi_read(d, DSI_BASIC_CTL0) | DSI_INST_START);
	spinlock_unlock_irqrestore(&d->lock, flags);
	if (sched_is_enabled() && timer_is_initialized() && irq_enabled()) {
		r = wait_for_completion_timeout(&d->complete, 100);
	} else {
		unsigned int timeout = 1000000;

		while (timeout--) {
			status = dsi_read(d, DSI_CMD_CTL);
			if (status & (DSI_TX_FLAG | DSI_RX_FLAG | DSI_RX_OVERFLOW)) {
				dsi_write(d, DSI_CMD_CTL,
					  status & (DSI_TX_FLAG | DSI_RX_FLAG | DSI_RX_OVERFLOW));
				finished = true;
				break;
			}
			cpu_relax();
		}
		if (!finished)
			r = ETIMEDOUT;
		else if (status & DSI_RX_OVERFLOW)
			r = EOVERFLOW;
	}
	flags = spinlock_lock_irqsave(&d->lock);
	if (!r)
		r = d->result;
	d->active = false;
	if (!r && rx_len)
		for (size_t at = 0; at < rx_len; at += 4) {
			word = dsi_read(d, DSI_CMD_RX(at / 4));
			for (size_t i = 0; i < 4 && at + i < rx_len; i++)
				out[at + i] = (uint8_t)(word >> (8 * i));
		}
	spinlock_unlock_irqrestore(&d->lock, flags);
	return r ? -r : (int)(rx_len ?: tx_len);
}

static const display_mipi_dsi_host_ops sun6i_dsi_host_ops={
	.attach=sun6i_dsi_attach,
	.detach=sun6i_dsi_detach,
	.transfer=sun6i_dsi_transfer,
};

static int sun6i_dsi_probe(device*dev){
	const sun6i_dsi_variant*variant;
	sun6i_dsi*d;
	irq_type type;
	unsigned irq;
	int r;
	bool invalid=!dev||!(d=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x700;
	if(unlikely(invalid))RET(ENODEV);
	d->dev=dev,d->base=(uint8_t*)(uintptr_t)dev->res->base,d->variant=variant;
	d->bus=clk_get(dev,"bus");
	if(variant->has_module_clock)d->mod=clk_get(dev,"mod");
	if(!d->bus||(variant->has_module_clock&&!d->mod))RET(errno?:EPROBE_DEFER);
	d->reset=reset_control_get_optional(dev,NULL);
	if(!d->reset&&errno)RET(errno);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if(d->reset)CHKRET(reset_control_deassert(d->reset));
	CHKRET(clk_prepare_enable(d->bus));
	if(d->mod){
		if(variant->set_module_clock)(void)clk_set_rate(d->mod,297000000);
		CHKRET(clk_prepare_enable(d->mod));
	}
	spinlock_init(&d->lock),completion_init(&d->complete,"sun6i-dsi");
	if((r=irq_register(irq,sun6i_dsi_irq,d,"sun6i-dsi"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	d->irq=irq,irq_enable(irq);
	d->host=(display_mipi_dsi_host){
		.dev=dev,
		.ops=&sun6i_dsi_host_ops,
		.private=d,
	};
	CHKRET(display_mipi_dsi_host_register(&d->host));
	dev_info(dev,"%s MIPI-DSI host on IRQ %u",variant->name,irq);
	return 0;
}

static const sun6i_dsi_variant sun6i_a31_dsi={.has_module_clock=true,.set_module_clock=true,.name="A31"};
static const sun6i_dsi_variant sun50i_a64_dsi={.name="A64"};
static const sun6i_dsi_variant sun50i_a100_dsi={.has_module_clock=true,.name="A100"};

static const of_match sun6i_dsi_of_match[]={
	{"allwinner,sun6i-a31-mipi-dsi",&sun6i_a31_dsi},
	{"allwinner,sun50i-a64-mipi-dsi",&sun50i_a64_dsi},
	{"allwinner,sun50i-a100-mipi-dsi",&sun50i_a100_dsi},
	{NULL,NULL},
};

static driver sun6i_dsi_driver={
	.id="sun6i-mipi-dsi",
	.name="Allwinner MIPI-DSI",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun6i_dsi),
	.probe=sun6i_dsi_probe,
	.of=(of_match*)sun6i_dsi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun6i_dsi_driver);
