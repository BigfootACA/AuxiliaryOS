/* Synopsys DesignWare watchdog timer. */

#define TAG "dw-wdt"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/watchdog.h>

#define DW_WDT_CR       0x00U
#define DW_WDT_TORR     0x04U
#define DW_WDT_CCVR     0x08U
#define DW_WDT_CRR      0x0cU
#define DW_WDT_PARAMS1  0xf4U
#define DW_WDT_CR_EN    BIT(0)
#define DW_WDT_CR_RMOD  BIT(1)
#define DW_WDT_USE_FIX_TOP BIT(6)
#define DW_WDT_RESTART  0x76U
#define DW_WDT_TOPS     16U

typedef struct dw_wdt_timeout{
	uint32_t code;
	uint64_t cycles;
}dw_wdt_timeout;

typedef struct dw_wdt{
	device*dev;
	uint8_t*base;
	clk*tclk;
	clk*pclk;
	reset_control*reset;
	uint64_t rate;
	dw_wdt_timeout tops[DW_WDT_TOPS];
	watchdog_device watchdog;
}dw_wdt;

static uint32_t dw_read(dw_wdt*data,unsigned offset){
	return mmio_read32(data->base+offset);
}

static void dw_write(dw_wdt*data,unsigned offset,uint32_t value){
	mmio_write32(data->base+offset,value);
}

static void dw_sort_tops(dw_wdt*data,const uint32_t*cycles){
	for(unsigned i=0;i<DW_WDT_TOPS;i++){
		dw_wdt_timeout current={.code=i,.cycles=cycles[i]};
		unsigned place=i;
		while(place&&data->tops[place-1U].cycles>current.cycles){
			data->tops[place]=data->tops[place-1U];
			place--;
		}
		data->tops[place]=current;
	}
}

static int dw_init_tops(dw_wdt*data){
	uint32_t cycles[DW_WDT_TOPS];
	int count=of_count_u32(&data->dev->of,"snps,watchdog-tops");
	if(!(dw_read(data,DW_WDT_PARAMS1)&DW_WDT_USE_FIX_TOP)&&count==(int)DW_WDT_TOPS){
		for(unsigned i=0;i<DW_WDT_TOPS;i++)
			if(of_read_u32_index(&data->dev->of,"snps,watchdog-tops",(int)i,&cycles[i])!=0||!cycles[i])return EINVAL;
	}else for(unsigned i=0;i<DW_WDT_TOPS;i++)cycles[i]=BIT(16U+i);
	dw_sort_tops(data,cycles);
	return data->tops[DW_WDT_TOPS-1U].cycles<data->rate?ERANGE:0;
}

static unsigned dw_timeout_seconds(dw_wdt*data,unsigned index){
	uint64_t seconds=(data->tops[index].cycles+data->rate-1U)/data->rate;
	return seconds>UINT_MAX?UINT_MAX:(unsigned)seconds;
}

static unsigned dw_find_top(dw_wdt*data,uint32_t seconds){
	for(unsigned i=0;i<DW_WDT_TOPS;i++)
		if(dw_timeout_seconds(data,i)>=seconds)return i;
	return DW_WDT_TOPS-1U;
}

static int dw_ping(watchdog_device*watchdog){
	dw_wdt*data=container_of(watchdog,dw_wdt,watchdog);
	dw_write(data,DW_WDT_CRR,DW_WDT_RESTART);
	return 0;
}

static int dw_set_timeout(watchdog_device*watchdog,uint32_t seconds){
	dw_wdt*data=container_of(watchdog,dw_wdt,watchdog);
	unsigned index=dw_find_top(data,seconds);
	uint32_t code=data->tops[index].code&0xfU;
	dw_write(data,DW_WDT_TORR,code|(code<<4));
	if(dw_read(data,DW_WDT_CR)&DW_WDT_CR_EN)return dw_ping(watchdog);
	return 0;
}

static int dw_start(watchdog_device*watchdog){
	dw_wdt*data=container_of(watchdog,dw_wdt,watchdog);
	uint32_t control;
	int r;
	if((r=dw_set_timeout(watchdog,watchdog->timeout))!=0)return r;
	dw_ping(watchdog);
	control=dw_read(data,DW_WDT_CR);
	control=(control&~DW_WDT_CR_RMOD)|DW_WDT_CR_EN;
	dw_write(data,DW_WDT_CR,control);
	return 0;
}

