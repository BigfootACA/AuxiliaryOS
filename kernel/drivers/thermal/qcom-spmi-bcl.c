/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC battery limits: current in mA and voltage in mV. */

#define TAG "qcom-spmi-bcl"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/power/power_supply.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/thermal.h>

#define BCL_REVISION2       0x01U
#define BCL_IRQ_STATUS      0x08U
#define BCL_PARAM_1         0x0eU
#define BCL_PARAM_HAS_ADC      BIT(0)
#define BCL_PARAM_HAS_IBAT_ADC BIT(2)
#define BCL_VBAT_READ       0x76U
#define BCL_IBAT_READ       0x86U
#define BCL_GEN3_MAJOR      4U
#define BCL_GEN4_MAJOR      5U
#define BCL_VBAT_NO_READING 0x7fU
#define BCL_VBAT_4G_NO_READING 0x7fffU
#define BCL_CHANNELS        8U

typedef struct bcl_variant{
	uint32_t ibat_gen4_na;
	bool legacy;
}bcl_variant;

typedef struct bcl_chip{
	device*dev;
	spmi_device spmi;
	thermal_device thermal;
	const bcl_variant*variant;
	uint16_t base;
	uint8_t major;
	bool has_vbat;
	bool has_ibat;
	int last_ibat;
	int last_vbat;
	unsigned irqs[5],irq_count,trip_irqs;
	int trips[5];
}bcl_chip;

static int bcl_write(bcl_chip*chip,unsigned offset,uint8_t value){
	return spmi_write(&chip->spmi,chip->base+offset,&value,1);
}

static int bcl_set_trips(thermal_device*thermal,unsigned channel,int low,int high){
	bcl_chip*chip=thermal->private;
	static const unsigned offsets[]={0x78,0x79,0x72,0x75,0x76};
	static const int voltages[]={2400,2500,2600,2700,2800,2900,3000,3100,3200};
	int value=channel<2?high:low,r;
	bool requested;
	unsigned raw;
	if(!chip->variant->legacy||channel==5)return EOPNOTSUPP;
	if(channel>=ARRAY_SIZE(offsets))return EINVAL;
	/* Legacy alarms have one direction only.  The opposite bound is the
	 * hysteresis clear point, which this hardware cannot interrupt on. */
	if(channel<2){
		if(low!=INT_MIN)return EOPNOTSUPP;
		requested=high!=INT_MAX;
	}else{
		if(high!=INT_MAX)return EOPNOTSUPP;
		requested=low!=INT_MIN;
	}
	if(!requested)return 0;
	if(value==chip->trips[channel])
		return chip->trip_irqs&BIT(channel)?0:EOPNOTSUPP;
	if(channel<2){
		if(value<0||value>10160)return ERANGE;
		raw=value/80;
	}else if(channel==2){
		if(value<0||value>4914)return ERANGE;
		raw=value/39;
	}else{
		unsigned index=channel==3?1:0,max=channel==3?8:7;
		if(value<voltages[index]||value>voltages[max])return ERANGE;
		while(index<max&&voltages[index+1]<=value)index++;
		raw=index-(channel==3?1:0);
	}
	if((r=bcl_write(chip,offsets[channel],raw))!=0)return r;
	chip->trips[channel]=value;
	return chip->trip_irqs&BIT(channel)?0:EOPNOTSUPP;
}

static int bcl_soc(bcl_chip*chip,int*value){
	fdt tree=device_get_fdt(chip->dev);
	int node=-1;
	*value=100;
	while((node=fdt_next_node(tree,node,NULL))>=0){
		of_node of={.fdt=chip->dev->of.fdt,.node=node};
		if(!of_is_compatible(&of,"qcom,fg-gen3")&&!of_is_compatible(&of,"qcom,pmi8998-fg"))continue;
		power_supply*psy=power_supply_get_by_node(&of);
		if(!psy)continue;
		union power_supply_propval val;
		int r=power_supply_get_property(psy,POWER_SUPPLY_PROP_CAPACITY,&val);
		power_supply_put(psy);
		if(!r)*value=val.intval;
		return r;
	}
	return 0;
}

static int bcl_read(bcl_chip*chip,uint8_t offset,unsigned length,unsigned*value){
	uint8_t raw[2]={0};
	int r;
	if((r=spmi_read(&chip->spmi,(uint16_t)(chip->base+offset),raw,length))!=0)return r;
	*value=raw[0]|(length>1U?(unsigned)raw[1]<<8:0U);
	return 0;
}

