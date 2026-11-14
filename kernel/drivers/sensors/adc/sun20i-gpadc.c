/* SPDX-License-Identifier: GPL-2.0-only */
/* Allwinner D1/H616 general-purpose ADC. */

#define TAG "sun20i-gpadc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/sensors/sensor.h>

#define GPADC_CTRL                       0x04U
#define GPADC_CHANNEL_ENABLE             0x08U
#define GPADC_DATA_IRQ_ENABLE            0x28U
#define GPADC_DATA_IRQ_STATUS            0x38U
#define GPADC_CHANNEL_DATA(n)            (0x80U+(n)*4U)
#define GPADC_CTRL_AUTOCALIBRATE         BIT(23)
#define GPADC_CTRL_WORK_MODE_MASK        (3U<<18)
#define GPADC_CTRL_ADC_ENABLE            BIT(16)
#define GPADC_CHANNELS                   16U
#define GPADC_RESOLUTION                 12U
#define GPADC_REFERENCE_UV               1800000U
#define GPADC_CONVERSION_TIMEOUT_MS      10U

typedef struct sun20i_gpadc{
	device*dev;
	uint8_t*base;
	clk*clock;
	reset_control*reset;
	mutex lock;
	completion complete;
	struct sensor_device sensor;
	struct sensor_channel_spec sensor_channels[GPADC_CHANNELS];
	uint16_t channel_mask;
	int last_channel;
	unsigned irq;
	bool clock_on;
	bool reset_deasserted;
	bool irq_registered;
}sun20i_gpadc;