static int dw_stop(watchdog_device*watchdog){
	dw_wdt*data=container_of(watchdog,dw_wdt,watchdog);
	if(!data->reset)return EBUSY;
	return reset_control_reset(data->reset);
}

static int dw_timeleft(watchdog_device*watchdog,uint32_t*seconds){
	dw_wdt*data=container_of(watchdog,dw_wdt,watchdog);
	uint64_t value;
	if(!seconds||!data->rate)return EINVAL;
	value=dw_read(data,DW_WDT_CCVR);
	*seconds=(uint32_t)MIN(value/data->rate,(uint64_t)UINT32_MAX);
	return 0;
}

static const watchdog_ops dw_ops={
	.start=dw_start,
	.stop=dw_stop,
	.ping=dw_ping,
	.set_timeout=dw_set_timeout,
	.get_timeleft=dw_timeleft,
};

static void dw_cleanup(dw_wdt*data){
	if(!data)return;
	reset_control_put(data->reset),data->reset=NULL;
	if(data->pclk)clk_disable_unprepare(data->pclk);
	clk_put(data->pclk),data->pclk=NULL;
	if(data->tclk)clk_disable_unprepare(data->tclk);
	clk_put(data->tclk),data->tclk=NULL;
}

static int dw_wdt_probe(device*dev){
	dw_wdt*data;
	uint32_t timeout=30;
	bool running;
	int r;
	if(unlikely(!dev||!(data=dev->data)||!dev->res||dev->res->length<0x100U))return ENODEV;
	data->dev=dev,data->base=(uint8_t*)(uintptr_t)dev->res->base;
	data->tclk=clk_get(dev,"tclk");
	if(!data->tclk){
		if(errno!=ENOENT&&errno!=ENODEV)return errno?:EPROBE_DEFER;
		data->tclk=clk_get_index(dev,0);
		if(!data->tclk)return errno?:EPROBE_DEFER;
	}
	if((r=clk_prepare_enable(data->tclk))!=0)goto fail;
	if(!(data->rate=clk_get_rate(data->tclk))){
		r=errno?:EINVAL;
		goto fail;
	}
	data->pclk=clk_get_optional(dev,"pclk");
	if(!data->pclk&&errno){
		r=errno;
		goto fail;
	}
	if(data->pclk&&(r=clk_prepare_enable(data->pclk))!=0)goto fail;
	data->reset=reset_control_get_optional(dev,NULL);
	if(!data->reset&&errno){
		r=errno;
		goto fail;
	}
	if(data->reset&&(r=reset_control_deassert(data->reset))!=0)goto fail;
	if((r=dw_init_tops(data))!=0)goto fail;
	if(of_read_u32(&dev->of,"timeout-sec",&timeout))timeout=30;
	running=!!(dw_read(data,DW_WDT_CR)&DW_WDT_CR_EN);
	data->watchdog=(watchdog_device){
		.name=dev->id,
		.dev=dev,
		.ops=&dw_ops,
		.min_timeout=MAX(1U,dw_timeout_seconds(data,0)),
		.max_timeout=dw_timeout_seconds(data,DW_WDT_TOPS-1U),
		.options=data->reset?0:WDOG_NO_WAY_OUT,
	};
	data->watchdog.timeout=MIN(MAX(timeout,data->watchdog.min_timeout),data->watchdog.max_timeout);
	// the supervisor owns the registers once registered
	if(running)data->watchdog.options|=WDOG_ACTIVE;
	else (void)dw_set_timeout(&data->watchdog,data->watchdog.timeout);
	if((r=watchdog_register(&data->watchdog))!=0)goto fail;
	dev_info(
		dev,
		"DesignWare watchdog at %"FMT_U64" Hz (%u..%u seconds)%s",
		data->rate,data->watchdog.min_timeout,data->watchdog.max_timeout,running?", already running":""
	);
	return 0;
fail:
	dw_cleanup(data);
	return r;
}

static of_match dw_wdt_matches[]={
	{"snps,dw-wdt",NULL},{NULL,NULL},
};

static driver dw_wdt_driver={
	.id="dw-wdt",
	.name="Synopsys DesignWare watchdog",
	.type=DRIVER_WATCHDOG,
	.data_size=sizeof(dw_wdt),
	.probe=dw_wdt_probe,
	.of=dw_wdt_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(dw_wdt_driver);