static int bcl_ibat(bcl_chip*chip,int*milliamp){
	bool wide=chip->major>=BCL_GEN4_MAJOR;
	unsigned raw;
	int value,r;
	if((r=bcl_read(chip,BCL_IBAT_READ,wide?2U:1U,&raw))!=0)return r;
	/* A zero reading can follow back-to-back conversions; keep the last one. */
	if(!raw){
		*milliamp=chip->last_ibat;
		return 0;
	}
	value=wide?(int16_t)raw:(int8_t)raw;
	if(wide)value=(int)((int64_t)value*chip->variant->ibat_gen4_na/1000000);
	else value=(int)((int64_t)value*(chip->major>=BCL_GEN3_MAJOR?93753:78127)/1000);
	*milliamp=chip->last_ibat=value;
	return 0;
}

static int bcl_vbat(bcl_chip*chip,int*millivolt){
	bool wide=chip->major>=BCL_GEN4_MAJOR;
	unsigned raw;
	int r;
	if((r=bcl_read(chip,BCL_VBAT_READ,wide?2U:1U,&raw))!=0)return r;
	if(raw==(wide?BCL_VBAT_4G_NO_READING:BCL_VBAT_NO_READING)){
		*millivolt=chip->last_vbat;
		return 0;
	}
	*millivolt=chip->last_vbat=wide?(int)((int64_t)raw*194637/1000000):(int)(raw*49827U/1000U);
	return 0;
}

static int bcl_get_value(thermal_device*thermal,unsigned channel,int*value){
	bcl_chip*chip=thermal?thermal->private:NULL;
	unsigned status;
	int r;
	if(!chip||!value)return EINVAL;
	if(chip->variant->legacy){
		uint8_t raw[3];
		if(channel==5)return bcl_soc(chip,value);
		if(channel>4)return EINVAL;
		for(unsigned i=0;i<4;i++){
			r=spmi_read(&chip->spmi,chip->base+(channel<2?0x5d:0x5c),raw,sizeof(raw));
			if(r)return r;
			if(raw[0]!=raw[2])continue;
			if(channel<2){
				if(raw[0])chip->last_ibat=(int8_t)raw[0]*80;
				*value=chip->last_ibat;
			}else{
				if(raw[0]!=127)chip->last_vbat=(int8_t)raw[0]*39;
				*value=chip->last_vbat;
			}
			if(*value==INT_MIN)return ENODATA;
			return bcl_write(chip,0x48,BIT(channel<2?3:2));
		}
		return EAGAIN;
	}
	if(channel<=1U)return chip->has_ibat?bcl_ibat(chip,value):ENODATA;
	if(channel<=4U)return chip->has_vbat?bcl_vbat(chip,value):ENODATA;
	if(channel>=BCL_CHANNELS)return EINVAL;
	if((r=bcl_read(chip,BCL_IRQ_STATUS,1U,&status))!=0)return r;
	*value=!!(status&BIT(channel-5U));
	return 0;
}

static bool bcl_tracks_low(thermal_device*thermal,unsigned channel){
	(void)thermal;
	return channel>=2U&&channel<=4U;
}

static const thermal_ops bcl_ops={
	.get_temp=bcl_get_value,
	.set_trips=bcl_set_trips,
	.tracks_low=bcl_tracks_low,
};

static const enum sensor_type bcl_sensor_types[BCL_CHANNELS]={
	SENSOR_TYPE_CURRENT,SENSOR_TYPE_CURRENT,
	SENSOR_TYPE_VOLTAGE,SENSOR_TYPE_VOLTAGE,SENSOR_TYPE_VOLTAGE,
	SENSOR_TYPE_ADC_RAW,SENSOR_TYPE_ADC_RAW,SENSOR_TYPE_ADC_RAW,
};

static bool bcl_irq(unsigned irq,void*data){
	bcl_chip*chip=data;
	(void)irq;
	thermal_device_update(&chip->thermal);
	return true;
}

static int bcl_remove(device*dev){
	bcl_chip*chip=dev?dev->data:NULL;
	int r;
	if(!chip)return EINVAL;
	while(chip->irq_count){
		unsigned irq=chip->irqs[chip->irq_count-1];
		irq_disable(irq);
		if((r=irq_unregister_handler(irq,bcl_irq,chip))!=0)return r;
		chip->irq_count--;
	}
	return chip->thermal.registered?thermal_device_unregister(&chip->thermal):0;
}

