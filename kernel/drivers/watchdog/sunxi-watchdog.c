/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun4i/sun6i watchdog. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/watchdog.h>

#define SUNXI_WDT_MAX_TIMEOUT 16U
#define SUNXI_WDT_MIN_TIMEOUT 1U
#define WDT_MODE_ENABLE BIT(0)
#define WDT_RELOAD (BIT(0)|(0x0a57U<<1))
#define WDT_TIMEOUT_MASK 0x0fU

typedef struct sunxi_wdt_regs sunxi_wdt_regs;
typedef struct sunxi_wdt sunxi_wdt;
struct sunxi_wdt_regs{
	uint8_t ctrl;
	uint8_t cfg;
	uint8_t mode;
	uint8_t timeout_shift;
	uint32_t reset_mask;
	uint32_t reset_value;
	uint32_t key;
};
struct sunxi_wdt{
	uint8_t*base;
	const sunxi_wdt_regs*regs;
	watchdog_device wdt;
};

static const uint8_t sunxi_timeout_code[17]={
	[1]=1,[2]=2,[3]=3,[4]=4,[5]=5,[6]=6,[8]=7,[10]=8,[12]=9,[14]=10,[16]=11,
};
static const sunxi_wdt_regs sun4i_regs={
	.ctrl=0,
	.cfg=4,
	.mode=4,
	.timeout_shift=3,
	.reset_mask=2,
	.reset_value=2,
};
static const sunxi_wdt_regs sun6i_regs={
	.ctrl=0x10,
	.cfg=0x14,
	.mode=0x18,
	.timeout_shift=4,
	.reset_mask=3,
	.reset_value=1,
};
static const sunxi_wdt_regs sun20i_regs={
	.ctrl=0x10,
	.cfg=0x14,
	.mode=0x18,
	.timeout_shift=4,
	.reset_mask=3,
	.reset_value=1,
	.key=0x16aa0000,
};
static const sunxi_wdt_regs sun55i_regs={
	.ctrl=0x0c,
	.cfg=0x10,
	.mode=0x14,
	.timeout_shift=4,
	.reset_mask=3,
	.reset_value=1,
	.key=0x16aa0000,
};

static inline uint32_t wdt_read(sunxi_wdt*d,unsigned off){
	return mmio_read32(d->base+off);
}
static inline void wdt_write(sunxi_wdt*d,unsigned off,uint32_t value){
	mmio_write32(d->base+off,value);
}
static unsigned sunxi_timeout_value(unsigned seconds){
	unsigned i;
	if(seconds>SUNXI_WDT_MAX_TIMEOUT)seconds=SUNXI_WDT_MAX_TIMEOUT;
	if(sunxi_timeout_code[seconds])return seconds;
	for(i=seconds;i<=SUNXI_WDT_MAX_TIMEOUT;i++)if(sunxi_timeout_code[i])return i;
	return SUNXI_WDT_MAX_TIMEOUT;
}

static unsigned sunxi_wdt_register_size(const sunxi_wdt_regs*regs){
	unsigned offset=MAX(regs->ctrl,MAX(regs->cfg,regs->mode));
	return offset+sizeof(uint32_t);
}

static int sunxi_wdt_ping(watchdog_device*wd){
	sunxi_wdt*d=container_of(wd,sunxi_wdt,wdt);
	wdt_write(d,d->regs->ctrl,WDT_RELOAD);
	return 0;
}
static int sunxi_wdt_set_timeout(watchdog_device*wd,uint32_t seconds){
	sunxi_wdt*d=container_of(wd,sunxi_wdt,wdt);
	uint32_t mode;
	seconds=sunxi_timeout_value(seconds);
	mode=wdt_read(d,d->regs->mode);
	mode&=~(WDT_TIMEOUT_MASK<<d->regs->timeout_shift);
	mode|=(uint32_t)sunxi_timeout_code[seconds]<<d->regs->timeout_shift;
	mode|=d->regs->key;
	wdt_write(d,d->regs->mode,mode);
	wd->timeout=seconds;
	return sunxi_wdt_ping(wd);
}
static int sunxi_wdt_start(watchdog_device*wd){
	sunxi_wdt*d=container_of(wd,sunxi_wdt,wdt);
	uint32_t value;
	int r;
	if((r=sunxi_wdt_set_timeout(wd,wd->timeout))!=0)return r;
	value=wdt_read(d,d->regs->cfg);
	value=(value&~d->regs->reset_mask)|d->regs->reset_value|d->regs->key;
	wdt_write(d,d->regs->cfg,value);
	value=wdt_read(d,d->regs->mode)|WDT_MODE_ENABLE|d->regs->key;
	wdt_write(d,d->regs->mode,value);
	return 0;
}
static int sunxi_wdt_stop(watchdog_device*wd){
	sunxi_wdt*d=container_of(wd,sunxi_wdt,wdt);
	wdt_write(d,d->regs->mode,d->regs->key);
	return 0;
}
static int sunxi_wdt_timeleft(watchdog_device*wd,uint32_t*seconds){
	if(!seconds)return EINVAL;
	*seconds=wd->timeout;
	return 0;
}
static const watchdog_ops sunxi_wdt_ops={
	.start=sunxi_wdt_start,
	.stop=sunxi_wdt_stop,
	.ping=sunxi_wdt_ping,
	.set_timeout=sunxi_wdt_set_timeout,
	.get_timeleft=sunxi_wdt_timeleft,
};

static int sunxi_wdt_probe(device*dev){
	sunxi_wdt*d;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->res))RET(ENODEV);
	d->regs=dev->of.match?(sunxi_wdt_regs*)dev->of.match->data:NULL;
	if(!d->regs||dev->res->length<sunxi_wdt_register_size(d->regs))RET(ENODEV);
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->wdt=(watchdog_device){
		.name=dev->id,
		.dev=dev,
		.ops=&sunxi_wdt_ops,
		.timeout=SUNXI_WDT_MAX_TIMEOUT,
		.min_timeout=SUNXI_WDT_MIN_TIMEOUT,
		.max_timeout=SUNXI_WDT_MAX_TIMEOUT,
	};
	sunxi_wdt_stop(&d->wdt);
	if((r=watchdog_register(&d->wdt))!=0)return r;
	dev_info(dev,"Allwinner watchdog (timeout %u seconds)",d->wdt.timeout);
	return 0;
}

static int sunxi_wdt_remove(device*dev){
	sunxi_wdt*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d))RET(EINVAL);
	if(!d->wdt.registered)return 0;
	if(d->wdt.running&&(r=watchdog_stop(&d->wdt))!=0)return r;
	return watchdog_unregister(&d->wdt);
}

static of_match sunxi_wdt_of_match[]={
	{"allwinner,sun4i-a10-wdt",&sun4i_regs},
	{"allwinner,sun6i-a31-wdt",&sun6i_regs},
	{"allwinner,sun50i-h616-wdt",&sun6i_regs},
	{"allwinner,sun20i-d1-wdt",&sun20i_regs},
	{"allwinner,sun55i-a523-wdt",&sun55i_regs},
	{NULL,NULL},
};
static driver sunxi_wdt_driver={
	.id="sunxi-wdt",
	.name="Allwinner sunxi watchdog",
	.type=DRIVER_WATCHDOG,
	.data_size=sizeof(sunxi_wdt),
	.probe=sunxi_wdt_probe,
	.remove=sunxi_wdt_remove,
	.of=sunxi_wdt_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(sunxi_wdt_driver);