static int sun20i_gpadc_parse_channels(sun20i_gpadc*gpadc){
	fdt tree=device_get_fdt(gpadc->dev);
	of_node node;
	uint32_t channel;
	int child,count=0;
	if(!tree)return ENODEV;
	fdt_for_each_subnode(child,tree,gpadc->dev->of.node){
		bool invalid;
		node=(of_node){.fdt=gpadc->dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		invalid=of_read_u32(&node,"reg",&channel)!=0;
		if(!invalid)invalid=channel>=GPADC_CHANNELS||gpadc->channel_mask&BIT(channel);
		if(invalid)return EINVAL;
		gpadc->channel_mask|=(uint16_t)BIT(channel);
		count++;
	}
	/* Older H616 trees expose no channel children; retain all HW inputs. */
	if(!count)gpadc->channel_mask=UINT16_MAX;
	return 0;
}

static bool sun20i_gpadc_irq(unsigned irq,void*arg){
	sun20i_gpadc*gpadc=arg;
	uint32_t status;
	(void)irq;
	if(!gpadc||!gpadc->base)return false;
	status=mmio_read32(gpadc->base+GPADC_DATA_IRQ_STATUS);
	if(!status)return false;
	mmio_write32(gpadc->base+GPADC_DATA_IRQ_STATUS,status);
	/* A late completion after a timeout must not satisfy another channel. */
	if(gpadc->last_channel>=0&&(status&BIT((unsigned)gpadc->last_channel)))
		complete(&gpadc->complete);
	return true;
}

static int sun20i_gpadc_read_raw(
	sun20i_gpadc*gpadc,unsigned channel,uint32_t*value
){
	uint32_t control;
	int r;
	bool invalid=!gpadc||!value||channel>=GPADC_CHANNELS;
	if(!invalid)invalid=!(gpadc->channel_mask&BIT(channel));
	if(unlikely(invalid))return EINVAL;
	if((r=mutex_lock(&gpadc->lock))!=0)return r;
	completion_reinit(&gpadc->complete);
	if(gpadc->last_channel!=(int)channel){
		gpadc->last_channel=(int)channel;
		mmio_write32(gpadc->base+GPADC_CHANNEL_ENABLE,BIT(channel));
		mmio_write32(gpadc->base+GPADC_DATA_IRQ_ENABLE,BIT(channel));
	}
	/* Discard a conversion which completed after the preceding timeout. */
	mmio_write32(gpadc->base+GPADC_DATA_IRQ_STATUS,BIT(channel));
	control=mmio_read32(gpadc->base+GPADC_CTRL)|GPADC_CTRL_ADC_ENABLE;
	mmio_write32(gpadc->base+GPADC_CTRL,control);
	r=wait_for_completion_timeout(&gpadc->complete,GPADC_CONVERSION_TIMEOUT_MS);
	if(r){
		mmio_write32(gpadc->base+GPADC_CTRL,control&~GPADC_CTRL_ADC_ENABLE);
	}else{
		*value=mmio_read32(gpadc->base+GPADC_CHANNEL_DATA(channel))&
			(BIT(GPADC_RESOLUTION)-1U);
	}
	mutex_unlock(&gpadc->lock);
	return r;
}

static int sun20i_gpadc_sensor_read(struct sensor_device*sensor,unsigned int channel,int64_t*value){
	sun20i_gpadc*gpadc=sensor?sensor->private:NULL;
	uint32_t raw;
	int r;
	if(!gpadc||!value)return EINVAL;
	if((r=sun20i_gpadc_read_raw(gpadc,channel,&raw))!=0)return r;
	*value=raw;
	return 0;
}

static const struct sensor_ops sun20i_gpadc_sensor_ops={.read=sun20i_gpadc_sensor_read};

static void sun20i_gpadc_release(sun20i_gpadc*gpadc){
	if(!gpadc)return;
	sensor_device_unregister(&gpadc->sensor);
	if(gpadc->base){
		mmio_write32(gpadc->base+GPADC_DATA_IRQ_ENABLE,0);
		mmio_write32(gpadc->base+GPADC_CHANNEL_ENABLE,0);
		mmio_write32(gpadc->base+GPADC_CTRL,0);
	}
	if(gpadc->irq_registered){
		irq_disable(gpadc->irq);
		(void)irq_unregister_handler(gpadc->irq,sun20i_gpadc_irq,gpadc);
		gpadc->irq_registered=false;
	}
	if(gpadc->reset_deasserted)(void)reset_control_assert(gpadc->reset);
	gpadc->reset_deasserted=false;
	if(gpadc->clock_on)(void)clk_disable_unprepare(gpadc->clock);
	gpadc->clock_on=false;
	reset_control_put(gpadc->reset);
	gpadc->reset=NULL;
	clk_put(gpadc->clock);
	gpadc->clock=NULL;
}

static int sun20i_gpadc_probe(device*dev){
	sun20i_gpadc*gpadc;
	irq_type type;
	int r;
	bool invalid=!dev||!(gpadc=dev->data)||!dev->res;
	if(!invalid)invalid=dev->res->length<GPADC_CHANNEL_DATA(GPADC_CHANNELS-1U)+4U;
	if(unlikely(invalid))return EINVAL;
	gpadc->dev=dev;
	gpadc->base=(uint8_t*)(uintptr_t)dev->res->base;
	gpadc->last_channel=-1;
	mutex_init(&gpadc->lock,"sun20i-gpadc");
	completion_init(&gpadc->complete,"sun20i-gpadc-conversion");
	if((r=sun20i_gpadc_parse_channels(gpadc))!=0)goto fail;
	errno=0;
	gpadc->clock=clk_get(dev,NULL);
	if(!gpadc->clock){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	gpadc->reset=reset_control_get(dev,NULL);
	if(!gpadc->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(gpadc->clock))!=0)goto fail;
	gpadc->clock_on=true;
	if((r=reset_control_deassert(gpadc->reset))!=0)goto fail;
	gpadc->reset_deasserted=true;
	if((r=of_irq_get(&dev->of,0,&gpadc->irq,&type))!=0)goto fail;
	if((r=irq_register(gpadc->irq,sun20i_gpadc_irq,gpadc,"sun20i-gpadc"))!=0)goto fail;
	gpadc->irq_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(gpadc->irq,type))!=0)goto fail;
	mmio_write32(gpadc->base+GPADC_CTRL,GPADC_CTRL_AUTOCALIBRATE&~GPADC_CTRL_WORK_MODE_MASK);
	mmio_write32(gpadc->base+GPADC_DATA_IRQ_STATUS,UINT32_MAX);
	irq_enable(gpadc->irq);
	for(unsigned i=0;i<GPADC_CHANNELS;i++)
		gpadc->sensor_channels[i]=(struct sensor_channel_spec){
			.type=SENSOR_TYPE_VOLTAGE,.index=(uint16_t)i,.flags=SENSOR_CH_RAW|SENSOR_CH_PROCESSED,
			.scale={GPADC_REFERENCE_UV,(1U<<GPADC_RESOLUTION)-1U},
		};
	gpadc->sensor=(struct sensor_device){
		.name=dev->id,.dev=dev,.ops=&sun20i_gpadc_sensor_ops,.channels=gpadc->sensor_channels,
		.nchannels=GPADC_CHANNELS,.class=SENSOR_CLASS_ADC,.private=gpadc,
	};
	if((r=sensor_device_register(&gpadc->sensor))!=0)goto fail;
	dev_info(dev,"Allwinner GPADC channels mask %#x",gpadc->channel_mask);
	return 0;
fail:
	sun20i_gpadc_release(gpadc);
	return r;
}

static int sun20i_gpadc_remove(device*dev){
	sun20i_gpadc*gpadc=dev?dev->data:NULL;
	if(!gpadc)return 0;
	sun20i_gpadc_release(gpadc);
	return 0;
}

static of_match sun20i_gpadc_matches[]={
	{"allwinner,sun20i-d1-gpadc",NULL},
	{"allwinner,sun50i-h616-gpadc",NULL},
	{NULL,NULL},
};

static driver sun20i_gpadc_driver={
	.id="sun20i-gpadc",
	.name="Allwinner D1/H616 GPADC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun20i_gpadc),
	.probe=sun20i_gpadc_probe,
	.remove=sun20i_gpadc_remove,
	.of=sun20i_gpadc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};
REGISTER_DRIVER(sun20i_gpadc_driver);