static int bcl_probe(device*dev){
	bcl_chip*chip;
	uint32_t base;
	unsigned major;
	int ibat,vbat,r;
	if(unlikely(!dev||!(chip=dev->data)||!dev->of.match))return EINVAL;
	memzero(chip,sizeof(*chip));
	chip->dev=dev;
	chip->variant=dev->of.match->data;
	chip->last_ibat=chip->last_vbat=chip->variant->legacy?INT_MIN:0;
	for(unsigned i=0;i<ARRAY_SIZE(chip->trips);i++)chip->trips[i]=INT_MIN;
	if(of_read_u32_index(&dev->of,"reg",0,&base)!=0||base>UINT16_MAX-255)return EINVAL;
	chip->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	if((r=bcl_read(chip,BCL_REVISION2,1U,&major))!=0)return r;
	chip->major=(uint8_t)major;
	/* Older blocks always convert; newer ones say which ADCs they carry. */
	chip->has_vbat=chip->has_ibat=true;
	if(!chip->variant->legacy&&chip->major>=BCL_GEN3_MAJOR){
		unsigned param;
		if((r=bcl_read(chip,BCL_PARAM_1,1U,&param))!=0)return r;
		chip->has_vbat=!!(param&BCL_PARAM_HAS_ADC);
		chip->has_ibat=!!(param&BCL_PARAM_HAS_IBAT_ADC);
	}
	if(!chip->variant->legacy&&chip->major>=BCL_GEN4_MAJOR&&!chip->variant->ibat_gen4_na)chip->has_ibat=false;
	chip->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&bcl_ops,
		.private=chip,
		.channel_base=0,
		.channels=chip->variant->legacy?6:BCL_CHANNELS,
		.native_types=bcl_sensor_types,
		.native_class=SENSOR_CLASS_POWER,
	};
	if(chip->variant->legacy){
		uint32_t lmh;
		uint8_t val=7;
		if(of_read_u32_index(&dev->of,"reg",2,&lmh)||lmh>UINT16_MAX-255)return EINVAL;
		if((r=bcl_write(chip,0xa3,3))!=0||(r=bcl_write(chip,0x6a,0x81))!=0||
			(r=spmi_write(&chip->spmi,lmh+0x12,&val,1))!=0||
			(r=spmi_write(&chip->spmi,lmh+0x15,&val,1))!=0||
			(r=bcl_write(chip,0x46,0x80))!=0)return r;
	}
	if(chip->variant->legacy){
		static const char*const names[]={"bcl-high-ibat","bcl-very-high-ibat","bcl-low-vbat","bcl-very-low-vbat","bcl-crit-low-vbat"};
		for(unsigned i=0;i<ARRAY_SIZE(names);i++){
			int index=fdt_stringlist_search(device_get_fdt(dev),dev->of.node,"interrupt-names",names[i]);
			unsigned irq;
			irq_type type;
			if(index==-FDT_ERR_NOTFOUND)continue;
			if(index<0){r=EINVAL;goto fail;}
			if((r=of_irq_get(&dev->of,index,&irq,&type))!=0)goto fail;
			if((r=irq_set_type(irq,type?:IRQ_TYPE_EDGE_RISING))!=0)goto fail;
			if((r=irq_register(irq,bcl_irq,chip,names[i]))!=0)goto fail;
			chip->irqs[chip->irq_count++]=irq;
			chip->trip_irqs|=BIT(i);
			irq_enable(irq);
		}
	}
	if((r=thermal_device_register(&chip->thermal))!=0)goto fail;
	if(chip->has_vbat&&chip->has_ibat&&!bcl_get_value(&chip->thermal,0,&ibat)&&!bcl_get_value(&chip->thermal,2,&vbat))
		dev_info(dev,"Qualcomm PMIC BCL revision %u: battery %d mV, %d mA",chip->major,vbat,ibat);
	else dev_info(dev,"Qualcomm PMIC BCL revision %u: level alarms%s%s",chip->major,
		chip->has_vbat?", battery voltage":"",chip->has_ibat?", battery current":"");
	return 0;
fail:
	{
		int cleanup=bcl_remove(dev);
		if(cleanup)dev->remove_pending=true;
		return cleanup?:r;
	}
}

static const bcl_variant bcl_pmih010x={.ibat_gen4_na=61037U};
static const bcl_variant bcl_pm8550={.ibat_gen4_na=0};
static const bcl_variant bcl_legacy={.legacy=true};

static of_match bcl_matches[]={
	{"qcom,msm-bcl-lmh",&bcl_legacy},
	{"qcom,bcl-v5",&bcl_pmih010x},
	{"qcom,pm8550-bcl-v5",&bcl_pm8550},
	{NULL,NULL},
};

static driver bcl_driver={
	.id="qcom-spmi-bcl",
	.name="Qualcomm PMIC battery current limit",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bcl_chip),
	.probe=bcl_probe,
	.remove=bcl_remove,
	.of=bcl_matches,
};

REGISTER_DRIVER(bcl_driver);
