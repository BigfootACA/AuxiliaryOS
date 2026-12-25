/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip SAR ADC, based on Linux drivers/iio/adc/rockchip_saradc.c. */

#define TAG "rockchip-saradc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/sensors/sensor.h>

#define SARADC_DATA             0x00U
#define SARADC_CTRL             0x08U
#define SARADC_CTRL_IRQ_STATUS  BIT(6)
#define SARADC_CTRL_IRQ_ENABLE  BIT(5)
#define SARADC_CTRL_POWER       BIT(3)
#define SARADC_CTRL_CHANNEL     0x7U
#define SARADC_DLY_PU_SOC       0x0cU

#define SARADC2_CONV_CON        0x000U
#define SARADC2_T_PD_SOC        0x004U
#define SARADC2_T_DAS_SOC       0x00cU
#define SARADC2_END_INT_EN      0x104U
#define SARADC2_END_INT_ST      0x110U
#define SARADC2_DATA_BASE       0x120U
#define SARADC2_EN_END_INT      BIT(0)
#define SARADC2_START           BIT(4)
#define SARADC2_SINGLE_MODE     BIT(5)
#define SARADC2_CHANNEL_MASK    0x0fU
#define SARADC_TIMEOUT_US       100000U

typedef enum saradc_version{SARADC_V1,SARADC_V2}saradc_version;
typedef struct saradc_data{
	uint8_t channels;
	uint8_t resolution;
	uint32_t clock_rate;
	saradc_version version;
}saradc_data;

typedef struct rockchip_saradc{
	device*dev;
	uint8_t*base;
	const saradc_data*variant;
	clk*clock;
	clk*pclk;
	reset_control*reset;
	regulator*vref;
	regulator_notifier notifier;
	mutex lock;
	spinlock reference_lock;
	uint32_t reference_uv;
	struct sensor_device sensor;
	struct sensor_channel_spec sensor_channels[8];
	bool vref_on;
	bool clock_on;
	bool pclk_on;
}rockchip_saradc;

static inline uint32_t saradc_read(rockchip_saradc*adc,unsigned offset){
	return mmio_read32(adc->base+offset);
}
static inline void saradc_write(rockchip_saradc*adc,unsigned offset,uint32_t v){
	mmio_write32(adc->base+offset,v);
}

static int saradc_reset(rockchip_saradc*adc){
	int r;
	if(!adc->reset)return 0;
	if((r=reset_control_assert(adc->reset))!=0)return r;
	usleep(15);
	return reset_control_deassert(adc->reset);
}

static int saradc_poll(rockchip_saradc*adc,unsigned reg,uint32_t done){
	for(unsigned i=0;i<SARADC_TIMEOUT_US;i++){
		if(saradc_read(adc,reg)&done)return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

static int saradc_convert_v1(
	rockchip_saradc*adc,unsigned channel,uint32_t*value
){
	int r;
	saradc_write(adc,SARADC_DLY_PU_SOC,8U);
	saradc_write(adc,SARADC_CTRL,SARADC_CTRL_POWER|SARADC_CTRL_IRQ_ENABLE|(channel&SARADC_CTRL_CHANNEL));
	r=saradc_poll(adc,SARADC_CTRL,SARADC_CTRL_IRQ_STATUS);
	if(!r)*value=saradc_read(adc,SARADC_DATA);
	saradc_write(adc,SARADC_CTRL,0);
	return r;
}

static int saradc_convert_v2(
	rockchip_saradc*adc,unsigned channel,uint32_t*value
){
	uint32_t control,mask;
	int r;
	if((r=saradc_reset(adc))!=0)return r;
	saradc_write(adc,SARADC2_T_DAS_SOC,0x0cU);
	saradc_write(adc,SARADC2_T_PD_SOC,0x20U);
	saradc_write(adc,SARADC2_END_INT_EN,(SARADC2_EN_END_INT<<16)|SARADC2_EN_END_INT);
	mask=SARADC2_START|SARADC2_SINGLE_MODE|SARADC2_CHANNEL_MASK;
	control=SARADC2_START|SARADC2_SINGLE_MODE|
		(channel&SARADC2_CHANNEL_MASK)|(mask<<16);
	saradc_write(adc,SARADC2_CONV_CON,control);
	if((r=saradc_poll(adc,SARADC2_END_INT_ST,SARADC2_EN_END_INT))!=0)
		return r;
	saradc_write(adc,SARADC2_END_INT_ST,SARADC2_EN_END_INT);
	*value=saradc_read(adc,SARADC2_DATA_BASE+channel*4U);
	return 0;
}

static int saradc_read_raw(rockchip_saradc*adc,unsigned channel,uint32_t*value){
	uint32_t mask;
	int r;
	if(unlikely(!adc||!value||channel>=adc->variant->channels))return EINVAL;
	if((r=mutex_lock(&adc->lock))!=0)return r;
	if(adc->variant->version==SARADC_V2)
		r=saradc_convert_v2(adc,channel,value);
	else r=saradc_convert_v1(adc,channel,value);
	if(!r){
		mask=adc->variant->resolution==32?UINT32_MAX:
			(uint32_t)((UINT64_C(1)<<adc->variant->resolution)-1U);
		*value&=mask;
	}
	mutex_unlock(&adc->lock);
	return r;
}

static int saradc_sensor_read(struct sensor_device*sensor,unsigned int channel,int64_t*value){
	rockchip_saradc*adc=sensor?sensor->private:NULL;
	uint32_t raw;
	int r;
	if(!adc||!value||channel>=adc->variant->channels)return EINVAL;
	if((r=saradc_read_raw(adc,channel,&raw))!=0)return r;
	*value=raw;
	return 0;
}

static const struct sensor_ops saradc_sensor_ops={.read=saradc_sensor_read};

static int saradc_voltage_notify(
	regulator*reg,unsigned event,const regulator_voltage_change*change,void*arg
){
	rockchip_saradc*adc=arg;
	(void)reg;
	if(event==REGULATOR_EVENT_VOLTAGE_CHANGE&&change&&change->new_uV>0){
		spinlock_lock(&adc->reference_lock);
		__atomic_store_n(&adc->reference_uv,(uint32_t)change->new_uV,__ATOMIC_RELAXED);
		for(unsigned i=0;i<adc->variant->channels;i++)
			sensor_scale_changed(&adc->sensor,i,(struct sensor_scale){
				change->new_uV,(1U<<adc->variant->resolution)-1U,
			});
		spinlock_unlock(&adc->reference_lock);
	}
	return 0;
}

static const saradc_data generic_data={3,10,1000000,SARADC_V1};
static const saradc_data rk3066_data={2,12,50000,SARADC_V1};
static const saradc_data rk3399_data={6,10,1000000,SARADC_V1};
static const saradc_data rk3528_data={4,10,1000000,SARADC_V2};
static const saradc_data rk3562_data={8,10,1000000,SARADC_V2};
static const saradc_data rk3568_data={8,10,1000000,SARADC_V1};
static const saradc_data rk3588_data={8,12,1000000,SARADC_V2};

static of_match saradc_matches[]={
	{"rockchip,saradc",&generic_data},
	{"rockchip,rk3066-tsadc",&rk3066_data},
	{"rockchip,rk3399-saradc",&rk3399_data},
	{"rockchip,px30-saradc",&rk3399_data},
	{"rockchip,rk3308-saradc",&rk3399_data},
	{"rockchip,rk3328-saradc",&rk3399_data},
	{"rockchip,rk3568-saradc",&rk3568_data},
	{"rockchip,rv1108-saradc",&rk3399_data},
	{"rockchip,rv1126-saradc",&rk3399_data},
	{"rockchip,rk3506-saradc",&rk3528_data},
	{"rockchip,rk3528-saradc",&rk3528_data},
	{"rockchip,rk3562-saradc",&rk3562_data},
	{"rockchip,rk3576-saradc",&rk3588_data},
	{"rockchip,rk3588-saradc",&rk3588_data},
	{NULL,NULL},
};

static void saradc_cleanup(rockchip_saradc*adc){
	if(!adc)return;
	if(adc->notifier.registered)regulator_unregister_notifier(&adc->notifier);
	sensor_device_unregister(&adc->sensor);
	if(adc->pclk_on)clk_disable_unprepare(adc->pclk);
	adc->pclk_on=false;
	clk_put(adc->pclk);
	adc->pclk=NULL;
	if(adc->clock_on)clk_disable_unprepare(adc->clock);
	adc->clock_on=false;
	clk_put(adc->clock);
	adc->clock=NULL;
	if(adc->vref_on)regulator_disable(adc->vref);
	adc->vref_on=false;
	regulator_put(adc->vref);
	adc->vref=NULL;
	reset_control_put(adc->reset);
	adc->reset=NULL;
}

static int saradc_probe(device*dev){
	rockchip_saradc*adc;
	int voltage,r;
	bool invalid=!dev||!(adc=dev->data)||!dev->res||dev->res->length<0x10U;
	if(!invalid)invalid=!dev->of.match||!dev->of.match->data;
	if(unlikely(invalid))RET(ENODEV);
	adc->dev=dev,adc->base=(uint8_t*)(uintptr_t)dev->res->base;
	adc->variant=(const saradc_data*)dev->of.match->data;
	if(adc->variant->version==SARADC_V2&&dev->res->length<SARADC2_DATA_BASE+(uint64_t)adc->variant->channels*4U)RET(ERANGE);
	mutex_init(&adc->lock,"rockchip-saradc");
	adc->reset=reset_control_get_optional(dev,"saradc-apb");
	if(!adc->reset&&errno)return errno;
	if((r=saradc_reset(adc))!=0)goto fail;
	adc->vref=regulator_get(dev,"vref");
	if(!adc->vref){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=regulator_enable(adc->vref))!=0)goto fail;
	adc->vref_on=true;
	voltage=regulator_get_voltage(adc->vref);
	if(voltage<1000){
		r=voltage<0?-voltage:EINVAL;
		goto fail;
	}
	adc->clock=clk_get(dev,"saradc");
	if(!adc->clock){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	adc->pclk=clk_get(dev,"apb_pclk");
	if(!adc->pclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(adc->pclk))!=0)goto fail;
	adc->pclk_on=true;
	if((r=clk_prepare_enable(adc->clock))!=0)goto fail;
	adc->clock_on=true;
	if((r=clk_set_rate(adc->clock,adc->variant->clock_rate))!=0)goto fail;
	adc->reference_uv=(uint32_t)voltage;
	spinlock_init(&adc->reference_lock);
	adc->notifier=(regulator_notifier){.notify=saradc_voltage_notify,.data=adc};
	for(unsigned i=0;i<adc->variant->channels;i++)
		adc->sensor_channels[i]=(struct sensor_channel_spec){
			.type=SENSOR_TYPE_VOLTAGE,.index=(uint16_t)i,.flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED,
			.scale={__atomic_load_n(&adc->reference_uv,__ATOMIC_RELAXED),(1U<<adc->variant->resolution)-1U},
		};
	adc->sensor=(struct sensor_device){
		.name=dev->id,.dev=dev,.ops=&saradc_sensor_ops,.channels=adc->sensor_channels,
		.nchannels=adc->variant->channels,.class=SENSOR_CLASS_ADC,.private=adc,
	};
	if((r=regulator_register_notifier(adc->vref,&adc->notifier))!=0)goto fail;
	if((r=sensor_device_register(&adc->sensor))!=0)goto fail;
	spinlock_lock(&adc->reference_lock);
	for(unsigned i=0;i<adc->variant->channels;i++)
		sensor_scale_changed(&adc->sensor,i,(struct sensor_scale){
			__atomic_load_n(&adc->reference_uv,__ATOMIC_RELAXED),(1U<<adc->variant->resolution)-1U,
		});
	spinlock_unlock(&adc->reference_lock);
	dev_info(
		dev,"Rockchip SARADC v%u (%u channels, %u-bit, %u uV reference)",adc->variant->version+1U,adc->variant->channels,
		adc->variant->resolution,adc->reference_uv
	);
	return 0;
fail:
	saradc_cleanup(adc);
	return r;
}

static int saradc_remove(device*dev){
	rockchip_saradc*adc=dev?dev->data:NULL;
	if(!adc)return EINVAL;
	saradc_cleanup(adc);
	return 0;
}

static driver saradc_driver={
	.id="rockchip-saradc",
	.name="Rockchip SAR ADC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_saradc),
	.probe=saradc_probe,
	.remove=saradc_remove,
	.of=saradc_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(saradc_driver);
